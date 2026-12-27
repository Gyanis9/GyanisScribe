/**
 * @file Menu.h
 * @brief 自绘连续曲率面板、阴影、项内容与当前项高亮的菜单
 * @author Gyanis
 * @date 2026-11-08
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QMenu>

namespace GyanisScribe::Gui
{
    // 菜单的绘制与度量共用这一组常量：SquircleStyle 按它们给出尺寸，Menu 与代理样式按同一组值落笔
    inline constexpr int kMenuShadowMargin      = 12; ///< 面板四周留给柔和阴影的透明边，同时也是窗内面板的内缩量
    inline constexpr int kMenuPanelPadding      = 6;  ///< 面板内边距
    inline constexpr int kMenuItemHeight        = 32; ///< 普通菜单项的行高
    inline constexpr int kMenuSeparatorHeight   = 9;  ///< 分隔线占用的整行高度
    inline constexpr int kMenuLeftPadding       = 10; ///< 项内左侧留白（图标槽也从此处开始）
    inline constexpr int kMenuRightPadding      = 10; ///< 项内右侧留白
    inline constexpr int kMenuIconSize          = 16; ///< 图标与勾选槽的边长
    inline constexpr int kMenuIconTextGap       = 8;  ///< 图标槽到文字的间距
    inline constexpr int kMenuShortcutGap       = 24; ///< 文字到右对齐快捷键之间的最小间距
    inline constexpr int kMenuSubmenuSlot       = 20; ///< 子菜单项右侧预留给箭头的宽度
    inline constexpr int kMenuScrollerHeight    = 24; ///< 可滚动时的上下滚动提示区高度

    /**
     * @brief 当前主题下菜单面板四周的阴影像素
     * @return 高对比主题为 0（直接贴边画实线框），其余主题为 kMenuShadowMargin
     * @note 根菜单与子菜单的窗口几何都由 Qt 按请求点定位；带阴影的菜单要在显示时把窗口
     *       多出的那一圈阴影移出去，让面板而不是窗口外沿对齐弹出位置
     */
    int menuShadowMargin();

    /**
     * @brief 自绘连续曲率面板、阴影、项内容与当前项高亮的菜单
     * @details 面板、阴影、边框与当前项高亮都由本类画；菜单项的文字、图标、勾、快捷键、
     *          分隔线、滚动箭头与子菜单箭头由 SquircleStyle 画，二者共用同一套调色板与常量。
     *          键盘导航、滚动与动作触发的行为仍由 QMenu 完成。构造时打的 squircle 属性
     *          把样式表规则与代理样式的菜单拦截限定到本类，系统文本控件的标准右键菜单
     *          因此保留原生面板与高亮。
     */
    class Menu : public QMenu
    {
    public:
        /**
         * @brief 构造空菜单
         * @param parent Qt 父对象
         */
        explicit Menu(QWidget *parent = nullptr);

        /**
         * @brief 构造带标题的菜单
         * @param title 菜单标题
         * @param parent Qt 父对象
         */
        explicit Menu(const QString &title, QWidget *parent = nullptr);

    protected:
        /**
         * @brief 先铺透明底、阴影与面板，再让 QMenu 逐项绘制
         * @details 重写 QMenu::paintEvent()：清掉整窗底后画柔和阴影与连续曲率面板，
         *          项内容与高亮由 SquircleStyle 经基类的 drawControl 画出，滚动提示同样走基类
         * @param event 绘制事件
         */
        void paintEvent(QPaintEvent *event) override;

        /**
         * @brief 显示时把窗口外沿让出一圈阴影，使面板对齐 Qt 算好的弹出位置
         * @details 重写 QMenu::showEvent()：Qt 的弹出与子菜单定位都按窗口矩形计算，
         *          本类把面板画在窗口内缩 menuShadowMargin() 的位置；显示前把窗口左上角
         *          反向移出这一圈，面板的外沿才落在请求点和父项上
         * @param event 显示事件
         */
        void showEvent(QShowEvent *event) override;
    };
} // namespace GyanisScribe::Gui
