#include "Gui/Color/ColorField.h"

#include "Base/Text.h"
#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/DesignTokens.h"

#include <QEnterEvent>
#include <QEvent>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>

#include <algorithm>
#include <cmath>

namespace
{
    /// 色域整块的宽度，逻辑像素
    constexpr int kFieldWidth = 232;

    /// 色域整块的高度，逻辑像素
    constexpr int kFieldHeight = 160;

    /// 右侧色相条的宽度，逻辑像素
    constexpr int kHueBarWidth = 16;

    /// 方块与色相条之间的空隙，逻辑像素
    constexpr int kHueGap = 8;

    /// 方块上那个手柄的半径，逻辑像素
    constexpr qreal kHandleRadius = 6.0;

    /// 手柄描边宽度：白圈压在任意底色上都要看得见
    constexpr qreal kHandlePenWidth = 2.0;

    /// 色相条手柄的高度，逻辑像素
    constexpr qreal kHueMarkerHeight = 4.0;
} // namespace

namespace GyanisScribe::Gui
{
    ColorField::ColorField(QWidget *parent) : QWidget(parent)
    {
        setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
        setAccessibleName(Base::uiText("颜色取值区"));
        // 方向键改哪一格要写出来：读屏用户看不见方块，只能靠这句话知道怎么调
        setAccessibleDescription(Base::uiText("左右方向键改饱和度，上下方向键改明度"));
    }

    QColor ColorField::color() const
    {
        return QColor::fromHsv(m_hue, m_saturation, m_value);
    }

    int ColorField::hue() const noexcept
    {
        return m_hue;
    }

    void ColorField::setColor(const QColor &color)
    {
        if (!color.isValid())
        {
            return;
        }
        // 无彩色没有色相：留着上一次那个，色条才不会在拖到白或黑时跳回红
        if (const int hue = color.hue(); hue >= 0)
        {
            m_hue = hue;
        }
        m_saturation = color.saturation();
        m_value      = color.value();
        update();
    }

    QSize ColorField::sizeHint() const
    {
        return {kFieldWidth, kFieldHeight};
    }

    QRect ColorField::squareRect() const
    {
        return {0, 0, std::max(1, width() - kHueBarWidth - kHueGap), height()};
    }

    QRect ColorField::hueRect() const
    {
        return {width() - kHueBarWidth, 0, kHueBarWidth, height()};
    }

    void ColorField::paintEvent(QPaintEvent *)
    {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing, true);
        const auto &palette = activePalette();
        // 焦点边压过静息边：FocusRing 不认识自绘控件，高对比度档也走同一条
        const bool focused = hasFocus();
        const QPen borderPen{focused ? palette.accent : palette.borderStrong, static_cast<qreal>(focused ? 2 : themeBorderWidth(activeThemeKind()))};

        const QRectF square{squareRect()};
        const auto   squareShape = Core::cornerShapeFor(Core::CornerRole::ContentTiny, square.size());
        // 方块 = 左白右色相，再纵向压一层黑：两层渐变叠出来就是饱和度×明度
        QLinearGradient saturation{square.topLeft(), square.topRight()};
        saturation.setColorAt(0.0, QColor{255, 255, 255});
        saturation.setColorAt(1.0, QColor::fromHsv(m_hue, 255, 255));
        QLinearGradient value{square.topLeft(), square.bottomLeft()};
        value.setColorAt(0.0, QColor{0, 0, 0, 0});
        value.setColorAt(1.0, QColor{0, 0, 0, 255});
        painter.save();
        painter.setClipPath(Core::continuousCornerPath(square, squareShape));
        painter.fillRect(square, saturation);
        painter.fillRect(square, value);
        painter.restore();
        Core::paintContinuousCorner(painter, square, squareShape, Qt::NoBrush, borderPen);

        const QRectF hueBar{hueRect()};
        const auto   hueShape = Core::cornerShapeFor(Core::CornerRole::ContentTiny, hueBar.size());
        QLinearGradient hueGradient{hueBar.topLeft(), hueBar.bottomLeft()};
        hueGradient.setColorAt(0.0, QColor::fromHsv(0, 255, 255));
        hueGradient.setColorAt(1.0 / 6.0, QColor::fromHsv(60, 255, 255));
        hueGradient.setColorAt(2.0 / 6.0, QColor::fromHsv(120, 255, 255));
        hueGradient.setColorAt(3.0 / 6.0, QColor::fromHsv(180, 255, 255));
        hueGradient.setColorAt(4.0 / 6.0, QColor::fromHsv(240, 255, 255));
        hueGradient.setColorAt(5.0 / 6.0, QColor::fromHsv(300, 255, 255));
        hueGradient.setColorAt(1.0, QColor::fromHsv(0, 255, 255));
        painter.save();
        painter.setClipPath(Core::continuousCornerPath(hueBar, hueShape));
        painter.fillRect(hueBar, hueGradient);
        painter.restore();
        Core::paintContinuousCorner(painter, hueBar, hueShape, Qt::NoBrush, borderPen);

        // 方块上的手柄：内白圈外套一圈半透明黑，压在任何底色上都立得住
        const QPointF handleSquare{square.left() + static_cast<qreal>(m_saturation) / 255.0 * square.width(),
                                   square.top() + (1.0 - static_cast<qreal>(m_value) / 255.0) * square.height()};
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen{QColor{0, 0, 0, 90}, kHandlePenWidth});
        painter.drawEllipse(handleSquare, kHandleRadius + 1.0, kHandleRadius + 1.0);
        painter.setPen(QPen{QColor{255, 255, 255}, kHandlePenWidth});
        painter.drawEllipse(handleSquare, kHandleRadius, kHandleRadius);

        // 色相条上的手柄：色条只有 16px 宽，圆点会糊成一块，改用一道横跨的白带
        const qreal  hueY = hueBar.top() + static_cast<qreal>(m_hue) / 359.0 * hueBar.height();
        const QRectF hueMarker{hueBar.left() - 2.0, hueY - kHueMarkerHeight / 2.0, hueBar.width() + 4.0, kHueMarkerHeight};
        painter.setPen(QPen{QColor{0, 0, 0, 120}, 1.0});
        painter.setBrush(QColor{255, 255, 255});
        painter.drawRect(hueMarker);
    }

    ColorField::Zone ColorField::zoneAt(const QPoint &pos) const
    {
        if (hueRect().contains(pos))
        {
            return Zone::Hue;
        }
        if (squareRect().contains(pos))
        {
            return Zone::Square;
        }
        return Zone::None;
    }

    void ColorField::applyPointer(const QPoint &pos, const Zone zone)
    {
        if (zone == Zone::Square)
        {
            const QRect square     = squareRect();
            const qreal horizontal = std::clamp(static_cast<qreal>(pos.x() - square.left()) / std::max(1, square.width()), 0.0, 1.0);
            const qreal vertical   = std::clamp(static_cast<qreal>(pos.y() - square.top()) / std::max(1, square.height()), 0.0, 1.0);
            m_saturation           = static_cast<int>(std::lround(horizontal * 255.0));
            m_value                = static_cast<int>(std::lround((1.0 - vertical) * 255.0));
        } else if (zone == Zone::Hue)
        {
            const QRect bar      = hueRect();
            const qreal vertical = std::clamp(static_cast<qreal>(pos.y() - bar.top()) / std::max(1, bar.height()), 0.0, 1.0);
            m_hue                = static_cast<int>(std::lround(vertical * 359.0));
        } else
        {
            return;
        }
        update();
        emit colorChanged(color());
    }

    void ColorField::mousePressEvent(QMouseEvent *event)
    {
        if (event->button() != Qt::LeftButton)
        {
            QWidget::mousePressEvent(event);
            return;
        }
        m_drag = zoneAt(event->position().toPoint());
        if (m_drag != Zone::None)
        {
            applyPointer(event->position().toPoint(), m_drag);
        }
    }

    void ColorField::mouseMoveEvent(QMouseEvent *event)
    {
        if (m_drag == Zone::None)
        {
            QWidget::mouseMoveEvent(event);
            return;
        }
        applyPointer(event->position().toPoint(), m_drag);
    }

    void ColorField::mouseReleaseEvent(QMouseEvent *event)
    {
        if (event->button() == Qt::LeftButton)
        {
            m_drag = Zone::None;
        }
        QWidget::mouseReleaseEvent(event);
    }

    void ColorField::keyPressEvent(QKeyEvent *event)
    {
        // 按住 Shift 走大步：一格一格挪过整片饱和度太慢
        const int step = event->modifiers().testFlag(Qt::ShiftModifier) ? 16 : 1;
        switch (event->key())
        {
        case Qt::Key_Left:
            m_saturation = std::max(0, m_saturation - step);
            break;
        case Qt::Key_Right:
            m_saturation = std::min(255, m_saturation + step);
            break;
        case Qt::Key_Up:
            m_value = std::min(255, m_value + step);
            break;
        case Qt::Key_Down:
            m_value = std::max(0, m_value - step);
            break;
        default:
            QWidget::keyPressEvent(event);
            return;
        }
        update();
        emit colorChanged(color());
    }

    void ColorField::enterEvent(QEnterEvent *event)
    {
        setCursor(Qt::CrossCursor);
        QWidget::enterEvent(event);
    }

    void ColorField::leaveEvent(QEvent *event)
    {
        unsetCursor();
        QWidget::leaveEvent(event);
    }

    void ColorField::focusInEvent(QFocusEvent *event)
    {
        QWidget::focusInEvent(event);
        update();
    }

    void ColorField::focusOutEvent(QFocusEvent *event)
    {
        QWidget::focusOutEvent(event);
        update();
    }
} // namespace GyanisScribe::Gui
