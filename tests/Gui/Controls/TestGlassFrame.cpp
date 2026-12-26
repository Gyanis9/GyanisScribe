// 截图玻璃包裹层判据：四边完整围合、图片与标注内容不被裁切、半透明与模糊环境光、
// 三类主题与窄窗口下的取值、以及原图/标注成品共用同一套包裹。
#include "Gui/Controls/GlassFrame.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/ThemeKind.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QColor>
#include <QImage>
#include <QPainter>
#include <QRect>
#include <QSize>

#include <algorithm>
#include <array>
#include <memory>

namespace
{
    using GyanisScribe::Gui::GlassFrameMetrics;
    using GyanisScribe::Gui::GlassFrameWidget;
    using GyanisScribe::Gui::GlassImagePreview;
    using GyanisScribe::Gui::ThemeKind;

    std::unique_ptr<QApplication> application;

    class GlassEnvironment : public ::testing::Environment
    {
    public:
        void SetUp() override
        {
            qputenv("QT_SCALE_FACTOR", "1");
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestControlsGlass";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
        }

        void TearDown() override
        {
            application.reset();
        }
    };

    [[maybe_unused]] ::testing::Environment *const environment = ::testing::AddGlobalTestEnvironment(new GlassEnvironment);

    const std::array<ThemeKind, 3> kThemes{ThemeKind::Light, ThemeKind::Dark, ThemeKind::HighContrast};

    /// 两色逐通道差的最大值
    int channelGap(const QColor &a, const QColor &b)
    {
        return std::max({std::abs(a.red() - b.red()), std::abs(a.green() - b.green()), std::abs(a.blue() - b.blue())});
    }

    /// 四象限彩图：每块颜色不同，方便检查裁切、模糊与主题取值
    QImage makeQuadrantImage(const int width = 588, const int height = 294)
    {
        QImage image{width, height, QImage::Format_ARGB32_Premultiplied};
        image.fill(QColor(60, 120, 200));
        QPainter painter{&image};
        painter.fillRect(QRect(0, 0, width / 2, height / 2), QColor(200, 60, 60));
        painter.fillRect(QRect(width / 2, 0, width - width / 2, height / 2), QColor(60, 160, 90));
        painter.fillRect(QRect(0, height / 2, width / 2, height - height / 2), QColor(60, 90, 200));
        painter.fillRect(QRect(width / 2, height / 2, width - width / 2, height - height / 2), QColor(235, 232, 220));
        return image;
    }

    /// 在成品图上画几笔标注：粗线、半透明笔迹与一个实心色块，检查标注内容留在原像素上
    QImage makeAnnotatedImage(const QImage &source)
    {
        QImage image = source.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        QPainter painter{&image};
        painter.setRenderHint(QPainter::Antialiasing, false);
        painter.setPen(QPen{QColor(255, 210, 0), 6});
        painter.drawLine(QPoint(30, 40), QPoint(240, 120));
        painter.fillRect(QRect(340, 180, 60, 30), QColor(255, 0, 200));
        return image;
    }

    /// 把控件画在一块指定底色的画布上，模拟窗口背景透在玻璃后面
    QImage renderOnCanvas(QWidget &widget, const QSize &size, const QColor &canvasColor)
    {
        widget.setAttribute(Qt::WA_DontShowOnScreen, true);
        widget.resize(size);
        widget.show();
        QApplication::processEvents();
        QImage canvas{size, QImage::Format_ARGB32_Premultiplied};
        canvas.fill(canvasColor);
        QPainter painter{&canvas};
        widget.render(&painter);
        painter.end();
        return canvas;
    }

    QImage renderOnCanvas(QWidget &widget, const QSize &size)
    {
        return renderOnCanvas(widget, size, GyanisScribe::Gui::activePalette().windowBackground);
    }

    /// 用自由函数直接画在一张指定底色的画布上（不走控件）
    QImage paintOnCanvas(const QSize &size, const QImage &image, const QColor &canvasColor, const std::optional<QRect> &highlight = std::nullopt,
                         const QColor &highlightColor = QColor{})
    {
        QImage canvas{size, QImage::Format_ARGB32_Premultiplied};
        canvas.fill(canvasColor);
        QPainter painter{&canvas};
        GyanisScribe::Gui::paintGlassFrame(painter, QRect(QPoint(0, 0), size), image, highlight, highlightColor);
        painter.end();
        return canvas;
    }

    class GlassFrameFixture : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            m_previous = GyanisScribe::Gui::activeThemeKind();
        }

        void TearDown() override
        {
            GyanisScribe::Gui::setTextThemeKind(m_previous);
        }

        void useTheme(const ThemeKind kind)
        {
            GyanisScribe::Gui::setTextThemeKind(kind);
        }

        ThemeKind m_previous = ThemeKind::Light;
    };

    /// 玻璃框四边的中点：每个都必须落在图片与画布之间的玻璃带上
    QRect outerRectFor(const QSize &bounds, const QSize &imageSize)
    {
        const QRect boundsRect{QPoint(0, 0), bounds};
        const QRect imageRect = GyanisScribe::Gui::glassImageRect(boundsRect, imageSize);
        const GlassFrameMetrics metrics = GyanisScribe::Gui::glassFrameMetrics(bounds);
        return imageRect.adjusted(-metrics.band, -metrics.band, metrics.band, metrics.band);
    }
} // namespace

TEST_F(GlassFrameFixture, MetricsAndGeometryAreSymmetricAndInsideBounds)
{
    for (const ThemeKind kind: kThemes)
    {
        useTheme(kind);
        const QSize bounds{640, 420};
        const QRect boundsRect{QPoint(0, 0), bounds};
        const QImage image = makeQuadrantImage(800, 400);
        const GlassFrameMetrics metrics = GyanisScribe::Gui::glassFrameMetrics(bounds);
        ASSERT_GT(metrics.shadowMargin, 0);
        ASSERT_GT(metrics.band, 0);
        ASSERT_GT(metrics.outerRadius, 0.0);

        const QRect imageRect = GyanisScribe::Gui::glassImageRect(boundsRect, image.size());
        ASSERT_FALSE(imageRect.isEmpty());
        ASSERT_TRUE(boundsRect.contains(imageRect));
        // 图片居中，四边的玻璃带宽完全相等
        EXPECT_EQ(imageRect.left() - boundsRect.left(), boundsRect.right() - imageRect.right());
        EXPECT_EQ(imageRect.top() - boundsRect.top(), boundsRect.bottom() - imageRect.bottom());
        EXPECT_GE(imageRect.left(), metrics.band + metrics.shadowMargin);
        EXPECT_GE(imageRect.top(), metrics.band + metrics.shadowMargin);
        // 图片保持原始宽高比
        const qreal sourceRatio = static_cast<qreal>(image.width()) / static_cast<qreal>(image.height());
        const qreal shownRatio  = static_cast<qreal>(imageRect.width()) / static_cast<qreal>(imageRect.height());
        EXPECT_NEAR(shownRatio, sourceRatio, 0.02);

        const QRect outer = outerRectFor(bounds, image.size());
        ASSERT_TRUE(boundsRect.contains(outer));
        EXPECT_EQ(outer.left(), imageRect.left() - metrics.band);
        EXPECT_EQ(outer.right(), imageRect.right() + metrics.band);
        EXPECT_EQ(outer.top(), imageRect.top() - metrics.band);
        EXPECT_EQ(outer.bottom(), imageRect.bottom() + metrics.band);
    }
}

TEST_F(GlassFrameFixture, EveryThemeWrapsAllFourSidesWithVisibleGlass)
{
    const QSize size{640, 420};
    const QImage image = makeQuadrantImage(588, 294);
    for (const ThemeKind kind: kThemes)
    {
        useTheme(kind);
        const QColor canvas = GyanisScribe::Gui::activePalette().windowBackground;
        const QRect imageRect = GyanisScribe::Gui::glassImageRect(QRect(QPoint(0, 0), size), image.size());
        const GlassFrameMetrics metrics = GyanisScribe::Gui::glassFrameMetrics(size);
        const QImage rendered = paintOnCanvas(size, image, canvas);

        struct SideProbe
        {
            const char *name;
            QPoint       point;
        };
        const int midX = imageRect.center().x();
        const int midY = imageRect.center().y();
        // 采样点避开圆角，取每条玻璃带的中点
        const std::array<SideProbe, 4> probes{{{ "top", {midX, imageRect.top() - metrics.band / 2} },
                                                { "bottom", {midX, imageRect.bottom() + metrics.band / 2} },
                                                { "left", {imageRect.left() - metrics.band / 2, midY} },
                                                { "right", {imageRect.right() + metrics.band / 2, midY} }}};
        for (const auto &probe: probes)
        {
            ASSERT_TRUE(QRect(QPoint(0, 0), size).contains(probe.point));
            const QColor pixel = rendered.pixelColor(probe.point);
            EXPECT_GT(channelGap(pixel, canvas), 4) << "主题 " << static_cast<int>(kind) << " 的 " << probe.name << " 边没有可见的玻璃带";
        }
        // 外沿必须有一圈描边，贴着玻璃外缘的像素与外层画布明显不同
        const QColor rim = rendered.pixelColor(QPoint(midX, imageRect.top() - metrics.band));
        EXPECT_GT(channelGap(rim, canvas), 8) << "主题 " << static_cast<int>(kind) << " 缺少外沿描边";
        // 玻璃带内侧紧贴图片的一圈也要可见，不是只画了外框线
        const QColor inner = rendered.pixelColor(QPoint(midX, imageRect.top() - 2));
        EXPECT_GT(channelGap(inner, canvas), 4);
    }
}

TEST_F(GlassFrameFixture, SourceImageIsNotCroppedOrTintedByTheGlass)
{
    // 图片尺寸恰好等于玻璃孔，取样点落在源图像素上，颜色应逐通道一致
    const QSize size{640, 420};
    const QImage image = makeQuadrantImage(588, 294);
    for (const ThemeKind kind: kThemes)
    {
        useTheme(kind);
        const QRect boundsRect{QPoint(0, 0), size};
        const QRect imageRect = GyanisScribe::Gui::glassImageRect(boundsRect, image.size());
        ASSERT_EQ(imageRect.size(), image.size()) << "测试图应正好铺满玻璃孔";
        const QImage rendered = paintOnCanvas(size, image, GyanisScribe::Gui::activePalette().windowBackground);
        const std::array<QPoint, 6> probes{{{imageRect.left() + 3, imageRect.top() + 3},
                                            {imageRect.right() - 3, imageRect.top() + 3},
                                            {imageRect.left() + 3, imageRect.bottom() - 3},
                                            {imageRect.right() - 3, imageRect.bottom() - 3},
                                            {imageRect.left() + 40, imageRect.center().y() + 40},
                                            {imageRect.right() - 40, imageRect.center().y() - 40}}};
        for (const QPoint &point: probes)
        {
            const QPoint sourcePoint = point - imageRect.topLeft();
            EXPECT_EQ(rendered.pixelColor(point).rgb(), image.pixelColor(sourcePoint).rgb())
                << "主题 " << static_cast<int>(kind) << " 在 " << point.x() << "," << point.y() << " 处改动了图片像素（裁切或染色）";
        }
        // 玻璃孔内是完整的矩形：紧贴四条孔边各取一点（避开平滑缩放的半像素边缘），都必须仍是图片本来的颜色
        constexpr int kEdgeInset = 2;
        const std::array<QPoint, 4> edgeProbes{{{imageRect.left() + kEdgeInset, imageRect.center().y()},
                                                {imageRect.right() - kEdgeInset, imageRect.center().y()},
                                                {imageRect.center().x(), imageRect.top() + kEdgeInset},
                                                {imageRect.center().x(), imageRect.bottom() - kEdgeInset}}};
        for (const QPoint &point: edgeProbes)
        {
            const QPoint sourcePoint = point - imageRect.topLeft();
            EXPECT_EQ(rendered.pixelColor(point).rgb(), image.pixelColor(sourcePoint).rgb())
                << "主题 " << static_cast<int>(kind) << " 在孔边 " << point.x() << "," << point.y() << " 处被玻璃盖住";
        }
    }
}

TEST_F(GlassFrameFixture, OriginalAndAnnotatedImagesGetTheSameCompleteWrap)
{
    const QSize size{640, 420};
    const QImage original = makeQuadrantImage(588, 294);
    const QImage annotated = makeAnnotatedImage(original);
    for (const ThemeKind kind: kThemes)
    {
        useTheme(kind);
        const QColor canvas = GyanisScribe::Gui::activePalette().windowBackground;
        const QRect boundsRect{QPoint(0, 0), size};
        const QRect originalRect = GyanisScribe::Gui::glassImageRect(boundsRect, original.size());
        const QRect annotatedRect = GyanisScribe::Gui::glassImageRect(boundsRect, annotated.size());
        ASSERT_EQ(originalRect, annotatedRect) << "原图与标注成品必须落在同一个玻璃孔里";
        const QImage renderedOriginal = paintOnCanvas(size, original, canvas);
        const QImage renderedAnnotated = paintOnCanvas(size, annotated, canvas);

        // 画玻璃的四条边：两者的玻璃带必须是同一套（同一位置、同一圈描边）
        const GlassFrameMetrics metrics = GyanisScribe::Gui::glassFrameMetrics(size);
        const int midX = originalRect.center().x();
        const std::array<QPoint, 4> ringProbes{{{midX, originalRect.top() - metrics.band},
                                                {midX, originalRect.bottom() + metrics.band},
                                                {originalRect.left() - metrics.band, originalRect.center().y()},
                                                {originalRect.right() + metrics.band, originalRect.center().y()}}};
        for (const QPoint &point: ringProbes)
        {
            EXPECT_EQ(renderedOriginal.pixelColor(point).rgb(), renderedAnnotated.pixelColor(point).rgb())
                << "原图与标注成品的玻璃外沿不一致 @" << point.x() << "," << point.y();
        }
        // 标注内容完整保留：黄色笔迹与洋红色块的中心像素就是源图颜色，没有被玻璃遮住
        const QPoint strokePoint = originalRect.topLeft() + QPoint(135, 80);
        EXPECT_EQ(renderedAnnotated.pixelColor(strokePoint).rgb(), annotated.pixelColor(QPoint(135, 80)).rgb());
        const QPoint blockPoint = originalRect.topLeft() + QPoint(370, 195);
        EXPECT_EQ(renderedAnnotated.pixelColor(blockPoint).rgb(), QColor(255, 0, 200).rgb());
        EXPECT_NE(renderedOriginal.pixelColor(blockPoint).rgb(), renderedAnnotated.pixelColor(blockPoint).rgb());
        // 原图在同一个色块位置没有标注，仍是底图颜色
        EXPECT_EQ(renderedOriginal.pixelColor(blockPoint).rgb(), original.pixelColor(QPoint(370, 195)).rgb());
    }
}

TEST_F(GlassFrameFixture, GlassIsTranslucentAndBorrowsBlurredAmbientFromTheImage)
{
    useTheme(ThemeKind::Light);
    const QSize size{640, 420};
    const QImage quadrants = makeQuadrantImage(588, 294);
    const QRect imageRect = GyanisScribe::Gui::glassImageRect(QRect(QPoint(0, 0), size), quadrants.size());
    const GlassFrameMetrics metrics = GyanisScribe::Gui::glassFrameMetrics(size);

    // 半透明：同一张图放在白底与黑底画布上，玻璃带会透出背后的底色，像素不同
    const QImage onWhite = paintOnCanvas(size, quadrants, QColor(255, 255, 255));
    const QImage onBlack = paintOnCanvas(size, quadrants, QColor(0, 0, 0));
    const QPoint leftBand{imageRect.left() - metrics.band / 2, imageRect.center().y() - 20};
    const QPoint bottomBand{imageRect.center().x() - 40, imageRect.bottom() + metrics.band / 2};
    EXPECT_GT(channelGap(onWhite.pixelColor(leftBand), onBlack.pixelColor(leftBand)), 8) << "玻璃带不透底，只是实色描边";
    EXPECT_GT(channelGap(onWhite.pixelColor(bottomBand), onBlack.pixelColor(bottomBand)), 8);

    // 模糊环境光：换一张不同主色的图，同一条玻璃带的颜色跟着变（取自图片而不是固定主题色）
    QImage redImage{588, 294, QImage::Format_ARGB32_Premultiplied};
    redImage.fill(QColor(220, 50, 40));
    QImage blueImage{588, 294, QImage::Format_ARGB32_Premultiplied};
    blueImage.fill(QColor(40, 70, 220));
    const QColor canvas = GyanisScribe::Gui::activePalette().windowBackground;
    const QImage redGlass = paintOnCanvas(size, redImage, canvas);
    const QImage blueGlass = paintOnCanvas(size, blueImage, canvas);
    const QColor redPixel = redGlass.pixelColor(leftBand);
    const QColor bluePixel = blueGlass.pixelColor(leftBand);
    EXPECT_GT(redPixel.red() - redPixel.blue(), 6);
    EXPECT_GT(bluePixel.blue() - bluePixel.red(), 6);
    EXPECT_GT(channelGap(redPixel, bluePixel), 20);

    // 高光：同一主题同一张图，顶部玻璃带比底部更亮（顶部有向下的白色高光）
    const QImage lightRender = paintOnCanvas(size, quadrants, canvas);
    const QPoint topBand{imageRect.center().x(), imageRect.top() - metrics.band / 2};
    const QPoint lowBand{imageRect.center().x(), imageRect.bottom() + metrics.band / 2};
    EXPECT_GT(lightRender.pixelColor(topBand).lightness(), lightRender.pixelColor(lowBand).lightness());

    // 柔和阴影：玻璃外框之外、控件范围内仍有渐隐的影层（非高对比度主题）
    const QPoint shadowPoint{imageRect.left() - metrics.band - 3, imageRect.center().y()};
    EXPECT_TRUE(QRect(QPoint(0, 0), size).contains(shadowPoint));
    EXPECT_GT(channelGap(lightRender.pixelColor(shadowPoint), canvas), 1) << "外框之外没有阴影";
    // 阴影从外向内渐深：紧贴外框的一点比更外面的一点更暗
    const QPoint nearShadow{imageRect.left() - metrics.band - 1, imageRect.center().y()};
    EXPECT_LT(lightRender.pixelColor(nearShadow).lightness(), lightRender.pixelColor(shadowPoint).lightness() + 1);

    QImage darkBlueImage{588, 294, QImage::Format_ARGB32_Premultiplied};
    darkBlueImage.fill(QColor(40, 70, 220));
    useTheme(ThemeKind::Dark);
    const QImage darkRender = paintOnCanvas(size, darkBlueImage, GyanisScribe::Gui::activePalette().windowBackground);
    const QColor darkTop = darkRender.pixelColor(topBand);
    const QColor darkLow = darkRender.pixelColor(lowBand);
    EXPECT_GT(darkTop.lightness(), darkLow.lightness()) << "深色主题顶部同样有高光";
    EXPECT_GT(channelGap(darkRender.pixelColor(shadowPoint), GyanisScribe::Gui::activePalette().windowBackground), 1) << "深色主题外框之外没有阴影";
}

TEST_F(GlassFrameFixture, WidgetAndLabelRenderTheSameGlassRing)
{
    const QSize size{520, 360};
    const QImage image = makeQuadrantImage(588, 294);
    for (const ThemeKind kind: kThemes)
    {
        useTheme(kind);
        const QColor canvas = GyanisScribe::Gui::activePalette().windowBackground;
        GlassFrameWidget widget;
        widget.setImage(image);
        GlassImagePreview preview;
        preview.setImage(image);
        const QImage widgetShot = renderOnCanvas(widget, size, canvas);
        const QImage previewShot = renderOnCanvas(preview, size, canvas);
        ASSERT_EQ(widgetShot.size(), previewShot.size());
        const QRect widgetRect = widget.imageRect();
        ASSERT_FALSE(widgetRect.isEmpty());
        EXPECT_EQ(widgetRect, GyanisScribe::Gui::glassImageRect(QRect(QPoint(0, 0), size), image.size()));
        EXPECT_EQ(widgetShot, previewShot) << "玻璃预览控件与标签版画出的像素应完全一致";
    }
}

TEST_F(GlassFrameFixture, NarrowBoundsKeepTheCompleteWrapInEveryTheme)
{
    const QImage image = makeQuadrantImage(588, 294);
    for (const ThemeKind kind: kThemes)
    {
        useTheme(kind);
        const QColor canvas = GyanisScribe::Gui::activePalette().windowBackground;
        for (const QSize size: {QSize{320, 240}, QSize{240, 160}})
        {
            const QRect boundsRect{QPoint(0, 0), size};
            const GlassFrameMetrics metrics = GyanisScribe::Gui::glassFrameMetrics(size);
            ASSERT_GE(metrics.band, 4) << "窄窗口下玻璃带仍应保持可见宽度";
            const QRect imageRect = GyanisScribe::Gui::glassImageRect(boundsRect, image.size());
            ASSERT_FALSE(imageRect.isEmpty());
            const QRect outer = outerRectFor(size, image.size());
            ASSERT_TRUE(boundsRect.contains(outer)) << "窄窗下外框不得被裁掉";
            ASSERT_TRUE(boundsRect.contains(imageRect));
            const QImage rendered = paintOnCanvas(size, image, canvas);
            const int midX = imageRect.center().x();
            const int midY = imageRect.center().y();
            const std::array<QPoint, 4> bandPoints{{{midX, imageRect.top() - std::max(1, metrics.band / 2)},
                                                     {midX, imageRect.bottom() + std::max(1, metrics.band / 2)},
                                                     {imageRect.left() - std::max(1, metrics.band / 2), midY},
                                                     {imageRect.right() + std::max(1, metrics.band / 2), midY}}};
            for (const QPoint &point: bandPoints)
            {
                ASSERT_TRUE(boundsRect.contains(point));
                EXPECT_GT(channelGap(rendered.pixelColor(point), canvas), 4)
                    << "窄窗 " << size.width() << "x" << size.height() << " 主题 " << static_cast<int>(kind) << " 有一边缺少玻璃带";
            }
            // 四边带宽一致；奇数余量会让上下或左右差 1 个整数像素，属正常取整
            EXPECT_LE(std::abs((imageRect.left() - boundsRect.left()) - (boundsRect.right() - imageRect.right())), 1);
            EXPECT_LE(std::abs((imageRect.top() - boundsRect.top()) - (boundsRect.bottom() - imageRect.bottom())), 1);
        }
    }
}

TEST_F(GlassFrameFixture, HighlightFollowsThemeWithoutLeavingTheOldAccent)
{
    const QSize size{640, 420};
    QImage grey{588, 294, QImage::Format_ARGB32_Premultiplied};
    grey.fill(QColor(200, 200, 200));
    const QRect imageRect = GyanisScribe::Gui::glassImageRect(QRect(QPoint(0, 0), size), grey.size());
    const std::optional<QRect> line{QRect{imageRect.left() + 80, imageRect.top() + 60, 180, 28}};

    useTheme(ThemeKind::Light);
    GlassFrameWidget widget;
    widget.setImage(grey);
    widget.setHighlight(line, GyanisScribe::Gui::activePalette().accent);
    const QColor lightAccent = GyanisScribe::Gui::activePalette().accent;
    const auto containsColor = [](const QImage &image, const QColor &expected)
    {
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                const QColor pixel = image.pixelColor(x, y);
                if (std::abs(pixel.red() - expected.red()) <= 2 && std::abs(pixel.green() - expected.green()) <= 2 && std::abs(pixel.blue() - expected.blue()) <= 2)
                {
                    return true;
                }
            }
        }
        return false;
    };
    const QImage lightShot = renderOnCanvas(widget, size);
    ASSERT_TRUE(containsColor(lightShot, lightAccent)) << "浅色下预览里没有高亮框";

    useTheme(ThemeKind::Dark);
    const QColor darkAccent = GyanisScribe::Gui::activePalette().accent;
    ASSERT_NE(lightAccent.rgb(), darkAccent.rgb());
    widget.setHighlight(line, darkAccent);
    const QImage darkShot = renderOnCanvas(widget, size);
    ASSERT_TRUE(containsColor(darkShot, darkAccent)) << "深色下高亮框没有改画新主色";
    EXPECT_FALSE(containsColor(darkShot, lightAccent)) << "深色预览里残留旧主色";
    // 高亮框以外的灰色图片像素不受主题影响
    EXPECT_EQ(darkShot.pixelColor(imageRect.topLeft() + QPoint(400, 200)).rgb(), QColor(200, 200, 200).rgb());
}

TEST_F(GlassFrameFixture, EmptyInputPaintsNothing)
{
    const QSize size{640, 420};
    const QColor canvas{17, 34, 51};
    const QImage blank = paintOnCanvas(size, QImage{}, canvas);
    for (int y = 0; y < blank.height(); y += 37)
    {
        for (int x = 0; x < blank.width(); x += 41)
        {
            EXPECT_EQ(blank.pixelColor(x, y).rgb(), canvas.rgb());
        }
    }
    QImage emptyCanvas{size, QImage::Format_ARGB32_Premultiplied};
    emptyCanvas.fill(canvas);
    QPainter painter{&emptyCanvas};
    GyanisScribe::Gui::paintGlassFrame(painter, QRect{}, makeQuadrantImage(), std::nullopt, QColor{});
    painter.end();
    EXPECT_EQ(emptyCanvas.pixelColor(size.width() / 2, size.height() / 2).rgb(), canvas.rgb());

    // 空图控件单独 render 时会被基类铺上窗口底色，但不能出现任何玻璃环：整张图颜色处处一致
    GlassFrameWidget widget;
    const QImage shot = renderOnCanvas(widget, size, canvas);
    const QRgb flat = shot.pixel(0, 0);
    for (int y = 0; y < shot.height(); y += 17)
    {
        for (int x = 0; x < shot.width(); x += 19)
        {
            EXPECT_EQ(shot.pixel(x, y), flat) << "空图控件不应画出任何玻璃，但 " << x << "," << y << " 处有像素差异";
        }
    }
    EXPECT_TRUE(widget.imageRect().isEmpty());
    EXPECT_TRUE(GyanisScribe::Gui::glassImageRect(QRect(QPoint(0, 0), size), QSize{}).isEmpty());
    EXPECT_EQ(GyanisScribe::Gui::glassFrameMetrics(QSize{}).band, 0);
}
