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
     * @brief 只认「像素 + 相对属主窗口左上角的物理矩形」的分层边框窗
     * @details 这一层不懂选框语义：调用方把算好的属主内物理矩形与预乘图交进来即可。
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
         * @brief 把一张预乘图贴到属主窗口内的指定位置
         * @param pixels 必须是 ARGB32_Premultiplied，且尺寸等于 @p ownerLocalPhysicalRect.size()
         * @param ownerLocalPhysicalRect 相对属主窗口左上角的物理像素矩形；本类内部加上属主窗口的
         *        屏幕原点后交给 UpdateLayeredWindow，窗口因此落在正确的全局位置上
         * @return 成功返回 true；格式/尺寸不合、取不到属主位置或系统拒绝返回 false
         */
        bool setContent(const QImage &pixels, const QRect &ownerLocalPhysicalRect);

        /**
         * @brief 只挪位置，但把同一张预乘表面随位置一起重新提交
         * @param ownerLocalPhysicalRect 相对属主窗口左上角的物理矩形，取其左上角
         * @return UpdateLayeredWindow 是否成功；内容尺寸变了会返回 false，由调用方重新 setContent
         * @details 不用 SetWindowPos：分层窗只挪 HWND 时，DWM/MPO 可能把旧表面多留几帧，
         *          表现为“边框在移动路径上拖影”。重新提交表面能保证位置与像素一起切换。
         */
        bool moveTo(const QRect &ownerLocalPhysicalRect);

        /**
         * @brief 不激活地显示，并把窗口提到前面
         * @return 真的显示出来才返回 true；窗口失效或 SetWindowPos 失败返回 false
         * @details 失败时把刚显示的窗口再收回去，调用方据返回值回退，不能留下
         *          「isVisible() 为真、屏幕上却没有」的状态。
         */
        bool show();

        /// 隐藏但保留窗口与内容
        void hide();

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };

} // namespace GyanisScribe::Platform::Windows
