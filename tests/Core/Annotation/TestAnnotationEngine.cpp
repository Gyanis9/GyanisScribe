#include "Core/Annotation/AnnotationEngine.h"
#include "Core/Annotation/AnnotationShape.h"
#include "Core/Annotation/BlurTool.h"
#include "Core/Annotation/ImageBlur.h"
#include "Core/Annotation/PenParameters.h"

#include <QApplication>
#include <QColor>
#include <QFont>
#include <QImage>

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <memory>
#include <span>
#include <string>
#include <vector>

using GyanisScribe::Base::CapturedImage;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Core::AnnotationEngine;
using GyanisScribe::Core::AnnotationSelection;
using GyanisScribe::Core::AnnotationShape;
using GyanisScribe::Core::kAnnotationUndoLimit;
using GyanisScribe::Core::PenParameters;
using GyanisScribe::Core::RedactionRequest;
using GyanisScribe::Core::SelectionDragModifiers;
using GyanisScribe::Core::SelectionHandle;
using GyanisScribe::Core::ToolKind;

namespace
{
    std::unique_ptr<QApplication> application;

    class EngineFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝，
            // 而 QCoreApplication::applicationDirPath() 这类调用是在装置函数返回之后才读它们。
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestAnnotationEngine";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }

        void SetUp() override
        {
            CapturedImage canvas;
            canvas.image = QImage(200, 100, QImage::Format_ARGB32_Premultiplied);
            canvas.image.fill(QColor(255, 255, 255));
            canvas.devicePixelRatio = 1.0;
            canvas.logicalSize      = QSize(200, 100);
            canvas.screenName       = QStringLiteral("FakeScreen-1");
            m_canvasImage           = canvas.image.copy();
            m_engine.loadCanvas(canvas);
        }

        /// 画一个矩形框，返回它的位置
        AnnotationSelection drawRectangle(const QPoint &from, const QPoint &to)
        {
            EXPECT_TRUE(m_engine.setActiveTool(ToolKind::Rectangle).has_value());
            m_engine.beginStroke(from);
            m_engine.moveStroke(to);
            const auto committed = m_engine.endStroke();
            EXPECT_TRUE(committed.has_value());
            return committed.value_or(AnnotationSelection{});
        }

        /**
         * @brief 换成逐像素渐变的彩色底图
         * @details 纯色底图上马赛克与模糊都可能「看着没变」，框内的像素断言就失去意义；
         *          这里让三个通道各按坐标混出伪随机色，相邻像素的颜色差得开。
         */
        void loadColorfulCanvas()
        {
            CapturedImage canvas;
            canvas.image = QImage(200, 100, QImage::Format_ARGB32_Premultiplied);
            for (int y = 0; y < canvas.image.height(); ++y)
            {
                for (int x = 0; x < canvas.image.width(); ++x)
                {
                    canvas.image.setPixelColor(x, y, QColor((x * 5 + y * 11) % 256, (x * 7 + y * 3) % 256, (x * 13 + y * 17) % 256));
                }
            }
            canvas.devicePixelRatio = 1.0;
            canvas.logicalSize      = QSize(200, 100);
            canvas.screenName       = QStringLiteral("FakeScreen-1");
            m_canvasImage           = canvas.image.copy();
            m_engine.loadCanvas(canvas);
        }

        AnnotationEngine m_engine;
        QImage           m_canvasImage;
    };

    /**
     * @brief 两张图在框内有没有任何一格像素不同
     * @param before 对照图
     * @param after 打码后的图
     * @param box 打码框
     * @return 框内至少一格变了返回 true
     * @details 马赛克每块只采一个源像素，盯死单个坐标容易碰上「正好采到原色」的巧合；
     *          隔三格扫一遍，问的是「这块确实被动过」。
     */
    bool anyPixelInsideChanged(const QImage &before, const QImage &after, const QRect &box)
    {
        for (int y = box.top(); y <= box.bottom(); y += 3)
        {
            for (int x = box.left(); x <= box.right(); x += 3)
            {
                if (before.pixelColor(x, y) != after.pixelColor(x, y))
                {
                    return true;
                }
            }
        }
        return false;
    }
} // namespace

/**
 * @brief 钉住没画布时的表现：导出不该产出一张随机图
 */
TEST(AnnotationEngineWithoutCanvas, ExportIsEmptyAndToolsStillWork)
{
    AnnotationEngine engine;
    EXPECT_TRUE(engine.exportImage().isNull()) << "没有画布却导出成功，界面会保存出一张空文件";
    EXPECT_TRUE(engine.canvas().image.isNull());
    EXPECT_EQ(engine.canvas().devicePixelRatio, 1.0);
}

/**
 * @brief 钉住工具种类与画笔参数的拒绝面
 */
TEST_F(EngineFixture, RejectsUnknownToolAndNonPositivePenParameters)
{
    const auto unknown = m_engine.setActiveTool(static_cast<ToolKind>(99));
    ASSERT_FALSE(unknown.has_value()) << "不认识的种类被当成切成功，当前工具会停在上一个";
    EXPECT_EQ(unknown.error().code, ErrorCode::InvalidArgument);
    EXPECT_EQ(m_engine.activeTool(), ToolKind::Select) << "失败的选择也不该改到当前工具（默认是选择/指针）";

    const auto badWidth = m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 0, .fontSize = 16, .fillStyle = 0});
    ASSERT_FALSE(badWidth.has_value()) << "线宽 0 会让图形变成看不见的线";
    EXPECT_NE(badWidth.error().message.find("正数"), std::string::npos);

    const auto badFont = m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 3, .fontSize = -2, .fillStyle = 0});
    ASSERT_FALSE(badFont.has_value()) << "负字号会被 Qt 取绝对值，用户设的与实际的不是一回事";
    EXPECT_EQ(badFont.error().code, ErrorCode::InvalidArgument);
}

/**
 * @brief 钉住「插入 → 撤销 → 重做」这条链在像素上真的可逆
 */
TEST_F(EngineFixture, UndoAndRedoOfAnInsertArePixelReversible)
{
    const auto selection = drawRectangle(QPoint(10, 10), QPoint(90, 60));
    EXPECT_TRUE(m_engine.canUndo());

    const auto drawn = m_engine.exportImage();
    EXPECT_NE(drawn.pixelColor(10, 35), QColor(255, 255, 255)) << "矩形左边该在 x=10 这一列上";

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_FALSE(m_engine.canUndo()) << "撤销之后没有别的动作可撤了";
    EXPECT_TRUE(m_engine.canRedo());
    EXPECT_EQ(m_engine.exportImage().pixelColor(10, 35), QColor(255, 255, 255)) << "撤销没把这条图形抹掉";

    ASSERT_TRUE(m_engine.redo().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(10, 35), drawn.pixelColor(10, 35)) << "重做没把图形画回原位";
    EXPECT_TRUE(m_engine.selectionAt(QPoint(10, 35)).has_value()) << "重做后该还能选中它";
    EXPECT_EQ(selection.shapeIndex, 0);
}

/**
 * @brief 钉住删除可撤销，且删完立刻清掉选中
 */
TEST_F(EngineFixture, RemoveSelectionIsUndoableAndClearsSelection)
{
    drawRectangle(QPoint(20, 20), QPoint(120, 80));
    const auto hit = m_engine.selectionAt(QPoint(20, 50));
    ASSERT_TRUE(hit.has_value());
    ASSERT_TRUE(m_engine.select(*hit).has_value());

    ASSERT_TRUE(m_engine.removeSelection().has_value());
    EXPECT_TRUE(m_engine.selections().empty()) << "删掉的图形还留在选中里，下一次操作会打到邻居";
    EXPECT_FALSE(m_engine.selectionAt(QPoint(20, 50)).has_value());

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_TRUE(m_engine.selectionAt(QPoint(20, 50)).has_value()) << "撤销删除没有把图形放回来";
}

/**
 * @brief 钉住移动可撤销，反向位移量与移动量一致
 */
TEST_F(EngineFixture, MoveSelectionByIsUndoable)
{
    drawRectangle(QPoint(30, 30), QPoint(80, 70));
    const auto hit = m_engine.selectionAt(QPoint(30, 50));
    ASSERT_TRUE(hit.has_value());
    ASSERT_TRUE(m_engine.select(*hit).has_value());

    // 位移取 70：原框在 x 30..80，新框在 100..150，两段不搭界，探针才分得清「动没动」
    ASSERT_TRUE(m_engine.moveSelectionBy(QPoint(70, 0)).has_value());
    EXPECT_FALSE(m_engine.selectionAt(QPoint(30, 50)).has_value()) << "移动后原位还能点中，说明没动";
    EXPECT_TRUE(m_engine.selectionAt(QPoint(100, 50)).has_value()) << "移动到的位置点不中";

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_TRUE(m_engine.selectionAt(QPoint(30, 50)).has_value()) << "撤销移动没回到原位";
    EXPECT_FALSE(m_engine.selectionAt(QPoint(100, 50)).has_value()) << "撤销只回了一半，新位置还留着图形";
}

/**
 * @brief 钉住「拖一趟 = 一步撤销」：连续平移同一条图形要并成一步
 * @details 拖动一路会发几十次位移、方向键也能连按好几格，每一跳各占一步的话撤销一次只退一格。
 *          判据取像素与栈深两处：一次撤销就回到这一趟开始之前，再撤一步撤掉的是绘制本身。
 */
TEST_F(EngineFixture, ConsecutiveMovesOfTheSameShapeCollapseIntoOneUndoStep)
{
    drawRectangle(QPoint(10, 10), QPoint(90, 60));
    const auto hit = m_engine.selectionAt(QPoint(10, 35));
    ASSERT_TRUE(hit.has_value());
    ASSERT_TRUE(m_engine.select(*hit).has_value());

    // 三跳各 +10，合起来是 +30：左边描边该从 x=10 走到 x=40
    for (int step = 0; step < 3; ++step)
    {
        ASSERT_TRUE(m_engine.moveSelectionBy(QPoint(10, 0)).has_value());
    }
    EXPECT_NE(m_engine.exportImage().pixelColor(40, 35), QColor(255, 255, 255)) << "三跳位移没全落到图形上";

    ASSERT_TRUE(m_engine.undo().has_value());
    const auto afterOneUndo = m_engine.exportImage();
    EXPECT_NE(afterOneUndo.pixelColor(10, 35), QColor(255, 255, 255)) << "一次撤销没回到这一趟开始之前：每一跳各占了一步";
    EXPECT_EQ(afterOneUndo.pixelColor(40, 35), QColor(255, 255, 255)) << "撤销只退了一格，剩下两跳还留在图上";

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_FALSE(m_engine.canUndo()) << "撤销栈里还剩着移动步：并步只并掉了其中几跳";
}

/**
 * @brief 钉住并步的范围：换了图形就不许把两趟位移并成一步
 * @details 并步按「同一工具 + 同一序号」判，认错了对象就会把两条图形的位移合成一次撤销，
 *          撤第二条的移动时把第一条也拖回去。
 */
TEST_F(EngineFixture, MovesOfDifferentShapesAreNotMerged)
{
    drawRectangle(QPoint(10, 10), QPoint(60, 60));
    drawRectangle(QPoint(100, 10), QPoint(150, 60));

    const auto first = m_engine.selectionAt(QPoint(10, 35));
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(m_engine.select(*first).has_value());
    ASSERT_TRUE(m_engine.moveSelectionBy(QPoint(20, 0)).has_value());

    // 两趟位移之间没有别的命令插队，栈顶正是上一条移动：并步若不认图形就会把它们合成一步
    const auto second = m_engine.selectionAt(QPoint(100, 35));
    ASSERT_TRUE(second.has_value());
    ASSERT_TRUE(m_engine.select(*second).has_value());
    ASSERT_TRUE(m_engine.moveSelectionBy(QPoint(20, 0)).has_value());

    // 撤的应当只是第二趟：第二条回到 x=100，第一条仍留在 x=30
    ASSERT_TRUE(m_engine.undo().has_value());
    const auto afterOneUndo = m_engine.exportImage();
    EXPECT_NE(afterOneUndo.pixelColor(100, 35), QColor(255, 255, 255)) << "第二次撤销没把第二条图形放回原位";
    EXPECT_EQ(afterOneUndo.pixelColor(120, 35), QColor(255, 255, 255)) << "第二条还停在位移后的位置，撤销没打到它";
    EXPECT_NE(afterOneUndo.pixelColor(30, 35), QColor(255, 255, 255)) << "第一条被一起拖回去了：两趟位移被并成了一步";
}

/**
 * @brief 钉住两趟独立拖动各占一步撤销
 * @details 位移命令只按「同一组图形」合并时，两次独立拖动之间没有边界：
 *          同一条图形先后拖两趟，按一次 Ctrl+Z 会退回两趟之前。
 */
TEST_F(EngineFixture, SeparateMoveGesturesUndoIndependently)
{
    drawRectangle(QPoint(20, 20), QPoint(100, 60));
    const auto hit = m_engine.selectionAt(QPoint(20, 40));
    ASSERT_TRUE(hit.has_value());
    ASSERT_TRUE(m_engine.select(*hit).has_value());

    m_engine.beginMoveGesture();
    ASSERT_TRUE(m_engine.moveSelectionBy(QPoint(40, 0)).has_value());
    m_engine.endMoveGesture();

    m_engine.beginMoveGesture();
    ASSERT_TRUE(m_engine.moveSelectionBy(QPoint(40, 0)).has_value());
    m_engine.endMoveGesture();

    ASSERT_TRUE(m_engine.undo().has_value());
    // 一次撤销只退第二趟：图形应停在 +40，而不是回到起点
    const auto bounds = m_engine.selectionBounds();
    ASSERT_TRUE(bounds.has_value()) << "撤销位移之后选中项不该消失";
    EXPECT_EQ(bounds->left(), 60) << "一次撤销把两趟独立拖动都退了";
    EXPECT_EQ(bounds->top(), 20);
    EXPECT_TRUE(m_engine.selectionAt(QPoint(60, 40)).has_value()) << "一次撤销把两趟独立拖动都退了";
    EXPECT_FALSE(m_engine.selectionAt(QPoint(20, 40)).has_value()) << "第二趟没被撤掉或第一趟被连带撤掉";
}

/**
 * @brief 钉住换画布清空图形与历史
 */
TEST_F(EngineFixture, LoadCanvasClearsShapesAndHistory)
{
    drawRectangle(QPoint(5, 5), QPoint(60, 40));
    ASSERT_TRUE(m_engine.canUndo());

    CapturedImage fresh;
    fresh.image = QImage(200, 100, QImage::Format_ARGB32_Premultiplied);
    fresh.image.fill(QColor(0, 255, 0));
    fresh.logicalSize      = QSize(200, 100);
    fresh.devicePixelRatio = 1.0;
    m_engine.loadCanvas(fresh);

    EXPECT_FALSE(m_engine.canUndo()) << "旧画布上的动作还能撤到新画布上，撤销会凭空冒出图形";
    EXPECT_FALSE(m_engine.canRedo());
    EXPECT_FALSE(m_engine.selectionAt(QPoint(5, 30)).has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(100, 50), QColor(0, 255, 0));
}

TEST_F(EngineFixture, ContentRevisionChangesOnlyWhenCanvasContentChanges)
{
    const quint64 afterLoad = m_engine.contentRevision();
    const auto selected = drawRectangle(QPoint(20, 20), QPoint(60, 50));
    const quint64 afterDraw = m_engine.contentRevision();
    EXPECT_GT(afterDraw, afterLoad);

    ASSERT_TRUE(m_engine.select(selected).has_value());
    m_engine.clearSelection();
    ASSERT_TRUE(m_engine.select(selected).has_value());
    EXPECT_EQ(m_engine.contentRevision(), afterDraw) << "选中变化不是画布内容变化";

    ASSERT_TRUE(m_engine.undo().has_value());
    const quint64 afterUndo = m_engine.contentRevision();
    ASSERT_TRUE(m_engine.redo().has_value());
    EXPECT_GT(m_engine.contentRevision(), afterUndo);

    const std::array redactions{RedactionRequest{.logicalRect = QRect(100, 20, 40, 30)}};
    ASSERT_TRUE(m_engine.addRedactions(redactions, ToolKind::Mosaic).has_value());
    const quint64 afterRedact = m_engine.contentRevision();
    ASSERT_TRUE(m_engine.undo().has_value());
    const quint64 afterFirstUndo = m_engine.contentRevision();
    EXPECT_GT(afterFirstUndo, afterRedact);
    ASSERT_TRUE(m_engine.undo().has_value());
    const quint64 afterSecondUndo = m_engine.contentRevision();
    EXPECT_GT(afterSecondUndo, afterFirstUndo);
    ASSERT_TRUE(m_engine.redo().has_value());
    const quint64 afterFirstRedo = m_engine.contentRevision();
    EXPECT_GT(afterFirstRedo, afterSecondUndo);
    ASSERT_TRUE(m_engine.redo().has_value());
    EXPECT_GT(m_engine.contentRevision(), afterFirstRedo) << "回到同一历史位置仍要作废旧识别结果";

    CapturedImage fresh;
    fresh.image = QImage(200, 100, QImage::Format_ARGB32_Premultiplied);
    fresh.image.fill(QColor(0, 255, 0));
    fresh.logicalSize      = QSize(200, 100);
    fresh.devicePixelRatio = 1.0;
    m_engine.refreshCanvas(fresh);
    const quint64 afterRefresh = m_engine.contentRevision();
    EXPECT_GT(afterRefresh, afterRedact);
    m_engine.refreshCanvas(fresh);
    EXPECT_GT(m_engine.contentRevision(), afterRefresh) << "同图重新抓取也必须让旧识别结果失效";
    const quint64 beforeRecrop = m_engine.contentRevision();
    m_engine.recropCanvas(fresh, QPoint(0, 0));
    const quint64 afterRecrop = m_engine.contentRevision();
    EXPECT_GT(afterRecrop, beforeRecrop);

    m_engine.loadCanvas(fresh);
    EXPECT_GT(m_engine.contentRevision(), afterRecrop);
    m_engine.loadCanvas(fresh);
    EXPECT_GT(m_engine.contentRevision(), afterRecrop + 1) << "空历史换画布也必须让旧识别结果失效";
}

/**
 * @brief 钉住跨工具的命中顺序按层叠（后画的压在上面）
 * @details 层叠号在落定那一刻由引擎发：这条用例先画矩形再落序号牌，牌该压住矩形被点中。
 */
TEST_F(EngineFixture, SelectionPrefersTopmostToolAcrossTools)
{
    drawRectangle(QPoint(40, 40), QPoint(160, 90));

    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Number).has_value());
    m_engine.beginStroke(QPoint(60, 60));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    const auto hit = m_engine.selectionAt(QPoint(60, 60));
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->tool, ToolKind::Number) << "重叠处交回了下面那层矩形，用户点的明明是牌";
}

/**
 * @brief 钉住撤销会让失效的选中一并失效
 */
TEST_F(EngineFixture, UndoInvalidatesStaleSelection)
{
    const auto first  = drawRectangle(QPoint(10, 10), QPoint(50, 50));
    const auto second = drawRectangle(QPoint(60, 10), QPoint(120, 60));
    ASSERT_TRUE(m_engine.select(second).has_value());

    ASSERT_TRUE(m_engine.undo().has_value()); // 撤掉第二条
    EXPECT_TRUE(m_engine.selections().empty()) << "被撤掉的图形还留在选中里，下一次移动会打到别处";

    const auto moveFailed = m_engine.moveSelectionBy(QPoint(5, 5));
    ASSERT_FALSE(moveFailed.has_value()) << "没有选中却移动成功";
    EXPECT_NE(moveFailed.error().message.find("没有选中"), std::string::npos);

    EXPECT_TRUE(m_engine.selectionAt(QPoint(10, 30)).has_value()) << "第一条该还在";
    EXPECT_EQ(first.shapeIndex, 0);
}

/**
 * @brief 钉住撤销插入或删除之后，选中集不会落到相邻图形上
 * @details 撤销删除会把图形按原索引插回去，其后的图形整体后移一格；
 *          旧实现只剔掉越界的选中项，索引仍落在原位的选中项就变成了旁边那条。
 */
TEST_F(EngineFixture, SelectionDoesNotFollowTheWrongShapeAfterUndo)
{
    drawRectangle(QPoint(10, 10), QPoint(60, 40));
    const auto second = drawRectangle(QPoint(80, 10), QPoint(130, 40));
    drawRectangle(QPoint(150, 10), QPoint(200, 40));

    ASSERT_TRUE(m_engine.select(second).has_value());
    ASSERT_TRUE(m_engine.removeSelection().has_value());

    // 删掉中间那条之后，第三条前移到索引 1：按命中重新选中它（创建时拿到的索引已经过期）
    const auto thirdAfterRemoval = m_engine.selectionAt(QPoint(150, 20));
    ASSERT_TRUE(thirdAfterRemoval.has_value()) << "第三条该还在原位";
    ASSERT_TRUE(m_engine.select(*thirdAfterRemoval).has_value());

    ASSERT_TRUE(m_engine.undo().has_value()); // 把 second 放回原位，第三条被挤回索引 2

    // 选中集要么清空，要么仍指向第三条；绝不能变成被复活的第二条。
    // 两种都成立时判据不许空转：先断「清了」与「落在第三条上」至少一头为真。
    const auto bounds  = m_engine.selectionBounds();
    const bool cleared = m_engine.selections().empty();
    const bool onThird = bounds.has_value() && bounds->left() >= 150 && bounds->right() <= 200;
    EXPECT_TRUE(cleared || onThird) << "撤销后选中框既没清掉、也没留在第三条上：它落到了被复活的相邻图形上";
    if (!cleared)
    {
        ASSERT_TRUE(bounds.has_value()) << "还留着选中项却量不出外接框";
        EXPECT_GE(bounds->left(), 150) << "撤销后选中框跳到了被复活的相邻图形上";
    }
}

/**
 * @brief 钉住撤销/重做没得走时给出原因而不是崩
 */
TEST_F(EngineFixture, UndoAndRedoWithoutHistoryFailWithReason)
{
    ASSERT_FALSE(m_engine.canUndo());
    const auto nothingToUndo = m_engine.undo();
    ASSERT_FALSE(nothingToUndo.has_value()) << "空栈撤销返回成功，界面按钮的置灰判据就失效了";
    EXPECT_NE(nothingToUndo.error().message.find("没有可撤销"), std::string::npos);

    const auto nothingToRedo = m_engine.redo();
    ASSERT_FALSE(nothingToRedo.has_value());
    EXPECT_NE(nothingToRedo.error().message.find("没有可重做"), std::string::npos);
}

/**
 * @brief 钉住「选中时改样式」落到那条图形上并且可撤销
 * @details 样式记在每条图形自己身上，工具上的值只是后续图形的默认值，所以这一步必须改图形本身。
 *          像素按手算核：矩形左边在 x=10，描边以该线为中心向两侧各扩半个线宽——
 *          线宽 3 覆盖 [8.5,11.5]，线宽 8 覆盖 [6,14]；于是 x=10 两档都是实心，
 *          x=13 只在宽的那一档有墨。两条断言一实一虚，撤销是否真回退得出来。
 */
TEST_F(EngineFixture, StyleChangeRestylesTheSelectedShapeAndUndoesBack)
{
    const auto rectangle = drawRectangle(QPoint(10, 10), QPoint(90, 60));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());

    const QImage drawn = m_engine.exportImage();
    ASSERT_EQ(drawn.pixelColor(10, 35), QColor(255, 0, 0)) << "默认的红没落在左边界上，后面的对照就没基准";
    ASSERT_EQ(drawn.pixelColor(13, 35), QColor(255, 255, 255)) << "线宽 3 的描边不该够到 x=13";

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 8, .fontSize = 16, .fillStyle = 0}).has_value());
    const QImage restyled = m_engine.exportImage();
    EXPECT_EQ(restyled.pixelColor(10, 35), QColor(0, 0, 255)) << "改样式只改了默认值，没落到选中的那条图形上";
    EXPECT_EQ(restyled.pixelColor(13, 35), QColor(0, 0, 255)) << "线宽没跟着改";

    ASSERT_TRUE(m_engine.undo().has_value());
    const QImage undone = m_engine.exportImage();
    EXPECT_EQ(undone.pixelColor(10, 35), QColor(255, 0, 0)) << "撤销没把颜色退回改样式之前";
    EXPECT_EQ(undone.pixelColor(13, 35), QColor(255, 255, 255)) << "撤销没把线宽退回改样式之前";
    EXPECT_TRUE(m_engine.canRedo()) << "改样式没进栈，重做无从谈起";
}

/**
 * @brief 钉住同一条图形上连续的改样式并成一步撤销
 * @details 线宽滑块拖一趟会连发好几次值：撤一次要回到抬手之前，而不是让用户按三下 Ctrl+Z。
 *          栈里该只有「插入 + 改样式」两步，所以第二次撤销才是把图形本身抹掉。
 */
TEST_F(EngineFixture, ConsecutiveStyleChangesOnOneShapeUndoAsASingleStep)
{
    const auto rectangle = drawRectangle(QPoint(10, 10), QPoint(90, 60));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 4, .fontSize = 16, .fillStyle = 0}).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 255, 0), .lineWidth = 6, .fontSize = 16, .fillStyle = 0}).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 8, .fontSize = 16, .fillStyle = 0}).has_value());
    ASSERT_EQ(m_engine.exportImage().pixelColor(13, 35), QColor(0, 0, 255)) << "最后一次改动没落到图形上";

    ASSERT_TRUE(m_engine.undo().has_value());
    // 没并成一步的话，这一撤只会退到「绿、宽 6」那一档：x=10 是绿的、x=13 仍是白的
    EXPECT_EQ(m_engine.exportImage().pixelColor(10, 35), QColor(255, 0, 0)) << "撤一步没回到这一轮手势开始前的样式，三次改动没并成一步";

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(10, 35), QColor(255, 255, 255)) << "改样式多占了步骤，第二次撤销还没碰到那条图形";
    EXPECT_FALSE(m_engine.canUndo()) << "栈里多出了不该有的条目";
}

/**
 * @brief 钉住两条拒绝面：没有选中项、或样式没变时都不该造出一步撤销
 * @details 改默认值本身不是画布上的动作；点一下已经在用的那个颜色也不是。
 *          放进去之后用户按 Ctrl+Z 会「什么都没发生」，历史还被顶掉一格。
 */
TEST_F(EngineFixture, StyleChangeWithoutAVisibleDifferenceAddsNoUndoStep)
{
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 8, .fontSize = 16, .fillStyle = 0}).has_value());
    EXPECT_FALSE(m_engine.canUndo()) << "画布上什么都没有，改默认值不该进撤销栈";

    const auto rectangle = drawRectangle(QPoint(10, 10), QPoint(90, 60));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());
    // 上面那次把默认值改成了蓝/8，新画的这条就是蓝/8：再下发同一组值等于什么都没改
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 8, .fontSize = 16, .fillStyle = 0}).has_value());

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(10, 35), QColor(255, 255, 255)) << "点同一档颜色也造出了一步撤销，撤的就不是那条图形了";
    EXPECT_FALSE(m_engine.canUndo());
}

/**
 * @brief 钉住改样式只碰选中的那一条
 * @details 工具上的默认值会下发给全部工具，图形样式不会：漏了这一条的话，
 *          改个颜色会把整张画布上同类图形一起刷掉。
 */
TEST_F(EngineFixture, StyleChangeTouchesOnlyTheSelectedShape)
{
    const auto first  = drawRectangle(QPoint(10, 10), QPoint(40, 60));
    const auto second = drawRectangle(QPoint(60, 10), QPoint(90, 60));
    ASSERT_TRUE(m_engine.select(second).has_value());

    const QImage drawn = m_engine.exportImage();
    ASSERT_EQ(drawn.pixelColor(10, 35), QColor(255, 0, 0));
    ASSERT_EQ(drawn.pixelColor(60, 35), QColor(255, 0, 0));

    ASSERT_TRUE(m_engine.select(first).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 3, .fontSize = 16, .fillStyle = 0}).has_value());

    const QImage restyled = m_engine.exportImage();
    EXPECT_EQ(restyled.pixelColor(10, 35), QColor(0, 0, 255)) << "选中的那条没改";
    EXPECT_EQ(restyled.pixelColor(60, 35), QColor(255, 0, 0)) << "没选中的那条被一起改了";
}

/**
 * @brief 钉住「只改后续图形的默认画笔参数」不碰选中项、也不进撤销栈
 * @details 切工具时工具栏会沿用该工具自己的颜色，那是下一笔用什么；若按用户改样式处理，
 *          选中图形会被改色并压入一步撤销，Ctrl+Z 退的是颜色而不是画上去的那条。
 */
TEST_F(EngineFixture, DefaultPenParametersLeaveTheSelectionAlone)
{
    const auto rectangle = drawRectangle(QPoint(10, 10), QPoint(90, 60));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());
    ASSERT_EQ(m_engine.exportImage().pixelColor(10, 35), QColor(255, 0, 0)) << "默认红没落在左边界上，后面的对照就没有基准";

    ASSERT_TRUE(m_engine.setDefaultPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 3, .fontSize = 16, .fillStyle = 0}).has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(10, 35), QColor(255, 0, 0)) << "只改默认值却把选中图形刷成了新色";
    EXPECT_EQ(m_engine.selections().size(), 1U) << "改默认值不该动选中集";

    // 新默认值确实给了下一条：后画的这条是蓝的
    const auto second = drawRectangle(QPoint(120, 10), QPoint(190, 60));
    ASSERT_TRUE(m_engine.select(second).has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(120, 35), QColor(0, 0, 255)) << "默认值没换给后续图形";

    // 撤一次收走第二条，而不是把第一条的颜色退回去
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_FALSE(m_engine.selectionAt(QPoint(150, 35)).has_value()) << "这一撤没把第二条收走：改默认值多占了一步";
    EXPECT_EQ(m_engine.exportImage().pixelColor(10, 35), QColor(255, 0, 0)) << "第一条的颜色被一起退掉了";

    // 拒绝面与 setPenParameters 同一口径
    const auto badWidth = m_engine.setDefaultPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 0, .fontSize = 16, .fillStyle = 0});
    ASSERT_FALSE(badWidth.has_value()) << "线宽 0 被默认值入口收下了";
    EXPECT_NE(badWidth.error().message.find("正数"), std::string::npos);
}

/**
 * @brief 钉住「双向箭头」也走改样式命令：选中一条已画好的单头箭头，开双向要立刻落到它身上，撤销回单头
 * @details 样式开关记在图形自己身上：新开关加进来如果忘了进 RestyleShapeCommand，选中的那条不会变，
 *          或变了撤不回去。取样点与箭头几何用例手算的同一处：线宽 4 时头长 14，
 *          起点端三角在 (30, 63) 一带最厚，离杆身与三条边都在 1.5 格以上。
 */
TEST_F(EngineFixture, DoubleHeadedRestyleLandsOnTheSelectedArrowAndUndoesBack)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Arrow).has_value());
    m_engine.beginStroke(QPoint(20, 60));
    m_engine.moveStroke(QPoint(180, 60));
    const auto arrow = m_engine.endStroke();
    ASSERT_TRUE(arrow.has_value()) << arrow.error().message;
    ASSERT_TRUE(m_engine.select(*arrow).has_value());

    ASSERT_EQ(m_engine.exportImage().pixelColor(30, 63), QColor(255, 255, 255)) << "单头箭头在起点端该是白的，后面的对照就没基准";

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .doubleHeaded = true}).has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(30, 63), QColor(255, 0, 0)) << "开了双向，选中的那条起点端没长出第二个头";
    EXPECT_EQ(m_engine.exportImage().pixelColor(170, 63), QColor(255, 0, 0)) << "终点端的头也没了";

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(30, 63), QColor(255, 255, 255)) << "撤销没把双向退回单头";
}

/**
 * @brief 钉住马赛克粒度与高亮透明度都走改样式命令：选中项当场改档，撤销回原档
 * @details 这两个是后加的样式旋钮里最容易被漏掉的两处：penParametersOf 与 restyleShapeAt
 *          都按字段逐个抄，漏一个就等于「选中老档的图形去调档不生效」。
 *          画布换成上半白下半黑、分界在 y=50：马赛克细档（8）从 y=35 起框，
 *          取样点 (60,53) 落在跨线块 [51,59) 里、采到黑；粗档（20）的块是 [35,55)、采到白。
 *          高亮在黑底上红绿通道的读数就是 alpha 值。
 */
TEST_F(EngineFixture, MosaicGrainAndHighlightAlphaRestyleAndUndoBack)
{
    CapturedImage canvas;
    canvas.image = QImage(200, 100, QImage::Format_ARGB32_Premultiplied);
    canvas.image.fill(QColor(255, 255, 255));
    for (int y = 50; y < 100; ++y)
    {
        for (int x = 0; x < 200; ++x)
        {
            canvas.image.setPixelColor(x, y, QColor(0, 0, 0));
        }
    }
    canvas.devicePixelRatio = 1.0;
    canvas.logicalSize      = QSize(200, 100);
    canvas.screenName       = QStringLiteral("FakeScreen-1");
    m_engine.loadCanvas(canvas);

    // 马赛克：细档跨线块采到黑
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Mosaic).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .mosaicBlockSize = 8}).has_value());
    m_engine.beginStroke(QPoint(20, 35));
    m_engine.moveStroke(QPoint(120, 75));
    const auto mosaic = m_engine.endStroke();
    ASSERT_TRUE(mosaic.has_value()) << mosaic.error().message;
    EXPECT_LT(m_engine.exportImage().pixelColor(60, 53).red(), 128) << "细档该采到黑，后面的对照就没基准";

    // 改成粗档：同一个取样点变白；撤一步退回细档
    ASSERT_TRUE(m_engine.select(*mosaic).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .mosaicBlockSize = 20}).has_value());
    EXPECT_GT(m_engine.exportImage().pixelColor(60, 53).red(), 128) << "选中项的马赛克粒度没跟着改";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_LT(m_engine.exportImage().pixelColor(60, 53).red(), 128) << "撤销没把粒度退回细档";

    // 高亮透明度：黑底上 60 档 → 170 档 → 撤销
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Highlight).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 255, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .mosaicBlockSize = 20, .highlightAlpha = 60})
                        .has_value());
    m_engine.beginStroke(QPoint(20, 70));
    m_engine.moveStroke(QPoint(180, 70));
    const auto highlight = m_engine.endStroke();
    ASSERT_TRUE(highlight.has_value()) << highlight.error().message;
    EXPECT_EQ(m_engine.exportImage().pixelColor(160, 70), QColor(60, 60, 0)) << "轻档的读数不是 60";

    ASSERT_TRUE(m_engine.select(*highlight).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 255, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .mosaicBlockSize = 20, .highlightAlpha = 170})
                        .has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(160, 70), QColor(170, 170, 0)) << "选中项的高亮透明度没跟着改";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(160, 70), QColor(60, 60, 0)) << "撤销没把透明度退回轻档";
}

/**
 * @brief 钉住高亮加宽的换档与撤销：宽度记在图形自己身上，选中的那条跟着改
 * @details 窄档（2×）带宽 16、宽档（8×）带宽 64：探点取在窄档带外、宽档带内，
 *          同一个坐标在两档下的读数互为对照。改倍数是样式动作，撤销要能整条退回去。
 */
TEST_F(EngineFixture, HighlightWidthFactorRestylesAndUndoBack)
{
    CapturedImage canvas;
    canvas.image = QImage(200, 100, QImage::Format_ARGB32_Premultiplied);
    canvas.image.fill(QColor(255, 255, 255));
    for (int y = 50; y < 100; ++y)
    {
        for (int x = 0; x < 200; ++x)
        {
            canvas.image.setPixelColor(x, y, QColor(0, 0, 0));
        }
    }
    canvas.devicePixelRatio = 1.0;
    canvas.logicalSize      = QSize(200, 100);
    canvas.screenName       = QStringLiteral("FakeScreen-1");
    m_engine.loadCanvas(canvas);

    // 窄档（2×）画一条 8 线宽的高亮：带宽 16，(160,55) 落在带外
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Highlight).has_value());
    ASSERT_TRUE(
            m_engine.setPenParameters(PenParameters{.color = QColor(255, 255, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .highlightAlpha = 110, .highlightWidthFactor = 2})
                    .has_value());
    m_engine.beginStroke(QPoint(20, 70));
    m_engine.moveStroke(QPoint(180, 70));
    const auto highlight = m_engine.endStroke();
    ASSERT_TRUE(highlight.has_value()) << highlight.error().message;
    EXPECT_EQ(m_engine.exportImage().pixelColor(160, 55), QColor(0, 0, 0)) << "窄档在带外留了墨，后面的对照就没有基准";

    // 改成宽档（8×）：同一个探点进带内；撤一步退回窄档
    ASSERT_TRUE(m_engine.select(*highlight).has_value());
    ASSERT_TRUE(
            m_engine.setPenParameters(PenParameters{.color = QColor(255, 255, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .highlightAlpha = 110, .highlightWidthFactor = 8})
                    .has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(160, 55), QColor(110, 110, 0)) << "选中项的高亮加宽没跟着改";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(160, 55), QColor(0, 0, 0)) << "撤销没把加宽退回窄档，改倍数没进撤销栈";
}

/**
 * @brief 钉住圆角的开关能改在选中项上、撤销能退回去
 */
TEST_F(EngineFixture, RoundedRectRestylesAndUndoesBack)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Rectangle).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0}).has_value());
    m_engine.beginStroke(QPoint(20, 20));
    m_engine.moveStroke(QPoint(80, 80));
    const auto box = m_engine.endStroke();
    ASSERT_TRUE(box.has_value()) << box.error().message;

    // 「有墨」取深浅而不是纯白：紧贴圆角弧的探点会吃进抗锯齿的浅灰（见工具级那条的说明）
    const auto cornerInked = [this] { return m_engine.exportImage().pixelColor(21, 21).lightness() < 100; };
    ASSERT_TRUE(cornerInked()) << "直角档的角上没有墨，后面的对照没有基准";

    ASSERT_TRUE(m_engine.select(*box).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .roundedRect = true}).has_value());
    EXPECT_FALSE(cornerInked()) << "选中项改成圆角之后角还在：开关没落到那条图形上";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_TRUE(cornerInked()) << "撤销没把圆角退回直角，改开关没进撤销栈";
}

/**
 * @brief 钉住椭圆档的开关能改在选中项上、撤销能退回去
 * @details 选一条高亮，看端点外那一格：平头档到端点为止，切到椭圆档圆帽该顶出来。
 */
TEST_F(EngineFixture, EllipticalRestylesTheSelectionAndUndoesBack)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Highlight).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0}).has_value());
    m_engine.beginStroke(QPoint(60, 50));
    m_engine.moveStroke(QPoint(120, 50));
    const auto band = m_engine.endStroke();
    ASSERT_TRUE(band.has_value()) << band.error().message;

    const auto capInked = [this] { return m_engine.exportImage().pixelColor(131, 50) != QColor(255, 255, 255); };
    ASSERT_FALSE(capInked()) << "平头档的端点外就有墨，后面的对照没有基准";

    ASSERT_TRUE(m_engine.select(*band).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .elliptical = true}).has_value());
    EXPECT_TRUE(capInked()) << "选中项切成椭圆档之后端点外该有圆帽：开关没落到那条图形上";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_FALSE(capInked()) << "撤销没把椭圆档退回平头，改开关没进撤销栈";
}

/**
 * @brief 钉住刷新截图：换底图但图形、选中与撤销历史都留着
 * @details 与 loadCanvas 的分别是「清不清」一条：同一块区域再抓一帧走 refreshCanvas，
 *          要是把刚才画的那条矩形清掉了，用户刷一下屏就丢了标注。
 */
TEST_F(EngineFixture, RefreshCanvasSwapsTheBaseAndKeepsTheAnnotations)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Rectangle).has_value());
    m_engine.beginStroke(QPoint(20, 20));
    m_engine.moveStroke(QPoint(80, 60));
    const auto box = m_engine.endStroke();
    ASSERT_TRUE(box.has_value()) << box.error().message;
    ASSERT_TRUE(m_engine.select(*box).has_value());

    CapturedImage fresh;
    fresh.image = QImage(200, 100, QImage::Format_ARGB32_Premultiplied);
    fresh.image.fill(QColor(0, 0, 255)); // 新底图整块蓝，换没换一眼看得出
    fresh.devicePixelRatio = 1.0;
    fresh.logicalSize      = QSize(200, 100);
    fresh.screenName       = QStringLiteral("FakeScreen-1");
    m_engine.refreshCanvas(fresh);

    const auto drawn = m_engine.exportImage();
    EXPECT_EQ(drawn.pixelColor(150, 80), QColor(0, 0, 255)) << "底图没换成新抓的那一帧";
    EXPECT_EQ(drawn.pixelColor(20, 40), QColor(255, 0, 0)) << "刷新把画好的标注抹掉了：留着图形该是 refreshCanvas 的事";
    ASSERT_EQ(m_engine.selections().size(), 1U) << "刷新把选中也清了";

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(20, 40), QColor(0, 0, 255)) << "撤销历史没留住：撤一步该回到还没画那条的画面上";
}

/**
 * @brief 钉住线型的换档与撤销：档记在图形自己身上，选中的那条跟着改
 * @details 白底上一条 90 长的横线：实线铺满、点线按 (1,2)×线宽 断——同一段量墨点数，
 *          改档之后读数变小、撤一步又回到满。
 */
TEST_F(EngineFixture, LineStyleRestylesAndUndoesBack)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Line).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0}).has_value());
    m_engine.beginStroke(QPoint(20, 50));
    m_engine.moveStroke(QPoint(140, 50));
    const auto line = m_engine.endStroke();
    ASSERT_TRUE(line.has_value()) << line.error().message;

    const auto inkAlong = [this]
    {
        const QImage drawn = m_engine.exportImage();
        int          ink   = 0;
        for (int x = 20; x <= 140; ++x)
        {
            for (int dy = -4; dy <= 4; ++dy)
            {
                if (drawn.pixelColor(x, 50 + dy) != QColor(255, 255, 255))
                {
                    ++ink;
                    break;
                }
            }
        }
        return ink;
    };

    const int solid = inkAlong();
    ASSERT_GT(solid, 100) << "实线没铺满，后面的对照没有基准";

    ASSERT_TRUE(m_engine.select(*line).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0, .lineStyle = 2}).has_value());
    EXPECT_LT(inkAlong(), solid) << "选中项改成点线之后还是满的：线型没落到那条图形上";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(inkAlong(), solid) << "撤销没把线型退回实线，改线型没进撤销栈";
}

/**
 * @brief 钉住箭头款式与大小两档都能改在选中项上、撤销能退回去
 * @details 白底、线宽 6、尖在 (140, 50)：头长 3.5×6=21（纵深 18.2）。
 *          款式探点取轴线上离尖 12 那点：实心有芯、空心透白；
 *          大小探点取离尖 22 的纵切行数：大档（头长 30）切到芯（约 25 行），小档（头长 15）只剩杆（约 6-8 行）。
 *          两样都是样式动作、各进一次撤销栈：退一步就是原位原样。
 */
TEST_F(EngineFixture, ArrowHeadStyleAndScaleRestyleAndUndoBack)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Arrow).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 6, .fontSize = 16, .fillStyle = 0}).has_value());
    m_engine.beginStroke(QPoint(20, 50));
    m_engine.moveStroke(QPoint(140, 50));
    const auto arrow = m_engine.endStroke();
    ASSERT_TRUE(arrow.has_value()) << arrow.error().message;

    const auto innerInked = [this] { return m_engine.exportImage().pixelColor(128, 50) != QColor(255, 255, 255); };
    ASSERT_TRUE(innerInked()) << "实心档在轴线上没有芯，后面的对照没有基准";

    // 款式：实心 → 空心 → 撤回实心
    ASSERT_TRUE(m_engine.select(*arrow).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 6, .fontSize = 16, .fillStyle = 0, .arrowHeadStyle = 1}).has_value());
    EXPECT_FALSE(innerInked()) << "选中项改成空心档之后头里还填着色：款式没落到那条图形上";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_TRUE(innerInked()) << "撤销没把款式退回实心，改款式没进撤销栈";

    // 大小：小档 → 大档 → 撤回小档
    const auto inkRowsAtDepth22 = [this]
    {
        const QImage drawn = m_engine.exportImage();
        int          rows  = 0;
        for (int y = 30; y <= 70; ++y)
        {
            if (drawn.pixelColor(118, y) != QColor(255, 255, 255))
            {
                ++rows;
            }
        }
        return rows;
    };
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 6, .fontSize = 16, .fillStyle = 0, .arrowHeadScale = 2.5}).has_value());
    const int smallRows = inkRowsAtDepth22();
    ASSERT_GT(smallRows, 0) << "小档在离尖 22 处连杆都没切到，后面的对照没有基准";
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 6, .fontSize = 16, .fillStyle = 0, .arrowHeadScale = 5.0}).has_value());
    EXPECT_GT(inkRowsAtDepth22(), smallRows * 2) << "选中项改成大档之后那一列还是只有杆：大小没落到那条图形上";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(inkRowsAtDepth22(), smallRows) << "撤销没把大小退回小档，改大小没进撤销栈";
}

namespace
{
    /// 用文字工具在指定位置放一条文字，返回它的位置
    AnnotationSelection placeText(AnnotationEngine &engine, const QPoint &at, const QString &text)
    {
        EXPECT_TRUE(engine.setActiveTool(ToolKind::Text).has_value());
        engine.beginStroke(at);
        EXPECT_TRUE(engine.setPendingText(text).has_value());
        const auto committed = engine.endStroke();
        EXPECT_TRUE(committed.has_value()) << "这条文字没落定：内容或位置被当成退化了";
        return committed.value_or(AnnotationSelection{});
    }

    /**
     * @brief 钉住改号入口穿过引擎之后读数与落号同一口径
     * @details 号落在牌子上，引擎这一层能核对的是「下一个号是多少」；牌子上的数字由 NumberTool 那一条直测钉住。
     */
    TEST_F(EngineFixture, NextNumberOverrideGoesThroughTheEngine)
    {
        EXPECT_EQ(m_engine.nextNumber(), 1) << "一条都没有时下一个号该是 1";

        ASSERT_TRUE(m_engine.setNextNumber(5).has_value());
        EXPECT_EQ(m_engine.nextNumber(), 5);

        ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Number).has_value());
        m_engine.beginStroke(QPoint(30, 30));
        ASSERT_TRUE(m_engine.endStroke().has_value());
        EXPECT_EQ(m_engine.nextNumber(), 6) << "落了一号之后下一个号该顺下去";

        m_engine.resetNumbering();
        EXPECT_EQ(m_engine.nextNumber(), 2) << "回到自动口径该按现有条数 +1（已经落了一条）";
    }

    /**
     * @brief 钉住计数组穿过引擎：切到第 2 组后下一个号回到 1，第 1 组的进度不受影响
     */
    TEST_F(EngineFixture, NumberGroupsGoThroughTheEngine)
    {
        ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Number).has_value());
        m_engine.beginStroke(QPoint(30, 30));
        ASSERT_TRUE(m_engine.endStroke().has_value());
        EXPECT_EQ(m_engine.nextNumber(), 2) << "第 1 组落了一条，下一个号该是 2";

        ASSERT_TRUE(m_engine.setNumberGroup(2).has_value());
        EXPECT_EQ(m_engine.numberGroup(), 2);
        EXPECT_EQ(m_engine.nextNumber(), 1) << "第 2 组该从自己的 1 开始";
        m_engine.beginStroke(QPoint(40, 40));
        ASSERT_TRUE(m_engine.endStroke().has_value());
        EXPECT_EQ(m_engine.nextNumber(), 2);

        ASSERT_TRUE(m_engine.setNumberGroup(1).has_value());
        EXPECT_EQ(m_engine.nextNumber(), 2) << "切回第 1 组该接着自己的进度走（下一条仍是 2；按总条数算会读出 3）";
    }

} // namespace

/**
 * @brief 钉住「改已放下的文字」这一步可撤销、可重做，并且真的改到渲染
 * @details 打错一个字不该要重画一遍：改内容是一步独立操作，Ctrl+Z 回到改之前那一份，
 *          而不是把整条抹掉。像素对照证明改动落到了导出图上，不是只记在数据里。
 */
TEST_F(EngineFixture, SelectedTextCanBeReEditedAndUndone)
{
    const auto text = placeText(m_engine, QPoint(20, 20), QStringLiteral("AB"));
    ASSERT_TRUE(m_engine.select(text).has_value());
    ASSERT_TRUE(m_engine.textOfSelection().has_value());
    EXPECT_EQ(*m_engine.textOfSelection(), QStringLiteral("AB"));

    const QImage before = m_engine.exportImage();
    ASSERT_TRUE(m_engine.setTextOfSelection(QStringLiteral("CD")).has_value());
    EXPECT_EQ(*m_engine.textOfSelection(), QStringLiteral("CD")) << "改完再读回来还是旧内容，改动没落到那条图形上";
    EXPECT_NE(m_engine.exportImage(), before) << "内容改了但导出图一模一样，渲染读的不是这一格";

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(*m_engine.textOfSelection(), QStringLiteral("AB")) << "撤销把整条抹掉了，而不是退回改之前那一份文字";
    EXPECT_EQ(m_engine.exportImage(), before) << "撤销后的画面没回到改之前";

    ASSERT_TRUE(m_engine.redo().has_value());
    EXPECT_EQ(*m_engine.textOfSelection(), QStringLiteral("CD")) << "重做没把改动再放回来";
}

/**
 * @brief 钉住改文字的四种拒法，每种都给出路
 * @details 「选中的不是文字」与「那条已经不在了」如果都被当成成功，用户会以为改完了；
 *          空文本要指到 Delete 那一条，否则想撤掉一条文字的人只能改成空格再删。
 */
TEST_F(EngineFixture, TextEditingRefusesWrongTargetsWithReasons)
{
    EXPECT_FALSE(m_engine.setTextOfSelection(QStringLiteral("x")).has_value()) << "没选中也能改，等于改到上一条身上";
    EXPECT_NE(m_engine.setTextOfSelection(QStringLiteral("x")).error().message.find("双击"), std::string::npos);

    const auto rectangle = drawRectangle(QPoint(10, 10), QPoint(90, 60));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());
    const auto wrongTool = m_engine.setTextOfSelection(QStringLiteral("x"));
    ASSERT_FALSE(wrongTool.has_value()) << "矩形被当成可以改文字的目标";
    EXPECT_FALSE(m_engine.textOfSelection().has_value()) << "选中的不是文字，还回了一份内容";

    const auto reText = placeText(m_engine, QPoint(120, 20), QStringLiteral("AB"));
    ASSERT_TRUE(m_engine.select(reText).has_value());
    const auto empty = m_engine.setTextOfSelection(QString());
    ASSERT_FALSE(empty.has_value()) << "空文本被收下，画布上会留一条看不见的图形";
    EXPECT_NE(empty.error().message.find("Delete"), std::string::npos) << "空文本要指到「删掉这一条」那条路";

    // 撤销会把选中项一起作废（见 UndoInvalidatesStaleSelection），这时改文字报的是「没选中，先双击」：
    // 两种说法都给出路，且都不许悄悄改到别的那一条上
    ASSERT_TRUE(m_engine.undo().has_value());
    const auto stale = m_engine.setTextOfSelection(QStringLiteral("CD"));
    ASSERT_FALSE(stale.has_value()) << "被撤销掉的图形还能改文字";
    EXPECT_NE(stale.error().message.find("双击"), std::string::npos) << stale.error().message;
}

/**
 * @brief 钉住文字的字体族/粗体/斜体三件也走改样式命令：选中那条当场变，撤销回原样
 * @details 三个字段与马赛克粒度、高亮透明度同属「后加的样式旋钮」：penParametersOf 与
 *          restyleShapeAt 都按字段逐个抄，漏一个就是「选中老样式的文字调样式不生效」。
 *          墨点计数在字体与平台之间都成立——粗体的笔画更厚，非白像素必然更多。
 */
TEST_F(EngineFixture, TextStyleRestyleLandsOnTheSelectedTextAndUndoesBack)
{
    const auto inkIn = [this](const QRect &box)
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

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 24, .fillStyle = 0}).has_value());
    const auto text = placeText(m_engine, QPoint(20, 50), QStringLiteral("MM"));
    ASSERT_TRUE(m_engine.select(text).has_value());

    const QRect box(10, 20, 180, 45);
    const auto  regularInk = inkIn(box);
    ASSERT_GT(regularInk, 0) << "常规档一个字都没画出来，后面的对照就没有意义";

    // 开粗体：选中这条的墨点变多；撤一步回常规
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 0), .lineWidth = 4, .fontSize = 24, .fillStyle = 0, .textBold = true}).has_value());
    EXPECT_GT(inkIn(box), regularInk) << "选中这条文字的粗体没跟着开";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(inkIn(box), regularInk) << "撤销没把粗体退回常规档";
}

/**
 * @brief 钉住描边与底板也走改样式命令：灰底上的亮格计数当场变，撤销回原样
 * @details 两个字段与文字样式三件同属「后加的样式旋钮」：penParametersOf 与 restyleShapeAt
 *          都按字段逐个抄，漏一个就是「选中老样式的文字调效果不生效」。
 *          画布换成中灰 128：红字（深色）的描边与底板都取白——亮格（三通道 >200）在不开效果时
 *          一个都没有，开了就成片出现，两处各按这个口径比。改样式撤销不改图形索引，
 *          第二处重新选中只是让判据不依赖撤销后的选中集。
 */
TEST_F(EngineFixture, TextPlateAndOutlineRestyleAndUndoBack)
{
    CapturedImage canvas;
    canvas.image = QImage(200, 100, QImage::Format_ARGB32_Premultiplied);
    canvas.image.fill(QColor(128, 128, 128));
    canvas.devicePixelRatio = 1.0;
    canvas.logicalSize      = QSize(200, 100);
    canvas.screenName       = QStringLiteral("FakeScreen-1");
    m_engine.loadCanvas(canvas);

    const auto brightIn = [this](const QRect &box)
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

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 24, .fillStyle = 0}).has_value());
    const auto text = placeText(m_engine, QPoint(20, 60), QStringLiteral("H"));
    ASSERT_TRUE(m_engine.select(text).has_value());

    const QRect box(10, 20, 180, 70);
    ASSERT_EQ(brightIn(box), 0) << "灰底红字不该有亮格，后面的对照就没基准";

    // 开描边：白轮廓进来
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 24, .fillStyle = 0, .textOutline = true}).has_value());
    EXPECT_GT(brightIn(box), 0) << "选中这条文字的描边没跟着开";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(brightIn(box), 0) << "撤销没把描边退回去";

    // 开底板：白板叠灰出 227，也是亮格；改样式撤销不动图形索引，选中项还指着这一条
    ASSERT_EQ(m_engine.selections().size(), 1U) << "改样式撤销把选中项一起作废了";
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 24, .fillStyle = 0, .textBackground = true}).has_value());
    EXPECT_GT(brightIn(box), 0) << "选中这条文字的底板没跟着开";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(brightIn(box), 0) << "撤销没把底板退回去";
}

/**
 * @brief 钉住描边色档也走改样式命令：自动档的白轮廓切到黑档当场消失、撤销回自动
 * @details 与上面那条同一个灰底装置，但这里只做一次改样式：连续两次改样式会被撤销栈
 *          合并成一步（引擎对同一条图形的样式命令有 merge），那样「撤销一次」回的是两处
 *          改动之前的状态，判据就指错了地方。
 */
TEST_F(EngineFixture, TextStrokeColorRestylesAndUndoesBack)
{
    CapturedImage canvas;
    canvas.image = QImage(200, 100, QImage::Format_ARGB32_Premultiplied);
    canvas.image.fill(QColor(128, 128, 128));
    canvas.devicePixelRatio = 1.0;
    canvas.logicalSize      = QSize(200, 100);
    canvas.screenName       = QStringLiteral("FakeScreen-1");
    m_engine.loadCanvas(canvas);

    const auto brightIn = [this](const QRect &box)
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

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 24, .fillStyle = 0, .textOutline = true}).has_value());
    const auto  text = placeText(m_engine, QPoint(20, 60), QStringLiteral("H"));
    const QRect box(10, 20, 180, 70);
    ASSERT_GT(brightIn(box), 0) << "自动档的白轮廓没画出来，后面的对照没有基准";

    ASSERT_TRUE(m_engine.select(text).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 24, .fillStyle = 0, .textOutline = true, .textStrokeColorStep = 2})
                        .has_value());
    EXPECT_EQ(brightIn(box), 0) << "切到黑档之后白轮廓还在：描边色档没落到那条图形上";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_GT(brightIn(box), 0) << "撤销没把描边色退回自动档";
}

/**
 * @brief 钉住描边粗细档也走改样式命令：切到细档那一圈立刻变薄、撤销回中档
 * @details 白字画在白底上、描边指定黑档：非白像素只可能来自描边那一圈（字身与底同色，数不出来）。
 *          与描边色那条同样只做一次改样式——连着两次会被撤销栈合并成一步，「撤销一次」回的就是两处之前的状态。
 */
TEST_F(EngineFixture, TextOutlineWidthRestylesAndUndoesBack)
{
    const auto inkIn = [this](const QRect &box)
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

    ASSERT_TRUE(
            m_engine.setPenParameters(PenParameters{.color = QColor(255, 255, 255), .lineWidth = 4, .fontSize = 24, .fillStyle = 0, .textOutline = true, .textStrokeColorStep = 2})
                    .has_value());
    const auto  text = placeText(m_engine, QPoint(20, 50), QStringLiteral("H"));
    const QRect box{QPoint(10, 20), QPoint(120, 55)};
    const auto  middleInk = inkIn(box);
    ASSERT_GT(middleInk, 0) << "默认那一档的轮廓没画出来，后面的对照没有基准";

    ASSERT_TRUE(m_engine.select(text).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color                = QColor(255, 255, 255),
                                                        .lineWidth            = 4,
                                                        .fontSize             = 24,
                                                        .fillStyle            = 0,
                                                        .textOutline          = true,
                                                        .textStrokeColorStep  = 2,
                                                        .textOutlineWidthStep = 0})
                        .has_value());
    EXPECT_LT(inkIn(box), middleInk) << "切到细档之后轮廓还是那么厚：粗细档没落到那条图形上";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(inkIn(box), middleInk) << "撤销没把粗细退回默认那一档";
}

/**
 * @brief 钉住底板色档也走改样式命令：黑档垫出一整块板、撤销退回自动档
 * @details 白底上红字的自动档取白（与底同色，多出的是看不见的白），切到黑档多出来的是一整块板，
 *          所以判据按增量给下限（+200 格），而不是「多了一个像素」——后者在字身重画时也能凑出来。
 */
TEST_F(EngineFixture, TextPlateColorRestylesAndUndoesBack)
{
    const auto inkIn = [this](const QRect &box)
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

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 24, .fillStyle = 0, .textBackground = true}).has_value());
    const auto  text = placeText(m_engine, QPoint(20, 50), QStringLiteral("H"));
    const QRect box{QPoint(10, 20), QPoint(120, 55)};
    const auto  automaticInk = inkIn(box);
    ASSERT_GT(automaticInk, 0) << "红字本身没画出来，后面的对照没有基准";

    ASSERT_TRUE(m_engine.select(text).has_value());
    ASSERT_TRUE(
            m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 24, .fillStyle = 0, .textBackground = true, .textPlateColorStep = 2})
                    .has_value());
    EXPECT_GT(inkIn(box), automaticInk + 200) << "切到黑档没垫出那一块板，底板色档没落到那条图形上";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(inkIn(box), automaticInk) << "撤销没把底板色退回自动档";
}

/**
 * @brief 钉住层叠按创建顺序跨工具生效：后画的压住先画的
 * @details 旧口径是按工具登记顺序画（椭圆永远盖得住矩形，与画的先后无关）；
 *          层叠号改成落定发号之后，后画的必须先被点中——这条同时钉住「发号、绘制、
 *          命中」三处读同一个号。取样区：两块图形盖同一片，中心像素看得到谁在上面；
 *          命中探针取椭圆环上的点（椭圆的内里在命中判定上不算环，见椭圆那一条直测）。
 */
TEST_F(EngineFixture, LaterShapesStackOnTopAcrossTools)
{
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Ellipse).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 3, .fontSize = 16, .fillStyle = 2}).has_value());
    m_engine.beginStroke(QPoint(20, 20));
    m_engine.moveStroke(QPoint(120, 80));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Rectangle).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 3, .fontSize = 16, .fillStyle = 2}).has_value());
    m_engine.beginStroke(QPoint(20, 20));
    m_engine.moveStroke(QPoint(120, 80));
    ASSERT_TRUE(m_engine.endStroke().has_value());

    EXPECT_EQ(m_engine.exportImage().pixelColor(70, 50), QColor(0, 0, 255)) << "后画的矩形没压住先画的椭圆";
    const auto hit = m_engine.selectionAt(QPoint(70, 20));
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->tool, ToolKind::Rectangle) << "命中没跟着层叠走：点的是看得见的蓝";

    ASSERT_TRUE(m_engine.select(AnnotationSelection{ToolKind::Ellipse, 0}).has_value());
    ASSERT_TRUE(m_engine.bringSelectionToFront().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(70, 50), QColor(255, 0, 0)) << "置顶没把椭圆提到矩形之上";
    const auto raisedHit = m_engine.selectionAt(QPoint(70, 20));
    ASSERT_TRUE(raisedHit.has_value());
    EXPECT_EQ(raisedHit->tool, ToolKind::Ellipse) << "置顶之后命中还在下面的矩形上";

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(70, 50), QColor(0, 0, 255)) << "撤销没把层叠顺序退回去";
}

/**
 * @brief 钉住上移/下移/置顶/置底，且已经在端点的再按一次是空动作
 * @details 空动作若进了撤销栈，用户按一次「置顶」再按 Ctrl+Z，撤掉的是上一步真实操作——
 *          这条用「连按两次置顶，撤一次该回到下移后的状态」把空动作钉出来。
 *          两条实心矩形盖同一块地，中心像素就是层叠读数。
 */
TEST_F(EngineFixture, RaiseLowerFrontBackMoveAndNoOpAtTheBoundaryCarriesNoUndoStep)
{
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 3, .fontSize = 16, .fillStyle = 2}).has_value());
    drawRectangle(QPoint(10, 10), QPoint(90, 60));

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 3, .fontSize = 16, .fillStyle = 2}).has_value());
    drawRectangle(QPoint(10, 10), QPoint(90, 60));

    const AnnotationSelection second{ToolKind::Rectangle, 1};
    const auto                centerColor = [this] { return m_engine.exportImage().pixelColor(50, 35); };
    EXPECT_EQ(centerColor(), QColor(0, 0, 255)) << "后画的该在上面，后面的对照就没基准";

    // 下移一层：蓝的沉到红的下面
    ASSERT_TRUE(m_engine.select(second).has_value());
    ASSERT_TRUE(m_engine.lowerSelection().has_value());
    EXPECT_EQ(centerColor(), QColor(255, 0, 0)) << "下移一层没生效";

    // 置顶：蓝的回到最上面
    ASSERT_TRUE(m_engine.bringSelectionToFront().has_value());
    EXPECT_EQ(centerColor(), QColor(0, 0, 255)) << "置顶没生效";

    // 已经在最上面，再置顶是空动作：撤销一次该回到「下移之后」（红），而不是原地不动
    ASSERT_TRUE(m_engine.bringSelectionToFront().has_value());
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(centerColor(), QColor(255, 0, 0)) << "空动作进了撤销栈：这一撤撤掉了上一次真操作";

    // 再撤一步：把「下移」收回去，蓝的回到上面
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(centerColor(), QColor(0, 0, 255)) << "第二次撤销没把下移收回";

    // 置底：蓝的一沉到底
    ASSERT_TRUE(m_engine.select(second).has_value());
    ASSERT_TRUE(m_engine.sendSelectionToBack().has_value());
    EXPECT_EQ(centerColor(), QColor(255, 0, 0)) << "置底没生效";

    // 上移一层：蓝的又回到上面
    ASSERT_TRUE(m_engine.raiseSelection().has_value());
    EXPECT_EQ(centerColor(), QColor(0, 0, 255)) << "上移一层没生效";
}

/**
 * @brief 钉住选中集：加选、反选与整组删除（一步撤销）
 */
TEST_F(EngineFixture, SelectionSetSupportsAddToggleAndGroupDelete)
{
    const auto first  = drawRectangle(QPoint(10, 10), QPoint(50, 40));
    const auto second = drawRectangle(QPoint(60, 10), QPoint(100, 40));

    ASSERT_TRUE(m_engine.select(first).has_value());
    EXPECT_EQ(m_engine.selections().size(), 1U);

    ASSERT_TRUE(m_engine.addToSelection(second).has_value());
    EXPECT_EQ(m_engine.selections().size(), 2U) << "加选没进选中集";
    ASSERT_TRUE(m_engine.addToSelection(second).has_value());
    EXPECT_EQ(m_engine.selections().size(), 2U) << "同一条加选两次造出了重复项，之后整组移动会把它挪两倍";

    ASSERT_TRUE(m_engine.toggleSelection(first).has_value());
    ASSERT_EQ(m_engine.selections().size(), 1U) << "反选没把选中的那条摘掉";
    EXPECT_EQ(m_engine.selections().front().shapeIndex, second.shapeIndex) << "反选摘错了对象";

    ASSERT_TRUE(m_engine.toggleSelection(first).has_value());
    EXPECT_EQ(m_engine.selections().size(), 2U) << "反选没能把摘掉的那条再加回来";

    ASSERT_TRUE(m_engine.removeSelection().has_value());
    EXPECT_TRUE(m_engine.selections().empty());
    EXPECT_FALSE(m_engine.selectionAt(QPoint(10, 25)).has_value()) << "整组删除漏了第一条";
    EXPECT_FALSE(m_engine.selectionAt(QPoint(60, 25)).has_value()) << "整组删除漏了第二条";

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_TRUE(m_engine.selectionAt(QPoint(10, 25)).has_value()) << "一次撤销没把整组放回来";
    EXPECT_TRUE(m_engine.selectionAt(QPoint(60, 25)).has_value()) << "撤销只放回来了其中一条";
}

/**
 * @brief 钉住多选整组挪与整组改样式各是一步撤销
 * @details 多选若逐条压命令，拖一趟要点好几下 Ctrl+Z 才退得回去，改一次颜色同理。
 */
TEST_F(EngineFixture, MultiSelectionMovesAndRestylesAsOneUndoStep)
{
    const auto first  = drawRectangle(QPoint(10, 10), QPoint(50, 40));
    const auto second = drawRectangle(QPoint(60, 10), QPoint(100, 40));
    ASSERT_TRUE(m_engine.select(first).has_value());
    ASSERT_TRUE(m_engine.addToSelection(second).has_value());

    ASSERT_TRUE(m_engine.moveSelectionBy(QPoint(20, 0)).has_value());
    const auto moved = m_engine.exportImage();
    EXPECT_NE(moved.pixelColor(30, 25), QColor(255, 255, 255)) << "第一条没跟着整组挪";
    EXPECT_NE(moved.pixelColor(80, 25), QColor(255, 255, 255)) << "第二条没跟着整组挪";
    EXPECT_EQ(moved.pixelColor(10, 25), QColor(255, 255, 255)) << "第一条的原位还留着墨";

    ASSERT_TRUE(m_engine.undo().has_value());
    const auto back = m_engine.exportImage();
    EXPECT_NE(back.pixelColor(10, 25), QColor(255, 255, 255)) << "一次撤销没把整组挪回去";
    EXPECT_NE(back.pixelColor(60, 25), QColor(255, 255, 255)) << "一次撤销只退回了其中一条";
    EXPECT_EQ(back.pixelColor(30, 25), QColor(255, 255, 255)) << "撤销只退了一半";

    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 3, .fontSize = 16, .fillStyle = 0}).has_value());
    const auto restyled = m_engine.exportImage();
    EXPECT_EQ(restyled.pixelColor(10, 25), QColor(0, 0, 255)) << "整组改样式漏了第一条";
    EXPECT_EQ(restyled.pixelColor(60, 25), QColor(0, 0, 255)) << "整组改样式漏了第二条";

    ASSERT_TRUE(m_engine.undo().has_value());
    const auto reverted = m_engine.exportImage();
    EXPECT_EQ(reverted.pixelColor(10, 25), QColor(255, 0, 0)) << "一次撤销没把整组样式退回去";
    EXPECT_EQ(reverted.pixelColor(60, 25), QColor(255, 0, 0)) << "一次撤销只退回了其中一条的样式";
}

/**
 * @brief 钉住手柄框的八枚点与选中项的几何对上
 */
TEST_F(EngineFixture, SelectionFrameCarriesTheEightHandles)
{
    const auto rectangle = drawRectangle(QPoint(20, 30), QPoint(100, 70));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());

    const auto frame = m_engine.selectionFrame();
    ASSERT_TRUE(frame.has_value()) << "选中一条时该有手柄框";
    // 外接框按 QRectF 的包含口径量：QRect(20,30,81,41) 转成 QRectF 后右边在 101、下边在 71
    EXPECT_DOUBLE_EQ((*frame)[0].x(), 20.0);
    EXPECT_DOUBLE_EQ((*frame)[0].y(), 30.0);  // 左上
    EXPECT_DOUBLE_EQ((*frame)[2].x(), 101.0); // 右上
    EXPECT_DOUBLE_EQ((*frame)[2].y(), 30.0);
    EXPECT_DOUBLE_EQ((*frame)[4].x(), 101.0); // 右下
    EXPECT_DOUBLE_EQ((*frame)[4].y(), 71.0);

    // 多选不给手柄框
    const auto other = drawRectangle(QPoint(120, 30), QPoint(160, 70));
    ASSERT_TRUE(m_engine.addToSelection(other).has_value());
    EXPECT_FALSE(m_engine.selectionFrame().has_value()) << "多选还给手柄框，界面会按哪条画无法交代";
}

/**
 * @brief 钉住缩放拖动：从开场那一份重算、一趟是一步撤销
 * @details 每次 update 都拿开场时的外接框重算，所以中间的取整不会一格格攒成漂移；
 *          判据取「终点拖到哪、边就落在哪」与「撤一次回到开场之前」两处。
 */
TEST_F(EngineFixture, HandleDragResizesAndUndoesInOneStep)
{
    const auto rectangle = drawRectangle(QPoint(20, 30), QPoint(100, 70));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());

    ASSERT_TRUE(m_engine.beginSelectionDrag(SelectionHandle::Right, QPoint(100, 50)).has_value());
    ASSERT_TRUE(m_engine.updateSelectionDrag(QPoint(130, 50), {}).has_value());
    ASSERT_TRUE(m_engine.updateSelectionDrag(QPoint(160, 50), {}).has_value());
    m_engine.endSelectionDrag();

    const auto bounds = m_engine.selectionBounds();
    ASSERT_TRUE(bounds.has_value());
    EXPECT_NEAR(bounds->right(), 160, 2.5) << "右边没跟着手柄走到终点";
    EXPECT_EQ(m_engine.exportImage().pixelColor(158, 50), QColor(255, 0, 0)) << "新右边线上该有墨";
    EXPECT_EQ(m_engine.exportImage().pixelColor(170, 50), QColor(255, 255, 255)) << "右边线之外不该有墨";

    ASSERT_TRUE(m_engine.undo().has_value());
    const auto undone = m_engine.selectionBounds();
    ASSERT_TRUE(undone.has_value());
    EXPECT_NEAR(undone->right(), 100, 1.5) << "一次撤销没回到开场之前（中间两次 update 占了两步？）";
    EXPECT_EQ(m_engine.exportImage().pixelColor(158, 50), QColor(255, 255, 255)) << "撤销后伸出去的那一段还留着";
}

/**
 * @brief 钉住两趟独立的手柄拖动各占一步撤销
 * @details 手柄拖动也按手势号合并：开场时若只顾着重算几何、不换手势号，同一图形先后拖两趟
 *          会被撤销栈并成一步，按一次 Ctrl+Z 退回两趟之前。判据落在第二趟的终点与一次撤销后的右边界：
 *          撤销只该退掉第二趟，图形应停在第一趟的 130 而不是回到开场的 101。
 */
TEST_F(EngineFixture, SeparateHandleDragsUndoIndependently)
{
    const auto rectangle = drawRectangle(QPoint(20, 30), QPoint(100, 70));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());

    // 第一趟：右中手柄从 100 拖到 130
    ASSERT_TRUE(m_engine.beginSelectionDrag(SelectionHandle::Right, QPoint(100, 50)).has_value());
    ASSERT_TRUE(m_engine.updateSelectionDrag(QPoint(130, 50), {}).has_value());
    m_engine.endSelectionDrag();
    auto bounds = m_engine.selectionBounds();
    ASSERT_TRUE(bounds.has_value());
    EXPECT_NEAR(bounds->right(), 130, 2.5) << "第一趟手柄拖动没把右边带到 130";

    // 第二趟：从 130 继续拖到 160
    ASSERT_TRUE(m_engine.beginSelectionDrag(SelectionHandle::Right, QPoint(130, 50)).has_value());
    ASSERT_TRUE(m_engine.updateSelectionDrag(QPoint(160, 50), {}).has_value());
    m_engine.endSelectionDrag();
    bounds = m_engine.selectionBounds();
    ASSERT_TRUE(bounds.has_value());
    EXPECT_NEAR(bounds->right(), 160, 2.5) << "第二趟手柄拖动没把右边带到 160";

    ASSERT_TRUE(m_engine.undo().has_value());
    const auto afterOneUndo = m_engine.selectionBounds();
    ASSERT_TRUE(afterOneUndo.has_value()) << "撤销缩放不该把选中项一起作废";
    EXPECT_NEAR(afterOneUndo->right(), 130, 2.5) << "一次撤销把两趟独立手柄拖动都退了：开场时没换手势号";
}

/**
 * @brief 钉住拖动档从引擎一路走到几何：按住 Ctrl 拖右边＝以中心为不动点、两侧对向一起让
 * @details 原框 (20,30)-(101,71)，中心 x=60.5；右边拖到 120 时半程 59.5，左边该跟到 1。
 *          不带这一档时左边会留在 20——断言左边走了，才能证明修饰键真进了几何，而不是把
 *          「右边到了 120」这句普通缩放也满足的话当真。
 */
TEST_F(EngineFixture, HandleDragHonorsTheFromCenterSwitch)
{
    const auto rectangle = drawRectangle(QPoint(20, 30), QPoint(100, 70));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());

    ASSERT_TRUE(m_engine.beginSelectionDrag(SelectionHandle::Right, QPoint(100, 50)).has_value());
    ASSERT_TRUE(m_engine.updateSelectionDrag(QPoint(120, 50), SelectionDragModifiers{.fromCenter = true}).has_value());
    m_engine.endSelectionDrag();

    const auto bounds = m_engine.selectionBounds();
    ASSERT_TRUE(bounds.has_value());
    EXPECT_NEAR(bounds->left(), 1.0, 2.5) << "Ctrl 档没把左边对向带出来（修饰键没走到几何）";
    EXPECT_NEAR(bounds->right(), 120.0, 2.5) << "右边该落在拖动点上";
}

/**
 * @brief 钉住旋转拖动：绕外接框中心转到位、可撤销；先转后缩时伸缩走图形自己的轴
 * @details 起始点在正上方（-90° 方向）、终点在正右方：增量正好 +90°。
 *          转 90° 后原来的右边线立到下方、上边线立到右侧，用像素与手柄框两处核对。
 */
TEST_F(EngineFixture, HandleDragRotatesAboutTheCenterAndUndoes)
{
    const auto rectangle = drawRectangle(QPoint(40, 40), QPoint(120, 60));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(80, 40), QColor(255, 0, 0)) << "靶子不对：上边线该在 y=40";

    ASSERT_TRUE(m_engine.beginSelectionDrag(SelectionHandle::Rotate, QPoint(80, 16)).has_value());
    ASSERT_TRUE(m_engine.updateSelectionDrag(QPoint(130, 50), {}).has_value());
    m_engine.endSelectionDrag();

    const auto frame = m_engine.selectionFrame();
    ASSERT_TRUE(frame.has_value());
    EXPECT_NEAR((*frame)[0].x(), 90.0, 1.5) << "转 90° 后左上角该转到 (90,10) 一带";
    EXPECT_NEAR((*frame)[0].y(), 10.0, 1.5);

    const auto turned = m_engine.exportImage();
    EXPECT_EQ(turned.pixelColor(80, 40), QColor(255, 255, 255)) << "转完之后原上边线那里该是空心的内里";
    EXPECT_EQ(turned.pixelColor(90, 50), QColor(255, 0, 0)) << "原来的上边线转到右侧：x=90 一带该有墨";

    // 命中走同一条旋转映射：点转过来的新位置有、点旧位置不该再有
    EXPECT_TRUE(m_engine.selectionAt(QPoint(90, 50)).has_value()) << "转过来的那条边点不中：命中没跟着旋转映射";
    EXPECT_FALSE(m_engine.selectionAt(QPoint(40, 50)).has_value()) << "旧位置还能点中：命中没跟着旋转映射";

    ASSERT_TRUE(m_engine.undo().has_value());
    const auto back = m_engine.exportImage();
    EXPECT_EQ(back.pixelColor(80, 40), QColor(255, 0, 0)) << "撤销没把旋转退回去";
    EXPECT_EQ(back.pixelColor(90, 50), QColor(255, 255, 255)) << "撤销后转出去的那条边还留着墨";
    EXPECT_TRUE(m_engine.selectionAt(QPoint(40, 50)).has_value()) << "撤销后原位该又能点中";
}

/**
 * @brief 钉住复制粘贴：副本按层叠抄、逐次偏移、整批一步撤销
 */
TEST_F(EngineFixture, CopyPasteDuplicatesWithGrowingOffsetAndOneStepUndo)
{
    ASSERT_FALSE(m_engine.pasteClipboard().has_value()) << "空剪贴板也能粘贴，画布上会凭空冒出东西";
    EXPECT_NE(m_engine.pasteClipboard().error().message.find("Ctrl+C"), std::string::npos) << "空剪贴板的提示该指出复制那一步";

    const auto rectangle = drawRectangle(QPoint(10, 10), QPoint(60, 40));
    ASSERT_FALSE(m_engine.copySelection().has_value()) << "没选中也能复制";
    ASSERT_TRUE(m_engine.select(rectangle).has_value());
    ASSERT_TRUE(m_engine.copySelection().has_value());

    ASSERT_TRUE(m_engine.pasteClipboard().has_value());
    ASSERT_EQ(m_engine.selections().size(), 1U) << "粘出来的该成为新的选中集";
    EXPECT_EQ(m_engine.selections().front().shapeIndex, 1);
    const auto firstCopy = m_engine.selectionBounds();
    ASSERT_TRUE(firstCopy.has_value());
    EXPECT_EQ(firstCopy->topLeft(), QPoint(18, 18)) << "第一份副本该带一格偏移（+8,+8）";
    EXPECT_EQ(m_engine.exportImage().pixelColor(18, 30), QColor(255, 0, 0)) << "副本的左边缘该落在 x=18";

    ASSERT_TRUE(m_engine.pasteClipboard().has_value());
    const auto secondCopy = m_engine.selectionBounds();
    ASSERT_TRUE(secondCopy.has_value());
    EXPECT_EQ(secondCopy->topLeft(), QPoint(26, 26)) << "第二次粘贴该再多偏一格，两次不会完全叠住";

    // 两次粘贴各占一步：撤一次少一份副本，再撤一次全没
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(26, 30), QColor(255, 255, 255)) << "撤销没把第二份副本收走";
    EXPECT_EQ(m_engine.exportImage().pixelColor(18, 30), QColor(255, 0, 0)) << "撤一次却把两份都收走了";
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(18, 30), QColor(255, 255, 255)) << "撤销没把第一份副本收走";
    EXPECT_NE(m_engine.exportImage().pixelColor(10, 30), QColor(255, 255, 255)) << "原件被一起收走了";

    ASSERT_TRUE(m_engine.redo().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(18, 30), QColor(255, 0, 0)) << "重做没把第一份副本放回来";

    // 多选整组复制出两份副本：一次粘贴是一步，Ctrl+Z 一下该把整批一起收走。
    // 新画两条互不重叠的矩形，让两份副本各有一条能单独探到的左边缘（复用旧图形的话
    // 新一轮粘贴的偏移又从 +8 起，副本会正好叠在既有副本上，探针分不出谁在谁不在）
    const auto third  = drawRectangle(QPoint(60, 60), QPoint(110, 90));
    const auto fourth = drawRectangle(QPoint(120, 60), QPoint(170, 90));
    ASSERT_TRUE(m_engine.select(third).has_value());
    ASSERT_TRUE(m_engine.addToSelection(fourth).has_value());
    ASSERT_TRUE(m_engine.copySelection().has_value());
    ASSERT_TRUE(m_engine.pasteClipboard().has_value());
    ASSERT_EQ(m_engine.selections().size(), 2U) << "两份副本该一起成为选中集";
    EXPECT_EQ(m_engine.exportImage().pixelColor(68, 75), QColor(255, 0, 0)) << "第一份副本没落位（左边缘该在 x=68）";
    EXPECT_EQ(m_engine.exportImage().pixelColor(128, 75), QColor(255, 0, 0)) << "第二份副本没落位（左边缘该在 x=128）";

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(m_engine.exportImage().pixelColor(68, 75), QColor(255, 255, 255)) << "一次撤销没收走整批：粘贴没包成一步";
    EXPECT_EQ(m_engine.exportImage().pixelColor(128, 75), QColor(255, 255, 255)) << "一次撤销只收走了其中一份副本";
}

/**
 * @brief 钉住批量打码：两条马赛克一次插入、框内像素确实变了、框外不动，一次撤销全退
 * @details 底图铺成逐像素渐变的彩色格：马赛克的取样块与原像素才会差得开。
 *          第二条框带椭圆档，方角必须留着原像素；第二条框也成为选中集的一格。
 */
TEST_F(EngineFixture, AddRedactionsInsertsMosaicBoxesAsOneUndoableBatch)
{
    loadColorfulCanvas();
    const QImage original = m_engine.exportImage();

    const QRect                           firstBox(20, 20, 60, 40);
    const QRect                           secondBox(120, 30, 50, 50);
    const std::array<RedactionRequest, 2> requests{RedactionRequest{.logicalRect = firstBox}, RedactionRequest{.logicalRect = secondBox, .elliptical = true}};

    const auto added = m_engine.addRedactions(requests, ToolKind::Mosaic);
    ASSERT_TRUE(added.has_value()) << added.error().message;

    EXPECT_EQ(m_engine.activeTool(), ToolKind::Select) << "批量打码不该顺手把当前工具切成马赛克";
    ASSERT_EQ(m_engine.selections().size(), 2U) << "打码后插入的这批图形该成为当前选中集";
    EXPECT_EQ(m_engine.selections().front().tool, ToolKind::Mosaic);
    EXPECT_EQ(m_engine.selections().front().shapeIndex, 0);
    EXPECT_EQ(m_engine.selections().back().tool, ToolKind::Mosaic);
    EXPECT_EQ(m_engine.selections().back().shapeIndex, 1) << "两条框该按请求顺序各占一个索引";

    const QImage drawn = m_engine.exportImage();
    EXPECT_TRUE(anyPixelInsideChanged(original, drawn, firstBox)) << "第一条框内一个像素都没变：马赛克没落到画布上";
    EXPECT_TRUE(anyPixelInsideChanged(original, drawn, secondBox)) << "第二条框内一个像素都没变：第二条请求被漏掉了";
    EXPECT_EQ(drawn.pixelColor(secondBox.topLeft()), original.pixelColor(secondBox.topLeft())) << "椭圆档把方角也打上了，elliptical 没带进图形";
    EXPECT_EQ(drawn.pixelColor(100, 90), original.pixelColor(100, 90)) << "两条框之外还有像素被改：打码溢出了框";

    EXPECT_TRUE(m_engine.canUndo());
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_FALSE(m_engine.canUndo()) << "一次撤销之后还有得撤：整批没被包成一步";
    EXPECT_TRUE(m_engine.selections().empty()) << "撤销增删图形后选中集该清空，不该指着已经不存在的索引";
    EXPECT_TRUE(m_engine.exportImage() == original) << "一次撤销没把两条框的像素都退回去";

    EXPECT_TRUE(m_engine.canRedo());
    ASSERT_TRUE(m_engine.redo().has_value());
    EXPECT_TRUE(m_engine.exportImage() == drawn) << "重做没把整批打码按原样画回来";
}

/**
 * @brief 钉住模糊档也被接受：批量打码不是马赛克的专属通道
 */
TEST_F(EngineFixture, AddRedactionsAcceptsBlurTool)
{
    loadColorfulCanvas();
    const QImage original = m_engine.exportImage();

    const QRect                           box(40, 30, 60, 40);
    const std::array<RedactionRequest, 1> requests{RedactionRequest{.logicalRect = box}};
    const auto                            added = m_engine.addRedactions(requests, ToolKind::Blur);
    ASSERT_TRUE(added.has_value()) << added.error().message;
    ASSERT_EQ(m_engine.selections().size(), 1U);
    EXPECT_EQ(m_engine.selections().front().tool, ToolKind::Blur) << "模糊档被打成了马赛克或别的工具";

    const QImage drawn = m_engine.exportImage();
    EXPECT_TRUE(anyPixelInsideChanged(original, drawn, box)) << "框内一个像素都没变：模糊没落到画布上";
    EXPECT_EQ(drawn.pixelColor(10, 10), original.pixelColor(10, 10)) << "框外的像素被糊到了";

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_TRUE(m_engine.exportImage() == original) << "撤销没把模糊退回去";
    EXPECT_FALSE(m_engine.canUndo()) << "一条框的批量打码也该算一步";
}

/**
 * @brief 钉住批量打码的拒绝面与越界夹取：工具不对、空集合、全越界都不落笔，部分越界夹回画布
 */
TEST_F(EngineFixture, AddRedactionsRejectsBadBatchesAndClipsToTheCanvas)
{
    loadColorfulCanvas();
    const QImage original = m_engine.exportImage();

    const std::array<RedactionRequest, 1> request{RedactionRequest{.logicalRect = QRect(20, 20, 40, 30)}};

    const auto wrongTool = m_engine.addRedactions(request, ToolKind::Rectangle);
    ASSERT_FALSE(wrongTool.has_value()) << "矩形工具也接受批量打码，打出来的是看得见的红框，不是隐私遮罩";
    EXPECT_EQ(wrongTool.error().code, ErrorCode::InvalidArgument);
    EXPECT_NE(wrongTool.error().message.find("马赛克"), std::string::npos) << "拒绝理由没给出可选的一种打码方式";
    EXPECT_NE(wrongTool.error().message.find("模糊"), std::string::npos) << "拒绝理由没给出另一种可选方式";
    EXPECT_FALSE(m_engine.canUndo()) << "被拒绝的批次在撤销栈里留了一步";
    EXPECT_TRUE(m_engine.selections().empty());

    const auto emptyBatch = m_engine.addRedactions(std::span<const RedactionRequest>{}, ToolKind::Mosaic);
    ASSERT_FALSE(emptyBatch.has_value()) << "空集合也当成成功，界面会提示「已打码 0 处」";
    EXPECT_EQ(emptyBatch.error().code, ErrorCode::InvalidArgument);
    EXPECT_FALSE(emptyBatch.error().message.empty()) << "空集合的拒绝没有中文原因";

    const std::vector<RedactionRequest> outOfCanvas{RedactionRequest{.logicalRect = QRect(-60, -40, 40, 30)}, RedactionRequest{.logicalRect = QRect(220, 120, 30, 20)},
                                                    RedactionRequest{.logicalRect = QRect(50, 50, 0, 0)}};
    const auto                          allOutside = m_engine.addRedactions(outOfCanvas, ToolKind::Mosaic);
    ASSERT_FALSE(allOutside.has_value()) << "全部越界的批次也当成成功，宏里会落一个空步骤";
    EXPECT_EQ(allOutside.error().code, ErrorCode::InvalidArgument);
    EXPECT_FALSE(allOutside.error().message.empty()) << "全部越界的拒绝没有中文原因";
    EXPECT_FALSE(m_engine.canUndo()) << "被拒绝的批次不该留下可撤销的步骤";
    EXPECT_TRUE(m_engine.selections().empty());

    // 部分越界：右下角伸出去一半，夹回 (180,80,20,20)，框外紧邻的像素不许被打到
    const std::array<RedactionRequest, 1> straddling{RedactionRequest{.logicalRect = QRect(180, 80, 40, 40)}};
    const auto                            clipped = m_engine.addRedactions(straddling, ToolKind::Mosaic);
    ASSERT_TRUE(clipped.has_value()) << clipped.error().message;
    ASSERT_EQ(m_engine.selections().size(), 1U);
    const auto clippedBounds = m_engine.selectionBounds();
    ASSERT_TRUE(clippedBounds.has_value());
    EXPECT_EQ(*clippedBounds, QRect(180, 80, 20, 20)) << "越界的框没有夹回画布";

    const QImage drawn = m_engine.exportImage();
    EXPECT_TRUE(anyPixelInsideChanged(original, drawn, QRect(180, 80, 20, 20))) << "夹取后的区域没被打码";
    EXPECT_EQ(drawn.pixelColor(175, 75), original.pixelColor(175, 75)) << "夹取把框外的像素也打上了";
}

/**
 * @brief 钉住马赛克粒度越界被拒：0、负数与超过 64 都不许以「成功」落一个近乎无遮挡的块
 * @details 粒度 0 会让 MosaicTool 把取样块折到 1 像素，画出来与底图几乎一样，
 *          却仍报「已打码 N 处」。拒绝必须发生在动撤销栈之前；1 与 64 两端仍接受。
 */
TEST_F(EngineFixture, AddRedactionsRejectsMosaicBlockSizesOutsideOneToSixtyFour)
{
    loadColorfulCanvas();

    for (const int badSize: {0, -3, 65, 1000})
    {
        const std::array<RedactionRequest, 1> requests{RedactionRequest{.logicalRect = QRect(20, 20, 40, 30), .mosaicBlockSize = badSize}};
        const auto                            rejected = m_engine.addRedactions(requests, ToolKind::Mosaic);
        ASSERT_FALSE(rejected.has_value()) << "粒度 " << badSize << " 也被当成成功";
        EXPECT_EQ(rejected.error().code, ErrorCode::InvalidArgument);
        EXPECT_NE(rejected.error().message.find("马赛克"), std::string::npos) << "拒绝理由没说是哪一档参数越界";
        EXPECT_NE(rejected.error().message.find(std::to_string(badSize)), std::string::npos) << "拒绝理由没带上收到的值";
        EXPECT_FALSE(m_engine.canUndo()) << "粒度 " << badSize << " 的批次在撤销栈里留了一步";
        EXPECT_TRUE(m_engine.selections().empty());
    }

    for (const int goodSize: {1, 64})
    {
        const std::array<RedactionRequest, 1> requests{RedactionRequest{.logicalRect = QRect(20, 20, 40, 30), .mosaicBlockSize = goodSize}};
        EXPECT_TRUE(m_engine.addRedactions(requests, ToolKind::Mosaic).has_value()) << "边界粒度 " << goodSize << " 被误拒";
        ASSERT_TRUE(m_engine.undo().has_value());
    }
}

/**
 * @brief 钉住手柄拖动的拒绝面：没抓住、没选中、多选、没开场
 */
TEST_F(EngineFixture, HandleDragRefusesWithoutASingleSelection)
{
    EXPECT_FALSE(m_engine.beginSelectionDrag(SelectionHandle::Right, QPoint(10, 10)).has_value()) << "没选中也能开拖手柄";
    EXPECT_FALSE(m_engine.updateSelectionDrag(QPoint(10, 10), {}).has_value()) << "没开场也能拖动";
    EXPECT_NE(m_engine.updateSelectionDrag(QPoint(10, 10), {}).error().message.find("手柄"), std::string::npos);

    const auto rectangle = drawRectangle(QPoint(20, 30), QPoint(100, 70));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());
    EXPECT_FALSE(m_engine.beginSelectionDrag(SelectionHandle::None, QPoint(100, 50)).has_value()) << "没抓住手柄也能开拖";

    const auto other = drawRectangle(QPoint(120, 30), QPoint(160, 70));
    ASSERT_TRUE(m_engine.addToSelection(other).has_value());
    EXPECT_FALSE(m_engine.beginSelectionDrag(SelectionHandle::Right, QPoint(100, 50)).has_value()) << "多选时还能开拖手柄";
}

/**
 * @brief 钉住输入框字体取自画笔参数
 * @details 输入框与成品必须是同一个字体：只认字号、漏掉字体族与粗斜体时，
 *          输入时看到的行宽与提交后的字形对不上。
 */
TEST_F(EngineFixture, TextInputFontFollowsPenParameters)
{
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color      = QColor(255, 0, 0),
                                                        .lineWidth  = 4,
                                                        .fontSize   = 20,
                                                        .fillStyle  = 0,
                                                        .fontFamily = QStringLiteral("Consolas"),
                                                        .textBold   = true,
                                                        .textItalic = true})
                        .has_value());

    const QFont font = m_engine.textInputFont();
    EXPECT_EQ(font.family(), QStringLiteral("Consolas")) << "字体族没进输入框字体";
    EXPECT_EQ(font.pointSize(), 20) << "字号没进输入框字体";
    EXPECT_TRUE(font.bold()) << "粗体没进输入框字体";
    EXPECT_TRUE(font.italic()) << "斜体没进输入框字体";
}

/**
 * @brief 钉住撤销栈只留最近一百步
 * @details 长时间标注若让栈无上限增长，内存只增不减；取一百步覆盖一轮标注，
 *          更早的插入被栈丢掉之后撤到第一百次就到底，最早画下的那几条仍留在画布上。
 */
TEST_F(EngineFixture, UndoHistoryKeepsTheLatestHundredSteps)
{
    for (int index = 0; index < kAnnotationUndoLimit + 5; ++index)
    {
        const QPoint from{2 + (index % 15) * 13, 2 + (index / 15) * 13};
        drawRectangle(from, from + QPoint(8, 8));
    }

    for (int step = 0; step < kAnnotationUndoLimit; ++step)
    {
        ASSERT_TRUE(m_engine.undo().has_value()) << "第 " << step + 1 << " 次撤销失败：栈里没有 " << kAnnotationUndoLimit << " 步";
    }
    EXPECT_FALSE(m_engine.canUndo()) << "撤满 " << kAnnotationUndoLimit << " 次之后还能继续撤，撤销栈没有上限";
    EXPECT_TRUE(m_engine.canRedo()) << "撤满 " << kAnnotationUndoLimit << " 次之后没有可重做的步骤";

    EXPECT_TRUE(m_engine.selectionAt(QPoint(6, 6)).has_value()) << "最早那一条被撤销栈的上限一起丢掉了";
    const QPoint lastCenter{2 + 14 * 13 + 4, 2 + 6 * 13 + 4};
    EXPECT_FALSE(m_engine.selectionAt(lastCenter).has_value()) << "最后画的那些没被撤销掉";
}

// ---- W6: 探出画布的图形、放大镜背景缓存、模糊倒数乘法 ----
#include "OverhangReference.h"

#include <QPainter>
#include <QPen>

#include <utility>

namespace
{
    namespace overhangRef = gyanis_w6_overhang_ref;

    CapturedImage canvasAround(const QImage &image)
    {
        CapturedImage canvas;
        canvas.image            = image;
        canvas.devicePixelRatio = 1.0;
        canvas.logicalSize      = image.size();
        canvas.screenName       = QStringLiteral("FakeScreen-1");
        return canvas;
    }

    QImage paintedThroughEngine(const AnnotationEngine &engine, const QImage &base)
    {
        QImage surface = base.copy();
        {
            QPainter painter(&surface);
            // 视图在调 paintShapes 前就开了抗锯齿(AnnotationView::paintEngineContent)，导出也一样；
            // 这里不设的话虚线/椭圆边缘会比真实屏显与导出少一层平滑，对拍照样会差一圈边
            painter.setRenderHint(QPainter::Antialiasing, true);
            engine.paintShapes(painter);
        }
        return surface;
    }

    /// 清空继承下来的长方形/椭圆档位：整套画笔参数传满，避免默认值里受之前状态影响
    void usePen(AnnotationEngine &engine, const bool elliptical, const QColor &color = QColor(255, 0, 0))
    {
        ASSERT_TRUE(engine.setPenParameters(PenParameters{.color = color, .lineWidth = 3, .fontSize = 16, .fillStyle = 2, .elliptical = elliptical}).has_value());
    }
} // namespace

/**
 * @brief 钉住引擎里从画布外起笔的模糊/马赛克：导出的可见区像素等于按整图同一坐标算出的参照
 * @details 200×100 底图，从 (-20,10) 拖到 (59,49) 得到 rect=(-20,10,80,40)。旧实现把
 *          physical 裁出的 60×40 块画进整框位置，可见区被拉宽、右移 20 像素；这里对矩形
 *          与椭圆两档都拿整图参照逐像素对拍，并核对框外像素没被动。
 */
TEST_F(EngineFixture, NegativeOriginStrokeMatchesWholeImageReference)
{
    const QImage source = overhangRef::colorful(200, 100);
    for (const ToolKind kind: {ToolKind::Blur, ToolKind::Mosaic})
    {
        for (const bool elliptical: {false, true})
        {
            m_engine.loadCanvas(canvasAround(source));
            usePen(m_engine, elliptical);
            ASSERT_TRUE(m_engine.setActiveTool(kind).has_value());
            m_engine.beginStroke(QPoint(-20, 10));
            m_engine.moveStroke(QPoint(59, 49));
            const auto committed = m_engine.endStroke();
            ASSERT_TRUE(committed.has_value());
            ASSERT_TRUE(m_engine.select(committed.value()).has_value());
            const auto bounds = m_engine.selectionBounds();
            ASSERT_TRUE(bounds.has_value());
            ASSERT_EQ(*bounds, QRect(-20, 10, 80, 40)) << "前提没成立：起笔终点与预期的探出框不符";
            AnnotationShape shape;
            shape.rect = *bounds;
            shape.elliptical = elliptical;

            const QImage actual = m_engine.exportImage();
            const QImage layer = kind == ToolKind::Blur ? overhangRef::expectedBlur(source, shape, 1.0) : overhangRef::expectedMosaic(source, shape, 1.0);
            const QImage expected = overhangRef::over(source, layer);
            EXPECT_EQ(actual, expected) << (kind == ToolKind::Blur ? "Blur" : "Mosaic") << (elliptical ? " 椭圆档" : " 矩形档")
                                         << "：从画布外起笔后成品与整图同坐标参照不一致";
            EXPECT_EQ(actual.pixelColor(70, 30), source.pixelColor(70, 30)) << "探出画布后右边框外被多画了内容";
            EXPECT_EQ(actual.pixelColor(10, 5), source.pixelColor(10, 5)) << "探出画布后上边框外被多画了内容";
        }
    }
}

/**
 * @brief 钉住放大镜从画布外起笔：可见段按同倍率落在插图对应子矩形，不是把可见块拉满整个插图
 * @details rect=(-20,10,80,40)、画布 200×100 时插图 160×80：右侧放不下、左侧也放不下，按布局夹到
 *          x=0（与源框重叠，插图边框与源框虚线压进插图内）。可见段只占插图右侧 3/4，左侧 1/4 不应被写内容；
 *          内容区避开边框/虚线后与按可见段独立算出的 2× 放大图逐像素对拍。
 */
TEST_F(EngineFixture, NegativeOriginMagnifierMapsVisibleSourceIntoInsetSubRect)
{
    const QImage source = overhangRef::colorful(200, 100);
    m_engine.loadCanvas(canvasAround(source));
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Magnifier).has_value());
    m_engine.beginStroke(QPoint(-20, 10));
    m_engine.moveStroke(QPoint(59, 49));
    const auto committed = m_engine.endStroke();
    ASSERT_TRUE(committed.has_value());
    ASSERT_TRUE(m_engine.select(committed.value()).has_value());
    const auto bounds = m_engine.selectionBounds();
    ASSERT_TRUE(bounds.has_value());
    AnnotationShape shape;
    shape.rect = *bounds;
    ASSERT_EQ(shape.rect, QRect(-20, 10, 80, 40));

    const QRect  full   = overhangRef::fullPhysicalFor(shape, 1.0);
    const QRect  visible = full.intersected(source.rect());
    const QRectF target = overhangRef::magnifierTargetFor(source, shape, 1.0);
    const QRect  inset  = GyanisScribe::Core::magnifierInsetRectFor(shape.rect, source.size());
    ASSERT_EQ(inset, QRect(0, 10, 160, 80)) << "前提没成立：200 宽时插图被夹在画布左缘";
    ASSERT_EQ(visible, QRect(0, 10, 60, 40));
    EXPECT_NEAR(target.left(), inset.left() + 40.0, 0.01) << "可见段没从插图 1/4 处开始画（整块被拉满插图）";
    EXPECT_NEAR(target.width(), 120.0, 0.01);
    EXPECT_NEAR(target.top(), inset.top(), 0.01);
    EXPECT_NEAR(target.height(), 80.0, 0.01);

    const QImage actual = m_engine.exportImage();
    const QImage expected = overhangRef::over(source, overhangRef::expectedMagnifier(source, shape, 1.0));
    // 工具还在源框(左边 x=-20 在画外、右边 x≈59、上边 y≈10)画了虚线，虚线会压在插图左缘上；
    // 对拍放大内容取插图内缩 4 像素、避开源框右边虚线的区域
    // 插图边框(线宽 3)与源框虚线(右边 x≈59、下边 y≈49)都压进插图内部：对拍放大内容取插图内缩 6 像素、
    // 并跳过源框右边虚线所在的竖条；下方空白区检查只取源框底边以上的区域
    const int firstSafeX = std::max(static_cast<int>(std::ceil(target.left())) + 6, shape.rect.right() + 5);
    for (int y = inset.top() + 6; y <= inset.bottom() - 5; ++y)
    {
        for (int x = firstSafeX; x <= inset.right() - 5; ++x)
        {
            ASSERT_EQ(actual.pixelColor(x, y), expected.pixelColor(x, y)) << "放大内容在 (" << x << "," << y << ") 与按可见段算出的参照不一致";
        }
    }
    // 插图左侧空白区(避开插图边框与源框底边虚线)：只有原始底图，没有把可见块从 x=0 拉过来的内容
    int insetTouchedPixels = 0;
    for (int y = inset.top() + 6; y <= inset.top() + 34; y += 3)
    {
        for (int x = inset.left() + 8; x <= inset.left() + 32; x += 3)
        {
            if (actual.pixelColor(x, y) != source.pixelColor(x, y))
            {
                ++insetTouchedPixels;
            }
        }
    }
    EXPECT_EQ(insetTouchedPixels, 0) << "源框探出画布后，插图左侧空白区被拉宽的可见块占了";
}

/**
 * @brief 钉住手柄拉大、再整体平移出画布后，Blur/Mosaic 的可见像素仍等于整图同坐标参照
 * @details 先在画布内画 (20,30)-(100,70)，用右边手柄拉到 x=400（右侧探出画布），再整体平移
 *          (-40,0) 使左边也探出（rect 从 -20 到 360）。每一步都拿当前图形按整图参照重算并
 *          逐像素对拍；矩形与椭圆两档、两种工具都覆盖。
 */
TEST_F(EngineFixture, ResizedThenMovedOverhangMatchesWholeImageReference)
{
    const QImage source = overhangRef::colorful(200, 100);
    for (const ToolKind kind: {ToolKind::Blur, ToolKind::Mosaic})
    {
        for (const bool elliptical: {false, true})
        {
            m_engine.loadCanvas(canvasAround(source));
            usePen(m_engine, elliptical);
            ASSERT_TRUE(m_engine.setActiveTool(kind).has_value());
            m_engine.beginStroke(QPoint(20, 30));
            m_engine.moveStroke(QPoint(100, 70));
            const auto committed = m_engine.endStroke();
            ASSERT_TRUE(committed.has_value());

            // 右边手柄拉着走：右侧探出画布。当前图形只从选择的公开接口读回外接框
            ASSERT_TRUE(m_engine.select(committed.value()).has_value()) << "endStroke 之后还没选中，手柄拖不动";
            ASSERT_TRUE(m_engine.beginSelectionDrag(SelectionHandle::Right, QPoint(100, 50)).has_value());
            ASSERT_TRUE(m_engine.updateSelectionDrag(QPoint(400, 50), {}).has_value());
            m_engine.endSelectionDrag();
            ASSERT_TRUE(m_engine.select(committed.value()).has_value());
            // 从引擎读回整条图形：削框只改 rect，还把 points/mosaicBlockSize 等算进外接框，
            // 只拿 selectionBounds() 拼个默认 shape 当参照会与真正落笔的图形不是同一条
            auto currentShape = [&]() {
                const auto shape = m_engine.shapeForTesting(committed.value());
                EXPECT_TRUE(shape.has_value()) << "选中项查不到图形";
                return shape.value_or(AnnotationShape{});
            };
            const AnnotationShape widenedShape = currentShape();
            const QRect widened = widenedShape.rect;
            ASSERT_GT(widened.right(), 199) << "前提没成立：手柄拉大后右边仍在画布内";
            ASSERT_LE(widened.left(), 20);
            {
                const QImage actual = m_engine.exportImage();
                const QImage layer = kind == ToolKind::Blur ? overhangRef::expectedBlur(source, widenedShape, 1.0) : overhangRef::expectedMosaic(source, widenedShape, 1.0);
                EXPECT_EQ(actual, overhangRef::over(source, layer)) << (kind == ToolKind::Blur ? "Blur" : "Mosaic") << (elliptical ? " 椭圆档" : " 矩形档")
                                                                << "：手柄拉大到右侧探出画布后，可见像素与整图参照不一致";
            }

            // 整体平移到左边也探出画布
            ASSERT_TRUE(m_engine.moveSelectionBy(QPoint(-40, 0)).has_value());
            const AnnotationShape movedShape = currentShape();
            const QRect moved = movedShape.rect;
            ASSERT_LT(moved.left(), 0) << "前提没成立：平移后左边仍未探出画布";
            ASSERT_EQ(moved.width(), widened.width());
            {
                const QImage actual = m_engine.exportImage();
                const QImage layer = kind == ToolKind::Blur ? overhangRef::expectedBlur(source, movedShape, 1.0) : overhangRef::expectedMosaic(source, movedShape, 1.0);
                const QImage expected = overhangRef::over(source, layer);
                EXPECT_EQ(actual, expected) << (kind == ToolKind::Blur ? "Blur" : "Mosaic") << (elliptical ? " 椭圆档" : " 矩形档")
                                             << "：手柄拉大再平移出左边界后，可见像素与整图参照不一致";
            }

            // 撤销一步回到未平移；再撤一步回到未拉大：缓存失效之外，像素也得回到原样
            ASSERT_TRUE(m_engine.undo().has_value());
            ASSERT_TRUE(m_engine.undo().has_value());
            ASSERT_TRUE(m_engine.select(committed.value()).has_value());
            EXPECT_EQ(currentShape().rect, QRect(20, 30, 81, 41)) << "撤销没回到最初画下的框";
            {
                const QImage actual = m_engine.exportImage();
                const AnnotationShape shape = currentShape();
                const QImage layer = kind == ToolKind::Blur ? overhangRef::expectedBlur(source, shape, 1.0) : overhangRef::expectedMosaic(source, shape, 1.0);
                EXPECT_EQ(actual, overhangRef::over(source, layer)) << "撤销回画布内后，成品与整图同坐标参照不一致";
            }
        }
    }
}

/**
 * @brief 钉住放大镜下层背景缓存：重复重绘命中不再重烘；手柄缩放/撤销/位移/改样式(含合并步)/重做/层序变化都失效
 * @details 每次内容变化后导出一次，背景重建计数必须恰好加一；像素读数核对插图中心照出的确实是
 *          当前下层（红色实心块→蓝色→置底后只剩底图→再置顶回到蓝）。若失效条件漏掉哪一处，
 *          计数不涨或插图照出旧图层都会在这里露出来。
 */
TEST_F(EngineFixture, MagnifierBackdropCacheReusesAndInvalidatesOnEveryChange)
{
    loadColorfulCanvas();
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 3, .fontSize = 16, .fillStyle = 2}).has_value());
    const AnnotationSelection block = drawRectangle(QPoint(100, 20), QPoint(140, 60));
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Magnifier).has_value());
    m_engine.beginStroke(QPoint(100, 20));
    m_engine.moveStroke(QPoint(140, 60));
    const auto magnifier = m_engine.endStroke();
    ASSERT_TRUE(magnifier.has_value());
    ASSERT_TRUE(m_engine.select(*magnifier).has_value());
    auto magnifierRect = [&]() {
        const auto bounds = m_engine.selectionBounds();
        EXPECT_TRUE(bounds.has_value()) << "放大镜选中项查不到外接框";
        return bounds.value_or(QRect());
    };
    const QRect sourceRect = magnifierRect();
    const QRect inset = GyanisScribe::Core::magnifierInsetRectFor(sourceRect, QSize(200, 100));

    int builds = 0;
    const QImage first = m_engine.exportImage();
    builds = m_engine.backdropBuildCountForTesting();
    ASSERT_EQ(builds, 1) << "首次绘制放大镜没有烘出下层背景";
    EXPECT_EQ(first.pixelColor(inset.center()), QColor(255, 0, 0)) << "插图中心没照出下方的红色实心块";

    EXPECT_EQ(m_engine.exportImage(), first) << "静止重绘导出结果变了";
    EXPECT_EQ(m_engine.backdropBuildCountForTesting(), builds) << "静止重绘又重烘了一遍下层背景，缓存没命中";
    const QImage throughPainter = paintedThroughEngine(m_engine, m_canvasImage);
    EXPECT_EQ(throughPainter, first) << "paintShapes 与 exportImage 画出的不是同一张";
    EXPECT_EQ(m_engine.backdropBuildCountForTesting(), builds) << "paintShapes 路径没有复用背景缓存";

    // 手柄拉大：右侧探出画布，背景需重烘；插图中心仍应照出红色块
    ASSERT_TRUE(m_engine.select(*magnifier).has_value());
    ASSERT_TRUE(m_engine.beginSelectionDrag(SelectionHandle::Right, QPoint(140, 50)).has_value());
    ASSERT_TRUE(m_engine.updateSelectionDrag(QPoint(160, 50), {}).has_value());
    m_engine.endSelectionDrag();
    {
        const QImage resized = m_engine.exportImage();
        EXPECT_EQ(m_engine.backdropBuildCountForTesting(), ++builds) << "手柄拉大后背景缓存没失效";
        ASSERT_TRUE(m_engine.select(*magnifier).has_value());
        const QRect newInset = GyanisScribe::Core::magnifierInsetRectFor(magnifierRect(), QSize(200, 100));
        EXPECT_EQ(resized.pixelColor(newInset.center()), QColor(255, 0, 0)) << "拉大后插图中心没照出下方的红色块";
    }
    ASSERT_TRUE(m_engine.undo().has_value());
    {
        const QImage restored = m_engine.exportImage();
        EXPECT_EQ(m_engine.backdropBuildCountForTesting(), ++builds) << "撤销缩放后背景缓存没失效";
        EXPECT_EQ(restored.pixelColor(inset.center()), QColor(255, 0, 0));
    }

    // 整体位移：放大镜跟着移动，背景需重烘
    ASSERT_TRUE(m_engine.select(*magnifier).has_value());
    m_engine.beginMoveGesture();
    ASSERT_TRUE(m_engine.moveSelectionBy(QPoint(-6, 4)).has_value());
    m_engine.endMoveGesture();
    const QRect movedRect = magnifierRect();
    ASSERT_EQ(movedRect, QRect(94, 24, 41, 41));
    const QRect movedInset = GyanisScribe::Core::magnifierInsetRectFor(movedRect, QSize(200, 100));
    {
        const QImage moved = m_engine.exportImage();
        EXPECT_EQ(m_engine.backdropBuildCountForTesting(), ++builds) << "移动图形后背景缓存没失效";
        EXPECT_EQ(moved.pixelColor(movedInset.center()), QColor(255, 0, 0)) << "位移后插图中心没照出红色块";
    }

    // 改下层色块样式：同一趟手势连发两次改样式（并成一步撤销），每次都换外观都应重烘
    ASSERT_TRUE(m_engine.select(block).has_value());
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 3, .fontSize = 16, .fillStyle = 2}).has_value());
    {
        const QImage blue = m_engine.exportImage();
        EXPECT_EQ(m_engine.backdropBuildCountForTesting(), ++builds) << "改下层颜色后背景缓存没失效";
        EXPECT_EQ(blue.pixelColor(movedInset.center()), QColor(0, 0, 255)) << "改下层颜色后插图仍照出旧色";
    }
    ASSERT_TRUE(m_engine.setPenParameters(PenParameters{.color = QColor(0, 0, 255), .lineWidth = 8, .fontSize = 16, .fillStyle = 2}).has_value());
    {
        const QImage wider = m_engine.exportImage();
        EXPECT_EQ(m_engine.backdropBuildCountForTesting(), ++builds) << "连续改样式(撤销栈里合并为一步)后背景缓存没失效";
        EXPECT_EQ(wider.pixelColor(movedInset.center()), QColor(0, 0, 255));
    }
    ASSERT_TRUE(m_engine.undo().has_value());
    {
        const QImage backToRed = m_engine.exportImage();
        EXPECT_EQ(m_engine.backdropBuildCountForTesting(), ++builds) << "撤销改样式后背景缓存没失效";
        EXPECT_EQ(backToRed.pixelColor(movedInset.center()), QColor(255, 0, 0)) << "撤销后插图没退回红色";
    }
    ASSERT_TRUE(m_engine.redo().has_value());
    {
        const QImage againBlue = m_engine.exportImage();
        EXPECT_EQ(m_engine.backdropBuildCountForTesting(), ++builds) << "重做改样式后背景缓存没失效";
        EXPECT_EQ(againBlue.pixelColor(movedInset.center()), QColor(0, 0, 255)) << "重做后插图没变回蓝色";
    }

    // 层序：把放大镜下移一层，它下面只剩底图，插图中心应照出底图在该处的原色
    ASSERT_TRUE(m_engine.select(*magnifier).has_value());
    ASSERT_TRUE(m_engine.lowerSelection().has_value());
    const QImage rawAtSource = m_canvasImage.copy(movedRect).scaled(QSize{qMax(1, qRound(82.0)), qMax(1, qRound(82.0))}, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    {
        const QImage lowered = m_engine.exportImage();
        EXPECT_EQ(m_engine.backdropBuildCountForTesting(), ++builds) << "下移层序后背景缓存没失效";
        const QPoint localCenter = movedInset.center() - movedInset.topLeft();
        EXPECT_EQ(lowered.pixelColor(movedInset.center()), rawAtSource.pixelColor(localCenter)) << "放大镜被压到红/蓝色块下面后，插图仍照出了已经不归它的上层";
    }
    ASSERT_TRUE(m_engine.raiseSelection().has_value());
    {
        const QImage raisedAgain = m_engine.exportImage();
        EXPECT_EQ(m_engine.backdropBuildCountForTesting(), ++builds) << "上移层序后背景缓存没失效";
        EXPECT_EQ(raisedAgain.pixelColor(movedInset.center()), QColor(0, 0, 255)) << "重新置顶后插图没照出蓝色块";
    }
    EXPECT_EQ(m_engine.exportImage().pixelColor(movedInset.center()), QColor(0, 0, 255));
    EXPECT_EQ(m_engine.backdropBuildCountForTesting(), builds) << "最后一次静止重绘又多烘了一次背景";
}

/**
 * @brief 钉住换帧与重裁后放大镜背景必须按新底图重烘，不能留着旧帧的缓存；loadCanvas 清空后再画要能重新建立
 * @details 只有放大镜时背景就是底图本身：第一帧、refreshCanvas、recropCanvas 之后，插图中心
 *          应依次照出对应帧在该处的像素；每次换帧都恰好多烘一次。重裁同时换了逻辑尺寸，
 *          插图位置会按新画布重夹，因此重裁后按新尺寸算取样点。
 */
TEST_F(EngineFixture, MagnifierBackdropRebuildsAfterRefreshRecropAndReload)
{
    const QImage firstFrame = overhangRef::colorful(200, 100);
    m_engine.loadCanvas(canvasAround(firstFrame));
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Magnifier).has_value());
    m_engine.beginStroke(QPoint(100, 20));
    m_engine.moveStroke(QPoint(140, 60));
    const auto magnifier = m_engine.endStroke();
    ASSERT_TRUE(magnifier.has_value());
    auto magnifierRect = [&]() {
        EXPECT_TRUE(m_engine.select(*magnifier).has_value()) << "放大镜已不在册";
        const auto bounds = m_engine.selectionBounds();
        EXPECT_TRUE(bounds.has_value()) << "放大镜选中项查不到外接框";
        return bounds.value_or(QRect());
    };
    const QRect sourceRect = magnifierRect();
    const QRect inset = GyanisScribe::Core::magnifierInsetRectFor(sourceRect, QSize(200, 100));
    const QPoint localCenter = inset.center() - inset.topLeft();
    auto expectedCenterPixel = [&](const QImage &frame) {
        return frame.copy(sourceRect).scaled(inset.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation).pixelColor(localCenter);
    };

    int builds = 0;
    {
        const QImage exported = m_engine.exportImage();
        builds = m_engine.backdropBuildCountForTesting();
        ASSERT_EQ(builds, 1);
        EXPECT_EQ(exported.pixelColor(inset.center()), expectedCenterPixel(firstFrame)) << "第一帧的放大内容不对";
    }

    QImage secondFrame = overhangRef::colorful(200, 100);
    secondFrame.invertPixels();
    m_engine.refreshCanvas(canvasAround(secondFrame));
    {
        const QImage exported = m_engine.exportImage();
        EXPECT_EQ(m_engine.backdropBuildCountForTesting(), ++builds) << "refreshCanvas 换帧后背景缓存没失效";
        EXPECT_EQ(exported.pixelColor(inset.center()), expectedCenterPixel(secondFrame)) << "换帧后插图仍照出旧帧内容";
    }
    EXPECT_NE(expectedCenterPixel(firstFrame), expectedCenterPixel(secondFrame)) << "前提没成立：两帧在源框处颜色相同，看不出缓存新旧";

    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Select).has_value());
    m_engine.clearSelection();
    QImage thirdFrame = overhangRef::colorful(220, 120);
    thirdFrame.invertPixels();
    m_engine.recropCanvas(canvasAround(thirdFrame), QPoint(0, 0));
    {
        const QImage exported = m_engine.exportImage();
        EXPECT_EQ(m_engine.backdropBuildCountForTesting(), ++builds) << "recropCanvas 重裁后背景缓存没失效";
        EXPECT_EQ(magnifierRect(), sourceRect) << "重裁(偏移 0)不应挪动图形";
        // 重裁把画布从 200×100 换成 220×120：插图按布局会重新夹进新画布(y 从 18 变 20)，
        // 所以取样点必须用新画布算出的插图中心，不能沿用旧坐标
        const QRect  recropInset = GyanisScribe::Core::magnifierInsetRectFor(sourceRect, QSize(220, 120));
        ASSERT_NE(recropInset.center(), inset.center()) << "前提没成立：重裁后插图位置没变，钉不住按新画布重画";
        const QPoint recropLocalCenter = recropInset.center() - recropInset.topLeft();
        const QImage recropExpected   = thirdFrame.copy(sourceRect).scaled(recropInset.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        EXPECT_EQ(exported.pixelColor(recropInset.center()), recropExpected.pixelColor(recropLocalCenter)) << "重裁后插图仍照出旧画布内容";
        EXPECT_EQ(exported.pixelColor(recropInset.center()), expectedCenterPixel(thirdFrame)) << "重裁后插图内容不对";
    }

    m_engine.loadCanvas(canvasAround(firstFrame));
    ASSERT_FALSE(m_engine.selectionBounds().has_value()) << "loadCanvas 没清掉旧图形/旧选择";
    ASSERT_TRUE(m_engine.setActiveTool(ToolKind::Magnifier).has_value());
    m_engine.beginStroke(QPoint(100, 20));
    m_engine.moveStroke(QPoint(140, 60));
    ASSERT_TRUE(m_engine.endStroke().has_value());
    {
        const QImage exported = m_engine.exportImage();
        EXPECT_EQ(m_engine.backdropBuildCountForTesting(), ++builds) << "loadCanvas 清空重画后没有重新建立背景";
        EXPECT_EQ(exported.pixelColor(inset.center()), expectedCenterPixel(firstFrame)) << "重载第一帧后插图内容不对";
    }
    EXPECT_EQ(m_engine.backdropBuildCountForTesting(), builds);
    EXPECT_EQ(m_engine.exportImage().pixelColor(inset.center()), expectedCenterPixel(firstFrame));
    EXPECT_EQ(m_engine.backdropBuildCountForTesting(), builds) << "重载后的静止重绘又多烘了一次背景";
}


namespace
{
    /// 同一屏位上的实际像素与期望像素对拍：期望图按 offset 搬到新画布原点，落在外面的该是 blank
    QPoint firstMismatch(const QImage &actual, const QImage &expected, const QPoint &offset, const QColor &blank)
    {
        for (int y = 0; y < actual.height(); ++y)
        {
            for (int x = 0; x < actual.width(); ++x)
            {
                const QPoint at{x, y};
                const QPoint source = at - offset;
                const QColor wanted = expected.rect().contains(source) ? expected.pixelColor(source) : blank;
                if (actual.pixelColor(at) != wanted)
                {
                    return at;
                }
            }
        }
        return QPoint{-1, -1};
    }

    /// 200x100 纯白底图：与 EngineFixture 的初始画布同规格
    QImage blankWhiteCanvas()
    {
        QImage image(200, 100, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(255, 255, 255));
        return image;
    }

    /// 白底同尺寸新画布：裁切起点往右下挪 shift，新画布里每一格取旧屏位上 q + shift 的底图像素，空处为白
    /// @details 与 engine.rebaseCanvas(image, -shift) 成对使用：旧画布的原点在新画布里的坐标是 -shift，
    ///          所以新画布上的 q 对应旧画布上的 q - (-shift) = q + shift。同一块屏幕内容因此在新旧画布里相差 -shift。
    CapturedImage shiftedCanvas(const QImage &source, const QPoint &shift)
    {
        CapturedImage canvas;
        canvas.image = blankWhiteCanvas();
        for (int y = 0; y < canvas.image.height(); ++y)
        {
            for (int x = 0; x < canvas.image.width(); ++x)
            {
                const QPoint from{x + shift.x(), y + shift.y()};
                if (source.rect().contains(from))
                {
                    canvas.image.setPixelColor(x, y, source.pixelColor(from));
                }
            }
        }
        canvas.devicePixelRatio = 1.0;
        canvas.logicalSize      = QSize(200, 100);
        canvas.screenName       = QStringLiteral("FakeScreen-1");
        return canvas;
    }

} // namespace

/**
 * @brief 钉住换底图原点后的打码锚定：图形、选中与成品像素一起迁到新坐标系，同一块敏感内容仍被盖住
 * @details 选区往右下挪 30/20：新画布里的同一内容坐标各减 30/20，马赛克图形也得减同样的量。
 *          逐像素与搬家前成品对拍：框没跟着搬，或网格没跟着图形走，重合处就会露馅；
 *          旧屏位（新画布上的空白区）该露出底图，说明马赛克没有留在原地。
 */
TEST_F(EngineFixture, RebaseCanvasKeepsMosaicAnchoredOnTheSameSourceContent)
{
    loadColorfulCanvas();
    const RedactionRequest box{.logicalRect = QRect(62, 42, 80, 36), .elliptical = false, .mosaicBlockSize = 8};
    ASSERT_TRUE(m_engine.addRedactions(std::span<const RedactionRequest>(&box, 1), ToolKind::Mosaic).has_value());
    ASSERT_EQ(m_engine.selections().size(), 1U);
    const auto   selection = m_engine.selections().front();
    const QImage before    = m_engine.exportImage();
    const auto   boundsBefore = m_engine.selectionBounds();
    ASSERT_TRUE(boundsBefore.has_value());
    EXPECT_TRUE(anyPixelInsideChanged(m_canvasImage, before, *boundsBefore)) << "前提没成立：打码框里原本就看不出变化";
    ASSERT_NE(before.pixelColor(boundsBefore->center()), m_canvasImage.pixelColor(boundsBefore->center())) << "前提没成立：中心像素没被马赛克改掉";
    const quint64 beforeRevision = m_engine.contentRevision();

    const QPoint shift{30, 20};
    const QPoint offset = -shift;
    m_engine.rebaseCanvas(shiftedCanvas(m_canvasImage, shift), offset);

    ASSERT_EQ(m_engine.selections().size(), 1U) << "换底图把当前选中清掉了";
    EXPECT_EQ(m_engine.selections().front().tool, selection.tool) << "换底图后选中项指到了别的工具";
    EXPECT_EQ(m_engine.selections().front().shapeIndex, selection.shapeIndex) << "换底图后选中项丢了原图形";
    const auto boundsAfter = m_engine.selectionBounds();
    ASSERT_TRUE(boundsAfter.has_value());
    EXPECT_EQ(*boundsAfter, boundsBefore->translated(offset)) << "打码框没有跟着底图原点一起平移";
    const auto movedShape = m_engine.shapeForTesting(m_engine.selections().front());
    ASSERT_TRUE(movedShape.has_value());
    EXPECT_EQ(movedShape->rect, boundsBefore->translated(offset)) << "图形自己存的框还留在旧原点下";
    EXPECT_GT(m_engine.contentRevision(), beforeRevision) << "换底图没让内容版本号前进";

    const QImage after = m_engine.exportImage();
    const QPoint firstKink = firstMismatch(after, before, offset, QColor(255, 255, 255));
    if (firstKink != QPoint(-1, -1))
    {
        ADD_FAILURE() << "换原点后的打码成品与搬家前对不上，第一处 (" << firstKink.x() << ',' << firstKink.y() << ") 实际 "
                      << after.pixelColor(firstKink).name().toStdString() << " 期望 " << before.pixelColor(firstKink - offset).name().toStdString();
    }
    // 底色与图形一起搬：只要求重合处逐像素相等；旧屏位露出搬过来的彩色底图（而不是马赛克）
}

/**
 * @brief 钉住换底图原点后整摞历史都还指着同一块内容：撤销缩放中间态、撤销插入、再重做都落在新坐标系
 * @details 每走一步都拿当前成品与搬家前记下的对应成品在新原点下对拍；哪条命令存的是旧坐标，哪一步就回旧屏位。
 */
TEST_F(EngineFixture, RebaseCanvasMigratesUndoAndRedoHistoryToTheNewCoordinates)
{
    const auto     rectangle = drawRectangle(QPoint(30, 30), QPoint(110, 70));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());
    const QImage original = m_engine.exportImage();
    const auto   originalBounds = m_engine.selectionBounds();
    ASSERT_TRUE(originalBounds.has_value());

    ASSERT_TRUE(m_engine.beginSelectionDrag(SelectionHandle::Right, QPoint(110, 50)).has_value());
    ASSERT_TRUE(m_engine.updateSelectionDrag(QPoint(130, 50), {}).has_value());
    ASSERT_TRUE(m_engine.updateSelectionDrag(QPoint(160, 50), {}).has_value());
    m_engine.endSelectionDrag();
    const QImage resized = m_engine.exportImage();
    const auto   resizedBounds = m_engine.selectionBounds();
    ASSERT_TRUE(resizedBounds.has_value());
    ASSERT_FALSE(resized == original) << "前提没成立：缩放没改变画面";

    const QPoint shift{30, 20};
    const QPoint offset = -shift;
    m_engine.rebaseCanvas(shiftedCanvas(m_canvasImage, shift), offset);

    const auto expectFrame = [&](const QImage &wanted, const std::string &step)
    {
        const QImage actual = m_engine.exportImage();
        const QPoint kink   = firstMismatch(actual, wanted, offset, QColor(255, 255, 255));
        if (kink != QPoint(-1, -1))
        {
            ADD_FAILURE() << step << "：新原点下与搬家前同一屏位的成品对不上，第一处 (" << kink.x() << ',' << kink.y() << ')';
        }
    };
    expectFrame(resized, "换底图之后应停在缩放后的样子");

    ASSERT_TRUE(m_engine.undo().has_value());
    expectFrame(original, "撤销缩放");
    const auto undone = m_engine.selectionBounds();
    ASSERT_TRUE(undone.has_value());
    EXPECT_EQ(*undone, originalBounds->translated(offset)) << "撤销缩放后选框回到旧原点下的位置（缩放命令存的起始几何没搬）";
    ASSERT_TRUE(m_engine.redo().has_value());
    expectFrame(resized, "重做缩放");
    const auto redone = m_engine.selectionBounds();
    ASSERT_TRUE(redone.has_value());
    EXPECT_EQ(*redone, resizedBounds->translated(offset)) << "重做缩放落到旧原点下的位置（缩放命令存的终点几何没搬）";

    ASSERT_TRUE(m_engine.undo().has_value());
    ASSERT_TRUE(m_engine.undo().has_value());
    ASSERT_TRUE(m_engine.selections().empty()) << "撤销插入之后还留着选中";
    expectFrame(blankWhiteCanvas(), "撤销插入");
    ASSERT_TRUE(m_engine.redo().has_value());
    expectFrame(original, "重做插入");

    // 插入被撤掉时选中集已清空，重做回来不会自己恢复选中：用命中与导出像素双重确认图形落在新坐标下
    EXPECT_FALSE(m_engine.selectionAt(QPoint(105, 50)).has_value()) << "重做插入把图形放回旧原点（插入命令存的几何没搬）";
    EXPECT_TRUE(m_engine.selectionAt(originalBounds->translated(offset).topLeft() + QPoint(5, 5)).has_value()) << "重做插入的图形在搬家后的位置点不中";
    ASSERT_TRUE(m_engine.redo().has_value());
    expectFrame(resized, "再重做缩放");
    EXPECT_FALSE(m_engine.canRedo());
}

/**
 * @brief 钉住换底图原点后被删掉的图形仍能撤销回来，而且回到新坐标系里的原屏位
 */
TEST_F(EngineFixture, RebaseCanvasMigratesRemovedShapesSoUndoRestoresThemAtTheNewCoordinates)
{
    const auto     rectangle = drawRectangle(QPoint(30, 30), QPoint(110, 70));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());
    const QImage original = m_engine.exportImage();
    ASSERT_TRUE(m_engine.removeSelection().has_value());
    EXPECT_TRUE(m_engine.selections().empty());

    const QPoint shift{30, 20};
    const QPoint offset = -shift;
    m_engine.rebaseCanvas(shiftedCanvas(m_canvasImage, shift), offset);
    EXPECT_FALSE(m_engine.selectionAt(QPoint(5, 15)).has_value()) << "被删掉的图形在换底图时不该被放回去";
    EXPECT_EQ(m_engine.exportImage().pixelColor(30 + offset.x(), 50 + offset.y()), QColor(255, 255, 255));
    ASSERT_TRUE(m_engine.canUndo());

    ASSERT_TRUE(m_engine.undo().has_value());
    const auto restoredHit = m_engine.selectionAt(QPoint(5, 15));
    ASSERT_TRUE(restoredHit.has_value()) << "撤销删除没把图形放回搬家后的位置";
    EXPECT_EQ(restoredHit->tool, rectangle.tool);
    EXPECT_EQ(restoredHit->shapeIndex, rectangle.shapeIndex);
    EXPECT_FALSE(m_engine.selectionAt(QPoint(105, 40)).has_value()) << "撤销删除把图形放回了旧原点下的位置（旧框内、新框外的探点仍能命中）";
    const auto restoredShape = m_engine.shapeForTesting(rectangle);
    ASSERT_TRUE(restoredShape.has_value());
    EXPECT_EQ(restoredShape->rect.topLeft(), QPoint(30 + offset.x(), 30 + offset.y())) << "撤销回来的图形存的几何还留在旧原点下";
    EXPECT_EQ(restoredShape->rect.size(), QSize(81, 41)) << "搬家把图形尺寸改掉了（QRect 闭区间：30→110 宽 81）";
    const QImage restored = m_engine.exportImage();
    const QPoint kink = firstMismatch(restored, original, offset, QColor(255, 255, 255));
    EXPECT_EQ(kink, QPoint(-1, -1)) << "撤销回来的图形与新底图上的内容错位了";

    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_TRUE(m_engine.selections().empty());
    const QImage empty = m_engine.exportImage();
    EXPECT_EQ(firstMismatch(empty, blankWhiteCanvas(), offset, QColor(255, 255, 255)), QPoint(-1, -1))
        << "再撤一步没有把图形收走";
    ASSERT_TRUE(m_engine.redo().has_value());
    EXPECT_EQ(firstMismatch(m_engine.exportImage(), original, offset, QColor(255, 255, 255)), QPoint(-1, -1)) << "重做把图形放回旧原点或丢掉了几何";
}

/**
 * @brief 钉住剪贴板与在途手柄会话也随底图原点迁移：换底图后粘贴不落回旧位，拖到一半还能接着拖
 */
TEST_F(EngineFixture, RebaseCanvasMovesClipboardAndInFlightHandleSessionWithTheCanvas)
{
    const auto rectangle = drawRectangle(QPoint(30, 30), QPoint(110, 70));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());
    ASSERT_TRUE(m_engine.copySelection().has_value());
    const auto boundsBeforeDrag = m_engine.selectionBounds();
    ASSERT_TRUE(boundsBeforeDrag.has_value());
    ASSERT_EQ(m_engine.exportImage().pixelColor(30, 30), QColor(255, 0, 0)) << "前提没成立：左边缘该在 x=30";

    const QPoint shift{30, 20};
    const QPoint offset = -shift;
    // 只搬底图不改图形时的参照：这里底图是空的白色，图形应当整体落在新原点下
    m_engine.rebaseCanvas(shiftedCanvas(m_canvasImage, shift), offset);

    // 换底图后接着拖右手柄：仍在途的会话得从搬家后的起点框重算
    const QPoint grip = QPoint(110 + offset.x(), 50 + offset.y());
    ASSERT_TRUE(m_engine.selectionAt(grip).has_value()) << "搬家后的右边线上点不中图形";
    ASSERT_TRUE(m_engine.beginSelectionDrag(SelectionHandle::Right, grip).has_value());
    ASSERT_TRUE(m_engine.updateSelectionDrag(QPoint(140 + offset.x(), 50 + offset.y()), {}).has_value());
    m_engine.endSelectionDrag();
    const auto dragged = m_engine.selectionBounds();
    ASSERT_TRUE(dragged.has_value());
    EXPECT_EQ(dragged->left(), boundsBeforeDrag->left() + offset.x()) << "拖着右边时左边被拉回了旧原点（手柄会话存的起始框没搬）";
    EXPECT_EQ(dragged->top(), boundsBeforeDrag->top() + offset.y()) << "拖着右边时上边被拉回了旧原点";
    EXPECT_NEAR(dragged->right(), 140 + offset.x(), 2.5) << "换底图后接着拖手柄没落到新坐标终点";

    ASSERT_TRUE(m_engine.undo().has_value());
    const auto undoneDrag = m_engine.selectionBounds();
    ASSERT_TRUE(undoneDrag.has_value());
    EXPECT_EQ(*undoneDrag, boundsBeforeDrag->translated(offset)) << "撤销这趟手柄拖动没回到换底图后的起始位置";

    m_engine.clearSelection();
    ASSERT_TRUE(m_engine.pasteClipboard().has_value());
    const auto pasted = m_engine.selectionBounds();
    ASSERT_TRUE(pasted.has_value());
    EXPECT_EQ(pasted->topLeft(), boundsBeforeDrag->topLeft() + offset + QPoint(8, 8)) << "换底图后粘贴落回了旧原点下的位置";
    EXPECT_EQ(m_engine.exportImage().pixelColor(pasted->left() + 1, pasted->top() + 1), QColor(255, 0, 0)) << "粘贴出的副本没落在新坐标系算出的位置";
}

/**
 * @brief 钉住换底图的原点偏移也作用在旋转命令上：先转、搬家、再撤销，图形回到搬家后的未转位置而不是旧原点
 */
TEST_F(EngineFixture, RebaseCanvasMigratesReplaceCommandsForRotationToo)
{
    const auto rectangle = drawRectangle(QPoint(30, 30), QPoint(110, 70));
    ASSERT_TRUE(m_engine.select(rectangle).has_value());
    const QImage unrotated = m_engine.exportImage();
    ASSERT_TRUE(m_engine.beginSelectionDrag(SelectionHandle::Rotate, QPoint(70, 10)).has_value());
    ASSERT_TRUE(m_engine.updateSelectionDrag(QPoint(130, 50), {}).has_value());
    m_engine.endSelectionDrag();
    const QImage rotated = m_engine.exportImage();
    ASSERT_FALSE(rotated == unrotated) << "前提没成立：旋转没改变画面";

    const QPoint shift{30, 20};
    const QPoint offset = -shift;
    m_engine.rebaseCanvas(shiftedCanvas(m_canvasImage, shift), offset);
    EXPECT_EQ(firstMismatch(m_engine.exportImage(), rotated, offset, QColor(255, 255, 255)), QPoint(-1, -1));
    ASSERT_TRUE(m_engine.undo().has_value());
    EXPECT_EQ(firstMismatch(m_engine.exportImage(), unrotated, offset, QColor(255, 255, 255)), QPoint(-1, -1))
        << "撤销旋转回错了位置（旋转命令存的几何没随搬家平移）";
    ASSERT_TRUE(m_engine.redo().has_value());
    EXPECT_EQ(firstMismatch(m_engine.exportImage(), rotated, offset, QColor(255, 255, 255)), QPoint(-1, -1));
}
