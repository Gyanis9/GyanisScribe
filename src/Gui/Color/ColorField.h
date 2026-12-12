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

        /**
         * @brief 色域的首选尺寸：方块按宽度铺满，色相条固定占右边一条
         * @details 重写 QWidget::sizeHint()：宽度撑到常量 232，色相条占右边固定的一条，
         *          方块吃掉剩下的宽度——高度不随内容变，免得窗口拉伸时方块被压成扁条。
         * @return 宽 232、高 160 的建议尺寸，与绘制时的取景框同一组常量
         */
        [[nodiscard]] QSize sizeHint() const override;

    signals:
        /**
         * @brief 用户用鼠标或键盘改了颜色
         * @param color 改完的颜色
         */
        void colorChanged(const QColor &color);

    protected:
        /**
         * @brief 画方块、色条与两个手柄
         * @param event 绘制事件，本实现不使用其载荷
         * @details 重写 QWidget::paintEvent()：整块现画，不铺背景图也不缓存——颜色一变就得整块重画，
         *          缓存反而多一条失效路径。聚焦描边也画在这一处。
         */
        void paintEvent(QPaintEvent *event) override;

        /**
         * @brief 按落在方块还是色条决定这一拖改哪一格
         * @param event 鼠标事件
         * @details 重写 QWidget::mousePressEvent()：只有左键才开始拖，其余键交回基类。
         *          落在方块或色条上才认这一拖，落在两者之间什么都不改——那里本来就没有可拖的东西。
         */
        void mousePressEvent(QMouseEvent *event) override;

        /**
         * @brief 拖拽中跟着指针改
         * @param event 鼠标事件
         * @details 重写 QWidget::mouseMoveEvent()：没在拖的时候原样交回基类；在拖就继续按当前这一格改，
         *          指针移出方块边界也照改并夹到边界值——出界松手时颜色不该停在中途。
         */
        void mouseMoveEvent(QMouseEvent *event) override;

        /**
         * @brief 松开手，结束这一拖
         * @param event 鼠标事件
         * @details 重写 QWidget::mouseReleaseEvent()：左键把拖拽档清回无，之后的移动不再改颜色；
         *          选色在这一拖的每一步已经发生过，这里不再补发一次 colorChanged。
         */
        void mouseReleaseEvent(QMouseEvent *event) override;

        /**
         * @brief 方向键：左右改饱和度、上下改明度
         * @param event 键盘事件
         * @details 重写 QWidget::keyPressEvent()：按住 Shift 每步 16、否则每步 1，粗调细调共用一套键位。
         *          改完发 colorChanged 并重画；其余按键交回基类，给窗口级快捷键留路。
         */
        void keyPressEvent(QKeyEvent *event) override;

        /**
         * @brief 进入时换成十字光标
         * @param event 进入事件，本实现不使用其载荷
         * @details 重写 QWidget::enterEvent()：只换光标形状，十字暗示这里能按像素挑位置；不改变绘制也不发信号。
         */
        void enterEvent(QEnterEvent *event) override;

        /**
         * @brief 离开时还原光标
         * @param event 离开事件，本实现不使用其载荷
         * @details 重写 QWidget::leaveEvent()：把光标交回默认，免得挪到别的控件上还是十字。
         */
        void leaveEvent(QEvent *event) override;

        /**
         * @brief 聚焦时重画描边
         * @param event 焦点事件，本实现不使用其载荷
         * @details 重写 QWidget::focusInEvent()：只重画，让描边亮起来表明键盘也能改这里的值；
         *          键位处理仍在 keyPressEvent，这里不做转交。
         */
        void focusInEvent(QFocusEvent *event) override;

        /**
         * @brief 失焦时重画描边
         * @param event 焦点事件，本实现不使用其载荷
         * @details 重写 QWidget::focusOutEvent()：把描边收回常态，与聚焦时的重画对称。
         */
        void focusOutEvent(QFocusEvent *event) override;

    private:
        /// 指针落在方块、色条还是外面
        enum class Zone
        {
            None,   ///< 没落在可拖的两片里，这一拖不改颜色
            Square, ///< 方块：同时改饱和度与明度
            Hue,    ///< 色条：只改色相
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
