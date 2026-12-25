/**
 * @file WindowsIntegration.h
 * @brief Windows 平台集成
 * @author Gyanis
 * @date 2026-10-09
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Platform/IPlatformIntegration.h"

struct IUIAutomation;

namespace GyanisScribe::Platform
{

    /**
     * @brief 当前的 Windows 版本是否支持 WDA_EXCLUDEFROMCAPTURE（Windows 10 2004 / 内部版本 19041 起）
     * @param majorVersion Windows 主版本号（如 10）
     * @param buildNumber Windows 内部版本号（如 19041）
     * @return 支持时为真；更老的 Windows 返回假
     * @details 2004 之前 SetWindowDisplayAffinity 传 WDA_EXCLUDEFROMCAPTURE 不会失败，而是按 WDA_MONITOR
     *          生效——窗口仍被拍成纯黑/隐藏块而不是被排除。所以必须在调用前按版本拒绝，不能只看 API 返回值；
     *          主版本大于 10 的未来系统按支持处理。
     */
    [[nodiscard]] bool isCaptureExclusionSupported(quint32 majorVersion, quint32 buildNumber) noexcept;

    /**
     * @brief Windows 那一份实现
     * @details 能力表按操作系统给得出什么来填，与本仓实现进度无关：缺实现的项由对应模块自己报
     *          「尚未适配」，不在这里假装平台没有。
     */
    class WindowsIntegration : public IPlatformIntegration
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造集成对象
         */
        WindowsIntegration();

        /**
         * @brief 析构集成对象
         */
        ~WindowsIntegration() override;

        /**
         * @brief 取 Windows 能力表，见 IPlatformIntegration::capabilities()
         * @return 除会话通知外的九项（全局热键、鼠标穿透、取前台窗口、枚举可见窗口、界面元素、开机自启动、步骤记录、
         * 清场截图、捕获排除）
         *         在 Windows 上恒为真，仅捕获排除在 Windows 10 2004 之前为假；会话通知按构造时 WTS 登记的实际结果填，登记失败即为假
         */
        [[nodiscard]] PlatformCapabilities capabilities() const noexcept override;

        /**
         * @brief 取平台显示名，见 IPlatformIntegration::displayName()
         * @return 「Windows」
         */
        [[nodiscard]] QString displayName() const override;

        /**
         * @brief 创建 RegisterHotKey 那一份后端，见 IPlatformIntegration::createHotkeyBackend()
         * @return 新的 Win32 后端，所有权交调用方
         * @warning 返回的对象要在 QGuiApplication 之后使用
         */
        [[nodiscard]] std::unique_ptr<IHotkeyBackend> createHotkeyBackend() override;

        /**
         * @brief 取前台窗口，见 IPlatformIntegration::foregroundWindow()
         * @return GetForegroundWindow 给得出的句柄与标题栏文字（拿不到标题时为空串，仍算成功）
         * @details 没有前台窗口（会话锁屏、开机后还没人点过窗口）时返回 ScreenUnavailable，
         *          文案给的是「请先点一下要截的那个窗口」这类可操作的下一步
         */
        [[nodiscard]] Base::Expected<ForegroundWindow> foregroundWindow() const override;

        /**
         * @brief 枚举屏上可见窗口，见 IPlatformIntegration::screenWindows()
         * @return 按 z 序（从上到下）排好的窗口快照，坐标已是逻辑全局读数
         * @details EnumWindows 给的矩形带几条看不见的可调边框，这里优先取 DWM 的实际可见边界；
         *          被 DWM 藏起来（切到别的虚拟桌面）与工具窗都不进候选。
         * @note 一块屏都配不上名时返回 ScreenUnavailable：宁可不给候选，也不拿另一块屏的缩放因子硬算
         */
        [[nodiscard]] Base::Expected<std::vector<ScreenWindow>> screenWindows() const override;

        /**
         * @brief 隐藏/恢复桌面图标并让开/还原其他窗口，见 IPlatformIntegration::setSceneCleared()
         * @param cleared true 进入清场，false 恢复
         * @return 成功返回空载荷；找不到桌面视图时返回中文原因，此时不碰其他窗口
         * @details 覆写接口的默认实现（默认一律回「本平台不支持」）：图标走 SHELLDLL_DefView 下
         *          SysListView32 的可见性，其他窗口交给 Shell.Application 的 MinimizeAll 与 UndoMinimizeALL。
         * @note 不用 ToggleDesktop 或 Shell_TrayWnd 的 WM_COMMAND 419：Windows 11 26300 实测清场与恢复之间
         *       只要出现新窗口（遮罩、标注窗就是），再切一次不是还原而是又最小化一遍。
         */
        [[nodiscard]] Base::Expected<void> setSceneCleared(bool cleared) override;

        /**
         * @brief 把顶层窗口排除在屏幕捕获之外，见 IPlatformIntegration::excludeWindowFromCapture()
         * @param windowHandle Qt 的 WId（原生窗口句柄）
         * @return 成功返回空载荷；句柄为空或系统调用失败时返回带中文原因的错误
         * @details 覆写接口的默认实现（默认一律回「本平台不支持」）：置 WDA_EXCLUDEFROMCAPTURE 这条显示亲和性，
         *          捕获拿到的是窗口底下的真实桌面而不是窗口自己。Windows 10 2004 之前该系统调用会假装成功却按
         *          WDA_MONITOR 生效，这一档按「系统不支持」拒绝。
         * @note 系统拒绝时（老系统、受保护的窗口、当前会话没这个权限）不假装成功：文案指用户改用冻结画面框选，
         *       实时取景这一档不可用，截图那条路照旧。
         */
        [[nodiscard]] Base::Expected<void> excludeWindowFromCapture(quintptr windowHandle) const override;

        /**
         * @brief 光标处的界面元素，见 IPlatformIntegration::elementChainAtPoint()
         * @param globalLogicalPoint 全局逻辑坐标
         * @param excludeWindowHandles 命中到这几扇窗就直接跳过，往下找下一扇
         * @return 从深到浅的元素矩形（逻辑全局）；光标下没有可认的窗口、或那扇窗没有 UI Automation 提供器时交空一份
         * @details 先用 EnumWindows 的 z 序认「第一扇含住光标、不在排除名单里、看得见的窗」——
         *          UIA 的 ElementFromPoint 穿不过置顶窗（本机探针实测），这一步是唯一能拿到遮罩底下的走法；
         *          再从这扇窗的 UIA 根元素按「子元素含住点」逐级下钻。工具窗在这一轮里不排除（与窗口候选不同）：
         *          这里问的是「光标下看得见的是什么」，浮动面板、贴图这类工具窗就摆在屏幕上。
         */
        [[nodiscard]] Base::Expected<std::vector<QRect>> elementChainAtPoint(const QPoint &globalLogicalPoint, const std::vector<quintptr> &excludeWindowHandles) const override;

        /**
         * @brief 光标处一摞界面元素的描述，见 IPlatformIntegration::uiElementChainAtPoint()
         * @param globalLogicalPoint 全局逻辑坐标
         * @param excludeWindowHandles 命中到这几扇窗就直接跳过，往下找下一扇
         * @return 从深到浅的每一级元素描述（逻辑全局）；光标下没有可认的窗口、或那扇窗没有 UI Automation 提供器时交空一份
         * @details 认窗与下钻与 elementChainAtPoint 走同一段，多带一列每级的 UIA 元素；窗口标题与进程
         *          按锚定的顶层窗口读一次，各层共用。名字逐级读：读不出的那一级保留空名，链不因此断开；
         *          几何逐级换算：认不到屏或换算失败的那一级直接不进链，与矩形链的跳过口径一致。
         */
        [[nodiscard]] Base::Expected<std::vector<UiElementInfo>> uiElementChainAtPoint(const QPoint                &globalLogicalPoint,
                                                                                        const std::vector<quintptr> &excludeWindowHandles) const override;

        /**
         * @brief 光标处最深一级元素的描述，见 IPlatformIntegration::uiElementAtPoint()
         * @param globalLogicalPoint 全局逻辑坐标
         * @param excludeWindowHandles 命中到这几扇窗就直接跳过，往下找下一扇
         * @return 成功返回元素名、控件类型标签、顶层窗口标题与进程、元素矩形（逻辑全局）；
         *         光标下没有可认的窗口、那扇窗没有 UIA 提供器、或链首没有名字时交空的 optional
         * @details 取 uiElementChainAtPoint 的链首（最深一级）：两条接口认到的必须是同一个元素。
         *          链为空与链首无名都算「没有元素」，判定在 headElementOf 里只有一处；只有链查询本身报错才向上返回错误。
         */
        [[nodiscard]] Base::Expected<std::optional<UiElementInfo>> uiElementAtPoint(const QPoint                &globalLogicalPoint,
                                                                                    const std::vector<quintptr> &excludeWindowHandles) const override;

        /**
         * @brief 查开机启动，见 IPlatformIntegration::autostartEnabled()
         * @return 成功返回有没有为「当前这一份可执行体」登记开机启动
         * @details 重写接口：写的是 HKCU 的 Run 键，值指着别的副本路径时按「本份没开」算，
         *          因为这一格问的是「这台机器开机时会不会起我这一份」。
         */
        [[nodiscard]] Base::Expected<bool> autostartEnabled() const override;

        /**
         * @brief 开关开机启动，见 IPlatformIntegration::setAutostart()
         * @param enabled true 写入 Run 键，false 摘掉那一条
         * @return 成功返回空载荷；取不到自身路径或注册表写不进去时返回中文原因
         */
        [[nodiscard]] Base::Expected<void> setAutostart(bool enabled) override;

        /**
         * @brief 会话通知窗口句柄，仅供用例发送 WM_WTSSESSION_CHANGE
         * @return 消息专用窗口的句柄；窗口没建出来或 WTS 登记失败时是 0
         */
        [[nodiscard]] quintptr sessionWindowHandleForTesting() const noexcept;

    private:
        /**
         * @brief 建会话通知用的消息专用窗口并向 WTS 登记
         * @return 登记成功返回 true；窗口建不出来或登记失败返回 false，并写一条中文日志
         * @details 消息专用窗口不占任务栏，也不会出现在窗口候选里；WM_WTSSESSION_CHANGE 由系统
         *          直接投递到这个句柄。登记失败时把窗口拆掉、句柄留 0——收不到会话消息的窗口没有用处
         */
        bool createSessionWindow();

        /**
         * @brief 注销会话通知并销毁消息专用窗口
         */
        void destroySessionWindow();

        /**
         * @brief 惰性取 UI Automation 入口对象
         * @return 拿到返回该对象（本类持有，生命周期随对象）；起不来返回空指针
         * @details 悬停每动一格都会问一次，COM 对象不能每次重建；GUI 线程是 STA，
         *          缓存给同一个线程用是安全的。
         */
        [[nodiscard]] IUIAutomation *uiAutomation() const;

        quintptr m_sessionWindow                 = 0;     ///< 消息专用窗口句柄；没建出来时是 0
        bool     m_sessionNotificationRegistered = false; ///< WTS 登记是否成功：能力位直接读它
        mutable IUIAutomation *m_uia = nullptr; ///< UI Automation 入口，按需创建、析构时放掉
    };

} // namespace GyanisScribe::Platform
