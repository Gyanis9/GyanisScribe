#include "Gui/Controls/Toast.h"

#include "Base/Text.h"
#include "Core/Geometry/ContinuousCorner.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/Resources/IconProvider.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/Motion.h"
#include "Gui/Theme/ThemeManager.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QCursor>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFontInfo>
#include <QFontMetrics>
#include <QImage>
#include <QLabel>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QThread>
#include <QToolButton>
#include <QWidget>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>

using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Gui::IconSize;
using GyanisScribe::Gui::iconTextTopPad;
using GyanisScribe::Gui::kDarkPalette;
using GyanisScribe::Gui::kLightPalette;
using GyanisScribe::Gui::paletteFor;
using GyanisScribe::Gui::setAnimationsEnabledForTesting;
using GyanisScribe::Gui::ThemeKind;
using GyanisScribe::Gui::ThemeManager;
using GyanisScribe::Gui::Toast;
using GyanisScribe::Gui::ToastCard;
using GyanisScribe::Gui::toastColorFor;
using GyanisScribe::Gui::ToastKind;
using GyanisScribe::Gui::toastPositionFor;

namespace
{
    std::unique_ptr<QApplication> application;

    class ToastFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝，
            // 而 QCoreApplication::applicationDirPath() 这类调用是在装置函数返回之后才读它们。
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestToast";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }

        void SetUp() override
        {
            // Toast 每次显示都从主题现取色，所以用例要有真主题；INI 走本用例专属路径，不与其它用例共用
            const auto iniPath = std::filesystem::temp_directory_path() / std::format("GyanisScribe-Toast-{}.ini", ::testing::UnitTest::GetInstance()->current_test_info()->name());
            std::error_code cleanup;
            std::filesystem::remove(iniPath, cleanup);
            m_store = std::make_unique<SettingsStore>(iniPath);
            m_theme = std::make_unique<ThemeManager>(*m_store);
            // 起点档固定成浅色：每个用例各建一份 ThemeManager，不先落一档时它停在 System，
            // 而抓图断言要拿具体色板比对，跟着本机深浅色走就会在两台机器上得到两种结果。
            // setTheme 同时把全局生效档写下去，气泡描边宽度也不再跟着上一条用例的余档走
            ASSERT_TRUE(m_theme->setTheme(ThemeKind::Light).has_value()) << "起始主题没落成浅色档";
            m_icons   = std::make_unique<GyanisScribe::Gui::IconProvider>();
            m_toast   = std::make_unique<Toast>(*m_icons, *m_theme);
            m_iniPath = iniPath;
            // 布局与定时器用例不依赖动画；滑入/淡出由对应用例与实机核。
            setAnimationsEnabledForTesting(false);
        }

        void TearDown() override
        {
            setAnimationsEnabledForTesting(std::nullopt);
            m_toast.reset();
            m_icons.reset();
            m_theme.reset();
            m_store.reset();
            std::error_code cleanup;
            std::filesystem::remove(m_iniPath, cleanup);
        }

        Toast &toast() const
        {
            return *m_toast;
        }

        ThemeManager &theme() const
        {
            return *m_theme;
        }

    private:
        std::filesystem::path                           m_iniPath;
        std::unique_ptr<SettingsStore>                  m_store;
        std::unique_ptr<ThemeManager>                   m_theme;
        std::unique_ptr<GyanisScribe::Gui::IconProvider> m_icons;
        std::unique_ptr<Toast>                          m_toast;
    };

    /// 当前可见的 Toast 气泡：没有父窗口的顶层 ToolTip，同一时刻只有一个
    QWidget *visibleToastBubble()
    {
        for (auto *widget: QApplication::topLevelWidgets())
        {
            if (widget->isVisible() && widget->windowType() == Qt::ToolTip)
            {
                return widget;
            }
        }
        return nullptr;
    }

    /// 按钮图标里最不透明那一颗像素的颜色：SVG 描边落在整像素上时就是绘制用的描边色
    QColor dominantIconColor(QToolButton *button)
    {
        if (button == nullptr)
        {
            return {};
        }
        const QImage image = button->icon().pixmap(16, 16).toImage();
        QColor      best;
        int         bestAlpha = -1;
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                const QColor color = image.pixelColor(x, y);
                if (color.alpha() > bestAlpha)
                {
                    bestAlpha = color.alpha();
                    best      = color;
                }
            }
        }
        best.setAlpha(255);
        return best;
    }

    /// 处理事件直到墙钟走过指定毫秒：定时器只在事件循环里触发，sleep 等不到它们
    void spinEventsUntil(QElapsedTimer &clock, const qint64 milliseconds)
    {
        while (clock.elapsed() < milliseconds)
        {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(1);
        }
    }

} // namespace

/**
 * @brief 钉住三种提示各自落到的语义色
 * @details 成功绿、危险红、信息中性——需求写死的对应关系；这里对两套主题各判一次，
 *          判的是「等于色板里那个字段」，不是「看起来像绿色」。
 */
TEST(ToastColors, EachKindMapsToItsPaletteRole)
{
    for (const auto kind: {ThemeKind::Light, ThemeKind::Dark})
    {
        const auto palette = paletteFor(kind);
        EXPECT_EQ(toastColorFor(ToastKind::Success, palette), palette.success) << static_cast<int>(kind);
        EXPECT_EQ(toastColorFor(ToastKind::Danger, palette), palette.danger) << static_cast<int>(kind);
        EXPECT_EQ(toastColorFor(ToastKind::Information, palette), palette.secondaryText) << static_cast<int>(kind);
    }

    // 两套主题的 success/danger 不能撞色：撞了就说明有一份色板没填对，深浅两档看着一样
    EXPECT_NE(kLightPalette.success, kDarkPalette.success);
    EXPECT_NE(kLightPalette.danger, kDarkPalette.danger);
}

/**
 * @brief 钉住气泡落在右下角且留出边距
 * @details 手算：1000×800 的可用区、200×60 的气泡 → x = 999-200-16+1，y = 799-60-16+1。
 */
TEST(ToastPlacement, SitsBottomRightWithMargin)
{
    const QPoint placed = toastPositionFor(QRect{0, 0, 1000, 800}, QSize{200, 60});
    EXPECT_EQ(placed, QPoint(784, 724));

    // 屏幕不在原点也要贴自己的右下角
    EXPECT_EQ(toastPositionFor(QRect{1600, 0, 1280, 720}, QSize{200, 60}), QPoint(1600 + 1280 - 200 - 16, 719 - 60 - 16 + 1));
}

/**
 * @brief 钉住「比屏幕还宽」时夹回屏内
 * @details 需求不许气泡遮挡关键操作区，更不许自己露出一半
 */
TEST(ToastPlacement, ClampsInsideWhenBiggerThanScreen)
{
    const QPoint placed = toastPositionFor(QRect{0, 0, 100, 80}, QSize{200, 60});
    EXPECT_GE(placed.x(), 0);
    EXPECT_GE(placed.y(), 0);
    EXPECT_LE(placed.x() + 200, 100 + 200) << "左边界夹住即可，超出的宽度由屏幕自己裁";
}

/**
 * @brief 钉住退化入参给原点而不是崩
 */
TEST(ToastPlacement, DegenerateInputsYieldOrigin)
{
    EXPECT_EQ(toastPositionFor(QRect{}, QSize{200, 60}), QPoint(0, 0));
    EXPECT_EQ(toastPositionFor(QRect{0, 0, 100, 100}, QSize{}), QPoint(0, 0));
}

/**
 * @brief 钉住「新提示顶掉旧的」
 * @details 排队会把三秒前的操作当成刚发生的；这条不靠等待时间验证自动隐藏，
 *          只判文本被替换这件事——隐藏的判据交给定时器与肉眼验收。
 */
TEST_F(ToastFixture, NewToastReplacesThePreviousText)
{
    toast().show(QStringLiteral("截图已交剪贴板"), ToastKind::Success);
    EXPECT_EQ(toast().currentText(), QStringLiteral("截图已交剪贴板"));

    toast().show(QStringLiteral("识别失败：没有语言包"), ToastKind::Danger);
    EXPECT_EQ(toast().currentText(), QStringLiteral("识别失败：没有语言包")) << "第二条没顶掉第一条，用户会把旧提示当成新结果";
}

/**
 * @brief 钉住主题切换后新的提示用新色板
 * @details 颜色是从主题现取的，这条把深色主题落下去再显示一次，确认没缓存到旧衣
 */
TEST_F(ToastFixture, ToastFollowsThemeSwitch)
{
    ASSERT_TRUE(theme().setTheme(ThemeKind::Dark).has_value());
    toast().show(QStringLiteral("深色主题下的提示"), ToastKind::Information);

    EXPECT_EQ(toast().currentText(), QStringLiteral("深色主题下的提示"));
    EXPECT_EQ(toastColorFor(ToastKind::Information, theme().palette()), kDarkPalette.secondaryText);
}

/**
 * @brief 钉住紧凑提示是 Panel 圆角卡，正文用正文色
 * @details 胶囊形状与整段语义色文字是多行提示显得不稳重的根源；这里判形状角色、
 *          正文对象与调色板，语义色只由左侧图标承担。
 */
TEST_F(ToastFixture, CompactToastPaintsARoundedPanelWithNormalText)
{
    toast().show(QStringLiteral("已复制到剪贴板"), ToastKind::Success);

    QWidget *bubble = visibleToastBubble();
    ASSERT_NE(bubble, nullptr) << "没有找到可见的 Toast 气泡";
    EXPECT_EQ(toast().cornerRoleForTesting(), GyanisScribe::Core::CornerRole::Panel) << "提示还是胶囊形状";

    auto *body = bubble->findChild<QLabel *>(QStringLiteral("toastBody"));
    ASSERT_NE(body, nullptr) << "气泡里没有 toastBody";
    EXPECT_EQ(body->text(), QStringLiteral("已复制到剪贴板"));
    EXPECT_TRUE(body->styleSheet().isEmpty()) << "正文还在用样式表染语义色";
    EXPECT_EQ(body->palette().color(QPalette::WindowText), kLightPalette.text) << "正文不是正文色";
    EXPECT_EQ(toast().currentIconTint(), kLightPalette.success);

    const QImage image = bubble->grab().toImage();
    ASSERT_GT(image.width(), 2);
    ASSERT_GT(image.height(), 2);
    EXPECT_EQ(image.pixelColor(0, 0).alpha(), 0) << "圆角外没有透明";
    EXPECT_GT(image.pixelColor(image.width() / 2, image.height() / 2).alpha(), 0) << "气泡中心透明";
    EXPECT_EQ(image.pixelColor(image.width() - 8, image.height() / 2), kLightPalette.surface) << "底色不是 surface";
}

/**
 * @brief 钉住图标底边落在首行基线下方 0.125em
 * @details 手算：图标 20 高、上留 6、基线 13、em 高 15 → pad = round(6+20−13−1.875) = 11；
 *          图标底 26 与文字基线 24 相差 2，正好是 0.125em 的取整结果。
 */
TEST(ToastPolicy, IconSitsOneEighthEmBelowTheFirstBaseline)
{
    using GyanisScribe::Gui::iconTextTopPad;
    const int pad      = iconTextTopPad(20, 13, 15, 6);
    const int iconBase = 6 + 20;
    const int textBase = pad + 13;
    EXPECT_EQ(pad, 11);
    EXPECT_NEAR(static_cast<double>(iconBase - textBase), 0.125 * 15.0, 1.0);
}

/**
 * @brief 钉住气泡图标的描边色等于该条提示的语义色
 * @details 图标的颜色跟着提示种类走，而供给器同一时刻只持有一个主题色，必须走显式描边入口。
 */
TEST_F(ToastFixture, IconTakesTheSemanticTintOfItsKind)
{
    for (const auto kind: {ToastKind::Success, ToastKind::Danger, ToastKind::Information})
    {
        toast().show(QStringLiteral("提示"), kind);
        EXPECT_EQ(toast().currentIconTint(), toastColorFor(kind, theme().palette())) << static_cast<int>(kind);
    }
}

/**
 * @brief 钉住文字列上边距用的是标签真实字体度量与 em 高
 * @details 传 QFontMetrics::height()（行距）会让 -0.125em 的契约变形；这里按标签的
 *          QFontInfo::pixelSize() 重算一遍，钉住调用方没有拿行距冒充 em。
 */
TEST_F(ToastFixture, IconTextPadUsesTheLabelsRealFontMetrics)
{
    toast().show(QStringLiteral("基线"), ToastKind::Information);

    QWidget *bubble = visibleToastBubble();
    ASSERT_NE(bubble, nullptr) << "没有找到可见的 Toast 气泡";
    const auto *label = bubble->findChild<QLabel *>();
    ASSERT_NE(label, nullptr) << "气泡里没有原生文本标签";

    const QFont font = label->font();
    const int   em   = QFontInfo{font}.pixelSize();
    ASSERT_GT(em, 0);
    EXPECT_EQ(toast().currentIconTextPad(), iconTextTopPad(static_cast<int>(IconSize::Medium), label->fontMetrics().ascent(), em, 6));
}


/**
 * @brief 钉住每条提示重启同一个隐藏定时器，旧提示的期限推不掉新提示
 * @details 逐条起 QTimer::singleShot 时，第一条的 3 秒到点仍会把第二条藏掉；
 *          同一个成员定时器每次 show 重启，B 的期限从 B 出现那一刻重新算。
 *          可见时长由测试注入，判据不依赖三秒的真实等待。
 */
TEST_F(ToastFixture, ANewToastRestartsTheHideDeadline)
{
    toast().setVisibleDurationForTesting(600);
    QElapsedTimer clock;
    clock.start();

    toast().show(QStringLiteral("第一条"), ToastKind::Information);
    spinEventsUntil(clock, 300);
    ASSERT_LT(clock.elapsed(), 600) << "机器太慢，第一条在自己的期限前就没等到第二条";

    toast().show(QStringLiteral("第二条"), ToastKind::Information);
    // 第一条的 600ms 期限已过，第二条的期限还有约 300ms
    spinEventsUntil(clock, 750);
    EXPECT_EQ(toast().currentText(), QStringLiteral("第二条"));
    EXPECT_NE(visibleToastBubble(), nullptr) << "第一条提示的定时器把第二条藏掉了";

    // 第二条自己的期限（约 900ms）已过
    spinEventsUntil(clock, 1100);
    QCoreApplication::processEvents();
    EXPECT_EQ(visibleToastBubble(), nullptr) << "新提示到了自己的期限没有自动隐藏";
}

/**
 * @brief 钉住卡片型提示的标题、正文、脚注与关闭按钮
 * @details 多行提示不再挤成一段红字：标题、行与脚注各占一层，关闭按钮只出现在卡片上。
 */
TEST_F(ToastFixture, CardShowsTitleLinesFooterAndClose)
{
    ToastCard card;
    card.title  = QStringLiteral("3 个全局快捷键未能注册");
    card.lines  = {QStringLiteral("录屏  Ctrl+Alt+R"), QStringLiteral("回溯缓冲  Ctrl+Alt+Z")};
    card.footer = QStringLiteral("这些组合键已被其他程序占用。可在「设置 → 快捷键」更换组合。");
    toast().showCard(card, ToastKind::Danger);

    QWidget *bubble = visibleToastBubble();
    ASSERT_NE(bubble, nullptr);
    auto *title  = bubble->findChild<QLabel *>(QStringLiteral("toastTitle"));
    auto *body   = bubble->findChild<QLabel *>(QStringLiteral("toastBody"));
    auto *footer = bubble->findChild<QLabel *>(QStringLiteral("pageHint"));
    auto *close  = bubble->findChild<QToolButton *>(QStringLiteral("toastClose"));
    ASSERT_NE(title, nullptr);
    ASSERT_NE(body, nullptr);
    ASSERT_NE(footer, nullptr);
    ASSERT_NE(close, nullptr);

    EXPECT_EQ(title->text(), card.title);
    EXPECT_EQ(body->text(), card.lines.join(QChar{u'\n'}));
    EXPECT_EQ(footer->text(), card.footer);
    EXPECT_EQ(footer->objectName(), QStringLiteral("pageHint"));
    EXPECT_GE(static_cast<int>(title->font().weight()), static_cast<int>(QFont::DemiBold)) << "标题没有字重层级";
    EXPECT_EQ(body->palette().color(QPalette::WindowText), kLightPalette.text) << "正文被染成语义色";
    EXPECT_EQ(toast().currentIconTint(), kLightPalette.danger);
    EXPECT_TRUE(close->isVisible());
    EXPECT_EQ(close->focusPolicy(), Qt::NoFocus);
    EXPECT_EQ(close->accessibleName(), GyanisScribe::Base::uiText("关闭提示"));

    const int cardHeight = bubble->height();
    close->click();
    QCoreApplication::processEvents();
    EXPECT_EQ(visibleToastBubble(), nullptr) << "关闭按钮没有收掉卡片";

    toast().show(QStringLiteral("单行提示"), ToastKind::Information);
    QWidget *compact = visibleToastBubble();
    ASSERT_NE(compact, nullptr);
    EXPECT_LT(compact->height(), cardHeight) << "卡片没有比单行提示高";
    auto *compactClose = compact->findChild<QToolButton *>(QStringLiteral("toastClose"));
    EXPECT_TRUE(compactClose == nullptr || !compactClose->isVisible()) << "单行提示不该有关闭按钮";
}

/**
 * @brief 钉住悬停暂停按剩余时间恢复
 * @details 光标停在气泡上时不能继续倒计时；移出后要接着剩下的时间，而不是重新从头读秒。
 */
TEST_F(ToastFixture, HoverPausesTheDismissTimer)
{
    toast().setVisibleDurationForTesting(80);
    toast().show(QStringLiteral("可读一会儿"), ToastKind::Information);
    ASSERT_NE(visibleToastBubble(), nullptr);

    toast().setHoverPausedForTesting(true);
    QElapsedTimer clock;
    clock.start();
    spinEventsUntil(clock, 160);
    EXPECT_NE(visibleToastBubble(), nullptr) << "悬停时提示被自动收走";

    toast().setHoverPausedForTesting(false);
    clock.restart();
    spinEventsUntil(clock, 160);
    EXPECT_EQ(visibleToastBubble(), nullptr) << "移出后没有按剩余时间继续";
}

/**
 * @brief 钉住紧凑与卡片各自的默认停留时长
 * @details 卡片信息多，读的时间要长一档；紧凑提示维持三秒。
 */
TEST_F(ToastFixture, DefaultDurationsAreThreeAndFiveSeconds)
{
    toast().show(QStringLiteral("短提示"), ToastKind::Information);
    EXPECT_EQ(toast().currentDurationForTesting(), GyanisScribe::Gui::kToastCompactVisibleMs);

    ToastCard card;
    card.title = QStringLiteral("卡片");
    card.lines = {QStringLiteral("一行")};
    toast().showCard(card, ToastKind::Danger);
    EXPECT_EQ(toast().currentDurationForTesting(), GyanisScribe::Gui::kToastCardVisibleMs);
}

/**
 * @brief 钉住卡片对读屏可读、且不抢焦点
 * @details 气泡不接焦点；标题与正文要合成一段可访问描述，装饰图标不进可访问树。
 */
TEST_F(ToastFixture, CardIsAccessibleAndDoesNotStealFocus)
{
    QWidget *focusBefore = QApplication::focusWidget();
    ToastCard card;
    card.title  = QStringLiteral("1 个全局快捷键未能注册");
    card.lines  = {QStringLiteral("录屏  Ctrl+Alt+R")};
    card.footer = QStringLiteral("已被其他程序占用。");
    toast().showCard(card, ToastKind::Danger);

    QWidget *bubble = visibleToastBubble();
    ASSERT_NE(bubble, nullptr);
    EXPECT_EQ(bubble->accessibleName(), GyanisScribe::Base::uiText("提示"));
    EXPECT_TRUE(bubble->accessibleDescription().contains(QStringLiteral("录屏")));
    EXPECT_TRUE(bubble->accessibleDescription().contains(QStringLiteral("Ctrl+Alt+R")));
    EXPECT_EQ(QApplication::focusWidget(), focusBefore) << "提示抢了焦点";

    auto *icon = bubble->findChild<QWidget *>(QStringLiteral("toastIcon"));
    ASSERT_NE(icon, nullptr);
    EXPECT_TRUE(icon->accessibleName().isEmpty()) << "装饰图标不该有可读名称";
}

/**
 * @brief 钉住气泡可见期间切主题会即时换底与换图标色
 * @details 主题切换不能等下一次提示才生效；可见气泡的底色与语义图标要当场跟上。
 */
TEST_F(ToastFixture, ThemeSwitchWhileVisibleRepaintsTheBubble)
{
    toast().show(QStringLiteral("浅色"), ToastKind::Information);
    QWidget *bubble = visibleToastBubble();
    ASSERT_NE(bubble, nullptr);
    const QImage light = bubble->grab().toImage();
    EXPECT_EQ(light.pixelColor(light.width() - 8, light.height() / 2), kLightPalette.surface);

    ASSERT_TRUE(theme().setTheme(ThemeKind::Dark).has_value());
    QApplication::processEvents();
    const QImage dark = bubble->grab().toImage();
    EXPECT_EQ(dark.pixelColor(dark.width() - 8, dark.height() / 2), kDarkPalette.surface) << "可见气泡没跟主题换底";
    EXPECT_EQ(toast().currentIconTint(), kDarkPalette.secondaryText) << "可见气泡的图标没换色";
}

/**
 * @brief 钉住卡片关闭图标跟着主题换色
 * @details 关闭按钮是图标按钮；主题切换只刷新左侧语义图标时，浅底深字的叉会留在深底上看不见。
 */
TEST_F(ToastFixture, CardCloseIconFollowsTheme)
{
    ToastCard card;
    card.title = QStringLiteral("关闭");
    card.lines = {QStringLiteral("一行")};
    toast().showCard(card, ToastKind::Information);

    QWidget *bubble = visibleToastBubble();
    ASSERT_NE(bubble, nullptr);
    auto *close = bubble->findChild<QToolButton *>(QStringLiteral("toastClose"));
    ASSERT_NE(close, nullptr);
    EXPECT_EQ(dominantIconColor(close), kLightPalette.icon);

    ASSERT_TRUE(theme().setTheme(ThemeKind::Dark).has_value());
    QApplication::processEvents();
    EXPECT_EQ(dominantIconColor(close), kDarkPalette.icon);
}

/**
 * @brief 钉住卡片标题为空时整条标题行连同关闭按钮都不画
 * @details ToastCard 的契约写明三格都可空，title 空时挂在标题行里的关闭按钮一起收掉。
 *          旧实现只看 isCard 就显示标题行，空标题卡片右上角会多出一个无名可点的叉，
 *          读屏描述也混进关闭提示。这里只给正文行，要求标题不可见、关闭按钮不可见，
 *          可读文本只剩正文。
 */
TEST_F(ToastFixture, CardWithEmptyTitleHidesTheTitleRowAndCloseButton)
{
    ToastCard card;
    card.title  = QString{};
    card.lines  = {QStringLiteral("只剩正文"), QStringLiteral("第二行")};
    card.footer = QStringLiteral("脚注仍在");
    toast().showCard(card, ToastKind::Information);

    QWidget *bubble = visibleToastBubble();
    ASSERT_NE(bubble, nullptr);
    auto *title = bubble->findChild<QLabel *>(QStringLiteral("toastTitle"));
    auto *body  = bubble->findChild<QLabel *>(QStringLiteral("toastBody"));
    auto *close = bubble->findChild<QToolButton *>(QStringLiteral("toastClose"));
    ASSERT_NE(body, nullptr);
    EXPECT_TRUE(title == nullptr || (!title->isVisible() && title->text().isEmpty())) << "空标题还占着标题行";
    EXPECT_TRUE(close == nullptr || !close->isVisible()) << "空标题卡片还留着关闭按钮";
    EXPECT_TRUE(body->isVisible());
    EXPECT_EQ(body->text(), card.lines.join(QChar{u'\n'}));
    EXPECT_TRUE(bubble->accessibleDescription().contains(QStringLiteral("只剩正文")));
    EXPECT_TRUE(bubble->accessibleDescription().contains(QStringLiteral("脚注仍在")));
    EXPECT_FALSE(bubble->accessibleDescription().contains(QStringLiteral("关闭")));
}

/**
 * @brief 钉住悬停暂停/恢复由气泡的进入离开事件驱动
 * @details 旧实现靠 100ms 一次的 QTimer 轮询全局光标位置。这里不跑轮询定时器（动画已关），
 *          只给气泡送 Enter/Leave：Enter 后过了期限仍必须可见，Leave 后才按剩余时间消失。
 *          气泡放到远离光标的可用区，Leave 时的位置复核因此不会把光标认成还在气泡上。
 */
TEST_F(ToastFixture, HoverEnterAndLeaveEventsPauseTheDismissTimer)
{
    toast().setVisibleDurationForTesting(80);
    const QRect offCursor{-3000, -3000, 500, 400};
    toast().show(QStringLiteral("可读一会儿"), ToastKind::Information, offCursor);
    QWidget *bubble = visibleToastBubble();
    ASSERT_NE(bubble, nullptr);
    if (bubble->rect().contains(bubble->mapFromGlobal(QCursor::pos())))
    {
        GTEST_SKIP() << "真实光标此刻正落在气泡上，无法用 Enter/Leave 判定悬停切换";
    }

    QEvent enter{QEvent::Enter};
    QCoreApplication::sendEvent(bubble, &enter);
    QElapsedTimer clock;
    clock.start();
    spinEventsUntil(clock, 160);
    EXPECT_NE(visibleToastBubble(), nullptr) << "Enter 之后提示仍被自动收走，没有暂停计时";

    QEvent leave{QEvent::Leave};
    QCoreApplication::sendEvent(bubble, &leave);
    clock.restart();
    spinEventsUntil(clock, 160);
    EXPECT_EQ(visibleToastBubble(), nullptr) << "Leave 之后没有按剩余时间继续倒计时";
}

/**
 * @brief 钉住可见气泡在主题换字体后按真实标签字体重算文字列上边距
 * @details 旧实现只在气泡构造时算一次 m_iconTextPad，之后标签字体变了也不重算。
 *          这里把正文标签字号调大，再切主题触发重算：当前值必须等于按此刻字体度量重算的结果，
 *          而不是构造时留下的那个数。
 */
TEST_F(ToastFixture, IconTextPadRecomputesAfterTheLabelFontChanges)
{
    toast().show(QStringLiteral("基线"), ToastKind::Information);
    QWidget *bubble = visibleToastBubble();
    ASSERT_NE(bubble, nullptr);
    auto *label = bubble->findChild<QLabel *>(QStringLiteral("toastBody"));
    ASSERT_NE(label, nullptr);
    const int beforePad  = toast().currentIconTextPad();
    const int beforeEm   = QFontInfo{label->font()}.pixelSize();
    ASSERT_GT(beforeEm, 0);

    QFont larger = label->font();
    larger.setPixelSize(beforeEm + 8);
    label->setFont(larger);

    // 主题变化会让可见气泡重取图标并重算上边距
    ASSERT_TRUE(theme().setTheme(ThemeKind::Dark).has_value());
    QApplication::processEvents();
    int em = QFontInfo{label->font()}.pixelSize();
    if (em <= beforeEm)
    {
        // 应用样式表把标签字体刷回了默认档：再调一次并切档，确保重算发生在调大字号之后
        label->setFont(larger);
        QApplication::processEvents();
        ASSERT_TRUE(theme().setTheme(ThemeKind::Light).has_value());
        QApplication::processEvents();
        em = QFontInfo{label->font()}.pixelSize();
    }
    ASSERT_GT(em, beforeEm) << "标签字号没有调大，用例前提不成立";

    const int expected = iconTextTopPad(static_cast<int>(IconSize::Medium), label->fontMetrics().ascent(), em, 6);
    EXPECT_EQ(toast().currentIconTextPad(), expected) << "上边距还停在构造时的字体上";
    EXPECT_NE(toast().currentIconTextPad(), beforePad);
}
