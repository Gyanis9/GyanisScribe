/**
 * @file GpuStageWindow.h
 * @brief 承载单张 GPU stage 表面的原生顶层窗
 * @author Gyanis
 * @date 2026-11-22
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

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
     * @brief D3D11 + DXGI flip-discard + D2D 的顶层 stage 窗
     * @details 只负责建窗、建设备/交换链与显隐；不吃鼠标、不抢焦点、不设 owner。
     *          本层不画 stage：帧内容由后续任务经 D2D 提交进这条交换链。
     */
    class GpuStageWindow final
    {
    public:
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

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };
} // namespace GyanisScribe::Platform::Windows
