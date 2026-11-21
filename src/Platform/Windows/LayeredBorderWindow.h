/**
 * @file LayeredBorderWindow.h
 * @brief 把一张预乘 ARGB 图直接合成到屏幕上的无输入分层窗口
 * @author Gyanis
 * @date 2026-11-21
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QImage>
#include <QRect>

#include <memory>

namespace GyanisScribe::Platform::Windows
{
    /**
     * @brief 只认「像素 + 物理矩形」的分层边框窗
     * @details 这一层不懂选框语义：调用方把算好的物理矩形与预乘图交进来即可。
     *          窗口不吃鼠标、不抢焦点、不占任务栏，位置与尺寸都由 UpdateLayeredWindow 决定。
     */
    class LayeredBorderWindow final
    {
    public:
        /**
         * @brief 以 ownerWindow 为属主建一扇隐藏的分层窗
         * @param ownerWindow 属主窗口的原生句柄（Qt 的 winId()），本类不持有它
         */
        explicit LayeredBorderWindow(quintptr ownerWindow);

        /// 析构：先隐藏再销毁窗口；属主窗口的生命周期始终由调用方负责
        ~LayeredBorderWindow();

        LayeredBorderWindow(const LayeredBorderWindow &)            = delete;
        LayeredBorderWindow &operator=(const LayeredBorderWindow &) = delete;

        /// 窗口是否真的建起来了：建失败（类没注册上、系统拒绝）时为 false
        [[nodiscard]] bool isValid() const noexcept;

        /// 原生句柄，仅供用例核对窗口样式与位置
        [[nodiscard]] quintptr handleForTesting() const noexcept;

        /// 本类自己记的显隐状态：show()/hide() 之后才变
        [[nodiscard]] bool isVisible() const noexcept;

        /**
         * @brief 把一张预乘图贴到指定物理矩形上
         * @param pixels 必须是 ARGB32_Premultiplied，且尺寸等于 @p physicalRect.size()
         * @param physicalRect 物理像素坐标，同时决定窗口的位置与大小
         * @return 成功返回 true；格式/尺寸不合或系统拒绝返回 false
         */
        bool setContent(const QImage &pixels, const QRect &physicalRect);

        /**
         * @brief 只挪位置不动内容
         * @param physicalRect 新的物理矩形，取其左上角
         * @return SetWindowPos 是否成功
         */
        bool moveTo(const QRect &physicalRect);

        /// 不激活地显示：不改 z 序之外的状态，也不从属主手里抢焦点
        void show();

        /// 隐藏但保留窗口与内容
        void hide();

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };

} // namespace GyanisScribe::Platform::Windows
