/**
 * @file StepHtmlBuilder.h
 * @brief 把步骤列表导出成单文件 HTML 教程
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
#include <QString>

#include <filesystem>
#include <vector>

namespace GyanisScribe::Core
{
    /// 内嵌前把整图最长边缩到的像素上限；小图保持原尺寸，不放大
    inline constexpr int kStepHtmlImageEdge = 1600;

    /// 内嵌 JPEG 的质量档
    inline constexpr int kStepHtmlJpegQuality = 85;

    /**
     * @brief 生成完整的单文件 HTML 教程
     * @param steps 按显示顺序排列的步骤；编号按位置从 1 起，不看 RecordedStep::index
     * @param generatedAt 生成时刻，写进标题区
     * @return 含内联样式与 data URI 图片的完整文档；steps 为空时返回空串
     * @details 说明、窗口标题与抓屏错误都按 HTML 文本转义；图片读不出来时显示占位；
     *          点击步骤按最终显示序号画上圆环与序号后再内嵌，磁盘上的截图保持原样；
     *          整图先缩到最长边不超过 1600，再按 JPEG 质量 85 编码成 base64 data URI。
     *          说明被清空时只写类型标签，不再回填元素名或窗口标题。
     */
    [[nodiscard]] QString buildStepHtml(const std::vector<RecordedStep> &steps, const QDateTime &generatedAt);

    /**
     * @brief 把每一步的截图读出并按最终显示序号画好点击标记
     * @param steps 按显示顺序排列的步骤
     * @return 与 steps 一一对应的图像；读不出来的项为空图，导出时按该步没有截图显示占位
     * @details 可在工作线程直接调用（QGuiApplication 须已存在且调用期间不销毁）：Qt 6.12 允许跨线程
     *          用 QPainter 画 QImage，QFont 字体缓存按线程隔离；导出 worker 就在自己的线程里逐张准备。
     *          调用只读取 steps 并返回独立的值对象，不访问会话、控件或其它 GUI 线程对象。
     */
    [[nodiscard]] std::vector<QImage> prepareStepHtmlImages(const std::vector<RecordedStep> &steps);

    /**
     * @brief 用事先准备好的截图生成 HTML；工作线程可直接调用
     * @param steps 按显示顺序排列的步骤
     * @param generatedAt 生成时刻，写进标题区
     * @param preparedImages 与 steps 一一对应，来自 prepareStepHtmlImages（可在工作线程准备）；缺项或空图直接写无图占位
     * @return 含内联样式与 data URI 图片的完整文档；steps 为空时返回空串
     * @details 本重载只编码传入的图，不回退读取截图文件或重新标注；只有两参数同步重载保留现场读图标注。
     */
    [[nodiscard]] QString buildStepHtml(const std::vector<RecordedStep> &steps, const QDateTime &generatedAt, const std::vector<QImage> &preparedImages);

    /**
     * @brief 把步骤教程写进 HTML 文件
     * @param filePath 目标文件，已存在则覆盖；父目录不存在时先创建
     * @param steps 按显示顺序排列的步骤
     * @param generatedAt 生成时刻，写进标题区
     * @return 成功返回空载荷；没有步骤时返回 InvalidArgument，写盘失败返回带路径的中文 Error
     * @details 写盘走 QSaveFile：先写临时文件再整体换名，中途失败不会留下半份教程。
     */
    [[nodiscard]] Base::Expected<void> writeStepHtml(const std::filesystem::path &filePath, const std::vector<RecordedStep> &steps, const QDateTime &generatedAt);

    /**
     * @brief 用事先准备好的截图写 HTML；工作线程可直接调用
     * @param filePath 目标文件，已存在则覆盖；父目录不存在时先创建
     * @param steps 按显示顺序排列的步骤
     * @param generatedAt 生成时刻，写进标题区
     * @param preparedImages 与 steps 一一对应，来自 prepareStepHtmlImages（可在工作线程准备）；缺项或空图直接写无图占位
     * @return 同 writeStepHtml；本重载不读截图文件也不重新标注，适合在后台线程执行
     */
    [[nodiscard]] Base::Expected<void> writeStepHtml(const std::filesystem::path &filePath, const std::vector<RecordedStep> &steps, const QDateTime &generatedAt, const std::vector<QImage> &preparedImages);

} // namespace GyanisScribe::Core
