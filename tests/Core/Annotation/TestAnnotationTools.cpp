#include "Core/Annotation/AnnotationEngine.h"
#include "Core/Annotation/PenParameters.h"

#include "Core/Annotation/AnnotationTool.h"
#include "Core/Annotation/BlurTool.h"
#include "Core/Annotation/EraserTool.h"
#include "Core/Annotation/HighlightTool.h"
#include "Core/Annotation/ImageBlur.h"
#include "Core/Annotation/MagnifierLayout.h"
#include "Core/Annotation/MagnifierTool.h"
#include "Core/Annotation/MosaicTool.h"
#include "Core/Annotation/NumberTool.h"
#include "Core/Annotation/PenTool.h"
#include "Core/Annotation/RectangleTool.h"
#include "Core/Annotation/TextTool.h"
#include "Core/Geometry/ContinuousCorner.h"

#include <QApplication>
#include <QColor>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QImage>
#include <QPainter>
#include <QPen>
#include <QString>

#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <algorithm>
#include <vector>

using GyanisScribe::Base::CapturedImage;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Core::AnnotationEngine;
using GyanisScribe::Core::AnnotationSelection;
using GyanisScribe::Core::AnnotationShape;
using GyanisScribe::Core::AnnotationTool;
using GyanisScribe::Core::BlurTool;
using GyanisScribe::Core::boxBlurred;
using GyanisScribe::Core::EraserTool;
using GyanisScribe::Core::kBlurRadiusLogical;
using GyanisScribe::Core::kMagnifierGap;
using GyanisScribe::Core::kNumberGroupCount;
using GyanisScribe::Core::MagnifierTool;
using GyanisScribe::Core::magnifierInsetRectFor;
using GyanisScribe::Core::MosaicTool;
using GyanisScribe::Core::NumberTool;
using GyanisScribe::Core::PaintContext;
using GyanisScribe::Core::PenParameters;
using GyanisScribe::Core::PenTool;
using GyanisScribe::Core::RectangleTool;
using GyanisScribe::Core::ToolKind;

namespace
{
    // 字体量度与图形绘制都要求应用对象就位，这里用 QApplication：只链 Qt6::Widgets 不够，
    // 只建 QCoreApplication 时 QFontMetrics 在部分平台上给不出真实行高
    std::unique_ptr<QApplication> application;

    class AnnotationFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝，
            // 而 QCoreApplication::applicationDirPath() 这类调用是在装置函数返回之后才读它们。
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestAnnotationTools";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }

        void SetUp() override
        {
            // 400×200 逻辑、dpr 1 的画布：物理像素里上半涂白、下半涂黑，方便按颜色判位置
            CapturedImage canvas;
            canvas.image = QImage(400, 200, QImage::Format_ARGB32_Premultiplied);
            canvas.image.fill(QColor(255, 255, 255));
            for (int y = 100; y < 200; ++y)
            {
                for (int x = 0; x < 400; ++x)
                {
                    canvas.image.setPixelColor(x, y, QColor(0, 0, 0));
                }
            }
            canvas.devicePixelRatio = 1.0;
            canvas.logicalSize      = QSize(400, 200);
            canvas.screenName       = QStringLiteral("FakeScreen-1");

            m_original = canvas.image.copy();
            m_engine.loadCanvas(canvas);
        }

        AnnotationEngine m_engine;
        QImage           m_original; ///< 未经标注的底图，用于数「改了哪些像素」
    };

    /**
     * @brief 把工具里的第一条图形画进一张新图并交回成品
     * @param tool 被测工具
     * @param context 绘制现场
     * @return 画好这一条图形的画布，用于逐像素比较不同绘制路径的结果
     * @details 每次重绘换一张干净画布：命中缓存时工具应直接复用上一笔成品，而不是重新算像素。
     */
    QImage renderFirstShape(const AnnotationTool &tool, const PaintContext &context)
    {
        QImage target(context.source.size(), QImage::Format_ARGB32_Premultiplied);
        target.fill(Qt::transparent);
        {
            QPainter painter(&target);
            tool.paintShapeAt(0, painter, context);
        }
        return target;
    }

    /**
     * @brief 把工具里的第一条图形画进一张新图，模拟一次重绘
     * @param tool 被测工具
     * @param context 绘制现场
     */
    void repaintFirstShape(const AnnotationTool &tool, const PaintContext &context)
    {
        static_cast<void>(renderFirstShape(tool, context));
    }

    /**
     * @brief 钉住高斯模糊把跨边界的对比糊掉，且只动框住的那一块
     * @details 靶子必须是底图自带的分界（这个装置上半白、下半黑，分界在 y=100）：
     *          马赛克与模糊都取底图像素、会先把底下的标注盖掉，拿标注当靶子的话
     *          「不糊」也能让对比度变化，那条用例就白写了。
     *          判据取跨分界线的相邻像素亮度差：锐利时是 255，糊过之后掉到一半以下。
     */
    TEST_F(AnnotationFixture, BlurHalvesTheEdgeContrastInsideItsRegionOnly)
    {
        const auto before               = m_engine.exportImage();
        const auto maximumVerticalDelta = [](const QImage &image, const QRect &region)
        {
            int maximum = 0;
            for (int x = region.left(); x <= region.right(); ++x)
            {
                for (int y = region.top(); y < region.bottom(); ++y)
                {
                    maximum = std::max(maximum, std::abs(qGray(image.pixel(x, y)) - qGray(image.pixel(x, y + 1))));
                }
            }
            return maximum;
        };
        const QRect blurredRegion{100, 70, 100, 60}; // 压住底图 y=100 那条黑白分界
        ASSERT_GT(maximumVerticalDelta(before, blurredRegion), 200) << "靶子不对：底图分界上本该是黑白相邻";

        ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Blur).has_value());
        m_engine.beginStroke(QPoint(100, 70));
        m_engine.moveStroke(QPoint(200, 130));
        ASSERT_TRUE(m_engine.endStroke().has_value());

        const auto after = m_engine.exportImage();
        EXPECT_LT(maximumVerticalDelta(after, blurredRegion), maximumVerticalDelta(before, blurredRegion) / 2) << "跨分界线的对比没降下来：模糊没生效";

        // 框外逐像素对比：模糊不许越界
        for (int y = 0; y < after.height(); y += 7)
        {
            for (int x = 210; x < after.width(); x += 7)
            {
                EXPECT_EQ(after.pixelColor(x, y), before.pixelColor(x, y)) << "框外的像素被糊到了：(" << x << "," << y << ")";
            }
        }
    }


    /**
     * @brief 钉住方框模糊的两条底性：均匀图糊完还是均匀（边缘不渗黑），半径非正原样交回
     * @details 边缘不夹取采样时四边会混进黑色，看上去像多了一圈暗边——这条判据就盯那一圈。
     */
    TEST(ImageBlur, KeepsUniformImagesUniformAndIgnoresNonPositiveRadius)
    {
        QImage uniform{QSize{40, 24}, QImage::Format_ARGB32};
        uniform.fill(QColor(128, 128, 128));

        const auto blurred = GyanisScribe::Core::boxBlurred(uniform, 4);
        for (int y = 0; y < blurred.height(); ++y)
        {
            for (int x = 0; x < blurred.width(); ++x)
            {
                EXPECT_EQ(blurred.pixelColor(x, y), QColor(128, 128, 128)) << "(" << x << "," << y << ") 渗进了别的颜色";
            }
        }

        EXPECT_EQ(GyanisScribe::Core::boxBlurred(uniform, 0), uniform) << "半径非正该原样交回";
        EXPECT_TRUE(GyanisScribe::Core::boxBlurred(QImage{}, 4).isNull());
    }

    /**
     * @brief 钉住橡皮擦沿笔迹擦回底图，且只擦到笔迹那一块
     * @details 三条判据各打一处：擦区正中要看得到底图自己的像素（这一带底图是黑的，
     *          写成白色或透明都会被抓到，写「什么都不画」则留着红带也被抓到）；擦区之外的带子
     *          必须原样留着；探针红点落在擦笔迹外接框里、却在笔迹半径之外，用来看住是「按笔迹抠」
     *          还是「把整个外接框盖下去」——后者会把探针也盖掉。
     */
    TEST_F(AnnotationFixture, EraserRevealsTheBaseImageOnlyAlongItsStroke)
    {
        ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0}).has_value());

        // 红色横带压在黑色半区上（底图 y=100 以下是黑的），另在白色半区点一个探针红点
        ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Pen).has_value());
        m_engine.beginStroke(QPoint(40, 150));
        m_engine.moveStroke(QPoint(360, 150));
        ASSERT_TRUE(m_engine.endStroke().has_value());
        m_engine.beginStroke(QPoint(280, 40));
        ASSERT_TRUE(m_engine.endStroke().has_value());

        const auto annotated = m_engine.exportImage();
        ASSERT_EQ(annotated.pixelColor(300, 150), QColor(255, 0, 0)) << "靶子不对：横带该是红的";
        ASSERT_EQ(annotated.pixelColor(280, 40), QColor(255, 0, 0)) << "靶子不对：探针红点没画上";

        // 竖直擦一笔穿过横带：线宽 8 的橡皮是 8×6=48 宽，覆盖 x∈[276,324]。
        // 形状档明确切到圆头：本用例那条「探针在外接框里、却在笔迹半径之外」是按圆头端帽
        // 之外的空隙摆的（方档的端帽是方块，那些空隙不复存在，探针会合法地被盖住）
        ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .elliptical = true}).has_value());
        ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Eraser).has_value());
        m_engine.beginStroke(QPoint(300, 150));
        m_engine.moveStroke(QPoint(300, 60));
        ASSERT_TRUE(m_engine.endStroke().has_value());

        const auto erased = m_engine.exportImage();
        EXPECT_EQ(erased.pixelColor(300, 150), QColor(0, 0, 0)) << "擦过的地方该露出底图那块黑，而不是被涂成别的颜色或原样留着红";
        EXPECT_EQ(erased.pixelColor(200, 150), QColor(255, 0, 0)) << "擦区之外的横带被连带擦掉了";
        EXPECT_EQ(erased.pixelColor(280, 40), QColor(255, 0, 0)) << "探针在外接框里但不在笔迹上，被整框盖下去了：抠图丢的不是笔迹形状";

        // 单点落笔也要擦出一个圆点：擦的是 (250,150) 一带，30 像素外的 (220,150) 不该动
        m_engine.beginStroke(QPoint(250, 150));
        ASSERT_TRUE(m_engine.endStroke().has_value());
        const auto dotErased = m_engine.exportImage();
        EXPECT_EQ(dotErased.pixelColor(250, 150), QColor(0, 0, 0)) << "单点擦除没有落下任何东西";
        EXPECT_EQ(dotErased.pixelColor(220, 150), QColor(255, 0, 0)) << "单点擦除的影响范围超出了自己的半径";

        // 一笔擦除就是一步撤销：撤掉刚才那一下，红点该回来，而上一笔擦除照旧
        ASSERT_TRUE(m_engine.undo().has_value());
        const auto undone = m_engine.exportImage();
        EXPECT_EQ(undone.pixelColor(250, 150), QColor(255, 0, 0)) << "撤销没把单点擦除收回来";
        EXPECT_EQ(undone.pixelColor(300, 150), QColor(0, 0, 0)) << "撤销一次却收回了不止一笔";
    }

    /**
     * @brief 钉住橡皮擦压在先画的图形之上
     * @details 层叠号在落定那一刻发，橡皮这一笔落在线之后，就压住了那条线：擦过的地方该断。
     *          反过来把橡皮画在线之前的话，线会盖在擦层上面，擦不断地判据当场变红。
     */
    TEST_F(AnnotationFixture, EraserSitsAboveEveryOtherTool)
    {
        ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0}).has_value());
        ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Line).has_value());
        m_engine.beginStroke(QPoint(60, 40));
        m_engine.moveStroke(QPoint(340, 40));
        ASSERT_TRUE(m_engine.endStroke().has_value());
        ASSERT_EQ(m_engine.exportImage().pixelColor(200, 40), QColor(255, 0, 0)) << "靶子不对：直线该是红的";

        ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Eraser).has_value());
        m_engine.beginStroke(QPoint(200, 20));
        m_engine.moveStroke(QPoint(200, 60));
        ASSERT_TRUE(m_engine.endStroke().has_value());

        const auto erased = m_engine.exportImage();
        EXPECT_EQ(erased.pixelColor(200, 40), QColor(255, 255, 255)) << "擦层没压住先画的直线：擦过的地方要回到白底";
        EXPECT_EQ(erased.pixelColor(100, 40), QColor(255, 0, 0)) << "擦区之外的直线被连带擦掉了";
    }


    /**
     * @brief 钉住矩形与椭圆按各自的填充档上笔刷：无（内里不动）、半透明（浅浅一层）、实心（就是描边色）
     * @details 档记在图形自己身上，所以三档能同框出现：一条空心、一条半透、一条实心。
     */
    TEST_F(AnnotationFixture, ShapesRespectTheirOwnFillStyle)
    {
        ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Rectangle).has_value());

        // 无填充：内里保持底图的白
        ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0}).has_value());
        m_engine.beginStroke(QPoint(20, 20));
        m_engine.moveStroke(QPoint(120, 120));
        ASSERT_TRUE(m_engine.endStroke().has_value());
        EXPECT_EQ(m_engine.exportImage().pixelColor(70, 70), QColor(255, 255, 255)) << "无填充档的内里被动过了";

        // 半透明：内里是红压在白上的一层浅红（既不是纯白也不是纯红）
        ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 1}).has_value());
        m_engine.beginStroke(QPoint(150, 20));
        m_engine.moveStroke(QPoint(250, 120));
        ASSERT_TRUE(m_engine.endStroke().has_value());
        const auto translucent = m_engine.exportImage().pixelColor(200, 70);
        EXPECT_GT(translucent.red(), 200) << "半透明档没压上一层红";
        EXPECT_LT(translucent.green(), 255) << "半透明档的内里与底图一模一样，等于没填";
        EXPECT_GT(translucent.green(), 100) << "半透明档成了实心：底下的白被完全盖住";

        // 实心：内里就是描边色
        ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 2}).has_value());
        m_engine.beginStroke(QPoint(280, 20));
        m_engine.moveStroke(QPoint(380, 120));
        ASSERT_TRUE(m_engine.endStroke().has_value());
        EXPECT_EQ(m_engine.exportImage().pixelColor(330, 70), QColor(255, 0, 0)) << "实心档的内里不是描边色";
    }


    /**
     * @brief 钉住折线的点击落点式交互：点一下落一个折点、松手不落定、收笔才整条进图
     * @details 松手不落定是这一档与别的工具最大的不同：`endStroke` 这时该回 Busy（在途图形还在），
     *          双击收笔走的 `finishPendingStroke` 才把整条交出来。最后那段（末折点到预览点）在收笔时并入。
     */
    TEST_F(AnnotationFixture, PolylineCollectsCornersUntilItIsFinished)
    {
        ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Polyline).has_value());

        // 第一下：起头，松手不该落定
        m_engine.beginStroke(QPoint(40, 40));
        const auto unfinished = m_engine.endStroke();
        ASSERT_FALSE(unfinished.has_value()) << "半途松手就把折线落定了";
        EXPECT_EQ(unfinished.error().code, ErrorCode::Busy) << "该用 Busy 把「还没收」与「真没画成」分开";

        // 第二、第三个折点；中间那一次移动只当预览
        m_engine.beginStroke(QPoint(140, 40));
        ASSERT_FALSE(m_engine.endStroke().has_value());
        m_engine.beginStroke(QPoint(140, 120));
        ASSERT_FALSE(m_engine.endStroke().has_value());
        m_engine.moveStroke(QPoint(240, 120));

        // 收笔：整条落定，最后那段并入
        const auto finished = m_engine.finishPendingStroke();
        ASSERT_TRUE(finished.has_value()) << finished.error().message;
        EXPECT_EQ(finished->shapeIndex, 0);

        const auto exported = m_engine.exportImage();
        EXPECT_NE(exported.pixelColor(90, 40), QColor(255, 255, 255)) << "第一段没画出来";
        EXPECT_NE(exported.pixelColor(140, 80), QColor(255, 255, 255)) << "第二段没画出来";
        EXPECT_NE(exported.pixelColor(190, 120), QColor(255, 255, 255)) << "收笔时末段没并入";
        EXPECT_EQ(exported.pixelColor(240, 40), QColor(255, 255, 255)) << "折线跑到了折点之外";

        // 收完笔就没了在途图形：再收一次要被拒
        const auto again = m_engine.finishPendingStroke();
        ASSERT_FALSE(again.has_value());
        EXPECT_EQ(again.error().code, ErrorCode::InvalidArgument);

        EXPECT_TRUE(m_engine.undo().has_value());
        EXPECT_EQ(m_engine.exportImage().pixelColor(90, 40), QColor(255, 255, 255)) << "撤销没把整条折线收回去";
    }

    /**
     * @brief 钉住折线的落定下限：只有一个折点不算数
     */
    TEST_F(AnnotationFixture, SingleCornerPolylineIsNotUsable)
    {
        ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Polyline).has_value());
        m_engine.beginStroke(QPoint(50, 50));
        ASSERT_FALSE(m_engine.endStroke().has_value());

        const auto finished = m_engine.finishPendingStroke();
        ASSERT_FALSE(finished.has_value()) << "一个折点也落定了";
        EXPECT_EQ(finished.error().code, ErrorCode::InvalidArgument);
        EXPECT_FALSE(m_engine.canUndo()) << "没落定的折线不该进撤销栈";
    }

    /**
     * @brief 钉住切走工具时折线的半途状态一起清掉
     * @details 基类 cancel() 只清在途图形本体，折线的「预览点有效」与「收到收笔请求」两个标志
     *          留在 true 上的话：切走再切回来，下一次移动就会把一段陈旧预览线接到新折线尾巴上，
     *          而收笔标志留着还会让刚起头的折线被误判成「可以落定」。
     */
    TEST_F(AnnotationFixture, SwitchingAwayFromPolylineDropsItsPreviewState)
    {
        ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Polyline).has_value());

        // 起一条半途折线，把预览点挪到远处：这两个标志此刻都是 true
        m_engine.beginStroke(QPoint(40, 40));
        m_engine.beginStroke(QPoint(140, 40));
        m_engine.moveStroke(QPoint(300, 40));
        ASSERT_FALSE(m_engine.endStroke().has_value()) << "半途松手就落定了，用例前提不成立";

        // 切到矩形再切回折线：在途折线被丢弃，预览点与收笔标志必须一并复位
        ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Rectangle).has_value());
        ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Polyline).has_value());

        // 新起一条只有两个折点的折线：收笔时该只并进第二个折点，不能把旧预览点 (300,40) 接上
        m_engine.beginStroke(QPoint(40, 150));
        m_engine.beginStroke(QPoint(90, 150));
        const auto finished = m_engine.finishPendingStroke();
        ASSERT_TRUE(finished.has_value()) << finished.error().message;

        const auto exported = m_engine.exportImage();
        EXPECT_NE(exported.pixelColor(65, 150), QColor(255, 255, 255)) << "这两点之间没画出来";
        EXPECT_EQ(exported.pixelColor(200, 150), QColor(0, 0, 0)) << "陈旧预览点被接成了新折线的一段";
    }

} // namespace

/**
 * @brief 钉住模糊的整张底图结果跨重绘复用，换底图后必须重建
 * @details 拖动改动的是图形几何，底图与半径不变，重绘不该再跑三趟全图方框模糊；
 *          源图身份变了还复用就会把旧底图的模糊贴到新画面上。
 */
TEST_F(AnnotationFixture, BlurReusesTheBlurredCanvasAcrossRepaints)
{
    BlurTool        tool;
    AnnotationShape shape;
    shape.rect = QRect(100, 70, 100, 60);
    tool.insertShape(0, shape);

    const auto        &canvas = m_engine.canvas();
    const PaintContext context{canvas.image, 1.0};

    repaintFirstShape(tool, context);
    EXPECT_EQ(tool.cacheBuildCountForTesting(), 1) << "第一次绘制该建一次模糊缓存";
    repaintFirstShape(tool, context);
    EXPECT_EQ(tool.cacheBuildCountForTesting(), 1) << "同一块底图重绘又重算了整张图";

    QImage replacement = canvas.image.copy();
    replacement.setPixelColor(0, 0, QColor(0, 0, 0));
    const PaintContext replacementContext{replacement, 1.0};
    repaintFirstShape(tool, replacementContext);
    EXPECT_EQ(tool.cacheBuildCountForTesting(), 2) << "源图换了缓存没失效，画上去的是旧底图的模糊";
}

/**
 * @brief 钉住模糊在图形边界采的是整张底图的邻居像素，而不是只糊框内那一块
 * @details 底图左半黑、右半白，框整个落在白半区、左沿正贴分界线。整张底图先糊后裁时，
 *          框沿那一列取得到框外的黑邻居，读数是灰；只把框内那一块抠出来糊时，边界按夹取
 *          采样，框沿仍是纯白。判据两头都钉：读数必须等于整图模糊在同一个像素上的值，
 *          又必须不等于「先裁框再糊」在框沿上的值。
 */
TEST_F(AnnotationFixture, BlurSamplesNeighbourPixelsAtTheShapeBoundary)
{
    QImage source(200, 100, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor(255, 255, 255));
    for (int y = 0; y < source.height(); ++y)
    {
        for (int x = 0; x < 100; ++x)
        {
            source.setPixelColor(x, y, QColor(0, 0, 0));
        }
    }

    AnnotationShape shape;
    shape.rect = QRect(100, 0, 50, 100); // 整个落在白半区，左沿就是黑白分界
    BlurTool tool;
    tool.insertShape(0, shape);

    QImage rendered = source.copy();
    {
        QPainter painter(&rendered);
        tool.paintShapeAt(0, painter, PaintContext{source, 1.0});
    }

    const int    radius   = qMax(1, static_cast<int>(std::lround(kBlurRadiusLogical * 1.0)));
    const QImage expected = boxBlurred(source, radius);
    const QColor edge     = rendered.pixelColor(100, 50);
    EXPECT_LT(qGray(edge.rgb()), 250) << "框沿还是白的：模糊只采了框内的像素";
    EXPECT_EQ(edge, expected.pixelColor(100, 50)) << "框沿读数不是整张底图模糊在该像素上的结果";
    EXPECT_NE(edge, boxBlurred(source.copy(shape.rect), radius).pixelColor(0, 50)) << "框沿读数与只糊框内那一块的边界值相同，整图采样没有被钉住";
}

/**
 * @brief 钉住模糊缓存键覆盖倍比：换倍比就是换半径，必须重建
 * @details 同一支工具先用倍比 1 画到命中，再换倍比 2 重绘：半径从 6 变成 12，旧缓存不能复用。
 */
TEST_F(AnnotationFixture, BlurCacheKeyCoversPixelScale)
{
    const auto        &canvas  = m_engine.canvas();
    const PaintContext context{canvas.image, 1.0};

    AnnotationShape shape;
    shape.rect = QRect(100, 70, 100, 60);
    BlurTool tool;
    tool.insertShape(0, shape);

    repaintFirstShape(tool, context);
    ASSERT_EQ(tool.cacheBuildCountForTesting(), 1) << "第一次绘制该建一次模糊缓存";
    const PaintContext scaled{canvas.image, 2.0};
    repaintFirstShape(tool, scaled);
    EXPECT_EQ(tool.cacheBuildCountForTesting(), 2) << "换了倍比（半径）还命中缓存，贴的是旧半径的模糊";
}

/**
 * @brief 钉住马赛克的上一笔成品跨重绘复用，换底图后必须重算
 * @details 同一图形、同一倍比与粒度下重绘直接贴上一笔成品；源图身份是键的一部分。
 */
TEST_F(AnnotationFixture, MosaicReusesTheLastShapeAcrossRepaints)
{
    MosaicTool      tool;
    AnnotationShape shape;
    shape.rect = QRect(100, 60, 100, 60);
    tool.insertShape(0, shape);

    const auto        &canvas = m_engine.canvas();
    const PaintContext context{canvas.image, 1.0};

    repaintFirstShape(tool, context);
    EXPECT_EQ(tool.cacheBuildCountForTesting(), 1) << "第一次绘制该算一次马赛克";
    repaintFirstShape(tool, context);
    EXPECT_EQ(tool.cacheBuildCountForTesting(), 1) << "同一笔重绘又重算了一遍马赛克";

    QImage replacement = canvas.image.copy();
    replacement.setPixelColor(0, 0, QColor(0, 0, 0));
    const PaintContext replacementContext{replacement, 1.0};
    repaintFirstShape(tool, replacementContext);
    EXPECT_EQ(tool.cacheBuildCountForTesting(), 2) << "源图换了缓存没失效，贴的是旧底图的马赛克";
}

/**
 * @brief 钉住马赛克缓存键覆盖粒度与倍比：改粒度、换倍比都必须重算
 * @details 两个场景各用一支新工具，计数从一个干净的 0 起：哪个维度没进键都藏不住。
 */
TEST_F(AnnotationFixture, MosaicCacheKeyCoversGranularityAndPixelScale)
{
    const auto        &canvas  = m_engine.canvas();
    const PaintContext context{canvas.image, 1.0};

    AnnotationShape shape;
    shape.rect            = QRect(100, 60, 100, 60);
    shape.mosaicBlockSize = 8;

    // 粒度从 8 改成 16：方块网格变了，成品必须重算
    MosaicTool granularityTool;
    granularityTool.insertShape(0, shape);
    repaintFirstShape(granularityTool, context);
    ASSERT_EQ(granularityTool.cacheBuildCountForTesting(), 1) << "第一次绘制该算一次马赛克";
    shape.mosaicBlockSize = 16;
    ASSERT_TRUE(granularityTool.replaceShapeAt(0, shape));
    repaintFirstShape(granularityTool, context);
    EXPECT_EQ(granularityTool.cacheBuildCountForTesting(), 2) << "换了粒度还命中缓存，贴的是旧粒度的马赛克";

    // 换倍比：物理框与方块边长都变了，成品必须重算
    shape.mosaicBlockSize = 8;
    MosaicTool scaleTool;
    scaleTool.insertShape(0, shape);
    repaintFirstShape(scaleTool, context);
    ASSERT_EQ(scaleTool.cacheBuildCountForTesting(), 1) << "第一次绘制该算一次马赛克";
    const PaintContext scaled{canvas.image, 2.0};
    repaintFirstShape(scaleTool, scaled);
    EXPECT_EQ(scaleTool.cacheBuildCountForTesting(), 2) << "换了倍比还命中缓存，贴的是旧倍比的马赛克";
}

/**
 * @brief 钉住马赛克缓存键覆盖矩形：同一支工具换掉位置与大小后，必须重算并画到新矩形上
 * @details 新旧矩形不重叠，判据同时看两处：新矩形里该有像素，旧矩形的位置该空出来。
 *          只看计数的话，把旧成品贴回旧位置也能让计数以外的检查蒙混过去；这里读的是渲染结果。
 */
TEST_F(AnnotationFixture, MosaicCacheKeyCoversGeometry)
{
    const auto        &canvas  = m_engine.canvas();
    const PaintContext context{canvas.image, 1.0};

    AnnotationShape before;
    before.rect            = QRect(40, 60, 80, 60);
    before.mosaicBlockSize = 8;

    MosaicTool tool;
    tool.insertShape(0, before);
    const QImage beforeRender = renderFirstShape(tool, context);
    ASSERT_EQ(tool.cacheBuildCountForTesting(), 1) << "第一次绘制该算一次马赛克";
    ASSERT_EQ(beforeRender.pixelColor(80, 90).alpha(), 255) << "旧矩形里没画出马赛克，后面的对照没有基准";
    ASSERT_EQ(beforeRender.pixelColor(240, 130).alpha(), 0) << "新矩形的位置在第一次绘制时就已有像素，探点不干净";

    AnnotationShape moved = before;
    moved.rect            = QRect(220, 70, 120, 80); // 平移到右边并放大，与旧矩形不重叠
    ASSERT_TRUE(tool.replaceShapeAt(0, moved));
    const QImage movedRender = renderFirstShape(tool, context);
    EXPECT_EQ(tool.cacheBuildCountForTesting(), 2) << "矩形换了还命中缓存，贴的是旧矩形上的马赛克";

    EXPECT_EQ(movedRender.pixelColor(240, 130).alpha(), 255) << "新矩形里没有马赛克";
    EXPECT_EQ(movedRender.pixelColor(80, 90).alpha(), 0) << "旧矩形的位置还留着马赛克：成品贴到了旧目标上";
}

/**
 * @brief 钉住橡皮擦的上一块成品跨重绘复用，换底图后必须重算
 * @details 键包含轨迹与线宽：轨迹一变就是另一笔，静止重绘才允许直接复用。
 */
TEST_F(AnnotationFixture, EraserReusesTheLastPatchAcrossRepaints)
{
    EraserTool      tool;
    AnnotationShape shape;
    shape.points    = {QPoint(120, 40), QPoint(280, 40)};
    shape.lineWidth = 8;
    tool.insertShape(0, shape);

    const auto        &canvas = m_engine.canvas();
    const PaintContext context{canvas.image, 1.0};

    repaintFirstShape(tool, context);
    EXPECT_EQ(tool.cacheBuildCountForTesting(), 1) << "第一次绘制该抠一次图";
    repaintFirstShape(tool, context);
    EXPECT_EQ(tool.cacheBuildCountForTesting(), 1) << "同一笔重绘又抠了一遍图";

    QImage replacement = canvas.image.copy();
    replacement.setPixelColor(0, 0, QColor(0, 0, 0));
    const PaintContext replacementContext{replacement, 1.0};
    repaintFirstShape(tool, replacementContext);
    EXPECT_EQ(tool.cacheBuildCountForTesting(), 2) << "源图换了缓存没失效，擦出来的是旧底图";
}

/**
 * @brief 钉住橡皮擦缓存键覆盖轨迹与倍比：轨迹多一个点、换倍比都必须重算
 * @details 两个场景各用一支新工具，计数从一个干净的 0 起：哪个维度没进键都藏不住。
 */
TEST_F(AnnotationFixture, EraserCacheKeyCoversTrailAndPixelScale)
{
    const auto        &canvas  = m_engine.canvas();
    const PaintContext context{canvas.image, 1.0};

    AnnotationShape shape;
    shape.points    = {QPoint(120, 40), QPoint(280, 40)};
    shape.lineWidth = 8;

    // 轨迹尾部多一个采样点：另一笔了，成品必须重算
    EraserTool trailTool;
    trailTool.insertShape(0, shape);
    repaintFirstShape(trailTool, context);
    ASSERT_EQ(trailTool.cacheBuildCountForTesting(), 1) << "第一次绘制该抠一次图";
    shape.points.append(QPoint(280, 80));
    ASSERT_TRUE(trailTool.replaceShapeAt(0, shape));
    repaintFirstShape(trailTool, context);
    EXPECT_EQ(trailTool.cacheBuildCountForTesting(), 2) << "轨迹多了一点还命中缓存，擦出来的是旧笔迹";

    // 换倍比：笔迹粗细与物理框都变了，成品必须重算
    shape.points = {QPoint(120, 40), QPoint(280, 40)};
    EraserTool scaleTool;
    scaleTool.insertShape(0, shape);
    repaintFirstShape(scaleTool, context);
    ASSERT_EQ(scaleTool.cacheBuildCountForTesting(), 1) << "第一次绘制该抠一次图";
    const PaintContext scaled{canvas.image, 2.0};
    repaintFirstShape(scaleTool, scaled);
    EXPECT_EQ(scaleTool.cacheBuildCountForTesting(), 2) << "换了倍比还命中缓存，擦出来的是旧倍比的图";
}

/**
 * @brief 钉住橡皮擦缓存键覆盖线宽：同一组采样点换粗线宽，擦出的笔迹必须跟着变宽
 * @details 线宽 4 的橡皮是 24 宽（半宽 12），线宽 10 是 60 宽（半宽 30）。探点取在距笔迹中线
 *          20 像素处：细笔够不着、粗笔盖得住。只盯计数的话，旧笔迹被贴回来，这个探点仍是空的。
 */
TEST_F(AnnotationFixture, EraserCacheKeyCoversLineWidth)
{
    const auto        &canvas  = m_engine.canvas();
    const PaintContext context{canvas.image, 1.0};

    AnnotationShape shape;
    shape.points    = {QPoint(60, 150), QPoint(340, 150)};
    shape.lineWidth = 4;

    EraserTool tool;
    tool.insertShape(0, shape);
    const QImage thin = renderFirstShape(tool, context);
    ASSERT_EQ(tool.cacheBuildCountForTesting(), 1) << "第一次绘制该抠一次图";
    ASSERT_EQ(thin.pixelColor(200, 150), QColor(0, 0, 0)) << "细笔在笔迹中线上都没擦出底图，后面的对照没有基准";
    ASSERT_EQ(thin.pixelColor(200, 170).alpha(), 0) << "细笔在距中线 20 像素处已有像素，探点不干净";

    shape.lineWidth = 10;
    ASSERT_TRUE(tool.replaceShapeAt(0, shape));
    const QImage wide = renderFirstShape(tool, context);
    EXPECT_EQ(tool.cacheBuildCountForTesting(), 2) << "线宽换了还命中缓存，擦出来的是旧线宽";

    EXPECT_EQ(wide.pixelColor(200, 170), QColor(0, 0, 0)) << "粗笔没有变宽：距中线 20 像素的探点仍在笔迹之外";
}

/**
 * @brief 钉住三个像素工具的缓存命中路径与全新工具重画逐字节相同
 * @details 每支缓存工具先画一次建缓存、再画一次走命中；同一图形另建一支全新工具画一遍。
 *          两张成品逐字节比较：缓存命中若省掉了什么该做的步骤，这里当场变红。
 */
TEST_F(AnnotationFixture, CachedRepaintIsPixelIdenticalToAFreshTool)
{
    const auto        &canvas  = m_engine.canvas();
    const PaintContext context{canvas.image, 1.0};

    const auto expectIdentical = [](const QImage &hit, const QImage &built, const char *what)
    {
        ASSERT_EQ(hit.size(), built.size()) << what << "：两次绘制的成品尺寸不一致";
        ASSERT_EQ(hit.format(), built.format()) << what << "：两次绘制的成品像素格式不一致";
        ASSERT_EQ(hit.sizeInBytes(), built.sizeInBytes()) << what << "：两次绘制的成品字节数不一致";
        EXPECT_EQ(std::memcmp(hit.constBits(), built.constBits(), static_cast<std::size_t>(hit.sizeInBytes())), 0)
            << what << "：命中缓存的成品与全新工具重画的结果不是逐字节相同";
    };

    AnnotationShape blurShape;
    blurShape.rect = QRect(100, 70, 120, 70);
    {
        BlurTool cached;
        cached.insertShape(0, blurShape);
        static_cast<void>(renderFirstShape(cached, context));
        const QImage hit = renderFirstShape(cached, context);
        ASSERT_EQ(cached.cacheBuildCountForTesting(), 1) << "模糊第二次绘制没命中缓存";

        BlurTool fresh;
        fresh.insertShape(0, blurShape);
        expectIdentical(hit, renderFirstShape(fresh, context), "模糊");
    }

    AnnotationShape mosaicShape;
    mosaicShape.rect            = QRect(100, 60, 100, 60);
    mosaicShape.mosaicBlockSize = 8;
    {
        MosaicTool cached;
        cached.insertShape(0, mosaicShape);
        static_cast<void>(renderFirstShape(cached, context));
        const QImage hit = renderFirstShape(cached, context);
        ASSERT_EQ(cached.cacheBuildCountForTesting(), 1) << "马赛克第二次绘制没命中缓存";

        MosaicTool fresh;
        fresh.insertShape(0, mosaicShape);
        expectIdentical(hit, renderFirstShape(fresh, context), "马赛克");
    }

    AnnotationShape eraserShape;
    eraserShape.points    = {QPoint(120, 40), QPoint(280, 40)};
    eraserShape.lineWidth = 8;
    {
        EraserTool cached;
        cached.insertShape(0, eraserShape);
        static_cast<void>(renderFirstShape(cached, context));
        const QImage hit = renderFirstShape(cached, context);
        ASSERT_EQ(cached.cacheBuildCountForTesting(), 1) << "橡皮擦第二次绘制没命中缓存";

        EraserTool fresh;
        fresh.insertShape(0, eraserShape);
        expectIdentical(hit, renderFirstShape(fresh, context), "橡皮擦");
    }
}

/**
 * @brief 钉住层序表只在图形集合变化后重建
 * @details 连续导出同一画面不该反复重建并排序；插入与撤销都会改索引，各该重建一次。
 */
TEST_F(AnnotationFixture, ZOrderTableIsRebuiltOnlyWhenShapesChange)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Rectangle).has_value());
    m_engine.beginStroke(QPoint(10, 10));
    m_engine.moveStroke(QPoint(60, 60));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    const int baseline = m_engine.zOrderRebuildCountForTesting();
    static_cast<void>(m_engine.exportImage());
    const int afterFirstExport = m_engine.zOrderRebuildCountForTesting();
    EXPECT_EQ(afterFirstExport, baseline + 1) << "第一次导出该建一次层序表";

    static_cast<void>(m_engine.exportImage());
    EXPECT_EQ(m_engine.zOrderRebuildCountForTesting(), afterFirstExport) << "没有变图形时重复导出不该重建层序表";

    m_engine.beginStroke(QPoint(100, 10));
    m_engine.moveStroke(QPoint(150, 60));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    static_cast<void>(m_engine.exportImage());
    EXPECT_EQ(m_engine.zOrderRebuildCountForTesting(), afterFirstExport + 1) << "插入一条后层序表没有重建";

    ASSERT_TRUE(m_engine.undo().has_value());
    static_cast<void>(m_engine.exportImage());
    EXPECT_EQ(m_engine.zOrderRebuildCountForTesting(), afterFirstExport + 2) << "撤销后层序表没有重建";
}

/**
 * @brief 钉住画笔的采样：一路走过的点都要留下，重复采样点丢掉
 */
TEST_F(AnnotationFixture, PenKeepsEveryDistinctSamplePoint)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Pen).has_value());
    m_engine.beginStroke(QPoint(10, 10));
    m_engine.moveStroke(QPoint(30, 10));
    m_engine.moveStroke(QPoint(30, 10)); // 与上一点重合，不该再记一次
    m_engine.moveStroke(QPoint(30, 40));

    const auto committed = m_engine.endStroke();
    ASSERT_TRUE(committed.has_value()) << "拖出一条折线应当落定";
    EXPECT_EQ(committed->shapeIndex, 0);

    const auto shape = m_engine.exportImage();
    EXPECT_FALSE(shape.isNull());
    // 笔迹本身：导出图上 (30,25) 这一段应当被画过（原来这里是白的）
    EXPECT_NE(m_engine.exportImage().pixelColor(30, 25), QColor(255, 255, 255)) << "折线没进导出图";
}

/**
 * @brief 钉住退化的一笔不落定：点一下就松手不该产生图形
 */
TEST_F(AnnotationFixture, DegenerateStrokeIsRejected)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Rectangle).has_value());
    m_engine.beginStroke(QPoint(50, 50));
    m_engine.moveStroke(QPoint(50, 50));

    const auto committed = m_engine.endStroke();
    ASSERT_FALSE(committed.has_value()) << "零尺寸矩形不该落定，否则撤销栈里会出现看不见的条目";
    EXPECT_EQ(committed.error().code, ErrorCode::InvalidArgument);
    EXPECT_NE(committed.error().message.find("没有落定"), std::string::npos) << "文案要说明这一笔为什么不算，实际：" << committed.error().message;
    EXPECT_FALSE(m_engine.canUndo()) << "退化的一笔不该进撤销栈";
}

/**
 * @brief 钉住箭头的命中判据走线距而不是外接框
 */
TEST_F(AnnotationFixture, ArrowHitTestFollowsTheShaft)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Arrow).has_value());
    m_engine.beginStroke(QPoint(0, 0));
    m_engine.moveStroke(QPoint(200, 0));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    EXPECT_TRUE(m_engine.selectionAt(QPoint(100, 0)).has_value()) << "箭杆正中该被点中";
    EXPECT_FALSE(m_engine.selectionAt(QPoint(100, 100)).has_value()) << "外接框里的空白处不该算命中";
    EXPECT_FALSE(m_engine.selectionAt(QPoint(300, 0)).has_value()) << "箭头延长线上不该点得中";
}

/**
 * @brief 钉住箭头头部是实心三角：两翼张在尖端往回约 12 格的地方，而不是贴在尖端旁的一小片
 * @details 线宽 4 时头长 14，两翼各与箭杆成 30°，三角在尖端往回 12 格处最宽（±7）。
 *          (170,63) 只可能落在三角里：离杆身 1.5 格、离三条边都在 1.6 格以上——
 *          两翼如果算错成「从尖端往回 14 的底边点再前伸 14」这个位置是白的，画出来就是一根光杆。
 */
TEST_F(AnnotationFixture, ArrowHeadIsASolidTriangle)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Arrow).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0}).has_value());
    m_engine.beginStroke(QPoint(20, 60));
    m_engine.moveStroke(QPoint(180, 60));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    const auto drawn = m_engine.exportImage();
    EXPECT_EQ(drawn.pixelColor(170, 63), QColor(255, 0, 0)) << "头部三角在这个位置没有墨：两翼贴在尖端旁，画出来还是一根光杆";
    EXPECT_EQ(drawn.pixelColor(172, 60), QColor(255, 0, 0)) << "尖端往回一点的位置该在三角里";
    EXPECT_EQ(drawn.pixelColor(30, 63), QColor(255, 255, 255)) << "单向箭头不该在起点端长出第二个头";
}

/**
 * @brief 钉住双向箭头：doubleHeaded 打开后两端各有一个实心三角，箭杆仍然连得到
 * @details 与上一条同一组坐标互为对照：只把 doubleHeaded 打开，(30,63) 就从白变红。
 *          这条同时走完「参数下发 → 新画的图形带上开关 → 两端各画一个头」整条路。
 */
TEST_F(AnnotationFixture, DoubleHeadedArrowDrawsAHeadOnBothEnds)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Arrow).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .doubleHeaded = true}).has_value());
    m_engine.beginStroke(QPoint(20, 60));
    m_engine.moveStroke(QPoint(180, 60));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    const auto drawn = m_engine.exportImage();
    EXPECT_EQ(drawn.pixelColor(170, 63), QColor(255, 0, 0)) << "终点端没画头";
    EXPECT_EQ(drawn.pixelColor(30, 63), QColor(255, 0, 0)) << "起点端没画第二个头：双向开关没落到新画的图形上";
    EXPECT_EQ(drawn.pixelColor(100, 60), QColor(255, 0, 0)) << "两个头之间箭杆断了";
}

/**
 * @brief 钉住反向箭头：arrowReversed 打开后头长在起点那一头，终点那头只剩杆
 * @details 与「实心三角」「双向箭头」两条用同一组坐标互为对照：(30,63) 该有墨、(170,63) 该是白的。
 *          这条走完「参数下发 → 新画的图形带上开关 → 头换边」整条路。
 */
TEST_F(AnnotationFixture, ReversedArrowPutsTheHeadOnTheStartEnd)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Arrow).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .arrowReversed = true}).has_value());
    m_engine.beginStroke(QPoint(20, 60));
    m_engine.moveStroke(QPoint(180, 60));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    const auto drawn = m_engine.exportImage();
    EXPECT_EQ(drawn.pixelColor(30, 63), QColor(255, 0, 0)) << "起点端没长出箭头：反向开关没落到新画的图形上";
    EXPECT_EQ(drawn.pixelColor(170, 63), QColor(255, 255, 255)) << "终点端还留着那头：方向根本没换过来";
    EXPECT_EQ(drawn.pixelColor(100, 60), QColor(255, 0, 0)) << "两头之间箭杆断了";
}

/**
 * @brief 钉住「反向 + 双向」同时开着时两端都有头，而且谁都不被偷偷关掉
 * @details 两档是独立开关：互斥回弹会让用户开一个就把另一个丢了，而双向本来就该是两端有头。
 *          读数上判的是「双向盖住反向的结果」，不是反向失效——把 doubleHeaded 关掉仍该只剩起点那头。
 */
TEST_F(AnnotationFixture, DoubleHeadedWinsOverReversedWithoutTurningItOff)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Arrow).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .doubleHeaded = true, .arrowReversed = true})
                        .has_value());
    m_engine.beginStroke(QPoint(20, 60));
    m_engine.moveStroke(QPoint(180, 60));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    const auto drawn = m_engine.exportImage();
    EXPECT_EQ(drawn.pixelColor(30, 63), QColor(255, 0, 0)) << "起点端该有头";
    EXPECT_EQ(drawn.pixelColor(170, 63), QColor(255, 0, 0)) << "双向开着，终点端不该被反向收掉";
}

/**
 * @brief 钉住直线的命中走线距而不是外接框
 * @details 与箭头同一套判据：外接框会把一条斜线的整片空白矩形算成命中，用户点 nowhere 却选中了这条线。
 */
TEST_F(AnnotationFixture, LineHitTestFollowsTheSegment)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Line).has_value());
    m_engine.beginStroke(QPoint(0, 0));
    m_engine.moveStroke(QPoint(120, 120));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    EXPECT_TRUE(m_engine.selectionAt(QPoint(60, 60)).has_value()) << "线的正中该被点中";
    EXPECT_FALSE(m_engine.selectionAt(QPoint(110, 20)).has_value()) << "外接框里的空白处不该算命中";
    EXPECT_FALSE(m_engine.selectionAt(QPoint(200, 200)).has_value()) << "延长线上不该点得中";
}

/**
 * @brief 钉住两端重合的「直线」不落定
 * @details 两点距离不到 4 格时这条线没有长度：落进撤销栈会让用户按一次撤销却看不到画面有任何变化。
 */
TEST_F(AnnotationFixture, ZeroLengthLineIsNotCommitted)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Line).has_value());
    m_engine.beginStroke(QPoint(50, 50));
    m_engine.moveStroke(QPoint(51, 51));

    const auto committed = m_engine.endStroke();
    ASSERT_FALSE(committed.has_value()) << "退化的一笔被当成了落定";
    EXPECT_EQ(committed.error().code, ErrorCode::InvalidArgument);
    EXPECT_FALSE(m_engine.canUndo()) << "退化的一笔不该进撤销栈";
}

/**
 * @brief 钉住椭圆命中在环上，四角空心处点不中
 */
TEST_F(AnnotationFixture, EllipseHitTestIsARingNotABoundingBox)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Ellipse).has_value());
    m_engine.beginStroke(QPoint(100, 50));
    m_engine.moveStroke(QPoint(300, 150));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    EXPECT_TRUE(m_engine.selectionAt(QPoint(200, 50)).has_value()) << "椭圆顶边正中该点得中";
    EXPECT_FALSE(m_engine.selectionAt(QPoint(105, 55)).has_value()) << "外接框的左上角是空心区，不该点得中";
}

/**
 * @brief 钉住序号在落定那一刻取号，撤销一条后接着那个号
 */
TEST_F(AnnotationFixture, NumberTakesItsLabelAtCommitTime)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Number).has_value());
    for (int index = 0; index < 3; ++index)
    {
        m_engine.beginStroke(QPoint(20 + index * 30, 20));
        ASSERT_TRUE(m_engine.endStroke().has_value());
    }

    ASSERT_TRUE(m_engine.undo().has_value()); // 撤掉 3 号
    m_engine.beginStroke(QPoint(200, 200));
    const auto renumbered = m_engine.endStroke();
    ASSERT_TRUE(renumbered.has_value());

    // 第三条现在又该是 3：按当时的条数 +1，不是按「一共画过几次」
    const auto exported = m_engine.exportImage();
    EXPECT_FALSE(exported.isNull());
    EXPECT_TRUE(m_engine.selectionAt(QPoint(200, 200)).has_value()) << "新序号牌该在它落点那一处";
}

/**
 * @brief 钉住文本的两条拒绝面与一条成功路
 */
TEST_F(AnnotationFixture, TextRequiresTheTextToolAndNonEmptyContent)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Rectangle).has_value());
    const auto wrongTool = m_engine.setPendingText(QStringLiteral("注意"));
    ASSERT_FALSE(wrongTool.has_value()) << "非文字工具时接受了文本，用户输入的内容会跑到矩形上";
    EXPECT_EQ(wrongTool.error().code, ErrorCode::InvalidArgument);

    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Text).has_value());
    m_engine.beginStroke(QPoint(40, 40));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("")).has_value());
    EXPECT_FALSE(m_engine.endStroke().has_value()) << "空文本不该落定成一条图形";

    m_engine.beginStroke(QPoint(40, 40));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("A")).has_value());
    ASSERT_TRUE(m_engine.endStroke().has_value());
    // 两个保险叠在一起用 ASCII 字形与「基线邻域找墨迹」：CI 的 runner 未必有中文字体（`注意` 会一片空白），
    // 字体度量也随机器不同——赌某一个像素等于赌这台机器上那个字怎么落笔。
    // 落点是首行基线（drawText 口径），墨迹在它上方，所以框取 y 40 往上够一个字高
    const QImage exported = m_engine.exportImage();
    ASSERT_FALSE(exported.isNull());
    bool inked = false;
    for (int y = 8; y < 48 && !inked; ++y)
    {
        for (int x = 36; x < 120; ++x)
        {
            if (exported.pixelColor(x, y) != QColor(255, 255, 255))
            {
                inked = true;
                break;
            }
        }
    }
    EXPECT_TRUE(inked) << "文字没画进导出图";
}

/**
 * @brief 钉住马赛克确实改掉了框内像素，且没越界改动别处
 */
TEST_F(AnnotationFixture, MosaicCoversOnlyItsRegion)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Mosaic).has_value());
    m_engine.beginStroke(QPoint(10, 10));
    m_engine.moveStroke(QPoint(110, 90));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    const auto exported = m_engine.exportImage();
    // 框内原来是一片纯白，打上马赛克后仍应是白——判据改看「相邻像素被混在一起」：
    // 跨过半分界线的框才会出现黑白混合，这里另用一条压分界线的框验那一路
    EXPECT_EQ(exported.pixelColor(60, 50), QColor(255, 255, 255)) << "纯白区打马赛克不该变黑";

    m_engine.beginStroke(QPoint(150, 60));
    m_engine.moveStroke(QPoint(250, 140));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    const auto crossed       = m_engine.exportImage();
    int        changedPixels = 0;
    for (int y = 60; y <= 140; ++y)
    {
        for (int x = 150; x <= 250; ++x)
        {
            if (crossed.pixelColor(x, y) != m_original.pixelColor(x, y))
            {
                ++changedPixels;
            }
        }
    }
    EXPECT_GT(changedPixels, 0) << "框内一个像素都没变，说明马赛克根本没画上去";
    // 方块化的窗格尺寸来自实现里的除法（101 宽分成 8 块 ≈ 12.6），拿固定的 12 去探会跨到两块上，
    // 所以这里改用「同色来源必得同色输出」这条与块尺寸无关的判据：
    // 顶上一截源图全是白，底下的方块行就该全是白；底下一截全黑，方块行就该全黑。
    // 两处一起也顺带钉住「取的是框下那块源像素」——取错地方这两条都会挂。
    for (int y = 62; y <= 70; ++y)
    {
        for (int x = 152; x <= 248; ++x)
        {
            EXPECT_EQ(crossed.pixelColor(x, y), QColor(255, 255, 255)) << "框顶那几行的源图全是白，方块行不该出别的颜色：" << x << ',' << y;
        }
    }
    for (int y = 132; y <= 138; ++y)
    {
        for (int x = 152; x <= 248; ++x)
        {
            EXPECT_EQ(crossed.pixelColor(x, y), QColor(0, 0, 0)) << "框底那几行的源图全是黑，方块行不该出别的颜色：" << x << ',' << y;
        }
    }
    // 纯白区打马赛克：整块都该保持白（同时证明取色位置没跑偏）
    for (int y = 14; y <= 86; y += 7)
    {
        for (int x = 14; x <= 106; x += 7)
        {
            EXPECT_EQ(crossed.pixelColor(x, y), QColor(255, 255, 255)) << "第一个框全在纯白源图上，输出出了别的颜色：" << x << ',' << y;
        }
    }
    EXPECT_EQ(crossed.pixelColor(10, 190), QColor(0, 0, 0)) << "框外的像素被改到了";
}

/**
 * @brief 钉住马赛克粒度记在每条图形自己身上：细档跨分界线那一块采成黑，粗档同一高度上还是白
 * @details 画布上半白下半黑，分界线在 y=100。细档（8）从 y=65 起框：跨线那一块覆盖 [97,105)，
 *          块内无论取哪一行做采样都落在黑半区；粗档（20）从 y=65 起的块是 [85,105)，
 *          采样行还落在白半区。两个取样点各按自己的方块网格手算，粒度被写死成别的档就过不了。
 */
TEST_F(AnnotationFixture, MosaicGranularityFollowsEachShape)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Mosaic).has_value());

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .mosaicBlockSize = 8}).has_value());
    m_engine.beginStroke(QPoint(20, 65));
    m_engine.moveStroke(QPoint(120, 145));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_LT(m_engine.exportImage().pixelColor(60, 99).red(), 128) << "细档跨线那一块没采到黑半区，粒度没生效";

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .mosaicBlockSize = 20}).has_value());
    m_engine.beginStroke(QPoint(140, 65));
    m_engine.moveStroke(QPoint(240, 145));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_GT(m_engine.exportImage().pixelColor(180, 99).red(), 128) << "粗档同一高度那一块被采成了黑，粒度没跟上";
}

/**
 * @brief 钉住马赛克的椭圆档：作用区收进内切椭圆，椭圆外的角上一个像素都不碰
 * @details 画布上半白下半黑、分界线在 y=100。框取 (100,20)-(200,100)：方块按框顶 y=20 起、
 *          边长 12 排，最后一块的采样行落在 97（白）却盖到 100 那一行黑——矩形档下这一行整宽
 *          被翻白，椭圆档下只有椭圆底缘那一小段（y=100 处横向只剩 ±11）被翻。两个探点各盯
 *          一侧：椭圆内 (150,100) 该翻白，椭圆外 (120,100) 该原样是黑；矩形档的对照另画一框，
 *          用来证明「不是马赛克根本没画上」。
 */
TEST_F(AnnotationFixture, MosaicEllipseCoversOnlyTheInscribedEllipse)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Mosaic).has_value());

    // 对照：矩形档同一个形状照旧盖满整个外接框，角上那点该被翻白
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .elliptical = false}).has_value());
    m_engine.beginStroke(QPoint(250, 20));
    m_engine.moveStroke(QPoint(350, 100));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_GT(m_engine.exportImage().pixelColor(255, 100).red(), 128) << "矩形档下那一行没被翻白，后面的对照没有基准";

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .elliptical = true}).has_value());
    m_engine.beginStroke(QPoint(100, 20));
    m_engine.moveStroke(QPoint(200, 100));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    const auto exported = m_engine.exportImage();
    EXPECT_GT(exported.pixelColor(150, 100).red(), 128) << "椭圆内的跨线方块没翻白：椭圆档把整个作用区关掉了";
    EXPECT_LT(exported.pixelColor(120, 100).red(), 128) << "椭圆外的角上被改了：作用区没收进内切椭圆";
}

/**
 * @brief 钉住高斯模糊的椭圆档：椭圆外那圈保持原样，椭圆内照糊
 * @details 与马赛克同框不同区：矩形档在 (250,30)-(350,110) 把角上糊出灰，椭圆档在
 *          (100,30)-(200,110) 的角上原样留黑——模糊半径 6，角上探点距黑白分界只有几行，
 *          矩形档必糊到，椭圆档的掩膜外则一个像素都不该动。
 */
TEST_F(AnnotationFixture, BlurEllipseKeepsPixelsOutsideTheInscribedEllipse)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Blur).has_value());

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .elliptical = false}).has_value());
    m_engine.beginStroke(QPoint(250, 30));
    m_engine.moveStroke(QPoint(350, 110));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_NE(m_engine.exportImage().pixelColor(255, 100), m_original.pixelColor(255, 100)) << "矩形档下角上没被糊到，后面的对照没有基准";

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .elliptical = true}).has_value());
    m_engine.beginStroke(QPoint(100, 30));
    m_engine.moveStroke(QPoint(200, 110));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    const auto exported = m_engine.exportImage();
    EXPECT_NE(exported.pixelColor(150, 100), m_original.pixelColor(150, 100)) << "椭圆内的跨线像素没被糊：椭圆档把整个作用区关掉了";
    EXPECT_EQ(exported.pixelColor(105, 100), m_original.pixelColor(105, 100)) << "椭圆外的角上被糊了：作用区没收进内切椭圆";
}

/**
 * @brief 钉住高亮的椭圆档：笔迹两头由平头换成圆头
 * @details 线宽 8、加宽 4 倍的带子宽 32：圆头的帽沿往外多出半个笔宽（16）。
 *          矩形档的笔迹到端点为止，圆头档在端点外 10 像素处该有墨、25 像素处该没有——
 *          少了后一条，「两头补齐」也会绿成圆头。
 */
TEST_F(AnnotationFixture, HighlightEllipseRoundsTheStrokeEnds)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Highlight).has_value());

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .elliptical = false}).has_value());
    m_engine.beginStroke(QPoint(100, 50));
    m_engine.moveStroke(QPoint(160, 50));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(170, 50), QColor(255, 255, 255)) << "矩形档的笔迹伸过了端点，后面的对照没有基准";

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .elliptical = true}).has_value());
    m_engine.beginStroke(QPoint(100, 70));
    m_engine.moveStroke(QPoint(160, 70));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    const auto exported = m_engine.exportImage();
    EXPECT_NE(exported.pixelColor(170, 70), QColor(255, 255, 255)) << "椭圆档的端点外没有圆帽：两头还是平头";
    EXPECT_EQ(exported.pixelColor(185, 70), QColor(255, 255, 255)) << "帽沿伸过了自己的半径：补齐的是个方块而不是圆头";
}

/**
 * @brief 钉住橡皮擦的椭圆档：单点落笔的印子从方块换成圆
 * @details 实心黑板 (50,20)-(350,80) 上点两下：方档的印子盖到 (140,70)（斜角偏 20、20，
 *          仍在 24 的方形半径内），圆档的印子在 (300,70)（同样的偏移，但在圆外）不该到——
 *          两个探点取同样的斜角偏移，只有一个「方 vs 圆」能解释两边的差别。
 */
TEST_F(AnnotationFixture, EraserEllipseRoundsTheSinglePointDot)
{
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 2}).has_value());
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Rectangle).has_value());
    m_engine.beginStroke(QPoint(50, 20));
    m_engine.moveStroke(QPoint(350, 80));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    ASSERT_EQ(m_engine.exportImage().pixelColor(300, 70), QColor(0, 0, 0)) << "靶子不对：黑板没画上";

    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Eraser).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .elliptical = false}).has_value());
    m_engine.beginStroke(QPoint(120, 50));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(140, 70), QColor(255, 255, 255)) << "方档的印子没盖到斜角上";

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .elliptical = true}).has_value());
    m_engine.beginStroke(QPoint(280, 50));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    const auto exported = m_engine.exportImage();
    EXPECT_EQ(exported.pixelColor(280, 50), QColor(255, 255, 255)) << "圆档的印子连中心都没擦出来";
    EXPECT_EQ(exported.pixelColor(300, 70), QColor(0, 0, 0)) << "圆档的印子盖到了圆外的斜角上";
}

/**
 * @brief 钉住橡皮擦笔画的方档：端帽是方块，斜角上要擦到；圆档同一斜角偏移在圆外
 * @details 黑板 (50,10)-(350,90) 上竖擦两笔（线宽 10 的橡皮是 60 宽、半宽 30）：方档那一笔的
 *          端帽是 90..150 × 10..100 的方块，(148,25) 距竖直中线 28、在方块的角里；
 *          圆档那一笔同样的斜角偏移 (28,15) 距端点 31.8 已在 30 之外，同一格该原样留着黑。
 */
TEST_F(AnnotationFixture, EraserSquareStrokeCoversTheEndSquareCorners)
{
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 10, .fontSize = 16, .fillStyle = 2}).has_value());
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Rectangle).has_value());
    m_engine.beginStroke(QPoint(50, 10));
    m_engine.moveStroke(QPoint(350, 90));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    ASSERT_EQ(m_engine.exportImage().pixelColor(148, 25), QColor(0, 0, 0)) << "靶子不对：黑板没画上";

    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Eraser).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 10, .fontSize = 16, .fillStyle = 0, .elliptical = false}).has_value());
    m_engine.beginStroke(QPoint(120, 40));
    m_engine.moveStroke(QPoint(120, 70));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(148, 25), QColor(255, 255, 255)) << "方档端帽的斜角上没擦到：笔画两头还是圆头";

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 10, .fontSize = 16, .fillStyle = 0, .elliptical = true}).has_value());
    m_engine.beginStroke(QPoint(220, 40));
    m_engine.moveStroke(QPoint(220, 70));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    const auto exported = m_engine.exportImage();
    EXPECT_EQ(exported.pixelColor(220, 50), QColor(255, 255, 255)) << "圆档这一笔连中心都没擦出来";
    EXPECT_EQ(exported.pixelColor(248, 25), QColor(0, 0, 0)) << "圆档在圆外的斜角上也擦了：两档没差别";
}

/**
 * @brief 钉住插图框的位置算法：默认摆右侧上边对齐，右边放不下翻左侧，上下越界夹回画布内
 */
TEST(MagnifierLayout, PlacesTheInsetBesideTheSourceAndFlipsAtTheEdge)
{
    const QSize canvas{400, 200};

    // 右侧放得下：源框 (100,60)-(139,99)，插图 ×2 是 80×80，摆在右边隔一个间隙
    const auto right = magnifierInsetRectFor(QRect(100, 60, 40, 40), canvas);
    EXPECT_EQ(right, QRect(139 + 1 + kMagnifierGap, 60, 80, 80));

    // 右边放不下：源框贴右边缘，翻到左侧
    const auto flipped = magnifierInsetRectFor(QRect(330, 60, 40, 40), canvas);
    EXPECT_EQ(flipped, QRect(330 - kMagnifierGap - 80, 60, 80, 80));

    // 上下越界：夹回画布内（插图下边不探出画布底）
    const auto clamped = magnifierInsetRectFor(QRect(100, 180, 40, 40), canvas);
    EXPECT_EQ(clamped.top(), canvas.height() - 80);

    // 两侧都放不下：夹在 0 上允许与源框重叠，不把插图推到画布外
    const auto overlapping = magnifierInsetRectFor(QRect(100, 60, 300, 40), canvas);
    EXPECT_EQ(overlapping.left(), 0);
    EXPECT_EQ(overlapping.width(), 600);
}

/**
 * @brief 钉住放大镜：插图里是源框的 2 倍放大，源框内容只被围一圈虚线、像素没被动
 * @details 源框 (100,96)-(120,104) 横跨 y=100 分界线（上白下黑）。插图 42×18 摆在右侧
 *          (133,96)：源框第 4 行是第一行黑，放大 2 倍后是插图的第 8 行起。
 */
TEST_F(AnnotationFixture, MagnifierEnlargesTheSourceBesideIt)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Magnifier).has_value());
    m_engine.beginStroke(QPoint(100, 96));
    m_engine.moveStroke(QPoint(120, 104));
    const auto settled = m_engine.endStroke();
    ASSERT_TRUE(settled.has_value()) << settled.error().message;

    const auto drawn = m_engine.exportImage();
    EXPECT_EQ(drawn.pixelColor(154, 100), QColor(255, 255, 255)) << "插图上半没画出源框的白段";
    EXPECT_EQ(drawn.pixelColor(154, 110), QColor(0, 0, 0)) << "插图下半没画出源框的黑段";

    // 源框里那两个像素没被动过：放大镜是一面镜子，不改镜子照的那块
    EXPECT_EQ(drawn.pixelColor(110, 98), QColor(255, 255, 255)) << "源框里的白被插图动了";
    EXPECT_EQ(drawn.pixelColor(110, 102), QColor(0, 0, 0)) << "源框里的黑被插图动了";

    // 源框围了一圈虚线：上边那一带该出现图形色（默认红）的像素——虚线有断口，按整条计数
    int outlinePixels = 0;
    for (int x = 100; x <= 120; ++x)
    {
        for (int y = 95; y <= 97; ++y)
        {
            const auto pixel = drawn.pixelColor(x, y);
            if (pixel.red() > 150 && pixel.green() < 120 && pixel.blue() < 120)
            {
                ++outlinePixels;
            }
        }
    }
    EXPECT_GT(outlinePixels, 0) << "源框没围出虚线：看不出放大的是哪块";

    // 命中与选中框只看源框：插图是展示件，不单独命中
    EXPECT_TRUE(m_engine.selectionAt(QPoint(110, 100)).has_value());
    EXPECT_FALSE(m_engine.selectionAt(QPoint(154, 110)).has_value()) << "插图被当成了独立可点的对象";
}

/**
 * @brief 钉住放大镜照的是下层已画完的画面：下方的色块会出现在插图里，不会照出未遮挡的原始像素
 * @details 源框 (100,20)-(140,60) 原本是白底；先在其下画一块实心红色矩形，再建放大镜覆盖同一块。
 *          插图中心必须是红色——若仍从原始底图采样，那里会是白色。
 */
TEST_F(AnnotationFixture, MagnifierSamplesWhatIsUnderneathNotTheBareSource)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Rectangle).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 3, .fontSize = 16, .fillStyle = 2}).has_value());
    m_engine.beginStroke(QPoint(100, 20));
    m_engine.moveStroke(QPoint(140, 60));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Magnifier).has_value());
    m_engine.beginStroke(QPoint(100, 20));
    m_engine.moveStroke(QPoint(140, 60));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    const auto inset = magnifierInsetRectFor(QRect{100, 20, 40, 40}, QSize{400, 200});
    const auto pixel = m_engine.exportImage().pixelColor(inset.center());
    EXPECT_EQ(pixel, QColor(255, 0, 0)) << "插图照出了原始白底，绕过了下层的遮挡";
}

/**
 * @brief 钉住折线在途只给自己接预览尾巴：旧折线不会都被接上一段到当前光标
 * @details 第一条折线落定后，起第二条并移动预览点；若判据只认 m_previewValid，
 *          已落定那条会被接上一条到预览点的线，导出图里 (220,95) 就会变红。
 */
TEST_F(AnnotationFixture, PendingPolylinePreviewOnlyAppliesToTheShapeBeingDrawn)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Polyline).has_value());
    m_engine.beginStroke(QPoint(40, 40));
    m_engine.beginStroke(QPoint(140, 40));
    ASSERT_TRUE(m_engine.finishPendingStroke().has_value());

    m_engine.beginStroke(QPoint(40, 150));
    m_engine.beginStroke(QPoint(60, 150));
    m_engine.moveStroke(QPoint(300, 150));

    const auto exported = m_engine.exportImage();
    EXPECT_EQ(exported.pixelColor(220, 95), QColor(255, 255, 255)) << "旧折线被接上了当前预览点的尾巴";
    EXPECT_NE(exported.pixelColor(50, 150), QColor(255, 255, 255)) << "新折线的预览段没画出来";
}

/**
 * @brief 钉住高亮的笔迹比普通画笔宽，容差同步放宽
 */
TEST_F(AnnotationFixture, HighlightIsWiderThanThePen)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Highlight).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 255, 0), .lineWidth = 3, .fontSize = 16, .fillStyle = 0}).has_value());
    m_engine.beginStroke(QPoint(20, 20));
    m_engine.moveStroke(QPoint(20, 120));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    EXPECT_TRUE(m_engine.selectionAt(QPoint(20, 70)).has_value());
    EXPECT_TRUE(m_engine.selectionAt(QPoint(28, 70)).has_value()) << "高亮的宽带子外侧点不中，容差没跟着宽度放宽";
}

/**
 * @brief 钉住高亮透明度记在每条图形自己身上：黑底上「颜色 × 透明度」就是直接的读数
 * @details 底图下半是黑的，黄 (255,255,0) 按 alpha 压上去，合成结果的红绿通道就是 alpha 值：
 *          60 一档留 (60,60,0)，170 一档留 (170,170,0)。两笔同框、档各不同，互不串档。
 */
TEST_F(AnnotationFixture, HighlightOpacityFollowsEachShape)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Highlight).has_value());

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 255, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .highlightAlpha = 60}).has_value());
    m_engine.beginStroke(QPoint(20, 130));
    m_engine.moveStroke(QPoint(180, 130));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(100, 130), QColor(60, 60, 0)) << "轻档在黑底上的读数不是 60";

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 255, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .highlightAlpha = 170}).has_value());
    m_engine.beginStroke(QPoint(20, 160));
    m_engine.moveStroke(QPoint(180, 160));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(100, 160), QColor(170, 170, 0)) << "重档在黑底上的读数不是 170";
}

/**
 * @brief 钉住高亮单点落笔也留下可见圆点：否则会生成一条看不见却可选可撤的幽灵图形
 */
TEST_F(AnnotationFixture, SinglePointHighlightPaintsADot)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Highlight).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 255, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .highlightAlpha = 170}).has_value());
    m_engine.beginStroke(QPoint(100, 150));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    EXPECT_EQ(m_engine.exportImage().pixelColor(100, 150), QColor(170, 170, 0)) << "单点高亮没有画出可见圆点";
}

/**
 * @brief 钉住粗体：同一串字按粗体画出来的墨点明显多过常规档
 * @details 墨点数这条判据在字体与平台之间都成立：粗体的笔画更厚，非底色像素必然更多。
 *          两串 MM 同字号画在上下两块互不重叠的白区里（底图 y=100 以下是黑的，取样块都留了余量），
 *          只比计数不比位置。
 */
TEST_F(AnnotationFixture, TextBoldDoublesTheInk)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Text).has_value());

    const auto inkCount = [this](const QRect &box)
    {
        const QImage drawn = m_engine.exportImage();
        int          ink   = 0;
        for (int y = box.top(); y <= box.bottom(); ++y)
        {
            for (int x = box.left(); x <= box.right(); ++x)
            {
                if (drawn.pixelColor(x, y) != QColor(255, 255, 255))
                {
                    ++ink;
                }
            }
        }
        return ink;
    };

    // 常规档
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 20, .fillStyle = 0}).has_value());
    m_engine.beginStroke(QPoint(20, 35));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("MMMM")).has_value());
    ASSERT_TRUE(m_engine.endStroke().has_value());

    // 粗体档
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 20, .fillStyle = 0, .textBold = true}).has_value());
    m_engine.beginStroke(QPoint(20, 85));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("MMMM")).has_value());
    ASSERT_TRUE(m_engine.endStroke().has_value());

    const auto regularInk = inkCount(QRect(10, 10, 380, 45));
    const auto boldInk    = inkCount(QRect(10, 60, 380, 39));
    EXPECT_GT(regularInk, 0) << "常规档一个字都没画出来，后面的对照就没有意义";
    EXPECT_GT(boldInk, regularInk) << "粗体的墨点没有多过常规档，粗体没生效";
}

/**
 * @brief 钉住斜体：同一根竖笔画斜体档的顶端比底端更靠右，常规档上下基本对齐
 * @details 只比「最上一行墨点」与「最下一行墨点」的左端差值：字体是否真有斜体变体、
 *          平台合成斜体的倾角差几像素，都不影响这条相对比较。取大写字 H——左竖笔画的
 *          上下端各自代表整字的倾倒方向。
 */
TEST_F(AnnotationFixture, TextItalicLeansTheStem)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Text).has_value());

    // 最上与最下一行墨点的左端之差：斜体为正（上端更靠右），常规应近似 0
    const auto leanOf = [this](const QRect &box)
    {
        const QImage drawn   = m_engine.exportImage();
        int          topX    = -1;
        int          bottomX = -1;
        for (int y = box.top(); y <= box.bottom(); ++y)
        {
            for (int x = box.left(); x <= box.right(); ++x)
            {
                if (drawn.pixelColor(x, y) == QColor(255, 255, 255))
                {
                    continue;
                }
                if (topX < 0)
                {
                    topX = x;
                }
                bottomX = x;
                break;
            }
        }
        return topX < 0 || bottomX < 0 ? 0 : topX - bottomX;
    };

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 24, .fillStyle = 0}).has_value());
    m_engine.beginStroke(QPoint(30, 40));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("H")).has_value());
    ASSERT_TRUE(m_engine.endStroke().has_value());

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 24, .fillStyle = 0, .textItalic = true}).has_value());
    m_engine.beginStroke(QPoint(30, 85));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("H")).has_value());
    ASSERT_TRUE(m_engine.endStroke().has_value());

    const auto regularLean = leanOf(QRect(20, 10, 120, 48));
    const auto italicLean  = leanOf(QRect(20, 55, 120, 44));
    EXPECT_LE(std::abs(regularLean), 2) << "常规档的竖笔画就歪了，先查取样框是不是切到了别的墨";
    EXPECT_GT(italicLean, regularLean + 2) << "斜体档的笔画没有向右倾倒，斜体没生效";
}

/**
 * @brief 钉住字体族：换一个家族，同一串字的渲染就该变
 * @details 家族名从本机字体库里现取两个，再把两族渲染逐像素比对——写死家族名会在别的
 *          机器上落到同一个替代字体上，判据假绿。两族量出来一样宽的少见情形按跳过处理，
 *          那是这台机器没有可判的差，不是被测代码的问题。
 */
TEST_F(AnnotationFixture, TextFamilyChangesTheGlyphs)
{
    const auto families = QFontDatabase::families();
    ASSERT_GE(families.size(), 2) << "这台机器只有一个字体家族，换族无从验起";
    const QString first = families.first();
    QString       second;
    for (const auto &family: families)
    {
        if (family != first)
        {
            second = family;
            break;
        }
    }

    QFont probe;
    probe.setPointSize(24);
    probe.setFamily(first);
    const auto firstAdvance = QFontMetricsF(probe).horizontalAdvance(QStringLiteral("HWM"));
    probe.setFamily(second);
    if (qFuzzyCompare(firstAdvance, QFontMetricsF(probe).horizontalAdvance(QStringLiteral("HWM"))))
    {
        GTEST_SKIP() << "本机两族量『HWM』一样宽，没有可判的差";
    }

    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Text).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 20, .fillStyle = 0, .fontFamily = first}).has_value());
    m_engine.beginStroke(QPoint(20, 35));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("HWM")).has_value());
    ASSERT_TRUE(m_engine.endStroke().has_value());

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 20, .fillStyle = 0, .fontFamily = second}).has_value());
    m_engine.beginStroke(QPoint(20, 85));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("HWM")).has_value());
    ASSERT_TRUE(m_engine.endStroke().has_value());

    // 两串字同字号同列起画、只差一个家族：逐像素比「上下相隔 50 行」的两块，有差即证明家族生效
    const QImage drawn = m_engine.exportImage();
    int          diff  = 0;
    for (int y = 10; y <= 44; ++y)
    {
        for (int x = 20; x <= 180; ++x)
        {
            if (drawn.pixelColor(x, y) != drawn.pixelColor(x, y + 50))
            {
                ++diff;
            }
        }
    }
    EXPECT_GT(diff, 0) << "两个家族画出来的字逐像素一致，字体族没生效";
}

/**
 * @brief 钉住描边：深字在杂底上围出一圈反色轮廓
 * @details 底图下半是黑的，红字（亮度过半判为深色）的描边取白——黑底上「白像素」这一格
 *          只有描边画得出来：不打描边时，红字压黑底任何混合都到不了三通道全高。
 */
TEST_F(AnnotationFixture, TextOutlineHalosTheGlyphs)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Text).has_value());

    const auto brightCount = [this](const QRect &box)
    {
        const QImage drawn  = m_engine.exportImage();
        int          bright = 0;
        for (int y = box.top(); y <= box.bottom(); ++y)
        {
            for (int x = box.left(); x <= box.right(); ++x)
            {
                const auto pixel = drawn.pixelColor(x, y);
                if (pixel.red() > 200 && pixel.green() > 200 && pixel.blue() > 200)
                {
                    ++bright;
                }
            }
        }
        return bright;
    };

    // 常规档：黑底红字，没有白
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 32, .fillStyle = 0}).has_value());
    m_engine.beginStroke(QPoint(20, 150));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("H")).has_value());
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_EQ(brightCount(QRect(10, 105, 130, 70)), 0) << "不打描边时黑底上出了白像素，后面的对照就没基准";

    // 描边档：字形外围一圈白
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 32, .fillStyle = 0, .textOutline = true}).has_value());
    m_engine.beginStroke(QPoint(20, 150));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("H")).has_value());
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_GT(brightCount(QRect(10, 105, 130, 70)), 0) << "描边没有围出反色轮廓";
}

/**
 * @brief 钉住文字描边色档：自动档取反差色（红字得白轮廓），切到黑档轮廓就换成黑的
 * @details 画布上半是白的：红字的自动描边取白、在白底上等于隐形；切到黑档，字形一圈
 *          立刻出现「深色像素」——同一条字形路径只差描边颜色这一格。
 */
TEST_F(AnnotationFixture, TextStrokeColorFollowsEachShape)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Text).has_value());

    const auto darkCount = [this](const QRect &box)
    {
        const QImage drawn = m_engine.exportImage();
        int          dark  = 0;
        for (int y = box.top(); y <= box.bottom(); ++y)
        {
            for (int x = box.left(); x <= box.right(); ++x)
            {
                if (drawn.pixelColor(x, y).lightness() < 100)
                {
                    ++dark;
                }
            }
        }
        return dark;
    };

    // 自动档：白轮廓压在白底上，窗口里不该有深色像素（红字本身亮度 128 也够不着这条判据）
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 32, .fillStyle = 0, .textOutline = true}).has_value());
    m_engine.beginStroke(QPoint(20, 60));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("H")).has_value());
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_EQ(darkCount(QRect(10, 10, 120, 80)), 0) << "自动档的白轮廓不该出现深色像素，后面的对照没有基准";

    // 黑档：同一字形、同一条描边路径，只换颜色档
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 32, .fillStyle = 0, .textOutline = true, .textStrokeColorStep = 2})
                        .has_value());
    m_engine.beginStroke(QPoint(160, 60));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("H")).has_value());
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_GT(darkCount(QRect(150, 10, 120, 80)), 0) << "黑档的轮廓没出现：描边色档没落到画上";
}

/**
 * @brief 钉住底板：字形后面垫一块反色的半透明圆角板
 * @details 红字（深色）的底板取白、透明度 200/255：黑底上白板叠出来是 (200,200,200)，
 *          取样点放在字形左侧的留白带里（板比字形框每边多出 8 像素），不在字上也不在板外。
 */
TEST_F(AnnotationFixture, TextBackgroundPlatesTheGlyphs)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Text).has_value());

    // 常规档：留白带是黑底本色
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 32, .fillStyle = 0}).has_value());
    m_engine.beginStroke(QPoint(30, 150));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("H")).has_value());
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(26, 150), QColor(0, 0, 0)) << "没开底板时留白带该是黑底";

    // 底板档：同一个点在板内，是白 200 叠黑的结果
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 32, .fillStyle = 0, .textBackground = true}).has_value());
    m_engine.beginStroke(QPoint(30, 150));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("H")).has_value());
    ASSERT_TRUE(m_engine.endStroke().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(26, 150), QColor(200, 200, 200)) << "底板没垫到字形左侧的留白带里";
}

/**
 * @brief 钉住描边粗细那一档真的改变轮廓厚度，且默认档与旧的写死值同解
 * @details 靶子取「白字 + 指定黑描边」压在白底那一半上：字身与底同色（数不出来），
 *          黑描边的内半边随后被白字盖住，剩下的只有露在字外的那一圈——于是「暗像素数」量的就是轮廓厚度本身。
 *          三档要严格递增，而第四处不写档号（走默认那一档）要与「中」逐个数相同——这条兜住「新加一档把起点挪走了」。
 */
TEST_F(AnnotationFixture, TextOutlineWidthFollowsTheStep)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Text).has_value());

    const auto darkCount = [this](const QRect &box)
    {
        const QImage drawn = m_engine.exportImage();
        int          count{};
        for (int y = box.top(); y <= box.bottom(); ++y)
        {
            for (int x = box.left(); x <= box.right(); ++x)
            {
                if (drawn.pixelColor(x, y).lightness() < 100)
                {
                    ++count;
                }
            }
        }
        return count;
    };

    // step 传 -1 表示「这一档不写、走默认」：默认值与显式中档要交出同一个数
    const auto drawAt = [this](const int x, const int step)
    {
        auto parameters = PenParameters{.color = QColor(255, 255, 255), .lineWidth = 4, .fontSize = 32, .fillStyle = 0, .textOutline = true, .textStrokeColorStep = 2};
        if (step >= 0)
        {
            parameters.textOutlineWidthStep = step;
        }
        ASSERT_TRUE(m_engine.setPenParameters(parameters).has_value());
        m_engine.beginStroke(QPoint(x, 60));
        ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("H")).has_value());
        ASSERT_TRUE(m_engine.endStroke().has_value());
    };

    drawAt(30, 0);
    const auto thin = darkCount({QPoint(18, 25), QPoint(66, 72)});
    drawAt(110, 1);
    const auto middle = darkCount({QPoint(98, 25), QPoint(146, 72)});
    drawAt(190, 2);
    const auto wide = darkCount({QPoint(178, 25), QPoint(226, 72)});
    drawAt(270, -1);
    const auto fromDefault = darkCount({QPoint(258, 25), QPoint(306, 72)});

    EXPECT_GT(middle, thin) << "中档比细档还薄，粗细档没落到画上";
    EXPECT_GT(wide, middle) << "粗档比中档还薄，粗细档没落到画上";
    EXPECT_GT(thin, 0) << "一处轮廓都没画出来，上面的递增是在比零";
    EXPECT_EQ(fromDefault, middle) << "默认档不再是旧的写死值，老图样重画会换个厚度";
}

/**
 * @brief 钉住底板色四档各自取哪一色，其中「用标注色」那一档把字身换成反差色
 * @details 取样点放在字形左侧的留白带（板比字框每边多出 8 像素）。板是不透明 200/255 的实底，叠出来的数能手算：
 *          白 200 压黑 = (200,200,200)、黑 200 压白 = 255×(1−200/255) = (55,55,55)。
 *          自动档跟着字色走：白字的自动档取黑，所以「白字 + 白档」与「白字 + 自动」在带上分别是 (200,200,200) 与全黑，
 *          这一对照同时钉住「指定色没被自动档顶掉」。最后一档还要看字身：板用了形状自己的色时字必须翻成反差色，
 *          否则字压在同色板上等于不存在——判据是板里没有一处纯白（字身已换成黑）。
 */
TEST_F(AnnotationFixture, TextPlateColorFollowsTheStep)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Text).has_value());

    const auto plateAt = [this](const QPoint &position, const QColor &color, const int step)
    {
        ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = color, .lineWidth = 4, .fontSize = 32, .fillStyle = 0, .textBackground = true, .textPlateColorStep = step})
                            .has_value());
        m_engine.beginStroke(position);
        ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("H")).has_value());
        ASSERT_TRUE(m_engine.endStroke().has_value());
    };

    // 自动档 × 白字：反差取黑，压在黑底上看不出来
    plateAt(QPoint(30, 150), QColor(255, 255, 255), 0);
    EXPECT_EQ(m_engine.exportImage().pixelColor(26, 150), QColor(0, 0, 0)) << "白字的自动档底板该取黑";

    // 白档：同一点变成白 200 叠黑
    plateAt(QPoint(110, 150), QColor(255, 255, 255), 1);
    EXPECT_EQ(m_engine.exportImage().pixelColor(106, 150), QColor(200, 200, 200)) << "白档没把指定色交出去";

    // 黑档 × 红字画在白底半幅：黑 200 叠白
    plateAt(QPoint(190, 60), QColor(255, 0, 0), 2);
    EXPECT_EQ(m_engine.exportImage().pixelColor(186, 60), QColor(55, 55, 55)) << "黑档的板压不出手算的那个数";

    // 形状色档：板是白 200（与白档同数，差别在字身），字身翻成黑
    plateAt(QPoint(270, 150), QColor(255, 255, 255), 3);
    EXPECT_EQ(m_engine.exportImage().pixelColor(266, 150), QColor(200, 200, 200)) << "形状色档没把这一支色垫到底下";

    const QImage drawn = m_engine.exportImage();
    int          whiteOnPlate{};
    for (int y = 118; y <= 155; ++y)
    {
        for (int x = 262; x <= 312; ++x)
        {
            if (drawn.pixelColor(x, y) == QColor(255, 255, 255))
            {
                ++whiteOnPlate;
            }
        }
    }
    EXPECT_EQ(whiteOnPlate, 0) << "底板用了形状自己的色却没把字身换成反差色，字压在同色板上看不见";
}

/**
 * @brief 钉住文字外接框的锚点与画字同解：position 是基线，框要盖住字、不许整框压在字底下
 * @details 渲染探针核过：position.y=60、字号 24 时墨迹在 [35,59]——postion 是基线。
 *          框顶须从基线往上退一个 ascent（约 0.9 字号），基线须落在框内。按左上角估的老写法
 *          框顶就在基线上，整框悬在字下面约一行，这条就是那处缺陷的回归判据。
 */
TEST_F(AnnotationFixture, TextSelectionBoxRidesTheBaseline)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Text).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 24, .fillStyle = 0}).has_value());
    m_engine.beginStroke(QPoint(40, 60));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("H")).has_value());
    const auto committed = m_engine.endStroke();
    ASSERT_TRUE(committed.has_value()) << committed.error().message;

    // 墨迹行范围：判定框要把字整个盖住
    const QImage drawn       = m_engine.exportImage();
    int          firstInkRow = -1;
    int          lastInkRow  = -1;
    for (int y = 0; y < 100; ++y)
    {
        for (int x = 30; x < 160; ++x)
        {
            if (drawn.pixelColor(x, y) != QColor(255, 255, 255))
            {
                if (firstInkRow < 0)
                {
                    firstInkRow = y;
                }
                lastInkRow = y;
                break;
            }
        }
    }
    ASSERT_GE(firstInkRow, 0) << "字没画出来，判定框无从比";

    ASSERT_TRUE(m_engine.select(*committed).has_value());
    const auto bounds = m_engine.selectionBounds();
    ASSERT_TRUE(bounds.has_value()) << "选中了却拿不到外接框";
    EXPECT_LT(bounds->top(), firstInkRow) << "框顶在墨迹之下，整框压在字底下";
    EXPECT_LE(bounds->top(), 60 - static_cast<int>(24 * 0.6)) << "框顶距基线的退让不足大半个字号，锚点还是按左上角算的";
    EXPECT_GE(bounds->bottom(), lastInkRow) << "框没盖住字的底边";
    EXPECT_EQ(bounds->left(), 40) << "框左沿没落在 position.x 上";
}

/**
 * @brief 钉住多行：第二行照画不误，外接框按行数长高、且盖得住两行
 * @details 单行时代画与量都只铺一行（高 = 一行的 metrics.height()），多行内容会被截掉下半截。
 *          这里在同一基线上并排画一条单行与一条两行：框高必须高过单行那条，且第二行的墨
 *          只能出现在单行框底之下——两处判据合起来同时钉住「量」与「画」，只修一处都过不去。
 */
TEST_F(AnnotationFixture, TextPlotsEveryLineAndTheBoxCoversThem)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Text).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 20, .fillStyle = 0}).has_value());

    // 单行那条在左边：先把它的框底量下来，当作「一行到得了哪」的基准
    m_engine.beginStroke(QPoint(20, 40));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("AB")).has_value());
    const auto single = m_engine.endStroke();
    ASSERT_TRUE(single.has_value()) << single.error().message;
    ASSERT_TRUE(m_engine.select(*single).has_value());
    const auto singleBounds = m_engine.selectionBounds();
    ASSERT_TRUE(singleBounds.has_value());

    // 两行那条在右边，与单行那条同一条首行基线
    m_engine.beginStroke(QPoint(220, 40));
    ASSERT_TRUE(m_engine.setPendingText(QStringLiteral("AB\nCD")).has_value());
    const auto multi = m_engine.endStroke();
    ASSERT_TRUE(multi.has_value()) << multi.error().message;
    ASSERT_TRUE(m_engine.select(*multi).has_value());
    const auto multiBounds = m_engine.selectionBounds();
    ASSERT_TRUE(multiBounds.has_value());

    EXPECT_GT(multiBounds->height(), singleBounds->height()) << "外接框还是单行的高，第二行落在框外";

    // 两行那条的列里数墨：只数单行框底之下的部分（画布 y=100 以下换成黑底，别数进去）
    const QImage drawn = m_engine.exportImage();
    const QRect  column(210, singleBounds->bottom() + 1, 180, 95 - singleBounds->bottom());
    int          ink     = 0;
    int          deepest = -1;
    for (int y = column.top(); y <= column.bottom(); ++y)
    {
        for (int x = column.left(); x <= column.right(); ++x)
        {
            if (drawn.pixelColor(x, y) != QColor(255, 255, 255))
            {
                ++ink;
                deepest = y;
                break; // 每行只认第一个墨点：这里只关心「有没有」与「最深到哪」
            }
        }
    }
    EXPECT_GT(ink, 0) << "第二行一个字都没画出来（或两行叠成了一行）";
    EXPECT_GE(multiBounds->bottom(), deepest) << "框没盖住第二行的墨";
}

/**
 * @brief 钉住圆角矩形：四角被切掉，四边中段照旧
 * @details 同一个方块画两遍（直角 / 圆角，线宽 4）：角上一格（离框沿 1 像素）直角档压在描边上，
 *          圆角档那里已经被切掉了；两边中段两档都有墨——少了后一条，「什么都没画」也会绿。
 */
TEST_F(AnnotationFixture, RoundedRectCutsTheCornersButKeepsTheSides)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Rectangle).has_value());

    const auto drawBoxOfStyle = [this](const bool rounded, const QRect &rect)
    {
        ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .roundedRect = rounded}).has_value());
        m_engine.beginStroke(rect.topLeft());
        m_engine.moveStroke(rect.bottomRight());
        const auto committed = m_engine.endStroke();
        ASSERT_TRUE(committed.has_value()) << committed.error().message;
    };

    drawBoxOfStyle(false, QRect(20, 20, 60, 60)); // 直角
    drawBoxOfStyle(true, QRect(140, 20, 60, 60)); // 圆角

    // 判据取「墨的深浅」而不是「是不是纯白」：探点离圆角弧只有一像素出头，
    // 弧外那一圈会吃进抗锯齿的浅灰（实测 245），按纯白判会把正确的圆角读成没切
    const QImage drawn = m_engine.exportImage();
    EXPECT_LT(drawn.pixelColor(21, 21).lightness(), 100) << "直角档的角上没有墨，后面的对照没有基准";
    EXPECT_GT(drawn.pixelColor(141, 21).lightness(), 200) << "圆角档的角没被切掉";
    EXPECT_LT(drawn.pixelColor(50, 21).lightness(), 100) << "直角档的上边中段没画出来";
    EXPECT_LT(drawn.pixelColor(170, 21).lightness(), 100) << "圆角档的上边中段没画出来";
}

/**
 * @brief 钉住大半径下圆角矩形的转角按连续曲率提前收平，而不是圆弧一路下探
 * @details 60px 的小方块上两条路径的轮廓只差不到半像素，采不出差别；400px 时平滑度进到 0.85，
 *          过渡段沿上边拉长，离角 60px 的截面上描边中心比圆弧低约 1.75px。
 *          (80,23) 在连续曲率的描边上（线宽 4，整行压在笔画里）；圆弧路径的描边外沿只到
 *          y≈23.01，同一行几乎全白。旁边并排画一条平滑度 0 的圆弧对照，两处读数必须分开：
 *          差别来自平滑度，而不是采样点的漂移。
 */
TEST_F(AnnotationFixture, RoundedRectCornerJoinsTheEdgeWithContinuousCurvature)
{
    constexpr int kSide = 400;

    QImage canvas(kSide + 40, kSide + 40, QImage::Format_ARGB32_Premultiplied);
    canvas.fill(Qt::white);

    AnnotationShape shape;
    shape.rect        = QRect(20, 20, kSide, kSide);
    shape.roundedRect = true;
    shape.color       = QColor(0, 0, 0);
    shape.lineWidth   = 4;

    RectangleTool tool;
    tool.insertShape(0, shape);
    {
        QPainter painter(&canvas);
        // 与 AnnotationEngine::exportImage 同一渲染档：生产路径开着抗锯齿，用例关着就采不到真实覆盖
        painter.setRenderHint(QPainter::Antialiasing, true);
        tool.paintShapeAt(0, painter, PaintContext{canvas, 1.0});
    }

    // 对照：同样的矩形与画笔，只把平滑度归零，就是旧的圆弧圆角
    QImage circular(kSide + 40, kSide + 40, QImage::Format_ARGB32_Premultiplied);
    circular.fill(Qt::white);
    {
        QPainter painter(&circular);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(QPen{QColor(0, 0, 0), 4.0, Qt::SolidLine, Qt::RoundCap});
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(GyanisScribe::Core::continuousCornerPath(QRectF{shape.rect}, GyanisScribe::Core::CornerShape{72.0, 0.0}));
    }

    // 角被切掉、上边中段有墨：与 60px 用例同一条语义，这里只补大半径下的转角走向
    EXPECT_GT(canvas.pixelColor(21, 21).lightness(), 200) << "圆角档的角没被切掉";
    EXPECT_LT(canvas.pixelColor(220, 21).lightness(), 100) << "圆角档的上边中段没画出来";
    EXPECT_LT(canvas.pixelColor(80, 23).lightness(), 100) << "转角还是圆弧，连续曲率的描边没落到画上";
    EXPECT_GT(circular.pixelColor(80, 23).lightness(), 200) << "对照圆弧在同一像素上也压着墨，这个采样点分不出两种曲率";
}

/**
 * @brief 钉住线型三档：实线连成一条，虚线断开，点线断得更碎
 * @details 三条等长的横线各取同一段量墨点数：实线铺满、虚线按 Qt 的 (4,2)×线宽 断、
 *          点线按 (1,2)×线宽 断——三段读数严格递减，任何一档没生效都会并到相邻那一档上。
 */
TEST_F(AnnotationFixture, LineStyleDividesSolidDashAndDot)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Line).has_value());

    const auto drawLineOfStyle = [this](const int style, const int y)
    {
        ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .lineStyle = style}).has_value());
        m_engine.beginStroke(QPoint(20, y));
        m_engine.moveStroke(QPoint(180, y));
        const auto committed = m_engine.endStroke();
        ASSERT_TRUE(committed.has_value()) << committed.error().message;
    };

    drawLineOfStyle(0, 20); // 实线
    drawLineOfStyle(1, 50); // 虚线
    drawLineOfStyle(2, 80); // 点线

    const QImage drawn     = m_engine.exportImage();
    const auto   inkOfLine = [&drawn](const int y)
    {
        int ink = 0;
        for (int x = 20; x <= 180; ++x)
        {
            for (int dy = -4; dy <= 4; ++dy)
            {
                if (drawn.pixelColor(x, y + dy) != QColor(255, 255, 255))
                {
                    ++ink;
                    break;
                }
            }
        }
        return ink;
    };

    const int solid = inkOfLine(20);
    const int dash  = inkOfLine(50);
    const int dot   = inkOfLine(80);
    EXPECT_GT(solid, 150) << "实线没铺满，后面的对照没有基准";
    EXPECT_LT(dash, solid) << "线型没生效：虚线与实线一样满";
    EXPECT_GT(dash, 40) << "虚线的断口比 Qt 这一档该有的还多";
    EXPECT_LT(dot, dash) << "点线的断口没比虚线更碎";
    EXPECT_GT(dot, 10) << "点线几乎没画出来";
}

/**
 * @brief 钉住箭头头部三档款式的差别：实心有芯、空心透底、开口没有底边
 * @details 同一根箭头画三遍（白底、线宽 6、头长 3.5×6=21、张角 60°），两个探点把三档两两分开：
 *          轴线上离尖 12 像素那点——实心是芯（有墨）、空心是空的（透白）、开口是杆（有墨）；
 *          离尖 18、离轴 5 那点——实心与空心都有墨（前者是芯、后者正压在底边的笔画上），
 *          开口没有底边、又离杆与两翼的笔画各两像素以上，就是白的。
 *          两个读数合起来三档的取值组合两两不同：实心（墨，墨）、空心（白，墨）、开口（墨，白）。
 */
TEST_F(AnnotationFixture, ArrowHeadStylesDivideFilledHollowAndOpenWings)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Arrow).has_value());

    const auto drawArrowOfStyle = [this](const int style, const int y)
    {
        ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 6, .fontSize = 16, .fillStyle = 0, .arrowHeadStyle = style}).has_value());
        m_engine.beginStroke(QPoint(40, y));
        m_engine.moveStroke(QPoint(160, y));
        const auto committed = m_engine.endStroke();
        ASSERT_TRUE(committed.has_value()) << committed.error().message;
    };

    // 三档各画一条，错开 y；探点固定在同一列（尖在 x=160）
    drawArrowOfStyle(0, 25); // 实心
    drawArrowOfStyle(1, 55); // 空心
    drawArrowOfStyle(2, 85); // 开口

    const QImage drawn = m_engine.exportImage();
    const auto   inked = [&drawn](const int x, const int y) { return drawn.pixelColor(x, y) != QColor(255, 255, 255); };

    EXPECT_TRUE(inked(148, 25)) << "实心的头里没有芯";
    EXPECT_FALSE(inked(148, 55)) << "空心的头里还填着色（或两翼收得太窄把中间盖住了）";
    EXPECT_TRUE(inked(148, 85)) << "开口档在轴线上没有墨：杆没伸到尖上，或两翼没画出来";

    EXPECT_TRUE(inked(142, 30)) << "实心的底边一带没有墨";
    EXPECT_TRUE(inked(142, 60)) << "空心的底边笔画没画出来——空心不是「只有两翼」，底边也要在";
    EXPECT_FALSE(inked(142, 90)) << "开口档画出了底边：那是空心不是开口";

    // 开口档的两翼另点名一次：离尖 12、离轴 6.9（=12×tan30°）正落在翼上
    EXPECT_TRUE(inked(148, 85 + 7)) << "开口档少了一翼";
    EXPECT_TRUE(inked(148, 85 - 7)) << "开口档少了一翼";
}

/**
 * @brief 钉住箭头头部大小三档：头长随档位伸缩，杆与头是同一个倍数的产物
 * @details 同线宽（6）同款式（实心）画两条，只差大小档：小档头长 15（纵深 13）、大档头长 30（纵深 26）。
 *          在离尖 22 像素处纵切——小档那一条只剩杆（线宽 6，约 6-8 格），大档那一条连头的芯一起切到
 *          （半宽 22×tan30°≈12.7，约 25 格）。两个绝对值都随机器略有抖动，判的是「大档明显更宽」。
 */
TEST_F(AnnotationFixture, ArrowHeadScaleStretchesTheHead)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Arrow).has_value());

    const auto drawArrowOfScale = [this](const double scale, const int y)
    {
        ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 6, .fontSize = 16, .fillStyle = 0, .arrowHeadScale = scale}).has_value());
        m_engine.beginStroke(QPoint(40, y));
        m_engine.moveStroke(QPoint(160, y));
        const auto committed = m_engine.endStroke();
        ASSERT_TRUE(committed.has_value()) << committed.error().message;
    };

    drawArrowOfScale(2.5, 30); // 小
    drawArrowOfScale(5.0, 70); // 大

    const QImage drawn           = m_engine.exportImage();
    const auto   inkRowsInColumn = [&drawn](const int x, const int yCenter)
    {
        int rows = 0;
        for (int y = yCenter - 20; y <= yCenter + 20; ++y)
        {
            if (drawn.pixelColor(x, y) != QColor(255, 255, 255))
            {
                ++rows;
            }
        }
        return rows;
    };

    const int smallRows = inkRowsInColumn(138, 30);
    const int bigRows   = inkRowsInColumn(138, 70);
    EXPECT_GT(smallRows, 0) << "小档那一条在离尖 22 处连杆都没切到，后面的对照没有基准";
    EXPECT_GT(bigRows, smallRows * 2) << "大档的头没有明显更长：大小档没落在这个倍数上";
}

/**
 * @brief 钉住序号取号的位置：按当时的条数 +1，撤销一条后接着那个号走
 */
TEST(NumberToolTest, LabelFollowsTheCurrentShapeCount)
{
    NumberTool tool;

    tool.begin(QPoint(0, 0));
    const auto first = tool.end();
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->number, 1);
    EXPECT_EQ(first->text, QStringLiteral("1"));
    tool.insertShape(0, *first);

    tool.begin(QPoint(5, 5));
    const auto second = tool.end();
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(second->number, 2);
    tool.insertShape(1, *second);

    // 撤销一条再点：号该回到 2，而不是跳到 3 留下两个 3
    static_cast<void>(tool.takeShapeAt(1));
    tool.begin(QPoint(9, 9));
    const auto third = tool.end();
    ASSERT_TRUE(third.has_value());
    EXPECT_EQ(third->number, 2) << "取号用的是「一共点过几次」而不是「当前有几条」，撤销后会串号";
    EXPECT_EQ(third->text, QStringLiteral("2"));
    EXPECT_EQ(tool.kind(), GyanisScribe::Core::ToolKind::Number);
}

/**
 * @brief 钉住点名下一个号：从点名那个号连排，回到自动口径后按现有条数接上
 * @details 「归零」在这一版里就是回到自动口径——号本来就长在现有条数上，清掉点名值即可。
 */
TEST(NumberToolTest, NamedNextNumberRunsFromThereUntilReset)
{
    NumberTool tool;
    tool.setNextNumber(5);

    tool.begin(QPoint(0, 0));
    const auto first = tool.end();
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->number, 5) << "点名的号没落上去";
    tool.insertShape(0, *first);

    tool.begin(QPoint(5, 5));
    const auto second = tool.end();
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(second->number, 6) << "点名之后该接着往下走，而不是每张都落同一个号";
    tool.insertShape(1, *second);

    tool.clearNextNumber();
    EXPECT_EQ(tool.nextNumber(), 3) << "回到自动口径该按现有条数 +1";
    tool.begin(QPoint(9, 9));
    const auto third = tool.end();
    ASSERT_TRUE(third.has_value());
    EXPECT_EQ(third->number, 3) << "回到自动口径后没按现有条数接上";

    // 小于 1 的号夹到 1：号牌上写 0 或负数是没有意义的
    tool.setNextNumber(0);
    EXPECT_EQ(tool.nextNumber(), 1);
}

/**
 * @brief 钉住多组计数：每一组各自连排，条数与点名都各记各的
 */
TEST(NumberToolTest, GroupsCountIndependently)
{
    NumberTool tool;

    // 第 1 组两条：1、2
    tool.begin(QPoint(0, 0));
    const auto first = tool.end();
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->number, 1);
    EXPECT_EQ(first->numberGroup, 1);
    tool.insertShape(0, *first);
    tool.begin(QPoint(5, 5));
    const auto second = tool.end();
    ASSERT_TRUE(second.has_value());
    tool.insertShape(1, *second);

    // 切到第 2 组：从自己的 1 开始，不受第 1 组两条的影响
    tool.setNumberGroup(2);
    EXPECT_EQ(tool.numberGroup(), 2);
    EXPECT_EQ(tool.nextNumber(), 1) << "第 2 组该从自己的 1 开始";
    tool.begin(QPoint(9, 9));
    const auto otherGroup = tool.end();
    ASSERT_TRUE(otherGroup.has_value());
    EXPECT_EQ(otherGroup->number, 1);
    EXPECT_EQ(otherGroup->numberGroup, 2);
    tool.insertShape(2, *otherGroup);

    // 切回第 1 组：接着自己的 2 走（下一个是 3），第 2 组的条数不参与
    tool.setNumberGroup(1);
    EXPECT_EQ(tool.nextNumber(), 3) << "切回第 1 组没接着自己的条数走";

    // 点名也各记各的：第 2 组从 7 连排，第 1 组的自动计数不受牵连
    tool.setNumberGroup(2);
    tool.setNextNumber(7);
    tool.begin(QPoint(13, 13));
    const auto named = tool.end();
    ASSERT_TRUE(named.has_value());
    EXPECT_EQ(named->number, 7);
    tool.insertShape(3, *named);
    EXPECT_EQ(tool.nextNumber(), 8) << "第 2 组点名之后该接着往下走";
    tool.setNumberGroup(1);
    EXPECT_EQ(tool.nextNumber(), 3) << "第 2 组点名把第 1 组的号带歪了";

    // 组号越界夹回两端
    tool.setNumberGroup(9);
    EXPECT_EQ(tool.numberGroup(), kNumberGroupCount);
    tool.setNumberGroup(0);
    EXPECT_EQ(tool.numberGroup(), 1);
}

/**
 * @brief 钉住画笔的采样：重合点不入库，走过的每一步都入库
 */
TEST(PenToolTest, DropsDuplicateSamplesAndKeepsThePath)
{
    PenTool tool;
    tool.setActive(true);

    tool.begin(QPoint(10, 10));
    tool.update(QPoint(10, 10)); // 与起笔重合
    tool.update(QPoint(12, 11)); // 间距不足 2 像素
    tool.update(QPoint(40, 10));
    tool.update(QPoint(40, 35));

    const auto committed = tool.end();
    ASSERT_TRUE(committed.has_value());
    // 起笔 (10,10) + 三个跨过最小间距的采样点；与起笔重合的那一次 update 不该入库
    EXPECT_EQ(committed->points.size(), 4) << "采样条数不对，实际 " << committed->points.size();
    EXPECT_EQ(committed->points.front(), QPoint(10, 10));
    EXPECT_EQ(committed->points.back(), QPoint(40, 35));
    for (int index = 0; index + 1 < committed->points.size(); ++index)
    {
        EXPECT_NE(committed->points[index], committed->points[index + 1]) << "第 " << index << " 与下一个采样点重合，去重没生效";
    }
}

/**
 * @brief 钉住改样式只写三个样式字段，且越界两个方向都拒
 * @details 撤销「改样式」靠的就是这一条：位置、轨迹、文本必须原样留着，
 *          否则撤一次颜色会把图形挪走。越界不许回绕到末尾——那是把「没这条图形」当成「改最后一条」。
 */
TEST(PenToolRestyleTest, RestyleWritesOnlyTheStyleFields)
{
    PenTool tool;
    tool.setActive(true);

    tool.begin(QPoint(10, 10));
    tool.update(QPoint(40, 35));
    const auto committed = tool.end();
    ASSERT_TRUE(committed.has_value());
    tool.insertShape(0, *committed);

    ASSERT_TRUE(tool.restyleShapeAt(0, PenParameters{.color = QColor(0, 0, 255), .lineWidth = 8, .fontSize = 20, .fillStyle = 0}));
    const auto restyled = tool.shapeAt(0);
    EXPECT_EQ(restyled.color, QColor(0, 0, 255));
    EXPECT_EQ(restyled.lineWidth, 8);
    EXPECT_EQ(restyled.fontSize, 20);
    EXPECT_EQ(restyled.points, committed->points) << "改样式把采样点动了";
    EXPECT_EQ(restyled.rect, committed->rect) << "改样式把位置动了";

    EXPECT_FALSE(tool.restyleShapeAt(1, PenParameters{.color = QColor(255, 0, 0), .lineWidth = 3, .fontSize = 16, .fillStyle = 0})) << "只有一条图形时索引 1 该被拒";
    EXPECT_FALSE(tool.restyleShapeAt(-1, PenParameters{.color = QColor(255, 0, 0), .lineWidth = 3, .fontSize = 16, .fillStyle = 0})) << "负索引该被拒";
    EXPECT_EQ(tool.shapeCount(), 1) << "越界的那次多插了一条";
    EXPECT_EQ(tool.shapeAt(0).color, QColor(0, 0, 255)) << "越界的调用改到了已有图形";
}

// ---- W6: 放大镜/模糊/马赛克探出画布后的子矩形映射 ----
#include "OverhangReference.h"

/**
 * @brief 钉住模糊框探出左/上边时只把可见段画到可见位置，不再把裁过的块拉满整框
 * @details 200×100 底图、框 (-20,10,80,40)：旧实现拿 physical 的光栅贴进 shape.rect，
 *          可见段被横向拉宽 100/60 倍、右移 20；整图同坐标参照对拍，矩形与椭圆两档都查。
 */
TEST_F(AnnotationFixture, BlurOverhangDrawsVisibleSubRectInPlace)
{
    const QImage source = gyanis_w6_overhang_ref::colorful(200, 100);
    for (const bool elliptical: {false, true})
    {
        BlurTool tool;
        AnnotationShape shape;
        shape.rect = QRect(-20, 10, 80, 40);
        shape.elliptical = elliptical;
        tool.insertShape(0, shape);
        const PaintContext context{source, 1.0};
        const QImage actual = renderFirstShape(tool, context);
        const QImage expected = gyanis_w6_overhang_ref::expectedBlur(source, shape, 1.0);
        ASSERT_EQ(actual.format(), expected.format());
        EXPECT_EQ(actual, expected) << (elliptical ? "椭圆档" : "矩形档") << "探出画布后成品与整图同坐标参照不一致";
        for (int y = 0; y < source.height(); ++y)
        {
            for (int x = 0; x < source.width(); ++x)
            {
                if (x >= 60 || y < 10 || y >= 50)
                {
                    ASSERT_EQ(qAlpha(actual.pixel(x, y)), 0) << "框外或右边多画了像素 (" << x << "," << y << ")";
                }
            }
        }
    }
}

/**
 * @brief 钉住马赛克框探出画布时同样按可见子矩形贴回，矩形与椭圆两档
 * @details 与模糊同一条口径：可见段是物理区 [0,10,60,40]，马赛克块数按可见区大小算，
 *          椭圆掩膜按整框在裁剪块里的剩余弧段画；旧实现把可见块拉宽并右移，逐像素对拍即可钉住。
 */
TEST_F(AnnotationFixture, MosaicOverhangDrawsVisibleSubRectInPlace)

{
    const QImage source = gyanis_w6_overhang_ref::colorful(200, 100);
    for (const bool elliptical: {false, true})
    {
        MosaicTool tool;
        AnnotationShape shape;
        shape.rect = QRect(-20, 10, 80, 40);
        shape.elliptical = elliptical;
        tool.insertShape(0, shape);
        const PaintContext context{source, 1.0};
        const QImage actual = renderFirstShape(tool, context);
        const QImage expected = gyanis_w6_overhang_ref::expectedMosaic(source, shape, 1.0);
        ASSERT_EQ(actual.format(), expected.format());
        EXPECT_EQ(actual, expected) << (elliptical ? "椭圆档" : "矩形档") << "探出画布后成品与整图同坐标参照不一致";
        for (int y = 0; y < source.height(); ++y)
        {
            for (int x = 0; x < source.width(); ++x)
            {
                if (x >= 60 || y < 10 || y >= 50)
                {
                    ASSERT_EQ(qAlpha(actual.pixel(x, y)), 0) << "框外或右边多画了像素 (" << x << "," << y << ")";
                }
            }
        }
    }
}

/**
 * @brief 钉住放大镜源框探出画布时只把可见段按同一倍率画进插图对应子矩形
 * @details 整图参照：放大内容应落在插图里偏移后的子矩形中，放大的源像素恰是可见段 [0,10,60,40]；
 *          旧实现把 60×40 的可见块直接放大后塞满整个 160×80 的插图，位置与倍率都错。
 */
TEST_F(AnnotationFixture, MagnifierOverhangMapsVisibleSourceIntoInsetSubRect)

{
    // 画布留得下插图：插图摆在源框右侧，不与源框重叠，免得源框虚线的描边落进对拍区域
    const QImage source = gyanis_w6_overhang_ref::colorful(300, 100);
    AnnotationShape shape;
    shape.rect = QRect(-20, 10, 80, 40);
    const QRectF target = gyanis_w6_overhang_ref::magnifierTargetFor(source, shape, 1.0);
    const QRect inset = magnifierInsetRectFor(shape.rect, QSize(300, 100));
    // 探出左边 20/80：放大内容只占插图靠右的 3/4 宽，左边 1/4 该露出底图
    EXPECT_NEAR(target.left(), inset.left() + inset.width() * 0.25, 1.0);
    EXPECT_NEAR(target.right(), inset.right(), 1.0);
    EXPECT_NEAR(target.top(), inset.top(), 1.0);
    EXPECT_NEAR(target.bottom(), inset.bottom(), 1.0);

    MagnifierTool tool;
    tool.insertShape(0, shape);
    const PaintContext context{source, 1.0};
    const QImage actual = renderFirstShape(tool, context);
    const QImage expected = gyanis_w6_overhang_ref::expectedMagnifier(source, shape, 1.0);
    // 工具还画了插图边框(线宽 3)与源框虚线，对拍只看放大内容所在的内缩区域
    for (int y = static_cast<int>(std::floor(target.top())) + 3; y <= static_cast<int>(std::ceil(target.bottom())) - 3; ++y)
    {
        for (int x = static_cast<int>(std::floor(target.left())) + 3; x <= static_cast<int>(std::ceil(target.right())) - 3; ++x)
        {
            ASSERT_EQ(actual.pixelColor(x, y), expected.pixelColor(x, y)) << "放大内容在 (" << x << "," << y << ") 与整图同坐标参照不一致";
        }
    }
    // 可见段之外的插图左缘应当仍是透明（只有底图，没有把可见块拉过去的内容）
    for (int y = inset.top() + 5; y < inset.top() + 30; y += 3)
    {
        for (int x = inset.left() + 4; x < inset.left() + 30; x += 3)
        {
            ASSERT_EQ(qAlpha(actual.pixel(x, y)), 0) << "源框探出画布后，插图左侧空白区被可见块拉宽的内容占了 (" << x << "," << y << ")";
        }
    }
}

// ---- W6: 模糊平均值改定点倒数乘法后的像素等价 ----
namespace
{
    /// 旧算法的直译：每像素每通道各做一次整型除法（行首行尾照旧夹取采样），只拿来当对拍参照
    QImage naiveIntegerBoxBlur(const QImage &source, const int radius)
    {
        QImage image = source.convertToFormat(QImage::Format_ARGB32);
        const int width = image.width();
        const int height = image.height();
        const qint64 span = 2 * static_cast<qint64>(radius) + 1;
        for (int pass = 0; pass < GyanisScribe::Core::kBlurPasses; ++pass)
        {
            for (int y = 0; y < height; ++y)
            {
                auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
                std::vector<QRgb> blurredRow(static_cast<std::size_t>(width));
                for (int x = 0; x < width; ++x)
                {
                    qint64 red = 0;
                    qint64 green = 0;
                    qint64 blue = 0;
                    qint64 alpha = 0;
                    for (int offset = -radius; offset <= radius; ++offset)
                    {
                        const QRgb pixel = line[std::clamp(x + offset, 0, width - 1)];
                        red += qRed(pixel);
                        green += qGreen(pixel);
                        blue += qBlue(pixel);
                        alpha += qAlpha(pixel);
                    }
                    blurredRow[static_cast<std::size_t>(x)] = qRgba(static_cast<int>(red / span), static_cast<int>(green / span), static_cast<int>(blue / span), static_cast<int>(alpha / span));
                }
                std::copy(blurredRow.begin(), blurredRow.end(), line);
            }
            for (int x = 0; x < width; ++x)
            {
                const auto pixelAt = [&image, x](const int y) { return reinterpret_cast<const QRgb *>(image.constScanLine(y))[x]; };
                std::vector<QRgb> blurredColumn(static_cast<std::size_t>(height));
                for (int y = 0; y < height; ++y)
                {
                    qint64 red = 0;
                    qint64 green = 0;
                    qint64 blue = 0;
                    qint64 alpha = 0;
                    for (int offset = -radius; offset <= radius; ++offset)
                    {
                        const QRgb pixel = pixelAt(std::clamp(y + offset, 0, height - 1));
                        red += qRed(pixel);
                        green += qGreen(pixel);
                        blue += qBlue(pixel);
                        alpha += qAlpha(pixel);
                    }
                    blurredColumn[static_cast<std::size_t>(y)] = qRgba(static_cast<int>(red / span), static_cast<int>(green / span), static_cast<int>(blue / span), static_cast<int>(alpha / span));
                }
                for (int y = 0; y < height; ++y)
                {
                    reinterpret_cast<QRgb *>(image.scanLine(y))[x] = blurredColumn[static_cast<std::size_t>(y)];
                }
            }
        }
        return image;
    }

    /// 超大半径的参照：不真的展开 2r+1 项，按夹取采样每个源样本被数到几次来加权求和，再做同口径整除
    QImage weightedIntegerBoxBlur(const QImage &source, const int radius)
    {
        QImage image = source.convertToFormat(QImage::Format_ARGB32);
        const int width = image.width();
        const int height = image.height();
        const qint64 r = radius;
        const qint64 span = 2 * r + 1;
        const auto weightAt = [r, span](const int index, const int center, const int length) -> qint64 {
            if (length == 1)
            {
                return span;
            }
            if (index == 0)
            {
                const qint64 high = -static_cast<qint64>(center);
                return high >= -r ? high + r + 1 : 0;
            }
            if (index == length - 1)
            {
                const qint64 low = length - 1 - static_cast<qint64>(center);
                return low <= r ? r - low + 1 : 0;
            }
            const qint64 offset = index - static_cast<qint64>(center);
            return offset >= -r && offset <= r ? 1 : 0;
        };
        for (int pass = 0; pass < GyanisScribe::Core::kBlurPasses; ++pass)
        {
            for (int y = 0; y < height; ++y)
            {
                auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
                std::vector<QRgb> blurredRow(static_cast<std::size_t>(width));
                for (int x = 0; x < width; ++x)
                {
                    qint64 red = 0;
                    qint64 green = 0;
                    qint64 blue = 0;
                    qint64 alpha = 0;
                    qint64 total = 0;
                    for (int index = 0; index < width; ++index)
                    {
                        const qint64 weight = weightAt(index, x, width);
                        total += weight;
                        red += weight * qRed(line[index]);
                        green += weight * qGreen(line[index]);
                        blue += weight * qBlue(line[index]);
                        alpha += weight * qAlpha(line[index]);
                    }
                    EXPECT_EQ(total, span);
                    blurredRow[static_cast<std::size_t>(x)] = qRgba(static_cast<int>(red / span), static_cast<int>(green / span), static_cast<int>(blue / span), static_cast<int>(alpha / span));
                }
                std::copy(blurredRow.begin(), blurredRow.end(), line);
            }
            for (int x = 0; x < width; ++x)
            {
                const auto pixelAt = [&image, x](const int y) { return reinterpret_cast<const QRgb *>(image.constScanLine(y))[x]; };
                std::vector<QRgb> blurredColumn(static_cast<std::size_t>(height));
                for (int y = 0; y < height; ++y)
                {
                    qint64 red = 0;
                    qint64 green = 0;
                    qint64 blue = 0;
                    qint64 alpha = 0;
                    qint64 total = 0;
                    for (int index = 0; index < height; ++index)
                    {
                        const qint64 weight = weightAt(index, y, height);
                        total += weight;
                        const QRgb pixel = pixelAt(index);
                        red += weight * qRed(pixel);
                        green += weight * qGreen(pixel);
                        blue += weight * qBlue(pixel);
                        alpha += weight * qAlpha(pixel);
                    }
                    EXPECT_EQ(total, span);
                    blurredColumn[static_cast<std::size_t>(y)] = qRgba(static_cast<int>(red / span), static_cast<int>(green / span), static_cast<int>(blue / span), static_cast<int>(alpha / span));
                }
                for (int y = 0; y < height; ++y)
                {
                    reinterpret_cast<QRgb *>(image.scanLine(y))[x] = blurredColumn[static_cast<std::size_t>(y)];
                }
            }
        }
        return image;
    }
} // namespace

/**
 * @brief 钉住模糊把逐像素整除换成定点倒数乘法后像素逐位不变（含边缘夹取与小图大半径）
 * @details 对拍参照是旧算法的直译：每像素每通道各做一次整型除法。覆盖伪随机不透明图与带透明度的
 *          ARGB32 图、半径从 1 到远大于图像尺寸；输出按位比较，不只抽查个别点。
 */
TEST(ImageBlurPixelEquivalence, MatchesNaiveIntegerDivisionAcrossRadii)
{
    const QImage opaque = gyanis_w6_overhang_ref::colorful(31, 19);
    QImage translucent(23, 17, QImage::Format_ARGB32);
    for (int y = 0; y < translucent.height(); ++y)
    {
        for (int x = 0; x < translucent.width(); ++x)
        {
            translucent.setPixel(x, y, qRgba((x * 29 + y * 7) % 256, (x * 11 + y * 43) % 256, (x * 53 + y * 3) % 256, (x * 17 + y * 31) % 256));
        }
    }
    for (const QImage &source: {opaque, translucent})
    {
        for (const int radius: {1, 2, 3, 4, 5, 7, 13, 40, 200})
        {
            const QImage actual = GyanisScribe::Core::boxBlurred(source, radius);
            const QImage expected = naiveIntegerBoxBlur(source, radius);
            ASSERT_EQ(actual.format(), QImage::Format_ARGB32);
            ASSERT_EQ(actual.size(), source.size());
            EXPECT_EQ(actual, expected) << "半径 " << radius << "：倒数乘法结果与逐像素整除不一致";
        }
    }
    EXPECT_TRUE(GyanisScribe::Core::boxBlurred(opaque, 0).isNull() || GyanisScribe::Core::boxBlurred(opaque, 0) == opaque) << "半径 0 应原样交回";
}

/**
 * @brief 钉住窗口宽到超出定点倒数精确范围时退回整型除法，边界两侧都与同口径整数平均一致
 * @details 窗口 span=2r+1：r=1999999 时 span=3999999 仍走倒数乘法，r=2000000 时 span=4000001 走整除。
 *          用 1×3 / 2×2 小图配计数加权参照（不展开超大窗口），核对退回分支与边界值都不偏一位。
 */
TEST(ImageBlurPixelEquivalence, FallsBackToIntegerDivisionAtTheSpanBoundary)
{
    QImage threeByOne(3, 1, QImage::Format_ARGB32);
    threeByOne.setPixel(0, 0, qRgba(255, 0, 0, 255));
    threeByOne.setPixel(1, 0, qRgba(254, 127, 0, 200));
    threeByOne.setPixel(2, 0, qRgba(0, 255, 253, 17));
    QImage twoByTwo(2, 2, QImage::Format_ARGB32);
    twoByTwo.setPixel(0, 0, qRgba(255, 254, 253, 255));
    twoByTwo.setPixel(1, 0, qRgba(1, 2, 3, 0));
    twoByTwo.setPixel(0, 1, qRgba(200, 100, 50, 128));
    twoByTwo.setPixel(1, 1, qRgba(9, 250, 77, 201));
    for (const QImage &source: {threeByOne, twoByTwo})
    {
        for (const int radius: {1, 2, 1999999, 2000000, 2500000})
        {
            const QImage actual = GyanisScribe::Core::boxBlurred(source, radius);
            const QImage expected = weightedIntegerBoxBlur(source, radius);
            EXPECT_EQ(actual, expected) << "半径 " << radius << "：超大窗口/边界上的整数平均与参照不一致";
        }
    }
}




/**
 * @brief 按引擎同一口径（画布物理像素、画家按倍比缩放）把第一条图形画进透明的物理画布
 * @param tool 被测工具
 * @param context 绘制现场，pixelScale 即引擎对 painter 的缩放
 * @return 物理尺寸的成品图，用于与独立参照逐像素对拍
 */
static QImage renderFirstShapePhysical(const AnnotationTool &tool, const PaintContext &context)
{
    QImage target(context.source.size(), QImage::Format_ARGB32_Premultiplied);
    target.fill(Qt::transparent);
    {
        QPainter painter(&target);
        painter.scale(context.pixelScale, context.pixelScale);
        tool.paintShapeAt(0, painter, context);
    }
    return target;
}

/**
 * @brief 钉住马赛克每块是一块稳定的纯色：块内每个像素都等于可见源像素的面积均值，相邻块不再被最近邻点采样带跳
 * @details 靶子用逐像素变化的彩色底图，最近邻点采样在任何错位、取整或半块边界上都会与面积均值对不上。
 *          同时钉住块宽等于粒度（物理像素）、块面内部一个像素都不保留原图高频细节。
 */
TEST_F(AnnotationFixture, MosaicBlocksAreFlatAreaMeansOfTheVisibleSource)
{
    const QImage source = gyanis_w6_overhang_ref::colorful(96, 72);
    MosaicTool tool;
    AnnotationShape shape;
    shape.rect            = QRect(5, 7, 48, 32); // 48/8=6 列整块、32/8=4 行整块，不含裁短尾块
    shape.mosaicBlockSize = 8;
    shape.elliptical      = false;
    tool.insertShape(0, shape);
    ASSERT_EQ(tool.shapeCount(), 1);

    const QImage layer = renderFirstShape(tool, PaintContext{source, 1.0});
    ASSERT_EQ(layer.size(), source.size());

    // 每块按面积逐通道均值（+块像素数一半后整除），独立于被测实现手算
    const auto meanColor = [&source](const QRect &block)
    {
        quint64 sum[4] = {0, 0, 0, 0};
        for (int y = block.top(); y <= block.bottom(); ++y)
        {
            for (int x = block.left(); x <= block.right(); ++x)
            {
                const QRgb pixel = source.pixel(x, y);
                sum[0] += static_cast<quint64>(qRed(pixel));
                sum[1] += static_cast<quint64>(qGreen(pixel));
                sum[2] += static_cast<quint64>(qBlue(pixel));
                sum[3] += static_cast<quint64>(qAlpha(pixel));
            }
        }
        const quint64 count = static_cast<quint64>(block.width()) * static_cast<quint64>(block.height());
        const auto    mean  = [count](const quint64 total) { return static_cast<int>((total + count / 2) / count); };
        return QColor(mean(sum[0]), mean(sum[1]), mean(sum[2]), mean(sum[3]));
    };
    QColor means[4][6];
    for (int row = 0; row < 4; ++row)
    {
        for (int col = 0; col < 6; ++col)
        {
            const QRect block(shape.rect.left() + col * 8, shape.rect.top() + row * 8, 8, 8);
            means[row][col] = meanColor(block);
            // 块面离圆角两像素以上：整块都该是不透明的同一均值色
            for (int y = block.top() + 2; y <= block.bottom() - 2; ++y)
            {
                for (int x = block.left() + 2; x <= block.right() - 2; ++x)
                {
                    ASSERT_EQ(layer.pixelColor(x, y), means[row][col]) << "块内出现非均值色或保留原图细节，块 (" << col << ',' << row << ") 内 (" << x << ',' << y << ')';
                }
            }
        }
    }
    // 块宽正好 8 物理像素：第 8 枚像素（右边界，块内最后一个）仍属上一块，下一枚才换到下一块的均值
    EXPECT_EQ(layer.pixelColor(12, 16), means[1][0]);
    EXPECT_EQ(layer.pixelColor(13, 16), means[1][1]) << "边界后第一枚像素落到了上一块（块宽不是 8）";
    // 实测相邻两块确实不同：否则上面的边界断言没有区分力
    EXPECT_NE(means[1][0], means[1][1]) << "参照靶子的相邻两块恰巧同色，换一组靶点";
    // 框外一个像素都不该有覆盖
    EXPECT_EQ(qAlpha(layer.pixel(4, 20)), 0);
    EXPECT_EQ(qAlpha(layer.pixel(53, 20)), 0);
    EXPECT_EQ(qAlpha(layer.pixel(20, 6)), 0);
    EXPECT_EQ(qAlpha(layer.pixel(20, 39)), 0);
}

/**
 * @brief 钉住马赛克块尺寸与网格随像素倍比按同一逻辑口径缩放：1x/1.5x/2x 下物理块宽 = 粒度×倍比，图案与独立参照逐像素一致
 * @details 同一逻辑框在三种倍比下成品的物理尺寸按倍比长，块宽也按倍比长（2x 的块恰好 16 物理像素 = 8 逻辑像素），
 *          而非死锁在固定物理像素上。框里有一截细线：块内只留均一中间色，读不回原图。框探出画布时网格相位仍按整框
 *          左上起排，不因可见区裁短而重新起头。每个倍比与 OverhangReference 的独立面积均值+抗锯齿掩膜参照按位对拍。
 */
TEST_F(AnnotationFixture, MosaicBlockGridScalesWithPixelRatioAndKeepsItsPhase)
{
    const QImage base = gyanis_w6_overhang_ref::colorful(240, 180);
    for (const qreal scale: {1.0, 1.5, 2.0})
    {
        const QSize  physicalSize{qRound(base.width() * scale), qRound(base.height() * scale)};
        const QImage source = base.scaled(physicalSize, Qt::IgnoreAspectRatio, Qt::FastTransformation).convertToFormat(QImage::Format_ARGB32_Premultiplied);
        const int    blockPixels = qMax(1, qRound(8 * scale));

        MosaicTool tool;
        AnnotationShape shape;
        shape.rect            = QRect(9, 11, 64, 48);
        shape.mosaicBlockSize = 8;
        tool.insertShape(0, shape);
        ASSERT_EQ(tool.shapeCount(), 1);
        const QImage layer = renderFirstShapePhysical(tool, PaintContext{source, scale});
        const QImage expected = gyanis_w6_overhang_ref::expectedMosaic(source, shape, scale);
        if (layer != expected)
        {
            int printed = 0;
            for (int y = 0; y < source.height() && printed < 6; ++y)
            {
                for (int x = 0; x < source.width() && printed < 6; ++x)
                {
                    if (layer.pixel(x, y) != expected.pixel(x, y))
                    {
                        ++printed;
                        ADD_FAILURE() << "倍比 " << scale << " 像素 (" << x << ',' << y << ") 实际 " << layer.pixelColor(x, y).name(QColor::HexArgb).toStdString() << " 参照 " << expected.pixelColor(x, y).name(QColor::HexArgb).toStdString();
                    }
                }
            }
        }
        ASSERT_EQ(layer, expected) << "倍比 " << scale << "：成品与面积均值+轮廓掩膜参照不一致";

        const int    originX = qRound(shape.rect.x() * scale);
        const int    originY = qRound(shape.rect.y() * scale);
        // 块内取 4 个探点（避开圆角）：必须同为不透明的一色，且一直延伸到 originX + blockPixels - 3 为止
        const QColor first = layer.pixelColor(originX + blockPixels / 2, originY + blockPixels / 2);
        EXPECT_EQ(first.alpha(), 255);
        for (const QPoint &probe: {QPoint(originX + blockPixels / 2, originY + 3), QPoint(originX + 3, originY + blockPixels / 2), QPoint(originX + blockPixels - 4, originY + blockPixels / 2), QPoint(originX + blockPixels - 4, originY + blockPixels - 4)})
        {
            EXPECT_EQ(layer.pixelColor(probe), first) << "倍比 " << scale << "：首块内色彩不统一，块宽不是 " << blockPixels;
        }
        // 紧邻首块右边的像素属于第二块（源内容不同，均值应不同；用独立参照核对）
        const QPoint secondPixel{originX + blockPixels + 2, originY + blockPixels / 2};
        if (secondPixel.x() < source.width())
        {
            EXPECT_NE(layer.pixelColor(secondPixel), first) << "倍比 " << scale << "：首块宽度超出了 " << blockPixels << " 物理像素";
        }

        // 同一逻辑框整套往下挪整整两列一块：网格与框一起搬，搬前搬后重合区的块图案逐像素相同
        const QPoint       delta{qRound(16 * scale), qRound(8 * scale)};
        AnnotationShape    moved = shape;
        moved.rect               = shape.rect.translated(16, 8);
        MosaicTool shifted;
        shifted.insertShape(0, moved);
        ASSERT_EQ(shifted.shapeCount(), 1);
        const QImage movedLayer = renderFirstShapePhysical(shifted, PaintContext{source, scale});
        ASSERT_EQ(movedLayer, gyanis_w6_overhang_ref::expectedMosaic(source, moved, scale));
        // 整块平移量是 blockPixels 的整数倍时，网格相对框的布局应完全不变：
        // 把底图内容同样搬 delta，再对搬后的框打码，同屏位置的成品应与搬前逐像素相同（若网格钉死在源图原点则会对不上）
        EXPECT_EQ(delta.x() % blockPixels, 0) << "测试前提：平移量该是整数块";
        EXPECT_EQ(delta.y() % blockPixels, 0) << "测试前提：平移量该是整数块";
        QImage movedSource(source.size(), QImage::Format_ARGB32_Premultiplied);
        movedSource.fill(source.pixelColor(source.width() - 1, source.height() - 1));
        {
            QPainter shiftPainter(&movedSource);
            shiftPainter.drawImage(delta, source.copy(QRect(QPoint(0, 0), source.size() - QSize(delta.x(), delta.y()))));
        }
        MosaicTool shiftedContent;
        shiftedContent.insertShape(0, moved);
        const QImage movedOverMovedContent = renderFirstShapePhysical(shiftedContent, PaintContext{movedSource, scale});
        // 对比两块框各自左上角起同样大小的一片（含圆角轮廓）：内容搬了 delta、框也搬了 delta，成品应与搬前逐像素相同
        const QRect relativeCorner(QPoint(originX, originY), QSize(blockPixels * 2, blockPixels));
        const QRect movedCorner(relativeCorner.translated(delta));
        EXPECT_EQ(movedOverMovedContent.copy(movedCorner), layer.copy(relativeCorner)) << "倍比 " << scale << "：整框平移整数块并带着内容一起搬后，块阵相位变了（网格没跟着框走）";
    }

    // 探出画布：网格相位按整框（含画布外那一截）左上起排，裁剪只去掉看不见的部分
    for (const QRect &rect: {QRect(-6, 4, 48, 32), QRect(60, 50, 48, 32), QRect(3, -5, 40, 30)})
    {
        MosaicTool tool;
        AnnotationShape shape;
        shape.rect            = rect;
        shape.mosaicBlockSize = 10;
        tool.insertShape(0, shape);
        ASSERT_EQ(tool.shapeCount(), 1);
        const QImage layer = renderFirstShape(tool, PaintContext{base, 1.0});
        EXPECT_EQ(layer, gyanis_w6_overhang_ref::expectedMosaic(base, shape, 1.0)) << "裁到边上的框 (" << rect.x() << ',' << rect.y() << ") 网格相位/可见段错了";
    }

    // 深色细线压在浅底上：8 像素块里夹一条细线，均值只把该块从 245 压到 229 左右，线条读不出来但块也不刺眼
    QImage document(80, 40, QImage::Format_ARGB32_Premultiplied);
    document.fill(QColor(245, 245, 245));
    for (int x = 0; x < 80; ++x)
    {
        document.setPixelColor(x, 20, QColor(20, 20, 20));
    }
    MosaicTool text;
    AnnotationShape textShape;
    textShape.rect            = QRect(0, 0, 80, 40);
    textShape.mosaicBlockSize = 8;
    text.insertShape(0, textShape);
    ASSERT_EQ(text.shapeCount(), 1);
    const QImage cleaned = renderFirstShape(text, PaintContext{document, 1.0});
    for (int x = 2; x < 78; ++x)
    {
        EXPECT_EQ(cleaned.pixelColor(x, 22), cleaned.pixelColor(x, 17)) << "块内还透出原图细线"; // 同一行块（16..23）里的无线像素应与压线行同色
    }
    // 含线的那一行块：64 像素里 8 枚灰黑 → (56*245+8*20+32)/64 = 217；上下无线的块是 245
    EXPECT_EQ(cleaned.pixelColor(4, 22).red(), 217) << "细线把块拉偏了，面积均值不对";
    EXPECT_EQ(cleaned.pixelColor(4, 14).red(), 245) << "无线的块应保持原来的浅底均值";
}

/**
 * @brief 钉住马赛克外缘抗锯齿、块面依旧硬边：圆角矩形的角与椭圆边缘出现半透明过渡，内部全不透明、椭圆外角全透明
 * @details 圆角半径与椭圆弧段只柔化轮廓那一道边；如果整块都被模糊，块内会出现中间 alpha 与原图细节的混色。
 *          这里在透明层上看 alpha：外轮廓存在严格介于 0 与 255 的像素，内部远离轮廓处 alpha 恒为 255。
 */
TEST_F(AnnotationFixture, MosaicSoftensOnlyTheContourAndKeepsBlockFacesHard)
{
    const QImage source = gyanis_w6_overhang_ref::colorful(200, 100);

    MosaicTool rounded;
    AnnotationShape rectShape;
    rectShape.rect            = QRect(10, 10, 48, 32);
    rectShape.mosaicBlockSize = 8;
    rectShape.elliptical      = false;
    rounded.insertShape(0, rectShape);
    ASSERT_EQ(rounded.shapeCount(), 1);
    const QImage roundedLayer = renderFirstShape(rounded, PaintContext{source, 1.0});
    const int cornerAlpha = qAlpha(roundedLayer.pixel(10, 10));
    EXPECT_GT(cornerAlpha, 0) << "圆角把角上的像素完全切没了";
    EXPECT_LT(cornerAlpha, 255) << "圆角外缘没有抗锯齿：角像素要么全有要么全无";
    EXPECT_EQ(qAlpha(roundedLayer.pixel(15, 15)), 255) << "圆角内不到半径处应完全覆盖";
    // 块面中央一律不透明：柔化只在轮廓上
    for (int y = 15; y <= 37; ++y)
    {
        for (int x = 15; x <= 53; ++x)
        {
            ASSERT_EQ(qAlpha(roundedLayer.pixel(x, y)), 255) << "块面内部出现半透明，抗锯齿渗进了成品内部 (" << x << ',' << y << ')';
        }
    }

    MosaicTool oval;
    AnnotationShape ovalShape = rectShape;
    ovalShape.rect            = QRect(110, 10, 48, 32);
    ovalShape.elliptical      = true;
    oval.insertShape(0, ovalShape);
    ASSERT_EQ(oval.shapeCount(), 1);
    const QImage ovalLayer = renderFirstShape(oval, PaintContext{source, 1.0});
    EXPECT_EQ(qAlpha(ovalLayer.pixel(110, 10)), 0) << "椭圆外接框的角上仍被盖住";
    EXPECT_EQ(qAlpha(ovalLayer.pixel(157, 41)), 0) << "椭圆外接框的右下角仍被盖住";
    EXPECT_EQ(qAlpha(ovalLayer.pixel(134, 26)), 255) << "椭圆中心未被覆盖";
    int blendedEdge = 0;
    for (int y = 9; y <= 42; ++y)
    {
        for (int x = 109; x <= 158; ++x)
        {
            const int alpha = qAlpha(ovalLayer.pixel(x, y));
            if (alpha > 0 && alpha < 255)
            {
                ++blendedEdge;
            }
        }
    }
    EXPECT_GT(blendedEdge, 0) << "椭圆边缘没有抗锯齿过渡像素";
    // 椭圆外缘之外全透明：轮廓掩膜没有把矩形框的其余部分漏出来
    EXPECT_EQ(qAlpha(ovalLayer.pixel(110, 40)), 0);
    EXPECT_EQ(qAlpha(ovalLayer.pixel(157, 11)), 0);
}
