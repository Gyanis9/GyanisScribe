/**
 * @file TestRecordingRegionController.cpp
 * @brief 录屏选区控制器的六条判据：读哪一档、造层收层、写回设置、按屏起录
 * @details 控制器只管「设置读出来 → 遮罩与工具栏 → 写回 → 请协调器起录」这一段，
 *          所以这里的替身只保证帧够大、编码立刻回一件成品，判据全落在设置与起录请求上。
 */

#include "App/RecordingCoordinator.h"
#include "App/RecordingRegionController.h"
#include "Base/Paths.h"
#include "Core/Capture/IScreenCaptureSource.h"
#include "Core/Record/IRecordingEncoder.h"
#include "Core/Record/RecorderConfig.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/Annotation/AnnotationToolbarGeometry.h"
#include "Gui/Controls/Toast.h"
#include "Gui/Record/RecordingHud.h"
#include "Gui/Record/RecordingRegionOverlay.h"
#include "Gui/Record/RecordingToolbar.h"
#include "Gui/Resources/IconProvider.h"
#include "Platform/IPlatformIntegration.h"
#include "Plugins/Recording/RecordingService.h"

#include <QAbstractButton>
#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRect>
#include <QScreen>
#include <QSize>
#include <QSpinBox>
#include <QString>
#include <QToolButton>
#include <QVariant>
#include <QWidget>

#include <QTest>

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using GyanisScribe::App::RecordingCoordinator;
using GyanisScribe::App::RecordingRegionController;
using GyanisScribe::App::RecordingStartRequest;
using GyanisScribe::Base::CapturedImage;
using GyanisScribe::Base::Error;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Base::Expected;
using GyanisScribe::Core::IRecordingEncoder;
using GyanisScribe::Core::IScreenCaptureSource;
using GyanisScribe::Core::RecorderConfig;
using GyanisScribe::Core::RecordMode;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Gui::IconProvider;
using GyanisScribe::Gui::RecordingRegionOverlay;
using GyanisScribe::Gui::RecordingToolbar;
using GyanisScribe::Gui::ToastKind;
using GyanisScribe::Plugins::RecordingService;

namespace
{
    // argv 的缓冲要活过应用对象的整个生命期，所以放在文件作用域
    char  applicationArgument[]  = "TestRecordingRegionController";
    char *applicationArguments[] = {applicationArgument, nullptr};

    std::unique_ptr<QApplication> application;

    /// 离屏平台默认那块屏没有名字，而设置校验要求屏名非空，所以自备一块有名字的屏。
    /// 原点故意不在 (0,0)：遮罩给的是屏内局部坐标，摆放工具栏用的却是全局坐标，
    /// 屏原点为零时两种坐标恰好重合，这一类错位就再也测不出来了
    constexpr char kScreensConfigJson[] = R"({ "synchronousWindowSystemEvents": false, "windowFrameMargins": true,
        "screens": [
            {"name": "screen-main", "x": 120, "y": 80, "width": 800, "height": 600, "logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1.0}
        ] })";

    /// 本可执行体的离屏屏配置文件名，TearDownTestSuite 负责删掉
    QString screensConfigFileName;

    /// 等起录或超时的上限：到上限仍不成立时用例判红，而不是挂住
    constexpr qint64 kWaitPatienceMs = 10'000;

    /// 停止后到处理完事件的观察窗口
    constexpr qint64 kStopSettleMs = 200;

    /// 用例里框出来的那块：按下与松开都取屏内局部逻辑坐标
    constexpr QPoint kDragFrom{10, 10};
    constexpr QPoint kDragTo{60, 40};

    /**
     * @brief 给一张整屏纯色帧的抓帧来源
     * @details 帧要盖得住整块屏：选区模式会在这张整屏帧上按逻辑坐标裁，帧比选区还小就会裁空，
     *          起录即失败会把「写回有没有生效」的判据一起带偏。
     */
    class StubCaptureSource final : public IScreenCaptureSource
    {
    public:
        [[nodiscard]] Expected<CapturedImage> grabScreen(const QString &screenName) const override
        {
            return frame(screenName);
        }

        [[nodiscard]] Expected<CapturedImage> grabWindow(const quintptr windowHandle) const override
        {
            static_cast<void>(windowHandle);
            return frame(QStringLiteral("screen0"));
        }

    private:
        [[nodiscard]] static CapturedImage frame(const QString &screenName)
        {
            QImage image{QSize{1920, 1080}, QImage::Format_ARGB32_Premultiplied};
            image.fill(QColor(32, 32, 32));
            return CapturedImage{image, QSize{1920, 1080}, 1.0, screenName};
        }
    };

    /**
     * @brief 立刻回一件成品的编码替身
     * @details 用例不等真编码：成品路径与帧数都不参与判据。
     */
    class InstantEncoder final : public IRecordingEncoder
    {
    public:
        [[nodiscard]] Expected<std::filesystem::path> encode(const RecorderConfig &config, const std::filesystem::path &frameDirectory, const int frameCount,
                                                             const qint64 recordedDurationMs, const std::filesystem::path &audioWav) override
        {
            static_cast<void>(config);
            static_cast<void>(frameCount);
            static_cast<void>(recordedDurationMs);
            static_cast<void>(audioWav);
            m_calls.fetch_add(1);
            return frameDirectory / "product.mp4";
        }

        [[nodiscard]] int callCount() const noexcept
        {
            return m_calls.load();
        }

    private:
        std::atomic<int> m_calls{0};
    };

    /**
     * @brief 只演「这一族用不上」的平台替身
     * @details 选区这条链一次都不碰窗口枚举与前台窗口，所以那些入口一律回 PlatformUnsupported。
     */
    class StubPlatformIntegration final : public GyanisScribe::Platform::IPlatformIntegration
    {
    public:
        [[nodiscard]] GyanisScribe::Platform::PlatformCapabilities capabilities() const noexcept override
        {
            GyanisScribe::Platform::PlatformCapabilities capabilities;
            capabilities.captureExclusion = m_captureExclusion;
            return capabilities;
        }

        [[nodiscard]] QString displayName() const override
        {
            return QStringLiteral("选区控制器替身");
        }

        [[nodiscard]] std::unique_ptr<GyanisScribe::Platform::IHotkeyBackend> createHotkeyBackend() override
        {
            return nullptr;
        }

        [[nodiscard]] Expected<GyanisScribe::Platform::ForegroundWindow> foregroundWindow() const override
        {
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "选区控制器替身不演取前台窗口这一项"});
        }

        [[nodiscard]] Expected<bool> autostartEnabled() const override
        {
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "选区控制器替身不演开机启动这一项"});
        }

        [[nodiscard]] Expected<void> setAutostart(const bool enabled) override
        {
            static_cast<void>(enabled);
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "选区控制器替身不演开机启动这一项"});
        }

        [[nodiscard]] Expected<std::vector<GyanisScribe::Platform::ScreenWindow>> screenWindows() const override
        {
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "选区控制器替身不演枚举窗口这一项"});
        }

        [[nodiscard]] Expected<std::vector<QRect>> elementChainAtPoint(const QPoint &globalLogicalPoint, const std::vector<quintptr> &excludeWindowHandles) const override
        {
            static_cast<void>(globalLogicalPoint);
            static_cast<void>(excludeWindowHandles);
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "选区控制器替身不演界面元素这一项"});
        }

        /// Accept capture exclusion: recording cannot start if the HUD would be captured.
        [[nodiscard]] Expected<void> excludeWindowFromCapture(const quintptr windowHandle) const override
        {
            static_cast<void>(windowHandle);
            ++m_exclusionCalls;
            return {};
        }

        bool m_captureExclusion = true; ///< 默认保留原能力位真值；用例可改为 false 模拟旧系统
        mutable int m_exclusionCalls = 0; ///< 排除接口被调用的次数
    };

    /**
     * @brief 轮询到条件成立或超时
     * @param predicate 成立即返回的条件
     * @return 条件最终是否成立
     */
    template<typename Predicate>
    bool spinUntil(const Predicate &predicate)
    {
        QElapsedTimer wall;
        wall.start();
        while (wall.elapsed() < kWaitPatienceMs)
        {
            if (predicate())
                return true;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        }
        return predicate();
    }

    /**
     * @brief 空转一段固定的时间
     * @param milliseconds 时长
     */
    void spinFor(const qint64 milliseconds)
    {
        QElapsedTimer wall;
        wall.start();
        while (wall.elapsed() < milliseconds)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }

    /**
     * @brief 按可访问名在控件树里找一颗控件
     * @tparam Widget 要找到的控件类型
     * @param root 查找起点
     * @param accessibleName 可访问名
     * @return 命中的控件，找不到为空
     */
    template<typename Widget>
    [[nodiscard]] Widget *controlOf(const QWidget &root, const QString &accessibleName)
    {
        for (Widget *const candidate: root.findChildren<Widget *>())
        {
            if (candidate->accessibleName() == accessibleName)
                return candidate;
        }
        return nullptr;
    }

    /**
     * @brief 在按钮上按一下
     * @param target 目标按钮
     * @details 按下与松开两半都要发：QAbstractButton 只在松开时才发 clicked。
     *          工具栏的模式格是 QToolButton，也走这一条。
     */
    void clickOn(QAbstractButton *const target)
    {
        const QPointF where{5.0, 5.0};
        QMouseEvent   press{QEvent::MouseButtonPress, where, where, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QMouseEvent   release{QEvent::MouseButtonRelease, where, where, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(target, &press);
        QApplication::sendEvent(target, &release);
    }

    /**
     * @brief 当前露着的选区遮罩
     * @return 遮罩，没露出来为空
     */
    [[nodiscard]] RecordingRegionOverlay *visibleOverlay()
    {
        for (QWidget *const widget: QApplication::topLevelWidgets())
        {
            if (auto *const overlay = qobject_cast<RecordingRegionOverlay *>(widget); overlay != nullptr && overlay->isVisible())
                return overlay;
        }
        return nullptr;
    }

    /**
     * @brief 当前露着的录屏工具栏
     * @return 工具栏，没露出来为空
     */
    [[nodiscard]] RecordingToolbar *visibleToolbar()
    {
        for (QWidget *const widget: QApplication::topLevelWidgets())
        {
            if (auto *const toolbar = qobject_cast<RecordingToolbar *>(widget); toolbar != nullptr && toolbar->isVisible())
                return toolbar;
        }
        return nullptr;
    }

    /**
     * @brief 在遮罩上拖出一个选区
     * @param target 遮罩
     * @param pressPoint 按下点
     * @param releasePoint 松开点
     */
    void dragOn(QWidget &target, const QPoint pressPoint, const QPoint releasePoint)
    {
        const auto  modifiers = Qt::KeyboardModifiers{};
        QMouseEvent press{QEvent::MouseButtonPress, QPointF{pressPoint}, QPointF{pressPoint}, Qt::LeftButton, Qt::LeftButton, modifiers};
        QApplication::sendEvent(&target, &press);
        QMouseEvent move{QEvent::MouseMove, QPointF{releasePoint}, QPointF{releasePoint}, Qt::NoButton, Qt::LeftButton, modifiers};
        QApplication::sendEvent(&target, &move);
        QMouseEvent release{QEvent::MouseButtonRelease, QPointF{releasePoint}, QPointF{releasePoint}, Qt::LeftButton, Qt::NoButton, modifiers};
        QApplication::sendEvent(&target, &release);
    }

    /**
     * @brief 按在工具栏的「开始录制」上
     * @details 断言放在这里是为了六条判据共用同一段「找到按钮并点下去」。
     */
    void clickStartButton()
    {
        RecordingToolbar *const toolbar = visibleToolbar();
        ASSERT_NE(toolbar, nullptr) << "要按开始录制，工具栏却没露出来";
        QPushButton *const start = controlOf<QPushButton>(*toolbar, QStringLiteral("开始录制"));
        ASSERT_NE(start, nullptr) << "工具栏里没有「开始录制」这一颗";
        ASSERT_TRUE(start->isEnabled()) << "框过选区之后「开始录制」应当可点";
        clickOn(start);
    }

    /**
     * @brief 把屏名钉住的协调器
     * @details recordingScreenName 是协调器自己拼配置时用的那一条：钉到主屏，
     *          这样 configForTesting 拼出来的配置与控制器起录请求指向同一块屏。
     */
    class TestRecordingCoordinator final : public RecordingCoordinator
    {
    public:
        TestRecordingCoordinator(IScreenCaptureSource &captureSource, GyanisScribe::Platform::IPlatformIntegration &integration, GyanisScribe::Core::ISettingsStore &settings,
                                 IconProvider &icons, std::unique_ptr<RecordingService> service, QObject *parent = nullptr) :
            RecordingCoordinator(captureSource, integration, settings, icons, std::move(service), parent)
        {
        }

    protected:
        [[nodiscard]] QString recordingScreenName() const override
        {
            const QScreen *const screen = QGuiApplication::primaryScreen();
            return screen != nullptr ? screen->name() : QString{};
        }
    };

    /**
     * @brief 把目标屏钉住的控制器
     * @details 离屏平台始终有一块屏，「没有屏幕」只能靠覆写把它变成空。
     */
    class TestRecordingRegionController final : public RecordingRegionController
    {
    public:
        using RecordingRegionController::RecordingRegionController;

        QScreen *pinned = nullptr; ///< 用例指定的目标屏；空即「没有可用屏幕」

    protected:
        [[nodiscard]] QScreen *targetScreen() const override
        {
            return pinned;
        }
    };

    /**
     * @brief 选区控制器的夹具
     * @details 协调器用真货：写回、起录、成品这几段都走真实路径；只把抓帧与编码换成替身。
     */
    class RecordingRegionControllerFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            screensConfigFileName = QStringLiteral("recording-region-screens-%1.json").arg(QString::number(QRandomGenerator::global()->generate64(), 16));
            QFile screensConfigFile{screensConfigFileName};
            ASSERT_TRUE(screensConfigFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) << "离屏配置写不进当前目录";
            ASSERT_GT(screensConfigFile.write(kScreensConfigJson), 0);
            screensConfigFile.close();
            qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen:configfile=") + screensConfigFileName.toUtf8());
            QCoreApplication::setApplicationName(QStringLiteral("TestRecordingRegionController-%1").arg(QCoreApplication::applicationPid()));
            int argumentCount = 1;
            application       = std::make_unique<QApplication>(argumentCount, applicationArguments);
        }

        static void TearDownTestSuite()
        {
            application.reset();
            QFile::remove(screensConfigFileName);
        }

        void SetUp() override
        {
            const auto *const info = ::testing::UnitTest::GetInstance()->current_test_info();
            m_root                 = std::filesystem::temp_directory_path() / std::format("GyanisScribe-RecordingRegion.{}_{}", info->test_suite_name(), info->name());
            std::filesystem::remove_all(m_root);
            std::filesystem::create_directories(m_root);

            m_settings = std::make_unique<SettingsStore>(m_root / "settings.ini");
            ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kPathRecording, GyanisScribe::Base::Paths::toDisplayText(m_root / "out")).has_value());
            ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordCountdownSeconds, 0).has_value());
            ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordDefaultFrameRate, 15).has_value());
            ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordFormat, QStringLiteral("Mp4")).has_value());
            ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordScope, QStringLiteral("Region")).has_value());

            m_icons              = std::make_unique<IconProvider>();
            auto service         = std::make_unique<RecordingService>(m_source, m_encoder, m_platform);
            m_coordinator        = std::make_unique<TestRecordingCoordinator>(m_source, m_platform, *m_settings, *m_icons, std::move(service));
            m_controller         = std::make_unique<TestRecordingRegionController>(*m_coordinator, m_source, m_platform, *m_settings, *m_icons);
            m_controller->pinned = QGuiApplication::primaryScreen();

            QObject::connect(m_coordinator.get(), &RecordingCoordinator::messageForUser, [this](const QString &message, const ToastKind) { m_messages.push_back(message); });
            QObject::connect(m_controller.get(), &RecordingRegionController::messageForUser, [this](const QString &message, const ToastKind) { m_messages.push_back(message); });
        }

        void TearDown() override
        {
            m_controller.reset();
            if (m_coordinator != nullptr && m_coordinator->isRecording())
                m_coordinator->cancel();
            m_coordinator.reset();
            m_icons.reset();
            m_settings.reset();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            std::filesystem::remove_all(m_root);
            std::filesystem::remove_all(GyanisScribe::Base::Paths::cacheDirectory() / "Recording");
        }

        /// 用例钉住的那块屏的名字
        [[nodiscard]] QString pinnedScreenName() const
        {
            if (m_controller->pinned != nullptr)
                return m_controller->pinned->name();
            const QScreen *const screen = QGuiApplication::primaryScreen();
            return screen != nullptr ? screen->name() : QString{};
        }

        std::vector<QString>                           m_messages;                                     ///< 协调器与控制器的提示，按到达顺序
        std::filesystem::path                          m_root;                                         ///< 本用例的临时根目录
        StubCaptureSource                              m_source;                                       ///< 抓帧替身
        std::shared_ptr<InstantEncoder>                m_encoder = std::make_shared<InstantEncoder>(); ///< 编码替身
        StubPlatformIntegration                        m_platform;                                     ///< 平台替身
        std::unique_ptr<SettingsStore>                 m_settings;                                     ///< 真设置存储，写回判据就落在它身上
        std::unique_ptr<IconProvider>                  m_icons;                                        ///< 工具栏要的图标来源
        std::unique_ptr<TestRecordingCoordinator>      m_coordinator;                                  ///< 真协调器
        std::unique_ptr<TestRecordingRegionController> m_controller;                                   ///< 被测控制器
    };

    /**
     * @brief 窗口模式不吃这一层
     * @details 旧的前台窗口路径原样保留：读到的范围是 Window 就直接交回调用方。
     */
    TEST_F(RecordingRegionControllerFixture, WindowScopeFallsBackToTheOldPath)
    {
        ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordScope, QStringLiteral("Window")).has_value());

        EXPECT_FALSE(m_controller->begin());
        EXPECT_FALSE(m_controller->isOverlayVisibleForTesting());
        EXPECT_TRUE(m_messages.empty());
    }

    /**
     * @brief 取消只收层
     * @details 用户按 Esc 走的那一条：层收掉，设置一个都不动，也不起录。
     */
    TEST_F(RecordingRegionControllerFixture, CancelClosesTheLayerAndWritesNothing)
    {
        const QString scope       = m_settings->stringValue(GyanisScribe::Core::kRecordScope, QString{});
        const QString format      = m_settings->stringValue(GyanisScribe::Core::kRecordFormat, QString{});
        const int     frameRate   = m_settings->intValue(GyanisScribe::Core::kRecordDefaultFrameRate, 0);
        const int     countdown   = m_settings->intValue(GyanisScribe::Core::kRecordCountdownSeconds, 0);
        const bool    highlight   = m_settings->boolValue(GyanisScribe::Core::kRecordCursorHighlight, false);
        const bool    microphone  = m_settings->boolValue(GyanisScribe::Core::kRecordAudioMicrophoneEnabled, false);
        const bool    systemSound = m_settings->boolValue(GyanisScribe::Core::kRecordAudioSystemSoundEnabled, false);
        const QString history     = m_settings->stringValue(GyanisScribe::Core::kCaptureRegionHistory, QString{});

        ASSERT_TRUE(m_controller->begin());
        RecordingRegionOverlay *const overlay = visibleOverlay();
        ASSERT_NE(overlay, nullptr) << "begin 为真时遮罩就该露出来";

        QKeyEvent escape{QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier};
        QApplication::sendEvent(overlay, &escape);

        EXPECT_FALSE(m_controller->isOverlayVisibleForTesting());
        EXPECT_EQ(m_settings->stringValue(GyanisScribe::Core::kRecordScope, QString{}), scope);
        EXPECT_EQ(m_settings->stringValue(GyanisScribe::Core::kRecordFormat, QString{}), format);
        EXPECT_EQ(m_settings->intValue(GyanisScribe::Core::kRecordDefaultFrameRate, 0), frameRate);
        EXPECT_EQ(m_settings->intValue(GyanisScribe::Core::kRecordCountdownSeconds, 0), countdown);
        EXPECT_EQ(m_settings->boolValue(GyanisScribe::Core::kRecordCursorHighlight, false), highlight);
        EXPECT_EQ(m_settings->boolValue(GyanisScribe::Core::kRecordAudioMicrophoneEnabled, false), microphone);
        EXPECT_EQ(m_settings->boolValue(GyanisScribe::Core::kRecordAudioSystemSoundEnabled, false), systemSound);
        EXPECT_EQ(m_settings->stringValue(GyanisScribe::Core::kCaptureRegionHistory, QString{}), history);
        EXPECT_FALSE(m_coordinator->isRecording());
        EXPECT_TRUE(m_messages.empty());
    }

    /**
     * @brief 层还挂着时再来一次当取消
     * @details 连按快捷键不该叠出第二层，也不该顺手把设置写一遍。
     */
    TEST_F(RecordingRegionControllerFixture, SecondBeginActsAsCancel)
    {
        ASSERT_TRUE(m_controller->begin());
        ASSERT_TRUE(m_controller->isOverlayVisibleForTesting());

        const QString scope  = m_settings->stringValue(GyanisScribe::Core::kRecordScope, QString{});
        const QString format = m_settings->stringValue(GyanisScribe::Core::kRecordFormat, QString{});

        EXPECT_TRUE(m_controller->begin());
        EXPECT_FALSE(m_controller->isOverlayVisibleForTesting());
        EXPECT_EQ(m_settings->stringValue(GyanisScribe::Core::kRecordScope, QString{}), scope);
        EXPECT_EQ(m_settings->stringValue(GyanisScribe::Core::kRecordFormat, QString{}), format);
        EXPECT_FALSE(m_coordinator->isRecording());
        EXPECT_TRUE(m_messages.empty());
    }

    /**
     * @brief 开始录制把工具栏上的选择写回设置并记下选区
     * @details 写回只在该写的时候写：点了开始才落盘，且只动开关不碰设备键。
     */
    TEST_F(RecordingRegionControllerFixture, StartWritesBackAndRemembersTheRegion)
    {
        ASSERT_TRUE(m_controller->begin());
        RecordingRegionOverlay *const overlay = visibleOverlay();
        ASSERT_NE(overlay, nullptr) << "begin 为真时遮罩就该露出来";
        ASSERT_GE(overlay->width(), kDragTo.x() + 1);
        ASSERT_GE(overlay->height(), kDragTo.y() + 1);

        dragOn(*overlay, kDragFrom, kDragTo);
        clickStartButton();

        ASSERT_TRUE(spinUntil([this] { return m_coordinator->isRecording(); }));
        EXPECT_FALSE(m_controller->isOverlayVisibleForTesting());
        EXPECT_EQ(m_settings->stringValue(GyanisScribe::Core::kRecordScope, QString{}), QStringLiteral("Region"));
        EXPECT_EQ(m_settings->stringValue(GyanisScribe::Core::kRecordFormat, QString{}), QStringLiteral("Mp4"));
        EXPECT_EQ(m_settings->intValue(GyanisScribe::Core::kRecordDefaultFrameRate, 0), 15);
        EXPECT_EQ(m_settings->intValue(GyanisScribe::Core::kRecordCountdownSeconds, 0), 0);

        const QString history = m_settings->stringValue(GyanisScribe::Core::kCaptureRegionHistory, QString{});
        ASSERT_FALSE(history.isEmpty()) << "选区该记进历史，下次 begin 才有初始框";
        EXPECT_TRUE(history.contains(pinnedScreenName())) << "历史里要带上屏名：" << history.toStdString();

        m_coordinator->cancel();
        spinFor(kStopSettleMs);
    }

    /**
     * @brief 没有屏时只提示一次，什么也不建
     * @details 提示完仍返回 true：这一轮已经交代过了，调用方不该再走 toggle。
     */
    TEST_F(RecordingRegionControllerFixture, NoScreenAnnouncesOnceAndCreatesNothing)
    {
        m_controller->pinned = nullptr;

        EXPECT_TRUE(m_controller->begin());
        ASSERT_EQ(m_messages.size(), 1U) << "没有屏只该有一条提示";
        EXPECT_FALSE(m_controller->isOverlayVisibleForTesting());
    }

    /**
     * @brief 起录请求指向被框的那块屏
     * @details 遮罩给的选区已经是屏内局部逻辑坐标，请求里再叠一次屏原点是这一类 bug 的老样子：
     *          这里逐值比，就是为了把那次换算钉死。
     */
    TEST_F(RecordingRegionControllerFixture, RequestNamesTheTargetScreen)
    {
        QScreen *const screen = QGuiApplication::primaryScreen();
        ASSERT_NE(screen, nullptr) << "离屏平台该有一块屏";
        m_controller->pinned = screen;

        ASSERT_TRUE(m_controller->begin());
        RecordingRegionOverlay *const overlay = visibleOverlay();
        ASSERT_NE(overlay, nullptr) << "begin 为真时遮罩就该露出来";
        ASSERT_GE(overlay->width(), kDragTo.x() + 1);
        ASSERT_GE(overlay->height(), kDragTo.y() + 1);

        dragOn(*overlay, kDragFrom, kDragTo);
        const QRect expected = QRect{kDragFrom, kDragTo}.normalized();

        clickStartButton();
        ASSERT_TRUE(spinUntil([this] { return m_coordinator->isRecording(); }));

        const auto config = m_coordinator->configForTesting();
        ASSERT_TRUE(config.has_value()) << config.error().message;
        EXPECT_EQ(config->screenName, screen->name());
        EXPECT_EQ(config->region, expected) << "选区该是屏内局部坐标，不该再叠屏原点";

        m_coordinator->cancel();
        spinFor(kStopSettleMs);
    }

    /**
     * @brief 工具栏按全局坐标贴在那段选区的下边
     * @details 遮罩铺满整块屏，它给的选区是屏内局部坐标；摆放用的是屏的可用区，那是全局坐标。
     *          两块坐标混着算时，屏原点不为零的机器上工具栏会跑到屏幕外面去（这里钉的就是那一步换算）。
     */
    TEST_F(RecordingRegionControllerFixture, ToolbarHangsBelowTheSelectionInGlobalCoordinates)
    {
        QScreen *const screen = QGuiApplication::primaryScreen();
        ASSERT_NE(screen, nullptr) << "离屏平台该有一块屏";
        m_controller->pinned = screen;

        ASSERT_TRUE(m_controller->begin());
        RecordingRegionOverlay *const overlay = visibleOverlay();
        ASSERT_NE(overlay, nullptr) << "begin 为真时遮罩就该露出来";
        ASSERT_GE(overlay->width(), kDragTo.x() + 1);
        ASSERT_GE(overlay->height(), kDragTo.y() + 1);

        dragOn(*overlay, kDragFrom, kDragTo);
        RecordingToolbar *const toolbar = visibleToolbar();
        ASSERT_NE(toolbar, nullptr) << "遮罩露出来时工具栏也该露出来";

        const QRect expected = QRect{kDragFrom, kDragTo}.normalized().translated(screen->geometry().topLeft());
        const QRect frame    = toolbar->geometry();

        EXPECT_EQ(frame.top(), expected.bottom() + 1 + GyanisScribe::Gui::kToolbarGap) << "工具栏该贴在全屏坐标下这段选区的下边";
        EXPECT_TRUE(screen->availableGeometry().contains(frame)) << "工具栏该整块落在屏的可用区里";
    }

    /**
     * @brief GIF 这一档不把夹断的值写回设置
     * @details 工具栏在 GIF 下把显示值压到 24，那只是「这一档录不了 30」；用户真挑的 30 要原样存住，
     *          否则在 GIF 下点一次开始，MP4 的默认帧率就被永久压成 24。这一轮本身仍要能起得来。
     */
    TEST_F(RecordingRegionControllerFixture, GifRoundKeepsTheChosenFrameRateInSettings)
    {
        ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordDefaultFrameRate, 30).has_value());
        ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordFormat, QStringLiteral("Gif")).has_value());

        ASSERT_TRUE(m_controller->begin());
        RecordingRegionOverlay *const overlay = visibleOverlay();
        ASSERT_NE(overlay, nullptr) << "begin 为真时遮罩就该露出来";
        ASSERT_GE(overlay->width(), kDragTo.x() + 1);
        ASSERT_GE(overlay->height(), kDragTo.y() + 1);

        dragOn(*overlay, kDragFrom, kDragTo);
        clickStartButton();

        ASSERT_TRUE(spinUntil([this] { return m_coordinator->isRecording(); })) << "GIF 这一轮该照常起来：帧率由协调器压回上限，设置里仍是用户的 30";
        EXPECT_EQ(m_settings->intValue(GyanisScribe::Core::kRecordDefaultFrameRate, 0), 30);
        EXPECT_EQ(m_settings->stringValue(GyanisScribe::Core::kRecordFormat, QString{}), QStringLiteral("Gif"));

        m_coordinator->cancel();
        spinFor(kStopSettleMs);
    }

TEST_F(RecordingRegionControllerFixture, StartRecordingWithoutCaptureExclusionStillRecordsWithHiddenHud)
{
    m_platform.m_captureExclusion = false;
    ASSERT_TRUE(m_controller->begin());
    RecordingRegionOverlay *const overlay = visibleOverlay();
    ASSERT_NE(overlay, nullptr);
    dragOn(*overlay, kDragFrom, kDragTo);
    clickStartButton();

    ASSERT_TRUE(spinUntil([this] { return m_coordinator->isRecording(); }));
    EXPECT_FALSE(m_coordinator->isHudVisible());
    EXPECT_EQ(m_platform.m_exclusionCalls, 0);
    for (auto *const widget: QApplication::topLevelWidgets())
    {
        auto *const hud = qobject_cast<GyanisScribe::Gui::RecordingHud *>(widget);
        if (hud != nullptr)
            EXPECT_FALSE(hud->isVisible());
    }
    const auto config = m_coordinator->configForTesting();
    ASSERT_TRUE(config.has_value()) << config.error().message;
    const QRect selected = QRect(kDragFrom, kDragTo).normalized();
    EXPECT_EQ(config->region, selected);
    m_coordinator->cancel();
    ASSERT_TRUE(spinUntil([this] { return m_coordinator->isIdle(); }));
}

TEST_F(RecordingRegionControllerFixture, StartFullScreenRecordingWithoutCaptureExclusionAlsoStarts)
{
    m_platform.m_captureExclusion = false;
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordScope, QStringLiteral("FullScreen")).has_value());
    ASSERT_TRUE(m_controller->begin());
    ASSERT_NE(visibleOverlay(), nullptr);
    clickStartButton();

    ASSERT_TRUE(spinUntil([this] { return m_coordinator->isRecording(); }));
    EXPECT_FALSE(m_coordinator->isHudVisible());
    EXPECT_EQ(m_platform.m_exclusionCalls, 0);
    const auto config = m_coordinator->configForTesting();
    ASSERT_TRUE(config.has_value()) << config.error().message;
    EXPECT_EQ(config->mode, RecordMode::FullScreen);
    m_coordinator->cancel();
    ASSERT_TRUE(spinUntil([this] { return m_coordinator->isIdle(); }));
}

    /**
     * @brief 从没动过「录制范围」下拉的用户也进得来
     * @details 下拉的接线排在 setCurrentIndex 之后，没碰过它的人设置里根本没有这个键。
     *          缺键要按文档默认档（整屏）起，而不是当成读不出来退回旧路径——那样绝大多数
     *          用户永远看不到这一层。显式写了非法值仍按读不出来处理。
     */
    TEST_F(RecordingRegionControllerFixture, MissingScopeSettingFallsBackToTheDocumentedDefault)
    {
        ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordScope, QVariant{}).has_value());
        const QString absentMarker = QStringLiteral("__absent__");
        ASSERT_EQ(m_settings->stringValue(GyanisScribe::Core::kRecordScope, absentMarker), absentMarker) << "前提没造出来：这个键该是不存在的";

        QScreen *const screen = QGuiApplication::primaryScreen();
        ASSERT_NE(screen, nullptr) << "离屏平台该有一块屏";
        m_controller->pinned = screen;

        EXPECT_TRUE(m_controller->begin()) << "没动过录制范围下拉的用户也该进新层：缺键按文档默认档起";
        RecordingRegionOverlay *const overlay = visibleOverlay();
        ASSERT_NE(overlay, nullptr) << "begin 为真时遮罩就该露出来";
        EXPECT_EQ(overlay->mode(), RecordMode::FullScreen) << "缺键的默认档是整屏";

        RecordingToolbar *const toolbar = visibleToolbar();
        ASSERT_NE(toolbar, nullptr) << "遮罩露出来时工具栏也该露出来";
        QPushButton *const start = controlOf<QPushButton>(*toolbar, QStringLiteral("开始录制"));
        ASSERT_NE(start, nullptr) << "工具栏里没有「开始录制」这一颗";
        EXPECT_TRUE(start->isEnabled()) << "整屏档不需要选区，开始键该能点";
    }

    /**
     * @brief 工具栏换档时遮罩跟着换
     * @details 遮罩只在 begin 里收到过一次档位，之后工具栏换档若不同步，用户要么框不动
     *          （整屏档点「录屏选区」）要么所见非所得（反方向）。这里两个方向各点一次，
     *          顺带钉住开始键的灰与亮。
     */
    TEST_F(RecordingRegionControllerFixture, ToolbarModeSwitchesTheOverlay)
    {
        ASSERT_TRUE(m_controller->begin());
        RecordingRegionOverlay *const overlay = visibleOverlay();
        ASSERT_NE(overlay, nullptr) << "begin 为真时遮罩就该露出来";
        RecordingToolbar *const toolbar = visibleToolbar();
        ASSERT_NE(toolbar, nullptr) << "遮罩露出来时工具栏也该露出来";

        QToolButton *const regionButton = controlOf<QToolButton>(*toolbar, QStringLiteral("录屏选区"));
        ASSERT_NE(regionButton, nullptr) << "工具栏里没有「录屏选区」这一格";
        QToolButton *const fullScreenButton = controlOf<QToolButton>(*toolbar, QStringLiteral("录屏整屏"));
        ASSERT_NE(fullScreenButton, nullptr) << "工具栏里没有「录屏整屏」这一格";
        QPushButton *const start = controlOf<QPushButton>(*toolbar, QStringLiteral("开始录制"));
        ASSERT_NE(start, nullptr) << "工具栏里没有「开始录制」这一颗";

        EXPECT_EQ(overlay->mode(), RecordMode::Region) << "存的是选区档，遮罩该以选区档起";
        EXPECT_FALSE(start->isEnabled()) << "选区档还没框过，开始键该是灰的";

        clickOn(fullScreenButton);
        EXPECT_EQ(overlay->mode(), RecordMode::FullScreen) << "点了「录屏整屏」，遮罩不跟着切就既框不出也开不了";
        EXPECT_TRUE(start->isEnabled()) << "整屏档不需要选区，开始键该能点";

        clickOn(regionButton);
        EXPECT_EQ(overlay->mode(), RecordMode::Region) << "点回「录屏选区」，遮罩要回到认得拖拽的那一档";
        EXPECT_FALSE(start->isEnabled()) << "回到选区档又没选区，开始键该重新变灰";
    }

    /**
     * @brief 工具栏抢不到焦点，Esc 一直能取消
     * @details 遮罩是唯一处理 Esc 的那一层。工具栏一旦能被激活，用户碰一下它上面的格子，
     *          键盘就落到工具栏，Esc 从此什么也不做。这里钉住两件事：工具栏不接焦点，
     *          而且它露出来之后焦点仍在遮罩上、Esc 照样取消。
     */
    TEST_F(RecordingRegionControllerFixture, EscapeStillCancelsAfterTouchingTheToolbar)
    {
        ASSERT_TRUE(m_controller->begin());
        RecordingRegionOverlay *const overlay = visibleOverlay();
        ASSERT_NE(overlay, nullptr) << "begin 为真时遮罩就该露出来";
        RecordingToolbar *const toolbar = visibleToolbar();
        ASSERT_NE(toolbar, nullptr) << "遮罩露出来时工具栏也该露出来";

        EXPECT_TRUE(toolbar->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus)) << "工具栏会接焦点，碰一下它 Esc 就失效了";
        EXPECT_TRUE(toolbar->testAttribute(Qt::WA_ShowWithoutActivating)) << "工具栏显示时会激活自己，键盘就从遮罩上跑了";

        QSpinBox *const countdown = controlOf<QSpinBox>(*toolbar, QStringLiteral("录制倒计时"));
        ASSERT_NE(countdown, nullptr) << "工具栏里没有「录制倒计时」这一格";
        // 用户碰一下工具栏上的格子：离屏平台不模拟窗口激活，抢不到焦点这件事由上面两条 flags 钉住，
        // 这里只钉行为——碰过工具栏之后 Esc 照样收层
        QTest::mouseClick(countdown, Qt::LeftButton, Qt::NoModifier, QPoint{5, 5});
        QCoreApplication::processEvents();

        QTest::keyClick(overlay, Qt::Key_Escape);

        EXPECT_FALSE(m_controller->isOverlayVisibleForTesting()) << "工具栏露着时按 Esc 仍该收层";
        EXPECT_FALSE(m_coordinator->isRecording());
        EXPECT_TRUE(m_messages.empty());
    }
} // namespace
