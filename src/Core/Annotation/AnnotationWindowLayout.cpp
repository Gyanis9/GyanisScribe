/**
 * @file AnnotationWindowLayout.cpp
 * @brief 标注窗首次出现时的摆放：按画布、捕获区域与屏几何算出窗口矩形
 * @author Gyanis
 * @date 2026-11-15
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#include "Core/Annotation/AnnotationWindowLayout.h"

#include <QPoint>

namespace GyanisScribe::Core
{

    QRect layoutAnnotationWindow(const QSize &canvasLogicalSize, const QRect &captureRegion,
                                 const QRect &screenGeometry, const QRect &screenAvailable)
    {
        const QSize windowSize = canvasLogicalSize.boundedTo(screenGeometry.size());
        const bool  canvasFits = windowSize == canvasLogicalSize;

        QPoint topLeft;
        if (canvasFits && !captureRegion.isEmpty() && screenGeometry.contains(captureRegion))
        {
            topLeft = captureRegion.topLeft();
        }
        else if (canvasFits)
        {
            topLeft = screenAvailable.topLeft()
                    + QPoint{(screenAvailable.width() - windowSize.width()) / 2,
                             (screenAvailable.height() - windowSize.height()) / 2};
        }
        else
        {
            topLeft = QPoint{captureRegion.isEmpty() ? screenGeometry.left() : captureRegion.left(),
                             screenGeometry.top()};
        }

        QRect window{topLeft, windowSize};
        if (window.left() < screenGeometry.left())
        {
            window.moveLeft(screenGeometry.left());
        }
        if (window.top() < screenGeometry.top())
        {
            window.moveTop(screenGeometry.top());
        }
        if (window.right() > screenGeometry.right())
        {
            window.moveRight(screenGeometry.right());
        }
        if (window.bottom() > screenGeometry.bottom())
        {
            window.moveBottom(screenGeometry.bottom());
        }
        return window;
    }

} // namespace GyanisScribe::Core
