#include "App/RewindCoordinator.h"

#include "Base/Logger.h"
#include "Base/Paths.h"
#include "Core/Capture/IScreenCaptureSource.h"
#include "Core/Record/IRecordingEncoder.h"
#include "Core/Record/RecorderConfig.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/Controls/Toast.h"
#include "Gui/Rewind/RewindPickerWindow.h"
#include "Platform/IPlatformIntegration.h"
#include "Plugins/Recording/FfmpegRecordingEncoder.h"

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QLabel>
#include <QMetaType>
#include <QMetaObject>
#include <QScreen>
#include <QSignalSpy>
#include <QTest>
#include <QWidget>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

Q_DECLARE_METATYPE(GyanisScribe::Base::CapturedImage)

using GyanisScribe::App::RewindCoordinator;
using GyanisScribe::Base::CapturedImage;
using GyanisScribe::Base::Error;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Base::Expected;
using GyanisScribe::Base::Paths;
using GyanisScribe::Core::IRecordingEncoder;
using GyanisScribe::Core::IScreenCaptureSource;
using GyanisScribe::Core::kRewindBufferSeconds;
using GyanisScribe::Core::kRewindEnabled;
using GyanisScribe::Core::kRewindExcludeProcesses;
using GyanisScribe::Core::kRewindFrameRate;
using GyanisScribe::Core::OutputFormat;
using GyanisScribe::Core::RecorderConfig;
using GyanisScribe::Core::RewindStatus;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Gui::ToastKind;
using GyanisScribe::Platform::ForegroundWindow;
using GyanisScribe::Platform::IPlatformIntegration;
using GyanisScribe::Platform::PlatformCapabilities;
using GyanisScribe::Platform::ScreenWindow;
using GyanisScribe::Plugins::FfmpegRecordingEncoder;

namespace
{
    CapturedImage makeFrame(const QColor &color, const QSize &size = QSize(64, 36))
    {
        CapturedImage frame;
        frame.image = QImage(size, QImage::Format_ARGB32_Premultiplied);
        frame.image.fill(color);
        frame.logicalSize      = size;
        frame.devicePixelRatio = 1.0;
        const auto *screen     = QGuiApplication::primaryScreen();
        frame.screenName       = screen != nullptr ? screen->name() : QStringLiteral("TestScreen");
        frame.logicalRegion    = screen != nullptr ? screen->geometry() : QRect(0, 0, 640, 360);
        return frame;
    }

    class FakeSource final : public IScreenCaptureSource
    {
    public:
        [[nodiscard]] Expected<CapturedImage> grabScreen(const QString &) const override
        {
            return makeFrame(Qt::white, frameSize);
        }

        [[nodiscard]] Expected<CapturedImage> tryGrabScreen(const QString &) const override
        {
            ++calls;
            if (failing)
            {
                return std::unexpected(Error{ErrorCode::ScreenUnavailable, "测试替身：抓帧失败"});
            }
            if (nullImage)
            {
                // 抓帧成功但图是空的：专供编码失败那条路
                auto frame  = makeFrame(Qt::white, frameSize);
                frame.image = QImage{};
                return frame;
            }
            if (constantFrame)
            {
                return makeFrame(Qt::white, frameSize);
            }
            return makeFrame(calls % 2 == 0 ? Qt::white : Qt::black, frameSize);
        }

        [[nodiscard]] Expected<CapturedImage> grabWindow(quintptr) const override
        {
            return makeFrame(Qt::white, frameSize);
        }

        mutable int   calls         = 0;
        mutable bool  failing       = false;
        mutable bool  nullImage     = false;
        mutable bool  constantFrame = false;
        mutable QSize frameSize{64, 36};
    };

    class FakePlatform final : public IPlatformIntegration
    {
    public:
        FakePlatform()
        {
            caps.sessionNotifications = true;
            caps.windowEnumeration    = true;
        }

        [[nodiscard]] PlatformCapabilities capabilities() const noexcept override
        {
            return caps;
        }
        [[nodiscard]] QString displayName() const override
        {
            return QStringLiteral("Fake");
        }
        [[nodiscard]] std::unique_ptr<GyanisScribe::Platform::IHotkeyBackend> createHotkeyBackend() override
        {
            return {};
        }
        [[nodiscard]] Expected<ForegroundWindow> foregroundWindow() const override
        {
            return ForegroundWindow{1, QStringLiteral("Editor")};
        }
        [[nodiscard]] Expected<bool> autostartEnabled() const override
        {
            return false;
        }
        [[nodiscard]] Expected<void> setAutostart(bool) override
        {
            return {};
        }
        [[nodiscard]] Expected<std::vector<ScreenWindow>> screenWindows() const override
        {
            return windows;
        }
        [[nodiscard]] Expected<std::vector<QRect>> elementChainAtPoint(const QPoint &, const std::vector<quintptr> &) const override
        {
            return std::vector<QRect>{};
        }

        PlatformCapabilities              caps;
        mutable std::vector<ScreenWindow> windows;
    };

    /// 假视频编码器：记下参数并把目标文件写出来
    class FakeVideoEncoder final : public IRecordingEncoder
    {
    public:
        [[nodiscard]] Expected<std::filesystem::path> encode(const RecorderConfig &config, const std::filesystem::path &frameDirectory, const int frameCount,
                                                             const qint64 recordedDurationMs, const std::filesystem::path &audioWav) override
        {
            ++calls;
            seenFrames   = frameCount;
            seenDuration = recordedDurationMs;
            seenConfig   = config;
            seenAudio    = audioWav;
            framesOnDisk = 0;
            for (const auto &entry: std::filesystem::directory_iterator(frameDirectory))
            {
                if (entry.path().extension() == L".png")
                {
                    ++framesOnDisk;
                }
            }
            output = config.outputDirectory / (config.nameTemplate.toStdWString() + L".mp4");
            std::filesystem::create_directories(output.parent_path());
            std::ofstream{output} << "fake";
            return fail ? Expected<std::filesystem::path>{std::unexpect, Error{ErrorCode::InternalError, "编码器坏了"}} : Expected<std::filesystem::path>{output};
        }

        int                   calls        = 0;
        int                   seenFrames   = 0;
        qint64                seenDuration = 0;
        int                   framesOnDisk = 0;
        bool                  fail         = false;
        RecorderConfig        seenConfig;
        std::filesystem::path seenAudio;
        std::filesystem::path output;
    };

    /// 假视频编码器：进到 encode 里就停住，等用例放行；用于在导出进行的窗口里取样
    class BlockingVideoEncoder final : public IRecordingEncoder
    {
    public:
        [[nodiscard]] Expected<std::filesystem::path> encode(const RecorderConfig &config, const std::filesystem::path &, const int, const qint64,
                                                             const std::filesystem::path &) override
        {
            entered.store(true);
            while (!release.load())
            {
                std::this_thread::sleep_for(std::chrono::milliseconds{5});
            }
            output = config.outputDirectory / (config.nameTemplate.toStdWString() + L".mp4");
            std::filesystem::create_directories(output.parent_path());
            std::ofstream{output} << "fake";
            return Expected<std::filesystem::path>{output};
        }

        std::atomic<bool>     entered{false};
        std::atomic<bool>     release{false};
        std::filesystem::path output;
    };

    /// 托盘状态信号的一帧读数
    struct StatusSignal
    {
        bool    enabled = false;
        bool    paused  = false;
        QString reason;
    };

    std::optional<StatusSignal> lastStatus(const QSignalSpy &spy)
    {
        if (spy.isEmpty())
        {
            return std::nullopt;
        }
        const auto arguments = spy.last();
        return StatusSignal{arguments.at(0).toBool(), arguments.at(1).toBool(), arguments.at(2).toString()};
    }

    QWidget *findPickerWindow()
    {
        for (auto *widget: QApplication::topLevelWidgets())
        {
            if (widget->objectName() == QStringLiteral("RewindPickerWindow"))
            {
                return widget;
            }
        }
        return nullptr;
    }

    /// 抓若干帧并等它们都进缓冲；抓帧来源每拍换一次颜色，保证每一拍都真编码出新样本
    void captureFrames(RewindCoordinator &coordinator, const int count)
    {
        for (int captured = 0; captured < count; ++captured)
        {
            coordinator.captureTickForTesting();
            QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount >= captured + 1, 3000);
            // 两拍之间隔开几毫秒：首尾时间差要非零，导出时长才有可判的基准
            QTest::qWait(10);
        }
    }

    /// 数一个目录下的条目；目录不存在算 0
    std::size_t countEntries(const std::filesystem::path &directory)
    {
        std::error_code error;
        std::size_t     entries = 0;
        for (std::filesystem::directory_iterator iterator{directory, error}, end; !error && iterator != end; iterator.increment(error))
        {
            ++entries;
        }
        return entries;
    }

    std::unique_ptr<QApplication> application;

    class RewindCoordinatorFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // 协调器会建选择器窗口，跑到离屏平台上，测试不在桌面上闪，也与并行用例互不抢前台
            qputenv("QT_QPA_PLATFORM", "offscreen");
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestRewindCoordinator";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
            QCoreApplication::setOrganizationName(QStringLiteral("Gyanis"));
            QCoreApplication::setApplicationName(QStringLiteral("GyanisScribe-Tests"));
            qRegisterMetaType<GyanisScribe::Base::CapturedImage>("GyanisScribe::Base::CapturedImage");
            // 日志只留错误级并落到临时目录：用例判的是状态与信号，控制台上一行行 info 会把结果冲散
            const auto logDirectory = std::filesystem::temp_directory_path() / "GyanisScribe-RewindCoordinator-logs";
            static_cast<void>(GyanisScribe::Base::Logger::initialize(logDirectory, GyanisScribe::Base::Severity::Error));
        }

        static void TearDownTestSuite()
        {
            GyanisScribe::Base::Logger::shutdown();
            application.reset();
        }

        void SetUp() override
        {
            const auto caseName = ::testing::UnitTest::GetInstance()->current_test_info()->name();
            m_iniFile           = std::filesystem::temp_directory_path() / std::format("GyanisScribe-RewindCoordinator-{}.ini", caseName);
            std::error_code ignored;
            std::filesystem::remove(m_iniFile, ignored);
        }

        std::filesystem::path m_iniFile;
    };
} // namespace

TEST_F(RewindCoordinatorFixture, DisabledDoesNotCapture)
{
    SettingsStore     settings(m_iniFile);
    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});

    coordinator.captureTickForTesting();
    EXPECT_EQ(source.calls, 0);
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Disabled);
}

TEST_F(RewindCoordinatorFixture, EnabledCapturesAndEncodes)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);
    coordinator.captureTickForTesting();

    QTRY_VERIFY_WITH_TIMEOUT(source.calls > 0, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount > 0, 3000);
}

TEST_F(RewindCoordinatorFixture, ExcludedWindowPausesAndResumes)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());
    ASSERT_TRUE(settings.setValue(kRewindExcludeProcesses, QStringLiteral("keepass.exe")).has_value());

    FakeSource   source;
    FakePlatform platform;
    platform.windows.push_back(ScreenWindow{1, QStringLiteral("Vault"), QStringLiteral("keepass.exe"), QRect(0, 0, 100, 100), QRect(0, 0, 100, 100)});
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    coordinator.captureTickForTesting();
    EXPECT_EQ(source.calls, 0);
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::PausedByExclusion);

    platform.windows.clear();
    // 排除暂停期间定时器不停：程序消失后无需用户操作，下一次 tick 自己恢复抓帧
    QTRY_VERIFY_WITH_TIMEOUT(source.calls > 0, 3000);
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount > 0, 3000);
}

TEST_F(RewindCoordinatorFixture, LockClearsAndUnlockRestarts)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount > 0, 3000);

    emit platform.sessionLocked();
    EXPECT_EQ(coordinator.bufferStatsForTesting().sampleCount, 0);
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::PausedByLock);

    const int callsBeforeUnlock = source.calls;
    emit      platform.sessionUnlocked();
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);
    // 解锁后定时器重新起跑，不用再按一次热键
    QTRY_VERIFY_WITH_TIMEOUT(source.calls > callsBeforeUnlock, 3000);
}

TEST_F(RewindCoordinatorFixture, ChooseFrameEmitsCapturedImage)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount > 0, 3000);

    const QSignalSpy statusSpy(&coordinator, &RewindCoordinator::bufferStatusChanged);
    QSignalSpy       chosen(&coordinator, &RewindCoordinator::frameChosen);
    const auto       id = coordinator.firstFrameIdForTesting();
    ASSERT_TRUE(id.has_value());
    const auto sampleCapturedAt = coordinator.sampleCapturedAtForTesting(*id);
    ASSERT_TRUE(sampleCapturedAt.isValid()) << "样本自己没有抓帧时刻，后面的对照没有基准";
    coordinator.chooseFrameForTesting(*id);
    QTRY_VERIFY_WITH_TIMEOUT(chosen.count() == 1, 3000);
    const auto chosenFrame = chosen.first().at(0).value<CapturedImage>();
    EXPECT_FALSE(chosenFrame.image.isNull());
    EXPECT_EQ(chosenFrame.capturedAt, sampleCapturedAt) << "选帧交回的 capturedAt 不是样本那一格：横幅会显示解码时刻而不是抓帧时刻";

    const auto captureFlow = lastStatus(statusSpy);
    ASSERT_TRUE(captureFlow.has_value());
    EXPECT_TRUE(captureFlow->enabled);
    EXPECT_TRUE(captureFlow->paused);

    // 框选/标注进行中再按热键只提示，不打开第二层流程
    QStringList messages;
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });
    coordinator.showPicker();
    ASSERT_EQ(messages.size(), 1);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("先完成当前截图或标注")));

    coordinator.handleCaptureFlowFinished();
    const auto resumed = lastStatus(statusSpy);
    ASSERT_TRUE(resumed.has_value());
    EXPECT_TRUE(resumed->enabled);
    EXPECT_FALSE(resumed->paused);

    // 不在框选流程里时重复回调不再改状态
    const int statusCount = statusSpy.count();
    coordinator.handleCaptureFlowFinished();
    EXPECT_EQ(statusSpy.count(), statusCount);
}

TEST_F(RewindCoordinatorFixture, StartWithoutSessionNotificationsStaysDisabled)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource   source;
    FakePlatform platform;
    platform.caps.sessionNotifications = false;
    QStringList       messages;
    RewindCoordinator coordinator({source, platform, settings});
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });

    coordinator.start();
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Disabled);
    coordinator.captureTickForTesting();
    EXPECT_EQ(source.calls, 0);
    ASSERT_EQ(messages.size(), 1);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("锁屏通知")));
}

TEST_F(RewindCoordinatorFixture, InvalidExclusionKeepsDisabledAndExplains)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());
    ASSERT_TRUE(settings.setValue(kRewindExcludeProcesses, QStringLiteral("C:\\Tools\\keepass.exe")).has_value());

    FakeSource        source;
    FakePlatform      platform;
    QStringList       messages;
    RewindCoordinator coordinator({source, platform, settings});
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });

    coordinator.start();
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Disabled);
    coordinator.captureTickForTesting();
    EXPECT_EQ(source.calls, 0);
    ASSERT_FALSE(messages.isEmpty());
    EXPECT_TRUE(messages.front().contains(QStringLiteral("排除名单")));
}

TEST_F(RewindCoordinatorFixture, ConsecutiveGrabFailuresPauseWithError)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    QStringList       messages;
    RewindCoordinator coordinator({source, platform, settings});
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });
    coordinator.start();
    source.failing = true;

    coordinator.captureTickForTesting();
    coordinator.captureTickForTesting();
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);
    coordinator.captureTickForTesting();
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::PausedByError);
    EXPECT_EQ(source.calls, 3);
    ASSERT_EQ(messages.size(), 1);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("抓帧失败")));

    // 暂停之后不再抓帧，直到用户重新开启
    coordinator.captureTickForTesting();
    EXPECT_EQ(source.calls, 3);
}

TEST_F(RewindCoordinatorFixture, ShowPickerExplainsDisabledAndEmptyBuffer)
{
    SettingsStore     settings(m_iniFile);
    FakeSource        source;
    FakePlatform      platform;
    QStringList       messages;
    RewindCoordinator coordinator({source, platform, settings});
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });

    coordinator.showPicker();
    ASSERT_EQ(messages.size(), 1);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("回溯截图未开启")));

    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());
    coordinator.showPicker();
    ASSERT_EQ(messages.size(), 2);
    EXPECT_TRUE(messages.back().contains(QStringLiteral("暂无画面")));
    EXPECT_EQ(findPickerWindow(), nullptr);
}

TEST_F(RewindCoordinatorFixture, PickerOpenPausesAndDismissResumes)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount > 0, 3000);

    const QSignalSpy statusSpy(&coordinator, &RewindCoordinator::bufferStatusChanged);
    coordinator.showPicker();
    // 编码在跑时选择器会等它完成（最多 300ms），所以这里等窗口真出现
    QTRY_VERIFY_WITH_TIMEOUT(findPickerWindow() != nullptr, 3000);
    const auto opened = lastStatus(statusSpy);
    ASSERT_TRUE(opened.has_value());
    EXPECT_TRUE(opened->paused);

    auto *picker = findPickerWindow();
    ASSERT_NE(picker, nullptr);
    EXPECT_TRUE(picker->isVisible());

    // 选择器开着时再按热键只是抬到最前，不重复建窗
    coordinator.showPicker();
    EXPECT_EQ(findPickerWindow(), picker);

    // 选择器开着不抓帧
    const int callsWhileOpen = source.calls;
    coordinator.captureTickForTesting();
    EXPECT_EQ(source.calls, callsWhileOpen);

    picker->close();
    QTRY_VERIFY_WITH_TIMEOUT(statusSpy.count() > 0 && !lastStatus(statusSpy)->paused, 3000);
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);
}

TEST_F(RewindCoordinatorFixture, ClearBufferKeepsBufferingAndPauseState)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount > 0, 3000);

    const QSignalSpy statusSpy(&coordinator, &RewindCoordinator::bufferStatusChanged);
    coordinator.clearBuffer();
    EXPECT_EQ(coordinator.bufferStatsForTesting().sampleCount, 0);
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);
    const auto cleared = lastStatus(statusSpy);
    ASSERT_TRUE(cleared.has_value());
    EXPECT_TRUE(cleared->enabled);
    EXPECT_FALSE(cleared->paused);

    // 开启状态下清空不改变开关：新帧继续进来
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount > 0, 3000);

    emit platform.sessionLocked();
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::PausedByLock);
    coordinator.clearBuffer();
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::PausedByLock);

    coordinator.stop();
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Disabled);
    coordinator.clearBuffer();
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Disabled);
    EXPECT_EQ(coordinator.bufferStatsForTesting().sampleCount, 0);
}

TEST_F(RewindCoordinatorFixture, SettingsDisableStopsAndInvalidReloadDoesNotStart)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    QStringList       messages;
    RewindCoordinator coordinator({source, platform, settings});
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });
    coordinator.start();
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount > 0, 3000);

    // 设置里关掉即时生效：停止抓帧、清空缓冲
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(false)).has_value());
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Disabled);
    EXPECT_EQ(coordinator.bufferStatsForTesting().sampleCount, 0);
    const int callsAfterDisable = source.calls;
    coordinator.captureTickForTesting();
    EXPECT_EQ(source.calls, callsAfterDisable);

    // 非法排除名单：给出原因，不启动
    ASSERT_TRUE(settings.setValue(kRewindExcludeProcesses, QStringLiteral("C:\\Tools\\keepass.exe")).has_value());
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Disabled);
    ASSERT_FALSE(messages.isEmpty());
    EXPECT_TRUE(messages.back().contains(QStringLiteral("排除名单")));
    coordinator.captureTickForTesting();
    EXPECT_EQ(source.calls, callsAfterDisable);
}

TEST_F(RewindCoordinatorFixture, InvalidExclusionListStopsAndClearsBuffer)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    QStringList       messages;
    RewindCoordinator coordinator({source, platform, settings});
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });
    coordinator.start();
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount > 0, 3000);

    // 名单坏掉：旧的排除配置不能继续沿用——那可能正是用户刚排除的敏感窗口
    ASSERT_TRUE(settings.setValue(kRewindExcludeProcesses, QStringLiteral("C:\\Tools\\keepass.exe")).has_value());
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Disabled);
    EXPECT_EQ(coordinator.bufferStatsForTesting().sampleCount, 0);
    ASSERT_FALSE(messages.isEmpty());
    EXPECT_TRUE(messages.back().contains(QStringLiteral("排除名单")));
    const int callsAfterInvalid = source.calls;
    coordinator.captureTickForTesting();
    EXPECT_EQ(source.calls, callsAfterInvalid) << "名单非法却仍按旧配置抓帧";

    // 名单改对并重新开开关：恢复抓帧
    ASSERT_TRUE(settings.setValue(kRewindExcludeProcesses, QString{}).has_value());
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);
    QTRY_VERIFY_WITH_TIMEOUT(source.calls > callsAfterInvalid, 3000);

    // 关开关立即停止、清空缓冲
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(false)).has_value());
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Disabled);
    EXPECT_EQ(coordinator.bufferStatsForTesting().sampleCount, 0) << "关掉之后旧画面还留在缓冲里";
    const int callsAfterDisable = source.calls;
    coordinator.captureTickForTesting();
    EXPECT_EQ(source.calls, callsAfterDisable) << "已关闭却仍抓到新帧";
}

TEST_F(RewindCoordinatorFixture, EncodeFailurePausesAndResetsPendingFrame)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    QStringList       messages;
    RewindCoordinator coordinator({source, platform, settings});
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });
    coordinator.start();
    // 抓帧成功但图是空的：编码器拒收空图，正好稳定复现编码失败
    source.nullImage = true;

    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.consecutiveEncodeFailuresForTesting() == 1, 3000);
    // 失败回接后必须丢掉在途帧，否则后面两次 tick 都提交不了新编码，也就到不了三连败
    EXPECT_FALSE(coordinator.encodePendingForTesting());
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);

    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.consecutiveEncodeFailuresForTesting() == 2, 3000);
    EXPECT_FALSE(coordinator.encodePendingForTesting());

    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.statusForTesting() == RewindStatus::PausedByError, 3000);
    EXPECT_FALSE(coordinator.encodePendingForTesting());
    EXPECT_EQ(coordinator.bufferStatsForTesting().sampleCount, 0);
    ASSERT_EQ(messages.size(), 1);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("编码失败")));

    // 错误暂停后不再抓帧，直到用户重新开启
    const int callsWhenPaused = source.calls;
    coordinator.captureTickForTesting();
    EXPECT_EQ(source.calls, callsWhenPaused);
}

TEST_F(RewindCoordinatorFixture, RunningExclusionReloadPausesAndResumes)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount > 0, 3000);

    // 名单是运行中才写进设置的：重载后下一次 tick 就要按它暂停
    ASSERT_TRUE(settings.setValue(kRewindExcludeProcesses, QStringLiteral("keepass.exe")).has_value());
    platform.windows.push_back(ScreenWindow{1, QStringLiteral("Vault"), QStringLiteral("keepass.exe"), QRect(0, 0, 100, 100), QRect(0, 0, 100, 100)});
    coordinator.captureTickForTesting();
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::PausedByExclusion);

    const int callsWhilePaused = source.calls;
    coordinator.captureTickForTesting();
    EXPECT_EQ(source.calls, callsWhilePaused);

    // 程序消失、名单也清空之后，下一次 tick 自己恢复抓帧
    platform.windows.clear();
    ASSERT_TRUE(settings.setValue(kRewindExcludeProcesses, QVariant{}).has_value());
    coordinator.captureTickForTesting();
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);
    EXPECT_GT(source.calls, callsWhilePaused);
}

TEST_F(RewindCoordinatorFixture, HeartbeatReusesEncodedBytesAndResetsEncodeFailures)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    // 画面一直不变：第二拍只该追加心跳样本
    source.constantFrame = true;
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount == 1, 3000);
    const auto afterFirst = coordinator.bufferStatsForTesting();
    ASSERT_GT(afterFirst.uniquePixelBytes, 0);

    // 中间夹一次编码失败，用来验证心跳会把失败计数清零
    source.nullImage = true;
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.consecutiveEncodeFailuresForTesting() == 1, 3000);

    source.nullImage = false;
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount == 2, 3000);
    const auto afterSecond = coordinator.bufferStatsForTesting();
    EXPECT_EQ(afterSecond.uniquePixelBytes, afterFirst.uniquePixelBytes);
    // 两次失败之间隔着一段静止画面，不该凑成连续失败
    EXPECT_EQ(coordinator.consecutiveEncodeFailuresForTesting(), 0);
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);
}

TEST_F(RewindCoordinatorFixture, PickerWaitsForEncoderThenShowsNewestFrame)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    // 大帧让第二帧的编码确实还在跑
    source.frameSize = QSize(1920, 1080);
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount == 1, 3000);

    coordinator.captureTickForTesting();
    ASSERT_TRUE(coordinator.encodePendingForTesting());

    // 编码在飞时热键要等它追加完再开（上限 300ms），这样选择器里能看到刚发生的一帧
    coordinator.showPicker();
    QTRY_VERIFY_WITH_TIMEOUT(findPickerWindow() != nullptr && findPickerWindow()->isVisible(), 3000);
    EXPECT_FALSE(coordinator.encodePendingForTesting());
    EXPECT_EQ(coordinator.bufferStatsForTesting().sampleCount, 2);
}

TEST_F(RewindCoordinatorFixture, PickerWaitTimeoutOpensWithExistingFrames)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    // 把 300ms 上限压到 0：不必真的等一次慢编码也能走到超时分支
    coordinator.setPickerWaitForTesting(0);
    coordinator.start();
    // 大帧让第二帧的编码确实还在跑
    source.frameSize = QSize(1920, 1080);
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount == 1, 3000);

    coordinator.captureTickForTesting();
    ASSERT_TRUE(coordinator.encodePendingForTesting());

    coordinator.showPicker();
    QTRY_VERIFY_WITH_TIMEOUT(findPickerWindow() != nullptr && findPickerWindow()->isVisible(), 3000);
    // 超时先开：窗口出现时那一帧还在编码，选择器用的是已有样本
    EXPECT_TRUE(coordinator.encodePendingForTesting());
    EXPECT_GE(coordinator.bufferStatsForTesting().sampleCount, 1);
}

TEST_F(RewindCoordinatorFixture, TickWhileEncodePendingIsDropped)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    // 2560×1440 的 PNG 编码耗时不短，第二拍一定落在编码还没回接的窗口里；
    // 再大的帧只会拖慢用例，更小的帧则要靠 finished 事件尚未投递这一点，不如大帧直白
    source.frameSize = QSize(2560, 1440);
    coordinator.start();
    ASSERT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);

    coordinator.captureTickForTesting();
    ASSERT_EQ(source.calls, 1);
    ASSERT_TRUE(coordinator.encodePendingForTesting());

    // 两拍之间不跑事件循环：编码的 finished 事件不可能回接，第二拍必须被在途守卫挡在抓帧之前
    coordinator.captureTickForTesting();
    EXPECT_EQ(source.calls, 1);
    EXPECT_TRUE(coordinator.encodePendingForTesting());

    // 收尾：把这一帧等进缓冲，不把在途 future 留给下一条用例
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount >= 1, 3000);
}

TEST_F(RewindCoordinatorFixture, HotkeyWhileDecodingExplainsInsteadOfRaisingHiddenPicker)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    // 大帧让解码确实要花几毫秒，热键才落在解码进行中
    source.frameSize = QSize(1920, 1080);
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount == 1, 3000);

    coordinator.showPicker();
    QTRY_VERIFY_WITH_TIMEOUT(findPickerWindow() != nullptr && findPickerWindow()->isVisible(), 3000);

    QStringList messages;
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });
    QSignalSpy chosen(&coordinator, &RewindCoordinator::frameChosen);
    const auto id = coordinator.firstFrameIdForTesting();
    ASSERT_TRUE(id.has_value());
    coordinator.chooseFrameForTesting(*id);

    // 解码期间选择器是收起的：此时热键不能去抬一个看不见的窗口
    coordinator.showPicker();
    ASSERT_EQ(messages.size(), 1);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("正在解码")));

    QTRY_VERIFY_WITH_TIMEOUT(chosen.count() == 1, 3000);
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);
}

TEST_F(RewindCoordinatorFixture, DecodeFailureReopensPickerAndExplains)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount == 1, 3000);

    const auto corruptId = coordinator.injectCorruptFrameForTesting();
    ASSERT_NE(corruptId, 0U);

    coordinator.showPicker();
    QTRY_VERIFY_WITH_TIMEOUT(findPickerWindow() != nullptr && findPickerWindow()->isVisible(), 3000);

    const QSignalSpy statusSpy(&coordinator, &RewindCoordinator::bufferStatusChanged);
    QStringList      messages;
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });
    coordinator.chooseFrameForTesting(corruptId);

    QTRY_VERIFY_WITH_TIMEOUT(messages.size() == 1, 3000);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("解码失败")));
    // 失败不能静默收起：选择器要摆回来，缓冲仍是暂停态
    auto *picker = findPickerWindow();
    ASSERT_NE(picker, nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(picker->isVisible(), 3000);
    const auto reopened = lastStatus(statusSpy);
    ASSERT_TRUE(reopened.has_value());
    EXPECT_TRUE(reopened->enabled);
    EXPECT_TRUE(reopened->paused);
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);
}

TEST_F(RewindCoordinatorFixture, TopologyChangeDropsBufferedAndInFlightFrames)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount == 1, 3000);

    // 布局变化时还有一帧在编码：它属于旧屏，必须跟着旧缓冲一起作废
    source.frameSize = QSize(1920, 1080);
    coordinator.captureTickForTesting();
    ASSERT_TRUE(coordinator.encodePendingForTesting());

    emit qGuiApp->screenAdded(QGuiApplication::primaryScreen());
    EXPECT_EQ(coordinator.bufferStatsForTesting().sampleCount, 0);
    EXPECT_FALSE(coordinator.encodePendingForTesting());
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);

    // 锁屏把定时器停掉，之后只看那一帧的结果会不会把样本带回来
    emit platform.sessionLocked();
    QTest::qWait(400);
    EXPECT_EQ(coordinator.bufferStatsForTesting().sampleCount, 0);
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::PausedByLock);
}

TEST_F(RewindCoordinatorFixture, LiveDurationAndFrameRateReload)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    EXPECT_EQ(coordinator.configForTesting().bufferSeconds, 10);
    EXPECT_EQ(coordinator.configForTesting().frameRate, 5);
    EXPECT_TRUE(coordinator.configForTesting().enabled);

    const QSignalSpy statusSpy(&coordinator, &RewindCoordinator::bufferStatusChanged);
    ASSERT_TRUE(settings.setValue(kRewindBufferSeconds, QVariant(20)).has_value());
    EXPECT_EQ(coordinator.configForTesting().bufferSeconds, 20);
    EXPECT_EQ(coordinator.configForTesting().frameRate, 5);

    ASSERT_TRUE(settings.setValue(kRewindFrameRate, QVariant(8)).has_value());
    EXPECT_EQ(coordinator.configForTesting().frameRate, 8);
    EXPECT_EQ(coordinator.configForTesting().bufferSeconds, 20);

    // 运行中重载只换容量与节拍，不该顺手暂停或重启
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::Buffering);
    const auto reloaded = lastStatus(statusSpy);
    ASSERT_TRUE(reloaded.has_value());
    EXPECT_TRUE(reloaded->enabled);
    EXPECT_FALSE(reloaded->paused);
}

TEST_F(RewindCoordinatorFixture, DismissFromErrorPauseKeepsPauseWithoutRepeatingMessage)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    QStringList       messages;
    RewindCoordinator coordinator({source, platform, settings});
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });
    coordinator.start();
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount == 1, 3000);

    // 连续抓帧失败进错误暂停，缓冲里还留着一帧，热键仍能打开选择器
    source.failing = true;
    coordinator.captureTickForTesting();
    coordinator.captureTickForTesting();
    coordinator.captureTickForTesting();
    ASSERT_EQ(coordinator.statusForTesting(), RewindStatus::PausedByError);
    ASSERT_EQ(messages.size(), 1);

    coordinator.showPicker();
    QTRY_VERIFY_WITH_TIMEOUT(findPickerWindow() != nullptr && findPickerWindow()->isVisible(), 3000);
    findPickerWindow()->close();

    // 取消选择器不该顺手解除错误暂停，也不该把同一条原因再弹一遍
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.statusForTesting() == RewindStatus::PausedByError, 3000);
    EXPECT_EQ(messages.size(), 1);
}

TEST_F(RewindCoordinatorFixture, ExportsTheMarkedRangeAsAnMp4)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());
    // 抓帧定时器放慢：本用例要的是精确的五帧，自带的抓帧节拍比真实定时器跑得快
    ASSERT_TRUE(settings.setValue(kRewindFrameRate, QVariant(2)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    auto              encoder = std::make_shared<FakeVideoEncoder>();
    RewindCoordinator coordinator({source, platform, settings, encoder});
    coordinator.start();
    captureFrames(coordinator, 5);
    const auto firstId = coordinator.firstFrameIdForTesting();
    ASSERT_TRUE(firstId.has_value());
    // 样本号连续递增：区间 [首, 首+4] 正好是五帧，晚到的定时器样本也改不了这段
    const quint64 lastId          = *firstId + 4;
    const auto    firstMonotonicMs = coordinator.sampleMonotonicMsForTesting(*firstId);
    const auto    lastMonotonicMs  = coordinator.sampleMonotonicMsForTesting(lastId);
    ASSERT_GT(lastMonotonicMs, firstMonotonicMs);

    const auto      root = std::filesystem::temp_directory_path() / "GyanisScribe-ClipExport";
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    std::filesystem::create_directories(root, ignored);
    const auto target      = root / "clip.mp4";
    const auto clipCache   = Paths::cacheDirectory() / "RewindClips";
    const auto cacheBefore = countEntries(clipCache);

    QStringList messages;
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });

    coordinator.exportClipForTesting(*firstId, lastId, target);
    EXPECT_TRUE(coordinator.isClipExportingForTesting());
    QTRY_VERIFY_WITH_TIMEOUT(!coordinator.isClipExportingForTesting(), 5000);

    EXPECT_EQ(encoder->calls, 1);
    EXPECT_EQ(encoder->seenFrames, 5);
    // 片段时长取抓帧单调时钟差，不是墙钟差：墙钟会被校时/夏令时拨动
    EXPECT_EQ(encoder->seenDuration, lastMonotonicMs - firstMonotonicMs);
    EXPECT_EQ(encoder->framesOnDisk, 5);
    EXPECT_TRUE(encoder->seenAudio.empty());
    EXPECT_EQ(encoder->seenConfig.format, OutputFormat::Mp4);
    EXPECT_TRUE(std::filesystem::exists(target));
    EXPECT_EQ(countEntries(clipCache), cacheBefore) << "导出结束后临时帧目录没删干净";
    ASSERT_EQ(messages.size(), 1);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("已导出片段"))) << messages.front().toStdString();

    std::filesystem::remove_all(root, ignored);
}

TEST_F(RewindCoordinatorFixture, RefusesAnExpiredEndpoint)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    auto              encoder = std::make_shared<FakeVideoEncoder>();
    RewindCoordinator coordinator({source, platform, settings, encoder});
    coordinator.start();
    captureFrames(coordinator, 3);
    const auto firstId = coordinator.firstFrameIdForTesting();
    ASSERT_TRUE(firstId.has_value());

    // 整段清空等于这三帧都已被淘汰：拿旧号导出只能给提示，不能拿剩下的帧硬凑
    coordinator.clearBuffer();
    const auto      target = std::filesystem::temp_directory_path() / "GyanisScribe-ClipExport-expired" / "gone.mp4";
    std::error_code ignored;
    std::filesystem::remove_all(target.parent_path(), ignored);
    QStringList messages;
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });

    coordinator.exportClipForTesting(*firstId, *firstId + 1, target);
    EXPECT_FALSE(coordinator.isClipExportingForTesting());
    EXPECT_EQ(encoder->calls, 0);
    ASSERT_EQ(messages.size(), 1);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("过期")));
    EXPECT_FALSE(std::filesystem::exists(target));
}

TEST_F(RewindCoordinatorFixture, RefusesASingleFrameRange)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    auto              encoder = std::make_shared<FakeVideoEncoder>();
    RewindCoordinator coordinator({source, platform, settings, encoder});
    coordinator.start();
    captureFrames(coordinator, 3);
    const auto firstId = coordinator.firstFrameIdForTesting();
    ASSERT_TRUE(firstId.has_value());
    const quint64 sameId = *firstId + 1;

    const auto      target = std::filesystem::temp_directory_path() / "GyanisScribe-ClipExport-single" / "single.mp4";
    std::error_code ignored;
    std::filesystem::remove_all(target.parent_path(), ignored);
    QStringList messages;
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });

    coordinator.exportClipForTesting(sameId, sameId, target);
    EXPECT_FALSE(coordinator.isClipExportingForTesting());
    EXPECT_EQ(encoder->calls, 0);
    ASSERT_EQ(messages.size(), 1);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("两帧")));
    EXPECT_FALSE(std::filesystem::exists(target));
}

TEST_F(RewindCoordinatorFixture, ClipRequestIsWiredAndPickerTracksExport)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());
    ASSERT_TRUE(settings.setValue(kRewindFrameRate, QVariant(2)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    auto              encoder = std::make_shared<BlockingVideoEncoder>();
    RewindCoordinator coordinator({source, platform, settings, encoder});
    coordinator.start();
    captureFrames(coordinator, 3);
    const auto firstId = coordinator.firstFrameIdForTesting();
    ASSERT_TRUE(firstId.has_value());

    coordinator.showPicker();
    QTRY_VERIFY_WITH_TIMEOUT(findPickerWindow() != nullptr, 3000);
    auto *picker = qobject_cast<GyanisScribe::Gui::RewindPickerWindow *>(findPickerWindow());
    ASSERT_NE(picker, nullptr);

    // 断言中途失败也要放行编码器：协调器析构会等导出线程，卡住的假编码器会把整条用例挂死
    struct EncoderRelease
    {
        std::atomic<bool> &flag;
        ~EncoderRelease()
        {
            flag.store(true);
        }
    } releaseOnExit{encoder->release};

    const auto      root = std::filesystem::temp_directory_path() / "GyanisScribe-ClipExport-wired";
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    const auto target = root / "wired.mp4";

    QStringList messages;
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });

    coordinator.exportClipForTesting(*firstId, *firstId + 2, target);
    EXPECT_TRUE(coordinator.isClipExportingForTesting());
    EXPECT_TRUE(picker->isExportingForTesting()) << "协调器开始导出后，还开着的选择器没进入导出中状态";
    QTRY_VERIFY_WITH_TIMEOUT(encoder->entered.load(), 5000);

    // 导出中再从选择器发一次请求：协调器接住了这条信号，并只回「正在导出」，不会叠出第二次导出
    ASSERT_TRUE(QMetaObject::invokeMethod(picker, "clipRequested", Qt::DirectConnection, Q_ARG(quint64, *firstId), Q_ARG(quint64, *firstId + 2)));
    ASSERT_EQ(messages.size(), 1);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("正在导出"))) << messages.front().toStdString();
    EXPECT_TRUE(coordinator.isClipExportingForTesting());

    encoder->release.store(true);
    QTRY_VERIFY_WITH_TIMEOUT(!coordinator.isClipExportingForTesting(), 5000);
    EXPECT_FALSE(picker->isExportingForTesting()) << "导出结束后选择器还停在导出中";
    ASSERT_EQ(messages.size(), 2);
    EXPECT_TRUE(messages.back().contains(QStringLiteral("已导出片段")));
    std::filesystem::remove_all(root, ignored);
}

TEST_F(RewindCoordinatorFixture, ExportOverwritesTheChosenTargetInsteadOfNumberingACopy)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());
    // 抓帧定时器放慢：本用例只取精确的五帧，自带的抓帧节拍不能插进来改掉区间
    ASSERT_TRUE(settings.setValue(kRewindFrameRate, QVariant(2)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    // 注入真编码器：探测与整步进程都交给替身，命令实参、覆盖行为与成品核对仍走生产代码
    // 导出在 QtConcurrent 的工作线程里跑，替身记下的东西由测试线程在导出结束后读，用互斥量交接
    std::mutex      runnerMutex;
    QStringList     seenArguments;
    QString         seenStep;
    int             runnerCalls = 0;
    auto            runner      = [&runnerMutex, &seenArguments, &seenStep, &runnerCalls](const QStringList &arguments, int, std::string_view stepName) -> Expected<void>
    {
        const auto output = Paths::fromDisplayText(arguments.constLast());
        std::error_code error;
        std::filesystem::create_directories(output.parent_path(), error);
        std::ofstream{output, std::ios::binary | std::ios::trunc} << "new-content";
        const std::lock_guard lock{runnerMutex};
        seenArguments = arguments;
        seenStep      = QString::fromUtf8(stepName.data(), static_cast<qsizetype>(stepName.size()));
        ++runnerCalls;
        return Expected<void>{};
    };
    auto encoder = std::make_shared<FfmpegRecordingEncoder>([](const QStringList &) { return true; }, runner);

    const auto      root = std::filesystem::temp_directory_path() / "GyanisScribe-ClipExport-overwrite";
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    std::filesystem::create_directories(root, ignored);
    const auto target = root / "clip.mp4";
    {
        std::ofstream existing{target, std::ios::binary | std::ios::trunc};
        existing << "old-content";
    }
    const auto clipCache   = Paths::cacheDirectory() / "RewindClips";
    const auto cacheBefore = countEntries(clipCache);

    RewindCoordinator coordinator({source, platform, settings, encoder});
    coordinator.start();
    captureFrames(coordinator, 5);
    const auto firstId = coordinator.firstFrameIdForTesting();
    ASSERT_TRUE(firstId.has_value());
    const quint64 lastId = *firstId + 4;

    QStringList            messages;
    std::vector<ToastKind> kinds;
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator,
                     [&messages, &kinds](const QString &message, ToastKind kind)
                     {
                         messages.append(message);
                         kinds.push_back(kind);
                     });

    coordinator.exportClipForTesting(*firstId, lastId, target);
    EXPECT_TRUE(coordinator.isClipExportingForTesting());
    QTRY_VERIFY_WITH_TIMEOUT(!coordinator.isClipExportingForTesting(), 5000);

    QStringList recordedArguments;
    QString     recordedStep;
    int         recordedCalls = 0;
    {
        const std::lock_guard lock{runnerMutex};
        recordedArguments = seenArguments;
        recordedStep      = seenStep;
        recordedCalls     = runnerCalls;
    }
    ASSERT_EQ(recordedCalls, 1) << "整段导出应该只起一次 ffmpeg";
    EXPECT_EQ(recordedStep, QStringLiteral("MP4 编码"));
    ASSERT_FALSE(recordedArguments.isEmpty());
    EXPECT_EQ(recordedArguments.constFirst(), QStringLiteral("-y")) << "成品已存在时必须让 ffmpeg 覆盖它";
    EXPECT_EQ(recordedArguments.constLast(), Paths::toDisplayText(target)) << "最后一条实参必须是用户钉死的路径";
    EXPECT_EQ(recordedArguments.constLast(), Paths::toDisplayText(Paths::fromDisplayText(recordedArguments.constLast())));

    std::ifstream written{target, std::ios::binary};
    const std::string content{std::istreambuf_iterator<char>{written}, std::istreambuf_iterator<char>{}};
    EXPECT_EQ(content, "new-content") << "用户选定的同名文件没有被覆盖";
    EXPECT_EQ(countEntries(root), 1U) << "目录里只应有用户选定的那一个成品，不能多出带编号的副本";
    EXPECT_FALSE(std::filesystem::exists(root / "clip-2.mp4"));
    EXPECT_EQ(countEntries(clipCache), cacheBefore) << "导出结束后临时帧目录没删干净";
    ASSERT_EQ(messages.size(), 1);
    EXPECT_EQ(kinds.front(), ToastKind::Success);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("已导出片段"))) << messages.front().toStdString();
    EXPECT_TRUE(messages.front().contains(Paths::toDisplayText(target))) << messages.front().toStdString();
    std::filesystem::remove_all(root, ignored);
}

TEST_F(RewindCoordinatorFixture, ExportWritesBufferedPngBytesWithoutDecodingThemAgain)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());
    ASSERT_TRUE(settings.setValue(kRewindFrameRate, QVariant(2)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    // 假视频编码器只收成品：它记录落盘的帧文件，真正的格式与内容在 encode 之前由生产代码写好
    auto              encoder = std::make_shared<FakeVideoEncoder>();
    RewindCoordinator coordinator({source, platform, settings, encoder});
    coordinator.start();
    captureFrames(coordinator, 3);
    const auto firstId = coordinator.firstFrameIdForTesting();
    ASSERT_TRUE(firstId.has_value());

    const auto      root = std::filesystem::temp_directory_path() / "GyanisScribe-ClipExport-passthrough";
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    const auto target       = root / "passthrough.mp4";
    const auto clipCache    = Paths::cacheDirectory() / "RewindClips";
    const auto cacheBefore  = countEntries(clipCache);

    QStringList messages;
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });

    coordinator.exportClipForTesting(*firstId, *firstId + 2, target);
    EXPECT_TRUE(coordinator.isClipExportingForTesting());
    QTRY_VERIFY_WITH_TIMEOUT(!coordinator.isClipExportingForTesting(), 5000);

    EXPECT_EQ(encoder->calls, 1);
    EXPECT_EQ(encoder->seenFrames, 3);
    EXPECT_EQ(encoder->framesOnDisk, 3) << "三帧都要原样落成串联目录里的 PNG，帧号从 000000 起连续";
    EXPECT_TRUE(std::filesystem::exists(encoder->output));
    EXPECT_EQ(countEntries(clipCache), cacheBefore);
    ASSERT_EQ(messages.size(), 1);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("已导出片段"))) << messages.front().toStdString();
    std::filesystem::remove_all(root, ignored);
}

TEST_F(RewindCoordinatorFixture, ExportRejectsABufferedFrameThatIsNotPngWithoutCallingTheEncoder)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());
    ASSERT_TRUE(settings.setValue(kRewindFrameRate, QVariant(2)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    auto              encoder = std::make_shared<FakeVideoEncoder>();
    RewindCoordinator coordinator({source, platform, settings, encoder});
    coordinator.start();
    captureFrames(coordinator, 3);
    const auto firstId = coordinator.firstFrameIdForTesting();
    ASSERT_TRUE(firstId.has_value());
    // 坏帧接在三帧好帧后面：导出区间里它是第 4 帧，报错要指到它而不是泛泛说导出失败
    const quint64 corruptId = coordinator.injectCorruptFrameForTesting();
    ASSERT_EQ(corruptId, *firstId + 3);

    const auto      root = std::filesystem::temp_directory_path() / "GyanisScribe-ClipExport-corrupt";
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    const auto target      = root / "corrupt.mp4";
    const auto clipCache   = Paths::cacheDirectory() / "RewindClips";
    const auto cacheBefore = countEntries(clipCache);

    QStringList            messages;
    std::vector<ToastKind> kinds;
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator,
                     [&messages, &kinds](const QString &message, ToastKind kind)
                     {
                         messages.append(message);
                         kinds.push_back(kind);
                     });

    coordinator.exportClipForTesting(*firstId, corruptId, target);
    EXPECT_TRUE(coordinator.isClipExportingForTesting());
    QTRY_VERIFY_WITH_TIMEOUT(!coordinator.isClipExportingForTesting(), 5000);

    EXPECT_EQ(encoder->calls, 0) << "帧字节不是 PNG 就不该把半截序列交给编码器";
    EXPECT_FALSE(std::filesystem::exists(target));
    EXPECT_EQ(countEntries(root), 0U);
    EXPECT_EQ(countEntries(clipCache), cacheBefore) << "失败路径也要把临时帧目录带走";
    ASSERT_EQ(messages.size(), 1);
    EXPECT_EQ(kinds.front(), ToastKind::Danger);
    EXPECT_TRUE(messages.front().contains(QStringLiteral("第 4 帧解不出来"))) << messages.front().toStdString();
    std::filesystem::remove_all(root, ignored);
}

    /// 两个导出同时进入编码器时各自拿到的帧目录（带互斥量：导出在工作线程里跑）
    class ConcurrentDirectoryEncoder final : public IRecordingEncoder
    {
    public:
        [[nodiscard]] Expected<std::filesystem::path> encode(const RecorderConfig &config, const std::filesystem::path &frameDirectory, const int, const qint64,
                                                             const std::filesystem::path &) override
        {
            {
                const std::lock_guard lock{mutex};
                directories.push_back(frameDirectory);
                ++entered;
            }
            // 两个都进来才放行（最多等一会儿）：前一个尚未退出，后一个若共用目录看到的就是同一条路径
            QDeadlineTimer deadline{3000};
            while (!deadline.hasExpired())
            {
                {
                    const std::lock_guard lock{mutex};
                    if (entered >= 2)
                    {
                        break;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds{5});
            }
            std::error_code error;
            std::filesystem::create_directories(config.outputDirectory, error);
            const auto output = config.outputDirectory / (config.nameTemplate.toStdWString() + L".mp4");
            std::ofstream{output} << "fake";
            return output;
        }

        std::mutex                         mutex;
        std::vector<std::filesystem::path> directories;
        int                                entered = 0;
    };

    /// 导出临时目录的唯一命名：两段同时导出不能落在同一个目录里（否则互删对方帧、成品串帧）
    TEST_F(RewindCoordinatorFixture, ConcurrentExportsGetDistinctTemporaryDirectories)
    {
        SettingsStore settings(m_iniFile);
        ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());
        ASSERT_TRUE(settings.setValue(kRewindFrameRate, QVariant(2)).has_value());

        FakeSource        source;
        FakePlatform      platform;
        auto              encoder = std::make_shared<ConcurrentDirectoryEncoder>();
        RewindCoordinator coordinator({source, platform, settings, encoder});
        coordinator.start();
        captureFrames(coordinator, 3);
        const auto firstId = coordinator.firstFrameIdForTesting();
        ASSERT_TRUE(firstId.has_value());
        const quint64 lastId = *firstId + 2;

        const auto      root = std::filesystem::temp_directory_path() / "GyanisScribe-ClipExport-concurrent";
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
        std::filesystem::create_directories(root, ignored);
        const auto targetA = root / "first.mp4";
        const auto targetB = root / "second.mp4";
        // 直接连敲两次测试导出入口：生产入口有「正在导出」闸，唯一目录要防的正是两次导出同时真正在写
        coordinator.exportClipForTesting(*firstId, lastId, targetA);
        coordinator.exportClipForTesting(*firstId, lastId, targetB);

        QDeadlineTimer deadline{10000};
        while (!deadline.hasExpired())
        {
            {
                const std::lock_guard lock{encoder->mutex};
                if (encoder->directories.size() >= 2)
                {
                    break;
                }
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        std::vector<std::filesystem::path> seen;
        {
            const std::lock_guard lock{encoder->mutex};
            seen = encoder->directories;
        }
        ASSERT_EQ(seen.size(), 2U) << "两次导出没有都进到编码器";
        EXPECT_NE(seen[0], seen[1]) << "同一毫秒的两段导出共用了临时帧目录";
        EXPECT_TRUE(std::filesystem::equivalent(seen[0].parent_path(), Paths::cacheDirectory() / "RewindClips")) << "临时目录应落在 RewindClips 下";
        // 结束后目录应回收干净
        QTRY_VERIFY_WITH_TIMEOUT(!std::filesystem::exists(seen[0]) && !std::filesystem::exists(seen[1]), 8000);
        std::error_code cleanupError;
        std::filesystem::remove_all(root, cleanupError);
    }

    /// 样本的 capturedAt 取抓帧那一刻的墙钟（不是编码完成时刻）；导出时长取单调时钟差（不是墙钟差）
    TEST_F(RewindCoordinatorFixture, SamplesUseGrabWallClockAndExportsUseMonotonicDuration)
    {
        class SlowExportEncoder final : public IRecordingEncoder
        {
        public:
            [[nodiscard]] Expected<std::filesystem::path> encode(const RecorderConfig &config, const std::filesystem::path &, const int, const qint64 recordedDurationMs,
                                                                 const std::filesystem::path &) override
            {
                if (!config.outputDirectory.empty())
                {
                    const std::lock_guard lock{mutex};
                    seenDuration = recordedDurationMs;
                }
                else
                {
                    // 缓冲编码：故意拖 400ms 再返回，capturedAt 若在返回时才取就会比抓帧时刻晚这么久
                    std::this_thread::sleep_for(std::chrono::milliseconds{400});
                }
                return std::filesystem::path{"slow-sentinel"};
            }

            std::mutex mutex;
            qint64     seenDuration = -1;
        };
        SettingsStore settings(m_iniFile);
        ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());
        ASSERT_TRUE(settings.setValue(kRewindFrameRate, QVariant(2)).has_value());

        FakeSource        source;
        FakePlatform      platform;
        auto              encoder = std::make_shared<SlowExportEncoder>();
        RewindCoordinator coordinator({source, platform, settings, encoder});
        coordinator.start();
        const auto beforeGrab = QDateTime::currentDateTime();
        coordinator.captureTickForTesting();
        const auto afterGrab = QDateTime::currentDateTime();
        QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount >= 1, 5000);
        const auto id       = coordinator.firstFrameIdForTesting();
        ASSERT_TRUE(id.has_value());
        const auto captured = coordinator.sampleCapturedAtForTesting(*id);
        EXPECT_TRUE(captured.isValid());
        EXPECT_GE(captured, beforeGrab) << "capturedAt 早于抓帧时刻";
        EXPECT_LE(captured, afterGrab.addMSecs(100)) << "capturedAt 是编码完成时刻（编码拖了约 400ms），不是抓帧墙钟";

        // 第二个样本的单调差 250ms、墙钟差 1 小时：导出时长必须取单调差
        const auto monotonicFirst = coordinator.sampleMonotonicMsForTesting(*id);
        const auto lateWall       = QDateTime::currentDateTime().addSecs(3600);
        const auto secondId       = coordinator.injectClipSampleForTesting(monotonicFirst + 250, lateWall);
        ASSERT_GT(secondId, *id);
        EXPECT_EQ(coordinator.sampleCapturedAtForTesting(secondId), lateWall);
        EXPECT_EQ(coordinator.sampleMonotonicMsForTesting(secondId) - monotonicFirst, 250);

        const auto      root = std::filesystem::temp_directory_path() / "GyanisScribe-ClipExport-wallclock";
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
        std::filesystem::create_directories(root, ignored);
        coordinator.exportClipForTesting(*id, secondId, root / "clip.mp4");
        QTRY_VERIFY_WITH_TIMEOUT(!coordinator.isClipExportingForTesting(), 5000);
        qint64 duration = -1;
        {
            const std::lock_guard lock{encoder->mutex};
            duration = encoder->seenDuration;
        }
        EXPECT_EQ(duration, 250) << "片段时长取了墙钟差（第二个样本的墙钟被拨快一小时）而不是单调时钟差";
        std::filesystem::remove_all(root, ignored);
    }

TEST_F(RewindCoordinatorFixture, PickerShowsWhyTheBufferWasPausedBeforeOpening)

{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());
    ASSERT_TRUE(settings.setValue(kRewindExcludeProcesses, QStringLiteral("keepass.exe")).has_value());

    FakeSource   source;
    FakePlatform platform;
    platform.windows.push_back(ScreenWindow{1, QStringLiteral("Vault"), QStringLiteral("keepass.exe"), QRect(0, 0, 100, 100), QRect(0, 0, 100, 100)});
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    coordinator.captureTickForTesting();
    ASSERT_EQ(coordinator.statusForTesting(), RewindStatus::PausedByExclusion);

    coordinator.showPicker();
    QTRY_VERIFY_WITH_TIMEOUT(findPickerWindow() != nullptr && findPickerWindow()->isVisible(), 3000);
    auto *status = findPickerWindow()->findChild<QLabel *>(QStringLiteral("rewindStatus"));
    ASSERT_NE(status, nullptr);
    EXPECT_TRUE(status->text().contains(QStringLiteral("已暂停"))) << status->text().toStdString();
    EXPECT_TRUE(status->text().contains(QStringLiteral("排除的程序在前台"))) << "打开前就暂停了，胶片条却只说已暂停：" << status->text().toStdString();

    // 收起选择器回到同一个暂停态；等排除程序离开、恢复抓帧后再打开，界面应写运行中而不是暂停
    findPickerWindow()->close();
    ASSERT_EQ(coordinator.statusForTesting(), RewindStatus::PausedByExclusion);
    platform.windows.clear();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.statusForTesting() == RewindStatus::Buffering, 3000);
    coordinator.showPicker();
    QTRY_VERIFY_WITH_TIMEOUT(findPickerWindow() != nullptr && findPickerWindow()->isVisible(), 3000);
    status = findPickerWindow()->findChild<QLabel *>(QStringLiteral("rewindStatus"));
    ASSERT_NE(status, nullptr);
    EXPECT_FALSE(status->text().contains(QStringLiteral("已暂停"))) << status->text().toStdString();
}

TEST_F(RewindCoordinatorFixture, LateDecodedFrameAfterLockIsDropped)

{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    source.frameSize = QSize(1920, 1080);
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount == 1, 3000);
    coordinator.showPicker();
    QTRY_VERIFY_WITH_TIMEOUT(findPickerWindow() != nullptr && findPickerWindow()->isVisible(), 3000);

    QSignalSpy chosen(&coordinator, &RewindCoordinator::frameChosen);
    QStringList messages;
    QObject::connect(&coordinator, &RewindCoordinator::messageForUser, &coordinator, [&messages](const QString &message, ToastKind) { messages.append(message); });
    const auto id = coordinator.firstFrameIdForTesting();
    ASSERT_TRUE(id.has_value());
    coordinator.chooseFrameForTesting(*id);
    EXPECT_TRUE(coordinator.isBusy()) << "解码进行中胶片条是收起的，忙碌读数必须仍为真";

    // 解码还没回来就锁屏：缓冲清空、状态 PausedByLock，迟到的旧帧不能把状态拉回回溯框选
    emit platform.sessionLocked();
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::PausedByLock);
    QTRY_VERIFY_WITH_TIMEOUT(!coordinator.isBusy(), 5000);
    EXPECT_EQ(chosen.count(), 0);
    EXPECT_EQ(coordinator.statusForTesting(), RewindStatus::PausedByLock);
    EXPECT_TRUE(messages.isEmpty());
    EXPECT_FALSE(coordinator.isPickerVisible());
}

TEST_F(RewindCoordinatorFixture, PickerHiddenWhileDecodingButStillBusy)

{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(kRewindEnabled, QVariant(true)).has_value());

    FakeSource        source;
    FakePlatform      platform;
    RewindCoordinator coordinator({source, platform, settings});
    coordinator.start();
    source.frameSize = QSize(1920, 1080);
    coordinator.captureTickForTesting();
    QTRY_VERIFY_WITH_TIMEOUT(coordinator.bufferStatsForTesting().sampleCount == 1, 3000);
    coordinator.showPicker();
    QTRY_VERIFY_WITH_TIMEOUT(findPickerWindow() != nullptr && findPickerWindow()->isVisible(), 3000);

    QSignalSpy chosen(&coordinator, &RewindCoordinator::frameChosen);
    const auto id = coordinator.firstFrameIdForTesting();
    ASSERT_TRUE(id.has_value());
    coordinator.chooseFrameForTesting(*id);
    EXPECT_FALSE(coordinator.isPickerVisible());
    EXPECT_TRUE(coordinator.isBusy());
    QTRY_VERIFY_WITH_TIMEOUT(chosen.count() == 1, 3000);
    EXPECT_TRUE(coordinator.isBusy()) << "进入回溯框选后仍占着桌面";
    coordinator.handleCaptureFlowFinished();
    EXPECT_FALSE(coordinator.isBusy());
}
