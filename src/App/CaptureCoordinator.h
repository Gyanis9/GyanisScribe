/**
 * @file CaptureCoordinator.h
 * @brief 截图这一族（枢纽）从控制器里搬出来的落脚处
 * @author Gyanis
 * @date 2026-10-16
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "App/CaptureIntent.h"
#include "App/CommandLine.h"
#include "Base/Types.h"
#include "Core/Capture/CaptureRegion.h"
#include "Core/Capture/SourceInfo.h"
#include "Core/Ocr/OcrTypes.h"
#include "Gui/Controls/Toast.h"
#include "Plugins/Barcode/BarcodeDecoder.h"

#include <QFutureWatcher>
#include <QImage>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QSize>
#include <QString>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QScreen;
class QTimer;

namespace GyanisScribe::Core
{
    class AnnotationEngine;
    class IScreenCaptureSource;
    class ISettingsStore;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Gui
{
    class AnnotationWindow;
    class CaptureService;
    class IconProvider;
    class ShareDialog;
    class ThemeManager;
} // namespace GyanisScribe::Gui

namespace GyanisScribe::Platform
{
    class IPlatformIntegration;
} // namespace GyanisScribe::Platform

namespace GyanisScribe::App
{
    class BugReportCoordinator;
    class DeliveryCoordinator;
    class HistoryCoordinator;
    class OcrCoordinator;
    class PinCoordinator;
    class SceneCleanupGuard;
} // namespace GyanisScribe::App

namespace GyanisScribe::App
{

    /**
     * @brief 回溯热键被进行中的截图或标注挡回时说的那一句
     * @return 中文提示
     * @details 控制器在热键门禁处、回溯协调器在自己的 CaptureFlow 状态里都说这一句；
     *          两处各写一份字面量，改文案迟早会只改一处。
     */
    [[nodiscard]] QString rewindBusyMessage();

    /**
     * @brief 截图这一族：入口 → 延时 → 抓帧 → 按意图交付
     * @details 它是枢纽——交付那一跳要往识别、贴图、标注、落盘、报告五处去，所以依赖在构造时一次给全
     *          （`Dependencies` 是本仓既有形状，AppControllerParts 同款），不各自去摸全局。
     *          要出给用户的话走 messageForUser；命令行那次截图失败还要往 commandLineActionFailed
     *          另交一份（那条路径没有界面可看提示，退出码靠它）。
     */
    class CaptureCoordinator : public QObject
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造依赖：枢纽要往识别、贴图、标注、落盘与报告五处去，缺一条就没有对应的交付路
         * @details 一次把十处依赖收齐，是为了让「这一轮截图交不交得出去」在构造时就定下来：
         *          下面每一项都是引用、都不拥有，生命周期由组装处（AppControllerParts 那一层）保证；
         *          少了哪一条不是运行期发现，而是这个字段根本填不上。
         */
        struct Dependencies
        {
            GyanisScribe::Core::ISettingsStore           &settings;      ///< 延时秒数、选区历史、快捷入口那几档
            GyanisScribe::Platform::IPlatformIntegration &integration;   ///< 前台窗口与能力位
            GyanisScribe::Gui::ThemeManager              &theme;         ///< 标注窗的主题
            GyanisScribe::Gui::IconProvider              &icons;         ///< 标注窗的图标
            GyanisScribe::Core::IScreenCaptureSource     &captureSource; ///< 抓帧来源
            GyanisScribe::App::OcrCoordinator            &ocr;           ///< 交付到识别
            GyanisScribe::App::PinCoordinator            &pins;          ///< 交付到贴图
            GyanisScribe::App::DeliveryCoordinator       &delivery;      ///< 交付到落盘与外部命令
            GyanisScribe::App::HistoryCoordinator        &history;       ///< 未保存截图那一路也要进历史清单
            GyanisScribe::App::BugReportCoordinator      &bugReport;     ///< 把报告窗与扫描交给它，截图枢纽只负责组装这一轮上下文
        };

        /**
         * @brief 构造：把截图服务、标注引擎与标注窗一并建起来（三者同一条命）
         * @param dependencies 依赖集
         * @param parent Qt 父对象
         */
        CaptureCoordinator(Dependencies dependencies, QObject *parent = nullptr);

        /**
         * @brief 析构
         * @note 声明在头、定义在 .cpp：三个成员的唯一指针各指着一个只前向声明的类型
         *       （标注引擎、标注窗、截图服务），析构要在类型完整的 TU 里实例化——
         *       否则 moc 合并 TU（只收头）里内联析构会让严格档的 MSVC 报
         *       「can't delete an incomplete type」（本地 14.51 放过、CI 的 14.44 不放过）。
         */
        ~CaptureCoordinator() override;

        /**
         * @brief 取标注窗（本地裁剪记账与 F5 刷新的接线接缝）
         * @return 复用的标注窗
         * @details 窗、采集服务与选区三者只有这里能同时看到；用例据此驱动「F5 刷新」与「本地裁剪记账」两条路。
         */
        [[nodiscard]] GyanisScribe::Gui::AnnotationWindow &annotationWindow() const noexcept;

        /**
         * @brief 隐私扫描回来了：认码、检测敏感信息、审核，再在画布上批量打码
         * @param image 发起扫描时那一张画布原图，物理像素
         * @param result 识别结果，词框与行框都和 image 同一坐标系
         * @param requestedRevision 发起扫描那一刻的画布内容修订号（不是完成时的当前值）；复用标注窗的 contentRevision()
         * @details 画布在识别期间被刷新或重裁时丢弃过期结果并提示重新发起；没有命中只给一句提示，
         *          不弹空清单。用户确认后才落笔，选中项按画布逻辑坐标换算并四周留边，整批可一次撤销。
         *          条码扫描只有缺可选后端（DependencyMissing）才跳过；其余失败按不可用告警，不给「未发现」或成功提示。
         */
        void handlePrivacyScan(const QImage &image, const GyanisScribe::Core::OcrResult &result, quint64 requestedRevision);

        /// 码识别结果：Expected 的错误通道承载后端缺席或异常，调用方不再需要自己的捕获边界
        using BarcodeOutcome = GyanisScribe::Base::Expected<std::vector<GyanisScribe::Plugins::BarcodeReading>>;
        /// 码识别函数：生产走 zxing，用例可注入闸门或抛异常的替身
        using BarcodeReader = std::function<BarcodeOutcome(const QImage &)>;

        /**
         * @brief 换掉码识别函数（仅用例）：替换后立即生效，包括已排队的请求
         * @param reader 识别函数；空函数回落到生产实现
         */
        void setBarcodeReaderForTesting(BarcodeReader reader);

        /**
         * @brief 这一刻有没有一轮从框选或长截图起头的流程在跑
         * @return 流程在跑为 true；整屏、命令行那几路不算
         * @details 回溯选择器与普通截图共用遮罩与标注窗：上一轮还没收场就再铺一层，
         *          遮罩会把用户正在标注的那一窗拍进去。热键据此先把用户挡回当前流程。
         */
        [[nodiscard]] bool isCaptureFlowActive() const noexcept;

        /**
         * @brief 这一刻有没有一轮延时截图在等定时器到点
         * @return 延时还没到点为 true；没有延时或已到点开始抓帧为 false
         * @details 延时期间框选流程标志还没立起来，只看它会让回溯选择器叠到即将抓取的画面上；
         *          热键门禁据此把用户挡回当前流程。
         */
        [[nodiscard]] bool isDelayPending() const noexcept;

        /// 框选截图（热键、托盘、标注窗的「重新截」都从这里进）
        void startInteractive(std::optional<GyanisScribe::App::CaptureIntent> intent = std::nullopt);

        /**
         * @brief 清场后进入框选截图
         * @details 先让开桌面图标与其他窗口，清场前先写标记、成功才铺遮罩；失败把原因说给用户，不铺任何界面。
         *          这一轮的任何结局都在收场处恢复，守卫析构再兜一次。
         */
        void startSceneClearCapture();

        /**
         * @brief 进入元素拾取：遮罩同时按界面元素细分悬停目标
         * @details 与框选同一条交付链，只是悬停优先认元素；不走延时——遮罩铺开就是交互本身。
         *          去向照设置那一格现读，来源在铺遮罩前现取。失败与取消沿用 captureFailed 与
         *          captureCancelled，收场仍走 finishCaptureFlow。
         */
        void startElementPick();

        /**
         * @brief 用回溯缓冲里的一帧进入框选
         * @param frame 回溯帧；屏名与屏内几何仍须对应当前屏幕
         * @details 与 startInteractive 同一条交付链，只是不抓当前屏；去向仍从「截完之后」那一档现读。
         *          回溯帧是早先某一刻的历史画面，这一轮刻意不记任何来源：应用、标题、屏幕与捕获时刻整份留空，
         *          抓帧回来时也不按选区时刻补齐；信息面板因此不出现，文件名里的三格变量回落到 app/window/screen。
         *          不走延时通道：帧已经冻住了，再等几秒只会让画面更旧。
         */
        void startInteractiveWithFrame(const GyanisScribe::Base::CapturedImage &frame);

        /// 整屏截图
        void startFullScreen(std::optional<GyanisScribe::App::CaptureIntent> intent = std::nullopt);

        /// 重复上次选区截图
        void startLastRegion(std::optional<GyanisScribe::App::CaptureIntent> intent = std::nullopt);

        /// 滚动长截图：入口只做「去框那一条区域」，接与收口都在截图服务里
        void startLong();

        /// 空白画布：不进截图，直接把标注窗开在一张白底上
        void startBlankCanvas();

        /// 截前台窗口所在的那块屏（窗口本身由标注窗的候选框住）
        void captureForegroundWindow();

        /// 命令行那一次截图：记下这一轮点名的去处，走同一条抓帧路
        void startCommandLine(const GyanisScribe::App::CommandLineRequest &request);

        /// 按当前屏数抓一次并交回（不弹遮罩，供命令行与「上次区域」那几条路用）
        void captureScreen(const QString &screenName);

        /**
         * @brief 按设置的延时起一轮截图
         * @param begin 到点要走的那一步
         * @details 一次只允许有一个在等：再按一次保留先按的那一个（用户的意图是「我刚按的那次」，
         *          换掉会把他等的那个也撤了）。
         */
        void schedule(std::function<void()> begin);

        /// 抓一块区域就现在（贴图那条 F5 用的口子）：不弹遮罩、不走意图
        [[nodiscard]] GyanisScribe::Base::Expected<GyanisScribe::Base::CapturedImage> grabRegionNow(const QRect &logicalRegion, const QString &screenName);

        /**
         * @brief 刷新贴图时抓一块区域：非阻塞来源走 0 超时缓存帧，抓不到就快速失败
         * @param logicalRegion 屏内逻辑区域
         * @param screenName 屏幕名
         * @return 裁好的帧；阻塞来源或非阻塞来源取不到时按既有口径返回原因
         * @details 只有 supportsNonBlockingGrab() 为真的来源走 tryGrabScreenNonBlocking()，失败不回落会阻塞的抓帧；
         *          其余来源回退 grabRegionNow() 的既有路径，成功后的光标合成、裁切与冻屏信息都保留。
         */
        [[nodiscard]] GyanisScribe::Base::Expected<GyanisScribe::Base::CapturedImage> grabRegionForRefresh(const QRect &logicalRegion, const QString &screenName);

    signals:
        /// 要说给用户的一句话（由控制器决定用气泡还是落日志）
        void messageForUser(const QString &message, GyanisScribe::Gui::ToastKind kind);
        /// 命令行那次截图失败：那条路径没有界面可看提示，退出码靠它
        void commandLineActionFailed(const QString &reason);
        /// 命令行那一次交付完了：成品路径交回控制器（它才知道要不要打到标准输出）
        void commandLineCaptureDelivered(const QString &filePath);
        /**
         * @brief 一轮从框选起头的截图走完了
         * @details 收场口只此一声：取消、失败、非标注交付完、标注窗关闭、屏不可用的剪贴板兜底都在这里汇合。
         *          每个流程最多发一次（流程标志防重）；回溯协调器靠它恢复抓帧。
         */
        void captureFlowFinished();

    private:
        /// 「截完之后」那一档从设置现读：读不出按默认档走并把原因落进日志
        [[nodiscard]] GyanisScribe::App::CaptureIntent settingsCaptureIntent() const;

        /**
         * @brief 结束这一轮从框选起头的截图
         * @details 没起过这一轮（整屏、命令行那几路）时不发信号：收场只说给真正起过流程的人听。
         *          先复位再发：接收方在槽里再起一轮时，不会被这一次的复位误伤。
         */
        void finishCaptureFlow();

        /**
         * @brief 抓帧回来：记下这一轮，再按意图交付
         * @param image 抓到的帧
         * @details 正常截图先从帧里补齐屏幕与捕获时刻；回溯轮次据标记跳过补齐，来源保持整份为空。
         */
        void handleCaptured(const GyanisScribe::Base::CapturedImage &image);

        /**
         * @brief 记下这一轮截图的前台来源
         * @details 只在用户真的发起截图时调用；取不到时留空且不弹提示——元数据拿不到不挡截图。
         *          每一轮顺带清掉回溯标记：取消的回溯不会把下一轮正常截图误认成回溯轮次。
         */
        void noteForegroundSource();

        /// 按这一轮点名的意图把成品交出去（识别/剪贴板/存文件/快速保存/贴到屏幕/标注）
        void deliverFrame(const QImage &image, QScreen &screen);

        /// 命令行那一条路按点名的去处依次交付（先盘上那份、再剪贴板、最后贴到屏幕）
        void deliverCommandLineOutputs();

        /// 标注窗请求复制（同一套装饰口径：剪贴板带得了透明通道，不垫白）
        void copyToClipboard(const QImage &image);

        /// 标注窗请求打印：开系统打印对话框，按纸面等比居中画上去
        void printImage(const QImage &image);

        /// 标注窗请求识别二维码/条形码：认出来就复制到剪贴板并报一声
        void scanImage(const QImage &image);

        /// 标注窗请求美化分享：开一扇窗口模态的美化对话框，同一时刻只留一扇
        void shareImage(const QImage &image);

        /**
         * @brief 标注窗请求 Bug 报告：把当前画布与这一轮来源交给报告协调器
         * @param image 标注窗交出的成品，物理像素
         * @details 没有正在编辑的标注时只给一句提示：引擎与画布在关窗后还留着上一轮，
         *          迟到的请求不该落到看不见的画布上。检测图一律取画布原图，
         *          用户手画的图形不参与识别；屏幕与时刻优先取画布自己的，窗口与进程只来自本轮来源。
         */
        void openBugReport(const QImage &image);

        /**
         * @brief 标注窗请求刷新截图（F5）：重抓这一轮截过的那块地方换底图，标注留着
         * @details 抓哪块屏、哪块区域由本协调器按开窗时记下的捕获种类与选区决定：窗口只报「要刷新」。
         *          长图拼接出来的底图没法按区域重抓、空白画布与没记区域的窗口也没有可重抓的地方；
         *          尺寸对不上说明画的标注与重抓的帧不是一回事，这些情况都只提示不动画布。
         */
        void refreshLastCapture();

        /**
         * @brief 藏起标注窗、工具栏与信息面板抓一块区域，抓完把几何摆回并重新露出
         * @param screenName 目标屏幕名
         * @param region 该屏内的逻辑区域
         * @return 抓到的帧；抓帧失败时原因原样交回，画布与标注都不动
         * @details 标注窗、工具栏与信息面板盖着的正是要抓的那一块：不藏就把它自己拍进底图。
         *          先记下几何，三块一起收，藏完让事件循环把这次隐藏落到屏上，抓完恢复几何——
         *          失败时也不许把窗留在屏外。重露时把窗口抬到最前并重新激活：连按 F5 的下一颗键
         *          要落回这扇窗；信息面板按本轮策略恢复，用户亲手收起的那一块不会复活。
         */
        [[nodiscard]] GyanisScribe::Base::Expected<GyanisScribe::Base::CapturedImage> grabWithAnnotationHidden(const QString &screenName, const QRect &region);

        /**
         * @brief 本地裁剪把画布缩小了：按局部矩形缩小捕获区域并记账，绝不重抓
         * @param localCanvasRect 裁剪后画布在旧画布里的局部逻辑矩形
         * @details 没记区域（空白画布、没有区域的窗口截图）时什么都不记，F5 仍按无区域处理；
         *          捕获屏幕已不存在时只记一条 warning。区域与屏幕名只有协调器这一份。
         */
        void onCanvasCropped(const QRect &localCanvasRect);

        /**
         * @brief 全屏流选框落定：按新选框更新捕获区域并记账，不重抓
         * @param globalSelection 新选框，全局逻辑坐标
         * @details 没记区域（空白画布、没有区域的窗口截图）时什么都不记；屏幕不在时只记一条 warning。
         */
        void onSelectionCommitted(const QRect &globalSelection);

        /// 标注意图在抓取前暂留遮罩，等标注层首帧再收
        void holdOverlaysForAnnotationIntent();

        /// 后台码识别的一项请求：结果回来时按发起时的轮次与画布对号入座
        enum class BarcodeJobKind
        {
            ScanImage,
            PrivacyScan,
        };
        struct BarcodeJob
        {
            QImage                                image;
            GyanisScribe::Core::OcrResult         ocrResult;
            QSize                                 logicalSize;
            quint64                               canvasKey  = 0;
            quint64                               generation = 0;
            quint64                               contentRevision = 0;
            BarcodeJobKind                        kind       = BarcodeJobKind::ScanImage;
        };

        /// 把一项码识别交给线程池：一次只跑一项，函数与图按值带走，任务体不碰本对象
        void launchBarcodeJob(BarcodeJob job);
        /// 后台码识别回来了（界面线程）：处理或丢弃结果，再把排队的下一项放出去
        void finishBarcodeJob();
        /// 放行排队中的下一项；已过期、已收场或画布已换的项直接丢掉
        void launchNextBarcodeJob();

        Dependencies                                          m_dependencies;
        std::unique_ptr<GyanisScribe::Gui::CaptureService>    m_capture;                                             ///< 截图编排
        std::unique_ptr<GyanisScribe::Core::AnnotationEngine> m_annotation;                                          ///< 标注引擎，跨轮次保留（载入新帧会清空）
        std::unique_ptr<GyanisScribe::Gui::AnnotationWindow>  m_annotationWindow;                                    ///< 标注窗口，复用同一把工具栏
        std::unique_ptr<GyanisScribe::App::SceneCleanupGuard> m_sceneGuard;                                          ///< 清场守卫，首次用到才建
        GyanisScribe::App::CaptureIntent                      m_intent = GyanisScribe::App::CaptureIntent::Annotate; ///< 这一帧截完要去做的事
        GyanisScribe::Core::CaptureSourceInfo                 m_sourceInfo;                                          ///< 本轮截图的前台来源，随历史记账一起交出去；回溯轮次整份为空
        GyanisScribe::App::CaptureOutputSet                   m_commandLineOutputs;                                  ///< 命令行那一次点名的去处，已按交付顺序排好
        QString                                               m_commandLineExec;                     ///< --exec 写的那一条命令；只在 m_commandLineExecGiven 为真时压过设置里那一格
        bool                                                  m_commandLineExecGiven      = false;   ///< 命令行到底给没给 --exec：给了就只跑那一条
        bool                                                  m_commandLineActive         = false;   ///< 正在跑命令行那次截图：失败路径要往 commandLineActionFailed 也交一份
        bool                                                  m_captureFlowActive         = false;   ///< 有一轮框选起的流程在跑：收场信号只发一次
        bool                                                  m_sceneClearPending         = false;   ///< 这一轮清过场，收场时要恢复
        bool                                                  m_rewindRound               = false;   ///< 这一轮从回溯换帧起头：抓帧回来不补屏幕与时刻，来源整份留空
        bool                                                  m_longCapturePendingPrivacy = false;   ///< 这一轮长截图落地后是否自动打码
        QTimer                                               *m_delayTimer                = nullptr; ///< 延时截图那一枚，一次只允许有一个在等
        std::function<void()>                                 m_pendingCapture;                      ///< 延时到点要走的那一步，随定时器一起活到触发
        GyanisScribe::Base::CapturedImage                     m_lastCapture;                         ///< 本轮抓到的帧，贴图与识别要用它定位
        QRect                                                 m_lastSelection;                       ///< 本轮选区（全局逻辑坐标），标注窗与贴图的位置来源
        GyanisScribe::Core::CaptureKind                       m_captureKind = GyanisScribe::Core::CaptureKind::InteractiveRegion; ///< 这一轮怎么截的：决定选区与能否刷新
        QPointer<GyanisScribe::Gui::ShareDialog>              m_shareDialog;                         ///< 美化对话框，关掉即自毁，不拥有
        BarcodeReader                                         m_barcodeReader;                       ///< 码识别函数：生产走 zxing，用例可换成闸门或抛异常的替身
        QFutureWatcher<BarcodeOutcome>                        m_barcodeWatcher;                      ///< 把后台码识别结果送回界面线程
        std::optional<BarcodeJob>                             m_runningBarcodeJob;                   ///< 正在线程池里跑的那一项
        std::optional<BarcodeJob>                             m_pendingScanJob;                      ///< 忙时排队的「识别二维码」
        std::optional<BarcodeJob>                             m_pendingPrivacyJob;                   ///< 忙时排队的隐私扫描
        quint64                                               m_roundGeneration           = 0;       ///< 标注轮次：每开一轮加一，迟到结果按它认门
        bool                                                  m_dispatchingBarcode        = false;   ///< 正在界面线程处理结果/跑模态审核：期间新请求只排队
    };

} // namespace GyanisScribe::App
