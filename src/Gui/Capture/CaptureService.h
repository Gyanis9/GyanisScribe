/**
 * @file CaptureService.h
 * @brief 截图编排的实现：抓帧、裁选区、记住上次区域、铺遮罩框选
 * @author Gyanis
 * @date 2026-10-09
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Core/Capture/FrameStitch.h"
#include "Core/Capture/ICaptureService.h"
#include "Core/Rewind/FrameChangeDetector.h"
#include "Base/Types.h"

#include <QPointer>
#include <QRect>
#include <QString>
#include <QTimer>

#include <memory>
#include <optional>
#include <vector>

namespace GyanisScribe::Core
{
    class IScreenCaptureSource;
    class ISettingsStore;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Gui
{
    class CaptureOverlay;
    class LongCaptureHud;
} // namespace GyanisScribe::Gui

namespace GyanisScribe::Platform
{
    class IPlatformIntegration;
} // namespace GyanisScribe::Platform

namespace GyanisScribe::Gui
{

    /**
     * @brief 截图服务实现
     * @details 抓帧走注入的 Core::IScreenCaptureSource，选区换算走 ScreenUtils，本类只做编排与记账：
     *          三者都能替身替换，容器里没有真屏幕也跑得动用例。
     * @warning 只在 GUI 线程上使用；跨线程投递到那一层时，CapturedImage 与 Error 要先注册元类型，
     *          否则 QueuedConnection 会在运行期丢消息（Record 与 Ocr 那一批会碰到这条）。
     */
    class CaptureService : public Core::ICaptureService
    {
        Q_OBJECT

    public:
        /**
         * @brief 绑定抓帧来源、配置与平台集成
         * @param source 抓帧来源，生命周期必须长于本服务
         * @param settings 配置存储，用于读写「上次区域」那两项，生命周期必须长于本服务
         * @param integration 平台集成，只用来问「屏上有哪些窗口」，生命周期必须长于本服务
         * @param parent QObject 父对象，默认无
         */
        CaptureService(const Core::IScreenCaptureSource &source, Core::ISettingsStore &settings, const Platform::IPlatformIntegration &integration, QObject *parent = nullptr);

        /**
         * @brief 析构服务，顺带收掉还开着的遮罩
         */
        ~CaptureService() override;

        CaptureService(const CaptureService &)            = delete;
        CaptureService &operator=(const CaptureService &) = delete;

        /**
         * @brief 抓一块屏幕并把整帧交给标注层，接口语义见 Core::ICaptureService::captureFullScreen()
         * @param screenName 目标屏幕名，空串取光标所在那块
         * @details 抓的是整帧，抓成后再顺带做一份全屏冻屏（区域按屏内 0,0 记，屏名与缩放比跟帧走）
         *          交给标注层用，标注层因此不必再抓一次屏。交付前按这一轮的「含指针」档决定是否把指针画进成品；
         *          抓帧失败的原因原样交回，不在这里补一个按 0 处理的形状。
         */
        void captureFullScreen(const QString &screenName = {}) override;

        /**
         * @brief 抓指定区域、按设置切圆角、记账后交付，接口语义见 Core::ICaptureService::captureRegion()
         * @param logicalRegion 该屏内的逻辑矩形
         * @param screenName 目标屏幕名，空串取光标所在那块
         * @details 重写基类接口：先抓整帧再裁选区，成功后才把选区写进配置——
         *          失败也记的话，一次坏抓图会把用户上次的好选区顶掉。
         */
        void captureRegion(const QRect &logicalRegion, const QString &screenName = {}) override;

        /**
         * @brief 就地重抓一块区域：抓好交回，不出 captured、不记选区
         * @param logicalRegion 该屏内的逻辑矩形
         * @param screenName 目标屏幕名，空串取光标所在那块
         * @return 裁好的那一块；抓帧或裁剪失败时交回原因
         * @details 刷新截图（标注窗里按 F5）走这条：它不是一次新截图，不该触发「截图完成」
         *          那一串反应（音效、自动保存、意图分派），也不该往最近选区里再记一遍。
         */
        [[nodiscard]] Base::Expected<Base::CapturedImage> grabRegionNow(const QRect &logicalRegion, const QString &screenName = {});

        /**
         * @brief 抓一个窗口原样交出、不裁剪也不合成指针，接口语义见 Core::ICaptureService::captureWindow()
         * @param windowHandle 平台窗口句柄
         * @details 平台抓到什么就交什么：不裁剪、不做圆角、也不合成鼠标指针——指针落点要按窗口左上角换算，
         *          而抓别人的窗口时那份逻辑几何拿不齐，硬画只会把指针画歪。
         */
        void captureWindow(quintptr windowHandle) override;

        /**
         * @brief 收下这一轮遮罩里用 `P` 翻出来的「成品含不含指针」
         * @param included nullopt 表示回到配置里那一档
         * @details 遮罩只报意图，画不画指针由本服务在交付前决定；这一档只活到下一次 `deliver`，
         *          没有遮罩参与的那几路（托盘、热键、命令行）不受它影响。
         */
        void setCursorIncludedForRound(std::optional<bool> included);

        /**
         * @brief 按选区历史重抓最近那一块，接口语义见 Core::ICaptureService::captureLastRegion()
         * @details 读配置里的选区历史，取最近那一条按原屏重抓这块；其余几条留给框选态的 `R`/`Shift+R` 循环挑。
         *          历史为空时交回 InvalidArgument 并指出先框选一次或改用区域截图，不让这个入口静默失败。
         */
        void captureLastRegion() override;

        /**
         * @brief 铺遮罩进入框选、不带长截图与元素拾取两档，接口语义见 Core::ICaptureService::startInteractive()
         * @details 与元素拾取、滚动长截图共用 beginInteractive() 那一层遮罩，这里只是不带「长截图」与「元素拾取」两档：
         *          开一轮遮罩的前置条件、失败分支（上一轮长截图还没收口、Qt 报告不出屏幕）都在那一处统一收口。
         */
        void startInteractive() override;

        /**
         * @brief 铺遮罩进入元素拾取、平台不支持时交回原因，接口语义见 Core::ICaptureService::startElementPick()
         * @details 平台不承诺界面元素时交回 PlatformUnsupported，并指出直接框选这条替代做法：
         *          铺一张认不出任何元素的遮罩只会让用户以为功能坏了。
         */
        void startElementPick() override;

        /**
         * @brief 用回溯缓冲里的一帧进入框选
         * @param frame 回溯帧；screenName 与 logicalRegion 必须仍对应当前屏幕
         * @details 不抓帧、不提供窗口候选/元素链、不合成指针；框选后走 finishRegion 同一条交付链。
         *          屏幕布局变了（拔屏、换分辨率、改名）就拒绝并说明出路：照旧铺一张遮罩会把
         *          一块对不上的历史画面当成可截的当前画面。
         */
        void startInteractiveWithFrame(const Base::CapturedImage &frame);

        /**
         * @brief 收掉遮罩、有遮罩可收时才发 captureCancelled，接口语义见 Core::ICaptureService::cancelInteractive()
         * @details 只有确实收掉了一层遮罩才发 captureCancelled 那条信号：
         * 托盘或热键多按一次 Esc 不该冒出一条「已取消」，
         *          也顺带清掉「交付后暂留遮罩」这一档。
         */
        void cancelInteractive() override;

        /**
         * @brief 铺遮罩框出区域后按帧接成长图，接口语义见 Core::ICaptureService::startLongCapture()
         * @details 与 startInteractive 共用同一层遮罩：先把区域框出来，之后由计时器
         *          反复抓这一块并接上新的几行；接好的长图照样从 captured 交出去。
         */
        void startLongCapture() override;

        /**
         * @brief 用给定的区域起一轮滚动拼接
         * @param logicalRegion 该屏内的逻辑矩形
         * @param screenName 目标屏幕名，空串取光标所在那块
         * @param frozenFrame 可选的遮罩冻帧：给了就裁它当第一帧，没给才现抓一帧
         * @details 这一块就是以后每一帧的取样框，位置不再变；第一帧当场接成开头。
         *          上一轮还没收口时先把上一轮作废（发 captureCancelled），不静默吞掉任何一次请求。
         *          第一帧要裁遮罩冻帧：收遮罩与抓屏之间焦点还没交还被截窗口，现抓的那一帧里
         *          标题栏还是失活态，250ms 后的实时帧已是激活态，第一段接缝会整片对不上。
         */
        void captureLongRegion(const QRect &logicalRegion, const QString &screenName = {}, const Base::CapturedImage *frozenFrame = nullptr);

        /**
         * @brief 抓一帧接上去
         * @details 计时器到点调这一条，用例也直接调这一条：判据因此不必等节拍。
         *          接不上（抓帧失败、宽度对不上）时当场收口并把原因从 captureFailed 交回。
         */
        void grabNextLongFrame();

        /**
         * @brief 收口这一轮：把接好的长图当成一次普通截图交出去
         */
        void finishLongCapture();

        /**
         * @brief 作废这一轮：停表、收控制条、发 captureCancelled
         */
        void cancelLongCapture();

        /**
         * @brief 数一数取帧定时器的 timeout 上挂着几条连接（只给用例用）
         * @return 连接条数；修复前每起一轮就多一条
         * @details receivers 是 QObject 的 protected 成员，从派生类里露出来才能被外部用例读到：
         *          每轮 connect 一次而收口只 stop 的缺陷，只能从这一处观察。
         */
        [[nodiscard]] int longTimerConsumerCountForTesting() const;

        /**
         * @brief 抓一轮实时帧（计时器与用例共用）
         * @details 只动 live 槽位；同缓存帧/同像素帧不换底图；连续失败到上限就把该槽位关掉。
         */
        void refreshLiveFrames();

        /// 实时取景计时器此刻是否在跑（只给用例用）
        [[nodiscard]] bool livePreviewActiveForTesting() const;

        /**
         * @brief 交付后先不收遮罩，等标注层画完首帧再收
         * @details 全屏选框层与初始遮罩是同一张冻屏；先收遮罩会露出实时桌面的一帧。
         *          标记只作用于接下来这一次交付；releaseOverlays 或取消会清掉它。
         */
        void holdOverlaysAfterDelivery();

        /// 收起暂留的遮罩并清掉暂留标记
        void releaseOverlays();

        /// 屏上是否还有可见遮罩（只给用例用）
        [[nodiscard]] bool overlayVisibleForTesting() const;

    private:
        /// 一块屏的遮罩连同它的实时取景状态：屏名、最后一帧与失败计数都留在这里，收遮罩时一起清
        struct OverlayState
        {
            QPointer<CaptureOverlay> overlay;
            QString                  screenName;
            Base::CapturedImage      latest;
            int                      consecutiveFailures = 0;
            bool                     live                = false;
            /// 最后一帧的轻量指纹：整图像素比较 4K 一帧要 2.6ms，指纹只把新帧缩一次 64×36
            Core::FrameFingerprint   latestFingerprint;
        };

        /// 把 QObject 的 protected receivers 露出来的定时器：只服务用例里那一条连接数判据
        struct ReceiverCountingTimer final : QTimer
        {
            using QTimer::receivers;
        };

        /**
         * @brief 把一次抓帧结果转成信号
         * @param result 抓帧或裁剪的结果
         */
        void deliver(const Base::Expected<Base::CapturedImage> &result);

        /**
         * @brief 对裁好的选区做成品加工、记选区并交付
         * @param frame 裁好的选区（失败时原样交付）
         * @param logicalRegion 该屏内的逻辑选区
         * @details 圆角、选区记账与交付这一串只此一处：冻帧裁切与重新抓屏两条来源共用。
         */
        void finishRegion(Base::Expected<Base::CapturedImage> frame, const QRect &logicalRegion);

        /**
         * @brief 按设置把鼠标指针合成进整帧
         * @param frame 刚抓好的整帧（可能已经失败）
         * @return 开关关着、抓帧本身失败、或本平台取不到指针形状时原样返回；否则返回画好指针的那一帧
         * @details 只在整帧上画：裁选区排在后面，选区里带不带指针由选区自己决定，
         *          不必在裁完之后再来一次坐标换算。取不到形状时写一条日志说明这次不含指针，
         *          不悄悄按「含了」交下去。
         */
        [[nodiscard]] Base::Expected<Base::CapturedImage> withCursorIfWanted(const Base::Expected<Base::CapturedImage> &frame) const;

        /**
         * @brief 这一轮成品要不要含鼠标指针
         * @details 遮罩里按 `P` 翻出来那一档优先（只管这一轮，`deliver` 之后就还回配置那一路）；
         *          没有遮罩参与的那几路（托盘、热键、命令行）照旧读设置里那一格。
         */
        [[nodiscard]] bool cursorIncludedForThisRound() const;

        /**
         * @brief 收掉全部遮罩，不发任何信号
         */
        void closeOverlays();

        /**
         * @brief 问平台要这一轮的窗口候选（全局逻辑矩形，按 z 序）
         * @return 平台没这能力、或给不出时返回空表——遮罩就退回「只做手动框选」
         */
        [[nodiscard]] std::vector<QRect> windowCandidates() const;

        /**
         * @brief 悬停点的元素链：问平台要光标处一摞界面元素，送回顾问的那张遮罩
         * @param overlay 发起问询的遮罩，问完把结果送回它
         * @param globalLogicalPoint 光标的全局逻辑坐标
         * @details 同一个点不重复问：遮罩的悬停点可以连着两次落在同一格，而每次问都是
         *          一串跨进程调用。排除名单把在屏的遮罩窗全交进去——UIA 命中穿不过置顶窗，
         *          不排除的话认到的就是遮罩自己。问不出来时把空链送回去（退回只认窗口），
         *          失败原因只报一次，别跟着鼠标一路刷日志。
         *          元素模式先问带描述的链，横幅与 `I` 靠它给上下文；描述拿不到或是空链时
         *          退回矩形链，框选与窗口回退照旧可用。
         */
        void queryElementChain(CaptureOverlay *overlay, const QPoint &globalLogicalPoint);

        /**
         * @brief 合并窗口到点：只查最后一次悬停点
         * @details 遮罩已经销毁就丢掉这一批：QPointer 为空说明那个窗口不在了，结果也没处送。
         */
        void flushPendingHoverQuery();

        /**
         * @brief 在屏遮罩的窗口句柄，交给平台当元素命中的排除名单
         * @return 每张还在的遮罩一份句柄；还没建出原生窗口的那些跳过
         */
        [[nodiscard]] std::vector<quintptr> overlayHandles() const;

        /**
         * @brief 铺遮罩进入框选
         * @param longCapture 真表示选完区域之后接长图，假表示选完就截这一张
         * @param elementPick 真表示这一轮按元素拾取铺：横幅与悬停查询走元素这一侧，
         *        窗口候选仍作为回退送进遮罩
         */
        void beginInteractive(bool longCapture, bool elementPick = false);

        /**
         * @brief 控制条的读数
         * @param grew 这一帧是否接出了新的一段
         * @return 中文文本，写明当前逻辑高度与「还在接 / 这段没动」
         */
        [[nodiscard]] QString longReadout(bool grew) const;

        /**
         * @brief 收掉这一轮的计时器与控制条
         * @details 三条出口（完成、取消、接不上）都走这里：漏一条就会留下一张每 250ms 抓一次屏的计时器
         */
        void stopLongRound();

        /**
         * @brief 关掉控制条
         */
        void closeLongHud();

        /**
         * @brief 把控制条摆在选区之外
         * @details 摆在选区里就会被自己拍进去，接缝从此对不上。
         */
        void placeLongHud();

        const Core::IScreenCaptureSource     &m_source;                         ///< 抓帧来源
        Core::ISettingsStore                 &m_settings;                       ///< 「上次区域」的读写处
        const Platform::IPlatformIntegration &m_integration;                    ///< 窗口候选与界面元素的来源，不拥有
        std::vector<OverlayState>             m_overlays;                       ///< 在屏的遮罩与各自的实时取景槽位，每块屏一张；窗口自己析构后要认得空指针
        bool                                  m_holdOverlaysAfterDelivery = false; ///< 交付后先不收遮罩，等标注层首帧
        ReceiverCountingTimer                 m_longTimer;                      ///< 滚动拼接的取帧节拍，只在有选区之后跑
        QTimer                                m_liveTimer;                      ///< 实时取景的刷新节拍，只在有 live 槽位时跑
        QTimer                                m_hoverQueryTimer;                ///< 悬停查询的合并窗口：连发移动只查最后一次
        QPointer<CaptureOverlay>              m_pendingHoverOverlay;            ///< 等着查询的那张遮罩，销毁后为空
        std::optional<QPoint>                 m_pendingHoverPoint;              ///< 窗口内最后一次悬停点，空即没有待查
        QPointer<LongCaptureHud>              m_longHud;                        ///< 长截图控制条，一轮一个
        Base::CapturedImage                   m_longImage;                      ///< 这一轮的成品元数据；像素由 m_longStitcher 持有，收尾时才拷回来
        std::optional<Core::FrameStitcher>    m_longStitcher;                   ///< 这一轮的累加器；与 m_longActive 一起立、一起清
        QRect                                 m_longRegion;                     ///< 反复抓的那块区域，该屏内的逻辑坐标
        QString                               m_longScreenName;                 ///< 这一轮所在的那块屏
        std::optional<QPoint>                 m_lastElementQuery;               ///< 上一格问过的悬停点，同一个点不重复问
        std::optional<bool>                   m_cursorOverride;                 ///< 这一轮遮罩里按 `P` 翻出来的「成品含不含指针」；空即照配置
        bool                                  m_elementFailureReported = false; ///< 元素问询的失败原因本轮是否已经报过
        bool                                  m_elementPickMode        = false; ///< 这一轮是不是元素拾取；收遮罩即复位
        bool                                  m_longActive             = false; ///< 正在按节拍接帧
    };

} // namespace GyanisScribe::Gui
