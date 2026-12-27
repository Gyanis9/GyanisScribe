/** @file OverhangReference.h
 * @brief 测试用参照实现：按画布物理坐标独立算一遍模糊/马赛克/放大镜应得的像素，用来对照被裁剪后的实际绘制。
 */
#pragma once

#include "Core/Annotation/AnnotationShape.h"
#include "Core/Annotation/BlurTool.h"
#include "Core/Annotation/ImageBlur.h"
#include "Core/Annotation/MagnifierLayout.h"

#include <QImage>
#include <QPainter>
#include <cmath>

namespace gyanis_w6_overhang_ref
{
    using GyanisScribe::Core::AnnotationShape;
    using GyanisScribe::Core::kBlurRadiusLogical;
    using GyanisScribe::Core::boxBlurred;
    using GyanisScribe::Core::kMagnifierZoom;
    using GyanisScribe::Core::magnifierInsetRectFor;

    /// 逐像素伪随机的不透明底图（隔几个像素颜色就跳开，拉伸错位会立刻显出来）
    inline QImage colorful(const int width, const int height)
    {
        QImage image(width, height, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < height; ++y)
        {
            for (int x = 0; x < width; ++x)
            {
                image.setPixelColor(x, y, QColor((x * 5 + y * 11) % 256, (x * 7 + y * 3) % 256, (x * 13 + y * 17) % 256));
            }
        }
        return image;
    }

    inline QRect fullPhysicalFor(const AnnotationShape &shape, const qreal scale)
    {
        return QRect(qRound(shape.rect.x() * scale), qRound(shape.rect.y() * scale), qMax(1, qRound(shape.rect.width() * scale)), qMax(1, qRound(shape.rect.height() * scale)));
    }

    inline QRectF visibleTargetFor(const QRect &physical, const qreal scale)
    {
        return QRectF(physical.x() / scale, physical.y() / scale, physical.width() / scale, physical.height() / scale);
    }

    /// 把整框的椭圆掩膜落在裁剪块的坐标系里：探出画布时椭圆按整框的剩余弧段画
    inline QImage ellipseMasked(QImage region, const QRect &full, const QRect &physical)
    {
        QImage masked = region.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        QImage mask(masked.size(), QImage::Format_ARGB32_Premultiplied);
        mask.fill(Qt::transparent);
        {
            QPainter maskPainter(&mask);
            maskPainter.setRenderHint(QPainter::Antialiasing, true);
            maskPainter.setPen(Qt::NoPen);
            maskPainter.setBrush(Qt::black);
            maskPainter.drawEllipse(QRectF(full.translated(-physical.topLeft())));
        }
        QPainter maskedPainter(&masked);
        maskedPainter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
        maskedPainter.drawImage(0, 0, mask);
        maskedPainter.end();
        return masked;
    }

    /// 透明的物理画布上只画该图形应覆盖的像素（不含放大镜描边），供整图比较
    inline QImage expectedBlur(const QImage &source, const AnnotationShape &shape, const qreal scale)
    {
        QImage out(source.size(), QImage::Format_ARGB32_Premultiplied);
        out.fill(Qt::transparent);
        const QRect full = fullPhysicalFor(shape, scale);
        const QRect physical = full.intersected(source.rect());
        if (physical.isEmpty())
        {
            return out;
        }
        const int radius = qMax(1, static_cast<int>(std::lround(kBlurRadiusLogical * scale)));
        QImage region = boxBlurred(source, radius).copy(physical);
        if (shape.elliptical)
        {
            region = ellipseMasked(region, full, physical);
        }
        QPainter painter(&out);
        painter.scale(scale, scale);
        painter.drawImage(visibleTargetFor(physical, scale), region);
        return out;
    }

    /// 把整框的圆角掩膜落在裁剪块的坐标系里：圆角半径封顶为半块与半框
    inline QImage roundedMasked(const QImage &region, const QRect &full, const QRect &physical, const qreal radius)
    {
        QImage mask(region.size(), QImage::Format_ARGB32_Premultiplied);
        mask.fill(Qt::transparent);
        {
            QPainter maskPainter(&mask);
            maskPainter.setRenderHint(QPainter::Antialiasing, true);
            maskPainter.setPen(Qt::NoPen);
            maskPainter.setBrush(Qt::black);
            maskPainter.drawRoundedRect(QRectF(full.translated(-physical.topLeft())), radius, radius);
        }
        QImage masked = region.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        QPainter maskedPainter(&masked);
        maskedPainter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
        maskedPainter.drawImage(0, 0, mask);
        maskedPainter.end();
        return masked;
    }

    /// 按整框左上角起排的等宽网格独立算一块马赛克：每格取可见源像素的面积均值，外缘按整框轮廓抗锯齿
    inline QImage expectedMosaic(const QImage &source, const AnnotationShape &shape, const qreal scale)
    {
        QImage out(source.size(), QImage::Format_ARGB32_Premultiplied);
        out.fill(Qt::transparent);
        const QRect full = fullPhysicalFor(shape, scale);
        const QRect physical = full.intersected(source.rect());
        if (physical.isEmpty())
        {
            return out;
        }
        const int    blockPixels = qMax(1, qRound(shape.mosaicBlockSize * scale));
        const QImage pixels = source.copy(physical).convertToFormat(QImage::Format_ARGB32_Premultiplied);
        QImage       blocks(physical.size(), QImage::Format_ARGB32_Premultiplied);
        blocks.fill(Qt::transparent);
        // 先枚举整框里的格子，再把它们与可见区求交：裁剪只删掉看不见的部分，不改网格相位
        for (int gy = full.top(); gy <= full.bottom(); gy += blockPixels)
        {
            const QRect row(0, gy, 1, qMin(blockPixels, full.bottom() - gy + 1));
            for (int gx = full.left(); gx <= full.right(); gx += blockPixels)
            {
                const QRect cell(gx, row.top(), qMin(blockPixels, full.right() - gx + 1), row.height());
                const QRect visible = cell.intersected(physical);
                if (visible.isEmpty())
                {
                    continue;
                }
                quint64 sum[4] = {0, 0, 0, 0};
                for (int y = visible.top(); y <= visible.bottom(); ++y)
                {
                    for (int x = visible.left(); x <= visible.right(); ++x)
                    {
                        const QRgb pixel = pixels.pixel(x - physical.left(), y - physical.top());
                        sum[0] += static_cast<quint64>(qRed(pixel));
                        sum[1] += static_cast<quint64>(qGreen(pixel));
                        sum[2] += static_cast<quint64>(qBlue(pixel));
                        sum[3] += static_cast<quint64>(qAlpha(pixel));
                    }
                }
                const quint64 count = static_cast<quint64>(visible.width()) * static_cast<quint64>(visible.height());
                const auto    mean = [count](const quint64 total) { return static_cast<int>((total + count / 2) / count); };
                const QRgb    color = qRgba(mean(sum[0]), mean(sum[1]), mean(sum[2]), mean(sum[3]));
                for (int y = visible.top(); y <= visible.bottom(); ++y)
                {
                    for (int x = visible.left(); x <= visible.right(); ++x)
                    {
                        blocks.setPixel(x - physical.left(), y - physical.top(), color);
                    }
                }
            }
        }
        QImage shaped = blocks;
        if (shape.elliptical)
        {
            shaped = ellipseMasked(blocks, full, physical);
        }
        else
        {
            const qreal radius = qMin(2.5 * scale, qMin(blockPixels * 0.5, qMin(full.width() * 0.5, full.height() * 0.5)));
            shaped = roundedMasked(blocks, full, physical, radius);
        }
        QPainter painter(&out);
        painter.scale(scale, scale);
        painter.drawImage(visibleTargetFor(physical, scale), shaped);
        return out;
    }

    /// 插图里承载放大内容的那块逻辑子矩形：源框探出画布后只剩可见段对应的部分
    inline QRectF magnifierTargetFor(const QImage &source, const AnnotationShape &shape, const qreal scale)
    {
        const QSize logicalSize{qMax(1, static_cast<int>(std::lround(source.width() / scale))), qMax(1, static_cast<int>(std::lround(source.height() / scale)))};
        const QRect insetRect = magnifierInsetRectFor(shape.rect, logicalSize);
        const QRect full = fullPhysicalFor(shape, scale);
        const QRect physical = full.intersected(source.rect());
        if (physical.isEmpty())
        {
            return {};
        }
        const QRectF inset{insetRect};
        const qreal ratioW = inset.width() / full.width();
        const qreal ratioH = inset.height() / full.height();
        return QRectF(inset.x() + (physical.x() - full.x()) * ratioW, inset.y() + (physical.y() - full.y()) * ratioH, physical.width() * ratioW, physical.height() * ratioH);
    }

    /// 放大镜只画放大内容（不含边框与源框虚线）：像素应落在 magnifierTargetFor 那块，内容是可见源段的 2 倍放大
    inline QImage expectedMagnifier(const QImage &source, const AnnotationShape &shape, const qreal scale)
    {
        QImage out(source.size(), QImage::Format_ARGB32_Premultiplied);
        out.fill(Qt::transparent);
        const QRect full = fullPhysicalFor(shape, scale);
        const QRect physical = full.intersected(source.rect());
        if (physical.isEmpty())
        {
            return out;
        }
        const QRectF target = magnifierTargetFor(source, shape, scale);
        const QImage enlarged = source.copy(physical).scaled(QSize{qMax(1, qRound(target.width() * scale)), qMax(1, qRound(target.height() * scale))}, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        QPainter painter(&out);
        painter.scale(scale, scale);
        painter.drawImage(target, enlarged);
        return out;
    }

    /// 把透明层按 SourceOver 贴到底图上（与引擎导出同一合成口径）
    inline QImage over(const QImage &base, const QImage &layer)
    {
        QImage composed = base.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        QPainter painter(&composed);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.drawImage(0, 0, layer);
        return composed;
    }
} // namespace gyanis_w6_overhang_ref
