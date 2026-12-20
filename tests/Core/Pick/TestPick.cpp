#include "Core/Pick/ColorFormat.h"
#include "Gui/Pick/ColorPickerOverlay.h"
#include "Core/Pick/PickGeometry.h"

#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/ThemeManager.h"
#include "Core/Settings/SettingsStore.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QColor>
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPixmap>
#include <QPoint>
#include <QPointer>
#include <QRect>

#include <algorithm>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <vector>

using GyanisScribe::Base::CapturedImage;
using GyanisScribe::Core::ColorFormat;
using GyanisScribe::Core::colorFormatAt;
using GyanisScribe::Core::colorFormatLabel;
using GyanisScribe::Core::colorFormatLabels;
using GyanisScribe::Core::colorFormatOrDefault;
using GyanisScribe::Core::colorFormatToken;
using GyanisScribe::Core::formatColor;
using GyanisScribe::Core::framePixelFor;
using GyanisScribe::Core::HexCasing;
using GyanisScribe::Core::hexCasingOf;
using GyanisScribe::Core::indexOfColorFormat;
using GyanisScribe::Core::kMagnifierSampleEdge;
using GyanisScribe::Core::magnifierLayoutFor;
using GyanisScribe::Core::magnifierSampleEdgeFor;
using GyanisScribe::Core::MagnifierView;
using GyanisScribe::Core::magnifierViewLabel;
using GyanisScribe::Core::magnifierViewOrDefault;
using GyanisScribe::Core::magnifierViews;
using GyanisScribe::Core::magnifierViewToken;
using GyanisScribe::Core::parseColorFormat;
using GyanisScribe::Core::recentSwatchRects;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Gui::ColorPickerOverlay;
using GyanisScribe::Gui::ThemeManager;

namespace
{
    std::unique_ptr<QApplication> application;

    /// 造一帧纯色底图，再在指定像素上涂一块可辨的颜色
    CapturedImage makeFrame(const QSize &imageSize, const qreal devicePixelRatio, const QPoint &markPixel, const QColor &markColor)
    {
        CapturedImage frame;
        frame.image = QImage{imageSize, QImage::Format_ARGB32};
        frame.image.fill(QColor{20, 40, 60});
        if (imageSize.isValid() && markPixel.x() < imageSize.width() && markPixel.y() < imageSize.height())
        {
            frame.image.setPixelColor(markPixel.x(), markPixel.y(), markColor);
        }
        frame.logicalSize      = {static_cast<int>(imageSize.width() / devicePixelRatio), static_cast<int>(imageSize.height() / devicePixelRatio)};
        frame.devicePixelRatio = devicePixelRatio;
        frame.screenName       = QStringLiteral("TestScreen");
        return frame;
    }

    class PickFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝，
            // 而 QCoreApplication::applicationDirPath() 这类调用是在装置函数返回之后才读它们。
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestPick";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }

        void SetUp() override
        {
            // 主题管理器要一份真配置：路径按用例名给，避免并行时互相刷掉档位
            m_iniPath = std::filesystem::temp_directory_path() / std::format("GyanisScribe-Pick-{}.ini", ::testing::UnitTest::GetInstance()->current_test_info()->name());
            std::error_code cleanup;
            std::filesystem::remove(m_iniPath, cleanup);
            m_store = std::make_unique<SettingsStore>(m_iniPath);
            m_theme = std::make_unique<ThemeManager>(*m_store);
        }

        void TearDown() override
        {
            std::error_code cleanup;
            std::filesystem::remove(m_iniPath, cleanup);
        }

        [[nodiscard]] std::unique_ptr<ColorPickerOverlay> makeOverlay(const CapturedImage &frame, const QRect &geometry, const ColorFormat format,
                                                                      const HexCasing casing = HexCasing::Uppercase, const MagnifierView view = MagnifierView::Narrow) const
        {
            return std::make_unique<ColorPickerOverlay>(frame, geometry, format, casing, view, m_theme->palette());
        }

        std::filesystem::path          m_iniPath; ///< 本用例的设置文件路径，收尾删掉
        std::unique_ptr<SettingsStore> m_store;   ///< 本用例的配置
        std::unique_ptr<ThemeManager>  m_theme;   ///< 遮罩按它取主色画边框
    };

} // namespace

/**
 * @brief 钉住设置页下拉的「序号—写法—标记—界面名」四者互指
 * @details 期望值按下标逐个写死。下拉框按标签出题、按标记写配置，
 *          序号与写法一旦错位，用户选 HSL 存进去的却是 Hex，而界面看起来一切正常。
 */
TEST(PickColorFormat, IndexTokenAndLabelPointAtEachOther)
{
    constexpr std::array<std::tuple<ColorFormat, std::string_view, std::string_view>, 6> expected = {
            std::tuple{ColorFormat::Hex, std::string_view{"Hex"}, std::string_view{"HEX"}},
            std::tuple{ColorFormat::Rgb, std::string_view{"Rgb"}, std::string_view{"RGB"}},
            std::tuple{ColorFormat::Hsl, std::string_view{"Hsl"}, std::string_view{"HSL"}},
            std::tuple{ColorFormat::Hsv, std::string_view{"Hsv"}, std::string_view{"HSV"}},
            std::tuple{ColorFormat::Hsi, std::string_view{"Hsi"}, std::string_view{"HSI"}},
            std::tuple{ColorFormat::Decimal, std::string_view{"Decimal"}, std::string_view{"十进制"}},
    };

    const auto labels = colorFormatLabels();
    ASSERT_EQ(static_cast<std::size_t>(labels.size()), expected.size());
    for (std::size_t index = 0; index < expected.size(); ++index)
    {
        const auto format = colorFormatAt(static_cast<int>(index));
        ASSERT_TRUE(static_cast<bool>(format)) << index;
        EXPECT_EQ(*format, std::get<0>(expected[index])) << index;
        EXPECT_EQ(colorFormatToken(*format), std::get<1>(expected[index])) << index;
        EXPECT_EQ(labels[static_cast<int>(index)].toStdString(), std::get<2>(expected[index])) << index;
        EXPECT_EQ(indexOfColorFormat(*format), static_cast<int>(index)) << index;
    }

    EXPECT_FALSE(colorFormatAt(6).has_value()) << "越界要给出空，让调用方跳过而不是写坏配置";
    EXPECT_FALSE(colorFormatAt(-1).has_value());
}

/**
 * @brief 钉住三种写法的存储标记、界面名与换算
 * @details 期望值手算：#3C78C8 就是 (60,120,200)；HSL 由 max=200/60、min=60/255 推出
 *          色相 214°、饱和 56%、亮度 51%。配置里存 Hex 而界面显示 HEX，
 *          两者混用会让改一次大小写变成换一次配置格式。
 */
TEST(PickColorFormat, TokensLabelsAndHandComputedTexts)
{
    EXPECT_EQ(colorFormatToken(ColorFormat::Hex), "Hex");
    EXPECT_EQ(colorFormatToken(ColorFormat::Rgb), "Rgb");
    EXPECT_EQ(colorFormatToken(ColorFormat::Hsl), "Hsl");
    EXPECT_EQ(colorFormatToken(ColorFormat::Hsv), "Hsv");
    EXPECT_EQ(colorFormatToken(ColorFormat::Hsi), "Hsi");
    EXPECT_EQ(colorFormatToken(ColorFormat::Decimal), "Decimal");
    EXPECT_EQ(colorFormatLabel(ColorFormat::Hex), QStringLiteral("HEX"));
    EXPECT_EQ(colorFormatLabel(ColorFormat::Hsl), QStringLiteral("HSL"));
    EXPECT_EQ(colorFormatLabel(ColorFormat::Hsv), QStringLiteral("HSV"));
    EXPECT_EQ(colorFormatLabel(ColorFormat::Hsi), QStringLiteral("HSI"));
    EXPECT_EQ(colorFormatLabel(ColorFormat::Decimal), QStringLiteral("十进制"));

    for (const auto format: {ColorFormat::Hex, ColorFormat::Rgb, ColorFormat::Hsl, ColorFormat::Hsv, ColorFormat::Hsi, ColorFormat::Decimal})
    {
        const auto parsed = parseColorFormat(colorFormatToken(format));
        ASSERT_TRUE(static_cast<bool>(parsed));
        EXPECT_EQ(*parsed, format);
    }

    // 大小写敏感：把 hex 也认下来，用户手写的 Hsl 与 HSL 就会两套并存
    const auto rejected = parseColorFormat("hex");
    ASSERT_FALSE(static_cast<bool>(rejected));
    EXPECT_NE(rejected.error().message.find("Hex"), std::string::npos);

    // 手算第二组：#3C78C8 的 HSV 是 max=200、chroma=140 → v=78%、s=140/200=70%；
    // HSI 的 i=(60+120+200)/3=126.7 → 50%、s=1-60/126.7=53%
    const QColor sample{60, 120, 200};
    EXPECT_EQ(formatColor(sample, ColorFormat::Hex, HexCasing::Uppercase), QStringLiteral("#3C78C8"));
    EXPECT_EQ(formatColor(sample, ColorFormat::Rgb, HexCasing::Uppercase), QStringLiteral("rgb(60, 120, 200)"));
    EXPECT_EQ(formatColor(sample, ColorFormat::Hsl, HexCasing::Uppercase), QStringLiteral("hsl(214, 56%, 51%)"));
    EXPECT_EQ(formatColor(sample, ColorFormat::Hsv, HexCasing::Uppercase), QStringLiteral("hsv(214, 70%, 78%)"));
    EXPECT_EQ(formatColor(sample, ColorFormat::Hsi, HexCasing::Uppercase), QStringLiteral("hsi(214, 53%, 50%)"));
    EXPECT_EQ(formatColor(sample, ColorFormat::Decimal, HexCasing::Uppercase), QStringLiteral("60, 120, 200"));

    EXPECT_EQ(formatColor(QColor{0, 0, 0}, ColorFormat::Hsl, HexCasing::Uppercase), QStringLiteral("hsl(0, 0%, 0%)"));
    EXPECT_EQ(formatColor(QColor{255, 255, 255}, ColorFormat::Hsl, HexCasing::Uppercase), QStringLiteral("hsl(0, 0%, 100%)"));
    EXPECT_EQ(formatColor(QColor{0, 0, 0}, ColorFormat::Hsv, HexCasing::Uppercase), QStringLiteral("hsv(0, 0%, 0%)")) << "纯黑的无彩色相按 0 记，饱和 0";
    EXPECT_EQ(formatColor(QColor{0, 0, 0}, ColorFormat::Hsi, HexCasing::Uppercase), QStringLiteral("hsi(0, 0%, 0%)")) << "I 为 0 时饱和按 0 记，不许除零";
    EXPECT_EQ(formatColor(QColor{255, 255, 255}, ColorFormat::Hsi, HexCasing::Uppercase), QStringLiteral("hsi(0, 0%, 100%)"));
    EXPECT_EQ(formatColor(QColor{255, 0, 0}, ColorFormat::Hsi, HexCasing::Uppercase), QStringLiteral("hsi(0, 100%, 33%)")) << "纯红 i=85/255→33%，s=1-0/i=100%";
}

/**
 * @brief 钉住「读设置里的写法」这一处的回落：坏值按 HEX 顶上，并把原因原样交回
 * @details 两个取色入口（屏幕遮罩与贴图）共用这一处：各自抄一份回落，一边改了默认写法
 *          另一边不会跟着动，用户在两处取到的写法就会不一样。
 */
TEST(PickColorFormat, StoredTokenFallsBackToHexWithAComplaint)
{
    std::string complaint;
    EXPECT_EQ(colorFormatOrDefault("Hsl", complaint), ColorFormat::Hsl);
    EXPECT_TRUE(complaint.empty()) << "认得出来的标记不该带出原因：" << complaint;

    EXPECT_EQ(colorFormatOrDefault("hex", complaint), ColorFormat::Hex) << "坏值要按 HEX 顶上，而不是让取色没法进行";
    EXPECT_FALSE(complaint.empty()) << "坏值没有把原因交回：界面上就没法告诉用户设置里那一格坏了";
    EXPECT_NE(complaint.find("Hex"), std::string::npos) << "原因里要点出可用取值：" << complaint;

    // 再来一次：上一次的原因要清掉，不然调用方会把陈年旧账报给用户
    EXPECT_EQ(colorFormatOrDefault("Rgb", complaint), ColorFormat::Rgb);
    EXPECT_TRUE(complaint.empty()) << "成功后原因没清空，调用方会拿上一次那条去弹提示";
}

/**
 * @brief 钉住放大镜视野四档自洽：标记读得回来、边长各有其值，坏值回落窄档并点名那串坏值
 * @details 这条钉的是表本身：标记、界面名与取样边长按下标互指，加一档只改这三份表。
 *          坏值不夹到最近一档而是回落默认——把手写的 wide2 夹成 wide，是替用户做了他没要过的事。
 */
TEST(PickGeometry, MagnifierViewTiersRoundTripAndBadTokensFallBack)
{
    EXPECT_EQ(magnifierSampleEdgeFor(MagnifierView::Off), 0) << "「不显示」要给 0，几何那一层才知道别摆";
    EXPECT_EQ(magnifierSampleEdgeFor(MagnifierView::Narrow), kMagnifierSampleEdge) << "默认档要与本仓此前的形状同值";
    EXPECT_EQ(magnifierSampleEdgeFor(MagnifierView::Medium), 15);
    EXPECT_EQ(magnifierSampleEdgeFor(MagnifierView::Wide), 21);

    std::vector<std::string> tokens;
    for (const auto view: magnifierViews())
    {
        const auto token = std::string{magnifierViewToken(view)};
        tokens.push_back(token);
        std::string complaint;
        EXPECT_EQ(magnifierViewOrDefault(token, complaint), view) << token << " 读不回来";
        EXPECT_TRUE(complaint.empty()) << token;
        EXPECT_FALSE(magnifierViewLabel(view).isEmpty()) << token;
    }
    std::ranges::sort(tokens);
    EXPECT_EQ(std::ranges::adjacent_find(tokens), tokens.end()) << "两档共用一个标记，配置里就分不出谁是谁";

    std::string complaint;
    EXPECT_EQ(magnifierViewOrDefault("wide2", complaint), MagnifierView::Narrow) << "坏值要回落窄档";
    EXPECT_NE(complaint.find("wide2"), std::string::npos) << "文案要点名那串坏值";
    EXPECT_NE(complaint.find("medium"), std::string::npos) << "也要列出可用取值";
}

/**
 * @brief 钉住取色遮罩的「不显示」只收掉那枚像素插图，信息条的文本照旧
 * @details 这一档与截图遮罩共用同一格设置：两处都是「看格子」这一件事，只接一处就会出现
 *          「设置里关了，另一处还挡着」。信息条读的还是同一串文本，不收插图的影响。
 */
TEST_F(PickFixture, PickerHidesTheMagnifierButKeepsTheInfoText)
{
    const auto frame  = makeFrame({100, 100}, 1.0, {30, 40}, QColor{10, 200, 20});
    auto       shown  = makeOverlay(frame, {0, 0, 100, 100}, ColorFormat::Hex);
    auto       hidden = makeOverlay(frame, {0, 0, 100, 100}, ColorFormat::Hex, HexCasing::Uppercase, MagnifierView::Off);

    EXPECT_TRUE(shown->isMagnifierVisible()) << "默认档该画出插图";
    EXPECT_FALSE(hidden->isMagnifierVisible()) << "选了不显示还在画";
    // 不比较具体那一串：光标位置是构造时读的真实鼠标，两扇遮罩读同一格才是要判的事
    EXPECT_EQ(hidden->currentText(), shown->currentText()) << "收掉插图把信息条的文本也举报了";
}

/**
 * @brief 钉住放大镜的取样框、格子大小与翻边
 * @details 期望值全部手算：1000x800 屏、光标 (500,400)、取 9 格、显示 180
 *          → 取样 (496,396,9,9)、每格 20、摆在 (518,418,180,180)。
 *          右下角那组则必须翻到光标左上方，否则放大镜整块跑出可用区，用户看到的是空白。
 */
TEST(PickGeometry, MagnifierSamplesCentredAndFlipsAtEdges)
{
    const QRect screen{0, 0, 1000, 800};

    const auto middle = magnifierLayoutFor({500, 400}, screen, screen, kMagnifierSampleEdge, 180);
    EXPECT_EQ(middle.sourceRect, QRect(496, 396, 9, 9));
    EXPECT_EQ(middle.cellSize, 20);
    EXPECT_EQ(middle.viewRect, QRect(518, 418, 180, 180));

    const auto corner = magnifierLayoutFor({950, 750}, screen, screen, kMagnifierSampleEdge, 180);
    EXPECT_EQ(corner.sourceRect, QRect(946, 746, 9, 9));
    EXPECT_EQ(corner.viewRect, QRect(752, 552, 180, 180));

    // 贴着最右下角：取样框整体夹进屏内，不回绕到屏幕另一头
    const auto clamped = magnifierLayoutFor({999, 799}, screen, screen, kMagnifierSampleEdge, 180);
    EXPECT_EQ(clamped.sourceRect, QRect(991, 791, 9, 9));
    EXPECT_TRUE(screen.contains(clamped.sourceRect)) << "取样框必须整块在屏内";

    const auto indivisible = magnifierLayoutFor({100, 100}, screen, screen, 7, 100);
    EXPECT_EQ(indivisible.cellSize, 14) << "除不尽时按整数格算，不留半格";
    EXPECT_EQ(indivisible.viewRect.size(), QSize(98, 98));

    EXPECT_TRUE(magnifierLayoutFor({10, 10}, screen, screen, 0, 180).sourceRect.isEmpty());
    EXPECT_TRUE(magnifierLayoutFor({10, 10}, screen, screen, 9, 0).sourceRect.isEmpty());
    EXPECT_TRUE(magnifierLayoutFor({10, 10}, QRect{}, QRect{}, 9, 180).sourceRect.isEmpty());
}

/**
 * @brief 钉住屏幕坐标到抓帧像素的换算，含高 DPI 与副屏
 * @details 1.5 倍屏上 100 逻辑像素是 150 设备像素：只减屏幕原点不乘缩放比，
 *          取到的颜色会整体偏到左上角，而这在放大镜里看着完全正常。
 */
TEST(PickGeometry, FramePixelAccountsForScaleAndScreenOrigin)
{
    EXPECT_EQ(framePixelFor({10, 20}, {0, 0, 1000, 800}, 1.0, {1000, 800}), QPoint(10, 20));
    EXPECT_EQ(framePixelFor({100, 200}, {0, 0, 1000, 800}, 1.5, {1500, 1200}), QPoint(150, 300));

    // 副屏原点不是 (0,0)：先减掉原点再乘缩放比
    EXPECT_EQ(framePixelFor({1920 + 50, 60}, {1920, 0, 1080, 1080}, 1.0, {1080, 1080}), QPoint(50, 60));

    // 越界夹到最后一格，而不是回绕或报「参数非法」
    EXPECT_EQ(framePixelFor({3000, 3000}, {1920, 0, 1080, 1080}, 1.0, {1080, 1080}), QPoint(1079, 1079));
    EXPECT_EQ(framePixelFor({1910, -20}, {1920, 0, 1080, 1080}, 1.0, {1080, 1080}), QPoint(0, 0));

    EXPECT_TRUE(framePixelFor({10, 10}, {0, 0, 100, 100}, 0.0, {100, 100}).isNull());
    EXPECT_TRUE(framePixelFor({10, 10}, {0, 0, 100, 100}, 1.0, QSize{}).isNull());
}

/**
 * @brief 钉住遮罩按屏幕坐标取色，且写法与 colorPicked 同源
 * @details 点下去抄到的颜色必须就是放大镜中心那一格：偏移一格在高 DPI 下就是十几像素的差。
 */
TEST_F(PickFixture, OverlayPicksThePixelUnderTheCursor)
{
    const auto mark    = QColor{200, 30, 40};
    const auto frame   = makeFrame({200, 200}, 2.0, {100, 100}, mark);
    auto       overlay = makeOverlay(frame, {0, 0, 100, 100}, ColorFormat::Hex);

    EXPECT_EQ(overlay->colorAt({50, 50}), mark) << "100,100 是 2 倍屏上 (50,50) 那块像素";
    EXPECT_EQ(overlay->colorAt({0, 0}), QColor(20, 40, 60));

    // currentText 说的是「光标那格」的文本：构造时用的是真实鼠标位置，用例必须先把光标挪过去
    QMouseEvent move{QEvent::MouseMove, QPointF{50.0, 50.0}, QPointF{50.0, 50.0}, Qt::NoButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(overlay.get(), &move);
    EXPECT_EQ(overlay->currentText(), QStringLiteral("#C81E28")) << "文本按当前写法排好";
}

/**
 * @brief 钉住字母档只动 HEX 那一档写法，其余五档在两种字母档下逐字节相同
 * @details 这一条挡的是「把大小写当成全局的文字处理」：给 rgb() / hsl() 那种串折大小写会把函数名本身改坏，
 *          粘进 CSS 就成了不认识的值，而那比「字母不对」难查得多。
 *          手算：#3C78C8 与 #3c78c8 是同一个色，两边只差字母那三位。
 */
TEST(PickColorFormat, HexCasingOnlyTouchesTheHexFormat)
{
    const QColor sample{60, 120, 200};

    EXPECT_EQ(formatColor(sample, ColorFormat::Hex, hexCasingOf(true)), QStringLiteral("#3C78C8")) << "默认那一档就是本仓此前的写法";
    EXPECT_EQ(formatColor(sample, ColorFormat::Hex, hexCasingOf(false)), QStringLiteral("#3c78c8"));

    for (const auto format: {ColorFormat::Rgb, ColorFormat::Hsl, ColorFormat::Hsv, ColorFormat::Hsi, ColorFormat::Decimal})
    {
        EXPECT_EQ(formatColor(sample, format, HexCasing::Uppercase), formatColor(sample, format, HexCasing::Lowercase))
                << "写法序号 " << static_cast<int>(format) << " 被字母档改动了";
    }
}

/**
 * @brief 钉住取色遮罩的读数与交出的文本都按构造时给的那一字母档走
 * @details 遮罩把同一串文本排两遍：一遍给放大镜，一遍随颜色发出去。两处读的是同一个成员——
 *          少接一处就会出现「放大镜里大写、复制出去小写」这种最难查的分家。
 */
TEST_F(PickFixture, OverlayAppliesTheHexCasingItWasBuiltWith)
{
    const auto mark    = QColor{200, 30, 40};
    const auto frame   = makeFrame({200, 200}, 2.0, {100, 100}, mark);
    auto       overlay = makeOverlay(frame, {0, 0, 100, 100}, ColorFormat::Hex, HexCasing::Lowercase);

    QMouseEvent move{QEvent::MouseMove, QPointF{50.0, 50.0}, QPointF{50.0, 50.0}, Qt::NoButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(overlay.get(), &move);
    EXPECT_EQ(overlay->currentText(), QStringLiteral("#c81e28")) << "放大镜那一格读出的不该还是大写";

    QString delivered;
    auto   *pointer = overlay.get();
    QObject::connect(pointer, &ColorPickerOverlay::colorPicked, pointer, [&delivered](const QColor &, const QString &text) { delivered = text; });
    QMouseEvent press{QEvent::MouseButtonPress, QPointF{50.0, 50.0}, QPointF{50.0, 50.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(pointer, &press);
    EXPECT_EQ(delivered, QStringLiteral("#c81e28")) << "复制出去的那一串与放大镜读数分家了";
}

/**
 * @brief 钉住左键取色、Esc 与右键放弃
 * @details 遮罩盖住整屏：它不响应 Esc 就等于把用户的屏幕锁住，必须两条出口都有。
 */
TEST_F(PickFixture, LeftClickPicksWhileEscapeAndRightClickCancel)
{
    const auto frame   = makeFrame({100, 100}, 1.0, {30, 40}, QColor{10, 200, 20});
    auto       overlay = makeOverlay(frame, {0, 0, 100, 100}, ColorFormat::Rgb);

    int     pickedCount    = 0;
    int     cancelledCount = 0;
    QColor  pickedColor;
    QString pickedText;
    auto   *pointer = overlay.get();
    QObject::connect(pointer, &ColorPickerOverlay::colorPicked, pointer,
                     [&pickedCount, &pickedColor, &pickedText](const QColor &color, const QString &text)
                     {
                         ++pickedCount;
                         pickedColor = color;
                         pickedText  = text;
                     });
    QObject::connect(pointer, &ColorPickerOverlay::cancelled, pointer, [&cancelledCount] { ++cancelledCount; });

    // 光标先移到 (30,40)：移动事件决定放大镜中心，也决定点下去取哪一格
    const QPointF local{30.0, 40.0};
    const QPointF global{30.0, 40.0};
    QMouseEvent   move{QEvent::MouseMove, local, global, Qt::NoButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(pointer, &move);
    EXPECT_EQ(pointer->pointerPosition(), QPoint(30, 40));

    QMouseEvent click{QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(pointer, &click);
    EXPECT_EQ(pickedCount, 1);
    EXPECT_EQ(pickedColor, QColor(10, 200, 20));
    EXPECT_EQ(pickedText, QStringLiteral("rgb(10, 200, 20)"));

    QKeyEvent escape{QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier};
    QApplication::sendEvent(pointer, &escape);
    EXPECT_EQ(cancelledCount, 1) << "Esc 也要能退出遮罩";

    QMouseEvent rightClick{QEvent::MouseButtonPress, local, global, Qt::RightButton, Qt::RightButton, Qt::NoModifier};
    QApplication::sendEvent(pointer, &rightClick);
    EXPECT_EQ(cancelledCount, 2) << "右键等同放弃：用户按下去时不该以为取到了色";
    EXPECT_EQ(pickedCount, 1) << "右键不该顺带复制一个颜色";
}

/**
 * @brief 钉住遮罩收到第一次左键按下就取色，不再先吞一按等松手
 * @details 「按着键弹出」时原来那一按的松开事件归抓着鼠标的原控件/别的进程，遮罩收不到；
 *          曾经靠那一笔解除的吸收标志会一直挂着，于是用户第一次真正点击只跟光标不取色。
 *          改成由 Qt 的隐式抓取处理同一次按下的后续事件，遮罩收到的第一下左键就是一次取色。
 */
TEST_F(PickFixture, FirstLeftPressPicksAndDoesNotWaitForAReleaseToArm)
{
    const auto frame   = makeFrame({100, 100}, 1.0, {30, 40}, QColor{10, 200, 20});
    auto       overlay = makeOverlay(frame, {0, 0, 100, 100}, ColorFormat::Rgb);

    int     pickedCount    = 0;
    int     cancelledCount = 0;
    QColor  pickedColor;
    QString pickedText;
    auto   *pointer = overlay.get();
    QObject::connect(pointer, &ColorPickerOverlay::colorPicked, pointer,
                     [&pickedCount, &pickedColor, &pickedText](const QColor &color, const QString &text)
                     {
                         ++pickedCount;
                         pickedColor = color;
                         pickedText  = text;
                     });
    QObject::connect(pointer, &ColorPickerOverlay::cancelled, pointer, [&cancelledCount] { ++cancelledCount; });

    // 不先松任何键、也不先「预告」有键按着：遮罩收到的第一下左键按下就该取色
    const QPointF at{30.0, 40.0};
    QMouseEvent   press{QEvent::MouseButtonPress, at, at, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(pointer, &press);
    EXPECT_EQ(pickedCount, 1) << "遮罩把用户第一次真正的左键点击吞了";
    EXPECT_EQ(pickedColor, QColor(10, 200, 20));
    EXPECT_EQ(pickedText, QStringLiteral("rgb(10, 200, 20)"));
    EXPECT_EQ(cancelledCount, 0);
}

/**
 * @brief 钉住最近取色色块行的几何：居中、等距、贴底，摆不下就按可摆数量截断
 * @details 期望值手算：1000×800 屏摆 3 块（边长 28、间距 6、两侧各留 28）
 *          → 行宽 96、左起 452、顶边 743。命中测试与绘制共用这一处，各自算一遍就会点不中。
 */
TEST(PickGeometry, RecentSwatchesCenterAtTheBottom)
{
    const auto three = recentSwatchRects(QRect{0, 0, 1000, 800}, 3);
    ASSERT_EQ(three.size(), 3U);
    EXPECT_EQ(three[0], QRect(452, 743, 28, 28));
    EXPECT_EQ(three[1], QRect(486, 743, 28, 28));
    EXPECT_EQ(three[2], QRect(520, 743, 28, 28));

    // 副屏原点不是 (0,0)：整行跟着屏走
    const auto two = recentSwatchRects(QRect{1920, 0, 800, 600}, 2);
    ASSERT_EQ(two.size(), 2U);
    EXPECT_EQ(two[0], QRect(2289, 543, 28, 28));
    EXPECT_EQ(two[1], QRect(2323, 543, 28, 28));

    // 太窄的屏：能摆几块摆几块，一块都摆不下就交空
    const auto one = recentSwatchRects(QRect{0, 0, 90, 200}, 3);
    ASSERT_EQ(one.size(), 1U) << "90 宽只摆得下一块";
    EXPECT_EQ(one[0], QRect(31, 143, 28, 28));
    EXPECT_TRUE(recentSwatchRects(QRect{0, 0, 60, 200}, 3).empty()) << "60 宽一块都摆不下，不许画到屏外";

    EXPECT_TRUE(recentSwatchRects(QRect{0, 0, 1000, 800}, 0).empty());
    EXPECT_TRUE(recentSwatchRects(QRect{}, 3).empty());
}

/**
 * @brief 钉住色块行的取回：点色块取的是那一块的颜色，数字键同理，都不是取它底下的像素
 * @details 200×200 屏摆 2 块 → (69,143) 与 (103,143) 两块 28×28。点第一块拿到的必须是
 *          记录里的第一个颜色（红），而那个坐标底下的帧像素是底色——两件事必须分得开。
 */
TEST_F(PickFixture, RecentSwatchesPickTheStoredColorNotThePixelUnderneath)
{
    const auto frame   = makeFrame({200, 200}, 1.0, {83, 157}, QColor{10, 200, 20});
    auto       overlay = makeOverlay(frame, {0, 0, 200, 200}, ColorFormat::Hex);
    overlay->setRecentColors({QColor{255, 0, 0}, QColor{0, 0, 255}});

    std::vector<QColor>  picked;
    std::vector<QString> texts;
    auto                *pointer = overlay.get();
    QObject::connect(pointer, &ColorPickerOverlay::colorPicked, pointer,
                     [&picked, &texts](const QColor &color, const QString &text)
                     {
                         picked.push_back(color);
                         texts.push_back(text);
                     });

    // 第一块的中心点在 (83,157)：底下的帧像素是 (10,200,20)，取回的必须是记录里的红
    const QPointF center{83.0, 157.0};
    QMouseEvent   click{QEvent::MouseButtonPress, center, center, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(pointer, &click);
    ASSERT_EQ(picked.size(), 1U);
    EXPECT_EQ(picked[0], QColor(255, 0, 0)) << "取到的是底下的像素色，不是色块记录的颜色";
    EXPECT_EQ(texts[0], QStringLiteral("#FF0000"));

    // 数字键 2 取第二块（蓝）；3 没有对应块，不产出
    QKeyEvent second{QEvent::KeyPress, Qt::Key_2, Qt::NoModifier};
    QApplication::sendEvent(pointer, &second);
    ASSERT_EQ(picked.size(), 2U);
    EXPECT_EQ(picked[1], QColor(0, 0, 255));

    QKeyEvent third{QEvent::KeyPress, Qt::Key_3, Qt::NoModifier};
    QApplication::sendEvent(pointer, &third);
    EXPECT_EQ(picked.size(), 2U) << "没有第三块，数字键 3 不该产出颜色";
}

/**
 * @brief 钉住窄屏上被裁掉的色块连数字键也取不到
 * @details 90 宽的屏摆 3 块只画得出第一块（几何由 recentSwatchRects 那一处算）。
 *          数字键 2、3 若还认清单里的全部条目，用户看不到色块却能被按键取走颜色；
 *          键位必须按「此刻画得出来的块数」算，未显示的键照旧交回基类、遮罩不关。
 */
TEST_F(PickFixture, NarrowScreenNumberKeysOnlyReachDrawnSwatches)
{
    const auto frame   = makeFrame({90, 200}, 1.0, {45, 100}, QColor{10, 200, 20});
    auto       overlay = makeOverlay(frame, {0, 0, 90, 200}, ColorFormat::Hex);
    overlay->show();
    ASSERT_TRUE(overlay->isVisible());
    overlay->setRecentColors({QColor{255, 0, 0}, QColor{0, 0, 255}, QColor{0, 128, 0}});

    auto *pointer = overlay.get();
    ASSERT_EQ(recentSwatchRects({0, 0, 90, 200}, 3).size(), 1U) << "前提：这块屏只画得出一块色块";

    std::vector<QColor> picked;
    QObject::connect(pointer, &ColorPickerOverlay::colorPicked, pointer, [&picked](const QColor &color, const QString &) { picked.push_back(color); });

    QKeyEvent second{QEvent::KeyPress, Qt::Key_2, Qt::NoModifier};
    QApplication::sendEvent(pointer, &second);
    EXPECT_TRUE(picked.empty()) << "数字键 2 取走了屏幕上没有画出来的第二块色块";
    EXPECT_TRUE(overlay->isVisible()) << "没认的键不该顺手收掉遮罩";

    QKeyEvent third{QEvent::KeyPress, Qt::Key_3, Qt::NoModifier};
    QApplication::sendEvent(pointer, &third);
    EXPECT_TRUE(picked.empty()) << "数字键 3 取走了屏幕上没有画出来的第三块色块";

    QKeyEvent first{QEvent::KeyPress, Qt::Key_1, Qt::NoModifier};
    QApplication::sendEvent(pointer, &first);
    ASSERT_EQ(picked.size(), 1U);
    EXPECT_EQ(picked[0], QColor(255, 0, 0)) << "画出来的第一块按键也应取得到";
}

/**
 * @brief 钉住遮罩能画出一整屏且不崩
 * @details 放大镜、网格与信息条都在 paintEvent 里现算：坐标算错会画到屏外或直接不出现，
 *          grab() 是能在无界面环境下把这条抓住的最省事判据。
 */
TEST_F(PickFixture, OverlayPaintsTheWholeScreenWithoutCrashing)
{
    const auto frame   = makeFrame({200, 200}, 1.0, {10, 10}, QColor{255, 0, 0});
    auto       overlay = makeOverlay(frame, {0, 0, 200, 200}, ColorFormat::Hex);

    const QPixmap pixmap = overlay->grab();
    EXPECT_EQ(pixmap.size(), QSize(200, 200));
}

/**
 * @brief 钉住「光标一动只刷跟着动的那几块」，别把整屏冻帧重铺一遍
 * @details 冻帧不会变，整屏铺在 4K 上一张 33MB，鼠标按 100Hz 走就是吃满一个核。
 *          判据看请求出去的区域：既要有旧位置（否则上一处放大镜擦不掉），
 *          又不能铺掉大半个屏幕（否则这一趟等于没做）。
 */
TEST_F(PickFixture, MovingTheCursorRepaintsOnlyAroundTheReadout)
{
    const auto frame   = makeFrame({400, 400}, 1.0, {10, 10}, QColor{255, 0, 0});
    auto       overlay = makeOverlay(frame, {0, 0, 400, 400}, ColorFormat::Hex);

    const auto moveTo = [&overlay](const QPointF &at)
    {
        QMouseEvent move{QEvent::MouseMove, at, at, Qt::NoButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(overlay.get(), &move);
    };

    moveTo(QPointF{120.0, 120.0});
    const auto first = overlay->lastRepaintRegionForTesting();
    ASSERT_FALSE(first.isEmpty()) << "一次移动没请求任何重绘：放大镜会停在上一个位置";
    EXPECT_TRUE(first.contains(QPoint{120, 120})) << "新位置那枚十字没进脏区";
    // 按块累计而不是看外接矩形：两处读数分得远时外接框会把中间那大片没动的冻帧也算进去
    int firstArea = 0;
    for (const auto &block: first)
    {
        firstArea += block.width() * block.height();
    }
    EXPECT_LT(firstArea, 400 * 400 / 2) << "一次移动就铺掉大半个屏幕，冻帧还是被整片重写";

    moveTo(QPointF{300.0, 320.0});
    const auto second = overlay->lastRepaintRegionForTesting();
    EXPECT_TRUE(second.contains(QPoint{300, 320})) << "新位置那枚十字没进脏区";
    EXPECT_TRUE(second.contains(QPoint{120, 120})) << "旧位置没进脏区：上一处放大镜会留在冻帧上擦不掉";
}

/**
 * @brief 钉住「关掉即销毁」：控制器只拿一个 QPointer，下一次取色要建的是新的一份
 * @details 少了这一档，每取一次色就在桌上留一个藏着不用的全屏遮罩——还带着它那张屏幕冻帧，
 *          一次十几兆，取几十次色就是这么攒出来的。判据要过一轮事件循环：
 *          WA_DeleteOnClose 走的是 deleteLater，close() 当场还不为空。
 */
TEST_F(PickFixture, ClosingTheOverlayDestroysItInsteadOfOnlyHidingIt)
{
    const auto frame = makeFrame({100, 100}, 1.0, {30, 40}, QColor{10, 200, 20});
    // 与控制器同一种持有形状：不给父对象、只留一个 QPointer（release 掉 unique_ptr 那份所有权）
    ColorPickerOverlay                *overlay = makeOverlay(frame, {0, 0, 100, 100}, ColorFormat::Hex).release();
    const QPointer<ColorPickerOverlay> guard{overlay};

    overlay->close();
    // deleteLater 要显式派发一次：processEvents() 管不到 DeferredDelete 那一类
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    EXPECT_TRUE(guard.isNull()) << "关掉只藏不留销毁：下一次取色会再建一个，旧的那个连同它的屏幕冻帧永远留在桌上";
}
