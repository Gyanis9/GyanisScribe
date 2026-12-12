/**
 * @file Toast.h
 * @brief 轻量提示：右下角气泡，紧凑 3 秒、卡片 5 秒自动消失
 * @author Gyanis
 * @date 2026-10-10
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Theme/DesignTokens.h"

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QColor>
#include <QSize>

#include <optional>

class QLabel;

namespace GyanisScribe::Gui
{
    class ThemeManager;

    /// 提示的种类，决定语义色
    enum class ToastKind
    {
        Information, ///< 中性信息
        Success,     ///< 成功
        Danger,      ///< 出错
    };

    /// 紧凑提示停留时长，毫秒
    inline constexpr int kToastCompactVisibleMs = 3000;

    /// 卡片提示停留时长，毫秒
    inline constexpr int kToastCardVisibleMs = 5000;

    /// 气泡与屏幕边缘的间距，取 4/8/12/16/24/32 阶梯里的 16
    inline constexpr int kToastMargin = 16;

    /**
     * @brief 取某一类提示的语义色
     * @param kind 提示种类
     * @param palette 当前主题的色板
     * @return 对应的颜色
     */
    [[nodiscard]] QColor toastColorFor(ToastKind kind, const ThemePalette &palette);

    /**
     * @brief 算气泡的位置
     * @param screenAvailable 目标屏幕的可用区
     * @param toastSize 气泡自身尺寸
     * @return 左上角坐标，落在右下角且留出一个边距
     * @note 需求要求「不允许遮挡关键操作区域」：右下角是相对最不干扰的位置，
     *       而尺寸超过可用区时夹到屏幕内，而不是让气泡露出一半
     */
    [[nodiscard]] QPoint toastPositionFor(const QRect &screenAvailable, const QSize &toastSize);

    /**
     * @brief 算文字列的上边距，把首行基线压到图标下方
     * @param iconHeight 图标逻辑高度
     * @param ascent 文本字体的 ascent
     * @param emHeight 文本字体的 em 高，取 QFontInfo::pixelSize()，不是 QFontMetrics::height() 的行距
     * @param iconMargin 图标上方的留白
     * @return 文字列的上边距，使图标底边落在首行基线下方 0.125em
     */
    [[nodiscard]] int iconTextTopPad(int iconHeight, int ascent, int emHeight, int iconMargin) noexcept;

    /**
     * @brief 卡片型提示的内容
     * @details 三格都可空，空的那一格整块不画：title 空连右上角的关闭按钮一起不画（它挂在标题行里），
     *          lines 空则正文不占位，footer 空则脚注不出现。调用点不必自己拼空行或补占位串。
     */
    struct ToastCard
    {
        QString     title;  ///< 标题；空表示不画
        QStringList lines;  ///< 正文行，按顺序各占一行
        QString     footer; ///< 脚注；空表示不画
    };

    /**
     * @brief 托盘式气泡提示
     * @details 独立顶层窗口：不属于任何页面，截图、录屏、识别的反馈都用它。
     *          同一时刻只有一个在显示，新的提示直接顶掉旧的——排队会把三秒前的操作当成刚发生的。
     */
    class Toast : public QObject
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造提示器
         * @param icons 图标供给器，气泡左侧那枚图标由它取
         * @param theme 主题管理器，气泡的底色与语义色每次显示时从这里现取
         * @param parent Qt 父对象
         */
        Toast(class IconProvider &icons, const class ThemeManager &theme, QObject *parent = nullptr);

        /**
         * @brief 销毁提示器，并关掉还亮着的气泡
         * @details 气泡是没有父控件的顶层窗口，不随 QObject 的父子关系回收。
         */
        ~Toast() override;

        /**
         * @brief 显示一条提示
         * @param text 正文，用户看得懂的那句
         * @param kind 种类，决定语义色与图标
         * @param screenAvailable 显示在哪块屏幕的可用区，默认取主屏
         */
        void show(const QString &text, ToastKind kind = ToastKind::Information, const QRect &screenAvailable = {});

        /**
         * @brief 显示一张结构化卡片
         * @param card 标题、正文行与脚注
         * @param kind 种类，决定语义色与图标
         * @param screenAvailable 显示在哪块屏幕的可用区，默认取主屏
         */
        void showCard(const ToastCard &card, ToastKind kind = ToastKind::Information, const QRect &screenAvailable = {});

        /// 当前显示的气泡文本，空表示没在显示（用例据此判自动隐藏有没有生效）
        [[nodiscard]] QString currentText() const;

        /// 当前气泡图标的描边色，应等于该条提示的语义色
        [[nodiscard]] QColor currentIconTint() const;

        /// 当前气泡文字列的上边距，按标签真实字体算出
        [[nodiscard]] int currentIconTextPad() const;

        /// 当前气泡用的圆角角色（只给用例用）：固定为 Panel，胶囊形状已退役
        [[nodiscard]] Core::CornerRole cornerRoleForTesting() const noexcept;

        /// 这一条提示的自动消失时长（只给用例用）
        [[nodiscard]] int currentDurationForTesting() const noexcept;

        /// 模拟鼠标进入/离开气泡：走与真实悬停同一条暂停/恢复路径（只给用例用）
        void setHoverPausedForTesting(bool paused);

        /**
         * @brief 改自动隐藏的可见时长
         * @param milliseconds 从本次显示起算的毫秒数，小于 1 按 1 处理
         * @details 只给用例用：数秒的真实等待会让定时器用例拖慢整条 ctest；
         *          注入后每条提示都按这一档，不再区分紧凑与卡片。
         */
        void setVisibleDurationForTesting(int milliseconds);

    private:
        class Bubble;

        /**
         * @brief show 与 showCard 的共同实现
         * @param card 有值时走卡片布局；空走紧凑布局
         * @param text 紧凑布局的正文；card 有值时忽略
         * @param kind 提示种类
         * @param screenAvailable 目标屏幕可用区
         */
        void showInternal(const std::optional<ToastCard> &card, const QString &text, ToastKind kind, const QRect &screenAvailable);

        /// 悬停暂停/恢复隐藏计时；同一状态重复到来时直接忽略
        void setHoverPaused(bool paused);

        IconProvider       &m_icons;    ///< 图标出口，不拥有
        const ThemeManager &m_theme;    ///< 主题来源，不拥有
        Bubble             *m_bubble{}; ///< 当前气泡，同一时刻最多一个
        QTimer              m_hideTimer;                          ///< 自动隐藏，每次 show 重启；旧的期限推不掉新提示
        std::optional<int>  m_testDurationOverride;               ///< 用例注入的固定时长；空表示按类型取默认
        int                 m_currentDurationMs = kToastCompactVisibleMs; ///< 本次提示的时长
        int                 m_remainingMs       = kToastCompactVisibleMs; ///< 暂停时保留的剩余毫秒
        QElapsedTimer       m_visibleClock;                               ///< 本轮已经过的时间
        bool                m_hoverPaused = false;                        ///< 光标是否正停在气泡上
    };

} // namespace GyanisScribe::Gui
