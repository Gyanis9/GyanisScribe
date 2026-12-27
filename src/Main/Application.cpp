#include "Main/Application.h"

#include "Main/AppController.h"
#include "App/SingleInstance.h"
#include "Base/Logger.h"
#include "Base/Paths.h"
#include "Core/Hotkey/IHotkeyManager.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/Motion.h"
#include "Gui/Theme/SquircleStyle.h"
#include "Platform/AnimationSettings.h"
#include "Platform/CrashGuard.h"

#include <QFileInfo>
#include <QNetworkProxyFactory>

#include <cstdio>
#include <format>
#include <iostream>
#include <memory>

namespace
{
    using GyanisScribe::App::CommandLineAction;
    /// 与 GitHub 账号同名，QSettings 的组织键与安装路径都取这个值
    constexpr const char *kOrganizationName = "Gyanis";

    /// 内部标识名，进注册表与配置目录，保持英文
    constexpr const char *kApplicationName = "GyanisScribe";
} // namespace

Application::Application(int &argc, char **argv, const GyanisScribe::App::CommandLineRequest &request) : QApplication(argc, argv)
{
    // 一次性的命令行动作（截图/贴图/取色/自检）：不锁单实例，脚本在托盘常驻时照样能用。
    // 截图/贴图/取色不碰全局热键；自检要量启动路，会登记一次热键并据结果给出退出码。
    // 托盘与主窗口仍随控制器现一下身：那是控制器构造的一部分，单独剪掉等于再造一条装配路
    const bool transientAction = GyanisScribe::App::isTransientCommandLineAction(request.action);
    const bool quitForUpdate  = request.action == GyanisScribe::App::CommandLineAction::QuitForUpdate;
    m_requestedAction         = request.action;

    // 身份三件套必须排在任何 Paths/Settings 调用之前，否则 QStandardPaths 会给出无组织名的路径
    setOrganizationName(QLatin1String(kOrganizationName));
    setApplicationName(QLatin1String(kApplicationName));
    // 品牌名不进翻译目录：切英文后用户仍然要能在任务栏与窗口标题里认出「智录」这个产品
    setApplicationDisplayName(QStringLiteral("智录"));
    setApplicationVersion(QStringLiteral(PROJECT_VERSION));

    // Qt 的 QNetworkAccessManager 默认不读系统代理与 PAC，一律直连；浏览器却走系统代理，
    // 同一网络下更新下载就会绕开代理直连 GitHub 而慢到几十 KB/s。排在控制器与任何网络入口建出来之前启用，
    // 让更新检查、安装包下载与图片抓取都沿用浏览器那套系统代理设置
    QNetworkProxyFactory::setUseSystemConfiguration(true);

    // 兜底要在日志、控制器与任何装配之前装好：这些步骤里崩一下也得留下转储，
    // 而且一次性命令行动作同样走本构造，装在这里它们才在保护范围内
    GyanisScribe::Platform::installCrashDumpWriter(GyanisScribe::Base::Paths::logDirectory(), QStringLiteral(PROJECT_VERSION).toStdWString());
    GyanisScribe::Platform::installTerminateHandler();

    // 正文档字号在这一处给一次：各窗口不再各自设字体，点值随系统 DPI 与字体缩放走
    auto bodyFont = font();
    bodyFont.setPointSize(static_cast<int>(GyanisScribe::Gui::kTextRolePointSizeBody));
    setFont(bodyFont);
    // 系统关掉「显示动画」时全局动效一起瞬时到位：这一档在界面建起来之前装好，
    // 第一枚 Toast 与第一张贴图就不会先按允许动画跑一拍
    GyanisScribe::Gui::setAnimationsEnabled(GyanisScribe::Platform::animationsEnabled());
    // 主窗口关掉就回托盘：这是常驻工具，退出只走托盘菜单那一条路。
    // Qt 的默认是「最后一个窗口关掉就退进程」，不设这一行时用户关掉设置窗会把程序整个带走，
    // 托盘图标与挂在屏幕上的贴图一起消失
    setQuitOnLastWindowClosed(false);

    // 菜单面板与控件形状改由 Gui 侧自绘：代理样式要在第一次装样式表、建第一扇窗口之前就位，
    // 否则原生菜单面板会先画一层方底。排在控制器之前，所有浮层都从第一帧起走同一条路径
    GyanisScribe::Gui::SquircleStyle::install();

    const auto logDirectory = GyanisScribe::Base::Paths::logDirectory();
    if (const auto ensured = GyanisScribe::Base::Paths::ensureDirectory(logDirectory); !ensured)
    {
        // 目录都建不出来时初始化必然也失败，原因走 Logger 的 stderr 兜底报出去；
        // 不提前 return：日志坏了不该让用户用不了截图，剩下的步骤照常走
        GyanisScribe::Base::Logger::error(std::format("启动时日志不可用：{}", ensured.error().message));
    } else if (const auto initialized = GyanisScribe::Base::Logger::initialize(logDirectory); !initialized)
    {
        GyanisScribe::Base::Logger::error(std::format("启动时日志初始化失败：{}", initialized.error().message));
    } else
    {
        GyanisScribe::Base::Logger::info(
                std::format("智录 {} 启动，日志目录 {}", applicationVersion().toStdString(), GyanisScribe::Base::Paths::toDisplayText(logDirectory).toStdString()));
        // 崩溃兜底装得比日志早，它自己那行只到了 stderr；日志接管后补记一行，读日志时才知道转储会落在哪
        GyanisScribe::Base::Logger::info(std::format("崩溃兜底已就位：崩溃转储会写到 {}", GyanisScribe::Base::Paths::toDisplayText(logDirectory).toStdString()));
    }

    // 单实例探测排在控制器与热键之前：落败的那一次启动不该装托盘、不该建主窗口、更不该去抢那七个
    // 全局热键。实测（本机连开两次进程）：排在后面时第二份会把整棵树建完（设置页那四条 ffmpeg
    // 警告就是它建主窗口留下的）、把七个热键挨个抢一遍（全部回 1409「已被占用」）才退出——
    // 用户那一侧看到的是第二个托盘图标一闪，外加一次白启动
    if (quitForUpdate)
    {
        // --quit-for-update 也归一次性动作（不锁单实例），但它不是自己干一件事，而是去给已经在跑的那一份传话：
        // 只建通信对象，不 acquire、不建控制器、不登记热键；不 acquire 也避免自己变成监听者或被自己建的管道挡住
        GyanisScribe::Base::Logger::info("命令行请求退出以更新：只给正在运行的实例传话，不锁单实例、不建界面、不登记热键");
        m_singleInstance    = std::make_unique<GyanisScribe::App::SingleInstance>();
        m_isPrimaryInstance = false;
    } else if (transientAction)
    {
        // 一次性启动不争单实例那把锁；控制器照建——自检量的正是这一条装配路，
        // 控制器不在时它只是一次空跑，失败也看不出来。
        // 这一路不恢复也不回写上次的贴图：那一刻的桌面不属于这个进程，--capture 还会把旧贴图截进图里
        GyanisScribe::Base::Logger::info("命令行动作启动：不锁单实例");
        m_isPrimaryInstance = true;
        m_controller        = std::make_unique<GyanisScribe::Main::AppController>(false);
    } else
    {
        m_singleInstance    = std::make_unique<GyanisScribe::App::SingleInstance>();
        m_isPrimaryInstance = m_singleInstance->acquire();
    }
    if (!m_isPrimaryInstance && !quitForUpdate)
    {
        // 唤醒与退出的判断在 Main 里；界面这一侧只留一条日志，别的一概不建
        GyanisScribe::Base::Logger::info("本次启动不是主实例：不建界面、不登记热键，交给 Main 去唤前一份");
    } else if (!transientAction)
    {
        m_controller = std::make_unique<GyanisScribe::Main::AppController>();
        registerStartupHotkeys();

        // 有人再来启动时唤前一份：唤的是控制器管着的那些窗口，因此这条接线只在主实例这一支上
        QObject::connect(m_singleInstance.get(), &GyanisScribe::App::SingleInstance::secondLaunchRequested, this,
                         [this]
                         {
                             GyanisScribe::Base::Logger::info("又有人启动智录：把设置窗口唤到前台，不再开第二份");
                             m_controller->openMainWindow(GyanisScribe::Main::MainWindowPage::General);
                         });
        // 安装包请求退出好替换文件：控制器知道哪些活还没收尾，由它给忙碌提示并决定何时 quit
        QObject::connect(m_singleInstance.get(), &GyanisScribe::App::SingleInstance::quitForUpdateRequested, this,
                         [this]
                         {
                             GyanisScribe::Base::Logger::info("收到退出以更新的请求：交给控制器处理");
                             m_controller->requestQuitForUpdate();
                         });
    } else if (request.action == CommandLineAction::SelfTest)
    {
        // 自检量的正是启动路上的热键登记：这一格照样登记一遍，结果进读数与退出码——
        // 一项没登记上就退 1。其余一次性动作（截一张、贴一张、取色）不碰全局热键，常驻实例的登记不被打断。
        // 打包冒烟设了那个环境变量：量的是随包 DLL 齐不齐，键位被本机别的程序占着不该算成品失败
        m_selftestHotkeyCheckSkipped = qEnvironmentVariableIsSet(GyanisScribe::App::kSelftestSkipHotkeysEnvVar);
        if (m_selftestHotkeyCheckSkipped)
        {
            GyanisScribe::Base::Logger::info("自检：按环境变量跳过全局热键登记，退出码只看日志与装配是否就绪");
        } else
        {
            registerStartupHotkeys();
        }
    }

    // 就绪判据只看日志有没有接管成功：界面在日志坏掉时照样能用，但 CI 的自检要把这一格判红
    m_isReady = GyanisScribe::Base::Logger::isInitialized();
}

Application::~Application()
{
    // 控制器先走：它负责注销热键、收掉遮罩；日志最后冲刷，才能把这些收尾也记下来
    m_controller.reset();
    GyanisScribe::Base::Logger::shutdown();
}


bool Application::tryBecomePrimaryInstance()
{
    // 探测在构造里做过一次——那时候才知道要不要建控制器、登记热键。这里不再调 acquire()：
    // 第二次调用会连上自己刚建的那条管道，把本进程判成「非主实例」
    return m_singleInstance != nullptr && m_isPrimaryInstance;
}

bool Application::wakePrimaryInstance()
{
    if (m_singleInstance == nullptr)
    {
        return false;
    }
    if (m_requestedAction == GyanisScribe::App::CommandLineAction::QuitForUpdate)
    {
        return m_singleInstance->notifyExisting(QStringLiteral("quit-for-update"));
    }
    return m_singleInstance->notifyExisting();
}

bool Application::isReady() const noexcept
{
    return m_isReady;
}

void Application::registerStartupHotkeys()
{
    if (m_controller == nullptr)
    {
        return;
    }
    if (const auto report = m_controller->registerHotkeys(); report)
    {
        m_hotkeyReport         = *report;
        m_hotkeyReportReceived = true;
        for (const auto &failure: m_hotkeyReport.failures)
        {
            GyanisScribe::Base::Logger::warning(std::format("热键「{}」没能登记：{}", failure.combination.toStdString(), failure.error.message));
        }
    } else
    {
        GyanisScribe::Base::Logger::error(std::format("热键登记没走通：{}", report.error().message));
    }
}

const GyanisScribe::Core::HotkeyReloadReport &Application::hotkeyReport() const noexcept
{
    return m_hotkeyReport;
}

int Application::runOneShotCapture(const GyanisScribe::App::CommandLineRequest &request)
{
    using GyanisScribe::App::captureOutputsContain;

    // 这两条连接活在控制器上，比本函数长命：状态按值放进 shared_ptr 捕获，栈退出后迟到的信号
    // 才不会写进一地已经回收的空间
    struct OneShotResult
    {
        int  exitCode = 1;
        bool finished = false;
    };
    auto       result = std::make_shared<OneShotResult>();
    // 点了 pin 就要留在桌面上：那一张贴图活在本进程里，退出就把它一起带走（与 --pin 同一档做法）
    const bool keepRunning = GyanisScribe::App::captureOutputsContain(request.outputs, GyanisScribe::App::CaptureOutput::Pin);
    // 落盘路径走标准输出、失败原因走标准错误：脚本按这两条接着干活；
    // 文本按本地码页打（控制台那一侧的编码），与日志文件名那条同一处口径
    const QMetaObject::Connection deliveredConnection =
            QObject::connect(m_controller.get(), &GyanisScribe::Main::AppController::commandLineCaptureDelivered, this,
                             [result, keepRunning](const QString &savedPath)
                             {
                                 // 没点名 file 时这一轮没有路径可打：空串不打，免得脚本把空行当成文件名
                                 if (!savedPath.isEmpty())
                                 {
                                     std::cout << savedPath.toLocal8Bit().constData() << '\n';
                                 }
                                 result->exitCode = 0;
                                 result->finished = true;
                                 if (!keepRunning)
                                 {
                                     QCoreApplication::quit();
                                 }
                             });
    const QMetaObject::Connection failedConnection = QObject::connect(
            m_controller.get(), &GyanisScribe::Main::AppController::commandLineActionFailed, this,
            [result](const QString &reason)
            {
                std::fprintf(stderr, "%s\n", reason.toLocal8Bit().constData());
                result->exitCode = 1;
                result->finished = true;
                QCoreApplication::quit();
            });

    // 抓帧当下就是同步完成的（整屏那一路尤其如此）：结果可能在 exec() 之前就到，
    // 而那时 quit() 是个空动作。失败且不保活时没有可等的东西：进去就再没人叫停
    m_controller->startCommandLineCapture(request);
    if (GyanisScribe::App::shouldRunEventLoopAfterOneShot(result->finished, keepRunning, result->exitCode))
    {
        QApplication::exec();
    }
    // 会话结束就把两条连接摘掉：之后控制器再怎么报一次，都跟这一轮无关了
    QObject::disconnect(deliveredConnection);
    QObject::disconnect(failedConnection);
    return result->exitCode;
}

int Application::executeCommandLine(const GyanisScribe::App::CommandLineRequest &request)
{
    using GyanisScribe::App::CommandLineAction;

    switch (request.action)
    {
        case GyanisScribe::App::CommandLineAction::SelfTest:
        {
            const auto &report = hotkeyReport();
            // 可见顶层窗口数也要报出来：托盘装不上时入口就只剩主窗口，这一格是那条降级真的落了地的读数
            int visibleTopLevels = 0;
            for (auto *widget: QApplication::topLevelWidgets())
            {
                if (widget->isVisible())
                {
                    ++visibleTopLevels;
                }
            }
            GyanisScribe::Base::Logger::info(std::format("自检：热键登记 {} 项、固定未登记 {} 项、自定义未登记 {} 项，日志就绪 {}，热键登记走通 {}，可见顶层窗口 {} 个",
                                                          report.registered, report.failures.size(), report.customFailures.size(), isReady(), m_hotkeyReportReceived,
                                                          visibleTopLevels));
            // 重登整体失败时没有可看的报告项：那一轮同样不能算通过，否则又是「一项没登记上却退 0」。
            // 跳过登记的那一轮没有报告可等，判据只剩日志与装配
            const bool checkHotkeys = !m_selftestHotkeyCheckSkipped;
            return GyanisScribe::App::selftestPassed(isReady() && (m_hotkeyReportReceived || !checkHotkeys), report, checkHotkeys) ? 0 : 1;
        }
        case GyanisScribe::App::CommandLineAction::CaptureFullScreen:
        case GyanisScribe::App::CommandLineAction::CaptureLastRegion:
        case GyanisScribe::App::CommandLineAction::CaptureWindow:
            if (m_controller == nullptr)
            {
                std::fprintf(stderr, "命令行动作没能开始：控制器没建起来（多半是日志目录不可用）\n");
                return 1;
            }
            return runOneShotCapture(request);
        case GyanisScribe::App::CommandLineAction::PinFile:
        {
            if (m_controller == nullptr)
            {
                std::fprintf(stderr, "命令行动作没能开始：控制器没建起来（多半是日志目录不可用）\n");
                return 1;
            }
            const auto pinned = m_controller->pinImageFile(request.filePath);
            if (!pinned)
            {
                std::fprintf(stderr, "%s\n", pinned.error().message.c_str());
                return 1;
            }
            // 贴图是常驻动作：贴出去之后留在桌面上，事件循环跑到用户自己关掉
            return QApplication::exec();
        }
        case GyanisScribe::App::CommandLineAction::ColorPick:
            if (m_controller == nullptr)
            {
                std::fprintf(stderr, "命令行动作没能开始：控制器没建起来（多半是日志目录不可用）\n");
                return 1;
            }
            if (const auto started = m_controller->startColorPick(); !started)
            {
                std::fprintf(stderr, "%s\n", started.error().message.c_str());
                return 1;
            }
            return QApplication::exec();
        case GyanisScribe::App::CommandLineAction::QuitForUpdate:
            // 没有正在运行的实例时没人可退：安装包据此知道不必等，按「没传到」给 1
            return wakePrimaryInstance() ? 0 : 1;
        default:
            return 0;
    }
}
