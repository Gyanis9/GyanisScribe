#include "Core/Capture/CaptureRegion.h"

namespace GyanisScribe::Core
{

    QRect captureRegionFor(const CaptureKind kind, const Base::CapturedImage &image, const QRect &screenGeometry)
    {
        switch (kind)
        {
            case CaptureKind::FullScreen:
                // 整屏这一路的帧里没有区域：窗口要盖满屏，刷新也按整块屏重抓
                return screenGeometry;
            case CaptureKind::BlankCanvas:
                // 空白画布不是屏上的任何一块：没有区域可对齐，也没有区域可刷新
                return {};
            case CaptureKind::InteractiveRegion:
            case CaptureKind::LastRegion:
            case CaptureKind::Window:
            case CaptureKind::LongCapture:
                break;
        }

        // 其余种类都用帧上交回的屏内矩形；为空表示这一轮确实没有可记录的区域
        if (image.logicalRegion.isEmpty())
        {
            return {};
        }
        return image.logicalRegion.translated(screenGeometry.topLeft());
    }

    RefreshDisposition refreshDispositionFor(const CaptureKind kind, const QRect &captureRegion, const QSize &canvasLogicalSize)
    {
        if (kind == CaptureKind::LongCapture)
        {
            return RefreshDisposition::LongCapture;
        }
        if (captureRegion.isEmpty())
        {
            return RefreshDisposition::MissingRegion;
        }
        if (captureRegion.size() != canvasLogicalSize)
        {
            // 尺寸对不上说明画布已经换过：按旧区域重抓只会把画面贴到别处
            return RefreshDisposition::SizeMismatch;
        }
        return RefreshDisposition::Allowed;
    }

    QRect regionAfterCanvasCrop(const QRect &captureRegion, const QRect &localCanvasRect)
    {
        if (captureRegion.isEmpty())
        {
            return {};
        }
        // 局部矩形是画布坐标，加到全局区域原点上才是桌面坐标
        return QRect{captureRegion.topLeft() + localCanvasRect.topLeft(), localCanvasRect.size()};
    }

    QRect screenLocalRegion(const QRect &globalRegion, const QPoint &screenOrigin)
    {
        if (globalRegion.isEmpty())
        {
            return {};
        }
        return globalRegion.translated(-screenOrigin);
    }

} // namespace GyanisScribe::Core
