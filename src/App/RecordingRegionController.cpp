/**
 * @file RecordingRegionController.cpp
 * @brief 录屏选区控制器的实现：读档、造层、写回、起录
 * @author Gyanis
 * @date 2026-11-22
 * @version 0.0.1
 * @copyright Copyright (c) 2026 Gyanis. All rights reserved.
 */

#include "App/RecordingRegionController.h"

#include "App/RecordingCoordinator.h"
#include "Base/Logger.h"
#include "Base/Text.h"
#include "Core/Capture/RegionHistory.h"
#include "Core/Capture/ScreenUtils.h"
#include "Core/Settings/ISettingsStore.h"
#include "Core/Settings/SettingsKeys.h"
#include "Gui/Annotation/AnnotationToolbarGeometry.h"
#include "Gui/Record/RecordingRegionOverlay.h"
#include "Gui/Record/RecordingToolbar.h"
#include "Gui/Resources/IconProvider.h"
#include "Platform/IPlatformIntegration.h"

#include <QCursor>
#include <QGuiApplication>
#include <QScreen>
#include <QTimer>

#include <format>
#include <string>

namespace GyanisScribe::App
{
    namespace
    {
        /**
         * @brief 把工具栏摆到屏可用区的底边居中
         * @param toolbar 要摆的工具栏
         * @param available 屏可用区
         * @details 选区为空时没有可参照的位置，placeToolbar 会直接判错，所以这一档得自己算。
         */
        void placeAtBottomCenter(Gui::RecordingToolbar &toolbar, const QRect &available)
        {
            const QSize hint = toolbar.sizeHint();
            if (!available.isValid() || hint.isEmpty())
                return;
            const int x = available.left() + (available.width() - hint.width()) / 2;
            const int y = available.bottom() + 1 - hint.height();
            toolbar.setGeometry(QRect{QPoint{x, y}, hint});
        }
    } // namespace

    RecordingRegionController::RecordingRegionController(RecordingCoordinator &coordinator, Core::IScreenCaptureSource &source, Platform::IPlatformIntegration &integration,
                                                         Core::ISettingsStore &settings, Gui::IconProvider &icons, QObject *parent) :
        QObject(parent), m_coordinator(coordinator), m_source(source), m_integration(integration), m_settings(settings), m_icons(icons)
    {
    }

    RecordingRegionController::~RecordingRegionController()
    {
        // 这两个窗口没有父对象：控制器先走（应用退出、上层重建控制器）时不带走，它们就永远留着
        destroyWindows(false);
    }

    bool RecordingRegionController::begin()
    {
        // 交接窗口里两个窗口已经送走、协调器还没起录：这一按当已接管，不收层也不叠层。
        // 这里不能改判 isLayerActive()：层真挂着时要按取消走下面那一段（spec 4.1）
        if (m_handoffPending)
            return true;

        // 层还挂着时再来一次：按取消处理，免得叠出第二层
        if (!m_overlay.isNull())
        {
            handleCancel();
            return true;
        }

        // 缺键按文档默认档起：设置页那次接线排在 setCurrentIndex 之后，没碰过它的人设置里没有这个键，
        // 当成读不出来退回旧路径就等于把绝大多数用户挡在新层外面。显式写了非法值仍按读不出来处理。
        const auto scope = Core::parseRecordScope(m_settings.stringValue(Core::kRecordScope, QString::fromUtf8(std::string{Core::recordScopeText(Core::RecorderConfig{}.mode)})));
        if (!scope || *scope == Core::RecordMode::Window)
            return false;

        QScreen *const screen = targetScreen();
        if (screen == nullptr)
        {
            emit messageForUser(Base::uiText("当前没有可用屏幕，无法开始录屏。请连接显示器后重试"), Gui::ToastKind::Danger);
            return true;
        }

        // 屏在这一刻定住：层开着时光标挪到另一块屏，选区与屏名也不能对不上
        m_screen = screen;

        Gui::RecordingToolbarOptions options;
        options.mode = *scope;

        if (const auto parsed = Core::parseFrameRateSetting(m_settings.intValue(Core::kRecordDefaultFrameRate, Core::kDefaultFrameRate)); parsed)
            options.frameRate = *parsed;
        else
            Base::Logger::warning(std::format("录屏默认帧率读不出，本次按 {} 帧开始：{}", options.frameRate, parsed.error().message));

        if (const auto parsed = Core::parseCountdownSetting(m_settings.intValue(Core::kRecordCountdownSeconds, Core::kDefaultCountdownSeconds)); parsed)
            options.countdownSeconds = *parsed;
        else
            Base::Logger::warning(std::format("录屏倒计时读不出，本次按 {} 秒开始：{}", options.countdownSeconds, parsed.error().message));

        const QString storedFormat = m_settings.stringValue(Core::kRecordFormat, QString::fromUtf8(std::string{Core::recordFormatText(Core::OutputFormat::Mp4)}));
        if (const auto parsed = Core::parseRecordFormat(storedFormat); parsed)
            options.format = *parsed;
        else
            Base::Logger::warning(std::format("录屏输出格式读不出，本次按 MP4 开始：{}", parsed.error().message));

        options.cursorHighlight    = m_settings.boolValue(Core::kRecordCursorHighlight, false);
        options.microphoneEnabled  = m_settings.boolValue(Core::kRecordAudioMicrophoneEnabled, Core::kDefaultRecordAudioMicrophoneEnabled);
        options.systemSoundEnabled = m_settings.boolValue(Core::kRecordAudioSystemSoundEnabled, Core::kDefaultRecordAudioSystemSoundEnabled);

        const bool microphoneConfigured  = !m_settings.stringValue(Core::kRecordAudioMicrophone, QString{}).isEmpty();
        const bool systemSoundConfigured = !m_settings.stringValue(Core::kRecordAudioSystemSound, QString{}).isEmpty();

        m_overlay = new Gui::RecordingRegionOverlay{m_source, m_integration, screen->name(), screen->geometry(), screen->devicePixelRatio()};
        m_overlay->setMode(options.mode);
        if (options.mode == Core::RecordMode::Region)
        {
            if (const auto history = Core::loadRegionHistory(m_settings); history)
            {
                const auto regions = Core::regionsOnScreen(*history, screen->name());
                if (!regions.empty())
                    m_overlay->setInitialRegion(regions.front());
            } else
            {
                Base::Logger::warning(std::format("选区历史读不出，这次从空选区开始：{}", history.error().message));
            }
        }

        m_overlay->show();
        m_overlay->activateWindow();

        m_toolbar = new Gui::RecordingToolbar{m_icons, options, microphoneConfigured, systemSoundConfigured};
        m_toolbar->setRegionAvailable(!m_overlay->selectedRegion().isNull());
        positionToolbar();
        m_toolbar->show();
        m_toolbar->raise();

        QObject::connect(m_overlay, &Gui::RecordingRegionOverlay::regionChanged, this,
                         [this](const QRect &region)
                         {
                             positionToolbar();
                             if (!m_toolbar.isNull())
                                 m_toolbar->setRegionAvailable(!region.isNull());
                         });
        QObject::connect(m_toolbar, &Gui::RecordingToolbar::optionsChanged, this,
                         [this]
                         {
                             if (m_toolbar.isNull() || m_overlay.isNull())
                                 return;
                             // 工具栏换档遮罩要跟着换：遮罩只在 begin 里收到过一次档位，
                             // 之后不同步，用户要么框不出（整屏档点「录屏选区」）要么所见非所得
                             const Core::RecordMode mode = m_toolbar->currentMode();
                             if (m_overlay->mode() != mode)
                             {
                                 m_overlay->setMode(mode);
                                 positionToolbar();
                             }
                             m_toolbar->setRegionAvailable(!m_overlay->selectedRegion().isNull());
                         });
        QObject::connect(m_overlay, &Gui::RecordingRegionOverlay::dismissed, this, &RecordingRegionController::handleCancel);
        QObject::connect(m_toolbar, &Gui::RecordingToolbar::cancelRequested, this, &RecordingRegionController::handleCancel);
        QObject::connect(m_toolbar, &Gui::RecordingToolbar::startRequested, this, &RecordingRegionController::handleStart);

        return true;
    }

    bool RecordingRegionController::isOverlayVisibleForTesting() const noexcept
    {
        return !m_overlay.isNull() && m_overlay->isVisible();
    }

    bool RecordingRegionController::isLayerActive() const noexcept
    {
        return !m_overlay.isNull() || !m_toolbar.isNull() || m_handoffPending;
    }

    void RecordingRegionController::refreshThemeIcons()
    {
        if (!m_toolbar.isNull())
        {
            m_toolbar->refreshThemeIcons();
        }
    }

    QScreen *RecordingRegionController::targetScreen() const
    {
        if (QScreen *const atCursor = Core::screenAtGlobalPoint(QCursor::pos()); atCursor != nullptr)
            return atCursor;
        return QGuiApplication::primaryScreen();
    }

    void RecordingRegionController::handleStart()
    {
        if (m_overlay.isNull() || m_toolbar.isNull())
            return;

        const Gui::RecordingToolbarOptions options   = m_toolbar->options();
        const QRect                        selection = m_overlay->selectedRegion();

        if (options.mode == Core::RecordMode::Region && selection.isNull())
        {
            emit messageForUser(Base::uiText("请先在屏幕上框出一块要录的区域，或切到整屏"), Gui::ToastKind::Information);
            return;
        }

        // 只读 begin() 钉住的那一块，不再重找：否则选区是 A 的坐标、屏名却是 B 的
        QScreen *const screen = m_screen;
        if (screen == nullptr)
        {
            emit messageForUser(Base::uiText("当前没有可用屏幕，无法开始录屏。请连接显示器后重试"), Gui::ToastKind::Danger);
            teardown();
            return;
        }

        // 上一轮还没收尾：这一条归本类发，协调器回 Busy 时不弹提示
        if (!m_coordinator.isIdle())
        {
            emit messageForUser(Base::uiText("上一轮录屏还没收尾，请等它生成完再开始"), Gui::ToastKind::Danger);
            teardown();
            return;
        }

        // 写回：只落用户在这次工具栏上真正做过的那几个选择，写坏了不拦起录。
        // 帧率存的是用户的真实挑法（GIF 只是这一档录不了那么高），夹取归协调器在起录那一侧做，
        // 否则在 GIF 下点一次开始就把长期偏好从 30 永久压成 24
        save(Core::kRecordDefaultFrameRate, m_toolbar->preferredFrameRate());
        save(Core::kRecordFormat, QString::fromUtf8(std::string{Core::recordFormatText(options.format)}));
        save(Core::kRecordScope, QString::fromUtf8(std::string{Core::recordScopeText(options.mode)}));
        save(Core::kRecordCountdownSeconds, options.countdownSeconds);
        save(Core::kRecordCursorHighlight, options.cursorHighlight);
        save(Core::kRecordAudioMicrophoneEnabled, options.microphoneEnabled);
        save(Core::kRecordAudioSystemSoundEnabled, options.systemSoundEnabled);

        if (options.mode == Core::RecordMode::Region)
        {
            // 选区已经是屏内局部逻辑坐标，正是录制配置要的那一套，不再换算
            Core::rememberRegion(m_settings, Core::RegionHistoryEntry{selection, screen->name()});
        }

        RecordingStartRequest request;
        request.mode       = options.mode;
        request.screenName = screen->name();
        if (options.mode == Core::RecordMode::Region)
            request.region = selection;

        // 从这一刻起两个窗口已经要被送走、协调器又还没起录：标记交接在途，
        // 期间再按热键不会再叠一层，桌面互斥门禁也照旧判「占着」
        m_handoffPending = true;
        teardown();

        // 藏窗之后合成器还要一两帧才把旧内容撤掉，服务在倒计时期间就开始抓帧
        QTimer::singleShot(kOverlaySettleDelayMs, this,
                           [this, request]
                           {
                               m_handoffPending   = false;
                               const auto started = m_coordinator.startRecording(request);
                               if (!started)
                                   Base::Logger::warning(std::format("选区控制器没能把这一轮交出去：{}（{}）", started.error().message, static_cast<int>(started.error().code)));
                               // 非 Busy 的起录失败由协调器发过一条 Danger（装配失败或服务拒收），这里再发就是两条；Busy 已由上面的 isIdle 门挡下
                           });
    }

    void RecordingRegionController::handleCancel()
    {
        teardown();
    }

    void RecordingRegionController::positionToolbar()
    {
        if (m_toolbar.isNull())
            return;

        // 与 handleStart 同一份：整层期间摆位都按 begin() 时那块屏算
        const QScreen *const screen = m_screen;
        if (screen == nullptr)
            return;

        const QRect available  = screen->availableGeometry();
        const bool  regionMode = !m_overlay.isNull() && m_overlay->mode() == Core::RecordMode::Region;
        // 遮罩铺满整块屏，它给的选区是屏内局部坐标；available 与下面 setGeometry 用的都是全局坐标，
        // 两边必须先对上，否则工具栏会按「选区相对屏左上」去算，跑到屏幕另一头
        const QRect selection = m_overlay.isNull() ? QRect{} : m_overlay->selectedRegion().translated(screen->geometry().topLeft());

        // 空选区没有可参照的位置，placeToolbar 会直接判错，这一档走兜底
        if (!regionMode || selection.isNull())
        {
            placeAtBottomCenter(*m_toolbar, available);
            return;
        }

        const auto placed = Gui::placeToolbar(available, m_toolbar->sizeHint(), selection);
        if (!placed)
        {
            Base::Logger::warning(std::format("工具栏摆不到选区旁边，改用屏底边居中：{}", placed.error().message));
            placeAtBottomCenter(*m_toolbar, available);
            return;
        }

        m_toolbar->setGeometry(placed->frame);
    }

    void RecordingRegionController::teardown()
    {
        destroyWindows(true);
    }

    void RecordingRegionController::destroyWindows(const bool deferred)
    {
        // 置空在前：删的过程中若有人（信号、事件）又摸进来，看到的已经是「没有了」
        if (Gui::RecordingRegionOverlay *const overlay = m_overlay.data(); overlay != nullptr)
        {
            m_overlay = nullptr;
            overlay->hide();
            if (deferred)
                overlay->deleteLater();
            else
                delete overlay;
        }
        if (Gui::RecordingToolbar *const toolbar = m_toolbar.data(); toolbar != nullptr)
        {
            m_toolbar = nullptr;
            toolbar->hide();
            if (deferred)
                toolbar->deleteLater();
            else
                delete toolbar;
        }
        m_screen = nullptr;
    }

    void RecordingRegionController::save(const std::string_view key, const QVariant &value)
    {
        if (const auto written = m_settings.setValue(key, value); !written)
            Base::Logger::warning(std::format("录屏设置 {} 没能写入：{}", key, written.error().message));
    }
} // namespace GyanisScribe::App
