// 录屏协调器的两条直测：到上限自动停止时那句说明，与停止失败时危险提示的条数。
// 注入构造把真服务接上替身编码器，控制条的可见性因此可以在信号发出的那一刻直接读。
// 两处判据都落在「用户看到几条、看到时控制条还在不在」，不依赖真实抓屏与真实编码。

#include "App/RecordingCoordinator.h"

#include "Base/Paths.h"
#include "Core/Capture/IScreenCaptureSource.h"
#include "Core/Record/IRecordingEncoder.h"
#include "Core/Record/RecorderConfig.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/Controls/Toast.h"
#include "Gui/Resources/IconProvider.h"
#include "Gui/Record/RecordingHud.h"
#include "Platform/IPlatformIntegration.h"
#include "Plugins/Recording/RecordingService.h"

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QImage>
#include <QRect>
#include <QSize>
#include <QString>

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using GyanisScribe::App::RecordingCoordinator;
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
using GyanisScribe::Gui::ToastKind;
using GyanisScribe::Plugins::RecordingService;

namespace
{
    // argv 的缓冲要活过应用对象的整个生命期，所以放在文件作用域
    char  applicationArgument[]  = "TestRecordingCoordinator";
    char *applicationArguments[] = {applicationArgument, nullptr};

    std::unique_ptr<QApplication> application;

    /// 等成品或超时的上限：到上限仍不成立时用例判红，而不是挂住
    constexpr qint64 kWaitPatienceMs = 10'000;

    /// 起录后立刻停止到处理完事件的观察窗口：够一条危险提示走完全程
    constexpr qint64 kStopSettleMs = 200;

    /**
     * @brief 给一张 8×8 纯色帧的抓帧来源
     * @details 只要求会话能落帧：像素内容不参与本文件的判据。
     */
    class StubCaptureSource final : public IScreenCaptureSource
    {
    public:
        /**
         * @brief 抓一块屏
         * @param screenName 目标屏名，原样写进帧里
         * @return 8×8 的纯色帧
         */
        [[nodiscard]] Expected<CapturedImage> grabScreen(const QString &screenName) const override
        {
            return frame(screenName);
        }

        /**
         * @brief 抓一个窗口
         * @param windowHandle 不使用
         * @return 屏名固定为 screen0 的 8×8 纯色帧
         */
        [[nodiscard]] Expected<CapturedImage> grabWindow(const quintptr windowHandle) const override
        {
            static_cast<void>(windowHandle);
            return frame(QStringLiteral("screen0"));
        }

    private:
        /**
         * @brief 造一张纯色帧
         * @param screenName 来源屏名
         * @return 逻辑与物理尺寸一致的帧
         */
        [[nodiscard]] static CapturedImage frame(const QString &screenName)
        {
            QImage image{QSize{8, 8}, QImage::Format_ARGB32_Premultiplied};
            image.fill(QColor(32, 32, 32));
            return CapturedImage{image, QSize{8, 8}, 1.0, screenName};
        }
    };

    /**
     * @brief 立即返回成品的编码器
     * @details 调用次数与线程只作读数：本文件判的是界面侧提示，不判编码跑在哪条线程。
     */
    class InstantEncoder final : public IRecordingEncoder
    {
    public:
        /**
         * @brief 编一段成品
         * @param config 不使用
         * @param frameDirectory 帧目录，成品按它拼出路径
         * @param frameCount 不使用
         * @param recordedDurationMs 不使用
         * @param audioWav 不使用
         * @return 帧目录下的 product.mp4
         */
        [[nodiscard]] Expected<std::filesystem::path> encode(const RecorderConfig &config, const std::filesystem::path &frameDirectory, const int frameCount,
                                                             const qint64 recordedDurationMs, const std::filesystem::path &audioWav) override
        {
            static_cast<void>(config);
            static_cast<void>(frameCount);
            static_cast<void>(recordedDurationMs);
            static_cast<void>(audioWav);
            m_calls.fetch_add(1);
            m_thread.store(std::this_thread::get_id());
            return frameDirectory / "product.mp4";
        }

        /// 已经进来的调用次数
        [[nodiscard]] int callCount() const
        {
            return m_calls.load();
        }

        /// 最近一次编发生在哪条线程
        [[nodiscard]] std::thread::id encodeThread() const
        {
            return m_thread.load();
        }

    private:
        std::atomic<int>             m_calls{0}; ///< 调用次数
        std::atomic<std::thread::id> m_thread{}; ///< 最近一次编所在的线程
    };

    /**
     * @brief 不演任何平台能力的平台集成
     * @details 协调器只在录窗口那一档问前台窗口，本文件录的是整屏，替身一律回绝即可。
     */
    class StubPlatformIntegration final : public GyanisScribe::Platform::IPlatformIntegration
    {
    public:
        /**
         * @brief 本平台能力表
         * @return 全部为假
         */
        [[nodiscard]] GyanisScribe::Platform::PlatformCapabilities capabilities() const noexcept override
        {
            GyanisScribe::Platform::PlatformCapabilities capabilities;
            capabilities.captureExclusion = m_captureExclusion;
            return capabilities;
        }

        /**
         * @brief 平台显示名
         * @return 固定的替身名
         */
        [[nodiscard]] QString displayName() const override
        {
            return QStringLiteral("协调器替身");
        }

        /**
         * @brief 创建全局热键后端
         * @return 空，替身不演这一项
         */
        [[nodiscard]] std::unique_ptr<GyanisScribe::Platform::IHotkeyBackend> createHotkeyBackend() override
        {
            return nullptr;
        }

        /**
         * @brief 取当前前台窗口
         * @return PlatformUnsupported
         */
        [[nodiscard]] Expected<GyanisScribe::Platform::ForegroundWindow> foregroundWindow() const override
        {
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "协调器替身不演取前台窗口这一项"});
        }

        /**
         * @brief 本程序有没有登记开机启动
         * @return PlatformUnsupported
         */
        [[nodiscard]] Expected<bool> autostartEnabled() const override
        {
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "协调器替身不演开机启动这一项"});
        }

        /**
         * @brief 开/关开机启动
         * @param enabled 不使用
         * @return PlatformUnsupported
         */
        [[nodiscard]] Expected<void> setAutostart(const bool enabled) override
        {
            static_cast<void>(enabled);
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "协调器替身不演开机启动这一项"});
        }

        /**
         * @brief 桌面上看得见的顶层窗口
         * @return PlatformUnsupported
         */
        [[nodiscard]] Expected<std::vector<GyanisScribe::Platform::ScreenWindow>> screenWindows() const override
        {
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "协调器替身不演枚举窗口这一项"});
        }

        /**
         * @brief 光标处一摞界面元素
         * @param globalLogicalPoint 不使用
         * @param excludeWindowHandles 不使用
         * @return PlatformUnsupported
         */
        [[nodiscard]] Expected<std::vector<QRect>> elementChainAtPoint(const QPoint &globalLogicalPoint, const std::vector<quintptr> &excludeWindowHandles) const override
        {
            static_cast<void>(globalLogicalPoint);
            static_cast<void>(excludeWindowHandles);
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "协调器替身不演界面元素这一项"});
        }

        /// Accept capture exclusion by default: starting recording requires the platform hook to succeed.
        [[nodiscard]] Expected<void> excludeWindowFromCapture(const quintptr windowHandle) const override
        {
            m_excludedHandles.push_back(windowHandle);
            if (m_refuseExclusion)
            {
                return std::unexpected(Error{ErrorCode::PlatformUnsupported, "协调器替身拒绝捕获排除"});
            }
            return {};
        }

        mutable std::vector<quintptr> m_excludedHandles; ///< Handles passed to capture exclusion, in call order
        bool                          m_refuseExclusion = false; ///< Toggle to exercise the platform failure path
        bool                          m_captureExclusion = true; ///< Default stub supports exclusion; false simulates old Windows
    };

    /**
     * @brief 有界轮询等条件成立，其间把界面循环转起来
     * @param predicate 要等的条件
     * @return 成立返回 true；到上限仍不成立返回 false
     */
    template<typename Predicate>
    bool spinUntil(const Predicate &predicate)
    {
        QElapsedTimer wall;
        wall.start();
        while (wall.elapsed() < kWaitPatienceMs)
        {
            if (predicate())
            {
                return true;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        }
        return predicate();
    }

    /**
     * @brief 把界面循环转够一段观察窗口
     * @param milliseconds 要转的毫秒数
     */
    void spinFor(const qint64 milliseconds)
    {
        QElapsedTimer wall;
        wall.start();
        while (wall.elapsed() < milliseconds)
        {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        }
    }

    /**
     * @brief 拼一份「外部点名要录哪一块」的起录请求
     * @param mode 录制范围那一档
     * @param region 选区模式下的矩形；其余档不看它
     * @return 屏名固定为替身屏的请求
     * @details 屏名与 TestRecordingCoordinator::recordingScreenName() 同一个值：起录请求替掉的是设置里那一档范围，
     *          屏名照旧来自协调器。
     */
    RecordingStartRequest requestFor(const RecordMode mode, const QRect &region)
    {
        RecordingStartRequest request;
        request.mode       = mode;
        request.screenName = QStringLiteral("FakeScreen");
        request.region     = region;
        return request;
    }

    /**
     * @brief 把录屏屏名钉成固定值的协调器
     * @details 离屏平台给不出屏名，而录屏参数必须带屏名；覆写这一格让 makeConfig 的其余部分照常跑，
     *          用例因此不必占一张交互桌面。
     */
    class TestRecordingCoordinator final : public RecordingCoordinator
    {
    public:
        /**
         * @brief 构造：录屏服务由用例交进来
         * @param captureSource 抓帧来源，交给录屏服务
         * @param integration 平台能力
         * @param settings 录制参数来源
         * @param icons 控制条图标出口
         * @param service 录屏服务本体，所有权转给协调器
         * @param parent Qt 父对象
         */
        TestRecordingCoordinator(GyanisScribe::Core::IScreenCaptureSource &captureSource, GyanisScribe::Platform::IPlatformIntegration &integration,
                                 GyanisScribe::Core::ISettingsStore &settings, GyanisScribe::Gui::IconProvider &icons, std::unique_ptr<RecordingService> service,
                                 QObject *parent = nullptr) : RecordingCoordinator(captureSource, integration, settings, icons, std::move(service), parent)
        {
        }

    protected:
        /**
         * @brief 录哪块屏
         * @return 固定的替身屏名
         * @details 重写 RecordingCoordinator::recordingScreenName()：离屏平台没有屏名，返回固定值让参数校验通过。
         */
        [[nodiscard]] QString recordingScreenName() const override
        {
            return QStringLiteral("FakeScreen");
        }
    };

    /**
     * @brief 直测装置：设置、抓帧、编码与平台全部换成用例自己的那一份
     * @details 协调器由注入构造接上替身编码器的真服务；控制条的显示与收起因此是可观测的。
     */
    class RecordingCoordinatorFixture : public ::testing::Test
    {
    protected:
        /**
         * @brief 起应用：协调器拼配置与摆控制条各要一块屏
         * @details 离屏平台给不出屏名，拼配置那一格由 TestRecordingCoordinator 覆写的 recordingScreenName() 补上。
         */
        static void SetUpTestSuite()
        {
            qputenv("QT_QPA_PLATFORM", "offscreen");
            // 帧目录按应用名分开：并行跑别的测试进程时不共用缓存里那棵 Recording 树
            QCoreApplication::setApplicationName(QStringLiteral("TestRecordingCoordinator-%1").arg(QCoreApplication::applicationPid()));
            int argumentCount = 1;
            application       = std::make_unique<QApplication>(argumentCount, applicationArguments);
        }

        /// 收掉应用
        static void TearDownTestSuite()
        {
            application.reset();
        }

        void SetUp() override
        {
            const auto *info = ::testing::UnitTest::GetInstance()->current_test_info();
            m_root           = std::filesystem::temp_directory_path() / std::format("GyanisScribe-RecordingCoordinator.{}_{}", info->test_suite_name(), info->name());
            std::error_code ignored;
            std::filesystem::remove_all(m_root, ignored);
            std::filesystem::create_directories(m_root);

            m_settings = std::make_unique<SettingsStore>(m_root / "settings.ini");
            ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kPathRecording, GyanisScribe::Base::Paths::toDisplayText(m_root / "out")).has_value());
            ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordCountdownSeconds, 0).has_value());
            ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordMaximumDuration, 1).has_value());
            ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordDefaultFrameRate, 15).has_value());

            m_icons       = std::make_unique<IconProvider>();
            auto service  = std::make_unique<RecordingService>(m_source, m_encoder, m_platform);
            m_coordinator = std::make_unique<TestRecordingCoordinator>(m_source, m_platform, *m_settings, *m_icons, std::move(service));

            // 成品那一下顺手记下尺寸：起录请求指定了哪块区域，只有这一格能直接看到
            QObject::connect(m_coordinator.get(), &RecordingCoordinator::finished,
                             [this](const QString &, const QSize &frameSize)
                             {
                                 m_finished  = true;
                                 m_frameSize = frameSize;
                             });
        }

        void TearDown() override
        {
            // 协调器先走：它持有服务，服务析构会等手上的编码
            m_coordinator.reset();
            m_icons.reset();
            m_settings.reset();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

            std::error_code ignored;
            std::filesystem::remove_all(m_root, ignored);
            std::filesystem::remove_all(GyanisScribe::Base::Paths::cacheDirectory() / "Recording", ignored);
        }

        std::vector<QString>                      m_messages;                                     ///< 收到的全部提示正文，按发出顺序
        std::vector<QString>                      m_dangerMessages;                               ///< 收到的那几条危险提示
        int                                       m_announcements            = 0;                 ///< 「已到最长时长」那条说明的条数
        bool                                      m_hudVisibleAtAnnouncement = false;             ///< 说明发出那一刻控制条是否可见
        bool                                      m_finished                 = false;             ///< 成品信号到过没有
        bool                                      m_finishedAtAnnouncement   = false;             ///< 说明发出那一刻成品是否已经回来
        QSize                                     m_frameSize;                                    ///< 成品报出来的录屏区尺寸
        std::filesystem::path                     m_root;                                         ///< 这一格用例自己的临时目录
        StubCaptureSource                         m_source;                                       ///< 抓帧来源
        std::shared_ptr<InstantEncoder>           m_encoder = std::make_shared<InstantEncoder>(); ///< 立即返回成品的编码器
        StubPlatformIntegration                   m_platform;                                     ///< 平台集成
        std::unique_ptr<SettingsStore>            m_settings;                                     ///< 参数来源
        std::unique_ptr<IconProvider>             m_icons;                                        ///< 控制条图标出口
        std::unique_ptr<TestRecordingCoordinator> m_coordinator;                                  ///< 被测对象
    };
} // namespace

/**
 * @brief 钉住自动停止时先收控制条、再说明一句，而且只说明一次
 * @details 服务在停止成功那一刻发 autoStopStarted，不等下一次每秒节拍；这里在说明发出的那一刻读控制条，
 *          判的是用户先看到控制条收掉，再看到说明。
 */
TEST_F(RecordingCoordinatorFixture, AutoStopAnnouncesBeforeTheEncodeFinishes)
{
    QObject::connect(m_coordinator.get(), &RecordingCoordinator::messageForUser,
                     [this](const QString &message, const ToastKind)
                     {
                         m_messages.push_back(message);
                         if (message.contains(QStringLiteral("已达到最长录制时长，正在生成输出文件")))
                         {
                             ++m_announcements;
                             m_hudVisibleAtAnnouncement = m_coordinator->isHudVisible();
                             m_finishedAtAnnouncement   = m_finished;
                         }
                     });
    QObject::connect(m_coordinator.get(), &RecordingCoordinator::finished, [this](const QString &, const QSize &) { m_finished = true; });

    m_coordinator->toggle();
    ASSERT_TRUE(m_coordinator->isHudVisible()) << "起录之后控制条没有出现";

    // 上限 1 秒：等成品而不是等固定时长，机器慢一点也只多转几次事件循环
    ASSERT_TRUE(spinUntil([this] { return m_finished; })) << "十秒内没等到成品";

    EXPECT_EQ(m_announcements, 1) << "说明 " << m_announcements << " 条，应恰好 1 条";
    EXPECT_FALSE(m_finishedAtAnnouncement) << "说明在成品之后才发，自动停止的时序判据没有成立";
    EXPECT_FALSE(m_hudVisibleAtAnnouncement) << "说明发出时控制条还挂着：用户会先看到一句与画面对不上的提示";
    EXPECT_FALSE(m_coordinator->isHudVisible()) << "成品回来之后控制条还挂着";
}

/**
 * @brief 钉住停止失败只有一条危险提示
 * @details 首帧还没落下就停止，服务的 stop() 会自己发 failed；协调器若在 toggle() 的失败分支补一条，
 *          用户会同时看到两条同一件事的危险提示。
 */
TEST_F(RecordingCoordinatorFixture, StopBeforeTheFirstFrameReportsOneDangerToast)
{
    QObject::connect(m_coordinator.get(), &RecordingCoordinator::messageForUser,
                     [this](const QString &message, const ToastKind kind)
                     {
                         if (kind == ToastKind::Danger)
                         {
                             m_dangerMessages.push_back(message);
                         }
                     });

    // 两下之间不转事件循环：帧率 15 的首帧还没落，这一轮必然封不了盘
    m_coordinator->toggle();
    m_coordinator->toggle();

    spinFor(kStopSettleMs);

    ASSERT_EQ(m_dangerMessages.size(), 1U) << "危险提示 " << m_dangerMessages.size() << " 条，应恰好 1 条";
    EXPECT_NE(m_dangerMessages.front().toStdString().find("录屏中止"), std::string::npos) << m_dangerMessages.front().toStdString();
}

/**
 * @brief 钉住两路音频的开关只管这一轮，不动设备选择
 * @details 开关关掉时装配出来的配置里那一路是空串（这一轮不带），设置里存的设备键原样留着，
 *          下次打开开关还是原来那台设备。判据只读装配结果，不起录。
 */
TEST_F(RecordingCoordinatorFixture, AudioSwitchOffClearsTheDeviceOnlyForThisRound)
{
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordAudioMicrophone, QStringLiteral("麦克风甲")));
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordAudioSystemSound, QStringLiteral("扬声器乙")));
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordAudioMicrophoneEnabled, false));
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordAudioSystemSoundEnabled, false));

    const auto config = m_coordinator->configForTesting();
    ASSERT_TRUE(config.has_value()) << config.error().message;
    EXPECT_TRUE(config->microphoneDevice.isEmpty());
    EXPECT_TRUE(config->systemSoundDevice.isEmpty());
    EXPECT_EQ(m_settings->stringValue(GyanisScribe::Core::kRecordAudioMicrophone, QString()), QStringLiteral("麦克风甲"));
    EXPECT_EQ(m_settings->stringValue(GyanisScribe::Core::kRecordAudioSystemSound, QString()), QStringLiteral("扬声器乙"));
}

/**
 * @brief 钉住两路开关默认开时设备原样进配置
 * @details 设置里没写过开关键，默认就是开，装配结果必须带上两个设备。
 */
TEST_F(RecordingCoordinatorFixture, AudioDevicesPassThroughWhenBothSwitchesAreOn)
{
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordAudioMicrophone, QStringLiteral("麦克风甲")));
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordAudioSystemSound, QStringLiteral("扬声器乙")));

    const auto config = m_coordinator->configForTesting();
    ASSERT_TRUE(config.has_value()) << config.error().message;
    EXPECT_EQ(config->microphoneDevice, QStringLiteral("麦克风甲"));
    EXPECT_EQ(config->systemSoundDevice, QStringLiteral("扬声器乙"));
}

/**
 * @brief 钉住两个开关各管各的那一路
 * @details 只关麦克风、系统声音留空（没写过就是开）：麦克风那一路空，系统声音原样留着。
 *          两条既有用例把两个开关推到同一个值，任一路的清空错接到另一路上也会全绿；这一条把它分开。
 */
TEST_F(RecordingCoordinatorFixture, MicrophoneSwitchAloneLeavesSystemSoundUntouched)
{
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordAudioMicrophone, QStringLiteral("麦克风甲")));
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordAudioSystemSound, QStringLiteral("扬声器乙")));
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordAudioMicrophoneEnabled, false));

    const auto config = m_coordinator->configForTesting();
    ASSERT_TRUE(config.has_value()) << config.error().message;
    EXPECT_TRUE(config->microphoneDevice.isEmpty());
    EXPECT_EQ(config->systemSoundDevice, QStringLiteral("扬声器乙"));
}

/**
 * @brief 钉住对外那三个观察口跟这一轮的状态同步
 * @details 起录前空闲且没在录；指定了范围起录之后两个口子立刻翻面；停止再收尾之后回到空闲。
 *          覆盖层要按这两个口子决定按钮画「开始」还是「停止」，差一拍就会让第二次点击走错方向。
 */
TEST_F(RecordingCoordinatorFixture, IdleAndRecordingReflectTheRoundLifecycle)
{
    EXPECT_TRUE(m_coordinator->isIdle());
    EXPECT_FALSE(m_coordinator->isRecording());

    ASSERT_TRUE(m_coordinator->startRecording(requestFor(RecordMode::FullScreen, QRect{})));
    EXPECT_FALSE(m_coordinator->isIdle());
    EXPECT_TRUE(m_coordinator->isRecording());

    spinFor(120);            // 至少落一帧：一帧都没有时停止那一下走的是「存不下帧」的失败路，不会出成品
    m_coordinator->toggle(); // 停止并收尾
    ASSERT_TRUE(spinUntil([this] { return m_coordinator->isRecording() == false && m_finished; }));
    EXPECT_TRUE(spinUntil([this] { return m_coordinator->isIdle(); }));
}

/**
 * @brief 钉住外部给的选区块就是录下来的那一块
 * @details 替身源给的是整帧 8×8，成品报出来的尺寸必须是被裁过的那 4×4；
 *          请求里的 region 若被设置里那一档顶掉，这里会看到 8×8。
 */
TEST_F(RecordingCoordinatorFixture, StartRecordingWithARegionRecordsExactlyThatRegion)
{
    ASSERT_TRUE(m_coordinator->startRecording(requestFor(RecordMode::Region, QRect{2, 2, 4, 4})));
    ASSERT_TRUE(spinUntil([this] { return m_coordinator->isRecording(); }));
    spinFor(120); // 至少落一帧
    m_coordinator->toggle();
    ASSERT_TRUE(spinUntil([this] { return m_finished; }));
    EXPECT_EQ(m_frameSize, QSize(4, 4));
}

/**
 * @brief 钉住整屏那一档不看请求里的矩形
 * @details 覆盖层在已有选区时也可能以整屏起录，此时 region 只是顺带带着，
 *          成品必须是整帧 8×8；跟着矩形裁了就说明档位没生效。
 */
TEST_F(RecordingCoordinatorFixture, StartRecordingFullScreenIgnoresTheRegion)
{
    ASSERT_TRUE(m_coordinator->startRecording(requestFor(RecordMode::FullScreen, QRect{2, 2, 4, 4})));
    ASSERT_TRUE(spinUntil([this] { return m_coordinator->isRecording(); }));
    spinFor(120);
    m_coordinator->toggle();
    ASSERT_TRUE(spinUntil([this] { return m_finished; }));
    EXPECT_EQ(m_frameSize, QSize(8, 8)); // 替身源整帧就是 8×8
}

/**
 * @brief 钉住忙时那次起录只回错误码，不弹提示
 * @details Busy 那一档只回错误码，弹不弹、弹什么由调用方定；其余起录失败才由协调器发 Danger。
 *          这里数的是提示条数——起录时本来一条都没有，第二次若自己补了一条，条数就会变。
 */
TEST_F(RecordingCoordinatorFixture, StartRecordingWhileBusyReturnsBusyWithoutAToast)
{
    QObject::connect(m_coordinator.get(), &RecordingCoordinator::messageForUser, [this](const QString &message, const ToastKind) { m_messages.push_back(message); });

    ASSERT_TRUE(m_coordinator->startRecording(requestFor(RecordMode::FullScreen, QRect{})));
    const auto toastCount = m_messages.size();

    const auto second = m_coordinator->startRecording(requestFor(RecordMode::FullScreen, QRect{}));
    ASSERT_FALSE(second.has_value());
    EXPECT_EQ(second.error().code, ErrorCode::Busy);
    EXPECT_EQ(m_messages.size(), toastCount);

    m_coordinator->cancel();
    spinFor(kStopSettleMs);
}

/**
 * @brief 钉住「这一轮录完了、成品还在编」这段窗口不算空闲
 * @details isIdle() 里唯一带分支的那一格就是它：Done 只是这一轮录完了，回接还没收掉时再起一轮，
 *          两份成品会同时在编，旧的那次回接还会收掉新控制条。停止那一下状态立刻到 Done，
 *          而成品信号要等事件循环派发才回来——这中间就是被测的窗口。
 */
TEST_F(RecordingCoordinatorFixture, NotIdleWhileTheFinishedRoundIsStillEncoding)
{
    ASSERT_TRUE(m_coordinator->startRecording(requestFor(RecordMode::FullScreen, QRect{})));
    spinFor(120);            // 至少落一帧：一帧都没有时停止那一下走的是「存不下帧」的失败路
    m_coordinator->toggle(); // 停止：状态先到 Done，编码排进线程池

    // 一次事件循环都还没跑过：成品信号到不了，回接账上那一份仍在，正好是被测的窗口
    ASSERT_FALSE(m_finished);
    EXPECT_FALSE(m_coordinator->isRecording());
    EXPECT_FALSE(m_coordinator->isIdle());

    ASSERT_TRUE(spinUntil([this] { return m_finished; }));
    EXPECT_TRUE(spinUntil([this] { return m_coordinator->isIdle(); }));
}

/**
 * @brief 钉住 toggle() 参数装配失败时发一条 Danger，而不是只写日志
 * @details 三种手改坏配置或缺少选区历史的场景各按一次：录屏范围读不出、输出格式读不出、选区模式没有历史。
 *          每条都要恰好一条 Danger、正文带上「无法开始录屏：」与底层原因；控制条不出现，服务仍是空闲。
 */
TEST_F(RecordingCoordinatorFixture, ToggleReportsConfigFailuresAsOneDangerToastEach)
{
    QObject::connect(m_coordinator.get(), &RecordingCoordinator::messageForUser,
                     [this](const QString &message, const ToastKind kind)
                     {
                        m_messages.push_back(message);
                        if (kind == ToastKind::Danger)
                        {
                            m_dangerMessages.push_back(message);
                        }
                     });

    const auto expectOneDangerFor = [this](const QString &expectedFragment)
    {
        const auto dangerBefore = m_dangerMessages.size();
        const auto allBefore    = m_messages.size();
        m_coordinator->toggle();
        ASSERT_EQ(m_dangerMessages.size(), dangerBefore + 1U) << "应当恰好新增一条 Danger";
        EXPECT_EQ(m_messages.size(), allBefore + 1U) << "不应再补别的提示";
        EXPECT_TRUE(m_dangerMessages.back().startsWith(QStringLiteral("无法开始录屏："))) << m_dangerMessages.back().toStdString();
        EXPECT_NE(m_dangerMessages.back().toStdString().find(expectedFragment.toStdString()), std::string::npos) << m_dangerMessages.back().toStdString();
        EXPECT_FALSE(m_coordinator->isHudVisible()) << "装配失败不应摆出控制条";
        EXPECT_TRUE(m_coordinator->isIdle());
    };

    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordScope, QStringLiteral("NotAScope")));
    expectOneDangerFor(QStringLiteral("录制范围"));

    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordScope, QStringLiteral("FullScreen")));
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordFormat, QStringLiteral("NotAFormat")));
    expectOneDangerFor(QStringLiteral("输出格式"));

    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordFormat, QStringLiteral("Mp4")));
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordScope, QStringLiteral("Region")));
    expectOneDangerFor(QStringLiteral("没有可录制的选区"));
}

/**
 * @brief 钉住 startRecording() 参数装配失败时发一条 Danger，而不是静默返回错误
 * @details 请求路径不读范围设置，用坏掉的输出格式触发 makeConfig 失败；返回的仍是 InvalidArgument，
 *          同时恰好一条 Danger 带上原因，控制条不出现。
 */
TEST_F(RecordingCoordinatorFixture, StartRecordingReportsConfigFailureAsOneDangerToast)
{
    QObject::connect(m_coordinator.get(), &RecordingCoordinator::messageForUser,
                     [this](const QString &message, const ToastKind kind)
                     {
                        m_messages.push_back(message);
                        if (kind == ToastKind::Danger)
                        {
                            m_dangerMessages.push_back(message);
                        }
                     });
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordFormat, QStringLiteral("NotAFormat")));

    const auto started = m_coordinator->startRecording(requestFor(RecordMode::FullScreen, QRect{}));
    ASSERT_FALSE(started.has_value());
    EXPECT_EQ(started.error().code, ErrorCode::InvalidArgument);
    ASSERT_EQ(m_messages.size(), 1U);
    ASSERT_EQ(m_dangerMessages.size(), 1U);
    EXPECT_TRUE(m_dangerMessages.front().startsWith(QStringLiteral("无法开始录屏："))) << m_dangerMessages.front().toStdString();
    EXPECT_NE(m_dangerMessages.front().toStdString().find("输出格式"), std::string::npos) << m_dangerMessages.front().toStdString();
    EXPECT_FALSE(m_coordinator->isHudVisible());
    EXPECT_TRUE(m_coordinator->isIdle());
}

GyanisScribe::Gui::RecordingHud *findRecordingHud();

TEST_F(RecordingCoordinatorFixture, ScreenAndRegionRoundsExcludeTheHudBeforeTheFirstFrame)
{
    for (const auto &request: {requestFor(RecordMode::FullScreen, QRect{}), requestFor(RecordMode::Region, QRect{2, 2, 4, 4})})
    {
        const auto previous = m_platform.m_excludedHandles.size();
        m_finished = false;
        m_frameSize = {};
        ASSERT_TRUE(m_coordinator->startRecording(request));
        ASSERT_EQ(m_platform.m_excludedHandles.size(), previous + 1);
        auto *const hud = findRecordingHud();
        ASSERT_NE(hud, nullptr);
        EXPECT_EQ(m_platform.m_excludedHandles.back(), static_cast<quintptr>(hud->winId()));
        m_coordinator->cancel();
        ASSERT_TRUE(spinUntil([this] { return m_coordinator->isIdle(); }));
    }
}

TEST_F(RecordingCoordinatorFixture, RefusedCaptureExclusionDoesNotStartOrLeaveTheHudOpen)
{
    QObject::connect(m_coordinator.get(), &RecordingCoordinator::messageForUser,
                     [this](const QString &message, const ToastKind kind)
                     {
                         m_messages.push_back(message);
                         if (kind == ToastKind::Danger)
                         {
                             m_dangerMessages.push_back(message);
                         }
                     });
    m_platform.m_refuseExclusion = true;
    const auto started = m_coordinator->startRecording(requestFor(RecordMode::FullScreen, QRect{}));
    ASSERT_FALSE(started.has_value());
    EXPECT_EQ(started.error().code, ErrorCode::PlatformUnsupported);
    ASSERT_EQ(m_messages.size(), 1U);
    EXPECT_NE(m_dangerMessages.front().toStdString().find("协调器替身拒绝捕获排除"), std::string::npos);
    EXPECT_FALSE(m_coordinator->isHudVisible());
    EXPECT_TRUE(m_coordinator->isIdle());
    EXPECT_EQ(m_encoder->callCount(), 0);
    spinFor(kStopSettleMs);
    EXPECT_EQ(m_encoder->callCount(), 0);
}

TEST_F(RecordingCoordinatorFixture, UnsupportedCaptureExclusionRecordsWithoutShowingOrExcludingTheHud)
{
    m_platform.m_captureExclusion = false;
    for (const auto &request: {requestFor(RecordMode::FullScreen, QRect{}), requestFor(RecordMode::Region, QRect{2, 2, 4, 4})})
    {
        const auto previous = m_platform.m_excludedHandles.size();
        m_finished = false;
        m_frameSize = {};
        ASSERT_TRUE(m_coordinator->startRecording(request));
        ASSERT_TRUE(m_coordinator->isRecording());
        EXPECT_FALSE(m_coordinator->isHudVisible());
        EXPECT_EQ(findRecordingHud(), nullptr);
        EXPECT_EQ(m_platform.m_excludedHandles.size(), previous);
        spinFor(120); // 至少落一帧，确认隐藏控制条期间帧仍照常生产
        EXPECT_TRUE(m_coordinator->isRecording());
        m_coordinator->toggle();
        ASSERT_TRUE(spinUntil([this] { return m_finished; }));
        // 成品尺寸来自真实裁剪：整屏 8×8，选区为 4×4；不能拿只读设置路径的 configForTesting 当本轮请求
        EXPECT_EQ(m_frameSize, request.mode == RecordMode::Region ? QSize(4, 4) : QSize(8, 8));
        ASSERT_TRUE(spinUntil([this] { return m_coordinator->isIdle(); }));
    }
}

TEST_F(RecordingCoordinatorFixture, SupportedCaptureExclusionShowsAndExcludesTheHud)
{
    const auto previous = m_platform.m_excludedHandles.size();
    ASSERT_TRUE(m_coordinator->startRecording(requestFor(RecordMode::FullScreen, QRect{})));
    ASSERT_TRUE(m_coordinator->isHudVisible());
    ASSERT_EQ(m_platform.m_excludedHandles.size(), previous + 1);
    auto *const hud = findRecordingHud();
    ASSERT_NE(hud, nullptr);
    EXPECT_EQ(m_platform.m_excludedHandles.back(), static_cast<quintptr>(hud->winId()));
    m_coordinator->cancel();
    ASSERT_TRUE(spinUntil([this] { return m_coordinator->isIdle(); }));
}

using GyanisScribe::Gui::RecordingHud;

RecordingHud *findRecordingHud()
{
    for (auto *widget: QApplication::topLevelWidgets())
    {
        if (widget->objectName() == QStringLiteral("hudRoot") && widget->isVisible())
        {
            return qobject_cast<RecordingHud *>(widget);
        }
    }
    return nullptr;
}

TEST_F(RecordingCoordinatorFixture, TickerAfterCountdownHidesTheStaleDigit)
{
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kRecordCountdownSeconds, 3).has_value());
    ASSERT_TRUE(m_coordinator->startRecording(requestFor(RecordMode::FullScreen, QRect{})));
    auto *const hud = findRecordingHud();
    ASSERT_NE(hud, nullptr);
    ASSERT_TRUE(spinUntil([hud] { return hud->isCountdownVisible() && hud->countdownText() == QStringLiteral("1"); }));
    ASSERT_TRUE(spinUntil([this] { return m_coordinator->isRecording(); }));
    // 轮到状态条自己的每秒刷新，而不是手动调 updateHud 或等别的信号。
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < 5000 && (hud->isCountdownVisible() || hud->statusText() != GyanisScribe::Base::uiText("录制中")))
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    EXPECT_EQ(hud->statusText(), GyanisScribe::Base::uiText("录制中")) << "等不到录制态刷新，无法判定倒计时是否残留";
    EXPECT_FALSE(hud->isCountdownVisible()) << "进入录制后控制条仍显示上一秒的倒计时";
    m_coordinator->cancel();
    ASSERT_TRUE(spinUntil([this] { return m_coordinator->isIdle(); }));
}

/**
 * @brief 钉住装配通过但服务拒收时仍然只有一条 Danger
 * @details 输出目录指向一个已存在的普通文件，服务的 ensureDirectory 会拒绝；startRound 自己不再补发，
 *          由统一出口发一条，控制条也收回。
 */
TEST_F(RecordingCoordinatorFixture, ServiceStartFailureReportsOneDangerToast)
{
    QObject::connect(m_coordinator.get(), &RecordingCoordinator::messageForUser,
                     [this](const QString &message, const ToastKind kind)
                     {
                        m_messages.push_back(message);
                        if (kind == ToastKind::Danger)
                        {
                            m_dangerMessages.push_back(message);
                        }
                     });
    const auto blocked = m_root / "not-a-directory";
    {
        std::ofstream{m_root / "not-a-directory"};
    }
    ASSERT_TRUE(std::filesystem::is_regular_file(blocked));
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kPathRecording, GyanisScribe::Base::Paths::toDisplayText(blocked)));

    m_coordinator->toggle();

    ASSERT_EQ(m_messages.size(), 1U);
    ASSERT_EQ(m_dangerMessages.size(), 1U);
    EXPECT_TRUE(m_dangerMessages.front().startsWith(QStringLiteral("无法开始录屏："))) << m_dangerMessages.front().toStdString();
    EXPECT_NE(m_dangerMessages.front().toStdString().find("目录创建失败"), std::string::npos) << m_dangerMessages.front().toStdString();
    EXPECT_FALSE(m_coordinator->isHudVisible());
    EXPECT_TRUE(m_coordinator->isIdle());
}
