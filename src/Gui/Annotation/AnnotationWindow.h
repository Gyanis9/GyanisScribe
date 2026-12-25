/**
 * @file AnnotationWindow.h
 * @brief 标注窗口：显示选区那一块画面，带一把浮在旁边的工具栏
 * @author Gyanis
 * @date 2026-10-09
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Core/Capture/SourceInfo.h"
#include "Gui/Annotation/AnnotationToolbarBridge.h"
#include "Gui/Annotation/AnnotationToolbar.h"
#include "Gui/Annotation/AnnotationView.h"

#include <QTimer>
#include <QWidget>

#include <memory>
#include <optional>

class QCloseEvent;
class QEvent;
class QMoveEvent;
class QResizeEvent;

namespace GyanisScribe::Base
{
    struct CapturedImage;
} // namespace GyanisScribe::Base

namespace GyanisScribe::Core
{
    class ISettingsStore;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Core
{
    class IAnnotationEngine;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Gui
{

    /**
     * @brief 键盘快捷键映射到的动作
     * @details 用例按这张表逐个钉：界面上的按键含义一旦改了，用户肌肉记忆就改了。
     */
    enum class ShortcutAction
    {
        None,            ///< 不归标注窗口管，交回给 Qt 继续分发
        Close,           ///< 关闭并丢弃标注
        Copy,            ///< 复制整张成品到剪贴板
        Save,            ///< 存成文件
        Pin,             ///< 贴到屏幕上
        Ocr,             ///< 识别文字
        Print,           ///< 打印（不关窗：打印取消或打完，编辑现场都还在）
        Undo,            ///< 撤销一步
        Redo,            ///< 重做一步
        DeleteSelection, ///< 删掉选中的图形（多选时整组）
        NudgeSelection,  ///< 把选中的图形挪一格（按住 Shift 是大步）
        CopyShape,       ///< 把选中的图形复制进引擎内的剪贴板
        PasteShape,      ///< 把剪贴板里的图形粘到画布上
        RaiseSelection,  ///< 选中的图形上移一层
        LowerSelection,  ///< 选中的图形下移一层
        BringToFront,    ///< 选中的图形置顶
        SendToBack,      ///< 选中的图形置底
        Refresh,         ///< 刷新截图：重抓这块区域换底图，标注留着
    };

    /**
     * @brief 把按键翻成动作
     * @param key 事件里的键值
     * @param modifiers 当时的修饰键
     * @return 对应动作；不在表内的返回 None
     * @note Ctrl+Shift+Z 与 Ctrl+Y 都算重做：两个习惯都要照顾到，少认一个用户就以为重做坏了
     * @note 方向键（带不带 Shift）是微调；Ctrl+Shift+↑/↓ 改层序、Ctrl+Shift+Home/End 置底/置顶，
     *       带 Ctrl 的其它方向键交回 Qt：行内文字框在它那儿是按词移光标。
     * @note Ctrl+C 的「没选中就复制整图」由窗口分派时判：快捷键表只报意图，看状态的话表就不好逐条钉
     */
    [[nodiscard]] ShortcutAction shortcutActionFor(int key, Qt::KeyboardModifiers modifiers);

    /**
     * @brief 把按键翻成要切过去的标注工具
     * @param key 事件里的键值
     * @param modifiers 当时的修饰键
     * @param settings 配置存储：键位从 Gui/Controls/AppShortcuts.h 那份清册现读
     * @return 那一档工具；没有一档认这颗键时返回空
     * @details 整颗组合相等才算命中，所以默认那十三颗裸字母照旧，而 Ctrl+Z 这类组合不会被当成换工具。
     *          键位只有清册一处：按钮提示读的是同一处，用户在设置页换过一颗，两边一起跟上。
     *          宿主先按 shortcutActionFor() 分派，撞进既有组合键的那一次归组合键那一档。
     */
    [[nodiscard]] std::optional<Core::ToolKind> toolShortcutFor(int key, Qt::KeyboardModifiers modifiers, const Core::ISettingsStore &settings);

    class CaptureInfoPanel;

    /**
     * @brief 标注窗口
     * @details 窗口本身只放视图；工具栏是独立的浮窗，用 placeToolbar 摆在选区旁边并避开屏幕边缘。
     *          工具栏的信号与快捷键都汇到这里的私有槽，再由本窗口发对外信号——
     *          动作只有「一处入口」，AppController 不需要知道用户是点按钮还是按键盘。
     */
    class AnnotationWindow : public QWidget
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造窗口
         * @param engine 标注引擎，所有权在宿主
         * @param settings 配置存储，字母键位从 Gui/Controls/AppShortcuts.h 那份清册现读；生命周期必须长于本窗口
         * @param toolbar 工具栏，所有权交给本窗口（它是本窗口的浮层子窗）
         * @param parent Qt 父对象
         */
        AnnotationWindow(Core::IAnnotationEngine &engine, Core::ISettingsStore &settings, std::unique_ptr<AnnotationToolbar> toolbar, QWidget *parent = nullptr);

        AnnotationWindow(const AnnotationWindow &)            = delete;
        AnnotationWindow &operator=(const AnnotationWindow &) = delete;

        /**
         * @brief 析构窗口
         * @details 信息面板与工具栏都是独立顶层窗，随本窗口一起销毁
         */
        ~AnnotationWindow() override;

        /**
         * @brief 用刚截到的画面开启一轮标注
         * @param captured 截图产物，画布尺寸取它的逻辑尺寸
         * @param screenGeometry 目标屏幕的整块几何，摆放与整屏区域都按它算
         * @param screenAvailable 目标屏幕的可用区，工具栏摆放与居中摆放用它
         * @param captureRegion 这一轮截的是桌面上的哪块全局逻辑区域；空白画布与没有区域的窗口留空
         * @param source 这一帧的来源：应用、窗口标题、屏幕与捕获时刻；空白画布、回溯换帧等没有来源的调用留空
         * @details 会载入画布、清掉上一轮的图形，并按 placeToolbar 重新摆工具栏。
         */
        void startAnnotation(const Base::CapturedImage &captured, const QRect &screenGeometry, const QRect &screenAvailable, const QRect &captureRegion,
                             const Core::CaptureSourceInfo &source = {});

        /**
         * @brief 下一次载入底图后自动发起一次隐私打码
         * @param enabled 置真表示下一轮开窗时自动发；发出后自动清掉
         * @details 长截图交付时由协调器置位：拼接后的长图默认扫一遍，普通截图不受影响。
         */
        void setAutoPrivacyOnLoad(bool enabled);

        /// 浮着的工具栏，测试与调试用它核对摆放
        [[nodiscard]] AnnotationToolbar &toolbar() const noexcept;

        /**
         * @brief 主题切换后重取界面中由手工调色板着色的文字
         * @details 信息面板是跨轮次复用的独立顶层窗，标签的正文色与次要色在建面板时写入；
         *          主题管理器重设全局调色板后要由协调器通知它补回。
         */
        void refreshThemeColors();

        /**
         * @brief 开始整体挪窗：记住起始全局点并先关掉视图更新
         * @param globalPressPoint 按下时的全局坐标
         * @details 挪窗时画面一格没变，每帧重绘是把主线程烧在看不见的工作上。
         */
        void beginWindowMove(const QPoint &globalPressPoint);

        /// 收到一帧新的全局坐标：第一次立即落，之后每 16ms 只取最后一帧
        void requestWindowMove(const QPoint &globalPoint);

        /// 松手：冲刷最后一帧、恢复视图更新并重绘一次，把选区落到最终窗口几何上
        void finishWindowMove();

        /**
         * @brief 窗口失活时的收口：松开空格键，收回挪窗节拍、视图更新与拖到一半的平移和本地裁剪
         * @details changeEvent 在 WindowDeactivate 时调它；离屏用例造不出真正的窗口激活变化，
         *          直接调这一处验证收口本身。
         */
        void retractForDeactivation();

        /**
         * @brief 引擎当前画布
         * @return 画布那一份截图产物；窗口自己不改它
         * @note 测试与调试用它核对换上来的底图，界面各处都经引擎读，不在窗口里另存一份
         */
        [[nodiscard]] const Base::CapturedImage &canvas() const noexcept;

        /**
         * @brief 引擎当前画布内容的修订号
         * @return 底图、已提交图形、撤销或打码变化后递增的号；异步隐私扫描凭它认出结果是否还属于发起时那份内容
         */
        [[nodiscard]] quint64 contentRevision() const noexcept;

        /**
         * @brief 这一刻有没有一轮标注处于编辑中
         * @return 从 startAnnotation 起为 true，收场（reportClosedOnce）之后为 false
         * @details 关窗后引擎与画布还留着上一轮的内容，异步结果回来时外形上看不出区别；
         *          宿主靠这一句分辨「用户还在看这一轮」还是「窗已经关了」，不把审核弹到
         *          一扇看不见的父窗背后，也不往看不见的画布上落笔。
         */
        [[nodiscard]] bool isRoundActive() const noexcept;

        /**
         * @brief 这一轮是不是全屏静止选框层
         * @return 带整屏冻帧的截图（交互框选、整屏、最近区域）为真
         */
        [[nodiscard]] bool isFullScreenStage() const noexcept;

        /**
         * @brief 换上重新抓到的整屏冻屏
         * @param frozen 新冻屏，应与本轮是同一块屏
         * @details 只在全屏层里生效；选框、画布与标注都不动
         */
        void refreshFrozenScreen(const Base::FrozenScreen &frozen);

        /**
         * @brief 这一轮是不是全屏静止选框层
         * @return 带整屏冻帧的截图（交互框选、整屏、最近区域）为真
         * @details 全屏层里窗口铺满捕获屏、选框是屏上一块区域；长图、空白画布与窗口截图仍走小窗
         */
        [[nodiscard]] bool fullScreenStageForTesting() const noexcept;

        /**
         * @brief 这一轮标注窗收到的来源（只读接缝）
         * @return 本轮来源；空白画布、回溯换帧等没有来源的轮次为一份空来源
         * @details 来源只在 startAnnotation 那一刻写入；用例据此核对传递结果，不提供改写入口。
         */
        [[nodiscard]] const Core::CaptureSourceInfo &captureSourceForTesting() const noexcept;

        /**
         * @brief 信息面板这一刻可见不可见
         * @return 面板已建且露在桌面上为真
         */
        [[nodiscard]] bool isInfoPanelVisible() const noexcept;

        /**
         * @brief 信息面板四行文本拼起来的一份摘要
         * @return 应用、窗口、屏幕与时刻按顺序以换行相连；面板没建时为空串
         * @note 只给用例核对字段是否落到面板上，界面各处不读这一份
         */
        [[nodiscard]] QString infoPanelText() const;

        /**
         * @brief 信息面板本身（只读接缝）
         * @return 面板指针；还没建过时为 nullptr
         * @details 面板是独立顶层窗，不在本窗口的子控件树里；用例按对象名从它身上取标签与关闭按钮。
         */
        [[nodiscard]] QWidget *infoPanelForTesting() const noexcept;

        /**
         * @brief 抓屏前收起这一轮的浮层
         * @details 标注窗、工具栏与信息面板都盖在要抓的那块屏上，只藏窗口会把另外两块拍进底图。
         *          记下窗口与工具栏这一刻是否露着，与 restoreOverlaysAfterCapture 成对使用；
         *          信息面板不记当时的可见态，恢复时按本轮策略重算，用户亲手收起的那一块不会复活。
         */
        void hideOverlaysForCapture();

        /**
         * @brief 抓完把刚收起的浮层恢复原样
         * @details 只恢复抓屏前露着的窗口与工具栏；窗口重新抬起并激活，连按 F5 的下一颗键仍落回这里。
         *          信息面板按本轮开关、来源与用户收起的记录重新判定，缺失的那一项不会凭空补上。
         *          窗口与工具栏的几何要由调用方在两次调用之间摆回。
         */
        void restoreOverlaysAfterCapture();

        /**
         * @brief 把重新抓到的一帧换上：底图换了，标注、选中与撤销历史都留着
         * @param captured 重抓的产物，应与开窗时那一帧同形（同一块区域再抓一帧）
         * @details 引擎的 refreshCanvas 就是这个语义；与 loadCanvas 分开正是为了不把标注清掉。
         */
        void refreshCapture(const Base::CapturedImage &captured);

    signals:
        /**
         * @brief 请求重抓这一轮截过的那块地方（F5 刷新截图）
         * @note 窗口不记「哪块屏、哪块区域」：开窗时的捕获种类与选区留在协调器那边，
         *       由它决定能不能刷新、重抓哪里，窗口只管把请求报出去
         */
        void refreshRequested();

        /**
         * @brief 本地裁剪把画布缩小了：报出裁剪后画布在旧画布里的局部逻辑矩形
         * @param localCanvasRect 画布局部逻辑坐标
         * @details 窗口不记账：宿主按自己的捕获区域换算并更新，绝不重抓。
         */
        void canvasCropped(const QRect &localCanvasRect);
        /**
         * @brief 请求把标注结果送进剪贴板
         * @param image 烘焙好的图，物理像素
         */
        void copyRequested(const QImage &image);
        /**
         * @brief 请求把标注结果存成文件
         * @param image 烘焙好的图
         */
        void saveRequested(const QImage &image);
        /**
         * @brief 请求把标注结果贴成浮窗
         * @param image 烘焙好的图
         */
        void pinRequested(const QImage &image);
        /**
         * @brief 请求对标注结果做文字识别
         * @param image 烘焙好的图
         */
        void ocrRequested(const QImage &image);
        /**
         * @brief 请求识别画面里的二维码/条形码
         * @param image 当前成品的烘焙图，物理像素
         * @note 与别的出口不同：识别不关窗——多半只是想知道「这里头是什么」，
         *       认出与否都该留着编辑现场（与打印同一条口径）
         */
        void scanRequested(const QImage &image);
        /**
         * @brief 请求检查并打码画面里的敏感信息
         * @param image 当前画布原图，物理像素；隐私扫描认的是底图上的文字与码框，不是烘上图形的成品
         * @param contentRevision 发信号这一刻的画布内容修订号，与 image 同取；扫描回来时靠它判断画布是否被改过
         * @note 与扫码、打印同一条口径：请求只报出去，标注窗不关，检查与审核由宿主接手
         */
        void privacyRequested(const QImage &image, quint64 contentRevision);
        /**
         * @brief 请求美化分享
         * @param image 烘焙好的成品，物理像素
         * @note 与打印/扫码同口径：只报出去，标注窗不关，由宿主开对话框
         */
        void shareRequested(const QImage &image);
        /**
         * @brief 请求生成 Bug 报告
         * @param image 烘焙好的成品，物理像素
         * @note 与美化分享同口径：只报出去，标注窗不关；报告图与检查底图由宿主另取
         */
        void bugReportRequested(const QImage &image);
        /**
         * @brief 请求打印标注结果
         * @param image 烘焙好的图
         * @note 与其它出口不同：打印不关窗，用户取消打印或在打印之后接着改，现场都不丢
         */
        void printRequested(const QImage &image);
        /**
         * @brief 标注窗收起了
         * @details Esc、工具栏最右那枚 X、系统关窗（Alt+F4、任务栏关闭），以及回车复制、保存、贴图、识别这四个交付出口
         *          都汇到这一声；每轮开窗只报一次。宿主靠它知道「这一轮标注到此为止」，比如回溯缓冲要从这里恢复抓帧。
         */
        void closed();

        /**
         * @brief 全屏静止层已经画出第一帧
         * @note 宿主先留着框选遮罩，收到这一声才收：中间不露实时桌面，交接看不出接缝
         */
        void firstFramePainted();

        /**
         * @brief 全屏静止层里选框落定
         * @param globalSelection 新选框，全局逻辑坐标
         * @details 画布已从冻屏换好，宿主按这一块更新捕获区域与区域历史，不重抓屏
         */
        void selectionCommitted(const QRect &globalSelection);

    protected:
        /**
         * @brief 键盘事件：查 shortcutActionFor 并执行
         * @param event 按键事件
         * @details 重写 QWidget::keyPressEvent()，按三步分派：空格且无修饰键是临时抓手，
         *          只认按下的第一下，自动重复的不算；序号工具下 +/-/= 改下一个编号、0 重置；
         *          其余先查快捷键表，没命中再按工具快捷键换工具，都换不掉才交回 QWidget。
         *          换工具与执行动作失败只记日志不中断，一次按键失败不该让整个界面卡住。
         */
        void keyPressEvent(QKeyEvent *event) override;

        /**
         * @brief 键盘松开：松开空格就把临时抓手交回去
         * @param event 按键事件
         * @details 与按下同一条路：焦点在行内输入框时空格被它吃掉，这里也就收不到抬起。
         */
        void keyReleaseEvent(QKeyEvent *event) override;

        /**
         * @brief 工具栏子控件上的按键：把窗口认得的界面快捷键接回来
         * @param watched 被观察的工具栏或其子控件
         * @param event 事件
         * @return 已转交窗口处理掉返回 true
         * @details 小窗里工具栏是独立顶层窗，焦点落在滑条或下拉上以后按键沿父链走到工具栏就停了，
         *          撤销、保存、关闭、换工具与空格抓手都到不了窗口。这里只接窗口认得的界面键，
         *          控件自己的调档键（方向、翻页、按钮空格）与弹层打开时的按键仍归控件。
         */
        bool eventFilter(QObject *watched, QEvent *event) override;

        /**
         * @brief 窗口状态变了：失去激活时当空格已经松开
         * @param event 状态事件
         * @details 松开在别的窗口上时收不到抬起键，不在这里复位的话，回到本窗一拖就成了平移。
         */
        void changeEvent(QEvent *event) override;

        /**
         * @brief 系统关窗（Alt+F4、任务栏关闭）也走与 Esc/X 同一条收场路
         * @param event 关闭事件
         * @details 只 hide 的话轮次守卫还立着，迟到的隐私识别结果仍可能开审核并往看不见的画布上落笔；
         *          这里先收工具栏与窗口、报一次 closed()，再把事件交给基类接受。
         */
        void closeEvent(QCloseEvent *event) override;

        /**
         * @brief 窗口挪位后把信息面板跟着挪一次
         * @param event 移动事件
         * @details 面板是独立顶层窗，不会随父窗口自动平移；窗口一挪它就得按工具栏的新位置重摆
         */
        void moveEvent(QMoveEvent *event) override;

        /**
         * @brief 窗口尺寸变了：工具栏与信息面板按新几何重摆一次
         * @param event 尺寸事件
         * @details 拖边与首次摆放都改尺寸，两块浮层不会自己跟着走。
         */
        void resizeEvent(QResizeEvent *event) override;

    private:
        /// 把标注结果交出去：先收窗口与工具栏，再发对应信号，避免成品图里带上界面；交付完也报 closed()
        void deliver(ShortcutAction action);

        /// 收起这一轮标注：Esc、工具栏最右那枚 X 与系统关窗共用同一条收场路
        void closeAnnotation();

        /// 报「标注窗收起了」：交付出口、Esc/X 与系统关窗都走这里，一轮只报一次
        void reportClosedOnce();

        /// 按记下的选区与屏幕可用区把工具栏摆一次；可见段收放（contextLayoutChanged）后也走这一处
        void placeToolbarForSelection();

        /// 全屏层里把工具栏与信息面板收进窗口当子控件；小窗模式恢复成独立浮层
        void setFloatingLayersEmbedded(bool embedded);

        /// 按给定选区摆工具栏：拖边与挪窗途中每一帧都走这一处，不等重抓回来
        void placeToolbarNextTo(const QRect &selection);

        /// 窗口挪动或改尺寸之后重摆两块浮层；窗口中心换了屏就换一份可用区
        void relayoutAroundWindow();

        /// 应用待落的那一帧窗口位置；没有待落帧时什么都不做
        void applyPendingWindowMove();

        /**
         * @brief 收回一轮挪窗留下的全部状态
         * @details 停节拍、丢掉待落的那一帧，把视图的更新开关重新打开，并让视图与工具栏各自清掉
         *          挪窗标志与光标。松手、交付与收场都经过这里：只藏窗口的话，视图会停在「不更新」，
         *          下一个鼠标移动还会按上一轮的起点把窗口拖到指针下。
         */
        void resetWindowMoveState();

        /// 按开关与来源决定信息面板建不建、露不露；开一轮标注时调用一次
        void updateInfoPanel();

        /// 把信息面板摆到工具栏右侧；右侧放不下换左侧，再不行回屏幕可用区左上角内缩一格，不许出屏
        void placeInfoPanel();

        /// 收起信息面板：收场、交付与开关关掉都走这一处，面板对象留着下一轮再用
        void hideInfoPanel() noexcept;

        /// 用户亲手收起了信息面板：记下本轮不再自动复活，抓屏恢复与本地裁剪都照这一条办
        void handleInfoPanelClosed();

        Core::IAnnotationEngine                 &m_engine;              ///< 标注引擎，不拥有
        Core::ISettingsStore                    &m_settings;            ///< 配置读端：字母键位清册与信息面板开关，不拥有
        std::unique_ptr<AnnotationToolbar>       m_toolbar;             ///< 浮层工具栏，本窗口拥有
        std::unique_ptr<CaptureInfoPanel>        m_infoPanel;           ///< 截图信息面板，本窗口拥有；没有来源或开关关着时为空
        std::unique_ptr<AnnotationToolbarBridge> m_toolbarBridge;       ///< 工具栏与引擎的接线：样式、工具、撤销重做都在桥里
        AnnotationView                          *m_view = nullptr;      ///< 画布视图，父对象是本窗口
        QRect                                    m_placedScreenAvailable;            ///< 本轮摆放用的屏幕可用区：可见段变化后重摆要同一份
        QRect                   m_placedSelection;                  ///< 本轮摆放参照的选区：可见段变化后重摆要同一份
        Core::CaptureSourceInfo m_sourceInfo;                       ///< 本轮截图的来源：应用、窗口标题、屏幕与捕获时刻；没有来源的轮次留空
        bool                    m_closedReported           = false; ///< 这一轮开窗已经报过 closed：交付出口与 Esc/X 共用一个收场
        bool                    m_roundActive              = false; ///< 这一轮标注是否还在编辑：startAnnotation 置真，收场置假
        bool                    m_fullScreenStage          = false; ///< 本轮是否全屏静止选框层：带整屏冻帧的截图才立
        bool                    m_infoPanelClosedByUser    = false; ///< 本轮用户亲手收起了信息面板：抓屏恢复与本地裁剪都不把它带回来
        bool                    m_captureWindowWasVisible  = false; ///< 抓屏前标注窗是否露着：恢复时照这一份还回去
        bool                    m_captureToolbarWasVisible = false; ///< 抓屏前工具栏是否露着：恢复时照这一份还回去
        bool                    m_autoPrivacyOnLoad        = false; ///< 下一次载入后是否自动发起隐私打码
        QPoint                  m_windowMoveStartGlobal;            ///< 按下时的全局坐标
        QRect                   m_windowMoveOriginalGeometry;       ///< 按下前的窗口几何
        QPoint                  m_pendingWindowMoveGlobal;          ///< 待落的那一帧全局坐标
        bool                    m_hasPendingWindowMove = false;     ///< 有没有一帧还没落
        QTimer                  m_windowMoveTimer;                  ///< 挪窗节拍：16ms 一拍，松手即停
    };

} // namespace GyanisScribe::Gui
