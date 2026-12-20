/**
 * @file MainWindow.h
 * @brief 可隐藏主窗口：按类别竖排的设置页、关于页与历史页
 * @author Gyanis
 * @date 2026-10-10
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "App/UpdateCheck.h"
#include "Base/Types.h"
#include "Core/Memory/MemoryTypes.h"
#include "Platform/PlatformCapabilities.h"
#include "Gui/Theme/Language.h"
#include "Gui/Theme/ThemeKind.h"
#include "Gui/Controls/Toast.h"

#include <QByteArray>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

class QCheckBox;
class QNetworkAccessManager;
class QResizeEvent;
class QHideEvent;

namespace GyanisScribe::Core
{
    class ISettingsStore;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Gui
{
    class Button;
    class IconProvider;
    class ThemeManager;
} // namespace GyanisScribe::Gui

namespace GyanisScribe::Core
{
    class HistoryStore;
    class MemoryIndex;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Gui
{
    class HistoryView;
} // namespace GyanisScribe::Gui

namespace GyanisScribe::Gui
{
    class MemoryView;
    class SettingsBrowser;
    class SettingsPage;
} // namespace GyanisScribe::Gui

namespace GyanisScribe::Plugins
{
    class FfmpegAudioDeviceEnumerator;
    class FfmpegVideoEncoderEnumerator;
} // namespace GyanisScribe::Plugins

namespace GyanisScribe::Platform
{
    class IPlatformIntegration;
} // namespace GyanisScribe::Platform

namespace GyanisScribe::App
{
    /// 托盘动作的枚举，声明在 App/GyanisScribe::App::TrayController.h；这里只要一个不透明的前向声明，
    /// 为的是动作条能发同一个枚举而不用把整个托盘类拖进这张窗口的头
    enum class TrayAction;
} // namespace GyanisScribe::App

namespace GyanisScribe::Main
{
    /**
     * @brief 主窗口能直接跳到的页面
     * @details 枚举只表示页面身份：目录顺序由 pageChoices() 的唯一登记表决定，托盘与热键也拿身份当跳转目标。
     *          新增一项要同时给 pageChoices() 加一行和一个 buildPage() 分支，两处都齐了界面才完整——
     *          只加枚举会让那一页在导航里出现却点开空白。
     */
    enum class MainWindowPage
    {
        General,    ///< 通用
        Capture,    ///< 截图
        Annotation, ///< 标注
        Pin,        ///< 贴图
        Record,     ///< 录屏
        Ocr,        ///< 文字识别
        Hotkey,     ///< 快捷键
        Theme,      ///< 主题
        About,      ///< 关于
        History,    ///< 历史
        Memory,     ///< 记忆库
    };

    /**
     * @brief 「整屏截图」那一组菜单项：多屏时每块屏一条
     * @param screenNames 现有屏幕名，按平台给的原样
     * @return 每块屏一条的标签；只有一块屏（或一块都没有）时返回空表——单屏上没有「另一块」可点
     * @details 标签里带屏名：两块 1920×1080 的屏在「整屏截图」四个字下分不出谁是谁。
     */
    [[nodiscard]] std::vector<QString> screenCaptureLabels(const QStringList &screenNames);

    /**
     * @brief 主窗口的一页
     * @details 页、分组、目录标签与目录图标绑在同一行：托盘菜单、导航文字与 open() 都从这张表来。
     */
    struct PageChoice
    {
        MainWindowPage   page;  ///< 这一行对应的页
        std::string_view label;   ///< 目录行上的中文名
        std::string_view icon;    ///< 目录图标名，必须在图标供给器中存在
        std::string_view section; ///< 目录分组名
    };

    /**
     * @brief 主窗口的全部页，表的登记顺序就是目录顺序
     * @return 只读表格
     */
    [[nodiscard]] std::span<const PageChoice> pageChoices();

    /**
     * @brief 某一页在登记表中的位置
     * @param page 目标页
     * @return 表位置；页不在表里时返回 -1
     */
    [[nodiscard]] int indexOfMainWindowPage(MainWindowPage page);

    /**
     * @brief 主题下拉框的一行
     * @details 档位与它的中文标签绑在同一行里，序号只有这张表一个真源；
     *          分开放就要在控件里再抄一份标签，抄错时用户选「深色」拿到的却是别的档。
     */
    struct ThemeChoice
    {
        GyanisScribe::Gui::ThemeKind kind;  ///< 选中这一行时应用的档位
        std::string_view             label; ///< 下拉框里显示的中文名
    };

    /**
     * @brief 主题下拉框的全部行
     * @return 只读表格，下标即下拉框序号
     */
    [[nodiscard]] std::span<const ThemeChoice> themeChoices();

    /**
     * @brief 下拉框序号与主题档位的互指
     * @param index 下拉框序号
     * @return 对应档位；序号越界返回空
     */
    [[nodiscard]] std::optional<GyanisScribe::Gui::ThemeKind> themeKindAt(int index);

    /**
     * @brief 主题档位在下拉框里的序号
     * @param themeKind 档位
     * @return 序号；档位不在表里时返回 -1
     */
    [[nodiscard]] int indexOfThemeKind(GyanisScribe::Gui::ThemeKind themeKind);

    /**
     * @brief 界面语言下拉框的一行
     * @details 标签按各自语言自称（「中文」与「English」），所以这一列不进翻译目录：
     *          切成英文后仍要能认出「中文」是哪一项，否则用户回不去。
     */
    struct LanguageChoice
    {
        GyanisScribe::Gui::AppLanguage language; ///< 选中这一行时写入配置的档位
        std::string_view               label;    ///< 下拉框里显示的自称文本
    };


    /**
     * @brief 下拉框序号与语言档位的互指
     * @param index 下拉框序号
     * @return 对应档位；序号越界返回空
     */
    [[nodiscard]] std::optional<GyanisScribe::Gui::AppLanguage> appLanguageAt(int index);

    /**
     * @brief 语言档位在下拉框里的序号
     * @param language 档位
     * @return 序号；档位不在表里时返回 -1
     */
    [[nodiscard]] int indexOfAppLanguage(GyanisScribe::Gui::AppLanguage language);

    /**
     * @brief 关于页正文
     * @param version 应用版本
     * @return 一段可以直接显示的富文本（Qt Rich Text）
     * @details 版本号只从工程真源传进来，这里不写第二份字面量；
     *          许可一句指向仓库里的第三方许可清单，避免在界面上抄一份会漂移的清单；
     *          仓库链接由显示方接 linkActivated 打开，正文里只放地址。
     */
    [[nodiscard]] QString aboutText(const QString &version);

    /**
     * @brief 检查更新的结果转成状态行富文本
     * @param verdict 这一次检查的判定
     * @return 只有地址是 http/https 时才给出可点的链接；正文与服务端文案一律按纯文本转义
     * @details 版本标签与地址都来自远端：不转义时一个带尖括号的标签会把整行吃成标记，
     *          而 javascript: 之类的地址也不该被摆成可点项交给系统浏览器。
     */
    [[nodiscard]] QString updateStatusHtml(const GyanisScribe::App::UpdateVerdict &verdict);

    /**
     * @brief 主窗口
     * @details 这个工具平时住在托盘与热键上，主窗口只是配置与信息的入口：
     *          关掉它就回到托盘，不退出程序。
     *          版面是左侧导航加右侧一页，导航顺序就是 pageChoices() 的顺序。
     */
    class MainWindow : public QWidget
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造主窗口
         * @param settings 配置存储，页面上的每一项都直接读写它
         * @param theme 主题管理器，主题下拉即时生效走它
         * @param icons 图标供给器
         * @param historyStore 历史清单，历史页从它读列表、往它删记录
         * @param memoryIndex 记忆库索引，记忆页从这里搜索与统计；引用须比本窗口活得久
         * @param capabilities 平台能力表：热键页按它决定给不给登记入口，
         *        没有全局热键后端的平台上改组合键不会生效，界面不许装作会生效
         * @param integration 平台动作出口：开机启动、单实例唤醒这类真要落地的事经它去做；
         *        能力位只说「有没有」，动作得有一个真对象，两者不许互相顶替
         * @param parent Qt 父对象
         * @param updateNetwork 可选的更新请求入口；不传时窗口自建一个归自己所有，传入时只借用，调用方须保证它比窗口活得久
         * @note 刻意不认识 AppController：热键与语言的改动由各自的订阅者接走，
         *       设置页不需要为了「生效」去拖一个控制器进来。历史页的三个出口同样只发信号。
         */
        explicit MainWindow(GyanisScribe::Core::ISettingsStore &settings, GyanisScribe::Gui::ThemeManager &theme, GyanisScribe::Gui::IconProvider &icons,
                            GyanisScribe::Core::HistoryStore &historyStore, GyanisScribe::Core::MemoryIndex &memoryIndex, GyanisScribe::Platform::PlatformCapabilities capabilities,
                            GyanisScribe::Platform::IPlatformIntegration &integration, QWidget *parent = nullptr, QNetworkAccessManager *updateNetwork = nullptr);

        /**
         * @brief 析构：设备枚举器要在这里才看得到完整类型，窗口几何也在这里落盘
         * @details 头里对枚举器只有前向声明，而 unique_ptr 的隐式析构会被内联进每个 include 本头的
         *          翻译单元 —— GCC 在那里嫌类型不完整（实测 C++ 侧红，MSVC 侧看不出）。
         *          顺手把当前几何存进配置，下次构造按它还原。
         */
        ~MainWindow() override;

        /**
         * @brief 切到某一页并显示窗口
         * @param page 目标页
         * @details 页不在表里时只记日志不切换：切到第 0 页会把用户的操作读成「点了没反应」，
         *          而日志里留着的是他真正想要的那一页。
         */
        void open(MainWindowPage page);

        /**
         * @brief 托盘菜单装成功后是否收起顶部动作条
         * @param available 托盘可用时传 true：动作条整条隐藏，入口交给托盘
         * @details 无托盘的机器（容器、精简桌面）仍靠这条动作条，因此只隐藏不销毁。
         */
        void setTrayMenuAvailable(bool available);

        /**
         * @brief 重读历史清单并刷新历史页
         * @details 截图与录屏落盘之后由控制器调用：列表不会自己发现盘上多了文件。
         */
        void refreshHistory();

        /**
         * @brief 重读记忆索引并刷新记忆库页
         * @details 索引变化与统计更新时由控制器调用；页隐藏着时只更新统计，列表与缩略图等翻到这一页补上。
         */
        void refreshMemory();

        /**
         * @brief 把记忆功能的开关状态摆进设置页勾选与记忆页横幅
         * @param enabled 记忆功能是否已开启
         * @note 这是功能开关，与 QWidget::setEnabled 的整页禁用不是一回事
         */
        void setMemoryEnabled(bool enabled);

        /**
         * @brief 更新记忆页识别后端可用性横幅
         * @param available 后端是否可用
         * @param reason 不可用时的中文原因与替代做法
         */
        void setMemoryOcrAvailability(bool available, const QString &reason);

        /**
         * @brief 更新记忆页数据库错误横幅
         * @param reason 中文原因；空串表示错误已恢复
         */
        void setMemoryDatabaseError(const QString &reason);

        /**
         * @brief 更新记忆页的导入进度
         * @param progress 已扫描、已入库、跳过、失败与取消状态
         * @details 进度对话框归记忆视图自己持有，主窗口只转发。
         */
        void setMemoryImportProgress(const Core::MemoryImportProgress &progress);

        /// 收起记忆页的导入进度对话框；还没创建过时是空操作
        void hideMemoryImportProgress();

        /**
         * @brief 把设置里的排除应用名单交给记忆页
         * @param processes 完整名单；排除对话框按它决定初始勾选
         */
        void setMemoryExcludedProcesses(QStringList processes);

        /**
         * @brief 把当前全部设置导出成一个文件，并把结果落成一条气泡提示
         * @param filePath 目标路径；界面上来自「导出配置…」的对话框
         * @details 写成一条消息而不是返回值：按钮那一层只需要「发生了什么、用户看见什么」，
         *          失败时原因同时进日志（日志保持中文）与气泡（走界面语言）。
         * @note 公开是为了让用例能直接驱动「选好路径以后发生的事」——文件对话框要人点，判据钉不到它身上。
         */
        void exportSettingsToFile(const QString &filePath);

        /**
         * @brief 从一个文件把设置读回来，并把结果与「要重开哪一处」落成一条气泡提示
         * @param filePath 来源路径，须是本程序导出的那种 JSON 形状
         * @details 逐项走的仍是 setValue，所以每个键都会发出变更通知：订阅配置的模块（热键、主题）
         *          立刻跟上新值；而这一页上已经摆好的控件不会自己重读，提示里要说明重开设置窗口。
         */
        void importSettingsFromFile(const QString &filePath);

        /**
         * @brief 把现在用的那份色板写成一份可分享的文件（一行一格 #RRGGBB）
         * @param filePath 目标路径；界面上来自「导出色板…」的对话框
         * @details 公开是为了让判据能驱动「选好路径以后发生的事」——文件对话框要人点。
         *          配置里那份读不出时报原样原因，不拿内置那八格冒充用户存的那份。
         */
        void exportPaletteToFile(const QString &filePath);

        /**
         * @brief 从一份色板文件读回来，整份替换配置里那一格
         * @param filePath 来源路径，一行一格 #RRGGBB（逗号分隔的手写清单也认）
         * @details 整份替换而不是追加：追加会把两次导入变成两份重复的色块；
         *          写坏的那一次保持旧色板，工具栏在下一次打开标注窗时换成新的一份。
         */
        void importPaletteFromFile(const QString &filePath);

        /**
         * @brief 注入「现在能不能安装更新」的就绪检查
         * @param check 返回空串表示可以安装；返回非空则作为暂时不能安装的原因展示，等用户再点安装时重新询问
         * @details 供启动安装前检查录屏、标注等未保存工作；默认不设置，等同于就绪。
         */
        void setUpdateReadinessCheck(std::function<QString()> check);

        /**
         * @brief 换掉启动更新安装包的那一步，供用例捕获路径而不真的拉起安装程序
         * @param launcher 接收校验通过的安装包路径，返回是否已成功启动；为空时退回 launchUpdateInstaller
         */
        void setUpdateInstallLauncherForTesting(std::function<bool(const QString &)> launcher);

    signals:
        /**
         * @brief 动作条或「更多」菜单里点了一步
         * @param action 那一步对应的托盘动作枚举
         * @details 与托盘菜单发的是同一个枚举、界面层也是同一个出口：一条动作要么两处都能做，
         *          要么两处都没了，不允许出现「只在托盘里有」这种在没有托盘的机器上找不到的入口。
         */
        void actionRequested(GyanisScribe::App::TrayAction action);

        /**
         * @brief 点了「整屏截图：<屏名>」那一条
         * @param screenName 要点名抓的那块屏
         * @details 与 actionRequested 分开一条：托盘动作那枚举里不带屏名，
         *          而取值恰好与「光标所在那块」不同的只有这一条路。
         */
        void captureScreenRequested(const QString &screenName);

        /**
         * @brief 历史页要求把一条成品重新贴回屏幕
         * @param filePath 成品文件路径
         */
        void historyPinRequested(const std::filesystem::path &filePath);

        /**
         * @brief 历史页要求对一条成品做文字识别
         * @param filePath 成品文件路径
         */
        void historyOcrRequested(const std::filesystem::path &filePath);

        /**
         * @brief 历史页要求从清单里去掉一条
         * @param filePath 成品文件路径
         */
        void historyRemoveRequested(const std::filesystem::path &filePath);

        /**
         * @brief 历史页请求打开这条记录成品所在的那个目录
         * @param filePath 选中的那条记录
         */
        void historyOpenFolderRequested(const std::filesystem::path &filePath);

        /// 历史页请求清空整份清单（成品文件不动）
        void historyClearRequested();

        /**
         * @brief 真正进到记忆库页的那一下
         * @details 导航行、托盘菜单与 open() 三条路都从这一条报出，控制器据此清掉原图已不在的行再重读列表；
         *          一次进入只报一次，停在原地不报，离开这一页也不报。
         */
        void memoryPageShown();

        /**
         * @brief 记忆页要求把这条截图重新贴回屏幕
         * @param filePath 原图路径
         */
        void memoryPinRequested(const std::filesystem::path &filePath);

        /**
         * @brief 记忆页要求用系统默认程序打开这条原图
         * @param filePath 原图路径
         */
        void memoryOpenFileRequested(const std::filesystem::path &filePath);

        /**
         * @brief 记忆页请求打开这条原图所在的目录
         * @param filePath 选中的那条记录
         */
        void memoryOpenFolderRequested(const std::filesystem::path &filePath);

        /**
         * @brief 记忆页要求重新识别一条
         * @param id 条目主键
         */
        void memoryRetryOcrRequested(qint64 id);

        /**
         * @brief 记忆页要求从索引里删掉一条（原文件保留）
         * @param id 条目主键
         */
        void memoryRemoveRequested(qint64 id);

        /// 记忆页请求选择文件夹并导入旧截图
        void memoryImportRequested();

        /// 记忆页请求清空整个索引（原文件保留）
        void memoryClearRequested();

        /**
         * @brief 记忆页的排除名单已由用户在对话框里确认
         * @param processes 完整名单，未排除的应用不在其中
         */
        void memoryExcludeRequested(QStringList processes);

        /// 记忆页的启用引导被点了
        void memoryEnableRequested();

        /// 记忆页的数据库错误横幅上点了重建索引
        void memoryRebuildRequested();

        /// 记忆页请求重试所有待识别条目
        void memoryRetryPendingRequested();

        /// 导入进度对话框里点了取消
        void memoryImportCancelRequested();

        /**
         * @brief 通用页的「截图记忆」勾选被用户改了
         * @param enabled 用户想打开还是关掉
         * @details 只报用户的动作；控制器处理完状态之后经 setMemoryEnabled 回写勾选与横幅。
         */
        void memoryEnabledToggled(bool enabled);

        /**
         * @brief 主窗口要落进气泡的一条提示
         * @param message 界面语言的正文（历史页与导入导出共用这一条通道）
         * @param kind 语义种类
         */
        void messageForUser(const QString &message, GyanisScribe::Gui::ToastKind kind);

    protected:
        void resizeEvent(QResizeEvent *event) override;

        /**
         * @brief 主窗藏起来（关窗只是隐藏）时取消还在飞的更新下载
         * @details 用户已经离开这次安装：关窗后不许下载完就拉起安装器再让进程退出。
         *          取消清掉半成品并把关于页恢复成「下载并安装」，重新打开即可再来一轮。
         */
        void hideEvent(QHideEvent *event) override;

        /**
         * @brief 把色板文件内容写满目标文件
         * @param filePath 目标路径
         * @param bytes 要写入的字节
         * @return 写满、冲刷成功且无设备错误时成功；否则返回带原因的 FileWriteFailed
         * @details 写入的最后一环单列出来，测试可以在这里注入半写或设备错误；默认实现走 QFile。
         */
        [[nodiscard]] virtual GyanisScribe::Base::Expected<void> writePaletteFile(const QString &filePath, const QByteArray &bytes);

    private:
        /**
         * @brief 搭某一页
         * @param page 目标页，取值只会来自 pageChoices()
         * @return 归本窗口所有的页控件；这一页还没有搭法时返回空指针
         * @details 分派只认枚举、不认序号：表里新加一页而这里漏了一支时，
         *          调用方会跳开这一行并在日志里点名，导航与堆叠页因此不会错位半格。
         */
        GyanisScribe::Gui::SettingsPage *buildPage(MainWindowPage page);

        /// 通用页：界面语言
        GyanisScribe::Gui::SettingsPage *buildGeneralPage();
        /// 通用页里「导出 / 导入配置」那一行：两个按钮各开一个文件对话框，活交给上面的两个公开方法做
        QWidget *buildTransferRow();
        /// 标注页里「导出 / 导入色板」那一行：同一对按钮的形状，活交给色板那两个公开方法做
        QWidget *buildPaletteTransferRow();
        /// 截图页：成品目录与取色复制的写法
        GyanisScribe::Gui::SettingsPage *buildCapturePage();
        /// 标注页：默认线宽与字号
        GyanisScribe::Gui::SettingsPage *buildAnnotationPage();
        /// 贴图页：新建贴图的默认不透明度
        GyanisScribe::Gui::SettingsPage *buildPinPage();
        /// 录屏页：成品目录与默认帧率
        GyanisScribe::Gui::SettingsPage *buildRecordPage();
        /// 识别页：识别语言与模型目录
        GyanisScribe::Gui::SettingsPage *buildOcrPage();
        /// 快捷键页：每个全局动作一行
        GyanisScribe::Gui::SettingsPage *buildHotkeyPage();
        /// 主题页：配色方案
        GyanisScribe::Gui::SettingsPage *buildThemePage();

        /**
         * @brief 窗口顶部那条常设动作条
         * @return 装着主操作按钮与「更多」菜单的容器
         * @details 条目直接取自托盘那张表：表里有的这里就有，表里没有的这里也不许多造一份。
         */
        QWidget *buildActionBar();

        /**
         * @brief 按窗口最小档与动作条当前可见状态重算最小宽度
         * @details 设置内容在页内折行，不抬升整窗宽度；可见的动作条仍须完整显示。
         */
        void updateMinimumWindowWidth();

        /// 关于页
        GyanisScribe::Gui::SettingsPage *buildAboutPage();
        /// 历史页：缩略图列表与三个出口
        GyanisScribe::Gui::SettingsPage *buildHistoryPage();
        /// 记忆库页：搜索、筛选、结果卡片与页脚统计
        GyanisScribe::Gui::SettingsPage *buildMemoryPage();

        GyanisScribe::Core::ISettingsStore                                  &m_settings;            ///< 配置存储，不拥有
        GyanisScribe::Gui::ThemeManager                                     &m_theme;               ///< 主题管理器，不拥有
        GyanisScribe::Gui::IconProvider                                     &m_icons;               ///< 图标供给器，不拥有
        GyanisScribe::Platform::PlatformCapabilities                         m_capabilities;        ///< 平台能力表：热键页按它给不给登记入口
        GyanisScribe::Gui::SettingsBrowser                                      *m_settingsBrowser = nullptr; ///< 目录、搜索、共享页壳与当前页
        QWidget                                                             *m_actionBar = nullptr; ///< 顶部动作条；托盘可用时隐藏，无托盘时是唯一入口
        bool                                                                 m_compact = false; ///< 最近一次按主窗宽度确定的目录密度

        void setCompact(bool compact);
        std::unique_ptr<GyanisScribe::Plugins::FfmpegAudioDeviceEnumerator>  m_audioDevices;        ///< 录屏页那两路设备清单的来源，一次查询两格共用
        std::unique_ptr<GyanisScribe::Plugins::FfmpegVideoEncoderEnumerator> m_videoEncoders;       ///< 录屏页编码器清单的来源：逐个候选真探一遍
        GyanisScribe::Platform::IPlatformIntegration                        &m_integration;         ///< 平台动作（当前只有开机启动那一格）：能力位可以造假，动作要有真对象
        GyanisScribe::Core::HistoryStore                                    &m_historyStore;        ///< 历史清单，历史页从它读
        GyanisScribe::Core::MemoryIndex                                     &m_memoryIndex;         ///< 记忆索引，记忆页从它查
        // 排在历史后面只为照声明次序初始化（它默认是空的，构造列表里没写它；夹在中间会让后两项的初始化次序与声明不符）
        QNetworkAccessManager *m_updateNetwork = nullptr;                             ///< 关于页的更新请求入口：为空时自建，注入时只借用
        std::unique_ptr<GyanisScribe::App::UpdateChecker> m_updateChecker;           ///< 检查更新那一条：关于页按一下才发请求，不是启动就联网
        std::unique_ptr<GyanisScribe::App::UpdateDownloader> m_updateDownloader;     ///< 下载并校验安装包那一条：关于页点「下载并安装」才发请求
        std::optional<GyanisScribe::App::UpdateAsset> m_pendingUpdate;               ///< 最近一次检查给出的可安装更新；重新检查或没有时为空
        QString m_verifiedUpdatePath;                                                ///< 已下载并校验通过的安装包路径；等就绪检查通过或重试启动时复用
        std::function<QString()> m_updateReadinessCheck;                             ///< 安装前问一次现在能不能装：空或返回空串表示就绪
        std::function<bool(const QString &)> m_updateInstallLauncher;                ///< 启动安装程序的那一步；为空时用 launchUpdateInstaller
        QPointer<GyanisScribe::Gui::Button> m_updateInstallButton;                   ///< 关于页的下载/安装按钮；页未建时为空
        GyanisScribe::Gui::HistoryView                   *m_history       = nullptr; ///< 历史页控件，重读清单时刷新它
        GyanisScribe::Gui::MemoryView                    *m_memory        = nullptr; ///< 记忆库页控件，重读索引与各条横幅都在它身上
        QCheckBox                                        *m_memoryToggle  = nullptr; ///< 通用页的「截图记忆」勾选
        bool                                              m_memoryEnabled = false;   ///< 记忆功能开关的当前状态，勾选与横幅都以它为准
        // 记忆页延迟构建：构建前来自控制器的状态先记在这里，页面搭好时一次补上
        bool                                              m_memoryRefreshPending = false; ///< 页面搭好前就来过刷新请求，搭好时补一次
        bool                                              m_memoryOcrAvailable = true; ///< 最近一次上报的识别后端可用性
        QString                                           m_memoryOcrReason; ///< 最近一次上报的不可用原因
        QString                                           m_memoryDatabaseError; ///< 最近一次上报的数据库错误，空串表示已恢复
        std::optional<GyanisScribe::Core::MemoryImportProgress> m_memoryImportProgress; ///< 最近一次导入进度，未开始时为空
        QStringList                                       m_memoryExcludedProcesses; ///< 最近一次上报的排除应用名单
    };

} // namespace GyanisScribe::Main
