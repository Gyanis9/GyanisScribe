#include "App/CaptureCoordinator.h"

#include "App/BugReportCoordinator.h"
#include "App/DeliveryCoordinator.h"
#include "App/HistoryCoordinator.h"
#include "App/OcrCoordinator.h"
#include "App/PinCoordinator.h"
#include "App/SceneCleanupGuard.h"
#include "Base/Logger.h"
#include "Base/Paths.h"
#include "Base/Text.h"
#include "Core/Annotation/AnnotationEngine.h"
#include "Core/Annotation/BlankCanvas.h"
#include "Core/BugReport/BugReport.h"
#include "Core/Capture/IScreenCaptureSource.h"
#include "Core/Capture/RegionHistory.h"
#include "Core/Capture/ScreenUtils.h"
#include "Core/History/HistoryTypes.h"
#include "Core/History/UnsavedArchive.h"
#include "Core/Ocr/OcrTypes.h"
#include "Core/Privacy/PiiDetector.h"
#include "Core/Privacy/RedactionGeometry.h"
#include "Core/Settings/ISettingsStore.h"
#include "Core/Image/ImageFit.h"
#include "Core/Settings/NamingRules.h"
#include "Core/Settings/SettingsKeys.h"
#include "Gui/Annotation/AnnotationToolbar.h"
#include "Gui/Annotation/AnnotationWindow.h"
#include "Gui/Capture/CaptureService.h"
#include "Gui/Privacy/PrivacyReviewDialog.h"
#include "Gui/Resources/IconProvider.h"
#include "Gui/Share/ShareDialog.h"
#include "Platform/IPlatformIntegration.h"
#include "Gui/Theme/ThemeManager.h"
#include "Plugins/Barcode/BarcodeDecoder.h"

#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QCoreApplication>
#include <QEventLoop>
#include <QGuiApplication>
#include <QPageLayout>
#include <QPainter>
#include <QPrintDialog>
#include <QPrinter>
#include <QScopeGuard>
#include <QScreen>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/qexception.h>

#include <exception>
#include <format>
#include <utility>
#include <vector>

namespace
{
    /**
     * @brief 按截图记录的屏幕名找回那块屏幕
     * @param screenName 抓帧时记下的屏幕名
     * @return 找到的屏幕；拔屏或名字对不上时返回空指针
     */
    QScreen *screenFor(const QString &screenName)
    {
        for (auto *screen: QGuiApplication::screens())
        {
            if (screen->name() == screenName)
            {
                return screen;
            }
        }
        return nullptr;
    }

    /**
     * @brief 迟到的隐私结果回来时这一轮标注已经收场
     * @return 中文提示
     * @details 入口与审核对话框合上之后两处守卫共用同一句话：引擎与画布在关窗后还留着上一轮，
     *          迟到的结果必须被挡在这句话上，而不是落到看不见的画布上。
     */
    QString noActiveAnnotationMessage()
    {
        return GyanisScribe::Base::uiText("当前没有正在编辑的标注，请重新截图后再试");
    }

    /// 整屏冻帧：与 CaptureService 抓帧那一路同形状，裁切后的帧仍带完整原屏供全屏层使用
    GyanisScribe::Base::FrozenScreen frozenScreenOf(const GyanisScribe::Base::CapturedImage &full)
    {
        GyanisScribe::Base::FrozenScreen frozen;
        frozen.image            = full.image;
        frozen.logicalSize      = full.logicalSize;
        frozen.logicalRegion    = QRect{QPoint{0, 0}, full.logicalSize};
        frozen.screenName       = full.screenName;
        frozen.devicePixelRatio = full.devicePixelRatio;
        return frozen;
    }
} // namespace

namespace GyanisScribe::App
{
    QString rewindBusyMessage()
    {
        return GyanisScribe::Base::uiText("先完成当前截图或标注，再打开回溯。");
    }

    CaptureCoordinator::CaptureCoordinator(Dependencies dependencies, QObject *parent) :
        QObject(parent), m_dependencies(dependencies), m_barcodeReader([](const QImage &image) { return GyanisScribe::Plugins::readBarcodes(image); })
    {
        m_annotation = std::make_unique<GyanisScribe::Core::AnnotationEngine>();
        m_capture    = std::make_unique<GyanisScribe::Gui::CaptureService>(m_dependencies.captureSource, m_dependencies.settings, m_dependencies.integration);
        // 标注一套：引擎跨轮次复用（载入新帧自己会清空），窗口与工具栏也只建一次
        m_annotationWindow = std::make_unique<GyanisScribe::Gui::AnnotationWindow>(
                *m_annotation, m_dependencies.settings, std::make_unique<GyanisScribe::Gui::AnnotationToolbar>(m_dependencies.settings, m_dependencies.icons));
        // 工具栏整轮只建一次：换主题时按名字重取图标并重画色块，信息面板的标签色也要按新色板补回
        QObject::connect(&m_dependencies.theme, &GyanisScribe::Gui::ThemeManager::themeChanged, this,
                         [this]
                         {
                             m_annotationWindow->toolbar().refreshThemeIcons();
                             m_annotationWindow->refreshThemeColors();
                         });

        QObject::connect(m_capture.get(), &GyanisScribe::Core::ICaptureService::captured, this, &CaptureCoordinator::handleCaptured);
        QObject::connect(m_capture.get(), &GyanisScribe::Core::ICaptureService::captureCancelled, this,
                         [this]
                         {
                             GyanisScribe::Base::Logger::info("截图已取消");
                             finishCaptureFlow();
                         });
        QObject::connect(m_capture.get(), &GyanisScribe::Core::ICaptureService::captureFailed, this,
                         [this](const GyanisScribe::Base::Error &error)
                         {
                             GyanisScribe::Base::Logger::error(std::format("截图未完成：{}", error.message));
                             emit messageForUser(GyanisScribe::Base::uiText("截图未完成：%1。请重试").arg(QString::fromStdString(error.message)),
                                                 GyanisScribe::Gui::ToastKind::Danger);
                             // 命令行那次没有界面可看提示：失败原因另外从 commandLineActionFailed 交回一份
                             if (m_commandLineActive)
                             {
                                 emit commandLineActionFailed(QString::fromStdString(error.message));
                             }
                             finishCaptureFlow();
                         });

        // 标注窗的各出口：动作只有一个入口，界面不需要知道用户是点了按钮还是按了键盘
        QObject::connect(m_annotationWindow.get(), &GyanisScribe::Gui::AnnotationWindow::copyRequested, this,
                         [this](const QImage &image) { copyToClipboard(m_dependencies.delivery.applyAnnotationCornerShape(image)); });
        QObject::connect(m_annotationWindow.get(), &GyanisScribe::Gui::AnnotationWindow::saveRequested, this,
                         [this](const QImage &image) { m_dependencies.delivery.saveAndReport(m_dependencies.delivery.applyAnnotationCornerShape(image)); });
        QObject::connect(m_annotationWindow.get(), &GyanisScribe::Gui::AnnotationWindow::pinRequested, this,
                         [this](const QImage &image)
                         {
                             // 贴图落在当前选框左上角：全屏层里窗口铺满屏幕，不能拿窗口几何当落点
                             m_dependencies.pins.pinAt(m_dependencies.delivery.applyAnnotationCornerShape(image), m_lastSelection.topLeft());
                         });
        QObject::connect(m_annotationWindow.get(), &GyanisScribe::Gui::AnnotationWindow::ocrRequested, &m_dependencies.ocr, &GyanisScribe::App::OcrCoordinator::requestRecognition);
        QObject::connect(m_annotationWindow.get(), &GyanisScribe::Gui::AnnotationWindow::scanRequested, this, &CaptureCoordinator::scanImage);
        QObject::connect(m_annotationWindow.get(), &GyanisScribe::Gui::AnnotationWindow::shareRequested, this, &CaptureCoordinator::shareImage);
        QObject::connect(m_annotationWindow.get(), &GyanisScribe::Gui::AnnotationWindow::bugReportRequested, this, &CaptureCoordinator::openBugReport);
        QObject::connect(m_annotationWindow.get(), &GyanisScribe::Gui::AnnotationWindow::printRequested, this, &CaptureCoordinator::printImage);
        QObject::connect(m_annotationWindow.get(), &GyanisScribe::Gui::AnnotationWindow::refreshRequested, this, &CaptureCoordinator::refreshLastCapture);
        QObject::connect(m_annotationWindow.get(), &GyanisScribe::Gui::AnnotationWindow::canvasCropped, this, &CaptureCoordinator::onCanvasCropped);
        QObject::connect(m_annotationWindow.get(), &GyanisScribe::Gui::AnnotationWindow::selectionCommitted, this, &CaptureCoordinator::onSelectionCommitted);
        // 全屏层画出第一帧之后才收框选遮罩：中间不露实时桌面，交接看不出接缝
        QObject::connect(m_annotationWindow.get(), &GyanisScribe::Gui::AnnotationWindow::firstFramePainted, this,
                         [this] { m_capture->releaseOverlays(); });
        // 标注窗一关就是这一轮流程的终点：回溯协调器要在这里恢复抓帧。
        // 同时让标注轮次加一：还在后台跑着的码识别回来时不能落进下一轮
        QObject::connect(m_annotationWindow.get(), &GyanisScribe::Gui::AnnotationWindow::closed, this,
                         [this]
                         {
                             ++m_roundGeneration;
                             finishCaptureFlow();
                         });
        QObject::connect(&m_barcodeWatcher, &QFutureWatcher<BarcodeOutcome>::finished, this, &CaptureCoordinator::finishBarcodeJob);
    }

    CaptureCoordinator::~CaptureCoordinator()
    {
        // 先拆回接的线再等：任务体只持有码识别函数的副本与图的读数，不碰本对象，等到它返回即可
        QObject::disconnect(&m_barcodeWatcher, nullptr, this, nullptr);
        try
        {
            m_barcodeWatcher.waitForFinished();
        } catch (...)
        {
            // 任务体已把异常转成 Expected，这里只防未来改动让异常留在 QFuture 里逃出析构
        }
    }

    void CaptureCoordinator::setBarcodeReaderForTesting(BarcodeReader reader)
    {
        if (!reader)
        {
            reader = [](const QImage &image) { return GyanisScribe::Plugins::readBarcodes(image); };
        }
        m_barcodeReader = std::move(reader);
    }

    GyanisScribe::Gui::AnnotationWindow &CaptureCoordinator::annotationWindow() const noexcept
    {
        return *m_annotationWindow;
    }

    bool CaptureCoordinator::isCaptureFlowActive() const noexcept
    {
        return m_captureFlowActive;
    }

    bool CaptureCoordinator::isDelayPending() const noexcept
    {
        // 到点回调先把指针清掉再开始抓帧：那一刻之后由流程标志或标注窗接手挡人
        return m_delayTimer != nullptr;
    }

    void CaptureCoordinator::startInteractive(const std::optional<GyanisScribe::App::CaptureIntent> intent)
    {
        m_intent = intent.value_or(settingsCaptureIntent());
        // 流程标志跟着到点那一步立：schedule 被上一次延时挡回时，这一轮根本没开始，
        // 先把标志立起来会让回溯热键一直挡人
        schedule(
                [this]
                {
                    m_captureFlowActive = true;
                    m_captureKind       = GyanisScribe::Core::CaptureKind::InteractiveRegion;
                    holdOverlaysForAnnotationIntent();
                    m_capture->startInteractive();
                });
    }

    void CaptureCoordinator::startSceneClearCapture()
    {
        // 平台给不出清场时连桌面都不该碰：菜单会按能力位收起这一项，
        // 但热键与从别处抄来的托盘配置仍可能把动作递进来
        if (!m_dependencies.integration.capabilities().sceneCleanup)
        {
            emit messageForUser(GyanisScribe::Base::uiText("当前平台不支持清场截图，可直接框选目标区域"), GyanisScribe::Gui::ToastKind::Information);
            return;
        }

        // 会把这一轮拒收的情况先挡在清场之前：延时还挂着时 schedule 会拒收，
        // 那时桌面已经被清干净、又没有任何流程能把它恢复回来
        if (isCaptureFlowActive() || isDelayPending() || m_annotationWindow->isVisible())
        {
            emit messageForUser(GyanisScribe::Base::uiText("先结束当前截图/录屏/回溯"), GyanisScribe::Gui::ToastKind::Information);
            return;
        }

        // 守卫懒建：没用过清场的那几轮不该为它留一份状态
        if (m_sceneGuard == nullptr)
        {
            m_sceneGuard = std::make_unique<GyanisScribe::App::SceneCleanupGuard>(m_dependencies.integration, m_dependencies.settings);
        }

        if (const auto cleared = m_sceneGuard->clear(); !cleared)
        {
            // 清场没成就不铺遮罩：让用户在没清理的画面上框选会与预期相反
            emit messageForUser(QString::fromUtf8(cleared.error().message.c_str()), GyanisScribe::Gui::ToastKind::Danger);
            return;
        }

        m_sceneClearPending = true;
        startInteractive();
        // 兜底：schedule 仍然没收这一轮（例如延时在检查之后才排上）就当场恢复，别把桌面丢在清场态
        if (!isCaptureFlowActive() && !isDelayPending())
        {
            m_sceneClearPending = false;
            if (const auto restored = m_sceneGuard->restore(); !restored)
            {
                GyanisScribe::Base::Logger::warning(std::format("清场兜底恢复未完成：{}", restored.error().message));
                emit messageForUser(
                        QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("恢复清场时没有完全成功：{}。若窗口没有回来，按一次 Win+D；"
                                                                                                      "桌面图标仍不显示时，可在桌面右键 → 查看里重新勾选「显示桌面图标」"),
                                                                       restored.error().message)
                                                  .c_str()),
                        GyanisScribe::Gui::ToastKind::Danger);
            }
        }
    }

    void CaptureCoordinator::startElementPick()
    {
        m_intent = settingsCaptureIntent();
        // 元素拾取不走延时：遮罩铺开就是交互本身；来源在铺遮罩前现取，与不延时截图同一条路
        noteForegroundSource();
        m_captureFlowActive = true;
        m_captureKind       = GyanisScribe::Core::CaptureKind::InteractiveRegion;
        holdOverlaysForAnnotationIntent();
        m_capture->startElementPick();
    }

    void CaptureCoordinator::startInteractiveWithFrame(const GyanisScribe::Base::CapturedImage &frame)
    {
        // 去向照设置现读：回溯只是换了一张底图，之后的标注/复制/保存仍是用户点的那一档
        m_intent            = settingsCaptureIntent();
        m_captureFlowActive = true;
        // 回溯帧是早先某一刻的历史画面：这一轮刻意不记任何来源，屏幕与时刻也不拿选区那一刻顶替。
        // 标记回溯轮次并清空来源：抓帧回来时 handleCaptured 据标记跳过补齐，交付与标注窗拿到的是空来源——
        // 信息面板因此不出现，文件名里的三格变量回落到 app/window/screen，而不是一个看起来可信的假时刻
        m_sourceInfo  = {};
        m_rewindRound = true;
        m_captureKind = GyanisScribe::Core::CaptureKind::InteractiveRegion;
        holdOverlaysForAnnotationIntent();
        m_capture->startInteractiveWithFrame(frame);
    }

    void CaptureCoordinator::startCommandLine(const GyanisScribe::App::CommandLineRequest &request)
    {
        // 命令行那条路没有界面可等，也不走延时那道闸——延时是给手动截菜单留的，脚本要的是按下即截。
        // 去处由 --to 点名（没点名时解析器已填上默认的「文件 + 剪贴板」），意图仍定在「快速保存」那一档：
        // 上面那串「截图完成」的记账（历史留一份）读的是它
        m_commandLineActive    = true;
        m_intent               = GyanisScribe::App::CaptureIntent::QuickSave;
        m_commandLineOutputs   = request.outputs.empty() ? GyanisScribe::App::defaultCaptureOutputs() : request.outputs;
        m_commandLineExec      = request.execCommand;
        m_commandLineExecGiven = !request.execCommand.trimmed().isEmpty();
        // 这条路绕过 schedule：来源要在抓帧前就地取一次
        noteForegroundSource();
        switch (request.action)
        {
            case GyanisScribe::App::CommandLineAction::CaptureFullScreen:
                m_captureKind = GyanisScribe::Core::CaptureKind::FullScreen;
                m_capture->captureFullScreen();
                return;
            case GyanisScribe::App::CommandLineAction::CaptureLastRegion:
                m_captureKind = GyanisScribe::Core::CaptureKind::LastRegion;
                m_capture->captureLastRegion();
                return;
            case GyanisScribe::App::CommandLineAction::CaptureWindow:
            {
                const auto window = m_dependencies.integration.foregroundWindow();
                if (!window)
                {
                    GyanisScribe::Base::Logger::error(std::format("命令行截窗口没成：{}", window.error().message));
                    emit commandLineActionFailed(QString::fromStdString(window.error().message));
                    finishCaptureFlow();
                    return;
                }
                m_captureKind = GyanisScribe::Core::CaptureKind::Window;
                m_capture->captureWindow(window->handle);
                return;
            }
            default:
                emit commandLineActionFailed(GyanisScribe::Base::uiText("该命令行操作不经过截图流程"));
                finishCaptureFlow();
                return;
        }
    }

    void CaptureCoordinator::startFullScreen(const std::optional<GyanisScribe::App::CaptureIntent> intent)
    {
        m_intent = intent.value_or(settingsCaptureIntent());
        schedule(
                [this]
                {
                    m_captureKind = GyanisScribe::Core::CaptureKind::FullScreen;
                    holdOverlaysForAnnotationIntent();
                    m_capture->captureFullScreen();
                });
    }

    void CaptureCoordinator::startLastRegion(const std::optional<GyanisScribe::App::CaptureIntent> intent)
    {
        m_intent = intent.value_or(settingsCaptureIntent());
        schedule(
                [this]
                {
                    m_captureKind = GyanisScribe::Core::CaptureKind::LastRegion;
                    holdOverlaysForAnnotationIntent();
                    m_capture->captureLastRegion();
                });
    }

    void CaptureCoordinator::startLong()
    {
        m_intent = settingsCaptureIntent();
        // 长截图也从框选起头：流程标志要跟着一起立，否则用户框完区域进入滚动采集时，
        // 回溯热键会以为没有流程在跑，再叠一层遮罩。与框选同一口径，标志放到到点那一步再立，
        // 被延时回绝的那一次不能把它留在 true
        schedule(
                [this]
                {
                    m_captureFlowActive = true;
                    // 长截图落地后默认扫一遍：拼接出来的长图最可能带整片的敏感信息。
                    // 记号在发起这一轮时立，取消或失败那条路会在收场处撤掉
                    m_longCapturePendingPrivacy = true;
                    m_captureKind               = GyanisScribe::Core::CaptureKind::LongCapture;
                    m_capture->startLongCapture();
                });
    }

    void CaptureCoordinator::startBlankCanvas()
    {
        auto *screen = QGuiApplication::screenAt(QCursor::pos());
        if (screen == nullptr)
        {
            screen = QGuiApplication::primaryScreen();
        }
        if (screen == nullptr)
        {
            // 一块屏都拿不到就不摆窗：标注窗没有可依附的几何，硬摆会落在一块不存在的屏幕上
            emit messageForUser(GyanisScribe::Base::uiText("无法创建空白画布：未检测到可用的屏幕。请在图形会话中重试"), GyanisScribe::Gui::ToastKind::Danger);
            return;
        }

        // 底是白的还是透明的由设置里那一格定：有人要拿画布当垫在别的图上面的一层，白底会把下面那层整个盖掉
        const auto transparentCanvas = m_dependencies.settings.boolValue(GyanisScribe::Core::kAnnotationBlankCanvasTransparent, false);
        const auto canvas            = GyanisScribe::Core::makeBlankCanvas(GyanisScribe::Core::kBlankCanvasSize, screen->devicePixelRatio(), screen->name(), transparentCanvas);
        const auto available         = screen->availableGeometry();
        // 空白画布不是从屏上抓来的图：这一轮没有来源，交付那一族也要换到这一轮，
        // 否则保存白板会把上一轮截图的前台应用与标题记进历史
        m_sourceInfo = {};
        m_dependencies.delivery.beginRound();
        // 空白画布不来自桌面上任何一块：区域留空，窗口按可用区居中摆
        m_captureKind   = GyanisScribe::Core::CaptureKind::BlankCanvas;
        m_lastSelection = {};
        // 不碰抓帧那条链：没有帧、不记「上次选区」、也不触发音效/自动保存/历史——那一串都挂在「抓到了屏上的一块」上
        ++m_roundGeneration;
        m_annotationWindow->startAnnotation(canvas, screen->geometry(), available, {});
        GyanisScribe::Base::Logger::info(std::format("空白画布已开：逻辑 {}×{}，物理 {}×{}，屏 {}，底{}", canvas.logicalSize.width(), canvas.logicalSize.height(),
                                                     canvas.image.width(), canvas.image.height(), canvas.screenName.toStdString(), transparentCanvas ? "透明" : "白"));
    }

    void CaptureCoordinator::captureForegroundWindow()
    {
        // 走与其他截图入口同一条延时通道：到点才取前台窗口，才截得到「等的那几秒里摆出来的」那一扇
        // 去向也与其他入口同解：从「截完之后」那一格现读，不沿用上一次截图留下的那个值
        m_intent = settingsCaptureIntent();
        schedule(
                [this]
                {
                    const auto window = m_dependencies.integration.foregroundWindow();
                    if (!window)
                    {
                        // 菜单按能力位过滤过这一项，走到这里说明能力位与实际结果不一致（或以后新增了别的入口）：
                        // 原因照样发给用户，不静默什么都不做
                        emit messageForUser(QString::fromStdString(window.error().message), GyanisScribe::Gui::ToastKind::Danger);
                        return;
                    }

                    m_captureKind = GyanisScribe::Core::CaptureKind::Window;
                    m_capture->captureWindow(window->handle);
                });
    }

    void CaptureCoordinator::captureScreen(const QString &screenName)
    {
        // 与整屏截图同一条路（含延时那一档）：两处各写一份流程，延时与成品去向那几档迟早只改一处
        m_intent = settingsCaptureIntent();
        schedule(
                [this, screenName]
                {
                    m_captureKind = GyanisScribe::Core::CaptureKind::FullScreen;
                    holdOverlaysForAnnotationIntent();
                    m_capture->captureFullScreen(screenName);
                });
    }

    void CaptureCoordinator::schedule(std::function<void()> begin)
    {
        if (m_delayTimer != nullptr)
        {
            emit messageForUser(GyanisScribe::Base::uiText("上一次延时截图尚未完成，请等待完成后再操作"), GyanisScribe::Gui::ToastKind::Information);
            return;
        }
        const auto stored = m_dependencies.settings.intValue(GyanisScribe::Core::kCaptureDelaySeconds, 0);
        const auto delay  = GyanisScribe::App::parseCaptureDelay(stored);
        if (!delay)
        {
            // 读不出就按不延时继续：拦下这一次按键比让用户对着一个莫名其妙的等待更好解释
            GyanisScribe::Base::Logger::warning(std::format("延时截图的秒数读不出：{}，按不延时继续", delay.error().message));
        }
        const auto seconds = delay ? *delay : 0;
        if (seconds <= 0)
        {
            // 来源在 begin() 之前现取：抓帧那一刻前台是谁，就记谁
            noteForegroundSource();
            begin();
            return;
        }

        m_delayTimer = new QTimer{this};
        m_delayTimer->setSingleShot(true);
        QObject::connect(m_delayTimer, &QTimer::timeout, this,
                         [this]
                         {
                             m_delayTimer->deleteLater();
                             m_delayTimer = nullptr;
                             // 延时这几秒里用户会把目标摆到前台：来源必须到点现取，而不是按下热键时那份
                             noteForegroundSource();
                             m_pendingCapture();
                         });
        // 成员里存的是这一轮要做的动作：定时器响时用户可能已经切走了窗口，走的是同一条开始截图的路
        m_pendingCapture = std::move(begin);
        m_delayTimer->start(seconds * 1000);
        emit messageForUser(
                QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("{} 秒后开始截图：请先准备好要截取的菜单或悬停状态，期间请勿操作"), seconds).c_str()),
                GyanisScribe::Gui::ToastKind::Information);
    }

    void CaptureCoordinator::noteForegroundSource()
    {
        // 每一轮先清空：上一轮的来源不能跟到这一轮。
        // 回溯标记也在这里落回正常档：回溯被取消时标记会停在 true，下一轮真截图必须走补齐那条路
        m_sourceInfo      = {};
        m_rewindRound     = false;
        const auto window = m_dependencies.integration.foregroundWindow();
        if (!window)
        {
            // 来源只是元数据：锁屏或焦点在桌面上时会取不到，不弹提示、不挡这次截图
            return;
        }
        m_sourceInfo.processName = window->processName;
        m_sourceInfo.windowTitle = window->title;
    }

    void CaptureCoordinator::handleCaptured(const GyanisScribe::Base::CapturedImage &image)
    {
        // 回溯轮次没有来源：标记取走并清掉，屏幕与时刻都不补——回溯帧的时刻早已随裁切丢掉，
        // 按此刻补齐会把选区那一刻写成这张旧帧的捕获时刻。
        // 正常截图照旧先从抓帧补齐，再开交付那一轮：自动保存与历史记账才拿得到完整来源
        const bool rewindRound = m_rewindRound;
        m_rewindRound          = false;
        if (!rewindRound)
        {
            m_sourceInfo.screenName = image.screenName;
            m_sourceInfo.capturedAt = image.capturedAt.isValid() ? image.capturedAt : QDateTime::currentDateTime();
        }
        m_dependencies.delivery.beginRound(m_sourceInfo);
        m_lastCapture = image;
        bool autoSaved = false;

        // 音效与自动保存接在「截图完成」这一刻：不管之后去哪一步，先响一声、先在盘上留一份。
        // 自动保存走「存成文件」同一条落盘路（装饰与历史记账都在里面），只是不弹成功提示
        if (m_dependencies.settings.boolValue(GyanisScribe::Core::kCaptureSound, false))
        {
            QApplication::beep();
        }
        if (m_dependencies.settings.boolValue(GyanisScribe::Core::kCaptureAutoSave, false) && m_intent != GyanisScribe::App::CaptureIntent::SaveToFile &&
            m_intent != GyanisScribe::App::CaptureIntent::QuickSave)
        {
            if (const auto saved = m_dependencies.delivery.saveToDisk(image.image); saved)
            {
                autoSaved = true;
                GyanisScribe::Base::Logger::info(std::format("已自动保存：{}", saved->toStdString()));
            } else
            {
                // 自动保存失败要说出来：用户开着这一档就是指望盘上那份在，静默会把「没有备份」瞒到最后
                emit messageForUser(QString::fromStdString(saved.error().message), GyanisScribe::Gui::ToastKind::Danger);
            }
        }

        // 「没存文件的截图也进历史」接在截图完成这一刻：误触 Esc 关掉标注窗之后，这一张还在历史里。
        // 已经在这一轮落盘的那几路（存文件、快速保存、自动保存）不重复进——两条指同一张图的历史记录是噪声。
        // 命令行那一次看的是点名的去处里有没有 file：只点 clipboard 时这一轮同样没落盘，那一步该走
        const auto alreadyOnDisk = m_commandLineActive ? GyanisScribe::App::captureOutputsContain(m_commandLineOutputs, GyanisScribe::App::CaptureOutput::File)
                                                       : (m_intent == GyanisScribe::App::CaptureIntent::SaveToFile || m_intent == GyanisScribe::App::CaptureIntent::QuickSave || autoSaved);
        if (m_dependencies.settings.boolValue(GyanisScribe::Core::kHistoryKeepUnsaved, false) && !alreadyOnDisk)
        {
            if (const auto archived = GyanisScribe::Core::archiveUnsavedCapture(image.image, QDateTime::currentDateTime(), GyanisScribe::Base::Paths::unsavedCaptureDirectory(),
                                                                                GyanisScribe::Core::kUnsavedArchiveCapacity);
                archived)
            {
                // 记的是像素尺寸而不是逻辑尺寸：历史缩略图与「重新贴图」都按这份文件读回来
                // 返回值是有意不看的：记不进历史时协调器自己会发提示，这里不再出第二句
                static_cast<void>(m_dependencies.history.record(*archived, GyanisScribe::Core::HistoryKind::Screenshot, image.image.size(), m_sourceInfo));
            } else
            {
                // 开着这一档就是指望这一张还在，静默失败等于骗人
                emit messageForUser(QString::fromStdString(archived.error().message), GyanisScribe::Gui::ToastKind::Danger);
            }
        }

        auto *screen = screenFor(image.screenName);
        if (screen == nullptr)
        {
            // 截图那块屏幕已经不在了，标注窗摆不出可用位置；退回「直接交剪贴板」并说清原因，
            // 而不是把画面摆到一块不存在的屏幕上
            QGuiApplication::clipboard()->setImage(image.image);
            GyanisScribe::Base::Logger::warning(std::format("截图所在屏幕 {} 已不可用，标注没开启，画面已直接交剪贴板", image.screenName.toStdString()));
            // 命令行那一次也要收个口：脚本的事件循环等的是交付信号，不发出去它就停在「截完了但没人说结束」
            if (m_commandLineActive)
            {
                if (GyanisScribe::App::captureOutputsContain(m_commandLineOutputs, GyanisScribe::App::CaptureOutput::File))
                {
                    emit commandLineActionFailed(GyanisScribe::Base::uiText("截图所在屏幕已不可用，未能写出文件"));
                } else
                {
                    emit commandLineCaptureDelivered(m_dependencies.delivery.writtenFilePath());
                }
            }
            // 屏不可用这一路没有标注窗可等：成品已经直接进了剪贴板，这一轮就此收场
            finishCaptureFlow();
            return;
        }

        // 这一轮截的是哪块桌面由捕获种类决定：整屏取整块屏，其余取交付帧的屏内区域加屏幕原点。
        // 不按帧的尺寸反推——整屏截图与最大化窗口的帧一样大，只有入口知道这一轮是哪种
        m_lastSelection = GyanisScribe::Core::captureRegionFor(m_captureKind, image, screen->geometry());

        // 命令行那一次按点名的去处逐处交付，不开标注窗：脚本要的是截完就走，多一层窗就是多一次要人点的取消
        if (m_commandLineActive)
        {
            deliverCommandLineOutputs();
            // 这条路同样是一轮流程：收场要交回遮罩、撤掉残留的命令行状态，
            // 否则下一次手动截图会被当成命令行那次继续走（不开标注窗、按旧去处交）
            finishCaptureFlow();
            return;
        }

        deliverFrame(image.image, *screen);
        // 外部命令接在「这一轮交付完」之后：命令里多半要拿盘上那份，交付没完就跑等于喂给它一个还不存在的文件
        const auto ran = m_dependencies.delivery.runAfterCaptureCommand(m_commandLineExecGiven ? m_commandLineExec : QString{});
        if (!ran)
        {
            emit messageForUser(QString::fromStdString(ran.error().message), GyanisScribe::Gui::ToastKind::Danger);
        }
        // 标注那一档还要等窗关：其余去向当场交完，这一轮流程到这里就结束了
        if (m_intent != GyanisScribe::App::CaptureIntent::Annotate)
        {
            finishCaptureFlow();
        }
    }

    void CaptureCoordinator::holdOverlaysForAnnotationIntent()
    {
        // 遮罩只给交互框选：整屏/最近区域没有遮罩，hold 也不会多做动作
        if (m_intent == GyanisScribe::App::CaptureIntent::Annotate)
        {
            m_capture->holdOverlaysAfterDelivery();
        }
    }

    void CaptureCoordinator::finishCaptureFlow()
    {
        // 任何收场都要把暂留的遮罩交出去：抓帧失败、找不到标注屏、非标注去向都不会再等首帧
        m_capture->releaseOverlays();
        // 命令行那条路不立 m_captureFlowActive（它等的是抓帧回调，不是框选），
        // 收场也必须落在这里：命令行的四个字段只在真正开始时置位，不收就会有下一轮串味
        m_commandLineActive    = false;
        m_commandLineOutputs   = {};
        m_commandLineExec      = QString{};
        m_commandLineExecGiven = false;
        if (!m_captureFlowActive)
        {
            return;
        }
        m_captureFlowActive = false;
        // 长截图这一轮到此为止：取消、失败与直接落盘那几条路都没经过标注窗，
        // 记号要在这里一起撤掉，否则下一张普通截图会被顺带扫一遍
        m_longCapturePendingPrivacy = false;
        // 清场的恢复跟着这一轮收场走：交付、取消、失败都从这里出
        if (m_sceneClearPending)
        {
            m_sceneClearPending = false;
            if (m_sceneGuard != nullptr)
            {
                if (const auto restored = m_sceneGuard->restore(); !restored)
                {
                    emit messageForUser(
                            QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("恢复清场时没有完全成功：{}。若窗口没有回来，按一次 Win+D；"
                                                                                                          "桌面图标仍不显示时，可在桌面右键 → 查看里重新勾选「显示桌面图标」"),
                                                                           restored.error().message)
                                                      .c_str()),
                            GyanisScribe::Gui::ToastKind::Danger);
                }
            }
        }
        emit captureFlowFinished();
    }

    void CaptureCoordinator::deliverFrame(const QImage &image, QScreen &screen)
    {
        // 交完帧之后做什么由那一档决定；开关覆盖到每一个枚举值，新加一档忘了接会在这里就编不过
        switch (m_intent)
        {
            case GyanisScribe::App::CaptureIntent::Recognize:
                // 识别这条不弹标注窗：用户点的是「识别文字」，先弹一个要再点一次的界面就是多一跳
                m_dependencies.ocr.requestRecognition(image);
                return;
            case GyanisScribe::App::CaptureIntent::CopyToClipboard:
                copyToClipboard(image);
                return;
            case GyanisScribe::App::CaptureIntent::SaveToFile:
                m_dependencies.delivery.saveAndReport(image);
                return;
            case GyanisScribe::App::CaptureIntent::QuickSave:
            {
                // 快速保存：落盘 + 交剪贴板，一句提示收尾。失败时不做剪贴板那一半——
                // 「存下了也复制了」不能说半句真话，用户会以为盘上有一份
                const auto saved = m_dependencies.delivery.saveToDisk(image);
                if (!saved)
                {
                    emit messageForUser(QString::fromStdString(saved.error().message), GyanisScribe::Gui::ToastKind::Danger);
                    return;
                }
                QGuiApplication::clipboard()->setImage(m_dependencies.delivery.decorate(image, false));
                if (m_dependencies.delivery.lastSaveWasRecordedInHistory())
                {
                    emit messageForUser(QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("已保存并复制：{}"), saved->toStdString()).c_str()),
                                        GyanisScribe::Gui::ToastKind::Success);
                }
                return;
            }
            case GyanisScribe::App::CaptureIntent::PinToDesk:
                m_dependencies.pins.pinAt(image, m_lastSelection.topLeft());
                return;
            case GyanisScribe::App::CaptureIntent::Annotate:
                break;
        }
        // 长截图落地 → 自动扫一遍：分带扫描器兜住超高的图，普通截图不走这条
        if (std::exchange(m_longCapturePendingPrivacy, false))
        {
            m_annotationWindow->setAutoPrivacyOnLoad(true);
        }
        ++m_roundGeneration;
        m_annotationWindow->startAnnotation(m_lastCapture, screen.geometry(), screen.availableGeometry(), m_lastSelection, m_sourceInfo);
    }

    void CaptureCoordinator::deliverCommandLineOutputs()
    {
        // 交付顺序只由词表定：先盘上那份（外部命令的 %file% 要用它），再剪贴板，最后贴到屏幕上
        for (const auto output: m_commandLineOutputs)
        {
            switch (output)
            {
                case GyanisScribe::App::CaptureOutput::File:
                {
                    const auto saved = m_dependencies.delivery.saveToDisk(m_lastCapture.image);
                    if (!saved)
                    {
                        // 落盘失败就整次报错、退出码 1：把「成了两路、少了一路」说成成功，脚本会拿着假信号往下走
                        emit commandLineActionFailed(QString::fromStdString(saved.error().message));
                        return;
                    }
                    break;
                }
                case GyanisScribe::App::CaptureOutput::Clipboard:
                    // 与「复制到剪贴板」那一档同一套装饰口径：剪贴板带得了透明通道，不垫白
                    QGuiApplication::clipboard()->setImage(m_dependencies.delivery.decorate(m_lastCapture.image, false));
                    break;
                case GyanisScribe::App::CaptureOutput::Pin:
                    m_dependencies.pins.pinAt(m_lastCapture.image, m_lastSelection.topLeft());
                    break;
            }
        }
        const auto ran = m_dependencies.delivery.runAfterCaptureCommand(m_commandLineExecGiven ? m_commandLineExec : QString{});
        if (!ran)
        {
            // 脚本的事件循环等的是一个结果：命令没跑起来就说失败，别让退出码停在 0 上
            emit commandLineActionFailed(QString::fromStdString(ran.error().message));
            return;
        }
        emit commandLineCaptureDelivered(m_dependencies.delivery.writtenFilePath());
    }

    GyanisScribe::Base::Expected<GyanisScribe::Base::CapturedImage> CaptureCoordinator::grabWithAnnotationHidden(const QString &screenName, const QRect &region)
    {
        // 窗、工具栏与信息面板都盖在要抓的那一块上：记下几何，三块一起收，抓完照原样摆回
        const QRect windowGeometry  = m_annotationWindow->geometry();
        const QRect toolbarGeometry = m_annotationWindow->toolbar().geometry();

        m_annotationWindow->hideOverlaysForCapture();
        // 隐藏要等合成器交出那一帧：不等的话这次抓到的仍是窗还在的那一版
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);

        const auto frame = m_capture->grabRegionNow(region, screenName);

        // 成败都摆回几何：抓失败时画布与标注原样留着，但窗口不许因为这一眼抓屏留在屏外
        m_annotationWindow->setGeometry(windowGeometry);
        m_annotationWindow->toolbar().setGeometry(toolbarGeometry);
        // 恢复抓屏前露着的窗口、工具栏与信息面板；用户亲手收起的面板不会在这里复活
        m_annotationWindow->restoreOverlaysAfterCapture();
        return frame;
    }

    void CaptureCoordinator::refreshLastCapture()
    {
        auto *const screen = screenFor(m_lastCapture.screenName);
        // 判的是区域与当前画布：本地裁剪会把两者一起缩小，开轮时那一帧的尺寸已经不作数
        const auto canvasSize  = m_annotationWindow->canvas().logicalSize;
        const auto disposition = GyanisScribe::Core::refreshDispositionFor(m_captureKind, m_lastSelection, canvasSize);
        // 长截图是拼接出来的：按一块区域重抓只会得到那一块屏，换上去就把长图截短了
        if (disposition == GyanisScribe::Core::RefreshDisposition::LongCapture)
        {
            emit messageForUser(GyanisScribe::Base::uiText("滚动长截图无法刷新截图，请重新截取"), GyanisScribe::Gui::ToastKind::Information);
            return;
        }

        // 屏幕与区域都要对得上：屏不在、没记区域、重抓的尺寸与画布不一样，都是没法对着重抓的情况，
        // 说一声就走，而不是抓一块错的盖上去
        if (screen == nullptr || disposition != GyanisScribe::Core::RefreshDisposition::Allowed)
        {
            if (disposition == GyanisScribe::Core::RefreshDisposition::SizeMismatch)
            {
                GyanisScribe::Base::Logger::warning(std::format("刷新截图的区域与画布尺寸不符：区域 {}×{}，画布 {}×{}，按不刷新处理", m_lastSelection.width(),
                                                                m_lastSelection.height(), canvasSize.width(), canvasSize.height()));
            }
            emit messageForUser(GyanisScribe::Base::uiText("本次截图未记录选区，无法刷新截图"), GyanisScribe::Gui::ToastKind::Information);
            return;
        }

        // 选区存的是全局逻辑坐标，抓屏要的是屏内坐标：只在传进去这一刻换算一次
        const auto frame = grabWithAnnotationHidden(m_lastCapture.screenName, GyanisScribe::Core::screenLocalRegion(m_lastSelection, screen->geometry().topLeft()));
        if (!frame)
        {
            emit messageForUser(QString::fromStdString(frame.error().message), GyanisScribe::Gui::ToastKind::Danger);
            return;
        }
        // 这一轮抓到的就是最新那一帧：只换画布不换记录的话，之后本地裁剪裁的仍是刷新之前那一张
        // 来源仍停在开轮时那一份：F5 只换底图，不重取应用与捕获时刻
        m_lastCapture = *frame;
        m_annotationWindow->refreshCapture(*frame);
        // 全屏层再换整屏冻屏：之后滑选框/缩放取的是刷新后的背景，不是开窗时那一张
        if (m_annotationWindow->isFullScreenStage() && frame->frozenScreen)
        {
            m_annotationWindow->refreshFrozenScreen(*frame->frozenScreen);
        }
    }

    void CaptureCoordinator::onCanvasCropped(const QRect &localCanvasRect)
    {
        // 没有记账区域（空白画布、没有区域的窗口截图）：裁剪只改画布，不凭空造一个区域，也不记历史
        if (m_lastSelection.isEmpty())
        {
            return;
        }
        auto *const screen = screenFor(m_lastCapture.screenName);
        if (screen == nullptr)
        {
            // 屏拔掉了就不知道新区域落在哪块屏内：只记一条 warning，不动已有记账
            GyanisScribe::Base::Logger::warning(std::format("本地裁剪时找不到捕获屏幕 {}，区域记账跳过", m_lastCapture.screenName.toStdString()));
            return;
        }

        m_lastSelection  = GyanisScribe::Core::regionAfterCanvasCrop(m_lastSelection, localCanvasRect);
        const auto local = GyanisScribe::Core::screenLocalRegion(m_lastSelection, screen->geometry().topLeft());
        GyanisScribe::Core::rememberRegion(m_dependencies.settings, GyanisScribe::Core::RegionHistoryEntry{local, m_lastCapture.screenName});
    }

    void CaptureCoordinator::onSelectionCommitted(const QRect &globalSelection)
    {
        // 没有记账区域（空白画布、没有区域的窗口截图）：选框只改画布，不凭空造一个区域
        if (m_lastSelection.isEmpty() || globalSelection.isEmpty())
        {
            return;
        }
        auto *const screen = screenFor(m_lastCapture.screenName);
        if (screen == nullptr)
        {
            GyanisScribe::Base::Logger::warning(std::format("选框移动时找不到捕获屏幕 {}，区域记账跳过", m_lastCapture.screenName.toStdString()));
            return;
        }

        m_lastSelection  = globalSelection;
        const auto local = GyanisScribe::Core::screenLocalRegion(m_lastSelection, screen->geometry().topLeft());
        GyanisScribe::Core::rememberRegion(m_dependencies.settings, GyanisScribe::Core::RegionHistoryEntry{local, m_lastCapture.screenName});
    }

    void CaptureCoordinator::copyToClipboard(const QImage &image)
    {
        // 剪贴板带得了透明通道：装饰按「不垫白」来（垫了白，贴到深色底上的投影会围一圈白框）
        const auto decorated = m_dependencies.delivery.decorate(image, false);
        QGuiApplication::clipboard()->setImage(decorated);
        GyanisScribe::Base::Logger::info(std::format("标注结果已交剪贴板：{}×{} 像素", decorated.width(), decorated.height()));
        // 说一句：交剪贴板这一步本来没有任何界面变化，「按了没反应」与「已经进去了」只有这一处能分
        emit messageForUser(GyanisScribe::Base::uiText("已复制到剪贴板"), GyanisScribe::Gui::ToastKind::Success);
    }

    void CaptureCoordinator::printImage(const QImage &image)
    {
        if (image.isNull())
        {
            emit messageForUser(GyanisScribe::Base::uiText("暂无可打印的画面"), GyanisScribe::Gui::ToastKind::Information);
            return;
        }

        QPrinter     printer{QPrinter::HighResolution};
        QPrintDialog dialog{&printer, m_annotationWindow.get()};
        dialog.setWindowTitle(GyanisScribe::Base::uiText("打印标注结果"));
        if (dialog.exec() != QDialog::Accepted)
        {
            // 取消是一种正常收场：什么都没打印，也什么都不用说
            return;
        }

        QPainter painter;
        if (!painter.begin(&printer))
        {
            GyanisScribe::Base::Logger::error("打印没能开始：打印设备没有准备好");
            emit messageForUser(GyanisScribe::Base::uiText("无法开始打印：系统打印设备未就绪。可先保存为文件，再从其他应用打印"), GyanisScribe::Gui::ToastKind::Danger);
            return;
        }
        // 纸面按没有透明通道处理（投影底下垫白）；等比居中用的就是「图片摆进控件」那条既有换算，
        // 打印的摆放不需要第二套适配算法
        const auto decorated = m_dependencies.delivery.decorate(image, true);
        const auto page      = printer.pageLayout().paintRectPixels(printer.resolution());
        const auto target    = GyanisScribe::Core::displayRectFor(page.size(), decorated.size()).translated(page.topLeft());
        painter.drawImage(target, decorated);
        painter.end();
        GyanisScribe::Base::Logger::info(std::format("已送往打印机：{}×{} 像素", decorated.width(), decorated.height()));
        emit messageForUser(GyanisScribe::Base::uiText("已送往打印机"), GyanisScribe::Gui::ToastKind::Success);
    }

    void CaptureCoordinator::scanImage(const QImage &image)
    {
        if (!m_annotationWindow->isRoundActive())
        {
            return;
        }
        BarcodeJob job;
        job.image      = image;
        job.generation = m_roundGeneration;
        job.contentRevision = m_annotation->contentRevision();
        job.kind       = BarcodeJobKind::ScanImage;
        if (m_runningBarcodeJob || m_dispatchingBarcode)
        {
            m_pendingScanJob = std::move(job);
            return;
        }
        launchBarcodeJob(std::move(job));
    }

    void CaptureCoordinator::launchBarcodeJob(BarcodeJob job)
    {
        m_runningBarcodeJob = std::move(job);
        const QImage image  = m_runningBarcodeJob->image;
        const auto   reader = m_barcodeReader;
        // 任务体只持有函数与图的副本：本对象先析构时它仍能把这一项跑完，再由析构等待收尾
        m_barcodeWatcher.setFuture(QtConcurrent::run([reader, image] {
            try
            {
                return reader(image);
            } catch (const std::exception &failure)
            {
                return BarcodeOutcome{std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::InternalError, failure.what()})};
            } catch (...)
            {
                return BarcodeOutcome{std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::InternalError, "unexpected exception"})};
            }
        }));
    }

    void CaptureCoordinator::finishBarcodeJob()
    {
        m_dispatchingBarcode = true;
        // 审核对话框是模态的，期间新来的请求只进队列；收尾时（含异常退出）才放行下一项
        const auto dispatchDone = qScopeGuard([this] {
            m_dispatchingBarcode = false;
            launchNextBarcodeJob();
        });
        BarcodeOutcome outcome{std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::InternalError, "unexpected exception"})};
        try
        {
            outcome = m_barcodeWatcher.result();
        } catch (const QUnhandledException &wrapped)
        {
            try
            {
                if (wrapped.exception())
                {
                    std::rethrow_exception(wrapped.exception());
                }
            } catch (const std::exception &failure)
            {
                outcome = BarcodeOutcome{std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::InternalError, failure.what()})};
            } catch (...)
            {
            }
        } catch (const std::exception &failure)
        {
            outcome = BarcodeOutcome{std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::InternalError, failure.what()})};
        } catch (...)
        {
        }
        auto job = std::exchange(m_runningBarcodeJob, std::nullopt);
        if (!job || job->generation != m_roundGeneration || !m_annotationWindow->isRoundActive())
        {
            return; // 已收场或已换轮：迟到结果静默丢掉，不落到看不见的新画布上
        }
        if (job->kind == BarcodeJobKind::ScanImage)
        {
            // 刷新、裁剪、撤销和打码可能都不换底图 cacheKey；结果只能落到发起时的那份内容上
            if (job->contentRevision != m_annotation->contentRevision())
            {
                emit messageForUser(GyanisScribe::Base::uiText("画布已更新，请重新识别二维码"), GyanisScribe::Gui::ToastKind::Information);
                return;
            }
            if (!outcome)
            {
                emit messageForUser(QString::fromStdString(outcome.error().message), GyanisScribe::Gui::ToastKind::Danger);
                return;
            }
            if (outcome->empty())
            {
                emit messageForUser(GyanisScribe::Base::uiText("未在图像中识别到二维码或条形码"), GyanisScribe::Gui::ToastKind::Information);
                return;
            }
            // 认出多个就报第一个二维的（一维在二维码花纹里偶发假阳性，见 preferredReading）；
            // 提示里说明数量
            const auto preferred = GyanisScribe::Plugins::preferredReading(*outcome);
            if (!preferred)
            {
                return;
            }
            QGuiApplication::clipboard()->setText(preferred->text);
            if (outcome->size() == 1)
            {
                emit messageForUser(GyanisScribe::Base::uiText("已复制识别结果（%1 个字符）").arg(preferred->text.size()), GyanisScribe::Gui::ToastKind::Success);
            } else
            {
                emit messageForUser(GyanisScribe::Base::uiText("识别到 %1 个条码，已复制第一条结果").arg(static_cast<int>(outcome->size())), GyanisScribe::Gui::ToastKind::Success);
            }
            return;
        }

        const auto &canvas = m_annotation->canvas();
        if (canvas.image.isNull() || job->canvasKey != static_cast<quint64>(canvas.image.cacheKey())
            || job->contentRevision != m_annotation->contentRevision())
        {
            emit messageForUser(GyanisScribe::Base::uiText("画布已更新，请重新执行隐私打码"), GyanisScribe::Gui::ToastKind::Information);
            return;
        }
        std::vector<QRect> barcodeBoxes;
        if (outcome)
        {
            barcodeBoxes.reserve(outcome->size());
            for (const auto &reading: *outcome)
            {
                const QRect box = reading.matrix ? reading.box.normalized().intersected(job->image.rect())
                                                 : GyanisScribe::Core::Privacy::expandBarcodeScanline(reading.box, job->image.size(), job->logicalSize);
                if (!box.isEmpty())
                {
                    barcodeBoxes.push_back(box);
                }
            }
        } else if (outcome.error().code == GyanisScribe::Base::ErrorCode::DependencyMissing)
        {
            // 只有缺可选码识别后端才允许跳过：记下原因，清单里不出现二维码项，接着跑文本检测
            GyanisScribe::Base::Logger::warning(std::format("隐私扫描里的二维码识别已跳过：{}", outcome.error().message));
        } else
        {
            // 这次码识别没有完成（异常、后端不支持等）：不能当成「没有码」放进无敏感提示或成功打码
            GyanisScribe::Base::Logger::warning(std::format("隐私扫描里的二维码识别失败：{}", outcome.error().message));
            const std::string reason = outcome.error().message.empty()
                                           ? GyanisScribe::Base::uiTextUtf8("二维码/条形码识别失败。请自行检查后在图像中手动确认")
                                           : GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("二维码/条形码识别失败：{}。请自行检查后在图像中手动确认"), outcome.error().message);
            emit messageForUser(QString::fromStdString(reason), GyanisScribe::Gui::ToastKind::Danger);
            return;
        }

        const auto items = GyanisScribe::Core::Privacy::detectPii(job->ocrResult, barcodeBoxes, job->image.size());
        if (items.empty())
        {
            emit messageForUser(GyanisScribe::Base::uiText("未发现可打码的敏感信息。分享前请自行检查。"), GyanisScribe::Gui::ToastKind::Information);
            return;
        }

        // 审核是用户确认这一步：默认全选也要按下「应用打码」才落笔，取消或一项不选都什么都不改
        GyanisScribe::Gui::PrivacyReviewDialog dialog{items, m_annotationWindow.get()};
        if (dialog.exec() != QDialog::Accepted)
        {
            return;
        }
        const auto selected = dialog.selectedItems();
        if (selected.empty())
        {
            return;
        }

        // 模态期间这一轮可能已经收场，底图也可能被换掉：落笔前用同一对判据复核，不再信 exec 之前那份现场
        if (!m_annotationWindow->isRoundActive())
        {
            emit messageForUser(noActiveAnnotationMessage(), GyanisScribe::Gui::ToastKind::Information);
            return;
        }
        const auto &currentCanvas = m_annotation->canvas();
        if (currentCanvas.image.isNull() || job->image.cacheKey() != currentCanvas.image.cacheKey()
            || job->contentRevision != m_annotation->contentRevision())
        {
            emit messageForUser(GyanisScribe::Base::uiText("画布已更新，请重新执行隐私打码"), GyanisScribe::Gui::ToastKind::Information);
            return;
        }

        // 物理框换到画布逻辑坐标：倍比、留边与夹取都在 Core 的纯函数里，单测按同一份算式钉住
        std::vector<GyanisScribe::Core::RedactionRequest> requests;
        requests.reserve(selected.size());
        for (const auto &item: selected)
        {
            if (const auto rect = GyanisScribe::Core::Privacy::logicalRedactionRect(item.physicalBox, currentCanvas.image.size(), currentCanvas.logicalSize); rect)
            {
                requests.push_back(GyanisScribe::Core::RedactionRequest{.logicalRect = *rect});
            }
        }
        // 全部框都被换算剔掉时不自己再写一句：引擎对空清单给的中文原因就是这里该说的那一句
        if (auto added = m_annotation->addRedactions(requests, dialog.redactionTool()); !added)
        {
            emit messageForUser(QString::fromStdString(added.error().message), GyanisScribe::Gui::ToastKind::Danger);
            return;
        }
        // 数的是实际交给引擎的框：换算后落在画布之外的那些已被剔除，不再算进成功提示
        emit messageForUser(GyanisScribe::Base::uiText("已打码 %1 处；请自行检查后再分享。").arg(static_cast<int>(requests.size())), GyanisScribe::Gui::ToastKind::Success);
    }

    void CaptureCoordinator::launchNextBarcodeJob()
    {
        while (m_pendingPrivacyJob || m_pendingScanJob)
        {
            if (m_runningBarcodeJob || m_dispatchingBarcode)
            {
                return; // 提示的重入可能已经放行了一项
            }
            const bool takePrivacy = m_pendingPrivacyJob.has_value();
            BarcodeJob job = std::move(takePrivacy ? *m_pendingPrivacyJob : *m_pendingScanJob);
            if (takePrivacy)
            {
                m_pendingPrivacyJob.reset();
            } else
            {
                m_pendingScanJob.reset();
            }
            if (job.generation != m_roundGeneration || !m_annotationWindow->isRoundActive())
            {
                continue;
            }
            if (job.contentRevision != m_annotation->contentRevision())
            {
                emit messageForUser(job.kind == BarcodeJobKind::PrivacyScan
                                        ? GyanisScribe::Base::uiText("画布已更新，请重新执行隐私打码")
                                        : GyanisScribe::Base::uiText("画布已更新，请重新识别二维码"),
                                    GyanisScribe::Gui::ToastKind::Information);
                continue;
            }
            if (job.kind == BarcodeJobKind::PrivacyScan)
            {
                const auto &canvas = m_annotation->canvas();
                if (canvas.image.isNull() || job.canvasKey != static_cast<quint64>(canvas.image.cacheKey()))
                {
                    emit messageForUser(GyanisScribe::Base::uiText("画布已更新，请重新执行隐私打码"), GyanisScribe::Gui::ToastKind::Information);
                    continue;
                }
            }
            launchBarcodeJob(std::move(job));
            return;
        }
    }

    void CaptureCoordinator::shareImage(const QImage &image)
    {
        if (m_shareDialog)
        {
            m_shareDialog->show();
            m_shareDialog->raise();
            m_shareDialog->activateWindow();
            return;
        }
        // 对话框拿的是成品副本：标注窗随后关掉也不影响已经渲染的这一张
        auto *dialog = new GyanisScribe::Gui::ShareDialog{image, m_sourceInfo, m_dependencies.settings, m_annotationWindow.get()};
        // 构造只定了窗口模态；销毁时机留给宿主：关掉即释放，这里这份 QPointer 随即变空
        dialog->setAttribute(Qt::WA_DeleteOnClose, true);
        m_shareDialog = dialog;
        dialog->show();
    }

    void CaptureCoordinator::openBugReport(const QImage &image)
    {
        // 与隐私扫描同一条判据：关窗后引擎与画布还留着上一轮，迟到的请求不该落到看不见的画布上
        if (!m_annotationWindow->isRoundActive())
        {
            emit messageForUser(noActiveAnnotationMessage(), GyanisScribe::Gui::ToastKind::Information);
            return;
        }
        const auto &canvas = m_annotation->canvas();
        if (image.isNull() || canvas.image.isNull())
        {
            emit messageForUser(GyanisScribe::Base::uiText("当前没有可生成报告的截图"), GyanisScribe::Gui::ToastKind::Information);
            return;
        }

        // 检测图一律取画布原图：用户手画的图形不参与识别，框也就不会错位。
        // 屏幕与时刻优先取画布自己的（重裁、F5 之后它才是这张图的真来源），
        // 窗口与进程只来自本轮来源：画布上不记这两格
        GyanisScribe::Core::BugReport::BugReportCaptureContext context;
        context.logicalSize      = canvas.logicalSize;
        context.devicePixelRatio = canvas.devicePixelRatio;
        context.screenName       = canvas.screenName.isEmpty() ? m_sourceInfo.screenName : canvas.screenName;
        context.capturedAt       = canvas.capturedAt.isValid() ? canvas.capturedAt : m_sourceInfo.capturedAt;
        context.windowTitle      = m_sourceInfo.windowTitle;
        context.processName      = m_sourceInfo.processName;
        m_dependencies.bugReport.openReport(image, canvas.image, context, m_annotationWindow.get());
    }

    void CaptureCoordinator::handlePrivacyScan(const QImage &image, const GyanisScribe::Core::OcrResult &result, const quint64 requestedRevision)
    {
        // 识别是异步的：回来时这一轮标注可能已经收起（Esc、X 或交付出口），引擎与画布却还留着上一轮。
        // 先认轮次再认底图：没有正在编辑的标注时既不该弹审核，也不该往看不见的画布上落笔
        if (!m_annotationWindow->isRoundActive())
        {
            emit messageForUser(noActiveAnnotationMessage(), GyanisScribe::Gui::ToastKind::Information);
            return;
        }

        // 同一条轮次里画布也可能已经刷新或重裁（F5、拖边框），旧框的坐标属于另一张图。
        // 同一份图像素的 cacheKey 不变，换了底图就变——比尺寸更严，同尺寸重裁也能挡住
        const auto &canvas = m_annotation->canvas();
        if (image.isNull() || canvas.image.isNull() || image.cacheKey() != canvas.image.cacheKey())
        {
            emit messageForUser(GyanisScribe::Base::uiText("画布已更新，请重新执行隐私打码"), GyanisScribe::Gui::ToastKind::Information);
            return;
        }
        // 底图没换但内容已变（刷新同图、移动/撤销/已落的打码）：发起时采样到的修订号必须仍是当前值，否则旧框会落到新内容上
        if (requestedRevision != m_annotation->contentRevision())
        {
            emit messageForUser(GyanisScribe::Base::uiText("画布已更新，请重新执行隐私打码"), GyanisScribe::Gui::ToastKind::Information);
            return;
        }

        BarcodeJob job;
        job.image       = image;
        job.ocrResult   = result;
        job.logicalSize = canvas.logicalSize;
        job.canvasKey   = static_cast<quint64>(image.cacheKey());
        job.contentRevision = requestedRevision;
        job.generation  = m_roundGeneration;
        job.kind        = BarcodeJobKind::PrivacyScan;
        if (m_runningBarcodeJob || m_dispatchingBarcode)
        {
            m_pendingPrivacyJob = std::move(job);
            return;
        }
        launchBarcodeJob(std::move(job));
    }

    GyanisScribe::App::CaptureIntent CaptureCoordinator::settingsCaptureIntent() const
    {
        const auto stored = m_dependencies.settings.stringValue(GyanisScribe::Core::kCaptureAfterAction, QString{});
        if (stored.isEmpty())
        {
            return GyanisScribe::App::defaultCaptureIntent();
        }
        const auto parsed = GyanisScribe::App::parseCaptureIntent(stored);
        if (!parsed)
        {
            // 读不出就按默认档走，但原因要落进日志：只把界面悄悄拨回「进标注窗」，
            // 用户会以为自己那一档没保存成功，而实际是配置里那一格的值写歪了
            GyanisScribe::Base::Logger::warning(std::format("设置里的「截完之后」读不出：{}", parsed.error().message));
            return GyanisScribe::App::defaultCaptureIntent();
        }
        return *parsed;
    }

    GyanisScribe::Base::Expected<GyanisScribe::Base::CapturedImage> CaptureCoordinator::grabRegionNow(const QRect &logicalRegion, const QString &screenName)
    {
        // 贴图那条 F5 从这里取图：抓帧的口子在服务上，枢纽只负责把它露出来
        return m_capture->grabRegionNow(logicalRegion, screenName);
    }

    GyanisScribe::Base::Expected<GyanisScribe::Base::CapturedImage> CaptureCoordinator::grabRegionForRefresh(const QRect &logicalRegion, const QString &screenName)
    {
        const auto &source = m_dependencies.captureSource;
        if (!source.supportsNonBlockingGrab())
        {
            // 阻塞来源走既有路径：Qt 抓帧本来就慢，换成 0 超时只会把静态画面也判成失败
            return grabRegionNow(logicalRegion, screenName);
        }

        auto full = source.tryGrabScreenNonBlocking(screenName);
        if (!full)
        {
            // 非阻塞来源只取缓存帧，取不到就快速失败，不回落会阻塞的抓帧
            return std::unexpected(full.error());
        }
        if (m_dependencies.settings.boolValue(GyanisScribe::Core::kCaptureIncludeCursor, GyanisScribe::Core::kDefaultCaptureIncludeCursor))
        {
            const auto sprite = source.grabCursor(full->screenName);
            if (!sprite || sprite->image.isNull())
            {
                GyanisScribe::Base::Logger::warning("这一轮要含鼠标指针（设置里那一档，或遮罩上按 P 翻出来的那一档），但这次取不到指针的形状，交出去的图里没有指针");
            } else
            {
                GyanisScribe::Core::drawCursorInto(*full, *sprite);
            }
        }

        auto cropped = GyanisScribe::Core::cropToLogicalRect(*full, logicalRegion);
        if (cropped)
        {
            cropped->frozenScreen = frozenScreenOf(*full);
        }
        return cropped;
    }

} // namespace GyanisScribe::App
