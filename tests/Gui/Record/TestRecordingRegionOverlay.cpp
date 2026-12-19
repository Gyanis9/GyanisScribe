#include "Gui/Record/RecordingRegionOverlay.h"

#include "Core/Capture/IScreenCaptureSource.h"
#include "Core/Capture/ScreenUtils.h"
#include "Core/Record/RecorderConfig.h"
#include "Platform/IPlatformIntegration.h"
#include "Platform/PlatformCapabilities.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QColor>
#include <QEvent>
#include <QFocusEvent>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>

#include <memory>
#include <vector>

using GyanisScribe::Base::CapturedImage;
using GyanisScribe::Base::Error;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Base::Expected;
using GyanisScribe::Core::dragRegionByGrip;
using GyanisScribe::Core::IScreenCaptureSource;
using GyanisScribe::Core::RecordMode;
using GyanisScribe::Core::SelectionGrip;
using GyanisScribe::Gui::RecordingRegionOverlay;
using GyanisScribe::Platform::ForegroundWindow;
using GyanisScribe::Platform::IHotkeyBackend;
using GyanisScribe::Platform::IPlatformIntegration;
using GyanisScribe::Platform::PlatformCapabilities;
using GyanisScribe::Platform::ScreenWindow;

namespace
{
    std::unique_ptr<QApplication> application;

    /**
     * @brief 替身取帧源：只回一张固定颜色的假帧，并记下抓了几次
     * @details 区域选择遮罩只把帧当底图用，真去读桌面反而让用例依赖桌面上有什么；
     *          而「排除失败就不许抓帧」那条只能靠调用次数钉住。
     */
    class OverlayScreenSource final : public IScreenCaptureSource
    {
    public:
        bool        nonBlockingSupported = true; ///< 这个来源会不会真非阻塞取帧
        mutable int nonBlockingCalls     = 0;     ///< 非阻塞抓帧被调了几次
        mutable int blockingCalls        = 0;     ///< 阻塞抓帧被调了几次
        QColor      frameColor{32, 32, 32};        ///< 当前这几拍抓到的画面是什么颜色
        mutable int failNonBlockingRemaining = 0; ///< 接下来几拍非阻塞抓帧要报失败

        [[nodiscard]] Expected<CapturedImage> grabScreen(const QString &screenName) const override
        {
            ++blockingCalls;
            return frame(screenName);
        }

        [[nodiscard]] Expected<CapturedImage> grabWindow(quintptr windowHandle) const override
        {
            static_cast<void>(windowHandle);
            return frame(QStringLiteral("screen0"));
        }

        [[nodiscard]] bool supportsNonBlockingGrab() const noexcept override
        {
            return nonBlockingSupported;
        }

        [[nodiscard]] Expected<CapturedImage> tryGrabScreenNonBlocking(const QString &screenName) const override
        {
            ++nonBlockingCalls;
            if (failNonBlockingRemaining > 0)
            {
                --failNonBlockingRemaining;
                return std::unexpected(Error{ErrorCode::ScreenUnavailable, "替身：这一拍取不到帧"});
            }
            return frame(screenName);
        }

    private:
        [[nodiscard]] CapturedImage frame(const QString &screenName) const
        {
            QImage image{200, 120, QImage::Format_ARGB32_Premultiplied};
            image.fill(frameColor);
            return CapturedImage{image, QSize{200, 120}, 1.0, screenName};
        }
    };

    /**
     * @brief 替身平台：只回答「能不能把窗口排除在捕获之外」这一件事
     * @details 遮罩问平台的也就这一件；真平台在没合成器 / 没权限的机器上答不出来，
     *          而这里的两种答案都要能被用例挑。
     */
    class OverlayPlatform final : public IPlatformIntegration
    {
    public:
        explicit OverlayPlatform(bool works = true) : exclusionWorks(works)
        {
        }

        [[nodiscard]] PlatformCapabilities capabilities() const noexcept override
        {
            PlatformCapabilities capabilities;
            capabilities.captureExclusion = exclusionWorks;
            return capabilities;
        }

        [[nodiscard]] QString displayName() const override
        {
            return QStringLiteral("替身");
        }

        [[nodiscard]] std::unique_ptr<IHotkeyBackend> createHotkeyBackend() override
        {
            return nullptr;
        }

        [[nodiscard]] Expected<ForegroundWindow> foregroundWindow() const override
        {
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "替身不给前台窗口"});
        }

        [[nodiscard]] Expected<bool> autostartEnabled() const override
        {
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "替身不管自启"});
        }

        [[nodiscard]] Expected<void> setAutostart(bool enabled) override
        {
            static_cast<void>(enabled);
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "替身不管自启"});
        }

        [[nodiscard]] Expected<std::vector<ScreenWindow>> screenWindows() const override
        {
            return std::vector<ScreenWindow>{};
        }

        [[nodiscard]] Expected<void> excludeWindowFromCapture(quintptr windowHandle) const override
        {
            ++excludeCalls;
            lastExcludedWindow = windowHandle;
            if (!exclusionWorks)
            {
                return std::unexpected(Error{ErrorCode::PlatformUnsupported, "替身不排除窗口"});
            }
            return {};
        }

        [[nodiscard]] Expected<std::vector<QRect>> elementChainAtPoint(const QPoint &globalLogicalPoint,
                                                                      const std::vector<quintptr> &excludeWindowHandles) const override
        {
            static_cast<void>(globalLogicalPoint);
            static_cast<void>(excludeWindowHandles);
            return std::vector<QRect>{};
        }

        bool exclusionWorks;                    ///< 平台排不排除得了遮罩自己
        mutable int  excludeCalls        = 0;   ///< 被要求排除过几次
        mutable quintptr lastExcludedWindow = 0; ///< 最近一次被要求排除的窗口句柄
    };

    class RecordingRegionOverlayFixture : public ::testing::Test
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
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }

        /// 用例一律按 400×300 的一块屏摆遮罩：换算全在这块读边上，尺寸固定才好算期望值
        [[nodiscard]] static QRect screenRect()
        {
            return QRect{QPoint{0, 0}, QSize{400, 300}};
        }

        [[nodiscard]] std::unique_ptr<RecordingRegionOverlay> makeOverlay(const IScreenCaptureSource &source,
                                                                          const IPlatformIntegration &integration) const
        {
            auto overlay = std::make_unique<RecordingRegionOverlay>(source, integration, QStringLiteral("screen0"), screenRect(), 1.0);
            // 遮罩真弹出实体窗会闪一下桌面；WA_DontShowOnScreen 让 show() 只走事件不建原生窗
            overlay->setAttribute(Qt::WA_DontShowOnScreen);
            return overlay;
        }

        /// 报一次左键按下：位置既当窗口内坐标也当全局坐标，遮罩只用前者
        static void pressAt(QWidget &overlay, const QPoint &point)
        {
            QMouseEvent press{QEvent::MouseButtonPress, QPointF{point}, QPointF{point}, Qt::LeftButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
            QApplication::sendEvent(&overlay, &press);
        }

        /// 报一次按住左键的移动：buttons 里不带左键，遮罩会把它当成纯悬停
        static void moveWhileHolding(QWidget &overlay, const QPoint &point)
        {
            QMouseEvent move{QEvent::MouseMove, QPointF{point}, QPointF{point}, Qt::NoButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
            QApplication::sendEvent(&overlay, &move);
        }

        /// 报一次左键松开
        static void releaseAt(QWidget &overlay, const QPoint &point)
        {
            QMouseEvent release{QEvent::MouseButtonRelease, QPointF{point}, QPointF{point}, Qt::LeftButton, Qt::NoButton, Qt::KeyboardModifiers{}};
            QApplication::sendEvent(&overlay, &release);
        }

        /// 报一次不带任何按键的移动：只有悬停，不该再改选区
        static void hoverWithoutButtons(QWidget &overlay, const QPoint &point)
        {
            QMouseEvent move{QEvent::MouseMove, QPointF{point}, QPointF{point}, Qt::NoButton, Qt::NoButton, Qt::KeyboardModifiers{}};
            QApplication::sendEvent(&overlay, &move);
        }
    };

    /**
     * @brief 空白选区上拖一把要拖出一块真区域
     * @details 拖完松手如果还是零大小，录屏就拿到一个 0×0 的矩形——用户看到的是一片空白帧。
     */
    TEST_F(RecordingRegionOverlayFixture, DraggingFromAnEmptySelectionProducesANonEmptyRegion)
    {
        OverlayScreenSource source;
        OverlayPlatform     platform;
        const auto          overlay = makeOverlay(source, platform);

        pressAt(*overlay, QPoint{20, 20});
        moveWhileHolding(*overlay, QPoint{120, 80});
        releaseAt(*overlay, QPoint{120, 80});

        const QRect region = overlay->selectedRegion();
        const QRect bounds{QPoint{0, 0}, overlay->size()};
        EXPECT_FALSE(region.isEmpty()) << "拖完松手没框出区域，录屏就只剩一个零大小的矩形";
        EXPECT_TRUE(bounds.contains(region)) << "框出来的区域越过了遮罩自己的边界";
    }

    /**
     * @brief 交进来的初始选区要夹在遮罩里
     * @details 上次留下的选区或跨屏的选区可能一半在屏幕外，
     *          不夹的话录屏后端会拿到负坐标或越界宽高，录出来的区域跟遮罩上看到的不是一块。
     */
    TEST_F(RecordingRegionOverlayFixture, SetInitialRegionIsClampedInsideTheScreen)
    {
        OverlayScreenSource source;
        OverlayPlatform     platform;
        const auto          overlay = makeOverlay(source, platform);

        overlay->setInitialRegion(QRect{-50, -50, 100, 100});

        // 直接钉住夹完的那一块：{-50,-50,100,100} 与屏幕相交就是 0,0 起 50×50。
        // 只写「在界内」是不够的——空矩形也在界内，参数被整个忽略时照样能过。
        EXPECT_EQ(overlay->selectedRegion(), QRect(0, 0, 50, 50))
            << "初始选区没按与屏幕的交集夹回来，录屏拿到的区域和遮罩上看到的不是一块";
    }

    /**
     * @brief 抓右下角拖动要跟共用几何算法算出来的结果一模一样
     * @details 遮罩和截图那边必须对同一个手势头算出同一块区域，
     *          各写一套就会「截图时抓到这块、录屏时抓到旁边那块」。
     */
    TEST_F(RecordingRegionOverlayFixture, GripDragMatchesDragRegionByGrip)
    {
        OverlayScreenSource source;
        OverlayPlatform     platform;
        const auto          overlay = makeOverlay(source, platform);

        overlay->setInitialRegion(QRect{20, 20, 100, 60});
        const QRect  before   = overlay->selectedRegion();
        const QPoint corner   = before.bottomRight();
        const QRect  bounds{QPoint{0, 0}, overlay->size()};
        const QPoint step{10, 10};

        pressAt(*overlay, corner);
        moveWhileHolding(*overlay, corner + step);
        releaseAt(*overlay, corner + step);

        EXPECT_EQ(overlay->selectedRegion(), dragRegionByGrip(before, SelectionGrip::BottomRight, step, bounds))
            << "拖边角的换算没跟截图那边共用一套，选区跟鼠标对不上";
    }

    /**
     * @brief 拖到屏幕外面，选区仍要留在遮罩里
     * @details 松手时鼠标往往已经在屏幕外（比如窗外那一片），
     *          不夹的话区域带负坐标，录屏后端直接把这一轮判成失败。
     */
    TEST_F(RecordingRegionOverlayFixture, DraggingOutsideTheScreenStaysInsideTheOverlay)
    {
        OverlayScreenSource source;
        OverlayPlatform     platform;
        const auto          overlay = makeOverlay(source, platform);

        pressAt(*overlay, QPoint{10, 10});
        moveWhileHolding(*overlay, QPoint{-500, -500});
        releaseAt(*overlay, QPoint{-500, -500});

        const QRect region = overlay->selectedRegion();
        const QRect bounds{QPoint{0, 0}, overlay->size()};
        EXPECT_TRUE(bounds.contains(region)) << "拖出屏幕外之后选区跟着跑到屏幕外面去了";
    }

    /**
     * @brief 按一次 Esc 只报一次「取消」
     * @details 报两次会让录制协调器把同一轮取消走两遍（第二条 toast、第二次回滚设置）；
     *          一次都不报则是遮罩关不掉，用户只能强杀。
     */
    TEST_F(RecordingRegionOverlayFixture, EscapeEmitsDismissedExactlyOnce)
    {
        OverlayScreenSource source;
        OverlayPlatform     platform;
        const auto          overlay = makeOverlay(source, platform);

        int dismissCount = 0;
        QObject::connect(overlay.get(), &RecordingRegionOverlay::dismissed, overlay.get(), [&dismissCount]() { ++dismissCount; });

        QKeyEvent escape{QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier};
        QApplication::sendEvent(overlay.get(), &escape);

        EXPECT_EQ(dismissCount, 1) << "按一次 Esc 没恰好报出一次取消";
    }

    /**
     * @brief 整屏模式不得动已选的区域
     * @details 用户在区域模式里已经框好一块，临时切整屏再看一眼就回来；
     *          切过去把选区清了，切回来就得重框一遍。
     */
    TEST_F(RecordingRegionOverlayFixture, FullScreenModeKeepsTheRegionAndBackAgain)
    {
        OverlayScreenSource source;
        OverlayPlatform     platform;
        const auto          overlay = makeOverlay(source, platform);

        overlay->setInitialRegion(QRect{40, 40, 160, 90});
        const QRect saved = overlay->selectedRegion();

        overlay->setMode(RecordMode::FullScreen);
        EXPECT_EQ(overlay->mode(), RecordMode::FullScreen);
        EXPECT_EQ(overlay->selectedRegion(), saved) << "切到整屏模式把已选的区域清掉了";

        // 整屏模式屏幕上没有选区框，拖拽改的是看不见的东西：必须一点不动
        pressAt(*overlay, QPoint{60, 60});
        moveWhileHolding(*overlay, QPoint{260, 200});
        releaseAt(*overlay, QPoint{260, 200});
        EXPECT_EQ(overlay->selectedRegion(), saved) << "整屏模式下拖拽偷偷改了选区，切回区域模式会看到一块没框过的地方";

        overlay->setMode(RecordMode::Region);
        EXPECT_EQ(overlay->mode(), RecordMode::Region);
        EXPECT_EQ(overlay->selectedRegion(), saved) << "切回区域模式没恢复原来的选区";
    }

    /**
     * @brief 排除不了遮罩自己就不许抓帧，但框选还得能用
     * @details 遮罩没被排除在捕获之外还去实时抓帧，录出来的画面里会出现遮罩自己，
     *          镜中镜套一层；而放弃实时取景之后如果连框选都废了，用户就没法开录。
     */
    TEST_F(RecordingRegionOverlayFixture, FailedExclusionSkipsLivePreviewButKeepsInteraction)
    {
        OverlayScreenSource source;
        OverlayPlatform     platform{false};
        const auto          overlay = makeOverlay(source, platform);

        overlay->show();
        QCoreApplication::processEvents();

        EXPECT_FALSE(overlay->isLivePreviewRunningForTesting()) << "排除失败还在按 33ms 抓帧，遮罩自己会被录进画面";
        EXPECT_EQ(source.nonBlockingCalls, 0) << "排除失败仍然去调了非阻塞抓帧";
        EXPECT_EQ(source.blockingCalls, 1) << "放弃实时取景之后连一张静帧都没取，遮罩底下会是一片纯黑而不是屏幕";

        pressAt(*overlay, QPoint{30, 30});
        moveWhileHolding(*overlay, QPoint{130, 110});
        releaseAt(*overlay, QPoint{130, 110});

        const QRect region = overlay->selectedRegion();
        const QRect bounds{QPoint{0, 0}, overlay->size()};
        EXPECT_FALSE(region.isEmpty()) << "没有实时取景之后连框选也废了";
        EXPECT_TRUE(bounds.contains(region)) << "框出来的区域越过了遮罩自己的边界";
    }

    /**
     * @brief 排除得掉自己、且取帧源真能非阻塞取帧时，实时取景要跑起来
     * @details 这两条都成立才允许实时：缺了前一格，底图里套着遮罩自己；
     *          缺了后一格，每一跳都退化成阻塞抓屏，框选时鼠标一顿一顿的。
     *          这是唯一的正路，没有它，启停条件无论怎么写都测不出来。
     */
    TEST_F(RecordingRegionOverlayFixture, LivePreviewRunsWhenExclusionAndNonBlockingGrabBothWork)
    {
        OverlayScreenSource source;
        source.nonBlockingSupported = true;
        OverlayPlatform platform{true};
        const auto      overlay = makeOverlay(source, platform);

        overlay->show();
        QCoreApplication::processEvents();

        EXPECT_EQ(platform.excludeCalls, 1) << "遮罩没去要求把自己排除在捕获之外";
        EXPECT_TRUE(overlay->isLivePreviewRunningForTesting()) << "两条前提都成立却没开实时取景，用户看到的是静止的旧画面";
    }

    /**
     * @brief 取帧源不会非阻塞取帧时，宁可用一张静帧也不许开实时
     * @details 默认的 tryGrabScreenNonBlocking 会退回阻塞的 grabScreen；
     *          区域选择期间每 33ms 在界面线程上做一次几十毫秒的阻塞抓屏，拖框会卡成幻灯片。
     *          所以此时连一次非阻塞抓帧都不该发起，静帧只取一张。
     */
    TEST_F(RecordingRegionOverlayFixture, BlockingOnlySourceSkipsLivePreviewAndTakesOneStaticFrame)
    {
        OverlayScreenSource source;
        source.nonBlockingSupported = false;
        OverlayPlatform platform{true};
        const auto      overlay = makeOverlay(source, platform);

        overlay->show();
        QCoreApplication::processEvents();

        EXPECT_FALSE(overlay->isLivePreviewRunningForTesting()) << "取帧源只能阻塞抓屏，却还是开了 33ms 实时取景";
        EXPECT_EQ(source.nonBlockingCalls, 0) << "明知会退化成阻塞抓屏，还去调了非阻塞抓帧";
        EXPECT_EQ(source.blockingCalls, 1) << "放弃实时取景时没取那张唯一的静帧，底图是一片纯黑";
    }

    /**
     * @brief 画面没变就不换底图；变了才换
     * @details 33ms 一跳整窗重画在静止桌面上纯属白烧；判同靠指纹，改了颜色必须认出来。
     */
    TEST_F(RecordingRegionOverlayFixture, UnchangedFramesSkipBackdropReplacementUntilTheDesktopChanges)
    {
        OverlayScreenSource source;
        OverlayPlatform     platform{true};
        const auto          overlay = makeOverlay(source, platform);

        overlay->show();
        QCoreApplication::processEvents();
        overlay->refreshLivePreviewForTesting();
        const quint64 adoptedAfterFirst = overlay->adoptedFrameCountForTesting();
        const int     callsAfterFirst  = source.nonBlockingCalls;

        for (int i = 0; i < 3; ++i)
            overlay->refreshLivePreviewForTesting();
        EXPECT_EQ(source.nonBlockingCalls, callsAfterFirst + 3) << "指纹判同之前没去抓帧，变的画面会漏掉";
        EXPECT_EQ(overlay->adoptedFrameCountForTesting(), adoptedAfterFirst) << "画面没变仍然每跳替换底图并重绘";

        source.frameColor = QColor{200, 60, 60};
        overlay->refreshLivePreviewForTesting();
        EXPECT_EQ(overlay->adoptedFrameCountForTesting(), adoptedAfterFirst + 1) << "画面变了却没换上新的一帧";
        ASSERT_FALSE(overlay->backdropForTesting().isNull());
        EXPECT_EQ(overlay->backdropForTesting().pixelColor(0, 0), (QColor{200, 60, 60})) << "换了指纹却没把新画面铺到底图上";
    }

    /**
     * @brief 连续抓帧失败到上限就停表；重新显示要恢复取景
     * @details 捕获失效时 33ms 空转白烧；但屏幕回来后不能一停到死。
     */
    TEST_F(RecordingRegionOverlayFixture, ConsecutiveGrabFailuresStopTheTimerAndShowingAgainRecovers)
    {
        OverlayScreenSource source;
        OverlayPlatform     platform{true};
        const auto          overlay = makeOverlay(source, platform);

        overlay->show();
        QCoreApplication::processEvents();
        overlay->refreshLivePreviewForTesting();
        const quint64 adoptedBeforeFailures = overlay->adoptedFrameCountForTesting();
        const QImage  lastGoodBackdrop      = overlay->backdropForTesting();

        source.failNonBlockingRemaining = GyanisScribe::Gui::kRegionPreviewFailureLimit;
        for (int i = 0; i < GyanisScribe::Gui::kRegionPreviewFailureLimit; ++i)
        {
            overlay->refreshLivePreviewForTesting();
            if (i + 1 < GyanisScribe::Gui::kRegionPreviewFailureLimit)
                EXPECT_TRUE(overlay->isLivePreviewRunningForTesting()) << "还没到失败上限就提前停表了";
        }
        EXPECT_FALSE(overlay->isLivePreviewRunningForTesting()) << "连续抓帧失败到上限仍每 33ms 空转";
        EXPECT_EQ(overlay->adoptedFrameCountForTesting(), adoptedBeforeFailures) << "失败帧不该覆盖上一张底图";
        EXPECT_EQ(overlay->backdropForTesting(), lastGoodBackdrop) << "失败期间底图被动了";

        overlay->hide();
        source.frameColor = QColor{60, 200, 60};
        overlay->show();
        QCoreApplication::processEvents();
        EXPECT_TRUE(overlay->isLivePreviewRunningForTesting()) << "重新显示没有恢复实时取景";
        overlay->refreshLivePreviewForTesting();
        EXPECT_EQ(overlay->adoptedFrameCountForTesting(), adoptedBeforeFailures + 1) << "恢复之后第一张新画面没被采纳";
        EXPECT_EQ(overlay->backdropForTesting().pixelColor(0, 0), (QColor{60, 200, 60}));
    }

    /**
     * @brief 起新块途中窗口失活，之后的悬停移动不能接着改选区
     * @details 失活收不到松手；不取消的话鼠标一飘过就按旧锚点接着拉。
     */
    TEST_F(RecordingRegionOverlayFixture, WindowDeactivateStopsAnInProgressBoxDrag)
    {
        OverlayScreenSource source;
        OverlayPlatform     platform{true};
        const auto          overlay = makeOverlay(source, platform);

        pressAt(*overlay, QPoint{20, 20});
        moveWhileHolding(*overlay, QPoint{120, 80});
        const QRect duringDrag = overlay->selectedRegion();
        ASSERT_FALSE(duringDrag.isEmpty());

        QEvent deactivate{QEvent::WindowDeactivate};
        QApplication::sendEvent(overlay.get(), &deactivate);
        hoverWithoutButtons(*overlay, QPoint{300, 200});
        EXPECT_EQ(overlay->selectedRegion(), duringDrag) << "失活后无按键移动仍按旧锚点改选区";
    }

    /**
     * @brief 拉把手途中焦点离开，之后的悬停移动不能接着改选区，已拉到的位置保留
     */
    TEST_F(RecordingRegionOverlayFixture, FocusOutStopsAnInProgressGripDrag)
    {
        OverlayScreenSource source;
        OverlayPlatform     platform{true};
        const auto          overlay = makeOverlay(source, platform);

        overlay->setInitialRegion(QRect{20, 20, 100, 60});
        const QPoint corner = overlay->selectedRegion().bottomRight();
        pressAt(*overlay, corner);
        moveWhileHolding(*overlay, corner + QPoint{10, 10});
        const QRect duringDrag = overlay->selectedRegion();

        QFocusEvent focusOut{QEvent::FocusOut};
        QApplication::sendEvent(overlay.get(), &focusOut);
        hoverWithoutButtons(*overlay, corner + QPoint{40, 40});
        EXPECT_EQ(overlay->selectedRegion(), duringDrag) << "焦点离开后无按键移动仍按旧起点改选区";
    }

    /**
     * @brief 没收到松手就来了无按键移动，同样只当悬停
     */
    TEST_F(RecordingRegionOverlayFixture, NoButtonMoveAloneCancelsAnInProgressDrag)
    {
        OverlayScreenSource source;
        OverlayPlatform     platform{true};
        const auto          overlay = makeOverlay(source, platform);

        pressAt(*overlay, QPoint{20, 20});
        moveWhileHolding(*overlay, QPoint{120, 80});
        const QRect duringDrag = overlay->selectedRegion();

        hoverWithoutButtons(*overlay, QPoint{300, 200});
        EXPECT_EQ(overlay->selectedRegion(), duringDrag) << "无按键移动被当成了拖拽";
    }
} // namespace
