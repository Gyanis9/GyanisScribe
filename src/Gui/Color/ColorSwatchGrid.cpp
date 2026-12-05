#include "Gui/Color/ColorSwatchGrid.h"

#include "Base/Text.h"
#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/DesignTokens.h"

#include <QEvent>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>

#include <algorithm>

namespace
{
    /// 格与格之间的空隙，逻辑像素：与行距同一档
    constexpr int kCellGap = 8;

    /// 当前色与焦点那两圈描边的宽度
    constexpr qreal kRingWidth = 2.0;
} // namespace

namespace GyanisScribe::Gui
{
    ColorSwatchGrid::ColorSwatchGrid(QWidget *parent) : QWidget(parent)
    {
        setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
        setAccessibleName(Base::uiText("色块"));
        setAccessibleDescription(Base::uiText("方向键选一格，回车套用"));
    }

    void ColorSwatchGrid::setColors(const std::vector<QColor> &colors)
    {
        m_colors       = colors;
        m_hoverIndex   = -1;
        m_currentIndex = -1;
        // 焦点夹回清单内：从 16 格切到空清单后还指着第 12 格，回车会去激活一个不存在的色
        m_focusIndex = m_colors.empty() ? -1 : std::clamp(m_focusIndex < 0 ? 0 : m_focusIndex, 0, static_cast<int>(m_colors.size()) - 1);
        updateGeometry();
        update();
    }

    const std::vector<QColor> &ColorSwatchGrid::colors() const noexcept
    {
        return m_colors;
    }

    void ColorSwatchGrid::setCurrentColor(const QColor &color)
    {
        m_currentIndex = -1;
        for (std::size_t index = 0; index < m_colors.size(); ++index)
        {
            // 比 rgba 整值：色板上同一格可能被调过明度，近似到 RGB 就成了两格同时标
            if (m_colors[index] == color)
            {
                m_currentIndex = static_cast<int>(index);
                break;
            }
        }
        update();
    }

    int ColorSwatchGrid::focusedIndex() const noexcept
    {
        return m_focusIndex;
    }

    QSize ColorSwatchGrid::sizeHint() const
    {
        if (m_colors.empty())
        {
            return {0, 0};
        }
        const int rows = (static_cast<int>(m_colors.size()) + kColumns - 1) / kColumns;
        return {kColumns * kCellEdge + (kColumns - 1) * kCellGap, rows * kCellEdge + (rows - 1) * kCellGap};
    }

    QRect ColorSwatchGrid::cellRect(const int index) const
    {
        if (index < 0 || index >= static_cast<int>(m_colors.size()))
        {
            return {};
        }
        const int row = index / kColumns;
        const int col = index % kColumns;
        return {col * (kCellEdge + kCellGap), row * (kCellEdge + kCellGap), kCellEdge, kCellEdge};
    }

    int ColorSwatchGrid::indexAt(const QPoint &pos) const
    {
        for (std::size_t index = 0; index < m_colors.size(); ++index)
        {
            if (cellRect(static_cast<int>(index)).contains(pos))
            {
                return static_cast<int>(index);
            }
        }
        return -1;
    }

    void ColorSwatchGrid::paintEvent(QPaintEvent *)
    {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing, true);
        const auto &palette = activePalette();
        for (std::size_t index = 0; index < m_colors.size(); ++index)
        {
            const int  slot = static_cast<int>(index);
            // 内缩 1px：描边按半笔宽内缩，不内缩时 2px 的那一圈会压到隔壁格的空当里
            const auto box   = QRectF{cellRect(slot)}.adjusted(1.0, 1.0, -1.0, -1.0);
            const auto shape = Core::cornerShapeFor(Core::CornerRole::ContentTiny, box.size());
            // 悬停提亮靠描边，不靠改填色：色块本身就是颜色，改了就报错色
            const bool hovered  = m_hoverIndex == slot;
            const bool current  = m_currentIndex == slot;
            const bool focused  = hasFocus() && m_focusIndex == slot;
            QPen       pen{hovered ? palette.accent : palette.borderStrong, 1.0};
            if (current)
            {
                pen = QPen{palette.accent, kRingWidth};
            }
            if (focused)
            {
                // 焦点圈画在外圈，套住当前色那一圈：两个都亮时能分得出「选中」与「键盘在哪」
                pen = QPen{palette.text, kRingWidth};
            }
            Core::paintContinuousCorner(painter, box, shape, m_colors[index], pen);
        }
    }

    void ColorSwatchGrid::mousePressEvent(QMouseEvent *event)
    {
        if (event->button() != Qt::LeftButton)
        {
            QWidget::mousePressEvent(event);
            return;
        }
        const int index = indexAt(event->position().toPoint());
        if (index < 0)
        {
            return;
        }
        m_focusIndex = index;
        update();
        emit colorActivated(m_colors[index]);
    }

    void ColorSwatchGrid::mouseMoveEvent(QMouseEvent *event)
    {
        const int index = indexAt(event->position().toPoint());
        if (index != m_hoverIndex)
        {
            m_hoverIndex = index;
            update();
        }
        QWidget::mouseMoveEvent(event);
    }

    void ColorSwatchGrid::leaveEvent(QEvent *event)
    {
        if (m_hoverIndex != -1)
        {
            m_hoverIndex = -1;
            update();
        }
        QWidget::leaveEvent(event);
    }

    void ColorSwatchGrid::keyPressEvent(QKeyEvent *event)
    {
        if (m_colors.empty())
        {
            QWidget::keyPressEvent(event);
            return;
        }
        if (m_focusIndex < 0)
        {
            m_focusIndex = 0;
        }
        int next = m_focusIndex;
        switch (event->key())
        {
        case Qt::Key_Left:
            next = m_focusIndex % kColumns == 0 ? m_focusIndex : m_focusIndex - 1;
            break;
        case Qt::Key_Right:
            next = m_focusIndex % kColumns == kColumns - 1 ? m_focusIndex : m_focusIndex + 1;
            break;
        case Qt::Key_Up:
            next = m_focusIndex - kColumns;
            break;
        case Qt::Key_Down:
            next = m_focusIndex + kColumns;
            break;
        case Qt::Key_Return:
        case Qt::Key_Enter:
        case Qt::Key_Space:
            emit colorActivated(m_colors[m_focusIndex]);
            return;
        default:
            QWidget::keyPressEvent(event);
            return;
        }
        // 上下键走到清单外就停在原地，不绕回另一行：绕着走会让人以为还有一格
        if (next < 0 || next >= static_cast<int>(m_colors.size()))
        {
            return;
        }
        m_focusIndex = next;
        update();
    }

    void ColorSwatchGrid::focusInEvent(QFocusEvent *event)
    {
        if (m_focusIndex < 0 && !m_colors.empty())
        {
            m_focusIndex = 0;
        }
        QWidget::focusInEvent(event);
        update();
    }

    void ColorSwatchGrid::focusOutEvent(QFocusEvent *event)
    {
        QWidget::focusOutEvent(event);
        update();
    }
} // namespace GyanisScribe::Gui
