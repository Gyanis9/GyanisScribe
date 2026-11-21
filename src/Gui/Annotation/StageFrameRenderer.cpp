#include "Gui/Annotation/StageFrameRenderer.h"

#include <QPoint>
#include <QPen>

#include <array>
#include <cmath>

namespace GyanisScribe::Gui
{
    void paintSelectionFrame(QPainter &painter, const QRect &frameRect, const QRect &viewRect, bool drawGrips)
    {
        painter.setRenderHint(QPainter::Antialiasing, false);
        painter.setPen(QPen{GyanisScribe::Gui::kAccentColor, kStageFramePenWidth});
        painter.setBrush(Qt::NoBrush);

        const int left   = frameRect.left() == viewRect.left() ? viewRect.left() + 1 : frameRect.left();
        const int top    = frameRect.top() == viewRect.top() ? viewRect.top() + 1 : frameRect.top();
        const int right  = frameRect.right();
        const int bottom = frameRect.bottom();

        const int spanTop    = std::max(viewRect.top(), top);
        const int spanBottom = std::min(viewRect.bottom(), bottom);
        const int spanLeft   = std::max(viewRect.left(), left);
        const int spanRight  = std::min(viewRect.right(), right);
        if (left >= viewRect.left() && left <= viewRect.right())
        {
            painter.drawLine(left, spanTop, left, spanBottom);
        }
        if (right >= viewRect.left() && right <= viewRect.right())
        {
            painter.drawLine(right, spanTop, right, spanBottom);
        }
        if (top >= viewRect.top() && top <= viewRect.bottom())
        {
            painter.drawLine(spanLeft, top, spanRight, top);
        }
        if (bottom >= viewRect.top() && bottom <= viewRect.bottom())
        {
            painter.drawLine(spanLeft, bottom, spanRight, bottom);
        }

        if (!drawGrips)
        {
            return;
        }
        const int              middleX = (frameRect.left() + frameRect.right()) / 2;
        const int              middleY = (frameRect.top() + frameRect.bottom()) / 2;
        const int              edge    = GyanisScribe::Gui::kSelectionGripEdge;
        const std::array<QPoint, 8> centers{
                QPoint{frameRect.left(), frameRect.top()},     QPoint{middleX, frameRect.top()},    QPoint{frameRect.right(), frameRect.top()},   QPoint{frameRect.right(), middleY},
                QPoint{frameRect.right(), frameRect.bottom()}, QPoint{middleX, frameRect.bottom()}, QPoint{frameRect.left(), frameRect.bottom()}, QPoint{frameRect.left(), middleY}};
        painter.setPen(QPen{GyanisScribe::Gui::kAccentColor, 1});
        painter.setBrush(GyanisScribe::Gui::kCaptureHintBackgroundColor);
        for (const auto &center: centers)
        {
            painter.drawRect(QRect{center - QPoint{edge / 2, edge / 2}, QSize{edge, edge}});
        }
    }

    QImage renderStageFrameImage(const QSize &logicalSize, qreal dpr, const QRect &frameRectLogical, bool drawGrips)
    {
        const QSize physicalSize{
                static_cast<int>(std::lround(static_cast<qreal>(logicalSize.width()) * dpr)),
                static_cast<int>(std::lround(static_cast<qreal>(logicalSize.height()) * dpr))};
        QImage image{physicalSize, QImage::Format_ARGB32_Premultiplied};
        image.fill(Qt::transparent);
        image.setDevicePixelRatio(dpr);
        QPainter painter{&image};
        paintSelectionFrame(painter, frameRectLogical, QRect{QPoint{0, 0}, logicalSize}, drawGrips);
        painter.end();
        return image;
    }

} // namespace GyanisScribe::Gui
