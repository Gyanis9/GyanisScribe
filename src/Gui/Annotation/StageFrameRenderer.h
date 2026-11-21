/**
 * @file StageFrameRenderer.h
 * @brief 选框边框与抓点的纯绘制：本地裁剪视图与原生边框窗共用这一份
 * @author Gyanis
 * @date 2026-11-21
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Gui/Theme/DesignTokens.h"

#include <QImage>
#include <QPainter>
#include <QRect>
#include <QSize>

#include <algorithm>

namespace GyanisScribe::Gui
{
    /// 选框提示线的线宽，逻辑像素
    inline constexpr int kStageFramePenWidth = 2;

    /// 选框边框与抓点向外伸出的最大距离：脏区多让这么多，旧像素才清得干净
    inline constexpr int kStageFrameOutset = std::max(kStageFramePenWidth, kSelectionGripEdge / 2 + 1);

    /**
     * @brief 画选框提示线与抓点：视图的本地裁剪与全屏层的覆盖层共用这一份
     * @param painter 画笔
     * @param frameRect 选框在控件里的矩形
     * @param viewRect 视图矩形：贴近左/上沿的线往里让一像素，四条线只画露在视口里的部分
     * @param drawGrips 是否在选框的八个点画抓点
     */
    void paintSelectionFrame(QPainter &painter, const QRect &frameRect, const QRect &viewRect, bool drawGrips);

    /**
     * @brief 把选框边框与抓点画进一张透明图，供原生分层窗直接上屏
     * @param logicalSize 窗口的逻辑尺寸
     * @param dpr 设备像素比
     * @param frameRectLogical 选框在窗口内局部坐标系里的矩形
     * @param drawGrips 是否在选框的八个点画抓点
     * @return 物理尺寸为 @p logicalSize * @p dpr 的透明底图，已设置 devicePixelRatio
     */
    QImage renderStageFrameImage(const QSize &logicalSize, qreal dpr, const QRect &frameRectLogical, bool drawGrips);

} // namespace GyanisScribe::Gui
