/**
 * @file Win32Autostart.h
 * @brief 开机启动项要写的那条命令行的拼法
 * @author Gyanis
 * @date 2026-10-11
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QByteArray>
#include <QString>

#include <string_view>

namespace GyanisScribe::Platform
{

    /// Run 键下那一条的名字：写与摘用的是同一个名字，改名时两处一起改
    inline constexpr std::string_view kAutostartValueName = "GyanisScribe";

    /**
     * @brief 拼出开机启动项要写的那条命令行
     * @param executablePath 可执行体的完整路径（QCoreApplication::applicationFilePath()）
     * @return 带引号的命令行；路径为空或全是空白时返回空串，调用方按「取不到自身路径」报错
     * @details 必须带引号：装到 Program Files 这类带空格的目录下时，不加引号的路径会被
     *          Windows 按空格切成两截，开机时起不来，而且不留任何提示。
     *          分隔符也要换成反斜杠：QCoreApplication::applicationFilePath() 返回正斜杠，
     *          而 Run 项由壳层解析时只认 Windows 的反斜杠路径，正斜杠的条目会被跳过。
     */
    [[nodiscard]] QString autostartCommandLine(const QString &executablePath);

    /**
     * @brief 按 StartupApproved 的数据判断启动项是否被壳层禁用
     * @param state StartupApproved\Run 下同名值的数据；空数据或不足一字节按未禁用处理
     * @return 首字节最低位为 1 时为 true；偶数状态（0、2、4、6）按允许启动处理
     * @details 用户在系统「启动」设置里关掉条目时，Run 值仍留在原处，壳层只在
     *          Explorer\StartupApproved\Run 下写一个状态值并跳过执行。状态首字节的最低
     *          位是禁用标记：0/2/4/6 允许启动，1/3/7 被禁用。空数据说明没有写过状态，
     *          按系统默认的允许启动处理。
     */
    [[nodiscard]] bool isAutostartDisabledByShell(const QByteArray &state);

} // namespace GyanisScribe::Platform
