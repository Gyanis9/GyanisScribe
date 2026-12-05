#include "Main/Application.h"
#include "App/CommandLine.h"

#include "Platform/CrashGuard.h"

#include "Base/Logger.h"
#include "Base/Paths.h"
#include "Base/Text.h"

#include <QApplication>
#include <QStringList>

#include <cstdio>
#include <format>
#include <iostream>
#include <vector>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#endif

namespace
{
    /// 把主进程的参数收成 QStringList：参数要在 QApplication 之前读（命令行动作影响装配方式）。
    /// Windows 上不能走 main 的 argv：那一条已经过本地码页转了一道，带中文的路径
    /// （--file 指定的落盘位置）到这儿就成了问号。用宽字符命令行自己拆，一个字节都不损失。
    [[nodiscard]] QStringList argumentsFromMain(const int argc, char *argv[])
    {
        QStringList arguments;
#ifdef Q_OS_WIN
        int             wideCount = 0;
        LPWSTR         *wide      = CommandLineToArgvW(GetCommandLineW(), &wideCount);
        if (wide != nullptr)
        {
            for (int index = 1; index < wideCount; ++index)
            {
                arguments << QString::fromWCharArray(wide[index]);
            }
            LocalFree(wide);
        }
        if (!arguments.isEmpty())
        {
            return arguments;
        }
#else
        (void) argc;
        (void) argv;
#endif
        for (int index = 1; index < argc; ++index)
        {
            arguments << QString::fromLocal8Bit(argv[index]);
        }
        return arguments;
    }
} // namespace

/**
 * @brief 进程入口
 * @details 启动顺序是刻意的：参数先解析（命令行动作决定装配方式：一次性动作都不锁单实例；
 *          截图/贴图/取色登记热键的那一步不做，自检另外登记一次以量启动路径），应用对象再建，
 *          命令行动作在崩溃兜底之后、单实例之前就走掉——它们要量的或做的只有那一件事。
 * @param argc 命令行参数个数
 * @param argv 命令行参数数组
 * @return 事件循环退出码；自检只在日志就绪且全部热键登记上时给 0，截图按落盘成败给出 0/1，参数写错给出 2
 */
int main(int argc, char *argv[])
{
    const auto parsed = GyanisScribe::App::parseStartupArguments(argumentsFromMain(argc, argv));
    if (!parsed.errorText.isEmpty())
    {
        std::fprintf(stderr, "%s\n%s\n", parsed.errorText.toLocal8Bit().constData(), GyanisScribe::App::commandLineUsageText().toLocal8Bit().constData());
        return 2;
    }
    if (parsed.request.action == GyanisScribe::App::CommandLineAction::Help)
    {
        std::cout << GyanisScribe::App::commandLineUsageText().toLocal8Bit().constData() << '\n';
        return 0;
    }
    if (parsed.request.action == GyanisScribe::App::CommandLineAction::Version)
    {
        std::printf("智录（GyanisScribe）%s\n", PROJECT_VERSION);
        return 0;
    }

    Application application(argc, argv, parsed.request);

    // 命令行动作：截图三档、贴图与取色各自收场，普通启动落到下面常驻那一路
    if (parsed.request.action != GyanisScribe::App::CommandLineAction::None)
    {
        return application.executeCommandLine(parsed.request);
    }

    // 单实例：第二次启动把前一份唤出来然后自己退出，而不是两个实例抢同一批全局热键
    if (!application.tryBecomePrimaryInstance())
    {
        const auto woken = application.wakePrimaryInstance();
        GyanisScribe::Base::Logger::info(woken ? "已有一个智录在运行：把它唤到前台后本次启动退出" : "已有一个智录在运行，但没能通知到它：本次启动退出，避免两份实例抢全局热键");
        return 0;
    }

    try
    {
        return QApplication::exec();
    } catch (...)
    {
        // 事件分发里的异常默认会走到 terminate；这里接住是为了给出退出码与那句人话
        const auto message = GyanisScribe::Platform::crashMessageFor(std::current_exception(),
                                                                     GyanisScribe::Base::Paths::toDisplayText(GyanisScribe::Base::Paths::logDirectory()).toStdString());
        GyanisScribe::Base::Logger::error(message.toStdString());
        return GyanisScribe::Platform::kCrashExitCode;
    }
}
