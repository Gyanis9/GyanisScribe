/**
 * @file StepPdfExporter.h
 * @brief 把步骤列表导出成 PDF 教程
 * @author Gyanis
 * @date 2026-11-11
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Types.h"
#include "Core/Steps/StepTypes.h"

#include <QDateTime>

#include <filesystem>
#include <functional>
#include <vector>

class QPrinter;
class QTextDocument;

namespace GyanisScribe::Gui
{
    /// 替换打印动作的测试注入；返回 false 表示模拟打印失败
    using StepPdfPrintForTesting = std::function<bool(QPrinter &printer, QTextDocument &document)>;

    /**
     * @brief 把步骤教程写进 PDF 文件
     * @param filePath 目标文件，已存在则覆盖；父目录不存在时先创建
     * @param steps 按显示顺序排列的步骤；编号按位置从 1 起，不看 RecordedStep::index
     * @param generatedAt 生成时刻，写进标题区
     * @return 成功返回空载荷；没有步骤或路径为空时返回 InvalidArgument，
     *         建目录或落盘失败时返回带路径的中文 Error
     * @details 走 QTextDocument 加 QPrinter 的 A4 高分辨率档，步骤之间留间距、按可用高度流式分页，
     *          不强行每步一页。截图按最终显示序号现画点击标记后以 ImageResource 注册进文档，
     *          说明、窗口标题与抓屏错误都按 HTML 文本转义；图片读不出来时显示占位。
     *          先打到同目录的唯一临时 PDF，核对文件存在且非空后再原子替换目标；
     *          打印或替换失败时旧文件保持原样、临时文件被清掉，不在盘上留下半份 PDF。
     */
    [[nodiscard]] Base::Expected<void> writeStepPdf(const std::filesystem::path &filePath, const std::vector<Core::RecordedStep> &steps, const QDateTime &generatedAt);

    /**
     * @brief 与 writeStepPdf 相同，但把真正的打印动作换成注入回调
     * @param filePath 目标文件，已存在则覆盖；父目录不存在时先创建
     * @param steps 按显示顺序排列的步骤
     * @param generatedAt 生成时刻，写进标题区
     * @param print 打印回调，拿到已配置好输出文件名与页面参数的 printer 和已灌好 HTML 的 document；
     *              返回 false 表示模拟打印失败
     * @return 同 writeStepPdf；回调失败或回调没写出非空文件时返回 FileWriteFailed 并保留旧目标
     * @details 只给用例注入打印失败或空产出，落盘与替换规则和 writeStepPdf 完全一致。
     */
    [[nodiscard]] Base::Expected<void> writeStepPdfForTesting(const std::filesystem::path &filePath,
                                                              const std::vector<Core::RecordedStep> &steps,
                                                              const QDateTime &generatedAt,
                                                              const StepPdfPrintForTesting &print);

} // namespace GyanisScribe::Gui
