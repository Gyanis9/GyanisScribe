/**
 * @file TestRecordingToolbar.cpp
 * @brief 录屏浮动工具栏的单元测试：初值、置灰规则、无障碍名字与三路信号
 * @author Gyanis
 * @date 2026-11-22
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#include "Gui/Record/RecordingToolbar.h"

#include "Core/Record/RecorderConfig.h"
#include "Gui/Resources/IconProvider.h"

#include <gtest/gtest.h>

#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QMouseEvent>
#include <QPoint>
#include <QPushButton>
#include <QSpinBox>
#include <QString>
#include <QToolButton>
#include <QWidget>

#include <memory>

using GyanisScribe::Core::OutputFormat;
using GyanisScribe::Core::RecordMode;
using GyanisScribe::Gui::IconProvider;
using GyanisScribe::Gui::RecordingToolbar;
using GyanisScribe::Gui::RecordingToolbarOptions;

namespace
{
    std::unique_ptr<QApplication> application;
    std::unique_ptr<IconProvider> icons;

    class RecordingToolbarFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝，
            // 而 QCoreApplication::applicationDirPath() 这类调用是在装置函数返回之后才读它们。
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestGuiRecord";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
            icons                       = std::make_unique<IconProvider>();
        }

        static void TearDownTestSuite()
        {
            icons.reset();
            application.reset();
        }

        /// 缺省一套「设置里选过设备、MP4、20 帧/秒」的初值：绝大多数用例只关心自己那一两格
        [[nodiscard]] static RecordingToolbarOptions defaultOptions()
        {
            RecordingToolbarOptions options;
            options.mode               = RecordMode::Region;
            options.frameRate          = 20;
            options.format             = OutputFormat::Mp4;
            options.microphoneEnabled  = true;
            options.systemSoundEnabled = true;
            options.countdownSeconds   = 3;
            options.cursorHighlight    = false;
            return options;
        }

        [[nodiscard]] static std::unique_ptr<RecordingToolbar> makeToolbar(const RecordingToolbarOptions &options, bool microphoneConfigured = true,
                                                                           bool systemSoundConfigured = true)
        {
            return std::make_unique<RecordingToolbar>(*icons, options, microphoneConfigured, systemSoundConfigured);
        }
    };

    /**
     * @brief 按无障碍名字找工具栏上的一个控件
     * @return 找到返回那个控件，所有权在工具栏；没有则返回空指针
     * @details 认名字不认顺序：工具栏加一个控件不该让所有用例都去改下标。
     */
    template<typename Widget>
    [[nodiscard]] Widget *controlOf(const RecordingToolbar &toolbar, const QString &accessibleName)
    {
        const auto candidates = toolbar.findChildren<Widget *>();
        for (auto *candidate: candidates)
        {
            if (candidate->accessibleName() == accessibleName)
            {
                return candidate;
            }
        }
        return nullptr;
    }

    /// 按下再放开：QAbstractButton 的 clicked 要两半齐了才发，只发按下事件会让用例以为按钮没接上
    void clickOn(QAbstractButton *target)
    {
        const QPointF where{5.0, 5.0};
        QMouseEvent   press{QEvent::MouseButtonPress, where, where, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QMouseEvent   release{QEvent::MouseButtonRelease, where, where, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(target, &press);
        QApplication::sendEvent(target, &release);
    }

} // namespace

/**
 * @brief 钉住构造函数传进来的那套值原样出现在 options() 上
 * @details 七格逐一断：漏掉哪一格，用户上一次的挑法就会在下一次录屏里被悄悄换掉。
 *          两个音频开关还要断勾选状态——初始置灰不许顺手把勾去掉。
 */
TEST_F(RecordingToolbarFixture, InitialOptionsComeFromTheConstructor)
{
    RecordingToolbarOptions initial;
    initial.mode               = RecordMode::Region;
    initial.frameRate          = 20;
    initial.format             = OutputFormat::Mp4;
    initial.microphoneEnabled  = false;
    initial.systemSoundEnabled = true;
    initial.countdownSeconds   = 5;
    initial.cursorHighlight    = true;
    auto toolbar               = makeToolbar(initial);

    const auto options = toolbar->options();
    EXPECT_EQ(options.mode, RecordMode::Region) << "模式没照构造时的来";
    EXPECT_EQ(options.frameRate, 20) << "帧率没照构造时的来";
    EXPECT_EQ(options.format, OutputFormat::Mp4) << "格式没照构造时的来";
    EXPECT_FALSE(options.microphoneEnabled) << "麦克风开关是从设置带进来的值，工具栏不许自己改口";
    EXPECT_TRUE(options.systemSoundEnabled) << "系统声音开关没照构造时的来";
    EXPECT_EQ(options.countdownSeconds, 5) << "倒计时没照构造时的来";
    EXPECT_TRUE(options.cursorHighlight) << "光标高亮没照构造时的来";

    auto *microphone  = controlOf<QCheckBox>(*toolbar, QStringLiteral("麦克风"));
    auto *systemSound = controlOf<QCheckBox>(*toolbar, QStringLiteral("系统声音"));
    ASSERT_NE(microphone, nullptr) << "工具栏上该有麦克风开关";
    ASSERT_NE(systemSound, nullptr) << "工具栏上该有系统声音开关";
    EXPECT_FALSE(microphone->isChecked()) << "麦克风开关的勾没跟初值走";
    EXPECT_TRUE(systemSound->isChecked()) << "系统声音开关的勾没跟初值走";
}

/**
 * @brief 钉住拨动帧率会发 optionsChanged 并让 options() 跟着走
 * @details 控制器是照着 options() 去建录制会话的：信号发了值没变，用户拨的帧率就白拨了；
 *          值变了信号没发，控制器还在用上一次的帧率。
 */
TEST_F(RecordingToolbarFixture, ChangingTheFrameRateReportsOptionsChanged)
{
    auto toolbar = makeToolbar(defaultOptions());

    int changed = 0;
    QObject::connect(toolbar.get(), &RecordingToolbar::optionsChanged, toolbar.get(), [&changed] { ++changed; });

    auto *frameRate = controlOf<QSpinBox>(*toolbar, QStringLiteral("帧率"));
    ASSERT_NE(frameRate, nullptr) << "工具栏上该有帧率输入框";

    frameRate->setValue(30);
    EXPECT_GE(changed, 1) << "拨了帧率却没通知控制器";
    EXPECT_EQ(toolbar->options().frameRate, 30) << "options() 还报着旧帧率";
}

/**
 * @brief 钉住 GIF 的两条连带限制：两个音频开关置灰，帧率上限压到 24
 * @details 置灰要配一句说清原因的话——光灰着不让点，用户只会当成坏掉；
 *          帧率上限不压，GIF 编码器要么丢帧要么把调色板搅成一锅粥。
 *          提示语里必须有「GIF」：这是用户唯一能看出「为什么这两格点不了」的地方。
 */
TEST_F(RecordingToolbarFixture, GifGatesBothAudioChecksAndClampsTheFrameRate)
{
    auto toolbar = makeToolbar(defaultOptions());

    auto *microphone  = controlOf<QCheckBox>(*toolbar, QStringLiteral("麦克风"));
    auto *systemSound = controlOf<QCheckBox>(*toolbar, QStringLiteral("系统声音"));
    auto *frameRate   = controlOf<QSpinBox>(*toolbar, QStringLiteral("帧率"));
    ASSERT_NE(microphone, nullptr) << "工具栏上该有麦克风开关";
    ASSERT_NE(systemSound, nullptr) << "工具栏上该有系统声音开关";
    ASSERT_NE(frameRate, nullptr) << "工具栏上该有帧率输入框";

    auto gifOptions      = toolbar->options();
    gifOptions.format    = OutputFormat::Gif;
    gifOptions.frameRate = 30;
    toolbar->setOptions(gifOptions);

    EXPECT_FALSE(microphone->isEnabled()) << "换成 GIF 后麦克风还点得动";
    EXPECT_FALSE(systemSound->isEnabled()) << "换成 GIF 后系统声音还点得动";
    EXPECT_TRUE(microphone->toolTip().contains(QStringLiteral("GIF"))) << "麦克风置灰没写清是 GIF 的锅";
    EXPECT_TRUE(systemSound->toolTip().contains(QStringLiteral("GIF"))) << "系统声音置灰没写清是 GIF 的锅";

    EXPECT_EQ(frameRate->maximum(), GyanisScribe::Core::kMaximumGifFrameRate) << "GIF 的帧率上限没压下来";
    EXPECT_LE(frameRate->value(), GyanisScribe::Core::kMaximumGifFrameRate) << "帧率还停在 GIF 撑不住的值上";
    EXPECT_LE(toolbar->options().frameRate, GyanisScribe::Core::kMaximumGifFrameRate) << "options() 里还留着 GIF 撑不住的帧率";
}

/**
 * @brief 钉住 GIF 夹帧率只是「显示上的夹」，不许把用户挑的帧率永久改掉
 * @details 30 帧/秒是用户在 MP4 下的真实挑法；GIF 撑不住 30，工具栏当场显示 24 是对的，
 *          但那个 24 只是这一轮的显示上限，不是用户改了主意。切回 MP4 必须还回 30——
 *          否则控制器把 options() 存回设置，一次 GIF 录制就会把 30 帧/秒永久改成 24。
 *          第三段反过来钉住另一头：用户在 GIF 里亲手拨到 20，那就是最新意图，
 *          切回 MP4 时不许把夹取前的 30 「复活」过来。
 */
TEST_F(RecordingToolbarFixture, GifFrameRateClampIsReversible)
{
    auto  toolbar   = makeToolbar(defaultOptions());
    auto *frameRate = controlOf<QSpinBox>(*toolbar, QStringLiteral("帧率"));
    ASSERT_NE(frameRate, nullptr) << "工具栏上该有帧率输入框";

    frameRate->setValue(30);
    ASSERT_EQ(toolbar->options().frameRate, 30) << "MP4 下 30 帧/秒都存不住，后面的断言无从谈起";

    auto gifOptions   = toolbar->options();
    gifOptions.format = OutputFormat::Gif;
    toolbar->setOptions(gifOptions);
    EXPECT_EQ(frameRate->value(), GyanisScribe::Core::kMaximumGifFrameRate) << "GIF 下帧率没夹到上限";
    EXPECT_LE(toolbar->options().frameRate, GyanisScribe::Core::kMaximumGifFrameRate) << "GIF 下 options() 还报着 30，录出来会丢帧";

    auto mp4Options   = toolbar->options();
    mp4Options.format = OutputFormat::Mp4;
    toolbar->setOptions(mp4Options);
    EXPECT_EQ(frameRate->value(), 30) << "切回 MP4 后帧率没回到 30：用户挑的值被 GIF 的 24 永久改掉了";
    EXPECT_EQ(toolbar->options().frameRate, 30) << "options() 没把用户挑的 30 还回来";

    auto gifAgain   = toolbar->options();
    gifAgain.format = OutputFormat::Gif;
    toolbar->setOptions(gifAgain);
    frameRate->setValue(20);
    EXPECT_EQ(toolbar->options().frameRate, 20) << "GIF 下用户拨到 20，options() 没跟着走";

    auto mp4Again   = toolbar->options();
    mp4Again.format = OutputFormat::Mp4;
    toolbar->setOptions(mp4Again);
    EXPECT_EQ(frameRate->value(), 20) << "用户在 GIF 里亲手挑的 20，被夹取前的 30 顶掉了";
    EXPECT_EQ(toolbar->options().frameRate, 20) << "options() 没跟着用户最新的挑法";
}

/**
 * @brief 钉住「能录多少帧」与「用户挑了多少帧」是两条读路，谁问谁拿对
 * @details 建会话要的是能录的值（`options()`）：GIF 撑不住 30，`RecorderConfig` 会硬拒 >24。
 *          回写设置要的是用户真挑的值（`preferredFrameRate()`）：把 GIF 的临时上限存成长期偏好，
 *          用户下次录 MP4 就只剩 24 了。两条读路都得当场给出各自的答案。
 */
TEST_F(RecordingToolbarFixture, PreferredFrameRateSurvivesTheClamp)
{
    auto  toolbar   = makeToolbar(defaultOptions());
    auto *frameRate = controlOf<QSpinBox>(*toolbar, QStringLiteral("帧率"));
    ASSERT_NE(frameRate, nullptr) << "工具栏上该有帧率输入框";

    frameRate->setValue(30);
    ASSERT_EQ(toolbar->preferredFrameRate(), 30) << "MP4 下用户挑的 30 就该是 30";

    auto gifOptions   = toolbar->options();
    gifOptions.format = OutputFormat::Gif;
    toolbar->setOptions(gifOptions);
    EXPECT_EQ(toolbar->options().frameRate, GyanisScribe::Core::kMaximumGifFrameRate) << "options() 该报这一档真能录的值";
    EXPECT_EQ(toolbar->preferredFrameRate(), 30) << "preferredFrameRate() 该留住用户挑的 30，不许被 GIF 的 24 顶掉";

    frameRate->setValue(20);
    EXPECT_EQ(toolbar->preferredFrameRate(), 20) << "用户在 GIF 里亲手拨到 20，那就是新的意图";
}

/**
 * @brief 钉住「整套换值」是事实声明：夹取时留下的旧快照不许回头盖掉调用方给的值
 * @details 夹着的时候有人调 `setOptions()` 换一整套（例如 Task 5 的控制器把设置里的值铺回来），
 *          那一套里的帧率就是最新事实；夹取前记下的 30 已经过期，再拿它去还原就是把调用方的值吞掉。
 */
TEST_F(RecordingToolbarFixture, SetOptionsOverridesAStaleClampSnapshot)
{
    auto  toolbar   = makeToolbar(defaultOptions());
    auto *frameRate = controlOf<QSpinBox>(*toolbar, QStringLiteral("帧率"));
    ASSERT_NE(frameRate, nullptr) << "工具栏上该有帧率输入框";

    frameRate->setValue(30);
    auto gifOptions   = toolbar->options();
    gifOptions.format = OutputFormat::Gif;
    toolbar->setOptions(gifOptions);
    ASSERT_EQ(toolbar->preferredFrameRate(), 30) << "夹取前该记下 30，后面的断言才有意义";

    auto replacement      = toolbar->options();
    replacement.frameRate = 15;
    toolbar->setOptions(replacement);
    EXPECT_EQ(frameRate->value(), 15) << "控件没照调用方给的值走";
    EXPECT_EQ(toolbar->preferredFrameRate(), 15) << "夹取时记下的 30 盖掉了调用方给的 15";
}

/**
 * @brief 钉住没配设备的那一格置灰、但不改勾选状态
 * @details 置灰只是「现在录不了这条声」，不是「用户不想要这条声」：
 *          把勾抹掉，用户去设置里补完设备回来，还得自己想起来再勾一次。
 */
TEST_F(RecordingToolbarFixture, UnconfiguredDeviceGatesItsCheckWithoutChangingIt)
{
    auto initial               = defaultOptions();
    initial.microphoneEnabled  = true;
    initial.systemSoundEnabled = true;
    auto toolbar               = makeToolbar(initial, false, false);

    auto *microphone  = controlOf<QCheckBox>(*toolbar, QStringLiteral("麦克风"));
    auto *systemSound = controlOf<QCheckBox>(*toolbar, QStringLiteral("系统声音"));
    ASSERT_NE(microphone, nullptr) << "工具栏上该有麦克风开关";
    ASSERT_NE(systemSound, nullptr) << "工具栏上该有系统声音开关";

    EXPECT_FALSE(microphone->isEnabled()) << "没配麦克风设备，开关却还点得动";
    EXPECT_FALSE(systemSound->isEnabled()) << "没配系统声设备，开关却还点得动";
    EXPECT_TRUE(microphone->isChecked()) << "置灰顺手把勾抹了：用户补完设备还得再勾一次";
    EXPECT_TRUE(systemSound->isChecked()) << "置灰顺手把勾抹了：用户补完设备还得再勾一次";
    EXPECT_TRUE(toolbar->options().microphoneEnabled) << "options() 里的勾被置灰改掉了";
    EXPECT_TRUE(toolbar->options().systemSoundEnabled) << "options() 里的勾被置灰改掉了";
}

/**
 * @brief 钉住「开始」跟着选区可用性走
 * @details Region 模式下还没有选区时按下开始，录出来的是一整屏——用户以为录的是一小块。
 *          两态都断：只断不可按的那一半，一句常驻的 setEnabled(false) 也能骗过去。
 */
TEST_F(RecordingToolbarFixture, StartButtonFollowsRegionAvailability)
{
    auto toolbar = makeToolbar(defaultOptions());

    auto *start = controlOf<QPushButton>(*toolbar, QStringLiteral("开始录制"));
    ASSERT_NE(start, nullptr) << "工具栏上该有一枚开始键";
    EXPECT_TRUE(start->isEnabled()) << "有选区时开始键该按得动";

    toolbar->setRegionAvailable(false);
    EXPECT_FALSE(start->isEnabled()) << "没有选区时开始键还可按：按下去录的是一整屏";

    toolbar->setRegionAvailable(true);
    EXPECT_TRUE(start->isEnabled()) << "选区回来后开始键没跟着恢复可按";
}

/**
 * @brief 钉住十个无障碍名字：测试靠它们找控件，读屏软件也只有它们
 * @details 名字是对外契约，改一个字，读屏用户听到的按钮就变成了别的意思。
 */
TEST_F(RecordingToolbarFixture, EveryControlIsReachableByItsAccessibleName)
{
    auto toolbar = makeToolbar(defaultOptions());

    const auto names = {QStringLiteral("录屏选区"), QStringLiteral("录屏整屏"), QStringLiteral("帧率"),     QStringLiteral("输出格式"), QStringLiteral("录制倒计时"),
                        QStringLiteral("麦克风"),   QStringLiteral("系统声音"), QStringLiteral("光标高亮"), QStringLiteral("开始录制"), QStringLiteral("取消")};
    for (const auto &name: names)
    {
        EXPECT_NE(controlOf<QWidget>(*toolbar, name), nullptr) << "工具栏上找不到无障碍名字为 " << name.toStdString() << " 的控件";
    }
}

/**
 * @brief 钉住两颗键各自发各自的信号，且互不串味
 * @details 开始与取消决定的是完全相反的两件事：按错的后果是一份成品或者一片空白。
 */
TEST_F(RecordingToolbarFixture, StartAndCancelEmitTheirSignals)
{
    auto toolbar = makeToolbar(defaultOptions());

    int starts  = 0;
    int cancels = 0;
    QObject::connect(toolbar.get(), &RecordingToolbar::startRequested, toolbar.get(), [&starts] { ++starts; });
    QObject::connect(toolbar.get(), &RecordingToolbar::cancelRequested, toolbar.get(), [&cancels] { ++cancels; });

    auto *start  = controlOf<QPushButton>(*toolbar, QStringLiteral("开始录制"));
    auto *cancel = controlOf<QPushButton>(*toolbar, QStringLiteral("取消"));
    ASSERT_NE(start, nullptr) << "工具栏上该有一枚开始键";
    ASSERT_NE(cancel, nullptr) << "工具栏上该有一枚取消键";

    clickOn(start);
    EXPECT_EQ(starts, 1) << "按了开始却没发出开始请求";
    EXPECT_EQ(cancels, 0) << "开始走成了取消，用户什么都录不到";

    clickOn(cancel);
    EXPECT_EQ(cancels, 1) << "按了取消却没发出取消请求";
    EXPECT_EQ(starts, 1) << "取消走成了开始，桌面上会多一段没人要的录像";
}

/**
 * @brief 钉住两颗模式格真的换档，且换完要报出来
 * @details 遮罩只听 optionsChanged 才知道工具栏换了档：这一格若只改了外观不报，
 *          用户点了「录屏整屏」遮罩还是选区档，点「录屏选区」遮罩还是整屏档——两个方向都不对。
 */
TEST_F(RecordingToolbarFixture, ModeButtonsSwitchTheReportedMode)
{
    auto toolbar = makeToolbar(defaultOptions());

    int reports = 0;
    QObject::connect(toolbar.get(), &RecordingToolbar::optionsChanged, toolbar.get(), [&reports] { ++reports; });

    auto *region     = controlOf<QToolButton>(*toolbar, QStringLiteral("录屏选区"));
    auto *fullScreen = controlOf<QToolButton>(*toolbar, QStringLiteral("录屏整屏"));
    ASSERT_NE(region, nullptr) << "工具栏上该有「录屏选区」这一格";
    ASSERT_NE(fullScreen, nullptr) << "工具栏上该有「录屏整屏」这一格";
    ASSERT_EQ(toolbar->options().mode, RecordMode::Region) << "前提没造出来：初值该是选区档";

    clickOn(fullScreen);
    EXPECT_EQ(toolbar->options().mode, RecordMode::FullScreen) << "点了「录屏整屏」，报出来的档还是选区";
    EXPECT_EQ(reports, 1) << "换了档却没报 optionsChanged，遮罩那边不会跟着切";

    clickOn(region);
    EXPECT_EQ(toolbar->options().mode, RecordMode::Region) << "点回「录屏选区」，报出来的档还是整屏";
    EXPECT_EQ(reports, 2) << "换回选区档也该报一次";
}

/**
 * @brief 钉住工具栏不抢焦点
 * @details Esc 只由遮罩处理。工具栏一旦能被激活，用户碰一下它上面的格子，键盘就落过去了，
 *          Esc 从此什么也不做——层收不掉，开始键又是灰的，用户只能强杀。
 */
TEST_F(RecordingToolbarFixture, ToolbarDoesNotTakeFocus)
{
    auto toolbar = makeToolbar(defaultOptions());

    EXPECT_TRUE(toolbar->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus)) << "工具栏会接焦点，碰一下它 Esc 就失效了";
    EXPECT_TRUE(toolbar->testAttribute(Qt::WA_ShowWithoutActivating)) << "工具栏显示时会激活自己，键盘就从遮罩上跑了";
}
