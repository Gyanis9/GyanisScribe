#include "Core/Annotation/BlurTool.h"

#include "Core/Annotation/ImageBlur.h"
#include "Base/Text.h"

#include <QImage>
#include <QPainter>

#include <cmath>

namespace GyanisScribe::Core
{
    BlurTool::BlurTool() : AnnotationTool(ToolKind::Blur)
    {
    }

    QString BlurTool::displayName() const
    {
        return GyanisScribe::Base::uiText("高斯模糊");
    }

    int BlurTool::cacheBuildCountForTesting() const noexcept
    {
        return m_cacheBuilds;
    }

    void BlurTool::paintShape(QPainter &painter, const AnnotationShape &shape, const PaintContext &context) const
    {
        const auto &source = context.source;
        if (source.isNull() || context.pixelScale <= 0.0 || shape.rect.width() <= 0 || shape.rect.height() <= 0)
        {
            return;
        }

        // 逻辑框换成物理框：源图是物理像素，取错了地方就糊到了隔壁那块内容
        const QRect fullPhysical(qRound(shape.rect.x() * context.pixelScale), qRound(shape.rect.y() * context.pixelScale), qMax(1, qRound(shape.rect.width() * context.pixelScale)),
                                 qMax(1, qRound(shape.rect.height() * context.pixelScale)));
        const QRect physical = fullPhysical.intersected(source.rect());
        if (physical.isEmpty())
        {
            return;
        }
        // 图形探出画布时，成品只剩裁过的那一块；贴回逻辑坐标必须按这块的相对偏移算，
        // 直接拿原 shape.rect 当目标会把 80 宽的块拉成 100 宽
        const qreal scale = context.pixelScale;
        const QRectF visibleTarget{physical.x() / scale, physical.y() / scale, physical.width() / scale, physical.height() / scale};

        // 半径也按同一倍比换算：否则高 DPI 屏上糊得比用户框的浅一倍
        const auto radius = qMax(1, static_cast<int>(std::lround(kBlurRadiusLogical * context.pixelScale)));

        // 整张底图只模糊一次：拖动大区域时每帧重算三趟全图方框模糊是这条绘制路径最贵的一步。
        // 源图身份或半径变了才重建，缓存只留这一份整图；框沿附近的像素按整图采样，
        // 取得到框外的邻居，贴出去的只是下面裁出来的那一块
        if (m_blurredCanvas.isNull() || source.cacheKey() != m_blurredSourceKey || radius != m_blurredRadius)
        {
            m_blurredCanvas    = boxBlurred(source, radius);
            m_blurredSourceKey = source.cacheKey();
            m_blurredRadius    = radius;
            ++m_cacheBuilds;
        }
        const QImage blurred = m_blurredCanvas.copy(physical);

        if (!shape.elliptical)
        {
            painter.drawImage(visibleTarget, blurred);
            return;
        }

        // 椭圆档：把糊过的图裁进内切椭圆再贴，椭圆之外一个像素都不碰。与马赛克同一套掩膜口径——
        // 走掩膜而不是 setClipPath，裁剪边不带抗锯齿，椭圆弧上会看见一圈台阶
        QImage masked = blurred.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        QImage mask(masked.size(), QImage::Format_ARGB32_Premultiplied);
        mask.fill(Qt::transparent);
        {
            QPainter maskPainter(&mask);
            maskPainter.setRenderHint(QPainter::Antialiasing, true);
            maskPainter.setPen(Qt::NoPen);
            maskPainter.setBrush(Qt::black);
            // 椭圆按整框在裁剪块里的残段画：不探出画布时正好等于 mask.rect()
            maskPainter.drawEllipse(QRectF(fullPhysical.translated(-physical.topLeft())));
        }
        {
            QPainter maskedPainter(&masked);
            maskedPainter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
            maskedPainter.drawImage(0, 0, mask);
        }
        painter.drawImage(visibleTarget, masked);
    }
} // namespace GyanisScribe::Core
