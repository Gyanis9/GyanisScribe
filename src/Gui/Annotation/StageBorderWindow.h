/**
 * @file StageBorderWindow.h
 * @brief 选框边框的原生分层窗呈现层
 * @author Gyanis
 * @date 2026-11-21
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QRect>

#include <memory>

namespace GyanisScribe::Gui
{
    /**
     * @brief 把全局逻辑选框换算成原生分层窗的物理矩形
     * @param globalSelection 全局逻辑坐标的选框
     * @param screenRectLogical 捕获屏的全局逻辑矩形
     * @param dpr 设备像素比
     * @param outset 边框与抓点向选框外伸出的逻辑像素数
     * @return 相对捕获屏左上角、按 @p dpr 四舍五入后的物理像素矩形
     */
    [[nodiscard]] QRect stageBorderPhysicalRect(
            const QRect &globalSelection, const QRect &screenRectLogical,
            qreal dpr, int outset);

    /**
     * @brief 让选框边框与抓点直接上屏，不跟随任何 Qt 控件的重绘
     * @details 平台层只收「预乘图 + 相对属主窗口左上角的物理矩形」；换算、渲染与「只挪位置」的判断都在这里。
     *          属主窗口贴在捕获屏左上角时，screen-local 与 owner-local 坐标重合。
     *          非 Windows 上退化成只记选框的哑对象；Windows 上创建或运行时上屏失败后同样不可用，
     *          调用方据 isAvailable()/setSelection()/show() 的返回值回退到子控件覆盖层。
     */
    class StageBorderWindow final
    {
    public:
        /**
         * @brief 以 ownerWindow 为属主建一扇不抢焦点的分层窗
         * @param ownerWindow 属主窗口的原生句柄（Qt 的 winId()），本类不持有
         */
        explicit StageBorderWindow(quintptr ownerWindow);

        /**
         * @brief 析构：连同 pimpl 里的原生分层窗一起释放
         * @details 只在这里声明、定义写成 `= default` 放在实现文件里：Impl 的定义不出现在头文件，
         *          析构必须看得见完整类型才能释放 unique_ptr，写出内联会让不完整类型在这里报错。
         */
        ~StageBorderWindow();

        StageBorderWindow(const StageBorderWindow &)            = delete;
        StageBorderWindow &operator=(const StageBorderWindow &) = delete;

        /// 原生窗口此刻是否可用；非 Windows、创建失败或运行时上屏失败后恒为 false（失败后本轮不再重试）
        [[nodiscard]] bool isAvailable() const noexcept;

        /// show()/hide() 之后的状态；只有真的显示成功才为 true
        [[nodiscard]] bool isVisible() const noexcept;

        /// 原生句柄，仅供用例核对
        [[nodiscard]] quintptr handleForTesting() const noexcept;

        /// 最近一次 setSelection() 交进来的全局逻辑选框
        [[nodiscard]] QRect selectionForTesting() const;

        /**
         * @brief 记下捕获屏与设备像素比，后续 setSelection() 按它换算
         * @param screenRectLogical 捕获屏的全局逻辑矩形
         * @param dpr 设备像素比
         */
        void configure(const QRect &screenRectLogical, qreal dpr);

        /**
         * @brief 更新选框：尺寸与抓点可见性都没变时只挪窗口，变了才重画像素
         * @param globalSelection 全局逻辑坐标的选框；空则隐藏边框窗
         * @param gripsVisible 是否在选框的八个点画抓点
         * @return 原生窗已按新选框上屏返回 true；空选框隐藏后仍返回 true
         * @details 原生窗不可用或 moveTo/setContent 失败返回 false；失败会把原生窗标成
         *          本轮不可用并收起来，调用方据此回退到子控件覆盖层。失败后不再重试。
         */
        bool setSelection(const QRect &globalSelection, bool gripsVisible);

        /**
         * @brief 显示边框窗（不激活、不抢焦点）
         * @return 真的显示成功返回 true；原生窗不可用或平台显示失败返回 false
         * @details 显示失败会把原生窗标成本轮不可用并收起来，调用方据此回退。
         */
        bool show();

        /// 隐藏边框窗，保留窗口与内容
        void hide();

    private:
        struct Impl;               ///< 原生窗口状态与最近一次上屏参数，定义只在实现文件里
        std::unique_ptr<Impl> m_impl; ///< 永远非空；跨平台差异全收在 Impl 里，本类接口不含 #ifdef
    };

} // namespace GyanisScribe::Gui
