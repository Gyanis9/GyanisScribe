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
#include <QImage>

#include <filesystem>
#include <functional>
#include <vector>

class QTextDocument;

namespace GyanisScribe::Gui
{
    /// 替换写入临时 PDF 的测试注入，拿到临时文件路径与已灌好 HTML 的文档；返回 false 表示模拟写入失败
    using StepPdfPrintForTesting = std::function<bool(const QString &outputFileName, QTextDocument &document)>;

    /**
     * @brief 把步骤教程写进 PDF 文件
     * @param filePath 目标文件，已存在则覆盖；父目录不存在时先创建
     * @param steps 按显示顺序排列的步骤；编号按位置从 1 起，不看 RecordedStep::index
     * @param generatedAt 生成时刻，写进标题区
     * @return 成功返回空载荷；没有步骤或路径为空时返回 InvalidArgument，
     *         建目录或落盘失败时返回带路径的中文 Error
     * @details 走 QTextDocument 加 QPdfWriter 的 A4 高分辨率档，步骤之间留间距、按可用高度流式分页，
     *          不强行每步一页。截图按最终显示序号现画点击标记后以 ImageResource 注册进文档，
     *          说明、窗口标题与抓屏错误都按 HTML 文本转义；图片读不出来时显示占位。
     *          先打到同目录的唯一临时 PDF，核对文件存在且非空后再原子替换目标；
     *          打印或替换失败时旧文件保持原样、临时文件被清掉，不在盘上留下半份 PDF。
     */
    [[nodiscard]] Base::Expected<void> writeStepPdf(const std::filesystem::path &filePath, const std::vector<Core::RecordedStep> &steps, const QDateTime &generatedAt);

    /**
     * @brief 把每一步的截图读出并按最终显示序号画好点击标记
     * @param steps 按显示顺序排列的步骤
     * @return 与 steps 一一对应的图像；读不出来的项为空图，导出时按该步没有截图显示占位
     * @details 可在工作线程直接调用（QGuiApplication 须已存在且调用期间不销毁）：Qt 6.12 允许跨线程
     *          用 QPainter 画 QImage，QFont 字体缓存按线程隔离；导出 worker 就在自己的线程里逐张准备。
     *          调用只读取 steps 并返回独立的值对象，不访问会话、控件或其它 GUI 线程对象。
     */
    [[nodiscard]] std::vector<QImage> prepareStepPdfImages(const std::vector<Core::RecordedStep> &steps);

    /**
     * @brief 用事先准备好的截图写 PDF；工作线程可直接调用
     * @param filePath 目标文件，已存在则覆盖；父目录不存在时先创建
     * @param steps 按显示顺序排列的步骤；编号按位置从 1 起，不看 RecordedStep::index
     * @param generatedAt 生成时刻，写进标题区
     * @param preparedImages 与 steps 一一对应，来自 prepareStepPdfImages（可在工作线程准备）；缺项或空图直接写无图占位
     * @return 同 writeStepPdf；排版与打印在调用线程执行，落盘规则和旧目标保护完全一致
     * @details 本重载只处理传入的图，不读截图文件也不重新标注；只有三参数同步重载保留现场读图标注。
     *          在调用线程创建 QPdfWriter 与 QTextDocument；Qt 6.12 中它们的打印排版不要求 GUI 线程，
     *          但必须与创建它们的线程同一线程使用，worker 每次导出在自己的线程里创建并销毁。
     *          只写 PDF 不走 QPrinter：后者即使在 worker 上也会访问 Windows 全局打印机枚举缓存，该缓存不支持并发。
     */
    [[nodiscard]] Base::Expected<void> writeStepPdf(const std::filesystem::path &filePath,
                                                    const std::vector<Core::RecordedStep> &steps,
                                                    const QDateTime &generatedAt,
                                                    const std::vector<QImage> &preparedImages);

    /**
     * @brief 与 writeStepPdf 相同，但把真正的打印动作换成注入回调
     * @param filePath 目标文件，已存在则覆盖；父目录不存在时先创建
     * @param steps 按显示顺序排列的步骤
     * @param generatedAt 生成时刻，写进标题区
     * @param print 写入回调，拿到同目录的临时 PDF 路径与已灌好 HTML 的 document；返回 false 表示模拟写入失败
     * @return 同 writeStepPdf；回调失败或回调没写出非空文件时返回 FileWriteFailed 并保留旧目标
     * @details 只给用例注入打印失败或空产出，落盘与替换规则和 writeStepPdf 完全一致。
     */
    [[nodiscard]] Base::Expected<void> writeStepPdfForTesting(const std::filesystem::path &filePath,
                                                              const std::vector<Core::RecordedStep> &steps,
                                                              const QDateTime &generatedAt,
                                                              const StepPdfPrintForTesting &print);

} // namespace GyanisScribe::Gui
