/**
 * @file ColorSwatchGrid.h
 * @brief 取色对话框的色块网格：一行行可点可键盘选的色格
 * @author Gyanis
 * @date 2026-12-06
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QColor>
#include <QSize>
#include <QWidget>

#include <vector>

class QFocusEvent;
class QKeyEvent;
class QMouseEvent;
class QPaintEvent;

namespace GyanisScribe::Gui
{
    /**
     * @brief 色块网格
     * @details 自绘：每格是 CornerRole::ContentTiny 的小方块，悬停提亮、当前色加一圈主色、
     *          键盘焦点另加一圈正文色。Gui::Button 没有选中态，ToolButton 也没有，
     *          所以整块自己画，不往网格里塞按钮。
     *          八列固定：色板最多 16 格，两行摆得下，宽度也可预期。
     */
    class ColorSwatchGrid final : public QWidget
    {
        Q_OBJECT

    public:
        /// 每行几格
        static constexpr int kColumns = 8;

        /// 每格边长，逻辑像素
        static constexpr int kCellEdge = 24;

        /**
         * @brief 构造网格
         * @param parent Qt 父对象
         */
        explicit ColorSwatchGrid(QWidget *parent = nullptr);

        /**
         * @brief 换一份色块
         * @param colors 颜色列表；空表时网格不占高度
         */
        void setColors(const std::vector<QColor> &colors);

        /// 当前的色块清单
        [[nodiscard]] const std::vector<QColor> &colors() const noexcept;

        /**
         * @brief 标出哪一格是当前色
         * @param color 当前色；清单里没有同色时不标任何一格
         */
        void setCurrentColor(const QColor &color);

        /// 键盘焦点落在第几格；清单为空时返回 -1
        [[nodiscard]] int focusedIndex() const noexcept;

        /// 网格的首选尺寸：按行数与列数算
        [[nodiscard]] QSize sizeHint() const override;

    signals:
        /**
         * @brief 用户点了一格或按了回车
         * @param color 那一格的颜色
         */
        void colorActivated(const QColor &color);

    protected:
        /// 画所有色格与当前色、焦点两圈
        void paintEvent(QPaintEvent *event) override;

        /// 点哪一格就激活哪一格
        void mousePressEvent(QMouseEvent *event) override;

        /// 悬停时记下是哪一格，移开就清掉
        void mouseMoveEvent(QMouseEvent *event) override;

        /// 移出网格时清掉悬停格
        void leaveEvent(QEvent *event) override;

        /// 方向键挪焦点，回车与空格激活
        void keyPressEvent(QKeyEvent *event) override;

        /// 聚焦时重画焦点圈
        void focusInEvent(QFocusEvent *event) override;

        /// 失焦时重画焦点圈
        void focusOutEvent(QFocusEvent *event) override;

    private:
        /// 第 index 格的矩形；越界时返回空矩形
        [[nodiscard]] QRect cellRect(int index) const;

        /// 某个点压在第几格上；没压在任何一格上时返回 -1
        [[nodiscard]] int indexAt(const QPoint &pos) const;

        std::vector<QColor> m_colors;           ///< 色块清单，按显示顺序
        int                 m_focusIndex  = -1; ///< 键盘焦点落在哪一格
        int                 m_hoverIndex  = -1; ///< 光标压在哪一格
        int                 m_currentIndex = -1; ///< 与当前色同值的那一格
    };

} // namespace GyanisScribe::Gui
