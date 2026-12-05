/**
 * @file ColorField.h
 * @brief 取色对话框的色域：饱和度×明度方块 + 右侧竖直色相条
 * @author Gyanis
 * @date 2026-12-06
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QColor>
#include <QSize>
#include <QWidget>

class QEnterEvent;
class QFocusEvent;
class QKeyEvent;
class QMouseEvent;
class QPaintEvent;

namespace GyanisScribe::Gui
{
    /**
     * @brief 色域方块与色相条
     * @details 几何按 Qt 的老规矩：横向是饱和度（左 0、右 255），纵向是明度（上 255、下 0），
     *          右侧一条竖直色相条（上 0、下 359）。整块自绘：焦点环由别的类装，
     *          FocusRing 认不出这个自绘件，所以焦点边自己画。
     *          色相另存一格：QColor 对纯白纯黑这类无彩色返回色相 -1，
     *          直接回读会让色条在拖到端点时跳回红色。
     */
    class ColorField final : public QWidget
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造色域
         * @param parent Qt 父对象
         */
        explicit ColorField(QWidget *parent = nullptr);

        /**
         * @brief 当前颜色
         * @return 按存的色相、饱和度与明度现算的颜色
         */
        [[nodiscard]] QColor color() const;

        /**
         * @brief 当前色相
         * @return 0..359，不受当前颜色是否无彩色影响
         */
        [[nodiscard]] int hue() const noexcept;

        /**
         * @brief 换一个颜色
         * @param color 新颜色；无效色忽略
         * @details 不发 colorChanged：这是外面推进来的同步，发回去会绕成环。
         */
        void setColor(const QColor &color);

        /// 色域的首选尺寸：方块按宽度铺满，色相条固定占右边一条
        [[nodiscard]] QSize sizeHint() const override;

    signals:
        /**
         * @brief 用户用鼠标或键盘改了颜色
         * @param color 改完的颜色
         */
        void colorChanged(const QColor &color);

    protected:
        /// 画方块、色条与两个手柄
        void paintEvent(QPaintEvent *event) override;

        /// 按落在方块还是色条决定这一拖改哪一格
        void mousePressEvent(QMouseEvent *event) override;

        /// 拖拽中跟着指针改
        void mouseMoveEvent(QMouseEvent *event) override;

        /// 松开手，结束这一拖
        void mouseReleaseEvent(QMouseEvent *event) override;

        /// 方向键：左右改饱和度、上下改明度
        void keyPressEvent(QKeyEvent *event) override;

        /// 进入时换成十字光标
        void enterEvent(QEnterEvent *event) override;

        /// 离开时还原光标
        void leaveEvent(QEvent *event) override;

        /// 聚焦时重画描边
        void focusInEvent(QFocusEvent *event) override;

        /// 失焦时重画描边
        void focusOutEvent(QFocusEvent *event) override;

    private:
        /// 指针落在方块、色条还是外面
        enum class Zone
        {
            None,
            Square,
            Hue,
        };

        /// 方形色域那一片（不含色条）
        [[nodiscard]] QRect squareRect() const;

        /// 右侧那条色相条
        [[nodiscard]] QRect hueRect() const;

        /// 指针坐标落在哪一区
        [[nodiscard]] Zone zoneAt(const QPoint &pos) const;

        /// 把指针坐标换算成方块或色条的取值
        void applyPointer(const QPoint &pos, Zone zone);

        int  m_hue        = 0;          ///< 色相 0..359
        int  m_saturation = 255;        ///< 饱和度 0..255
        int  m_value      = 255;        ///< 明度 0..255
        Zone m_drag       = Zone::None; ///< 正在拖的那一区；None 表示没按着
    };

} // namespace GyanisScribe::Gui
