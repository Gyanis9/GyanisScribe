#include "Gui/Capture/CaptureService.h"

#include "Gui/Capture/CaptureOverlay.h"
#include "Core/Capture/FrameStitch.h"
#include "Core/Capture/IScreenCaptureSource.h"
#include "Gui/Capture/LongCaptureHud.h"
#include "Core/Capture/RegionHistory.h"
#include "Core/Capture/ScreenUtils.h"
#include "Core/Geometry/ContinuousCorner.h"
#include "Base/Logger.h"
#include "Base/Text.h"
#include "Platform/IPlatformIntegration.h"
#include "Core/Settings/ISettingsStore.h"
#include "Core/Settings/SettingsKeys.h"

#include <QGuiApplication>
#include <QScreen>

#include <cmath>
#include <format>

namespace
{
    /// 滚动长截图的取帧节拍，毫秒：比人手滚一格快，又不至于每帧都在同一位置上
    constexpr int kLongCaptureIntervalMs = 250;

    /// 悬停查询的合并窗口，毫秒：比连续两下鼠标移动的间隔长，又不至于让悬停框明显滞后
    constexpr int kHoverQueryCoalesceMs = 40;

    /// 实时取景的刷新节拍，毫秒：30fps；1440p 下单次抓帧约 6ms，留出足够余量给鼠标事件
    constexpr int kLivePreviewIntervalMs = 33;

    /// 连续抓帧失败几次就关掉实时取景：锁屏/拔屏时不该无限重试
    constexpr int kLivePreviewFailureLimit = 3;

    /// 比例锁落盘的那一处：空尺寸＝解开，把配置里这一档清掉（下一次开遮罩就是自由的）
    void rememberAspectRatio(GyanisScribe::Core::ISettingsStore &settings, const QSize &ratio)
    {
        if (const auto stored = settings.setValue(GyanisScribe::Core::kCaptureAspectRatio, QVariant(GyanisScribe::Core::aspectRatioToText(ratio))); !stored)
        {
            GyanisScribe::Base::Logger::warning(std::format("长宽比锁没能记下：{}", stored.error().message));
        }
    }

    /// 长图的逻辑高度上限：接到这里就地收口，免得在一条没有底的页面上把内存吃光
    constexpr int kLongCaptureMaximumLogicalHeight = 40000;

    /// 从整屏帧做一份全屏冻屏：区域按屏内 0,0 记，屏名与 dpr 跟帧走
    GyanisScribe::Base::FrozenScreen frozenScreenOf(const GyanisScribe::Base::CapturedImage &full)
    {
        GyanisScribe::Base::FrozenScreen frozen;
        frozen.image          = full.image;
        frozen.logicalSize    = full.logicalSize;
        frozen.logicalRegion  = QRect{QPoint{0, 0}, full.logicalSize};
        frozen.screenName     = full.screenName;
        frozen.devicePixelRatio = full.devicePixelRatio;
        return frozen;
    }
} // namespace

namespace GyanisScribe::Gui
{

    CaptureService::CaptureService(const Core::IScreenCaptureSource &source, Core::ISettingsStore &settings, const Platform::IPlatformIntegration &integration, QObject *parent) :
        Core::ICaptureService(parent), m_source(source), m_settings(settings), m_integration(integration)
    {
        // 取帧节拍只在这一处接一次：每轮 connect 而收口只 stop 会让第二轮起每个 tick 抓好几帧
        QObject::connect(&m_longTimer, &QTimer::timeout, this, &CaptureService::grabNextLongFrame);

        // 悬停查询走一条合并窗口：鼠标划动时连发的点只查最后一次，不必每个点都跨进程枚举窗口与 UIA
        m_hoverQueryTimer.setSingleShot(true);
        m_hoverQueryTimer.setInterval(kHoverQueryCoalesceMs);
        QObject::connect(&m_hoverQueryTimer, &QTimer::timeout, this, &CaptureService::flushPendingHoverQuery);

        // 实时取景的节拍也只在这一处接一次：精准计时器按 33ms 排，收遮罩时只 stop
        m_liveTimer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&m_liveTimer, &QTimer::timeout, this, &CaptureService::refreshLiveFrames);
    }

    CaptureService::~CaptureService()
    {
        closeOverlays();
        // 析构时还在接：计时器与控制条一起收，别留下一个每 250ms 抓一次屏的孤儿
        m_longTimer.stop();
        m_liveTimer.stop();
        closeLongHud();
    }

    void CaptureService::captureFullScreen(const QString &screenName)
    {
        const auto full = withCursorIfWanted(m_source.grabScreen(screenName));
        if (!full)
        {
            deliver(full);
            return;
        }
        auto frame          = *full;
        frame.frozenScreen = frozenScreenOf(*full);
        deliver(frame);
    }

    void CaptureService::captureRegion(const QRect &logicalRegion, const QString &screenName)
    {
        finishRegion(grabRegionNow(logicalRegion, screenName), logicalRegion);
    }

    void CaptureService::finishRegion(Base::Expected<Base::CapturedImage> frame, const QRect &logicalRegion)
    {
        if (!frame)
        {
            // 抓帧或裁剪失败：原因原样交回，别在这里补一个「按 0 处理」的形状
            deliver(frame);
            return;
        }

        // 圆角截图：成品的一步加工，排在记账之前——切圆失败不该发生，真发生了也没截坏原帧
        if (m_settings.boolValue(Core::kCaptureRoundCorners, Core::kDefaultCaptureRoundCorners))
        {
            // 半径跟着设置那一格走；越界或坏值按默认档继续并记一条中文原因——
            // 一张截好的图不该因为一个几何参数被拒在外面
            const auto stored = m_settings.intValue(Core::kCaptureCornerRadius, Core::kCaptureCornerRadiusDefault);
            const auto parsed = Core::parseCaptureCornerRadius(stored);
            if (!parsed)
            {
                Base::Logger::warning(parsed.error().message);
            }
            const auto logical = parsed.value_or(Core::kCaptureCornerRadiusDefault);
            // 平滑度按逻辑半径取档、掩膜半径按物理像素走：一块 100% 屏与一块 200% 屏上截同样大的一块，
            // 形状不该因为缩放出两个样
            const auto shape = Core::cornerShapeForRadius(static_cast<qreal>(logical));
            frame->image     = Core::roundedCornerImage(frame->image, qRound(logical * frame->devicePixelRatio), shape.smoothing);
        }

        // 选区记账排在成功之后：失败也写就会把用户上次的好选区顶掉
        Core::rememberRegion(m_settings, Core::RegionHistoryEntry{logicalRegion, frame->screenName});

        deliver(frame);
    }

    Base::Expected<Base::CapturedImage> CaptureService::grabRegionNow(const QRect &logicalRegion, const QString &screenName)
    {
        // 指针先画进整帧再裁：选区里带不带指针由选区自己决定，不必裁完再来一次坐标换算
        const auto full = withCursorIfWanted(m_source.grabScreen(screenName));
        if (!full)
        {
            // 整帧都没抓到就谈不上裁剪：原因交回
            return std::unexpected(full.error());
        }

        // 整帧还要留给标注层做全屏冻屏：裁完的成品带着它，标注层不需要再抓一次屏
        auto cropped = Core::cropToLogicalRect(*full, logicalRegion);
        if (cropped)
        {
            cropped->frozenScreen = frozenScreenOf(*full);
        }
        return cropped;
    }

    void CaptureService::captureWindow(quintptr windowHandle)
    {
        // 这一路刻意不合成指针：形状要按窗口左上角换算落点，而抓别人的窗口时那份逻辑几何拿不齐
        deliver(m_source.grabWindow(windowHandle));
    }

    void CaptureService::captureLastRegion()
    {
        const auto history = Core::loadRegionHistory(m_settings);
        if (!history)
        {
            deliver(Base::Expected<Base::CapturedImage>(std::unexpected(history.error())));
            return;
        }
        if (history->empty())
        {
            deliver(Base::Expected<Base::CapturedImage>(
                    std::unexpected(Base::Error{Base::ErrorCode::InvalidArgument, GyanisScribe::Base::uiTextUtf8("没有可复用的上次选区，请先完成一次框选截图或改用区域截图")})));
            return;
        }

        // 「上次区域」取最近那一条：历史里其余几条留给框选态的 R/Shift+R 循环挑
        captureRegion(history->front().region, history->front().screenName);
    }

    void CaptureService::startInteractive()
    {
        beginInteractive(false);
    }

    void CaptureService::startElementPick()
    {
        if (!m_integration.capabilities().uiElements)
        {
            // 认元素靠平台的 UI Automation；给不出时铺一张什么也认不出的遮罩只会让用户以为功能坏了
            deliver(Base::Expected<Base::CapturedImage>(
                    std::unexpected(Base::Error{Base::ErrorCode::PlatformUnsupported, Base::uiTextUtf8("这台平台不支持界面元素拾取：可直接框选目标区域")})));
            return;
        }
        beginInteractive(false, true);
    }

    void CaptureService::startInteractiveWithFrame(const Base::CapturedImage &frame)
    {
        m_cursorOverride.reset();
        closeOverlays();

        // 回溯帧记的是抓帧那一刻的屏名与几何：布局改过之后这块画面已经对不上现在的屏幕，
        // 照旧铺遮罩会让用户以为框到的是眼前这块
        auto *screen = Core::screenByName(frame.screenName);
        if (screen == nullptr || frame.logicalRegion != screen->geometry())
        {
            deliver(Base::Expected<Base::CapturedImage>(std::unexpected(Base::Error{
                    Base::ErrorCode::ScreenUnavailable,
                    Base::uiTextUtf8("屏幕布局已经变了，回溯画面无法继续使用；请重新开启回溯缓冲")})));
            return;
        }

        auto *overlay = new CaptureOverlay(frame.image, frame.logicalRegion, frame.devicePixelRatio, m_settings);
        // 横幅写明这是回看：带得上时刻就一起给，用户才分得清自己看的是历史还是实时
        auto banner = Base::uiText("回溯画面");
        if (frame.capturedAt.isValid())
        {
            banner += QStringLiteral(" · ") + frame.capturedAt.toString(QStringLiteral("HH:mm:ss"));
        }
        overlay->setModeBanner(banner);
        // 不提供窗口候选/元素链、不接悬停查询：当前窗口布局可能已经变了，吸附过去会框错
        overlay->setWindowCandidates({});
        // 缓冲帧本身不含指针，这一轮也没有「含指针」这一档可翻
        overlay->setCursorIncluded(std::nullopt);
        if (const auto ratio = Core::aspectRatioFromText(m_settings.stringValue(Core::kCaptureAspectRatio, QString())); ratio)
        {
            overlay->setLockedAspectRatio(*ratio);
        }
        if (const auto history = Core::loadRegionHistory(m_settings); history)
        {
            overlay->setRegionHistory(Core::regionsOnScreen(*history, screen->name()));
        }

        QObject::connect(overlay, &CaptureOverlay::regionSelected, this,
                         [this, frame](const QRect &region)
                         {
                             if (!m_holdOverlaysAfterDelivery)
                             {
                                 closeOverlays();
                             } else
                             {
                                 // 回溯帧本来就不开实时取景；这里只保持两个暂留分支同形，防止以后接上流式来源时漏停
                                 m_liveTimer.stop();
                             }
                             // 从回溯帧裁：再抓一次屏就把「现在」交出去了，与用户选中的那一帧不是同一张
                             auto cropped = Core::cropToLogicalRect(frame, region);
                             if (!cropped)
                             {
                                 deliver(cropped);
                                 return;
                             }
                             cropped->frozenScreen = frozenScreenOf(frame);
                             finishRegion(std::move(cropped), region);
                         });
        QObject::connect(overlay, &CaptureOverlay::dismissed, this, &CaptureService::cancelInteractive);

        // 槽位照记，但这一轮不取实时帧：回溯帧是历史画面，它就是这一轮的「最新帧」
        m_overlays.push_back(OverlayState{overlay, screen->name(), frame, 0, false, Core::makeFrameFingerprint(frame.image, QString{})});
        overlay->show();
        overlay->activateWindow();
    }

    void CaptureService::startLongCapture()
    {
        beginInteractive(true);
    }

    void CaptureService::beginInteractive(const bool longCapture, const bool elementPick)
    {
        if (m_longActive)
        {
            // 上一轮长截图还在接：再铺一层遮罩会让手里那张接了一半的图既没交也没作废。
            // 这一句把选择权交回给用户——完成或取消，再开始下一次
            deliver(Base::Expected<Base::CapturedImage>(std::unexpected(
                    Base::Error{Base::ErrorCode::InvalidArgument, GyanisScribe::Base::uiTextUtf8("滚动长截图还在接：请先在控制条上点击「完成」或「取消」，再开始下一次截图")})));
            return;
        }

        // 实时取景的四道门：长截图首帧要冻帧、设置里开着、平台能把遮罩排除在捕获之外、来源的 0 超时抓帧不阻塞。
        // 任何一条不满足就整轮按冻帧走：不开表，也一帧都不去抓
        const bool liveRequested = !longCapture && m_settings.boolValue(Core::kCaptureLivePreview, Core::kDefaultCaptureLivePreview) && m_integration.capabilities().captureExclusion
                                   && m_source.supportsNonBlockingGrab();

        closeOverlays();

        // 这一轮的悬停记账到期重来：上一轮问过的点与报过的失败理由都不该带进新一轮
        m_lastElementQuery.reset();
        m_elementFailureReported = false;

        const auto screens = QGuiApplication::screens();
        if (screens.isEmpty())
        {
            deliver(Base::Expected<Base::CapturedImage>(
                    std::unexpected(Base::Error{Base::ErrorCode::ScreenUnavailable, GyanisScribe::Base::uiTextUtf8("进入框选失败：Qt 未报告任何屏幕。请在图形会话中重试")})));
            return;
        }

        // 这一轮是不是元素拾取：遮罩的横幅与悬停查询都按这一位分派，收遮罩时随轮次一起复位
        m_elementPickMode = elementPick;

        // 候选要在这批遮罩建出来之前取：遮罩自己是一层盖住全屏的窗口，取晚了它会被列成第一个候选，
        // 于是每一格悬停都「认出整屏」，点一下就等于截全屏
        const auto candidates = windowCandidates();

        // 历史选区按屏分：遮罩铺在哪块屏，就只把那块屏的几条交给它——
        // R/Shift+R 循环挑的是同屏的几块，别屏的矩形放上来会露出一块越界的框
        auto regionHistory = Core::loadRegionHistory(m_settings);
        if (!regionHistory)
        {
            Base::Logger::warning(std::format("选区历史读不出，这一轮的 R/Shift+R 没有可挑的：{}", regionHistory.error().message));
            regionHistory = std::vector<Core::RegionHistoryEntry>{};
        }

        // 上一轮遮罩里翻出来的那一档不带进这一轮：这一档是一次性的，起点永远是配置
        m_cursorOverride.reset();

        for (auto *screen: screens)
        {
            const auto frame = m_source.grabScreen(screen->name());
            if (!frame)
            {
                // 有一块屏抓不出来就别铺半套遮罩：用户会以为其余那块屏也是可用的
                deliver(frame);
                closeOverlays();
                return;
            }

            // 屏名按值留一份：回调可能在拔屏之后才跑，那时 screen 指向的 QScreen 已经没了
            const QString screenName = screen->name();
            auto         *overlay    = new CaptureOverlay(frame->image, screen->geometry(), screen->devicePixelRatio(), m_settings);
            // 只留与这块屏有交集的那几扇，并裁到屏内：跨屏的窗口截到的就是它在屏上看得见的那部分
            std::vector<QRect> onThisScreen;
            for (const auto &rect: candidates)
            {
                if (const auto clipped = rect.intersected(screen->geometry()); !clipped.isNull() && clipped.width() > 0 && clipped.height() > 0)
                {
                    onThisScreen.push_back(clipped);
                }
            }
            overlay->setWindowCandidates(onThisScreen);
            // 元素模式只改横幅与 `I` 的归属：窗口候选照旧送，认不出元素时就是拖动框选与整窗回退
            overlay->setElementPickMode(elementPick);
            // 只给同屏的几条：R/Shift+R 循环挑的是这块屏上的几块，别屏的矩形放上来会露出一块越界的框
            overlay->setRegionHistory(Core::regionsOnScreen(*regionHistory, screen->name()));
            // 记住的长宽比在开遮罩时装上：上一轮锁着哪一档，这一轮接着锁
            if (const auto ratio = Core::aspectRatioFromText(m_settings.stringValue(Core::kCaptureAspectRatio, QString())); ratio)
            {
                overlay->setLockedAspectRatio(*ratio);
            }
            // 指针这一档：普通截图把配置里那一档送进遮罩（`P` 能在这一轮里翻它）；
            // 滚动长截图送空——按帧接图带指针会把一枚指针复制成一串，那一轮根本不该有这一档
            overlay->setCursorIncluded(longCapture ? std::nullopt : std::optional<bool>{cursorIncludedForThisRound()});
            QObject::connect(overlay, &CaptureOverlay::cursorIncludeChanged, this, [this](const bool included) { setCursorIncludedForRound(included); });
            QObject::connect(overlay, &CaptureOverlay::regionSelected, this,
                             [this, screenName, longCapture, frame](const QRect &region)
                             {
                                 // 先按屏名把这一块的最新帧取出来：槽位在 closeOverlays() 里就清空了
                                 Base::CapturedImage finalFrame = frame ? *frame : Base::CapturedImage{};
                                 for (const auto &state: m_overlays)
                                 {
                                     if (state.screenName == screenName && !state.latest.image.isNull())
                                     {
                                         finalFrame = state.latest;
                                         break;
                                     }
                                 }
                                 if (m_holdOverlaysAfterDelivery)
                                 {
                                     // 标注层要拿同一张冻帧：暂留期间停掉实时取景，遮罩画面不再变
                                     m_liveTimer.stop();
                                     // 已经排队的 timeout 仍会来：槽位不标停，暂留的遮罩就会被再刷一帧
                                     for (auto &state: m_overlays)
                                     {
                                         state.live = false;
                                     }
                                 } else
                                 {
                                     closeOverlays();
                                 }
                                 // 同一层遮罩两条去处：长截图先把这一块当成开头接住，普通截图当场交成品
                                 if (longCapture)
                                 {
                                     // 开头这一帧裁遮罩冻帧，不再现抓：现抓会拍到焦点还没交还、标题栏失活的那一瞬
                                     captureLongRegion(region, screenName, &*frame);
                                     return;
                                 }
                                 // 普通截图从遮罩最新那一帧里裁：实时取景开着时它就是最后一帧实时帧，
                                 // 没开时它仍是铺遮罩之前那张冻帧
                                 const auto full = withCursorIfWanted(Base::Expected<Base::CapturedImage>{finalFrame});
                                 if (!full)
                                 {
                                     deliver(full);
                                     return;
                                 }
                                 auto cropped = Core::cropToLogicalRect(*full, region);
                                 if (!cropped)
                                 {
                                     deliver(cropped);
                                     return;
                                 }
                                 cropped->frozenScreen = frozenScreenOf(*full);
                                 finishRegion(std::move(cropped), region);
                             });
            // 比例锁开/关或换档：落盘的那一处就这一条，锁着的档因此跨轮次记得住
            QObject::connect(overlay, &CaptureOverlay::aspectRatioLockChanged, this, [this](const QSize &ratio) { rememberAspectRatio(m_settings, ratio); });
            QObject::connect(overlay, &CaptureOverlay::dismissed, this, &CaptureService::cancelInteractive);
            // 悬停细分到界面元素：平台没这能力就不接这条线，遮罩照旧只认窗口候选
            if (m_integration.capabilities().uiElements)
            {
                QObject::connect(overlay, &CaptureOverlay::hoverPointChanged, this,
                                 [this, overlay](const QPoint &globalPoint)
                                 {
                                     // 只记最新一点：窗口内前几个点已被后一个覆盖，查它们只是白花跨进程开销
                                     m_pendingHoverOverlay = overlay;
                                     m_pendingHoverPoint   = globalPoint;
                                     if (!m_hoverQueryTimer.isActive())
                                     {
                                         m_hoverQueryTimer.start();
                                     }
                                 });
            }
            // 槽位连同屏名与这一张冻帧一起记：确认时从这里取最新一帧，收遮罩时一起清
            m_overlays.push_back(OverlayState{overlay, screenName, *frame, 0, false, Core::makeFrameFingerprint(frame->image, QString{})});
            overlay->show();
            overlay->activateWindow();
        }

        if (liveRequested)
        {
            // 遮罩是盖满全屏的顶层窗口，不排除就会被自己的下一次抓帧拍进去：下一帧里全是遮罩，
            // 实时取景等于把冻帧一遍遍换回来。任何一张排除失败就整轮回落冻帧，不半开半关
            bool liveReady = true;
            for (auto &state: m_overlays)
            {
                if (const auto excluded = m_integration.excludeWindowFromCapture(static_cast<quintptr>(state.overlay->winId())); !excluded)
                {
                    liveReady = false;
                    Base::Logger::warning(std::format("遮罩没排除在捕获之外，这一轮实时取景回落到冻帧：{}", excluded.error().message));
                    break;
                }
            }
            if (liveReady)
            {
                for (auto &state: m_overlays)
                {
                    state.live = true;
                }
                m_liveTimer.start(kLivePreviewIntervalMs);
            }
        }
    }

    void CaptureService::cancelInteractive()
    {
        // 这一轮按 P 翻出来的指针档跟着本轮作废：下一轮从设置重新算起
        m_cursorOverride.reset();
        const auto hadOverlays = !m_overlays.empty();
        closeOverlays();
        m_holdOverlaysAfterDelivery = false;
        if (hadOverlays)
        {
            emit captureCancelled();
        }
    }

    void CaptureService::setCursorIncludedForRound(const std::optional<bool> included)
    {
        m_cursorOverride = included;
    }

    bool CaptureService::cursorIncludedForThisRound() const
    {
        // 遮罩里翻过一档就以那一档为准（只这一轮）；没有遮罩参与的那几路照旧读设置里那一格
        return m_cursorOverride.value_or(m_settings.boolValue(Core::kCaptureIncludeCursor, Core::kDefaultCaptureIncludeCursor));
    }

    Base::Expected<Base::CapturedImage> CaptureService::withCursorIfWanted(const Base::Expected<Base::CapturedImage> &frame) const
    {
        if (!frame || !cursorIncludedForThisRound())
        {
            return frame;
        }

        // 屏名沿用这一帧自己报回来的那一个：来源按光标选屏时也会把真名写回帧里，两边认的是同一块屏
        const auto sprite = m_source.grabCursor(frame->screenName);
        if (!sprite || sprite->image.isNull())
        {
            // 平台给不出形状（指针隐藏、非 Windows 后端）：说明白这次不含指针，别按「含了」交下去
            Base::Logger::warning(std::format("这一轮要含鼠标指针（设置里那一档，或遮罩上按 P 翻出来的那一档），但这次取不到指针的形状，交出去的图里没有指针"));
            return frame;
        }

        auto result = *frame;
        Core::drawCursorInto(result, *sprite);
        return result;
    }

    void CaptureService::deliver(const Base::Expected<Base::CapturedImage> &result)
    {
        // 这一轮的临时档到此为止：它只属于刚刚那趟遮罩，下一张没有遮罩的截图该回到配置那一档上
        m_cursorOverride.reset();
        if (result)
        {
            Base::Logger::info(std::format("截图完成：{}×{} 像素，逻辑 {}×{}，屏 {}", result->image.width(), result->image.height(), result->logicalSize.width(),
                                           result->logicalSize.height(), result->screenName.toStdString()));
            emit captured(*result);
            return;
        }

        Base::Logger::error(std::format("截图失败：{}", result.error().message));
        emit captureFailed(result.error());
    }

    void CaptureService::closeOverlays()
    {
        // 遮罩都没了就不该再有实时帧：节拍先停，逐张收窗的这段时间里不会再抓屏
        m_liveTimer.stop();
        // 还压着的那一次悬停查询跟着这一轮作废：遮罩都要收了，查出来也没处送
        m_hoverQueryTimer.stop();
        m_pendingHoverOverlay = nullptr;
        m_pendingHoverPoint.reset();
        // 元素模式属这一轮：遮罩收掉之后，下一轮从普通框选起算，除非入口自己再打开它
        m_elementPickMode = false;

        // 逐张收掉并清向量：遮罩是顶层窗口，留着不关就会一直压住屏幕
        for (auto &state: m_overlays)
        {
            if (state.overlay)
            {
                state.overlay->close();
                state.overlay->deleteLater();
            }
        }
        m_overlays.clear();
    }

    void CaptureService::refreshLiveFrames()
    {
        bool anyLive = false;
        for (auto &state: m_overlays)
        {
            if (!state.live || !state.overlay)
            {
                continue;
            }
            const auto frame = m_source.tryGrabScreenNonBlocking(state.screenName);
            if (!frame)
            {
                if (++state.consecutiveFailures >= kLivePreviewFailureLimit)
                {
                    state.live = false;
                    Base::Logger::warning(std::format("实时取景连续 {} 次抓帧失败，这块屏停在最后一帧，实时取景已停止：{}", state.consecutiveFailures, frame.error().message));
                }
                anyLive = anyLive || state.live;
                continue;
            }
            state.consecutiveFailures = 0;
            if (state.latest.image.cacheKey() == frame->image.cacheKey())
            {
                anyLive = true;
                continue;
            }
            // 判「画面变了没」只比 64×36 灰度指纹：整图逐像素在 4K 上一帧 33MB，30fps 就是 2GB/s，全烧在界面线程
            const auto latestFingerprint = Core::makeFrameFingerprint(frame->image, QString{});
            const bool pixelsChanged     = !Core::isSameFrame(state.latestFingerprint, latestFingerprint);
            state.latestFingerprint     = latestFingerprint;
            state.latest                = *frame;
            if (pixelsChanged)
            {
                state.overlay->setLiveBackground(state.latest.image);
            }
            anyLive = true;
        }
        if (!anyLive)
        {
            m_liveTimer.stop();
        }
    }

    bool CaptureService::livePreviewActiveForTesting() const
    {
        return m_liveTimer.isActive();
    }

    void CaptureService::holdOverlaysAfterDelivery()
    {
        m_holdOverlaysAfterDelivery = true;
    }

    void CaptureService::releaseOverlays()
    {
        closeOverlays();
        m_holdOverlaysAfterDelivery = false;
    }

    bool CaptureService::overlayVisibleForTesting() const
    {
        for (const auto &state: m_overlays)
        {
            if (state.overlay && state.overlay->isVisible())
            {
                return true;
            }
        }
        return false;
    }

    void CaptureService::captureLongRegion(const QRect &logicalRegion, const QString &screenName, const Base::CapturedImage *frozenFrame)
    {
        if (m_longActive)
        {
            // 上一轮还开着：先按「用户作废」收掉，让那一次请求也有个可观察的结果，再开这一轮
            cancelLongCapture();
        }

        // 第一帧优先裁遮罩那张冻帧：抓屏紧跟在收遮罩之后，焦点还没交还被截窗口，
        // 现抓的那一帧里标题栏还是失活态，与 250ms 后的实时帧对不上，用户一行没滚就先看到「没有可信的重叠」。
        // 冻帧拍在遮罩铺出来之前，与用户框选时看到的画面同一张；普通截图那条路也是从它裁
        std::optional<Base::CapturedImage> first;
        QString                            resolvedScreenName;
        if (frozenFrame != nullptr && !frozenFrame->image.isNull())
        {
            const auto cropped = Core::cropToLogicalRect(*frozenFrame, logicalRegion);
            if (cropped)
            {
                first              = *cropped;
                resolvedScreenName = frozenFrame->screenName;
            }
        }
        if (!first)
        {
            // 没有可用的冻帧（或冻帧裁不出这块区域）才现抓：至少不把这一轮直接判死
            const auto frame = m_source.grabScreen(screenName);
            if (!frame)
            {
                deliver(frame);
                return;
            }
            const auto cropped = Core::cropToLogicalRect(*frame, logicalRegion);
            if (!cropped)
            {
                deliver(cropped);
                return;
            }
            first              = *cropped;
            resolvedScreenName = frame->screenName;
        }

        m_longStitcher.emplace(first->image);
        m_longImage = *first;
        // 像素交给累加器，这里只留读数和来源：留一份中途还会变的副本就得两处同步
        m_longImage.image = {};
        m_longRegion      = logicalRegion;
        m_longScreenName  = resolvedScreenName;
        m_longActive      = true;

        // 选区同样记进「上次区域」：长截图框出来的那条竖块往往正是下次要复用的那一块
        Core::rememberRegion(m_settings, Core::RegionHistoryEntry{logicalRegion, m_longScreenName});

        auto *hud = new LongCaptureHud{};
        QObject::connect(hud, &LongCaptureHud::finished, this, &CaptureService::finishLongCapture);
        QObject::connect(hud, &LongCaptureHud::cancelled, this, &CaptureService::cancelLongCapture);
        m_longHud = QPointer<LongCaptureHud>(hud);
        hud->show();
        // 控制条是顶层置顶窗，不排除就会被后面的抓帧接进长图，在成品里留下一条重复的控制条
        if (const auto excluded = m_integration.excludeWindowFromCapture(static_cast<quintptr>(hud->winId())); !excluded)
        {
            Base::Logger::warning(std::format("长截图控制条没排除在捕获之外，成品里可能留下控制条：{}", excluded.error().message));
        }
        placeLongHud();
        hud->setReadout(longReadout(true));

        // timeout 的连接在构造时接好：这里只负责起表，收口只 stop
        m_longTimer.start(kLongCaptureIntervalMs);
    }

    void CaptureService::grabNextLongFrame()
    {
        if (!m_longActive || !m_longStitcher)
        {
            return;
        }

        const auto frame = m_source.grabScreen(m_longScreenName);
        if (!frame)
        {
            stopLongRound();
            deliver(frame);
            return;
        }

        const auto cropped = Core::cropToLogicalRect(*frame, m_longRegion);
        if (!cropped)
        {
            stopLongRound();
            deliver(cropped);
            return;
        }

        const int  before   = m_longStitcher->pixelHeight();
        const auto appended = m_longStitcher->append(cropped->image);
        if (!appended)
        {
            stopLongRound();
            deliver(Base::Expected<Base::CapturedImage>(std::unexpected(appended.error())));
            return;
        }

        const bool grew = m_longStitcher->pixelHeight() > before;
        // 逻辑高度按缩放因子反算：宽没变，高是像素除以比例；向下取整会让读数比实际少一格
        m_longImage.logicalSize = QSize{m_longImage.logicalSize.width(), static_cast<int>(std::lround(m_longStitcher->pixelHeight() / m_longImage.devicePixelRatio))};

        if (m_longHud)
        {
            m_longHud->setReadout(longReadout(grew));
        }
        if (m_longImage.logicalSize.height() >= kLongCaptureMaximumLogicalHeight)
        {
            Base::Logger::warning(std::format("长截图接到逻辑高度 {} 的上限，就地收口", m_longImage.logicalSize.height()));
            finishLongCapture();
        }
    }

    void CaptureService::finishLongCapture()
    {
        if (!m_longActive || !m_longStitcher)
        {
            return;
        }
        // 快照先取走：stopLongRound() 会把累加器连同它那块缓冲一起放掉
        const auto snapshot = m_longStitcher->snapshot();
        if (snapshot.isNull())
        {
            // 首帧非空却开不出缓冲时累加器一行都没有：收口也只能报内存不够，不能交一张空图
            stopLongRound();
            deliver(Base::Expected<Base::CapturedImage>(std::unexpected(Core::stitchOutOfMemoryError())));
            m_longImage = {};
            return;
        }
        m_longImage.image = snapshot;
        stopLongRound();

        // 交出去的形状与一次普通截图完全一样：后续去向不需要知道这是接出来的
        deliver(Base::Expected<Base::CapturedImage>(m_longImage));
        m_longImage = {};
    }

    void CaptureService::cancelLongCapture()
    {
        if (!m_longActive)
        {
            return;
        }
        m_longActive = false;
        stopLongRound();
        m_longImage = {};
        emit captureCancelled();
    }

    void CaptureService::stopLongRound()
    {
        m_longTimer.stop();
        closeLongHud();
        // 三条出口（完成、取消、接不上）都收在这里：这一位不翻，之后的每一次调用还会去抓一帧
        m_longActive = false;
        // 累加器与它那几兆缓冲一并放掉，下一轮从新的首帧重新长长
        m_longStitcher.reset();
    }

    int CaptureService::longTimerConsumerCountForTesting() const
    {
        return m_longTimer.receivers(SIGNAL(timeout()));
    }

    void CaptureService::closeLongHud()
    {
        if (m_longHud)
        {
            m_longHud->close();
            m_longHud->deleteLater();
        }
    }

    void CaptureService::placeLongHud()
    {
        if (m_longHud == nullptr)
        {
            return;
        }

        const QScreen *screen = nullptr;
        for (auto *candidate: QGuiApplication::screens())
        {
            if (candidate->name() == m_longScreenName)
            {
                screen = candidate;
                break;
            }
        }
        if (screen == nullptr)
        {
            // 名字对不上（多半是这一轮之间拔了屏）：摆不了位也要能收口，控制条留在原地由用户关掉
            Base::Logger::warning(std::format("长截图没找到那块屏 {}，控制条摆在原处", m_longScreenName.toStdString()));
            return;
        }

        const auto regionGlobal = m_longRegion.translated(screen->geometry().topLeft());
        m_longHud->setGeometry(LongCaptureHud::positionFor(regionGlobal, screen->availableGeometry(), m_longHud->preferredHudSize()));
    }

    QString CaptureService::longReadout(const bool grew) const
    {
        const auto height = m_longImage.logicalSize.height();
        if (!grew)
        {
            return QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("已接 {} 像素高：本段与上一段相同，请向下滚动少许后继续拼接"), height).c_str());
        }
        return QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("已接 {} 像素高"), height).c_str());
    }

    std::vector<QRect> CaptureService::windowCandidates() const
    {
        if (!m_integration.capabilities().windowEnumeration)
        {
            // 平台给不出候选就不是「少一个悬停认窗」，别的照常：这里不报错也不拦框选
            return {};
        }

        const auto windows = m_integration.screenWindows();
        if (!windows)
        {
            Base::Logger::warning(std::format("框选时没拿到窗口候选，这一轮只做手动框选：{}", windows.error().message));
            return {};
        }

        // 排除清单按进程的可执行文件名比：被排掉的那些连高亮都不出现，悬停就落回手动框选
        // （清单每取一次读一遍：这一格改完下一次截图就生效，不必重开程序）
        const auto excludes = Core::parseProcessExcludes(m_settings.stringValue(Core::kCaptureDetectionExcludes, QString{}));

        std::vector<QRect> rects;
        rects.reserve(windows->size());
        for (const auto &window: *windows)
        {
            if (Core::isExcludedProcess(window.processName, excludes))
            {
                continue;
            }
            rects.push_back(window.logicalGlobal);
        }
        return rects;
    }

    void CaptureService::flushPendingHoverQuery()
    {
        const auto overlay    = m_pendingHoverOverlay;
        const auto point      = m_pendingHoverPoint;
        m_pendingHoverOverlay = nullptr;
        m_pendingHoverPoint.reset();
        if (!point)
        {
            return;
        }
        if (overlay == nullptr)
        {
            // 遮罩在窗口内被销毁了：这一批没有收件人，丢掉而不是往已经没了的窗口上写结果
            return;
        }
        queryElementChain(overlay, *point);
    }

    void CaptureService::queryElementChain(CaptureOverlay *overlay, const QPoint &globalLogicalPoint)
    {
        // 光标可以连着两次落在同一格上（进遮罩的那一下、按下前的微动），同一格不重复问：
        // 每次问都是一串跨进程调用，答案还一模一样
        if (m_lastElementQuery && *m_lastElementQuery == globalLogicalPoint)
        {
            return;
        }
        m_lastElementQuery = globalLogicalPoint;

        if (m_elementPickMode)
        {
            // 元素拾取先要带描述的链：横幅与 `I` 的上下文只从这里来。描述拿不到或是空链时
            // 不挡框选，往下一步取矩形链——矩形链认得出元素边界，只是没有名字可显示
            const auto described = m_integration.uiElementChainAtPoint(globalLogicalPoint, overlayHandles());
            if (described && !described->empty())
            {
                overlay->setElementChain(*described);
                return;
            }
            if (!described && !m_elementFailureReported)
            {
                m_elementFailureReported = true;
                Base::Logger::warning(std::format("元素拾取没拿到带描述的界面元素，这一轮退回矩形链与整窗候选：{}", described.error().message));
            }
        }

        const auto chain = m_integration.elementChainAtPoint(globalLogicalPoint, overlayHandles());
        if (chain)
        {
            overlay->setElementChain(*chain);
            return;
        }

        // 问不出来就退回只认窗口，别把上一次的链留在屏幕上装作还认得：那个框已经不对应光标下的东西了
        overlay->setElementChain(std::vector<QRect>{});
        if (m_elementFailureReported)
        {
            return;
        }
        m_elementFailureReported = true;
        Base::Logger::warning(std::format("认不出光标下的界面元素，这一轮退回只认整扇窗口：{}", chain.error().message));
    }

    std::vector<quintptr> CaptureService::overlayHandles() const
    {
        std::vector<quintptr> handles;
        handles.reserve(m_overlays.size());
        for (const auto &state: m_overlays)
        {
            if (state.overlay)
            {
                // winId() 对已 show 的窗口不会新建原生窗口，只是把句柄取出来
                handles.push_back(static_cast<quintptr>(state.overlay->winId()));
            }
        }
        return handles;
    }

} // namespace GyanisScribe::Gui
