#include "Gui/Capture/CaptureService.h"

#include "Gui/Capture/CaptureOverlay.h"
#include "Core/Capture/IScreenCaptureSource.h"
#include "Core/Capture/RegionHistory.h"
#include "Base/Logger.h"
#include "Platform/IPlatformIntegration.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Settings/SettingsStore.h"

#include <QApplication>
#include <QColor>
#include <QDateTime>
#include <QElapsedTimer>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QScreen>
#include <QString>
#include <QThread>
#include <QVariant>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using GyanisScribe::Base::CapturedImage;
using GyanisScribe::Base::Error;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Base::Expected;
using GyanisScribe::Core::ICaptureService;
using GyanisScribe::Core::IScreenCaptureSource;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Gui::CaptureOverlay;
using GyanisScribe::Gui::CaptureService;

namespace
{
    // 一帧 200×100 的假图，逻辑 100×50、dpr 2：与 ScreenUtils 那批用例同一套取值
    CapturedImage makeFrame()
    {
        CapturedImage frame;
        frame.image = QImage(200, 100, QImage::Format_ARGB32_Premultiplied);
        frame.image.fill(QColor(255, 0, 0));
        frame.image.setDevicePixelRatio(1.0);
        frame.devicePixelRatio = 2.0;
        frame.logicalSize      = QSize(100, 50);
        frame.screenName       = QStringLiteral("FakeScreen-1");
        return frame;
    }

    /// 替身照抄生产端的入参形状：抓屏要屏幕名、抓窗口要句柄
    class FakeCaptureSource : public IScreenCaptureSource
    {
    public:
        [[nodiscard]] Expected<CapturedImage> grabScreen(const QString &screenName) const override
        {
            requestedScreens.push_back(screenName);
            // 队列非空就按帧交：滚动长截图要的是「同一块区域连着几张不同的」，
            // 队列空了退回那份固定帧，其余用例的行为一个字都不变
            if (!screenQueue.empty())
            {
                const auto next = screenQueue.front();
                screenQueue.erase(screenQueue.begin());
                return next;
            }
            return screenResult;
        }

        [[nodiscard]] Expected<CapturedImage> grabWindow(quintptr windowHandle) const override
        {
            requestedWindows.push_back(windowHandle);
            return windowResult;
        }

        /// 替身照抄生产端的入参形状：取指针要同一份屏名，落点才算在同一块屏上
        [[nodiscard]] std::optional<GyanisScribe::Core::CursorSprite> grabCursor(const QString &screenName) const override
        {
            requestedCursorScreens.push_back(screenName);
            return cursorSprite;
        }

        /// 默认说「不保证不阻塞」：既有用例因此一律走冻帧那条路，行为一个字都不变
        [[nodiscard]] bool supportsNonBlockingGrab() const noexcept override
        {
            return supportsNonBlocking;
        }

        [[nodiscard]] Expected<CapturedImage> tryGrabScreen(const QString &screenName) const override
        {
            tryGrabScreens.push_back(screenName);
            return takeQueuedTryGrab();
        }

        /// 实时取景那条入口：默认与 tryGrabScreen 同解；tryGrabError 非空时直接交失败（判失败上限用）
        [[nodiscard]] Expected<CapturedImage> tryGrabScreenNonBlocking(const QString &screenName) const override
        {
            tryGrabScreens.push_back(screenName);
            if (tryGrabError)
            {
                return std::unexpected(*tryGrabError);
            }
            return takeQueuedTryGrab();
        }

        bool                               supportsNonBlocking = false;
        mutable std::vector<QString>       tryGrabScreens;
        mutable std::vector<CapturedImage> tryQueue;
        Expected<CapturedImage>            tryGrabResult{makeFrame()};
        std::optional<Error>               tryGrabError;

    private:
        /// 队列非空按帧交，否则交固定那份；两条实时入口共用同一套「下一帧」语义
        [[nodiscard]] Expected<CapturedImage> takeQueuedTryGrab() const
        {
            if (!tryQueue.empty())
            {
                auto next = tryQueue.front();
                tryQueue.erase(tryQueue.begin());
                return next;
            }
            return tryGrabResult;
        }

    public:

        mutable std::vector<CapturedImage>              screenQueue;
        mutable std::vector<QString>                    requestedScreens;
        mutable std::vector<QString>                    requestedCursorScreens;
        mutable std::vector<quintptr>                   requestedWindows;
        Expected<CapturedImage>                         screenResult{makeFrame()};
        Expected<CapturedImage>                         windowResult{makeFrame()};
        std::optional<GyanisScribe::Core::CursorSprite> cursorSprite;
    };

    std::unique_ptr<QApplication> application;

    /// 服务现在要问平台「屏上有哪些窗口」；这几条用例不碰框选，用真的平台对象就够
    std::unique_ptr<GyanisScribe::Platform::IPlatformIntegration> platform;

    class CaptureServiceFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝，
            // 而 QCoreApplication::applicationDirPath() 这类调用是在装置函数返回之后才读它们。
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestCaptureService";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
            QCoreApplication::setOrganizationName(QStringLiteral("Gyanis"));
            QCoreApplication::setApplicationName(QStringLiteral("GyanisScribe-Tests"));
            platform = GyanisScribe::Platform::createPlatformIntegration();
        }

        static void TearDownTestSuite()
        {
            platform.reset();
            application.reset();
        }

        void SetUp() override
        {
            const auto caseName = ::testing::UnitTest::GetInstance()->current_test_info()->name();
            m_iniFile           = std::filesystem::temp_directory_path() / std::format("GyanisScribe-Capture-{}.ini", caseName);
            std::error_code ignored;
            std::filesystem::remove(m_iniFile, ignored);
        }

        /// 收集一次服务调用产出的信号
        struct Outcome
        {
            std::optional<CapturedImage> image;
            std::optional<Error>         error;
            int                          cancellations = 0;
        };

        void wire(CaptureService &service, Outcome &outcome) const
        {
            // 先断开上一轮的连接：同一条测试里会分几个块各 wire 一次，而 outcome 是块级对象。
            // 留着旧连接就是让信号往已析构的栈对象里写——ASan 在容器里报的
            // stack-use-after-scope 正是这个（第三条块的 emit 会踩前两块的 Outcome）
            QObject::disconnect(&service, &ICaptureService::captured, nullptr, nullptr);
            QObject::disconnect(&service, &ICaptureService::captureFailed, nullptr, nullptr);
            QObject::disconnect(&service, &ICaptureService::captureCancelled, nullptr, nullptr);

            // 上下文给 service：连接随它一起析构，不会留下比测试活得更久的挂接
            QObject::connect(&service, &ICaptureService::captured, &service, [&outcome](const CapturedImage &image) { outcome.image = image; });
            QObject::connect(&service, &ICaptureService::captureFailed, &service, [&outcome](const Error &error) { outcome.error = error; });
            QObject::connect(&service, &ICaptureService::captureCancelled, &service, [&outcome] { ++outcome.cancellations; });
        }

        std::filesystem::path m_iniFile;
    };
} // namespace

/**
 * @brief 钉住整屏抓取：屏幕名原样交下去，抓到的帧从 captured 信号出来
 */
TEST_F(CaptureServiceFixture, FullScreenCaptureEmitsTheFrame)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);
    Outcome           outcome;
    wire(service, outcome);

    service.captureFullScreen();

    ASSERT_TRUE(outcome.image.has_value()) << "整屏抓取没产出图像，错误：" << (outcome.error ? outcome.error->message : std::string{});
    EXPECT_EQ(outcome.image->image.width(), 200);
    EXPECT_EQ(outcome.image->screenName, QStringLiteral("FakeScreen-1"));
    ASSERT_EQ(source.requestedScreens.size(), 1U);
    EXPECT_TRUE(source.requestedScreens[0].isEmpty()) << "不填屏名时必须交空串下去，让来源自己按光标所在屏走";
}

/**
 * @brief 钉住区域抓取成功后的两件事：裁出的帧与「上次区域」记账
 */
TEST_F(CaptureServiceFixture, RegionCaptureRemembersTheRegion)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);
    Outcome           outcome;
    wire(service, outcome);

    service.captureRegion(QRect(10, 10, 40, 15), QStringLiteral("FakeScreen-1"));

    ASSERT_TRUE(outcome.image.has_value()) << "选区抓取没产出图像，错误：" << (outcome.error ? outcome.error->message : std::string{});
    EXPECT_EQ(outcome.image->image.width(), 80);
    EXPECT_EQ(outcome.image->image.height(), 30);
    EXPECT_EQ(outcome.image->logicalSize, (QSize(40, 15)));
    EXPECT_EQ(source.requestedScreens[0], QStringLiteral("FakeScreen-1")) << "指定的屏名要原样传下去";

    ASSERT_TRUE(settings.sync().has_value());
    SettingsStore reopened(m_iniFile);
    EXPECT_EQ(reopened.stringValue(GyanisScribe::Core::kCaptureLastRegion, QString()), QStringLiteral("10,10,40,15")) << "成功抓过的选区没记下，「上次区域」就永远复用不了";
    EXPECT_EQ(reopened.stringValue(GyanisScribe::Core::kCaptureLastScreen, QString()), QStringLiteral("FakeScreen-1")) << "所在屏没记下，多显示器下上次区域会回到错的那一块屏";
    EXPECT_EQ(reopened.stringValue(GyanisScribe::Core::kCaptureRegionHistory, QString()), QStringLiteral("10,10,40,15,FakeScreen-1"))
            << "选区历史没记下，框选时的 R/Shift+R 就没有可挑的";
}

/**
 * @brief 钉住就地重抓：裁好的帧带着区域交回，但不出 captured、不记选区
 * @details 刷新截图（标注窗 F5）走这条：它不是一次新截图，不该触发「截图完成」那一串反应
 *          （音效、自动保存、意图分派），也不该往最近选区里再记一遍——同一块区域记两次，
 *          R/Shift+R 的历史里就会冒出重复项。区域字段随裁剪一起写进帧：重抓的人靠它认识这块地方。
 */
TEST_F(CaptureServiceFixture, GrabRegionNowReturnsTheFrameWithoutEmittingOrRemembering)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);

    // 先用一次正常抓取把「上次区域」写成一条已知值，之后就看重抓有没有去动它
    service.captureRegion(QRect(5, 5, 20, 10), QStringLiteral("FakeScreen-1"));

    Outcome outcome;
    wire(service, outcome);
    const auto frame = service.grabRegionNow(QRect(10, 10, 40, 15), QStringLiteral("FakeScreen-1"));

    ASSERT_TRUE(frame.has_value()) << (frame ? std::string{} : frame.error().message);
    EXPECT_EQ(frame->image.width(), 80);
    EXPECT_EQ(frame->logicalSize, (QSize(40, 15)));
    EXPECT_EQ(frame->screenName, QStringLiteral("FakeScreen-1"));
    EXPECT_EQ(frame->logicalRegion, (QRect(10, 10, 40, 15))) << "重抓的帧没带上区域，下一次刷新就不知道重抓哪";
    EXPECT_FALSE(outcome.image.has_value()) << "重抓不该出 captured：那会把刷新当新截图，音效与自动保存各来一遍";

    ASSERT_TRUE(settings.sync().has_value());
    SettingsStore reopened(m_iniFile);
    EXPECT_EQ(reopened.stringValue(GyanisScribe::Core::kCaptureLastRegion, QString()), QStringLiteral("5,5,20,10")) << "重抓把最近选区顶掉了";
    EXPECT_EQ(reopened.stringValue(GyanisScribe::Core::kCaptureRegionHistory, QString()), QStringLiteral("5,5,20,10,FakeScreen-1")) << "重抓往选区历史里记了账";
}

/**
 * @brief 钉住历史按最近在前排，且「重复上次选区」取的是历史首条
 * @details 两本账（历史与单值键）由同一个写点保成同一条：这里两处各验一次，
 *          分开写就会出现「重复上次选区」与 R/Shift+R 说的不是同一块的局面。
 */
TEST_F(CaptureServiceFixture, RegionHistoryKeepsNewestFirstAndLastRegionReusesTheHead)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);

    service.captureRegion(QRect(10, 10, 40, 15), QStringLiteral("FakeScreen-1"));
    service.captureRegion(QRect(50, 5, 30, 20), QStringLiteral("FakeScreen-1"));

    ASSERT_TRUE(settings.sync().has_value());
    SettingsStore reopened(m_iniFile);
    EXPECT_EQ(reopened.stringValue(GyanisScribe::Core::kCaptureRegionHistory, QString()), QStringLiteral("50,5,30,20,FakeScreen-1;10,10,40,15,FakeScreen-1"))
            << "历史该按最近在前排，两条都在";

    Outcome outcome;
    wire(service, outcome);
    service.captureLastRegion();
    ASSERT_TRUE(outcome.image.has_value()) << "复用上次区域应当抓出一帧，错误：" << (outcome.error ? outcome.error->message : std::string{});
    EXPECT_EQ(outcome.image->logicalSize, (QSize(30, 20))) << "复用的不是最近那一条";
}

/**
 * @brief 钉住失败不顶掉记账：坏选区不能把用户上次的好选区擦掉
 */
TEST_F(CaptureServiceFixture, FailedRegionKeepsPreviouslyRememberedRegion)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureLastRegion, QVariant(QStringLiteral("1,2,3,4"))).has_value());
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureLastScreen, QVariant(QStringLiteral("FakeScreen-1"))).has_value());
    ASSERT_TRUE(settings.sync().has_value());

    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);
    Outcome           outcome;
    wire(service, outcome);

    // 逻辑 (60,10,80,20) 在 dpr 2 上 → 物理 (120,20,160,40)，超出 200 宽
    service.captureRegion(QRect(60, 10, 80, 20), QStringLiteral("FakeScreen-1"));

    ASSERT_TRUE(outcome.error.has_value()) << "越界选区必须失败，而不是裁出一张窄图";
    EXPECT_EQ(outcome.error->code, ErrorCode::ScreenUnavailable);
    EXPECT_FALSE(outcome.image.has_value()) << "失败的同时又发成功信号，控制器会拿到两条互相矛盾的收尾";

    ASSERT_TRUE(settings.sync().has_value());
    SettingsStore reopened(m_iniFile);
    EXPECT_EQ(reopened.stringValue(GyanisScribe::Core::kCaptureLastRegion, QString()), QStringLiteral("1,2,3,4")) << "一次失败的抓取把上次的好选区顶掉了";
}

/**
 * @brief 钉住「上次区域」复用的完整回路与两个拒绝面
 */
TEST_F(CaptureServiceFixture, LastRegionReusesStoredRegionOrFails)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);

    // 没记过时：拒绝并给替代做法
    {
        Outcome outcome;
        wire(service, outcome);
        service.captureLastRegion();
        ASSERT_TRUE(outcome.error.has_value()) << "没有上次区域时必须失败";
        EXPECT_EQ(outcome.error->code, ErrorCode::InvalidArgument);
        EXPECT_NE(outcome.error->message.find("框选截图"), std::string::npos) << "文案要给出下一步做什么";
    }

    // 记下过之后：按记下的选区与所在屏重抓
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureLastRegion, QVariant(QStringLiteral("10,10,40,15"))).has_value());
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureLastScreen, QVariant(QStringLiteral("FakeScreen-1"))).has_value());
    {
        Outcome outcome;
        wire(service, outcome);
        service.captureLastRegion();
        ASSERT_TRUE(outcome.image.has_value()) << "复用上次区域应当抓出一帧";
        EXPECT_EQ(outcome.image->image.width(), 80);
        EXPECT_EQ(source.requestedScreens.back(), QStringLiteral("FakeScreen-1")) << "没有回到记下的那块屏";
    }

    // 记的文本坏了：拒绝，且不猜成任意一块屏。两本账各验一次——
    // 历史键是现在的真源；升级前留下的单值键只在历史为空时才被回退读，坏文本同样不许补全
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureRegionHistory, QVariant(QStringLiteral("10,20,30"))).has_value());
    {
        Outcome outcome;
        wire(service, outcome);
        service.captureLastRegion();
        ASSERT_TRUE(outcome.error.has_value()) << "三段文本不该被补成四段";
        EXPECT_EQ(outcome.error->code, ErrorCode::InvalidArgument);
    }

    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureRegionHistory, QVariant(QString())).has_value());
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureLastRegion, QVariant(QStringLiteral("10,20,30"))).has_value());
    {
        Outcome outcome;
        wire(service, outcome);
        service.captureLastRegion();
        ASSERT_TRUE(outcome.error.has_value()) << "只剩旧键时，坏文本仍不该被补成四段";
        EXPECT_EQ(outcome.error->code, ErrorCode::InvalidArgument);
    }
}

/**
 * @brief 钉住窗口抓取：句柄原样交下去，来源的失败原因照搬给调用方
 */
TEST_F(CaptureServiceFixture, WindowCaptureForwardsHandleAndSourceFailure)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    source.windowResult = std::unexpected(Error{ErrorCode::PlatformUnsupported, "本平台抓不出窗口像素。请改用区域截图框住那个窗口"});
    CaptureService service(source, settings, *platform);
    Outcome        outcome;
    wire(service, outcome);

    service.captureWindow(0x1234);

    ASSERT_EQ(source.requestedWindows.size(), 1U);
    EXPECT_EQ(source.requestedWindows[0], static_cast<quintptr>(0x1234)) << "句柄没原样传下去，抓的就不是那个窗口";
    ASSERT_TRUE(outcome.error.has_value());
    EXPECT_EQ(outcome.error->code, ErrorCode::PlatformUnsupported);
    EXPECT_NE(outcome.error->message.find("改用区域截图"), std::string::npos) << "降级建议要跟着原因一起交回";
    EXPECT_FALSE(outcome.image.has_value());
}

/**
 * @brief 钉住失败一定进日志：所有错误必须有日志，这条要能在日志里查到
 */
TEST_F(CaptureServiceFixture, FailuresAreWrittenToLog)
{
    const auto      caseName     = std::string_view(::testing::UnitTest::GetInstance()->current_test_info()->name());
    const auto      logDirectory = std::filesystem::temp_directory_path() / std::format("GyanisScribe-Capture-{}-logs", caseName);
    std::error_code ignored;
    std::filesystem::remove_all(logDirectory, ignored);
    ASSERT_TRUE(GyanisScribe::Base::Logger::initialize(logDirectory).has_value());

    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    source.screenResult = std::unexpected(Error{ErrorCode::ScreenUnavailable, "找不到名为「FakeScreen-9」的屏幕"});
    CaptureService service(source, settings, *platform);
    Outcome        outcome;
    wire(service, outcome);

    service.captureFullScreen(QStringLiteral("FakeScreen-9"));
    ASSERT_TRUE(outcome.error.has_value());

    // 先把 logger 收掉再去读文件：sink 是带缓冲的，边写边读就把「这行到没到盘上」交给了调度
    GyanisScribe::Base::Logger::shutdown();

    std::ifstream     input(logDirectory / "GyanisScribe.log", std::ios::binary);
    const std::string logText{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    EXPECT_NE(logText.find("截图失败"), std::string::npos) << "失败只发了信号没进日志，事后无从查起";
    EXPECT_NE(logText.find("找不到名为"), std::string::npos) << "日志里没带上原因文本";
}

/**
 * @brief 造一帧可辨认的整屏图：物理 width×height、逻辑一半、dpr 由入参给
 * @details 每帧涂一种颜色，接缝与「接没接上这一段」都能从像素颜色上直接看出来
 */
[[nodiscard]] static CapturedImage makeScreenFrame(const QSize &physical, const qreal devicePixelRatio, const QColor &color,
                                                   const QString &screenName = QStringLiteral("FakeScreen-1"))
{
    CapturedImage frame;
    frame.image = QImage{physical, QImage::Format_ARGB32_Premultiplied};
    frame.image.fill(color);
    frame.image.setDevicePixelRatio(1.0);
    frame.devicePixelRatio = devicePixelRatio;
    frame.logicalSize      = QSize{static_cast<int>(physical.width() / devicePixelRatio), static_cast<int>(physical.height() / devicePixelRatio)};
    frame.screenName       = screenName;
    return frame;
}

/**
 * @brief 造一张每行颜色都不同的长页面，模拟一路往下滚的内容
 * @details 相邻行至少有一个通道差得够远，接缝只可能落在真正重合的那几行上；
 *          251 是质数，行号乘上去在 251 行以内不会有两行同色
 */
[[nodiscard]] static QImage makeScrollPage(const int physicalHeight)
{
    QImage page{QSize{200, physicalHeight}, QImage::Format_ARGB32_Premultiplied};
    for (auto row = 0; row < physicalHeight; ++row)
    {
        const QColor color{row * 17 % 251, row * 29 % 251, row * 43 % 251};
        std::fill_n(reinterpret_cast<QRgb *>(page.scanLine(row)), page.width(), color.rgba());
    }
    return page;
}

/**
 * @brief 从这张长页面上裁一帧整屏：选区不动，页面往上滚了 physicalTop 行
 * @details 页面按 200×100 的整屏交出去，选区落在帧里的哪一块由调用方的逻辑坐标定；
 *          帧里选区以外的部分不参与接缝
 */
[[nodiscard]] static CapturedImage makeScrolledFrame(const QImage &page, const int physicalTop)
{
    CapturedImage frame;
    frame.image = page.copy(0, physicalTop, 200, 100);
    frame.image.setDevicePixelRatio(1.0);
    frame.devicePixelRatio = 2.0;
    frame.logicalSize      = QSize{100, 50};
    frame.screenName       = QStringLiteral("FakeScreen-1");
    return frame;
}

/**
 * @brief 钉住滚动长截图的整条流程：起一轮、逐帧接上、收口时交出一张自洽的长图
 * @details 判据不走计时器（那是赌调度），用例自己按帧调 grabNextLongFrame。
 *          收口交出的那份形状必须与普通截图同解：物理像素、逻辑尺寸、缩放因子、屏名四样互指同一个点，
 *          下游的标注与贴图全按这一套算，错一样就是成品图与界面对不上。
 */
TEST_F(CaptureServiceFixture, LongCaptureStitchesEachGrabbedFrame)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    // 同一张页面往上滚，每帧与上一帧重合 25 行：接出来的高度是 50 + 25 + 25
    const auto page    = makeScrollPage(150);
    source.screenQueue = {
            makeScrolledFrame(page, 0),
            makeScrolledFrame(page, 25),
            makeScrolledFrame(page, 50),
    };
    CaptureService service{source, settings, *platform};

    struct Watch
    {
        std::optional<CapturedImage> image;
        std::optional<Error>         error;
        int                          cancellations = 0;
    } watch;

    QObject::connect(&service, &ICaptureService::captured, &service, [&watch](const CapturedImage &image) { watch.image = image; });
    QObject::connect(&service, &ICaptureService::captureFailed, &service, [&watch](const Error &error) { watch.error = error; });
    QObject::connect(&service, &ICaptureService::captureCancelled, &service, [&watch] { ++watch.cancellations; });
    service.captureLongRegion(QRect{0, 0, 50, 25});
    EXPECT_FALSE(watch.error.has_value()) << "起一轮就把原因交回来了";
    EXPECT_FALSE(watch.image.has_value()) << "还没收口就交了成品";

    service.grabNextLongFrame();
    service.grabNextLongFrame();
    EXPECT_FALSE(watch.image.has_value()) << "接帧途中就把半成品当成品交了";

    service.finishLongCapture();
    ASSERT_TRUE(watch.image.has_value()) << "收口没交出长图";
    EXPECT_EQ(watch.image->image.size(), QSize(100, 100)) << "长图的物理尺寸不对";
    EXPECT_EQ(watch.image->logicalSize, QSize(50, 50)) << "逻辑尺寸没跟着长高";
    EXPECT_EQ(watch.image->devicePixelRatio, 2.0) << "缩放因子丢了";
    EXPECT_EQ(watch.image->screenName, QStringLiteral("FakeScreen-1")) << "来源屏丢了";

    // 收口之后再按「完成」不该再交第二次成品：一轮只有一个结果
    const auto delivered = watch.image->image.size();
    service.finishLongCapture();
    EXPECT_EQ(watch.image->image.size(), delivered) << "一轮交出了两次成品";
}

/**
 * @brief 钉住接不上的那一帧会把原因交回来，而不是静默少接一段
 * @details 中途换屏或改缩放时宽度对不上；继续装作在接就等于把用户的页面截了一半还不吭声。
 */
TEST_F(CaptureServiceFixture, LongCaptureReportsAFrameItCannotAttach)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    source.screenQueue = {
            makeScreenFrame(QSize{200, 100}, 2.0, QColor{10, 200, 20}),
            makeScreenFrame(QSize{200, 100}, 4.0, QColor{200, 20, 20}), // 缩放变了：裁出来的宽度对不上
    };
    CaptureService service{source, settings, *platform};

    std::optional<CapturedImage> finished;
    std::optional<Error>         failure;
    QObject::connect(&service, &ICaptureService::captured, &service, [&finished](const CapturedImage &image) { finished = image; });
    QObject::connect(&service, &ICaptureService::captureFailed, &service, [&failure](const Error &error) { failure = error; });

    service.captureLongRegion(QRect{0, 0, 50, 25});
    service.grabNextLongFrame();

    EXPECT_FALSE(finished.has_value()) << "接不上却把半成品当成品交了";
    ASSERT_TRUE(failure.has_value()) << "接不上却没报出任何原因";
    EXPECT_FALSE(failure->message.empty()) << "原因要能读：用户看不出是哪一帧换了比例";

    // 收口之后计时器那一支也该停下：再调一次不产出任何新结果
    const auto reported = *failure;
    service.grabNextLongFrame();
    EXPECT_EQ(failure->message, reported.message) << "这一轮已经死了还在重复报错";
}

/**
 * @brief 钉住取消这一轮只作废结果，不动「上次选区」那笔账
 * @details 选区在起轮时就已经记下（与单张截图同一条走法），取消扔掉的是这一轮的成品图；
 *          把账也一起退回去会让「重复上次选区」莫名其妙地失效。
 */
TEST_F(CaptureServiceFixture, CancellingLongCaptureDiscardsTheImageOnly)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    // 第二帧往上滚了 8 行：与首帧重合 32 行（选区高 20 逻辑像素），这一轮确实接得上
    const auto page    = makeScrollPage(150);
    source.screenQueue = {makeScrolledFrame(page, 0), makeScrolledFrame(page, 8)};
    CaptureService service{source, settings, *platform};

    std::optional<CapturedImage> finished;
    int                          cancellations = 0;
    QObject::connect(&service, &ICaptureService::captured, &service, [&finished](const CapturedImage &image) { finished = image; });
    QObject::connect(&service, &ICaptureService::captureCancelled, &service, [&cancellations] { ++cancellations; });

    service.captureLongRegion(QRect{10, 5, 40, 20});
    service.grabNextLongFrame();
    service.cancelLongCapture();

    EXPECT_FALSE(finished.has_value()) << "取消之后还交了成品";
    EXPECT_EQ(cancellations, 1) << "取消没让这一轮可观察地收掉";
    EXPECT_EQ(settings.stringValue(GyanisScribe::Core::kCaptureLastRegion, QString()), QStringLiteral("10,5,40,20")) << "取消把选区账也退掉了";
}

/**
 * @brief 钉住「这一帧根本没抓到」也当场报出来，而不是停在那里不吭声
 * @details 屏幕被拔掉、或者那块屏的名字在这一轮之间变了，抓帧会直接失败。
 *          此时控制条还在屏上摆着，用户看得见它不涨；没有原因信号就只剩一句「没反应」。
 */
TEST_F(CaptureServiceFixture, LongCaptureReportsAGrabThatNeverHappened)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    source.screenQueue = {makeScreenFrame(QSize{200, 100}, 2.0, QColor{10, 200, 20})};
    CaptureService service{source, settings, *platform};

    std::optional<CapturedImage> finished;
    std::optional<Error>         failure;
    QObject::connect(&service, &ICaptureService::captured, &service, [&finished](const CapturedImage &image) { finished = image; });
    QObject::connect(&service, &ICaptureService::captureFailed, &service, [&failure](const Error &error) { failure = error; });

    service.captureLongRegion(QRect{0, 0, 50, 25});
    // 第二帧起抓不到屏了：替身按队列给完就退回固定那份，这里显式改成失败
    source.screenResult = std::unexpected(Error{ErrorCode::ScreenUnavailable, "找不到名为「FakeScreen-1」的屏幕"});
    service.grabNextLongFrame();

    EXPECT_FALSE(finished.has_value()) << "抓不到帧却把半成品当成品交了";
    ASSERT_TRUE(failure.has_value()) << "抓不到帧没有报出原因";
    EXPECT_NE(failure->message.find("找不到名为"), std::string::npos) << "原因要把是哪块屏丢了写出来";

    // 报错之后这一轮就该结束：再按一次不许又冒出一份结果
    const auto reported = failure->message;
    service.grabNextLongFrame();
    EXPECT_EQ(failure->message, reported) << "这一轮已经死了还在重复报错";
}

/**
 * @brief 钉住长截图每一轮只在 timeout 上留一条连接
 * @details 每轮 connect 一次而收口只 stop 不断开：第二轮起每个节拍会把同一块抓好几遍再接上去，
 *          接缝与耗时一起翻倍，而屏幕上看不出是哪一条多出来的。
 */
TEST_F(CaptureServiceFixture, SecondLongRoundKeepsOneTimerConnection)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);

    service.captureLongRegion(QRect{0, 0, 50, 25});
    service.cancelLongCapture();
    service.captureLongRegion(QRect{0, 0, 50, 25});
    EXPECT_EQ(service.longTimerConsumerCountForTesting(), 1) << "第二轮又接了一次 timeout：每 tick 会抓多次";
    service.cancelLongCapture();
}

/**
 * @brief 钉住「长截图还在接时再起一轮」被当场拒掉，而且不把手里那张一起丢掉
 * @details 第二层遮罩一铺，接了一半的那一轮既没交成品也没作废：用户取消遮罩之后会发现
 *          刚才滚的十几屏不见了。拒的那一句要给出路（先按完成或取消），并且这一轮仍然活着。
 */
TEST_F(CaptureServiceFixture, StartingAnotherCaptureWhileALongRoundRunsIsRefused)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    // 两帧是一张页面上的相邻两段：接得上，一轮在拒掉第二次框选之后仍然活着
    const auto page    = makeScrollPage(150);
    source.screenQueue = {makeScrolledFrame(page, 0), makeScrolledFrame(page, 25)};
    CaptureService service{source, settings, *platform};

    std::optional<CapturedImage> finished;
    std::optional<Error>         failure;
    QObject::connect(&service, &ICaptureService::captured, &service, [&finished](const CapturedImage &image) { finished = image; });
    QObject::connect(&service, &ICaptureService::captureFailed, &service, [&failure](const Error &error) { failure = error; });

    service.captureLongRegion(QRect{0, 0, 50, 25});
    service.grabNextLongFrame();

    service.startInteractive();
    ASSERT_TRUE(failure.has_value()) << "第二次框选没被拒，还在接的那一轮就被顶掉了";
    EXPECT_NE(failure->message.find("还在接"), std::string::npos) << "拒的时候要给出路：先按完成或取消";

    service.finishLongCapture();
    ASSERT_TRUE(finished.has_value()) << "被拒的那一次顺手把长截图的结果也丢了";
    // 第二帧与首帧重合 25 行：拒掉第二次框选之后这一轮还能收口，高度是 50 + 25
    EXPECT_EQ(finished->image.size(), QSize(100, 75)) << "被拒之后这一轮该原样活着，接出来的高度才对得上";
}

namespace
{
    /// 一枚 8×8 的实心绿指针：落点与画没画都从像素颜色上直接看得出来
    GyanisScribe::Core::CursorSprite makeGreenSprite(const QPoint &position)
    {
        GyanisScribe::Core::CursorSprite sprite;
        sprite.image = QImage(8, 8, QImage::Format_ARGB32_Premultiplied);
        sprite.image.fill(QColor(0, 255, 0));
        sprite.hotspot  = QPoint(0, 0);
        sprite.position = position;
        return sprite;
    }
} // namespace

/**
 * @brief 钉住「含指针」开关的三档：默认不画、开着才画、画完不改来源那帧
 * @details 默认档必须与开关无关地不动像素——区域截图刚松手时指针就在选区里，
 *          默认画进去会让每个人的成品都多出一只箭头。开关开着时落点按帧自己的缩放因子算：
 *          逻辑 (10,10) 在 dpr 2 的帧上是物理 (20,20)。
 */
TEST_F(CaptureServiceFixture, CursorIsDrawnOnlyWhenTheSettingIsOn)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    source.cursorSprite = makeGreenSprite(QPoint(10, 10));

    {
        CaptureService service(source, settings, *platform);
        Outcome        outcome;
        wire(service, outcome);
        service.captureFullScreen();
        ASSERT_TRUE(outcome.image.has_value());
        EXPECT_EQ(outcome.image->image.pixelColor(20, 20), QColor(255, 0, 0)) << "没打开开关就画了指针，默认档会把箭头塞进每个人的截图";
        EXPECT_TRUE(source.requestedCursorScreens.empty()) << "开关关着时连形状都不该去问，白跑一次平台调用";
    }

    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureIncludeCursor, QVariant(true)).has_value());
    {
        CaptureService service(source, settings, *platform);
        Outcome        outcome;
        wire(service, outcome);
        service.captureFullScreen();
        ASSERT_TRUE(outcome.image.has_value());
        EXPECT_EQ(outcome.image->image.pixelColor(20, 20), QColor(0, 255, 0));
        EXPECT_EQ(outcome.image->image.pixelColor(27, 27), QColor(0, 255, 0));
        EXPECT_EQ(outcome.image->image.pixelColor(28, 28), QColor(255, 0, 0)) << "绿块铺过了 8×8，形状被放大了";
        ASSERT_EQ(source.requestedCursorScreens.size(), 1U);
        EXPECT_EQ(source.requestedCursorScreens[0], QStringLiteral("FakeScreen-1")) << "落点要折回抓帧用的那块屏，屏名必须同源";
    }

    // 来源那帧不能被上一轮就地改花：替身返回的是同一个 Expected，画歪一次就会留色给后面所有用例
    {
        CaptureService service(source, settings, *platform);
        Outcome        outcome;
        wire(service, outcome);
        service.captureFullScreen();
        ASSERT_TRUE(outcome.image.has_value());
        EXPECT_EQ(outcome.image->image.pixelColor(20, 20), QColor(0, 255, 0));
    }
}

/**
 * @brief 钉住区域截图先把指针画进整帧再裁
 * @details 顺序颠倒就会拿整帧坐标去裁选区：含指针的那一小块要么丢失，要么凭空多出在选区角落。
 *
 * 两条对照一起跑——框住指针的必须有绿，没框住的必须一格绿都没有。
 */
TEST_F(CaptureServiceFixture, RegionCropKeepsCursorOnlyWhereItFalls)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureIncludeCursor, QVariant(true)).has_value());
    FakeCaptureSource source;
    source.cursorSprite = makeGreenSprite(QPoint(10, 10));

    {
        CaptureService service(source, settings, *platform);
        Outcome        outcome;
        wire(service, outcome);
        // 选区 (10,10,40,15) 在 dpr 2 上是物理 (20,20)-(100,50)：指针尖端正好落在裁出图的原点
        service.captureRegion(QRect(10, 10, 40, 15), QStringLiteral("FakeScreen-1"));
        ASSERT_TRUE(outcome.image.has_value());
        EXPECT_EQ(outcome.image->image.pixelColor(0, 0), QColor(0, 255, 0)) << "指针在选区里却没画进来，合成与裁剪的顺序错了";
    }

    {
        CaptureService service(source, settings, *platform);
        Outcome        outcome;
        wire(service, outcome);
        service.captureRegion(QRect(60, 40, 20, 10), QStringLiteral("FakeScreen-1"));
        ASSERT_TRUE(outcome.image.has_value());
        for (int y = 0; y < outcome.image->image.height(); ++y)
        {
            for (int x = 0; x < outcome.image->image.width(); ++x)
            {
                EXPECT_EQ(outcome.image->image.pixelColor(x, y), QColor(255, 0, 0)) << "选区外 (60,40) 的指针被画进了这块选区";
            }
        }
    }
}

/**
 * @brief 钉住取不到形状时照常出图，并在日志里说明这次不含指针
 * @details 指针隐藏、或平台根本不是 Windows 时，来源交回空值。这时必须安静地出一张没指针的图，
 *
 * 而不是失败——也不能按「含了」交下去让用户以为箭头在。
 */
TEST_F(CaptureServiceFixture, MissingCursorShapeStillDeliversAFrameAndSaysSo)
{
    const auto      caseName     = std::string_view(::testing::UnitTest::GetInstance()->current_test_info()->name());
    const auto      logDirectory = std::filesystem::temp_directory_path() / std::format("GyanisScribe-Capture-{}-logs", caseName);
    std::error_code ignored;
    std::filesystem::remove_all(logDirectory, ignored);
    ASSERT_TRUE(GyanisScribe::Base::Logger::initialize(logDirectory).has_value());

    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureIncludeCursor, QVariant(true)).has_value());

    FakeCaptureSource source; // cursorSprite 留空，等于本平台取不到形状
    CaptureService    service(source, settings, *platform);
    Outcome           outcome;
    wire(service, outcome);

    service.captureFullScreen();
    ASSERT_TRUE(outcome.image.has_value()) << "取不到指针形状不该把整次截图判失败";
    EXPECT_EQ(outcome.image->image.pixelColor(20, 20), QColor(255, 0, 0));

    // 先收 logger 再读文件：sink 带缓冲，边写边读就把「这行到没到盘上」交给了调度
    GyanisScribe::Base::Logger::shutdown();

    std::ifstream     input(logDirectory / "GyanisScribe.log", std::ios::binary);
    const std::string logText{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    EXPECT_NE(logText.find("取不到指针的形状"), std::string::npos) << "降级没写进日志，用户只能对着没有箭头的图猜";
}

/**
 * @brief 钉住滚动长截图的取帧一律不带指针
 * @details 长图是按帧接出来的：每一帧都画一枚指针，接完就是一串排到页底的箭头。
 *
 * 这一条把「设置开着、形状也给得出来」的前提摆足，再证明接出来的长图一格绿都没有。
 */
TEST_F(CaptureServiceFixture, LongCaptureFramesNeverCarryTheCursor)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureIncludeCursor, QVariant(true)).has_value());

    FakeCaptureSource source;
    source.cursorSprite = makeGreenSprite(QPoint(10, 10));
    source.screenQueue  = {makeFrame(), makeFrame()};

    CaptureService service(source, settings, *platform);
    Outcome        outcome;
    wire(service, outcome);

    service.captureLongRegion(QRect(0, 0, 50, 25));
    service.grabNextLongFrame();
    service.grabNextLongFrame();
    service.finishLongCapture();

    ASSERT_TRUE(outcome.image.has_value());
    EXPECT_TRUE(source.requestedCursorScreens.empty()) << "长截图去问了指针形状，接出来的长图会带一串箭头";
    for (int y = 0; y < outcome.image->image.height(); ++y)
    {
        for (int x = 0; x < outcome.image->image.width(); ++x)
        {
            EXPECT_EQ(outcome.image->image.pixelColor(x, y), QColor(255, 0, 0)) << "长图里混进了指针色";
        }
    }
}

namespace
{
    /// 替身照抄生产端的契约形状：能力位决定接线，问询记录用来核对「问了哪个点、排除了谁」
    class FakePlatformIntegration : public GyanisScribe::Platform::IPlatformIntegration
    {
    public:
        [[nodiscard]] GyanisScribe::Platform::PlatformCapabilities capabilities() const noexcept override
        {
            return capabilitiesValue;
        }

        [[nodiscard]] QString displayName() const override
        {
            return QStringLiteral("替身");
        }

        [[nodiscard]] std::unique_ptr<GyanisScribe::Platform::IHotkeyBackend> createHotkeyBackend() override
        {
            return nullptr;
        }

        [[nodiscard]] Expected<GyanisScribe::Platform::ForegroundWindow> foregroundWindow() const override
        {
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "替身不给前台窗口"});
        }

        [[nodiscard]] Expected<bool> autostartEnabled() const override
        {
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "替身不管开机启动"});
        }

        [[nodiscard]] Expected<void> setAutostart(bool enabled) override
        {
            static_cast<void>(enabled);
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "替身不管开机启动"});
        }

        [[nodiscard]] Expected<std::vector<GyanisScribe::Platform::ScreenWindow>> screenWindows() const override
        {
            // 默认仍是「没有窗口可列」：判据要验候选筛选时才往 windows 里填几张
            return windows;
        }

        [[nodiscard]] Expected<std::vector<QRect>> elementChainAtPoint(const QPoint &globalLogicalPoint, const std::vector<quintptr> &excludeWindowHandles) const override
        {
            queriedPoints.push_back(globalLogicalPoint);
            excludedHandles = excludeWindowHandles;
            return elementChain;
        }

        [[nodiscard]] Expected<std::vector<GyanisScribe::Platform::UiElementInfo>> uiElementChainAtPoint(const QPoint                &globalLogicalPoint,
                                                                                                         const std::vector<quintptr> &excludeWindowHandles) const override
        {
            elementInfoQueriedPoints.push_back(globalLogicalPoint);
            elementInfoExcludedHandles = excludeWindowHandles;
            if (elementInfoChainError)
            {
                return std::unexpected(*elementInfoChainError);
            }
            return elementInfoChain;
        }

        [[nodiscard]] Expected<void> excludeWindowFromCapture(quintptr windowHandle) const override
        {
            ++excludeCalls;
            lastExcludedWindow = windowHandle;
            if (excludeResult)
            {
                return std::unexpected(*excludeResult);
            }
            return {};
        }

        GyanisScribe::Platform::PlatformCapabilities       capabilitiesValue;
        std::vector<GyanisScribe::Platform::ScreenWindow>  windows; ///< 这一轮让平台「列」出来的窗口，默认空
        Expected<std::vector<QRect>>                       elementChain{std::vector<QRect>{}};
        std::vector<GyanisScribe::Platform::UiElementInfo> elementInfoChain;      ///< 元素模式下带描述的链，默认空
        std::optional<Error>                               elementInfoChainError; ///< 非空表示这一轮带描述的链要失败
        mutable std::vector<QPoint>                        queriedPoints;
        mutable std::vector<quintptr>                      excludedHandles;
        mutable std::vector<QPoint>                        elementInfoQueriedPoints;
        mutable std::vector<quintptr>                      elementInfoExcludedHandles;
        mutable int                                        excludeCalls       = 0;
        mutable quintptr                                   lastExcludedWindow = 0;
        std::optional<Error>                               excludeResult;
    };

    /// 找这一轮铺出来的遮罩：它是一张顶层控件，按类型认出来
    /// @details 先认可见的那一张：上一轮收掉的遮罩还在等 deleteLater，留在顶层表里但已经隐藏，
    ///          拿错它会让「把事件发给这一轮的遮罩」变成发给一个没有接线的旧窗口。
    [[nodiscard]] CaptureOverlay *findOverlay()
    {
        CaptureOverlay *hidden = nullptr;
        for (auto *widget: QApplication::topLevelWidgets())
        {
            auto *overlay = qobject_cast<CaptureOverlay *>(widget);
            if (overlay == nullptr)
            {
                continue;
            }
            if (overlay->isVisible())
            {
                return overlay;
            }
            hidden = overlay;
        }
        return hidden;
    }

    /// 转指定时长的事件循环：悬停查询落在合并窗口到点，定时器与绘制都只在这段里发生
    void pumpEventsFor(const int milliseconds)
    {
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < milliseconds)
        {
            QApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(5);
        }
    }

    /// 屏上此刻可见的遮罩张数：收掉的旧遮罩还在等 deleteLater，不能按顶层表直接数
    [[nodiscard]] int visibleOverlayCount()
    {
        int visible = 0;
        for (auto *widget: QApplication::topLevelWidgets())
        {
            if (const auto *overlay = qobject_cast<CaptureOverlay *>(widget); overlay != nullptr && overlay->isVisible())
            {
                ++visible;
            }
        }
        return visible;
    }

    /// 起一轮元素拾取并找回这一轮铺出来的遮罩
    [[nodiscard]] CaptureOverlay *startElementPickAndFindOverlay(CaptureService &service)
    {
        service.startElementPick();
        return findOverlay();
    }

    /// 往遮罩上报一次悬停移动：局部点给绘制，全局点给服务问平台
    void moveOver(CaptureOverlay &overlay, const QPoint &localPoint)
    {
        const auto  globalPoint = overlay.geometry().topLeft() + localPoint;
        QMouseEvent move{QEvent::MouseMove, QPointF{localPoint}, QPointF{globalPoint}, Qt::NoButton, Qt::NoButton, Qt::KeyboardModifiers{}};
        QApplication::sendEvent(&overlay, &move);
    }

    /// 在遮罩上拖一块：只按下再拖，不松手——松手就确认选区并把遮罩收掉，判不了「回退后仍可框选」
    void dragOn(CaptureOverlay &overlay, const QPoint &from, const QPoint &to)
    {
        const auto  global = overlay.geometry().topLeft();
        QMouseEvent press{QEvent::MouseButtonPress, QPointF{from}, QPointF{global + from}, Qt::LeftButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
        QApplication::sendEvent(&overlay, &press);
        QMouseEvent move{QEvent::MouseMove, QPointF{to}, QPointF{global + to}, Qt::NoButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
        QApplication::sendEvent(&overlay, &move);
    }

    /// 造一帧与 makeFrame() 同形状的图，只把颜色换掉：实时帧换没换底图从像素颜色上直接看得出来
    CapturedImage makeFrameWith(const QColor &color)
    {
        auto frame = makeFrame();
        frame.image.fill(color);
        return frame;
    }

    /// 在遮罩上拖一块并松手确认：走 regionSelected 那条真实交付链
    void dragAndConfirm(CaptureOverlay &overlay, const QPoint &from, const QPoint &to)
    {
        const auto  global = overlay.geometry().topLeft();
        QMouseEvent press{QEvent::MouseButtonPress, QPointF{from}, QPointF{global + from}, Qt::LeftButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
        QApplication::sendEvent(&overlay, &press);
        QMouseEvent move{QEvent::MouseMove, QPointF{to}, QPointF{global + to}, Qt::NoButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
        QApplication::sendEvent(&overlay, &move);
        QMouseEvent release{QEvent::MouseButtonRelease, QPointF{to}, QPointF{global + to}, Qt::LeftButton, Qt::NoButton, Qt::KeyboardModifiers{}};
        QApplication::sendEvent(&overlay, &release);
    }

    /// 走一遍交互框选并确认选区：用例只关心服务交出的成品与整屏冻屏
    void captureInteractiveAt(CaptureService &service, const QRect &localRegion)
    {
        service.startInteractive();
        auto *overlay = findOverlay();
        if (overlay == nullptr)
        {
            return;
        }
        dragOn(*overlay, localRegion.topLeft(), localRegion.bottomRight());
        overlay->confirmSelection();
    }
} // namespace

/**
 * @brief 钉住悬停接线：遮罩报点、服务问平台、链送回遮罩，排除名单里带着自家遮罩窗
 * @details 三处各钉一步：没接线就没人问（用户看到元素检测没生效）；排除名单漏了自家遮罩，
 *          UIA 命中会认到盖在全屏上的遮罩自己（本机探针实测，置顶工具窗也挡不住命中）；
 *          链没送回遮罩，悬停就退回窗口候选。同一个点连报两次只问一次——每次问都是一串跨进程调用。
 */
TEST_F(CaptureServiceFixture, HoverAsksThePlatformAndFeedsTheChainBackToTheOverlay)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    fake.capabilitiesValue.uiElements = true;
    CaptureService service(source, settings, fake);

    service.startInteractive();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "开始框选之后没铺出遮罩";

    const auto localPoint  = QRect(QPoint{0, 0}, overlay->size()).center();
    const auto globalPoint = overlay->geometry().topLeft() + localPoint;
    const auto localDeep   = QRect{localPoint.x() - 10, localPoint.y() - 10, 20, 20};
    const auto localWide   = QRect{localPoint.x() - 100, localPoint.y() - 100, 300, 300};
    fake.elementChain      = std::vector<QRect>{localDeep.translated(overlay->geometry().topLeft()), localWide.translated(overlay->geometry().topLeft())};

    QMouseEvent move{QEvent::MouseMove, QPointF{localPoint}, QPointF{globalPoint}, Qt::NoButton, Qt::NoButton, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &move);
    // 查询挂在合并窗口的定时器上：转够一个窗口再判，别把「还没到点」当成「没接线」
    pumpEventsFor(150);

    ASSERT_EQ(fake.queriedPoints.size(), 1U) << "悬停没有去问平台要界面元素";
    EXPECT_EQ(fake.queriedPoints[0], globalPoint) << "问的不是全局坐标，问到的是别的屏上的元素";
    EXPECT_NE(std::ranges::find(fake.excludedHandles, static_cast<quintptr>(overlay->winId())), fake.excludedHandles.end())
            << "自家遮罩窗没进排除名单：命中会认到盖住全屏的遮罩自己";
    ASSERT_TRUE(overlay->hoveredRegion().has_value()) << "链送回来了，悬停却没落在链上";
    EXPECT_EQ(*overlay->hoveredRegion(), localDeep) << "链的全局到局部换算与遮罩自己那条不一致";

    // 同一点再报一次：不重复问
    QApplication::sendEvent(overlay, &move);
    pumpEventsFor(120);
    EXPECT_EQ(fake.queriedPoints.size(), 1U) << "同一个点被问了两次，每次都是一串跨进程调用";
}

/**
 * @brief 钉住实时取景：三种条件都满足时按屏名抓一帧，真的换到遮罩上
 * @details 定时器与用例共用 refreshLiveFrames：判据不必等 33ms 的节拍。抓帧要带屏名——
 *          空串等于「光标所在那块」，多显示器下会把邻屏的画面换到这块遮罩上。
 */
TEST_F(CaptureServiceFixture, LivePreviewRefreshesTheOverlayOnDemand)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }
    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    source.supportsNonBlocking              = true;
    fake.capabilitiesValue.captureExclusion = true;
    source.tryGrabResult                    = makeFrameWith(QColor(0, 0, 255));
    CaptureService service(source, settings, fake);

    service.startInteractive();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "开始框选之后没铺出遮罩";
    ASSERT_TRUE(service.livePreviewActiveForTesting()) << "三种条件都满足，实时取景没启动";

    service.refreshLiveFrames();
    const auto screens = QGuiApplication::screens();
    ASSERT_EQ(source.tryGrabScreens.size(), static_cast<std::size_t>(screens.size())) << "没有按屏名去取实时帧";
    for (auto index = 0; index < screens.size(); ++index)
    {
        EXPECT_EQ(source.tryGrabScreens[static_cast<std::size_t>(index)], screens[index]->name()) << "抓的不是这块屏，多显示器下会把邻屏的画面换上来";
    }
    EXPECT_EQ(overlay->backgroundImage().pixelColor(0, 0), QColor(0, 0, 255)) << "新帧没有换到遮罩上";
    EXPECT_EQ(fake.excludeCalls, static_cast<int>(screens.size())) << "排除没有逐张遮罩去调，漏掉的那张会被拍进实时帧";
    EXPECT_NE(fake.lastExcludedWindow, quintptr{0}) << "排除交的是空句柄，等于没排除";
    // 缓存键没变的那一支：同一帧再来一次不能再换底图，否则每个 tick 都白整窗重绘
    const auto backgroundKey = overlay->backgroundImage().cacheKey();
    service.refreshLiveFrames();
    EXPECT_EQ(overlay->backgroundImage().cacheKey(), backgroundKey) << "缓存键没变却换了底图";
    service.cancelInteractive();
}

/**
 * @brief 钉住同像素不换底图：遮罩每换一次底图就整窗重绘，拖选框时每帧都来一次就白烧
 * @details 24H2 上被排除窗口自己更新也会返回「新缓冲、同像素」的帧，缓存键换了不等于画面变了；
 *          反过来像素真的变了就必须换，只验「没换」会把「永远不换」也放过。
 */
TEST_F(CaptureServiceFixture, LivePreviewSkipsIdenticalFrames)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }
    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    source.supportsNonBlocking              = true;
    fake.capabilitiesValue.captureExclusion = true;
    CaptureService service(source, settings, fake);

    service.startInteractive();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr);
    const auto before = overlay->backgroundImage().cacheKey();

    // 新缓冲、同像素：24H2 上被排除窗口自己更新也会返回这种帧
    source.tryGrabResult = makeFrameWith(QColor(255, 0, 0));
    service.refreshLiveFrames();
    EXPECT_EQ(overlay->backgroundImage().cacheKey(), before) << "同像素帧也换了底图，拖选框时每帧都会白白整窗重绘";

    source.tryGrabResult = makeFrameWith(QColor(0, 0, 255));
    service.refreshLiveFrames();
    EXPECT_NE(overlay->backgroundImage().cacheKey(), before) << "像素真的变了，底图没换";
    EXPECT_EQ(overlay->backgroundImage().pixelColor(0, 0), QColor(0, 0, 255));
    service.cancelInteractive();
}

/**
 * @brief 钉住「确认时取最后一帧实时帧」：交出去的必须是遮罩上此刻那一张，而不是铺遮罩前的冻帧
 * @details 实时取景开着时，冻帧与确认那一刻的画面可能已经差了好几秒；取错就是用户看着 A 截到 B。
 */
TEST_F(CaptureServiceFixture, ConfirmedCaptureUsesTheLatestLiveFrame)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }
    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    source.supportsNonBlocking              = true;
    fake.capabilitiesValue.captureExclusion = true;
    source.tryGrabResult                    = makeFrameWith(QColor(0, 0, 255));
    CaptureService service(source, settings, fake);
    Outcome        outcome;
    wire(service, outcome);

    service.startInteractive();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr);
    service.refreshLiveFrames();
    dragAndConfirm(*overlay, QPoint{10, 10}, QPoint{30, 20});

    ASSERT_TRUE(outcome.image.has_value()) << "确认后没有交付图像";
    EXPECT_EQ(outcome.image->image.pixelColor(0, 0), QColor(0, 0, 255)) << "成品取的是冻帧，不是最后一帧实时帧";
}

/**
 * @brief 钉住四道门：少任何一条都不启动实时取景，也一帧都不去抓
 * @details 设置关、平台不能排除（遮罩会被拍进下一帧）、来源不支持非阻塞（30ms 一次会拖住界面）、
 *          排除调用失败——后者要整轮回落冻帧，而不是「排除失败照样抓」。
 */
TEST_F(CaptureServiceFixture, LivePreviewStaysOffWhenAnyConditionIsMissing)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }
    struct Case
    {
        const char *name;
        bool        liveSetting;
        bool        platformCapability;
        bool        sourceSupport;
        bool        exclusionFails;
    };
    const Case cases[] = {
            {"设置关", false, true, true, false},
            {"平台不能排除", true, false, true, false},
            {"来源不支持非阻塞", true, true, false, false},
            {"排除调用失败", true, true, true, true},
    };
    for (const auto &entry: cases)
    {
        SettingsStore settings(m_iniFile);
        ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureLivePreview, entry.liveSetting).has_value());
        FakeCaptureSource       source;
        FakePlatformIntegration fake;
        source.supportsNonBlocking              = entry.sourceSupport;
        fake.capabilitiesValue.captureExclusion = entry.platformCapability;
        if (entry.exclusionFails)
        {
            fake.excludeResult = Error{ErrorCode::PlatformUnsupported, "替身拒绝排除"};
        }
        CaptureService service(source, settings, fake);
        service.startInteractive();
        auto *overlay = findOverlay();
        ASSERT_NE(overlay, nullptr) << entry.name << "：没铺出遮罩";
        EXPECT_FALSE(service.livePreviewActiveForTesting()) << entry.name << "：不该启动实时取景";
        service.refreshLiveFrames();
        EXPECT_TRUE(source.tryGrabScreens.empty()) << entry.name << "：不该去抓实时帧";
        service.cancelInteractive();
    }
}

/**
 * @brief 钉住实时取景的起止边界：收遮罩就停，长截图首帧要冻帧所以不准开
 * @details 收掉遮罩还在抓帧等于白耗 GPU 与 CPU；长截图每一帧都从冻帧起算，开实时取景会把首帧换掉。
 */
TEST_F(CaptureServiceFixture, LivePreviewStopsAfterCancelAndDoesNotRunForLongCapture)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }
    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    source.supportsNonBlocking              = true;
    fake.capabilitiesValue.captureExclusion = true;
    CaptureService service(source, settings, fake);

    service.startInteractive();
    ASSERT_TRUE(findOverlay() != nullptr);
    ASSERT_TRUE(service.livePreviewActiveForTesting());
    service.cancelInteractive();
    const auto grabbed = source.tryGrabScreens.size();
    service.refreshLiveFrames();
    EXPECT_EQ(source.tryGrabScreens.size(), grabbed) << "遮罩收掉之后还在抓帧";
    EXPECT_FALSE(service.livePreviewActiveForTesting());

    service.startLongCapture();
    EXPECT_FALSE(service.livePreviewActiveForTesting()) << "长截图首帧要冻帧，不该开实时取景";
    service.cancelLongCapture();
}

/**
 * @brief 钉住失败上限：连续 3 次拿不到实时帧就停表，之后不再去抓
 * @details 锁屏、拔屏、远程会话这类环境下抓帧会一直失败；每 33ms 重试一次既不产出画面，
 *          还占着 GUI 线程。到上限之后槽位停在最后一帧，计时器必须停，且下一次 refresh 不再抓。
 */
TEST_F(CaptureServiceFixture, LivePreviewStopsAfterRepeatedGrabFailures)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }
    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    source.supportsNonBlocking              = true;
    fake.capabilitiesValue.captureExclusion = true;
    source.tryGrabError                     = Error{ErrorCode::ScreenUnavailable, "替身：实时帧拿不到"};
    CaptureService service(source, settings, fake);

    service.startInteractive();
    ASSERT_TRUE(findOverlay() != nullptr);
    ASSERT_TRUE(service.livePreviewActiveForTesting()) << "三种条件都满足，实时取景没启动";

    // 前两次失败还不够：一次坏帧不该把整块屏停掉
    service.refreshLiveFrames();
    service.refreshLiveFrames();
    EXPECT_TRUE(service.livePreviewActiveForTesting()) << "失败还没到上限就停了实时取景";

    // 第三次到上限：这块屏停在最后一帧，计时器一起停
    service.refreshLiveFrames();
    EXPECT_FALSE(service.livePreviewActiveForTesting()) << "连续 3 次抓帧失败还在按 33ms 重试";

    const auto grabs = source.tryGrabScreens.size();
    service.refreshLiveFrames();
    EXPECT_EQ(source.tryGrabScreens.size(), grabs) << "槽位已经停掉还在抓帧";
    service.cancelInteractive();
}

/**
 * @brief 钉住连续悬停点合并成一次查询，且查的是最后一点
 * @details 鼠标划过一片界面时每秒会报几十个点，每个点都同步枚举窗口与 UIA 会卡住界面线程。
 *          这里连发 10 个不转事件循环的点，再转 150ms：平台必须只被问一次，
 *          参数是最后一个点——查中间某个点会让悬停框落在光标已经离开的地方。
 */
TEST_F(CaptureServiceFixture, HoverQueriesAreCoalesced)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    fake.capabilitiesValue.uiElements = true;
    CaptureService service(source, settings, fake);

    service.startInteractive();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "开始框选之后没铺出遮罩";

    const auto origin = overlay->geometry().topLeft();
    const auto center = QRect(QPoint{0, 0}, overlay->size()).center();
    QPoint     lastPoint;
    for (int step = 0; step < 10; ++step)
    {
        const auto local = center + QPoint{step, step};
        lastPoint        = origin + local;
        QMouseEvent move{QEvent::MouseMove, QPointF{local}, QPointF{lastPoint}, Qt::NoButton, Qt::NoButton, Qt::KeyboardModifiers{}};
        QApplication::sendEvent(overlay, &move);
    }
    EXPECT_TRUE(fake.queriedPoints.empty()) << "合并窗口还没到就当场查了平台，连发的点会逐次跨进程";

    pumpEventsFor(150);

    ASSERT_EQ(fake.queriedPoints.size(), 1U) << "连发 10 个悬停点，平台被问了 " << fake.queriedPoints.size() << " 次";
    EXPECT_EQ(fake.queriedPoints.front(), lastPoint) << "查到的是中间某个点，悬停框会落在光标已经离开的地方";
}

/**
 * @brief 钉住平台没有元素能力时不接这条线：鼠标一动就问一次是白花跨进程开销
 */
TEST_F(CaptureServiceFixture, HoverDoesNotAskWhenThePlatformHasNoElementDetection)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake; // 能力位全假：连 uiElements 都不给
    CaptureService          service(source, settings, fake);

    service.startInteractive();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "开始框选之后没铺出遮罩";

    const auto  localPoint  = QRect(QPoint{0, 0}, overlay->size()).center();
    const auto  globalPoint = overlay->geometry().topLeft() + localPoint;
    QMouseEvent move{QEvent::MouseMove, QPointF{localPoint}, QPointF{globalPoint}, Qt::NoButton, Qt::NoButton, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &move);

    EXPECT_TRUE(fake.queriedPoints.empty()) << "能力位为假还是去问了平台";
}

/**
 * @brief 钉住元素拾取的整条悬停回路：遮罩进元素模式、查询走带描述的链、横幅显示元素上下文
 * @details 入口走 startElementPick；元素模式下服务要先问 uiElementChainAtPoint，把带描述的链送进遮罩。
 *          只钉「平台被问了」不够：送错重载或没送，横幅都会停在操作提示上，用户看不到元素名。
 */
TEST_F(CaptureServiceFixture, ElementPickUsesMetadataChain)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    fake.capabilitiesValue.uiElements = true;
    CaptureService service(source, settings, fake);

    auto *overlay = startElementPickAndFindOverlay(service);
    ASSERT_NE(overlay, nullptr) << "元素拾取入口没铺出遮罩";
    EXPECT_TRUE(overlay->modeBannerForTesting().contains(QStringLiteral("元素拾取"))) << "元素拾取没有把遮罩切到元素模式：" << overlay->modeBannerForTesting().toStdString();

    fake.elementInfoChain = {GyanisScribe::Platform::UiElementInfo{QStringLiteral("保存"), QStringLiteral("按钮"), QStringLiteral("记事本"), QStringLiteral("notepad.exe"),
                                                                   QRect{overlay->geometry().topLeft() + QPoint{20, 20}, QSize{80, 30}}}};
    moveOver(*overlay, QPoint{40, 30});
    QApplication::processEvents();
    pumpEventsFor(120); // 服务按 40ms 合并查询
    EXPECT_TRUE(overlay->modeBannerForTesting().contains(QStringLiteral("保存"))) << overlay->modeBannerForTesting().toStdString();
}

/**
 * @brief 钉住元数据链失败就退回矩形链：矩形链确实被问过，横幅明说没认出元素，拖动照常落成选区
 * @details 平台给不出描述时不能把整轮元素拾取判死：矩形链还认得元素边界，用户仍能框选；
 *          横幅要退出「悬停选元素」的操作提示，改说没认出元素。只断言「拖动」不算数——
 *          元素模式的操作提示里本来就有「拖动框选」，退回没发生也照样绿。
 */
TEST_F(CaptureServiceFixture, ElementPickFallsBackWhenMetadataFails)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    fake.capabilitiesValue.uiElements = true;
    fake.elementInfoChainError        = Error{ErrorCode::PlatformUnsupported, "替身：没有元素"};
    CaptureService service(source, settings, fake);

    auto *overlay = startElementPickAndFindOverlay(service);
    ASSERT_NE(overlay, nullptr) << "元素拾取入口没铺出遮罩";
    moveOver(*overlay, QPoint{40, 30});
    QApplication::processEvents();
    pumpEventsFor(120);
    ASSERT_EQ(fake.elementInfoQueriedPoints.size(), 1U) << "元素模式没先去问带描述的链";
    ASSERT_EQ(fake.queriedPoints.size(), 1U) << "元数据链失败后没退回去问矩形链";
    EXPECT_TRUE(overlay->modeBannerForTesting().contains(QStringLiteral("没认出元素")))
            << "元数据链失败后横幅还停在元素模式的操作提示上，没说明可以拖动框选：" << overlay->modeBannerForTesting().toStdString();

    dragOn(*overlay, QPoint{10, 10}, QPoint{100, 80});
    EXPECT_FALSE(overlay->selectedRegion().isNull()) << "元数据链失败把框选也一起挡掉了";
}

/**
 * @brief 钉住元数据链失败的日志只记一次：换个悬停点不再刷，矩形链再失败也不补第二条
 * @details 鼠标划过认不出元素的界面会报几十个点，每个点一条失败日志会把日志刷满。
 *          首次元数据失败就占住「这一轮已报过」这位，之后矩形链也失败时只退回空链、不写第二条。
 */
TEST_F(CaptureServiceFixture, ElementPickLogsTheMetadataFailureOnce)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    const auto      caseName     = std::string_view(::testing::UnitTest::GetInstance()->current_test_info()->name());
    const auto      logDirectory = std::filesystem::temp_directory_path() / std::format("GyanisScribe-Capture-{}-logs", caseName);
    std::error_code ignored;
    std::filesystem::remove_all(logDirectory, ignored);
    ASSERT_TRUE(GyanisScribe::Base::Logger::initialize(logDirectory).has_value());

    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    fake.capabilitiesValue.uiElements = true;
    fake.elementInfoChainError        = Error{ErrorCode::PlatformUnsupported, "替身：取不到描述"};
    fake.elementChain                 = std::unexpected(Error{ErrorCode::PlatformUnsupported, "替身：也认不出矩形"});
    CaptureService service(source, settings, fake);

    auto *overlay = startElementPickAndFindOverlay(service);
    ASSERT_NE(overlay, nullptr) << "元素拾取入口没铺出遮罩";
    moveOver(*overlay, QPoint{40, 30});
    pumpEventsFor(120);
    moveOver(*overlay, QPoint{90, 60});
    pumpEventsFor(120);
    ASSERT_EQ(fake.elementInfoQueriedPoints.size(), 2U) << "换了悬停点却没再问带描述的链，判不出一轮里会不会重复记";

    // 先收 logger 再读文件：sink 带缓冲，边写边读就把「这行到没到盘上」交给了调度
    GyanisScribe::Base::Logger::shutdown();

    std::ifstream     input(logDirectory / "GyanisScribe.log", std::ios::binary);
    const std::string logText{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    const auto        occurrences = [&logText](const std::string_view needle)
    {
        std::size_t count = 0;
        for (auto position = logText.find(needle); position != std::string::npos; position = logText.find(needle, position + needle.size()))
        {
            ++count;
        }
        return count;
    };
    EXPECT_EQ(occurrences("元素拾取没拿到带描述的界面元素"), 1U) << "元数据链失败该记一条且只记一条，实际记了 " << occurrences("元素拾取没拿到带描述的界面元素") << " 条";
    EXPECT_EQ(occurrences("认不出光标下的界面元素"), 0U) << "矩形链失败又写了一条：这一轮的失败原因该只报一次";
}

/**
 * @brief 钉住元素模式只属于它那一轮：下一轮普通框选回到普通横幅与矩形链，再下一轮元素拾取又切回来
 * @details 入口自己决定这一轮按哪种模式铺，收掉遮罩后模式随轮次作废。判据看两处：
 *          横幅没有元素模式的操作提示，悬停只问矩形链；反过来再开一轮元素拾取，横幅与查询又回到元素这一侧。
 */
TEST_F(CaptureServiceFixture, ElementPickModeEndsWithItsRound)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    fake.capabilitiesValue.uiElements = true;
    CaptureService service(source, settings, fake);
    Outcome        outcome;
    wire(service, outcome);

    service.startElementPick();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "元素拾取入口没铺出遮罩";
    EXPECT_TRUE(overlay->modeBannerForTesting().contains(QStringLiteral("元素拾取"))) << "元素拾取这一轮没进元素模式";
    QKeyEvent escape{QEvent::KeyPress, Qt::Key_Escape, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &escape);
    ASSERT_EQ(outcome.cancellations, 1) << "Esc 没收掉元素拾取这一轮";

    service.startInteractive();
    overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "元素拾取之后普通框选没铺出遮罩";
    EXPECT_FALSE(overlay->modeBannerForTesting().contains(QStringLiteral("元素拾取"))) << "上一轮的元素模式带进了这一轮：" << overlay->modeBannerForTesting().toStdString();
    moveOver(*overlay, QRect(QPoint{0, 0}, overlay->size()).center());
    pumpEventsFor(120);
    EXPECT_TRUE(fake.elementInfoQueriedPoints.empty()) << "普通框选这一轮的悬停去问了带描述的链：模式没随轮次复位";
    EXPECT_EQ(fake.queriedPoints.size(), 1U) << "普通框选这一轮的悬停没去问矩形链";
    QApplication::sendEvent(overlay, &escape);
    ASSERT_EQ(outcome.cancellations, 2) << "Esc 没收掉普通框选这一轮";

    service.startElementPick();
    overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "普通框选之后元素拾取没铺出遮罩";
    EXPECT_TRUE(overlay->modeBannerForTesting().contains(QStringLiteral("元素拾取"))) << "上一轮的普通模式带进了这一轮";
    moveOver(*overlay, QRect(QPoint{0, 0}, overlay->size()).center());
    pumpEventsFor(120);
    EXPECT_EQ(fake.elementInfoQueriedPoints.size(), 1U) << "元素拾取这一轮的悬停没先问带描述的链";
}

/**
 * @brief 钉住能力位：平台不承诺界面元素时，startElementPick 交回可操作的错误且不铺遮罩
 * @details 元素拾取靠 UIA，平台给不出时铺一张「什么也认不出」的遮罩只会让用户以为功能坏了；
 *          错误文案要指出直接框选这条替代做法。
 */
TEST_F(CaptureServiceFixture, ElementPickRequiresTheCapability)
{
    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    fake.capabilitiesValue.uiElements = false;
    CaptureService service(source, settings, fake);
    Outcome        outcome;
    wire(service, outcome);

    service.startElementPick();

    ASSERT_TRUE(outcome.error.has_value()) << "能力位为假却没交回原因";
    EXPECT_EQ(outcome.error->code, ErrorCode::PlatformUnsupported);
    EXPECT_NE(outcome.error->message.find("元素"), std::string::npos) << "错误文案没点明是元素拾取不可用：" << outcome.error->message;
    EXPECT_EQ(visibleOverlayCount(), 0) << "能力位为假还是铺了遮罩";
}

/**
 * @brief 钉住比例锁跨轮次记住的整条路：开遮罩时装档、拖动按档、解开落盘清空
 * @details 三处各钉一步：装档漏了下一轮白锁一次；拖动不按档等于锁定没生效；
 *          落盘漏了「记住上次那档」这句话就没有出处。锁上写的是约分后的样子（100:50 → 2:1）。
 */
TEST_F(CaptureServiceFixture, AspectRatioLockLoadsAppliesAndPersists)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureAspectRatio, QVariant(QStringLiteral("2:1"))).has_value());
    ASSERT_TRUE(settings.sync().has_value());

    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    CaptureService          service(source, settings, fake);

    service.startInteractive();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "开始框选之后没铺出遮罩";
    EXPECT_EQ(overlay->lockedAspectRatio(), (QSize(2, 1))) << "开遮罩没把记住的那一档装上";

    // 拖一块：光标差 (200,200)，2:1 下按纵轴要的格数算 → 宽 400、高 200
    const auto  anchor = QPoint{60, 60};
    const auto  pull   = QPoint{260, 260};
    const auto  global = overlay->geometry().topLeft();
    QMouseEvent press{QEvent::MouseButtonPress, QPointF{anchor}, QPointF{global + anchor}, Qt::LeftButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{pull}, QPointF{global + pull}, Qt::NoButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &move);
    EXPECT_EQ(overlay->selectedRegion(), QRect(60, 60, 400, 200)) << "拖动没按装上的那一档来：记住的档没走到绘制这一层";

    // 解开：落盘的那一档跟着清
    QKeyEvent unlock{QEvent::KeyPress, Qt::Key_A, Qt::NoModifier};
    QApplication::sendEvent(overlay, &unlock);
    ASSERT_TRUE(settings.sync().has_value());
    SettingsStore reopened(m_iniFile);
    EXPECT_TRUE(reopened.stringValue(GyanisScribe::Core::kCaptureAspectRatio, QString()).isEmpty()) << "解开没有落盘，下一轮会又锁上";
}

/**
 * @brief 钉住圆角截图开关：开着时区域成品四角透明、内里不动；关着是原样方角
 * @details 替身帧是 2 倍比的纯色图：裁 (0,0,20,20) 得 40×40；半径 12 逻辑 × 2 = 24 物理，
 *
 * 角尖 (0,0) 距圆角圆心 (24,24) 有 34 格、必在弧外；中心与边上不动。
 */
TEST_F(CaptureServiceFixture, RoundCornersToggleShapesTheRegionProduct)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);

    Outcome outcome;
    wire(service, outcome);
    service.captureRegion(QRect(0, 0, 20, 20), QStringLiteral("FakeScreen-1"));
    ASSERT_TRUE(outcome.image.has_value()) << (outcome.error ? outcome.error->message : std::string{});
    EXPECT_NE(outcome.image->image.pixelColor(0, 0).alpha(), 0) << "默认档不该切圆角";

    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureRoundCorners, QVariant(true)).has_value());
    Outcome rounded;
    wire(service, rounded);
    service.captureRegion(QRect(0, 0, 20, 20), QStringLiteral("FakeScreen-1"));
    ASSERT_TRUE(rounded.image.has_value());
    EXPECT_EQ(rounded.image->image.pixelColor(0, 0).alpha(), 0) << "开了圆角，角尖还是实心";
    EXPECT_NE(rounded.image->image.pixelColor(10, 10).alpha(), 0) << "开了圆角，内里被一起切了";
}

/**
 * @brief 钉住圆角半径这一格真的作用到成品上，坏值按默认档继续
 * @details 判据数的是整张成品上全透明的像素数，不取某一探点：弧的边界正好压在格点上时抗锯齿会让那一点
 *          既不实心也不全透。四个角各切掉约 0.2146·r²，r 从 24 物理（默认 12 逻辑）到 40 物理（20 逻辑）
 *          全图透出的格数从约 500 涨到约 1370，差得远；而「坏值回落默认档」要求数出来的格数与默认档逐格相同。
 */
TEST_F(CaptureServiceFixture, CornerRadiusSettingShapesTheRoundedProduct)
{
    // 数整张成品上被切透的格子：只看全透明，边界上那些半透明的格子两种半径都算不进
    const auto cutPixels = [](const CapturedImage &product)
    {
        auto cut = 0;
        for (auto y = 0; y < product.image.height(); ++y)
        {
            for (auto x = 0; x < product.image.width(); ++x)
            {
                if (product.image.pixelColor(x, y).alpha() == 0)
                {
                    ++cut;
                }
            }
        }
        return cut;
    };

    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureRoundCorners, QVariant(true)).has_value());

    FakeCaptureSource defaultSource;
    CaptureService    defaultService(defaultSource, settings, *platform);
    Outcome           atDefault;
    wire(defaultService, atDefault);
    defaultService.captureRegion(QRect(0, 0, 40, 40), QStringLiteral("FakeScreen-1"));
    ASSERT_TRUE(atDefault.image.has_value()) << (atDefault.error ? atDefault.error->message : std::string{});
    const auto defaultCut = cutPixels(*atDefault.image);
    EXPECT_GT(defaultCut, 0) << "默认档就该把四角切透";
    EXPECT_NE(atDefault.image->image.pixelColor(40, 40).alpha(), 0) << "切圆不该把中间一起吃掉";

    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureCornerRadius, QVariant(20)).has_value());
    FakeCaptureSource wideSource;
    CaptureService    wideService(wideSource, settings, *platform);
    Outcome           atWide;
    wire(wideService, atWide);
    wideService.captureRegion(QRect(0, 0, 40, 40), QStringLiteral("FakeScreen-1"));
    ASSERT_TRUE(atWide.image.has_value());
    const auto wideCut = cutPixels(*atWide.image);
    EXPECT_GT(wideCut, defaultCut + 600) << "半径从 12 调到 20 该多切出一大片角：这一格没被吃进几何";

    // 坏值（0）不该让截图失败，也不该悄悄按 0 切：记一条原因之后按默认档继续
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureCornerRadius, QVariant(0)).has_value());
    FakeCaptureSource brokenSource;
    CaptureService    brokenService(brokenSource, settings, *platform);
    Outcome           atBroken;
    wire(brokenService, atBroken);
    brokenService.captureRegion(QRect(0, 0, 40, 40), QStringLiteral("FakeScreen-1"));
    ASSERT_TRUE(atBroken.image.has_value()) << "半径填坏了不该把这一次截图拒掉";
    EXPECT_EQ(cutPixels(*atBroken.image), defaultCut) << "坏值要回落到默认 12 格，而不是按 0 处理（那等于没切）";
}

/**
 * @brief 钉住遮罩翻出来的那一档压过配置
 * @details 配置关着而这一轮说要含：交出去的帧必须带上指针，否则 `P` 那一档只是界面上一行字。
 */
TEST_F(CaptureServiceFixture, CursorToggleFromOverlayBeatsTheSetting)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureIncludeCursor, QVariant(false)).has_value());

    FakeCaptureSource source;
    source.cursorSprite = makeGreenSprite(QPoint(10, 10));

    CaptureService service(source, settings, *platform);
    service.setCursorIncludedForRound(true);
    Outcome outcome;
    wire(service, outcome);
    service.captureFullScreen();

    ASSERT_TRUE(outcome.image.has_value());
    EXPECT_EQ(outcome.image->image.pixelColor(20, 20), QColor(0, 255, 0)) << "遮罩里按了 P，交出去的帧就该带上指针";
}

/**
 * @brief 钉住这一档只活到下一次交付
 * @details 没有遮罩参与的那几路（托盘、热键、命令行）不该被上一轮的临时档污染。
 */
TEST_F(CaptureServiceFixture, CursorOverrideExpiresAfterTheDelivery)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureIncludeCursor, QVariant(false)).has_value());

    FakeCaptureSource source;
    source.cursorSprite = makeGreenSprite(QPoint(10, 10));

    CaptureService service(source, settings, *platform);
    service.setCursorIncludedForRound(true);
    service.captureFullScreen();
    service.captureFullScreen();

    EXPECT_EQ(source.requestedCursorScreens.size(), 1U) << "那一档只该活一次：第二张又去问指针形状，就是被上一轮污染了";
}

/**
 * @brief 钉住拒绝面：配置开着而这一轮说不含，就不该去问指针的形状
 */
TEST_F(CaptureServiceFixture, CursorToggleCanTurnTheCursorOffForOneRound)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureIncludeCursor, QVariant(true)).has_value());

    FakeCaptureSource source;
    source.cursorSprite = makeGreenSprite(QPoint(10, 10));

    CaptureService service(source, settings, *platform);
    service.setCursorIncludedForRound(false);
    service.captureFullScreen();

    EXPECT_TRUE(source.requestedCursorScreens.empty()) << "翻成不含指针之后还去画指针，那一档就成了摆设";
}
/**
 * @brief 钉住取消框选也会丢掉这一轮的指针档
 * @details 在遮罩里按 P 翻出来的「本轮含指针」只属于当轮：Esc 收场后再走整屏、上次区域那几路，
 *          必须回到设置值。取消路径若不清，上一轮翻出来的档会跟着下一张成品走，设置页写「不含指针」也拦不住。
 */
TEST_F(CaptureServiceFixture, CancelInteractiveDropsTheCursorOverrideOfThatRound)
{
    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureIncludeCursor, QVariant(false)).has_value());

    FakeCaptureSource source;
    source.cursorSprite = makeGreenSprite(QPoint(10, 10));

    CaptureService service(source, settings, *platform);
    Outcome outcome;
    wire(service, outcome);
    service.startInteractive();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "框选入口没铺出遮罩";
    service.setCursorIncludedForRound(true);
    QKeyEvent escape{QEvent::KeyPress, Qt::Key_Escape, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &escape);
    ASSERT_EQ(outcome.cancellations, 1) << "Esc 没收掉框选这一轮";

    service.captureFullScreen();
    ASSERT_TRUE(outcome.image.has_value());
    EXPECT_TRUE(source.requestedCursorScreens.empty()) << "取消框选后上一轮翻出来的指针档还在，下一张整屏截图被它带上了指针";
}

/**
 * @brief 钉住排除清单真的从悬停候选里拿掉了那几张
 * @details 只钉纯函数不够：清单读没读、筛在哪一步、筛完还喂不喂给遮罩，是三件事。
 *          这里让替身列出两扇窗（一扇在排除清单里、一扇不在），把光标分别挪到两扇窗上：
 *          被排除的那扇不该被认出来，另一扇要照旧认得——只验「排掉了」会把「整片候选都丢了」也放过。
 */
TEST_F(CaptureServiceFixture, ExcludedProcessesDropOutOfHoverCandidates)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    fake.capabilitiesValue.windowEnumeration = true;
    ASSERT_TRUE(static_cast<bool>(settings.setValue(GyanisScribe::Core::kCaptureDetectionExcludes, QStringLiteral("chrome.exe")))) << "写入失败";

    const auto screenRect  = QGuiApplication::primaryScreen()->geometry();
    const auto bannedRect  = QRect{screenRect.left() + 40, screenRect.top() + 40, screenRect.width() / 3, screenRect.height() / 3};
    const auto allowedRect = QRect{screenRect.left() + screenRect.width() / 2, screenRect.top() + screenRect.height() / 2, screenRect.width() / 3, screenRect.height() / 3};
    fake.windows           = std::vector<GyanisScribe::Platform::ScreenWindow>{
            GyanisScribe::Platform::ScreenWindow{1, QStringLiteral("被排除的窗"), QStringLiteral("chrome.exe"), bannedRect, bannedRect},
            GyanisScribe::Platform::ScreenWindow{2, QStringLiteral("留下的窗"), QStringLiteral("notepad.exe"), allowedRect, allowedRect},
    };

    CaptureService service(source, settings, fake);
    service.startInteractive();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "开始框选之后没铺出遮罩";

    const auto hoverAt = [overlay](const QRect &globalRect)
    {
        const auto  local     = globalRect.center() - overlay->geometry().topLeft();
        const auto  globalPos = QPointF{globalRect.center()};
        QMouseEvent move{QEvent::MouseMove, QPointF{local}, globalPos, Qt::NoButton, Qt::NoButton, Qt::KeyboardModifiers{}};
        QApplication::sendEvent(overlay, &move);
        return overlay->hoveredRegion();
    };

    EXPECT_FALSE(hoverAt(bannedRect).has_value()) << "被排除的程序还是被认成了候选";
    ASSERT_TRUE(hoverAt(allowedRect).has_value()) << "没被排除的那扇也没认出来：候选整片丢了，判据分不清这两件事";
    EXPECT_EQ(*hoverAt(allowedRect), allowedRect.translated(-overlay->geometry().topLeft())) << "认出来的不是那一扇窗";
}

/**
 * @brief 钉住滚动长截图那一轮不带指针这一档
 * @details README 明写「滚动长截图那一趟刻意不带——按帧接图会把一枚指针复制成一串」，而这一格
 *          只能从生产入口 startLongCapture() 走到：既有的四条长截图用例一律直接调 captureLongRegion，
 *          于是 beginInteractive 里 longCapture 为真的那一侧从没被走过——那一档悄悄改回「按配置给」
 *          也不会有人发现。对照见下一条：普通框选必须给，两边都断才分得清「刻意不给」与「整片没给」。
 */
TEST_F(CaptureServiceFixture, LongCaptureRoundCarriesNoCursorToggle)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    CaptureService          service(source, settings, fake);

    service.startLongCapture();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "长截图入口没铺出遮罩";
    EXPECT_FALSE(overlay->cursorIncluded().has_value()) << "长截图那一轮不该有指针这一档：按帧接图会把一枚指针复制成一串";
}

/**
 * @brief 对照：普通框选要把配置里那一档送进遮罩，否则遮罩里的 P 键没得翻
 */
TEST_F(CaptureServiceFixture, InteractiveRoundCarriesTheCursorToggleFromSettings)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore settings(m_iniFile);
    ASSERT_TRUE(settings.setValue(GyanisScribe::Core::kCaptureIncludeCursor, QVariant(true)).has_value());
    ASSERT_TRUE(settings.sync().has_value());

    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    CaptureService          service(source, settings, fake);

    service.startInteractive();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "开始框选之后没铺出遮罩";
    ASSERT_TRUE(overlay->cursorIncluded().has_value()) << "普通框选没把配置里那一档送进遮罩";
    EXPECT_TRUE(*overlay->cursorIncluded()) << "送进去的不是配置里那一档";
}

/**
 * @brief 钉住长截图那一轮的选区落到长截图这条路上，而不是当场交成品
 * @details 与上面两条同一处代码的另一半：遮罩发出 regionSelected 之后，长截图先把这一块当开头接住，
 *          普通截图才当场交成品。判据不看内部标志，而是走已有守护——长截图还在接时再开一次框选会被
 *          拒绝并把出路交回来（StartingAnotherCaptureWhileALongRoundRunsIsRefused 钉的就是那道门），
 *          所以这里的「被拒绝」等于「选区确实进了长截图这一轮」。这个 if 走反了，用户按 Ctrl+Alt+L
 *          框一块得到的就是一张普通截图，而既有那四条长截图用例一条也看不见。
 */
TEST_F(CaptureServiceFixture, LongCaptureRoutesTheOverlaySelectionIntoTheLongRound)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    CaptureService          service(source, settings, fake);
    Outcome                 outcome;
    wire(service, outcome);

    service.startLongCapture();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "长截图入口没铺出遮罩";

    // 拖一块再确认：走遮罩那条路，而不是用例直接调 captureLongRegion。
    // 选区要落在替身帧的逻辑尺寸（100×50）里，否则 cropToLogicalRect 当场拒绝，判的就不是路由了
    const auto  anchor = QPoint{5, 5};
    const auto  pull   = QPoint{45, 35};
    const auto  global = overlay->geometry().topLeft();
    QMouseEvent press{QEvent::MouseButtonPress, QPointF{anchor}, QPointF{global + anchor}, Qt::LeftButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{pull}, QPointF{global + pull}, Qt::NoButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &move);
    ASSERT_GT(overlay->selectedRegion().width(), 0) << "拖完没有选区，后面几步无从判起";
    overlay->confirmSelection();

    EXPECT_FALSE(outcome.image.has_value()) << "长截图那一轮当场交了成品：选区被路由到了普通截图那条";
    ASSERT_FALSE(outcome.error.has_value()) << "选区一落地就报了错，长截图这一轮没起来：" << (outcome.error ? outcome.error->message : std::string{});

    service.startInteractive();
    ASSERT_TRUE(outcome.error.has_value()) << "长截图那一轮没在接：选区没进长截图这条路";
    EXPECT_NE(outcome.error->message.find("滚动长截图还在接"), std::string::npos) << "拒绝的理由不是「长截图还在接」，那就证明不了这一轮活着：" << outcome.error->message;
}

/**
 * @brief 钉住长截图第一帧取自遮罩那张冻帧，而不是框选确认后再抓一次屏
 * @details 遮罩一收，焦点先回到遮罩这边再交还被截窗口：紧跟收遮罩抓到的第一帧里标题栏还是失活态，
 *          250ms 后的实时帧已经是激活态，两帧在标题栏那一带整片不同，用户一行都没滚就先看到
 *          「没有可信的重叠」。冻帧拍在遮罩铺出来之前，标题栏与之后的实时帧同相。
 *          判据用两种颜色的替身帧：确认之后不该再抓屏，收口交出的第一帧必须是铺遮罩那一次那张。
 */
TEST_F(CaptureServiceFixture, LongCaptureFirstFrameComesFromTheOverlayFrozenFrame)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    // 第一次抓屏是遮罩底图（红）；后面的绿帧代表「焦点还没交还被截窗口时」抓到的那一帧
    source.screenQueue = {
            makeScreenFrame(QSize{200, 100}, 2.0, QColor{255, 0, 0}),
            makeScreenFrame(QSize{200, 100}, 2.0, QColor{0, 255, 0}),
    };
    FakePlatformIntegration fake;
    CaptureService          service(source, settings, fake);
    Outcome                 outcome;
    wire(service, outcome);

    service.startLongCapture();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "长截图入口没铺出遮罩";
    ASSERT_EQ(source.requestedScreens.size(), 1U) << "铺遮罩之前没抓底图";

    const auto  anchor = QPoint{5, 5};
    const auto  pull   = QPoint{45, 35};
    const auto  global = overlay->geometry().topLeft();
    QMouseEvent press{QEvent::MouseButtonPress, QPointF{anchor}, QPointF{global + anchor}, Qt::LeftButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{pull}, QPointF{global + pull}, Qt::NoButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &move);
    overlay->confirmSelection();

    EXPECT_EQ(source.requestedScreens.size(), 1U) << "确认选区后又抓了一次屏：第一帧会带上遮罩或失活的标题栏";
    ASSERT_FALSE(outcome.error.has_value()) << "选区一落地就报了错：" << (outcome.error ? outcome.error->message : std::string{});
    service.finishLongCapture();
    ASSERT_TRUE(outcome.image.has_value()) << "收口没交出长图";
    EXPECT_EQ(outcome.image->image.pixelColor(0, 0), QColor(255, 0, 0)) << "第一帧不是铺遮罩前那张冻帧";
}

/**
 * @brief 钉住回溯帧直接进入框选：不再抓屏、横幅带时刻、框完仍裁同一帧
 * @details 回溯选中的是一帧历史画面：再抓一次屏会把「现在」交出去，横幅不写时刻则用户分不清
 *          这是回看还是实时。取消那一条另起一轮再验，因为「没框到东西」与「用户取消」在服务里
 *          是两条不同的收场信号。
 */
TEST_F(CaptureServiceFixture, StartInteractiveWithFrameUsesProvidedFrameAndSkipsGrab)
{
    auto *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "这个环境没有屏幕";
    }

    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);

    CapturedImage frame = makeFrame();
    frame.screenName       = screen->name();
    frame.logicalSize      = screen->geometry().size();
    frame.devicePixelRatio = screen->devicePixelRatio();
    frame.logicalRegion    = screen->geometry();
    frame.capturedAt       = QDateTime::currentDateTime();
    const QSize physicalSize(qRound(frame.logicalSize.width() * frame.devicePixelRatio), qRound(frame.logicalSize.height() * frame.devicePixelRatio));
    frame.image = QImage(physicalSize, QImage::Format_ARGB32_Premultiplied);
    frame.image.fill(QColor(0, 128, 255));

    Outcome outcome;
    wire(service, outcome);
    service.startInteractiveWithFrame(frame);

    EXPECT_TRUE(source.requestedScreens.empty()) << "回溯帧不应再抓一次屏";
    EXPECT_TRUE(source.requestedCursorScreens.empty()) << "回溯帧不该合成当前指针：缓冲帧本来就不含指针";
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "回溯帧没铺出遮罩";
    EXPECT_TRUE(overlay->isVisible()) << "回溯帧的遮罩没有露出来";
    const auto expectedBanner = QStringLiteral("回溯画面 · ") + frame.capturedAt.toString(QStringLiteral("HH:mm:ss"));
    EXPECT_EQ(overlay->modeBannerForTesting(), expectedBanner)
            << "横幅没带抓帧时刻，用户分不清这是回看还是实时画面：" << overlay->modeBannerForTesting().toStdString();

    const auto global = overlay->geometry().topLeft();
    // 选区端点含尾：从 (10,10) 拖到 (59,39) 才是 50×30；RECT 的右下一格本身也在框里
    QMouseEvent press{QEvent::MouseButtonPress, QPointF{10, 10}, QPointF{global + QPoint{10, 10}}, Qt::LeftButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{59, 39}, QPointF{global + QPoint{59, 39}}, Qt::NoButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &move);
    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{59, 39}, QPointF{global + QPoint{59, 39}}, Qt::LeftButton, Qt::NoButton, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &release);

    ASSERT_TRUE(outcome.image.has_value()) << "回溯帧框完没交出成品，错误：" << (outcome.error ? outcome.error->message : std::string{});
    EXPECT_EQ(outcome.image->logicalSize.width(), 50);
    EXPECT_EQ(outcome.image->logicalSize.height(), 30);
    EXPECT_EQ(outcome.image->image.width(), qRound(50 * frame.devicePixelRatio));
    EXPECT_EQ(outcome.image->image.height(), qRound(30 * frame.devicePixelRatio));
    EXPECT_EQ(outcome.image->image.pixelColor(0, 0), QColor(0, 128, 255)) << "成品不是从回溯帧裁的：框完换成了另一张画面";

    // 取消：再起一轮，Esc 收场必须发 captureCancelled，否则回溯协调器一直等在 CaptureFlow
    service.startInteractiveWithFrame(frame);
    overlay = findOverlay();
    ASSERT_NE(overlay, nullptr);
    ASSERT_TRUE(overlay->isVisible());
    QKeyEvent escape{QEvent::KeyPress, Qt::Key_Escape, Qt::KeyboardModifiers{}};
    QApplication::sendEvent(overlay, &escape);
    EXPECT_EQ(outcome.cancellations, 1) << "取消回溯框选没发 captureCancelled";

    // 布局对不上：拒绝并给中文出路，不再铺一张半有效的遮罩
    CapturedImage stale = frame;
    stale.logicalRegion  = frame.logicalRegion.adjusted(0, 0, -10, 0);
    service.startInteractiveWithFrame(stale);
    ASSERT_TRUE(outcome.error.has_value()) << "布局变了照样铺了遮罩";
    EXPECT_EQ(outcome.error->code, ErrorCode::ScreenUnavailable);
    EXPECT_NE(outcome.error->message.find("布局已经变了"), std::string::npos) << "文案没说明布局变了：" << outcome.error->message;
    const auto *rejectedOverlay = findOverlay();
    EXPECT_TRUE(rejectedOverlay == nullptr || !rejectedOverlay->isVisible()) << "拒绝之后还留着一张可见的遮罩";
}

/**
 * @brief 钉住没有抓帧时刻时横幅只写「回溯画面」：不拼一个空分隔符或假时刻
 * @details 时间有效才接 HH:mm:ss；无效时多一个「·」会让用户以为时刻丢了，
 *          而补一个现时又会把回看画面说成刚抓的。
 */
TEST_F(CaptureServiceFixture, StartInteractiveWithFrameWithoutTimestampShowsPlainBanner)
{
    auto *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "这个环境没有屏幕";
    }

    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);

    CapturedImage frame = makeFrame();
    frame.screenName       = screen->name();
    frame.logicalSize      = screen->geometry().size();
    frame.devicePixelRatio = screen->devicePixelRatio();
    frame.logicalRegion    = screen->geometry();
    frame.capturedAt       = QDateTime{};
    const QSize physicalSize(qRound(frame.logicalSize.width() * frame.devicePixelRatio), qRound(frame.logicalSize.height() * frame.devicePixelRatio));
    frame.image = QImage(physicalSize, QImage::Format_ARGB32_Premultiplied);
    frame.image.fill(QColor(0, 128, 255));

    service.startInteractiveWithFrame(frame);

    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "回溯帧没铺出遮罩";
    EXPECT_EQ(overlay->modeBannerForTesting(), QStringLiteral("回溯画面")) << "没有抓帧时刻时横幅不该带分隔符或假时刻：" << overlay->modeBannerForTesting().toStdString();
}

/**
 * @brief 读数用例：一次框选从「起一轮」到「交回成品」的耗时（不断言时间）
 * @details 结论要进 README 的「性能实测」，所以量法写死在这一处：真的铺遮罩、真的拖一块再确认，
 *          量到成品落地为止——含铺遮罩与建窗那一份，因为那正是用户按完热键要等的时间，
 *          只量抓一帧那一步（另有读数用例管）说明不了整条链。它不断言时间：跑在什么机器上就报什么数，
 *          红了只说明抓不到帧或没交出成品。
 *          每轮换一个新的服务，并在轮末把 DeferredDelete 派发掉——遮罩关闭走的是 deleteLater，
 *          不派发的话下一轮的 findOverlay() 会捡到上一轮那扇还排着队的老遮罩。
 */
TEST_F(CaptureServiceFixture, ReportsTheCostOfOneWholeInteractiveCapture)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    constexpr int       kRounds = 5;
    std::vector<double> milliseconds;
    for (int round = 0; round < kRounds; ++round)
    {
        SettingsStore           settings(m_iniFile);
        FakeCaptureSource       source;
        FakePlatformIntegration fake;
        CaptureService          service(source, settings, fake);
        Outcome                 outcome;
        wire(service, outcome);

        QElapsedTimer watch;
        watch.start();

        service.startInteractive();
        auto *overlay = findOverlay();
        ASSERT_NE(overlay, nullptr) << "开始框选之后没铺出遮罩";

        const auto  anchor = QPoint{5, 5};
        const auto  pull   = QPoint{45, 35};
        const auto  global = overlay->geometry().topLeft();
        QMouseEvent press{QEvent::MouseButtonPress, QPointF{anchor}, QPointF{global + anchor}, Qt::LeftButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
        QApplication::sendEvent(overlay, &press);
        QMouseEvent move{QEvent::MouseMove, QPointF{pull}, QPointF{global + pull}, Qt::NoButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
        QApplication::sendEvent(overlay, &move);
        overlay->confirmSelection();

        milliseconds.push_back(static_cast<double>(watch.nsecsElapsed()) / 1'000'000.0);
        ASSERT_TRUE(outcome.image.has_value()) << "这一轮没交出成品，读数是假的";
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    std::ranges::sort(milliseconds);
    std::printf("[读数] 一次框选全链（铺遮罩→拖框→交付成品）中位 %.1fms（%d 轮，min %.1f / max %.1f）\n", milliseconds[static_cast<std::size_t>(kRounds) / 2U], kRounds,
                milliseconds.front(), milliseconds.back());
}

/**
 * @brief 报一次实时取景 tick 的代价（应用新帧 + 整窗重绘），不给通过线
 * @details 与既有的 DXGI 抓帧读数合看：Debug 档只用于定位回归，Release 读数才代表用户机器。
 */
TEST_F(CaptureServiceFixture, ReportsTheCostOfOneLivePreviewTick)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }
    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    source.supportsNonBlocking              = true;
    fake.capabilitiesValue.captureExclusion = true;
    CaptureService service(source, settings, fake);
    service.startInteractive();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr);

    const auto screen = QGuiApplication::primaryScreen();
    ASSERT_NE(screen, nullptr);
    QImage frame{screen->geometry().size(), QImage::Format_ARGB32_Premultiplied};
    frame.fill(QColor(30, 30, 30));
    QElapsedTimer clock;
    std::vector<qint64> samples;
    for (int index = 0; index < 10; ++index)
    {
        frame.setPixelColor(index, 0, QColor(index * 20, 0, 0));
        source.tryGrabResult = makeFrame();
        source.tryGrabResult->image = frame;
        source.tryGrabResult->logicalSize = screen->geometry().size();
        source.tryGrabResult->devicePixelRatio = 1.0;
        clock.start();
        service.refreshLiveFrames();
        QApplication::processEvents();
        samples.push_back(clock.nsecsElapsed() / 1000);
    }
    std::ranges::sort(samples);
    std::fprintf(stderr, "[读数] 一次实时取景 tick（换底图 + 整窗重绘）中位 %lldµs（%zu 轮）\n", static_cast<long long>(samples[samples.size() / 2]), samples.size());
    service.cancelInteractive();
}

/**
 * @brief 交互截图把整屏冻帧一起交出去
 * @details 全屏选框层要靠这张整屏原图做静止背景；只交裁片的话，标注层一移动就会重新裁桌面。
 */
TEST_F(CaptureServiceFixture, InteractiveCaptureCarriesTheWholeFrozenScreen)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);
    Outcome           outcome;
    wire(service, outcome);

    captureInteractiveAt(service, QRect{10, 10, 40, 30});

    ASSERT_TRUE(outcome.image.has_value()) << "交互截图没交出成品";
    ASSERT_TRUE(outcome.image->frozenScreen.has_value()) << "交互截图没有把整屏冻帧交出去";
    EXPECT_EQ(outcome.image->frozenScreen->logicalSize, QSize(100, 50));
    EXPECT_EQ(outcome.image->frozenScreen->screenName, QStringLiteral("FakeScreen-1"));
    EXPECT_FALSE(outcome.image->frozenScreen->image.isNull());
    EXPECT_EQ(outcome.image->frozenScreen->logicalRegion, QRect(0, 0, 100, 50));
}

/**
 * @brief 交付后遮罩必须等标注层首帧画完才收
 */
TEST_F(CaptureServiceFixture, HeldOverlayStaysUpUntilReleased)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);
    Outcome           outcome;
    wire(service, outcome);

    service.holdOverlaysAfterDelivery();
    captureInteractiveAt(service, QRect{10, 10, 40, 30});

    EXPECT_TRUE(service.overlayVisibleForTesting()) << "交付后遮罩提前收了";
    service.releaseOverlays();
    EXPECT_FALSE(service.overlayVisibleForTesting()) << "释放后遮罩还压着屏幕";
}

/**
 * @brief 钉住「实时取景 + 标注暂留」的交接：确认时停掉实时取景，交付最后一帧实时帧与整屏冻屏
 */
TEST_F(CaptureServiceFixture, HeldLiveOverlayStopsRefreshingAndDeliversTheLastLiveFrame)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore           settings(m_iniFile);
    FakeCaptureSource       source;
    FakePlatformIntegration fake;
    source.supportsNonBlocking              = true;
    fake.capabilitiesValue.captureExclusion = true;
    CaptureService service(source, settings, fake);
    Outcome        outcome;
    wire(service, outcome);

    service.holdOverlaysAfterDelivery();
    service.startInteractive();
    auto *overlay = findOverlay();
    ASSERT_NE(overlay, nullptr) << "开始框选之后没铺出遮罩";
    ASSERT_TRUE(service.livePreviewActiveForTesting()) << "前置：实时取景没启动";

    source.tryGrabResult = makeFrameWith(QColor(0, 0, 255));
    service.refreshLiveFrames();
    ASSERT_EQ(overlay->backgroundImage().pixelColor(0, 0), QColor(0, 0, 255)) << "前置：实时帧没换到遮罩上";

    dragAndConfirm(*overlay, QPoint{10, 10}, QPoint{30, 20});

    ASSERT_TRUE(outcome.image.has_value()) << "确认后没有交付成品";
    EXPECT_EQ(outcome.image->image.pixelColor(0, 0), QColor(0, 0, 255)) << "成品不是最后一帧实时帧";
    ASSERT_TRUE(outcome.image->frozenScreen.has_value()) << "没有把整屏冻屏交给标注层";
    EXPECT_EQ(outcome.image->frozenScreen->image.pixelColor(0, 0), QColor(0, 0, 255)) << "冻屏不是最后一帧实时帧";
    EXPECT_FALSE(service.livePreviewActiveForTesting()) << "确认后实时取景还在跑，暂留的遮罩会继续变";
    EXPECT_TRUE(service.overlayVisibleForTesting()) << "标注首帧之前遮罩被提前收了";

    const auto grabsBefore = source.tryGrabScreens.size();
    service.refreshLiveFrames();
    EXPECT_EQ(source.tryGrabScreens.size(), grabsBefore) << "暂留期间还能抓到实时帧";

    service.releaseOverlays();
    EXPECT_FALSE(service.overlayVisibleForTesting()) << "释放后遮罩还压着屏幕";
}

/**
 * @brief 不 hold 的普通交付仍要立刻收遮罩
 */
TEST_F(CaptureServiceFixture, DirectDeliveryStillClosesTheOverlayWithoutHold)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，铺不出遮罩";
    }

    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);
    Outcome           outcome;
    wire(service, outcome);

    captureInteractiveAt(service, QRect{10, 10, 40, 30});

    EXPECT_FALSE(service.overlayVisibleForTesting()) << "没有 hold 时遮罩还留着";
}

/**
 * @brief 整屏截图同样带整屏冻帧
 */
TEST_F(CaptureServiceFixture, FullScreenCaptureCarriesTheFrozenScreen)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);
    Outcome           outcome;
    wire(service, outcome);

    service.captureFullScreen();

    ASSERT_TRUE(outcome.image.has_value());
    ASSERT_TRUE(outcome.image->frozenScreen.has_value()) << "整屏截图没有冻屏";
    EXPECT_EQ(outcome.image->frozenScreen->logicalSize, QSize(100, 50));
    EXPECT_EQ(outcome.image->frozenScreen->screenName, QStringLiteral("FakeScreen-1"));
    EXPECT_EQ(outcome.image->frozenScreen->logicalRegion, QRect(0, 0, 100, 50));
}

/**
 * @brief 窗口截图没有整屏冻屏，交付时保持空
 */
TEST_F(CaptureServiceFixture, WindowCaptureHasNoFrozenScreen)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);
    Outcome           outcome;
    wire(service, outcome);

    service.captureWindow(0x1234);

    ASSERT_TRUE(outcome.image.has_value());
    EXPECT_FALSE(outcome.image->frozenScreen.has_value()) << "窗口截图凭空多了整屏冻帧";
}

/**
 * @brief 最近区域截图同样从整屏抓帧裁，带整屏冻帧
 */
TEST_F(CaptureServiceFixture, LastRegionCaptureCarriesTheFrozenScreen)
{
    SettingsStore     settings(m_iniFile);
    FakeCaptureSource source;
    CaptureService    service(source, settings, *platform);
    Outcome           outcome;
    wire(service, outcome);

    GyanisScribe::Core::rememberRegion(settings, GyanisScribe::Core::RegionHistoryEntry{QRect{10, 10, 40, 30}, QStringLiteral("FakeScreen-1")});

    service.captureLastRegion();

    ASSERT_TRUE(outcome.image.has_value()) << "最近区域截图没交出成品";
    ASSERT_TRUE(outcome.image->frozenScreen.has_value()) << "最近区域截图没有整屏冻帧";
    EXPECT_EQ(outcome.image->frozenScreen->logicalSize, QSize(100, 50));
    EXPECT_EQ(outcome.image->frozenScreen->screenName, QStringLiteral("FakeScreen-1"));
}