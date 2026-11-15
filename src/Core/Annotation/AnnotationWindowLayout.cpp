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
            // 原位摆放：窗口压在刚截下来的那块桌面上，用户框的和看到的重合，不必再对一次
            topLeft = captureRegion.topLeft();
        }
        else if (canvasFits)
        {
            // 没有可对齐的原位时居中：比贴某个角更少挡住正在看的东西，按可用区算才不会压到任务栏
            topLeft = screenAvailable.topLeft()
                    + QPoint{(screenAvailable.width() - windowSize.width()) / 2,
                             (screenAvailable.height() - windowSize.height()) / 2};
        }
        else
        {
            // 长图与超尺寸画布贴条：塞满屏会缩掉编辑区，纵向贴屏顶才留得住屏高，
            // 横向跟着区域左边走，保留用户框到的横向位置
            topLeft = QPoint{captureRegion.isEmpty() ? screenGeometry.left() : captureRegion.left(),
                             screenGeometry.top()};
        }

        QRect window{topLeft, windowSize};
        if (window.left() < screenGeometry.left())
        {
            // 区域起点可能落在屏左边之外；只挪左边，宽度不变
            window.moveLeft(screenGeometry.left());
        }
        if (window.top() < screenGeometry.top())
        {
            // 屏顶上还有别的屏或负坐标；纵向拉回屏顶，高度不变
            window.moveTop(screenGeometry.top());
        }
        if (window.right() > screenGeometry.right())
        {
            // 宽度已夹在屏宽以内：正常框选走不到这里，只兜选区越出屏右这类异常几何，从右边收
            window.moveRight(screenGeometry.right());
        }
        if (window.bottom() > screenGeometry.bottom())
        {
            // 四边依次夹完，窗口一定整块落在屏内；只约束初始摆放，之后拖动窗口不再夹
            window.moveBottom(screenGeometry.bottom());
        }
        return window;
    }

} // namespace GyanisScribe::Core
