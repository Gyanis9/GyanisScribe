/**
 * @file GpuStageWindow.h
 * @brief 承载单张 GPU stage 表面的原生顶层窗
 * @author Gyanis
 * @date 2026-11-22
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QColor>
#include <QImage>
#include <QPoint>
#include <QRect>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <memory>

namespace GyanisScribe::Platform::Windows
{
    /**
     * @brief 一次要上屏的 stage 帧
     * @details 所有矩形/点都是本窗局部逻辑坐标；图像按各自的 devicePixelRatio 换算到物理像素。
     */
    struct GpuStageFrame
    {
        QImage frozen;              ///< 冻屏，逻辑尺寸、DPR 已设；铺满整窗
        QImage annotations;         ///< 标注画布，ARGB32_Premultiplied；空表示没有标注
        quint64 annotationsRevision = 0; ///< 标注画布版本；>0 时只有版本变化才更新纹理
        QRect  annotationsDirtyPixels;   ///< 这一版相对上一版改动的物理像素矩形；空表示无法局部更新
        QRect  selection;           ///< 选框，屏幕局部逻辑坐标
        QRect  dim;                 ///< 压暗时留出的洞，屏幕局部逻辑坐标；空表示整窗压暗
        QPoint canvasOrigin;        ///< 标注画布左上角，屏幕局部逻辑坐标
        bool   gripsVisible = true; ///< 是否画八个抓点
        QColor maskColor;           ///< 压暗色（含 alpha）
        QColor accentColor;         ///< 边框与抓点描边色
        QColor gripFillColor;       ///< 抓点填充色
        int    cornerRadius = 0;    ///< 圆角预览半径，逻辑像素；0 表示不预览
    };

    /**
     * @brief D3D11 + DXGI flip-discard + D2D 的顶层 stage 窗
     * @details 只负责建窗、建设备/交换链、收帧上屏与显隐；不吃鼠标、不抢焦点、不设 owner。
     *          构造只摆好一个尚未建窗的占位，窗口与设备要等 create() 成功才在：
     *          因此建窗之前的 show()/setFrame() 一律返回 false，而不是抛异常。
     */
    class GpuStageWindow final
    {
    public:
        /**
         * @brief 建一个尚未建窗的对象：此时 isAvailable() 为 false，上屏之前要先调 create()
         */
        GpuStageWindow();

        /// 析构：销毁窗口并释放设备，重复调用 destroy() 也安全
        ~GpuStageWindow();

        GpuStageWindow(const GpuStageWindow &)            = delete;
        GpuStageWindow &operator=(const GpuStageWindow &) = delete;

        /**
         * @brief 在 screenLogical 处建一扇隐藏的顶层窗，并创建 D3D11/DXGI/D2D 对象
         * @param screenLogical 屏幕逻辑坐标与逻辑尺寸；内部按 @p dpr 换算成物理像素
         * @param dpr 设备像素比，必须为正
         * @return 全部对象都建起来返回 true；任何一步失败都会清理现场并返回 false
         */
        [[nodiscard]] bool create(const QRect &screenLogical, qreal dpr);

        /// 释放设备并销毁窗口；可从任意失败路径重复调用
        void destroy();

        /**
         * @brief 画一帧并上屏
         * @param frame 这一帧的冻屏、标注、选框与配色
         * @return 图像有效、绘制并 Present 成功时返回 true；失败不崩溃，返回 false
         * @details 每次调用只 Present 一次；冻屏与标注只在图像变化时重新上传。
         */
        [[nodiscard]] bool setFrame(const GpuStageFrame &frame);

        /// 窗口与 GPU 对象是否都还在：create 失败后为 false
        [[nodiscard]] bool isAvailable() const noexcept;

        /// 原生句柄，仅供用例核对窗口样式
        [[nodiscard]] HWND handleForTesting() const noexcept;

        /// 不激活地显示并重申置顶；窗口不可用时返回 false
        [[nodiscard]] bool show();

        /// 隐藏但保留窗口与设备；没有窗口时返回 false
        [[nodiscard]] bool hide();

        /// 从屏幕截图中排除本窗（WDA_EXCLUDEFROMCAPTURE）；系统不支持时返回 false
        [[nodiscard]] bool excludeFromCapture();

        /// 整张重建标注纹理的次数（设备重建后的首帧也算）
        [[nodiscard]] quint64 annotationsFullUploadCountForTesting() const noexcept;

        /// 用 CopyFromMemory 子矩形更新标注纹理的次数与累计像素数
        [[nodiscard]] quint64 annotationsPartialUploadCountForTesting() const noexcept;
        [[nodiscard]] quint64 annotationsUploadedPixelsForTesting() const noexcept;

    private:
        /// 在已建好的窗口上建 D3D11/DXGI/D2D 对象；失败时释放已建的那部分
        [[nodiscard]] bool createDevices();

        /// 真正的绘制与 Present；失败时把 HRESULT 记进 Impl::lastFailure
        [[nodiscard]] bool drawFrame(const GpuStageFrame &frame);

        /// 上一帧的失败是否意味着设备链已作废（设备移除/复位/挂起、目标需重建）
        [[nodiscard]] bool deviceNeedsRecreate() const;

        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };
} // namespace GyanisScribe::Platform::Windows
