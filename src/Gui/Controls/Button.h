/**
 * @file Button.h
 * @brief 自绘连续曲率底与状态的按钮与工具按钮
 * @author Gyanis
 * @date 2026-11-08
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QColor>
#include <QPushButton>
#include <QToolButton>

namespace GyanisScribe::Gui
{
    /**
     * @brief 自绘连续曲率底与状态的按钮
     * @details 填充与描边由 ControlPalette 按状态映射；QSS 只留透明边框与内边距占位，
     *          普通按钮的文字色仍由样式表给出。色板按钮是例外：标签由本类直接按底色
     *          反差落笔，样式表的 color 规则盖不住它。构造时打的 squircle 属性把样式表
     *          规则限定到本类，系统对话框里的原生 QPushButton 因此保留原生外观。
     */
    class Button : public QPushButton
    {
    public:
        /**
         * @brief 构造无文字的按钮
         * @param parent Qt 父对象
         */
        explicit Button(QWidget *parent = nullptr);

        /**
         * @brief 构造带文字的按钮
         * @param text 按钮文字
         * @param parent Qt 父对象
         */
        explicit Button(const QString &text, QWidget *parent = nullptr);

        /**
         * @brief 让按钮以指定颜色作底，供色板一类「按钮本身就是色块」的用法
         * @param color 底色；传无效色回到主题给出的填充
         * @details 底色有效时整块按钮铺这支颜色、描边取主题的强描边色，标签由本类
         *          直接按底色与 WCAG 对比度取近黑或白色落笔，样式表的 color 规则改不了它；
         *          聚焦时描边改用主题给出的焦点边（高对比度档是一圈主色），底色不变；
         *          禁用时底色回到主题填充，标签改用主题的次要文字色。
         * @note 色板按钮只画文字标签，不画图标。
         */
        void setSwatchColor(const QColor &color);

        /**
         * @brief 浅色与深色档也给按钮补一圈静息描边
         * @param visible 是否画这圈边
         * @details 浅深档的普通按钮默认不描边（与工具按钮、列表一致），静息只靠 controlFill 与
         *          卡片底的微明度差分辨；铺在 surface 上的对话框里这一档差被抹到 1.09:1，
         *          按钮就只剩一串文字。开关语义与 ListWidget::setOutlineVisible、
         *          SurfaceWidget::setOutlineVisible 相同：高对比度档本来就是 2px 纯黑边，
         *          聚焦时仍由焦点边接管，这条不会盖掉可达性提示。
         */
        void setOutlineVisible(bool visible);

        /**
         * @brief 是否画静息描边
         * @return 为真时浅色与深色档输出一圈 borderStrong 边
         */
        [[nodiscard]] bool outlineVisible() const noexcept;

        /**
         * @brief 让按钮走危险档
         * @param destructive 为真时整块底铺主题的 danger 色
         * @details 删除、清空、放弃这类动作在确认框里必须与相邻按钮分得开。buttonColors 只有
         *          主色与描边两个杠杆，主色又是「推荐你点这个」的意思，拿它标危险动作等于说反话；
         *          这里改由 ControlPalette::dangerButtonColors 给出 danger 底与对它的反差标签色。
         * @note 色板按钮优先：setSwatchColor 有效时这条不生效。
         */
        void setDestructive(bool destructive);

        /**
         * @brief 是否走危险档
         * @return 为真时整块底铺 danger 色
         */
        [[nodiscard]] bool destructive() const noexcept;

    private:
        QColor m_swatchColor;            ///< 色板底色；无效色表示按主题填充
        bool   m_outlineVisible = false; ///< 浅色与深色档是否也描一圈 borderStrong
        bool   m_destructive     = false; ///< 是否铺 danger 色

    protected:
        /**
         * @brief 先画连续曲率底，再只画标签
         * @details 重写 QPushButton::paintEvent()：不调基类。普通按钮只让样式引擎画
         *          CE_PushButtonLabel；没有样式表时原生风格会整块补一层不透明底，把自绘
         *          填充盖掉。色板按钮的标签改由本类直接落笔：QStyleSheetStyle 只按样式表
         *          规则取文字色，option.palette 里塞的反差色到不了画笔上。
         * @param event 绘制事件
         */
        void paintEvent(QPaintEvent *event) override;
    };

    /**
     * @brief 自绘连续曲率底与状态的工具按钮
     * @details 未选中且无状态时填充透明，给标注工具栏这类密集排布保留可视留白。
     *          构造时打的 squircle 属性把样式表规则限定到本类，原生对话窗里的 QToolButton
     *          因此保留原生外观。
     */
    class ToolButton : public QToolButton
    {
    public:
        /**
         * @brief 构造工具按钮
         * @param parent Qt 父对象
         */
        explicit ToolButton(QWidget *parent = nullptr);

    protected:
        /**
         * @brief 先画连续曲率底，再画标签与菜单指示器
         * @details 重写 QToolButton::paintEvent()：不调基类，填充与描边由 toolButtonColors 按选中、悬停、
         *          按下与焦点状态给出，标签只让样式引擎画 CE_ToolButtonLabel；带菜单时再把面板、焦点边、
         *          文字与图标关掉，借 CC_ToolButton 补右下角的指示箭头——指示器由样式引擎按 ::menu-indicator
         *          规则决定画不画，样式表里的 image: none 才管得住它
         * @param event 绘制事件
         */
        void paintEvent(QPaintEvent *event) override;
    };
} // namespace GyanisScribe::Gui
