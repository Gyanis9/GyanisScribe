/**
 * @file AppController.h
 * @brief 把各模块接起来的那一层：信号槽集中在这里，模块之间不互相 include 界面
 * @author Gyanis
 * @date 2026-10-09
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Types.h"
#include "Core/Hotkey/IHotkeyManager.h"
#include "Platform/IStepEventSource.h"

#include "Main/MainWindow.h"
#include "App/CaptureIntent.h"
#include "App/ImageFetcher.h"
#include "App/CommandLine.h"
#include "App/TrayController.h"
#include "Gui/Controls/Toast.h"

#include <QObject>

#include <QImage>
#include <QPointer>
#include <QSize>

class QTimer;
class QScreen;

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>

namespace GyanisScribe::Core
{
    class IScreenCaptureSource;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Gui
{
    class CaptureService;
} // namespace GyanisScribe::Gui

namespace GyanisScribe::Core
{
    class AnnotationEngine;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Gui
{
    class AnnotationWindow;
} // namespace GyanisScribe::Gui

namespace GyanisScribe::App
{
    class BugReportCoordinator;
    class HistoryCoordinator;
    class MemoryCoordinator;
    class OcrCoordinator;
    class TiledPrivacyScanner;
    class CaptureCoordinator;
    class DeliveryCoordinator;
    class PickCoordinator;
    class PinCoordinator;
    class RecordingCoordinator;
    class RecordingRegionController;
    class RewindCoordinator;
    class StepRecorderCoordinator;
} // namespace GyanisScribe::App

namespace GyanisScribe::Core
{
    enum class HistoryKind;
    class HistoryStore;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Gui
{
    class ColorPickerOverlay;
} // namespace GyanisScribe::Gui

namespace GyanisScribe::Gui
{
    class PinManager;
    class PinGroupManagerWindow;
    struct PinBatchSaveReport;
} // namespace GyanisScribe::Gui

namespace GyanisScribe::Core
{
    struct RecorderConfig;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Gui
{
    class RecordingHud;
} // namespace GyanisScribe::Gui

namespace GyanisScribe::Plugins
{
    class FfmpegRecordingEncoder;
    class RecordingService;
} // namespace GyanisScribe::Plugins

namespace GyanisScribe::Core
{
    class HotkeyManager;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Platform
{
    class IPlatformIntegration;
} // namespace GyanisScribe::Platform

namespace GyanisScribe::Core
{
    class SettingsStore;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Gui
{
    class FocusRingController;
    class IconProvider;
    class ThemeManager;
    class Toast;
} // namespace GyanisScribe::Gui

namespace GyanisScribe::App
{
    class TrayController;
} // namespace GyanisScribe::App

namespace GyanisScribe::App
{
    struct DropPinOutcome;
} // namespace GyanisScribe::App

namespace GyanisScribe::Main
{
    class MainWindow;

    /**
     * @brief 建控制器时可以换掉的几件底物
     * @details 只有测试用这两档：设置、平台集成、抓帧来源与历史清单落点是构造里唯一碰「本机环境」的根，
     *          其余模块都由它们派生。每一格留空就按生产那一份自建，两个公开构造因此汇在同一处装配。
     */
    struct AppControllerParts
    {
        std::unique_ptr<GyanisScribe::Core::SettingsStore>            settings;           ///< 配置存储；空 = 按便携标记自建
        std::unique_ptr<GyanisScribe::Platform::IPlatformIntegration> integration;        ///< 平台集成；空 = 本机那一份
        std::unique_ptr<GyanisScribe::Core::IScreenCaptureSource>     captureSource;      ///< 抓帧来源；空 = 本机抓屏
        std::filesystem::path                                         historyStoragePath; ///< 历史清单落点；空 = 默认位置
        std::filesystem::path                                         memoryStoragePath;  ///< 记忆索引落点；空 = 默认位置；测试必须给临时路径

        /// 步骤事件源工厂；空表示 Platform::createStepEventSource。测试注入替身，免得真去装全局钩子
        std::function<std::unique_ptr<GyanisScribe::Platform::IStepEventSource>()> stepEventSourceFactory;
    };


    /**
     * @brief 核心控制器
     * @details 依赖在这里创建、连接也在这里挂：Capture 不认识 Hotkey，Hotkey 不认识 Settings，
     *          三者只经由本控制器串起来。后续加贴图、录屏、识别时同样只补连接，不改各模块。
     */
    class AppController : public QObject
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造控制器并创建各模块实例
         * @param restorePins 启动时要不要把上次会话的贴图摆回桌面
         * @param parent QObject 父对象，默认无
         * @note 要在 QApplication 存在之后构造：配置、屏幕列表与热键后端都要靠应用对象
         * @details 一次性命令行的装配传 false：这个进程没接管桌面上那批贴图，
         *          既不该把它们摆出来（那一轮截图会把它们截进去），退出时也不该按自己手上的张数把布局写回去。
         */
        explicit AppController(bool restorePins = true, QObject *parent = nullptr);

        /**
         * @brief 用换进来的底物构造控制器（测试注入口）
         * @param parts 要换掉的底物；留空的格子按生产那一份自建
         * @param restorePins 启动时要不要把上次会话的贴图摆回桌面
         * @param parent QObject 父对象，默认无
         * @details 与不带参数的那个构造汇到同一处私有构造：装配逻辑只写一份，
         *          生产路径就相当于把四个格子全留空。
         */
        explicit AppController(AppControllerParts parts, bool restorePins = true, QObject *parent = nullptr);

        /// 父对象不能隐式落到 restorePins 上：这个重载只为让 AppController(parent) 在编译期报错
        AppController(QObject *parent) = delete;

        /// 同理删除：不带 restorePins 的这版会让父对象落到 restorePins 上，故一并禁掉
        AppController(AppControllerParts parts, QObject *parent) = delete;

        /**
         * @brief 析构控制器，按创建的反向顺序交还各模块
         */
        ~AppController() override;

        AppController(const AppController &)            = delete;
        AppController &operator=(const AppController &) = delete;

        /**
         * @brief 登记全局热键
         * @return 成功返回本轮登记结果；热键一项都没登记上也返回成功结果，失败项在报告里
         * @note 托盘、设置页与热键重载都调这一个，避免出现第二套登记路径
         */
        [[nodiscard]] GyanisScribe::Base::Expected<GyanisScribe::Core::HotkeyReloadReport> registerHotkeys();

        /**
         * @brief 打开主窗口的某一页
         * @param page 目标页
         */
        void openMainWindow(MainWindowPage page);

        /**
         * @brief 命令行那次截图：按请求里点名的去处逐处交付，不做任何交互
         * @param request 已解析的启动请求：范围、`--to` 点名的去处与 `--exec` 那一条命令
         * @details 命令行没有界面可等，也不走延时那道闸。交付顺序恒为「存文件 → 剪贴板 → 贴到屏幕上」；
         *          全部去处都交付完从 commandLineCaptureDelivered 交回成品路径（没点 file 时为空），
         *          取不到条件（比如没有前台窗口）或某一路交付失败时从 commandLineActionFailed 交回中文原因。
         *          截图这一族在 `CaptureCoordinator` 里，这一处只转发：`Application` 那条命令行入口认的是控制器。
         */
        void startCommandLineCapture(const GyanisScribe::App::CommandLineRequest &request);

        /// 命令行 `--pick`、热键与托盘共用的入口：失败时返回已写给用户的成品原因，成功表示遮罩已打开
        [[nodiscard]] GyanisScribe::Base::Expected<void> startColorPick();

        /**
         * @brief 从记忆库的导入入口选定目录之后走的同一条路
         * @param directory 要扫描的文件夹
         * @details 公开是为了让用例能直接驱动「选好目录以后发生的事」——文件对话框要人点，
         *          判据钉不到它身上。
         */
        void importMemoryFolder(const std::filesystem::path &directory);

        /// 命令行 `--pin` 的入口：识图与贴出那一族在 `PinCoordinator` 里，这里只转发
        [[nodiscard]] GyanisScribe::Base::Expected<void> pinImageFile(const QString &filePath);

        /**
         * @brief 截图这一族的协调器，供用例与命令行入口取用
         * @return 本控制器持有的那一份，所有权不在调用方
         */
        [[nodiscard]] GyanisScribe::App::CaptureCoordinator &capture() const noexcept;

        /**
         * @brief 配置存储，供设置页与后续模块取用
         * @return 本控制器持有的那一份，所有权不在调用方
         */
        [[nodiscard]] GyanisScribe::Core::SettingsStore &settings() const noexcept;

        /**
         * @brief 主题管理器
         * @return 控制器创建的那一个，界面从这里取当前生效的色板与图标描边色
         */
        [[nodiscard]] GyanisScribe::Gui::ThemeManager &theme() const noexcept;

        /**
         * @brief 图标供给器
         * @return 全应用共用的那一个，描边色已跟着主题接好
         */
        [[nodiscard]] GyanisScribe::Gui::IconProvider &icons() const noexcept;

        /**
         * @brief 托盘控制器，仅供用例驱动托盘上的那几下
         * @return 本控制器持有的那一份，所有权不在调用方
         * @note 生产代码不从这条口子拿托盘：入口都在本类的方法上。用例要能让托盘真的发一次信号，
         *       否则「接线接在空对象上」这种静默失败只能靠读代码发现。
         */
        [[nodiscard]] GyanisScribe::App::TrayController &trayControllerForTesting() const noexcept;

        /**
         * @brief 回溯这一族的协调器，仅供用例驱动选帧与判状态
         * @return 本控制器持有的那一份，所有权不在调用方
         * @note 生产侧只经热键那一条线进来：用例要判「控制器亲手接的那份协调器真的起来了、
         *       选帧与收场四条线接在它身上」，只有这一条口子拿得到同一个对象。
         */
        [[nodiscard]] GyanisScribe::App::RewindCoordinator &rewindCoordinatorForTesting() const noexcept;

        /**
         * @brief 录屏这一族，仅供用例驱动录制状态
         * @return 本控制器持有的那一份，所有权不在调用方
         * @note 离屏平台起不了真录屏：用例要判「录屏在跑时步骤记录被挡住」，
         *       只能拿控制器亲手接线的这一份发出状态变化。
         */
        [[nodiscard]] GyanisScribe::App::RecordingCoordinator &recordingCoordinatorForTesting() const noexcept;

        /**
         * @brief 录屏选区这一层，仅供用例判「这一按到底铺了选区还是回了旧路」
         * @return 本控制器持有的那一份，所有权不在调用方
         * @note 铺没铺出来只有它自己说得清：覆盖窗是裸 QWidget，没有名可抓；
         *       用例靠 isOverlayVisibleForTesting 判定，再据此区分「接管」与「放回旧路」。
         */
        [[nodiscard]] GyanisScribe::App::RecordingRegionController *recordingRegionControllerForTesting() const noexcept;

        /**
         * @brief 步骤记录这一族，仅供用例驱动起停与判状态
         * @return 本控制器持有的那一份，所有权不在调用方
         * @note 热键与托盘两条入口都汇到同一个协调器；用例要判「按下去真的开始、再按真的停」，
         *       只有这一条口子拿得到控制器亲手装配的那个对象。
         */
        [[nodiscard]] GyanisScribe::App::StepRecorderCoordinator &stepRecorderForTesting() const noexcept;

        /**
         * @brief 分带隐私扫描器，仅供用例判入口与画布那一层的接线
         * @return 本控制器持有的那一份，所有权不在调用方
         * @note 生产侧只经标注窗的隐私打码入口进来：用例要判「窗口的信号真的叫到了它、
         *       它的结果真的落进截图协调器」，只有这一条口子拿得到同一个对象。
         */
        [[nodiscard]] GyanisScribe::App::TiledPrivacyScanner &tiledPrivacyScannerForTesting() const noexcept;

        /**
         * @brief 历史这一族，仅供用例接记录信号
         * @return 本控制器持有的那一份，所有权不在调用方
         * @note 每条记录带的是哪一份来源只有 recorded 说得清：用例要判「空白画布没有继承上一轮的来源」，
         *       只有这一条口子拿得到发出该信号的那个对象。
         */
        [[nodiscard]] GyanisScribe::App::HistoryCoordinator &historyCoordinatorForTesting() const noexcept;

        /**
         * @brief 截图记忆这一族，仅供用例判授权、历史联动与索引落点
         * @return 本控制器持有的那一份，所有权不在调用方
         * @note 用例要判「第一次截图真的弹了授权、历史删一条真的删了索引行」，
         *       只有这一条口子拿得到控制器亲手接线的那个对象与它的索引。
         */
        [[nodiscard]] GyanisScribe::App::MemoryCoordinator &memoryCoordinatorForTesting() const noexcept;

        /**
         * @brief 从用例驱动一次热键分派
         * @param action 要驱动的动作
         * @note 生产侧唯一的入口是热键层的 actionTriggered；用例没有键盘可发，
         *       而门禁分支要判的正是「这一次分派有没有把选择器打开」。
         */
        void handleHotkeyActionForTesting(GyanisScribe::Core::HotkeyAction action);

        /**
         * @brief 此刻桌面上的贴图张数，仅供用例
         * @return 控制器持有的贴图管理器报出的张数
         * @note 生产侧不需要这个读数：张数由管理器自己推给托盘提示。用例要判
         *       「一次性启动没把上次的贴图摆回来」，而张数只有管理器知道。
         */
        [[nodiscard]] int pinCountForTesting() const noexcept;

        /**
         * @brief 此刻还有哪些没结束的工作会挡住更新安装（仅供用例）
         * @return 与安装前就绪检查、退出确认同一份判据给出的说明；没有未收尾的工作时为空
         * @details 生产侧只经 MainWindow 的安装检查与 requestQuitForUpdate 两处消费；用例要逐类核对
         *          「哪一类未保存工作会把安装拦下」而桌面控件链路太远，才在这里留一个读数口。
         */
        [[nodiscard]] QString updateReadinessReasonForTesting() const;

        /**
         * @brief 安装包请求常驻实例退出以替换文件
         * @details 没有未收尾的活在跑时直接退出；录屏、步骤记录或复核、截图流程、回溯选择器或片段导出任一还在进行时
         *          先弹确认框说明未保存的内容可能丢失，默认与 Esc 都落在「先回去保存」。确认后才 quit。
         * @note 请求来自另一个进程的管道命令；没有未收尾的工作时退出前会由 aboutToQuit 保存贴图布局。
         */
        void requestQuitForUpdate();

    Q_SIGNALS:
        /**
         * @brief 命令行那一次截图交付完事
         * @param savedPath 这一轮落盘的成品路径；没点名 `file` 时为空
         * @details 脚本靠它把路径打到标准输出并定退出码；`--to` 里点了 `pin` 时进程不退出，
         *          那一张贴图属于这个进程，退出就把它一起带走了
         */
        void commandLineCaptureDelivered(const QString &savedPath);

        /**
         * @brief 命令行动作当场失败（还没走到截图就取不到条件，或某一路交付没成）
         * @param reason 中文原因
         */
        void commandLineActionFailed(const QString &reason);

    private:
        /**
         * @brief 两个公开构造的汇合点
         * @param settings 配置存储，所有权交进来
         * @param integration 平台集成，所有权交进来
         * @param captureSource 抓帧来源，所有权交进来
         * @param historyStoragePath 历史清单落点，非空
         * @param memoryStoragePath 记忆索引落点，非空
         * @param stepEventSourceFactory 步骤事件源工厂；空 = 生产实现
         * @param restorePins 启动时要不要把上次会话的贴图摆回桌面，退出时要不要回写布局
         * @param parent QObject 父对象
         */
        AppController(std::unique_ptr<GyanisScribe::Core::SettingsStore> settings, std::unique_ptr<GyanisScribe::Platform::IPlatformIntegration> integration,
                      std::unique_ptr<GyanisScribe::Core::IScreenCaptureSource> captureSource, std::filesystem::path historyStoragePath, std::filesystem::path memoryStoragePath,
                      std::function<std::unique_ptr<GyanisScribe::Platform::IStepEventSource>()> stepEventSourceFactory, bool restorePins, QObject *parent);

        /**
         * @brief 读设置里那一档「截完之后做什么」
         * @return 配置里存的档位；读不出时回落到词表第一档并把原因落进日志
         */
        [[nodiscard]] GyanisScribe::App::CaptureIntent settingsCaptureIntent() const;

        /// 托盘菜单的一项被点了
        void handleTrayAction(GyanisScribe::App::TrayAction action);

        /**
         * @brief 步骤记录正在录或审核窗还开着时，把截图、录屏这一族入口挡回去
         * @return 挡回了为 true；调用方直接返回，不再往下走
         * @details 录制期间再开截图会把遮罩、控制条一起记进步骤；审核窗里的会话也还没了结。
         */
        [[nodiscard]] bool rejectWhileStepRecorderBusy();

        /**
         * @brief 截图、录屏、回溯或选区层任一件还占着桌面时，把要铺遮罩的入口挡回去
         * @return 挡回了为 true；调用方直接返回，不再往下走
         * @details 六项判据只有这一份：铺遮罩之前逐个抄一遍，迟早有一条新入口漏掉其中一项。
         */
        [[nodiscard]] bool desktopBusy(const QString &message = {});

        /**
         * @brief 截图、识别、取色与清场这一族入口的统一门禁：步骤记录或桌面占用任一条成立就挡回
         * @return 挡回了为 true；调用方直接返回，不再往下走
         * @details 热键、托盘与菜单截图逐屏共用这一道门禁；录屏与步骤记录自身的启停不走这里。
         */
        [[nodiscard]] bool rejectCaptureEntryWhileDesktopBusy();

        /**
         * @brief 逐屏截图的统一出口：托盘子菜单与主窗口动作条都发一条屏名信号，汇到这里
         * @param screenName 要截的那块屏
         * @details 这两条来路不进 handleTrayAction，步骤记录期间要和其余截图入口堵在同一道门禁上，
         *          否则录制中照样能铺出标注窗。
         */
        void captureScreenFromMenu(const QString &screenName);

        /**
         * @brief 录屏入口的唯一出口：热键与托盘都走这里，先问选区层要不要接管
         * @details 一轮已经在跑时不再铺选区层，直接交回协调器去停；否则先让选区层 begin()，
         *          它说接管了（层已铺出或已提示没有屏幕）就到此为止，说放回旧路才落回协调器的 toggle()。
         *          这道分岔留在控制器里，因为协调器只认起停，不认托盘、热键与步骤记录门禁。
         */
        void handleRecordEntry();

        /**
         * @brief 热键层报回的一个动作
         * @param action 动作
         * @details 生产侧只有 actionTriggered 一条来路；用例经 handleHotkeyActionForTesting
         *          走同一条分派，门禁与转发不会各长一份。
         */
        void handleHotkeyAction(GyanisScribe::Core::HotkeyAction action);

        /**
         * @brief 把某张贴图此刻盖住的那块屏幕重抓一次，换掉它的画面（`F5` 与右键那一项的落点）
         * @param index 发起那一张在册表里的序号
         * @details 抓之前那一张要暂时从桌上拿走（贴图是置顶窗，不藏就会抓到贴图的自己），抓完摆回原样；
         *          摆位、缩放、旋转与透明度都不动。按住不放时键盘自动重复连着报，就成了持续刷新。
         */
        void refreshPinWithScreenUnder(int index);

        /// 给用户看的一条提示：有气泡就用气泡，没有（例如起不来托盘的那类环境）就落日志
        void notifyUser(const QString &message, GyanisScribe::Gui::ToastKind kind);

        /**
         * @brief 把一轮热键登记里的失败项说给用户听
         * @param report 本轮结果；固定动作与自定义绑定两组各拼一句，空的那组不弹
         * @details 启动、自定义键变更与设置页改固定组合三条路都汇到这里：同一件事的两种说法
         *          迟早会一边修好、一边继续报错。
         */
        void reportHotkeyFailures(const GyanisScribe::Core::HotkeyReloadReport &report);

        /**
         * @brief 首次授权的说明弹窗
         * @details 标题、四条说明与「开启记忆 / 暂不」两个按钮按设计走；默认钮是「暂不」，Esc 同解。
         *          回答交给协调器的 resolveConsent，并把开关与横幅摆回主窗口。
         */
        void showMemoryConsent();

        /**
         * @brief 此刻还有哪些没有收尾、会在安装替换时丢掉的工作
         * @return 没有未结束的工作时为空；否则是一句给用户看的说明，列出还在进行的那几类工作
         * @details 安装更新前的就绪检查与安装包发来的退出请求共用这一份判据，免得两处各列一遍条件、迟早漂移。
         *          录屏（含倒计时与暂停）、步骤记录与审核窗、截图流程、回溯选择器、回溯片段导出，任一项还在就算没就绪。
         */
        [[nodiscard]] QString updateReadinessReason() const;

        std::unique_ptr<GyanisScribe::Core::SettingsStore>            m_settings;      ///< 配置存储
        std::unique_ptr<GyanisScribe::Platform::IPlatformIntegration> m_integration;   ///< 平台集成
        std::unique_ptr<GyanisScribe::Core::IScreenCaptureSource>     m_captureSource; ///< 抓帧来源
        std::unique_ptr<GyanisScribe::Core::HotkeyManager>            m_hotkeys;       ///< 热键登记与触发
        std::unique_ptr<GyanisScribe::Gui::ThemeManager>              m_theme;         ///< 主题档位与样式表
        std::unique_ptr<GyanisScribe::Gui::FocusRingController>       m_focusRing;     ///< 输入面双环焦点，进程级
        std::unique_ptr<GyanisScribe::Gui::IconProvider>              m_icons;         ///< 图标供给器，描边色跟主题
        std::unique_ptr<GyanisScribe::Gui::PinManager>                m_pins;          ///< 贴图管理器
        std::unique_ptr<GyanisScribe::App::RecordingCoordinator>      m_recording;     ///< 录屏这一族（配置、服务、控制条、倒计时）
        // 声明在 m_recording 之后：析构逆序先收选区层，遮罩与控制条不会碰到已经拆掉的协调器
        std::unique_ptr<GyanisScribe::App::RecordingRegionController> m_recordingRegion; ///< 录屏选区这一层（选区窗、浮动工具条、选完起录）
        std::unique_ptr<GyanisScribe::App::OcrCoordinator>            m_ocr;           ///< 识别这一族（后端选型、搬运工、结果窗）
        std::unique_ptr<GyanisScribe::App::TiledPrivacyScanner>       m_tiledPrivacy;  ///< 分带隐私扫描（长图切带逐带认、结果交回截图协调器）
        std::unique_ptr<GyanisScribe::App::BugReportCoordinator>      m_bugReport;     ///< Bug 报告这一族（扫描、环境与对话框）
        std::unique_ptr<GyanisScribe::App::TrayController>            m_tray;          ///< 托盘图标与菜单
        // 排在主窗口之前：窗口构造要拿它的索引，析构顺序反过来，窗口先没、库最后关
        std::unique_ptr<GyanisScribe::App::MemoryCoordinator>   m_memory;         ///< 截图记忆这一族（授权、OCR 队列、导入与索引维护）
        std::unique_ptr<MainWindow>                             m_mainWindow;     ///< 设置与关于的入口
        std::unique_ptr<GyanisScribe::Gui::Toast>               m_toast;          ///< 右下角提示气泡，操作结果的落地处
        std::unique_ptr<GyanisScribe::Core::HistoryStore>       m_historyStore;   ///< 历史清单本体：与主窗口共享同一份，删记录不删文件
        std::unique_ptr<GyanisScribe::App::HistoryCoordinator>  m_history;        ///< 历史这一族（增删清空与「这条去哪了」）
        std::unique_ptr<GyanisScribe::App::PickCoordinator>     m_picker;         ///< 取色这一族（遮罩、写法与字母档、最近取色）
        std::unique_ptr<GyanisScribe::App::CaptureCoordinator>  m_capture;        ///< 截图这一族（枢纽：入口、延时、抓帧、按意图交付）
        std::unique_ptr<GyanisScribe::App::RewindCoordinator>   m_rewind;         ///< 回溯这一族（缓冲、选择器、暂停与恢复）
        std::unique_ptr<GyanisScribe::App::PinCoordinator>      m_pinCoordinator; ///< 贴图这一族的贴出动作（剪贴板/文件/回贴/组管理）
        std::unique_ptr<GyanisScribe::App::DeliveryCoordinator> m_delivery;       ///< 交付这一族（装饰、落盘、外部命令、批量报告）
        // 声明在设置、平台、抓帧来源、录屏与回溯之后：析构逆序先收它，事件源与审核窗不会碰到已经拆掉的底物
        std::unique_ptr<GyanisScribe::App::StepRecorderCoordinator> m_stepRecorder; ///< 步骤记录这一族（事件源、防抖抓屏、控制条与审核）

        bool m_restoringHotkeySettings = false; ///< 正在把恢复的旧组合写回配置：期间自定义键的变更通知不再重登
        bool m_recordingActive         = false; ///< 录屏是否在跑；由 recordingStatusChanged 维护，互斥门禁读它
        bool m_stepRecording           = false; ///< 步骤记录是否在录；stateChanged 的镜像
    };

} // namespace GyanisScribe::Main
