/**
 * @file AnnotationWindowLayout.h
 * @brief 标注窗首次出现时的摆放：按画布、捕获区域与屏几何算出窗口矩形
 * @author Gyanis
 * @date 2026-11-15
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QRect>
#include <QSize>

namespace GyanisScribe::Core
{

    /**
     * @brief 算出标注窗首次出现时的窗口矩形
     * @param canvasLogicalSize 画布逻辑尺寸
     * @param captureRegion 捕获区域（全局逻辑坐标）；空矩形表示没有可用的原始区域
     * @param screenGeometry 该屏的全局几何
     * @param screenAvailable 该屏的可用区，居中时按它算
     * @return 窗口矩形（全局逻辑坐标）
     * @note 窗口宽、高各取画布与屏的较小值。判据依次是：画布不比屏大、区域非空且整块落在
     *       屏内时，窗口左上取区域左上，截图与原桌面位置对齐；画布不比屏大而区域为空或跨出
     *       屏边时，在可用区居中；画布比屏大时纵向贴屏顶，横向贴区域左边（没有区域时贴屏
     *       左边）；最后把窗口整体夹进屏几何，左、上不越出屏左、上边，右、下不越出屏右、下边。
     *       夹取只管初始摆放，之后的窗口移动不受此约束。
     */
    [[nodiscard]] QRect layoutAnnotationWindow(const QSize &canvasLogicalSize, const QRect &captureRegion,
                                               const QRect &screenGeometry, const QRect &screenAvailable);

} // namespace GyanisScribe::Core
