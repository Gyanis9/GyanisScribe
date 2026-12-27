#include "Core/Annotation/MosaicTool.h"

#include "Base/Text.h"
#include "Core/Geometry/ContinuousCorner.h"

#include <QImage>
#include <QPainter>

#include <algorithm>
#include <bit>
#include <cstdint>

namespace GyanisScribe::Core
{
    namespace
    {
        /// FNV-1a 的 64 位基值与质数：把源图身份与几何混成一个缓存键
        constexpr std::uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
        constexpr std::uint64_t kFnvPrime       = 1099511628211ULL;

        /**
         * @brief 把一个 64 位量逐字节混进 FNV-1a 哈希
         * @param hash 当前哈希值
         * @param value 待混入的量
         * @return 混入后的哈希值
         */
        [[nodiscard]] std::uint64_t mixCacheKey(std::uint64_t hash, const std::uint64_t value) noexcept
        {
            for (int shift = 0; shift < 64; shift += 8)
            {
                hash ^= (value >> shift) & 0xFFULL;
                hash *= kFnvPrime;
            }
            return hash;
        }

        /**
         * @brief 算上一笔马赛克的缓存键
         * @param shape 图形
         * @param context 绘制现场
         * @return 源图身份、倍比与影响成品的几何一起混出的键
         * @details 倍比取位模式而不是容差比较：同一形状的重复重绘走的是同一条算式，位模式必然一致；
         *          源图身份就是 cacheKey，换底图后旧成品不会再被贴上。
         */
        [[nodiscard]] std::uint64_t mosaicCacheKey(const AnnotationShape &shape, const PaintContext &context) noexcept
        {
            std::uint64_t key = kFnvOffsetBasis;
            key               = mixCacheKey(key, static_cast<std::uint64_t>(context.source.cacheKey()));
            key               = mixCacheKey(key, std::bit_cast<std::uint64_t>(static_cast<double>(context.pixelScale)));
            key               = mixCacheKey(key, static_cast<std::uint64_t>(shape.rect.x()));
            key               = mixCacheKey(key, static_cast<std::uint64_t>(shape.rect.y()));
            key               = mixCacheKey(key, static_cast<std::uint64_t>(shape.rect.width()));
            key               = mixCacheKey(key, static_cast<std::uint64_t>(shape.rect.height()));
            key               = mixCacheKey(key, static_cast<std::uint64_t>(shape.mosaicBlockSize));
            key               = mixCacheKey(key, static_cast<std::uint64_t>(shape.lineWidth));
            key               = mixCacheKey(key, shape.elliptical ? 1ULL : 0ULL);
            return key;
        }

        /// 马赛克外轮廓的圆角半径，逻辑像素：只柔化边角，块面内部仍是刀切般的硬边
        constexpr qreal kMosaicCornerRadiusLogical = 2.5;

        /**
         * @brief 按面积平均算一块马赛克的颜色
         * @param pixels 已转成 ARGB32_Premultiplied 的可见区域像素（左上角为原点）
         * @param block 该块在区域坐标系里的像素范围
         * @return 块内每个像素等权平均后的颜色，各通道四舍五入
         * @details 不用最近邻的点采样：一个样本点决定整块颜色，块与块之间的明暗会突然跳，
         *          块色也会随采样相位抖动；面积平均把块内细节压成一个稳定的均值，读不回原文。
         */
        [[nodiscard]] QRgb averagedBlockColor(const QImage &pixels, const QRect &block)
        {
            quint64 red   = 0;
            quint64 green = 0;
            quint64 blue  = 0;
            quint64 alpha = 0;
            for (int y = block.top(); y <= block.bottom(); ++y)
            {
                const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
                for (int x = block.left(); x <= block.right(); ++x)
                {
                    const QRgb pixel = line[x];
                    red += static_cast<quint64>(qRed(pixel));
                    green += static_cast<quint64>(qGreen(pixel));
                    blue += static_cast<quint64>(qBlue(pixel));
                    alpha += static_cast<quint64>(qAlpha(pixel));
                }
            }
            const quint64 count = static_cast<quint64>(block.width()) * static_cast<quint64>(block.height());
            const auto    mean  = [count](const quint64 sum) { return static_cast<int>((sum + count / 2) / count); };
            return qRgba(mean(red), mean(green), mean(blue), mean(alpha));
        }

        /**
         * @brief 把等宽方块图按整框轮廓裁形：外缘抗锯齿，块内不糊
         * @param blocks 方块图（ARGB32_Premultiplied，区域坐标为物理像素相对可见区）
         * @param fullPhysical 整框的物理矩形（探出画布时轮廓仍按整框的弧段走）
         * @param physical 当前可见的物理区域
         * @param shape 图形，决定椭圆还是圆角矩形
         * @param scale 物理像素 ÷ 逻辑像素
         * @param blockPixels 单块边长（物理像素）
         * @return 裁好的方块图
         * @details 圆角半径封顶为半块与半框：小图形不会被圆角吃没，块的内部也保持原来的硬边，
         *          不会把均值色重新插值出可读的细节。
         */
        [[nodiscard]] QImage contouredMosaic(QImage blocks, const QRect &fullPhysical, const QRect &physical, const AnnotationShape &shape, const qreal scale, const int blockPixels)
        {
            QImage mask(blocks.size(), QImage::Format_ARGB32_Premultiplied);
            mask.fill(Qt::transparent);
            const QRectF fullInRegion = QRectF(fullPhysical.translated(-physical.topLeft()));
            {
                QPainter maskPainter(&mask);
                maskPainter.setRenderHint(QPainter::Antialiasing, true);
                maskPainter.setPen(Qt::NoPen);
                maskPainter.setBrush(Qt::black);
                if (shape.elliptical)
                {
                    // 椭圆按整框在裁剪块里的残段画：不探出画布时正好等于 mask.rect()
                    maskPainter.drawEllipse(fullInRegion);
                }
                else
                {
                    const qreal radius = qMin(kMosaicCornerRadiusLogical * scale, qMin(blockPixels * 0.5, qMin(fullPhysical.width() * 0.5, fullPhysical.height() * 0.5)));
                    // 平滑度 0 的连续曲率路径与普通圆角几何等价；项目不变量禁止在 src 里直接画圆角矩形
                    maskPainter.drawPath(continuousCornerPath(fullInRegion, CornerShape{radius, 0.0}));
                }
            }
            QPainter maskedPainter(&blocks);
            maskedPainter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
            maskedPainter.drawImage(0, 0, mask);
            maskedPainter.end();
            return blocks;
        }
    } // namespace

    MosaicTool::MosaicTool() : AnnotationTool(ToolKind::Mosaic)
    {
    }

    QString MosaicTool::displayName() const
    {
        return GyanisScribe::Base::uiText("马赛克");
    }

    int MosaicTool::cacheBuildCountForTesting() const noexcept
    {
        return m_cacheBuilds;
    }

    void MosaicTool::paintShape(QPainter &painter, const AnnotationShape &shape, const PaintContext &context) const
    {
        const auto &source = context.source;
        if (source.isNull() || context.pixelScale <= 0.0 || shape.rect.width() <= 0 || shape.rect.height() <= 0)
        {
            return;
        }

        // 逻辑框换成物理框：源图是物理像素，取错了地方就打到了隔壁那块内容
        const QRect fullPhysical(qRound(shape.rect.x() * context.pixelScale), qRound(shape.rect.y() * context.pixelScale), qMax(1, qRound(shape.rect.width() * context.pixelScale)),
                                 qMax(1, qRound(shape.rect.height() * context.pixelScale)));
        const QRect physical = fullPhysical.intersected(source.rect());
        if (physical.isEmpty())
        {
            return;
        }
        // 探出画布时成品只剩裁过的那一块，贴回逻辑坐标按它的相对偏移算，不能按原 shape.rect 拉宽
        const qreal  scale = context.pixelScale;
        const QRectF visibleTarget{physical.x() / scale, physical.y() / scale, physical.width() / scale, physical.height() / scale};

        // 静止重绘几何没变：上一笔成品原样贴回去，不必再跑一遍逐块平均
        const std::uint64_t cacheKey = mosaicCacheKey(shape, context);
        if (!m_lastImage.isNull() && cacheKey == m_lastKey)
        {
            painter.drawImage(m_lastTarget, m_lastImage);
            return;
        }

        // 方块边长按图形自己的粒度档换算成物理像素；夹住分母，缩放比例极小或档位取到边界时不做除零
        const int    blockPixels = qMax(1, qRound(shape.mosaicBlockSize * context.pixelScale));
        const QImage pixels      = source.copy(physical).convertToFormat(QImage::Format_ARGB32_Premultiplied);
        QImage       mosaic(physical.size(), QImage::Format_ARGB32_Premultiplied);

        // 网格钉在整框的物理左上角：选框拖动、换底图原点或缩放倍比时，块阵与图形的相对布局不变。
        // 整框探出画布时可见区只是残段：网格相位按整框左上角往回收，不因裁剪而重新起头。
        // 每块等宽（整框边缘裁短的那截除外），块色取块内可见源像素的面积平均。
        const int gridOffsetX = ((fullPhysical.left() - physical.left()) % blockPixels + blockPixels) % blockPixels;
        const int gridOffsetY = ((fullPhysical.top() - physical.top()) % blockPixels + blockPixels) % blockPixels;
        for (int cellY = gridOffsetY - blockPixels; cellY < physical.height(); cellY += blockPixels)
        {
            const int top    = qMax(cellY, 0);
            const int bottom = qMin(cellY + blockPixels, physical.height()) - 1;
            if (bottom < top)
            {
                continue;
            }
            for (int cellX = gridOffsetX - blockPixels; cellX < physical.width(); cellX += blockPixels)
            {
                const int left  = qMax(cellX, 0);
                const int right = qMin(cellX + blockPixels, physical.width()) - 1;
                if (right < left)
                {
                    continue;
                }
                const QRgb color = averagedBlockColor(pixels, QRect{QPoint{left, top}, QPoint{right, bottom}});
                for (int y = top; y <= bottom; ++y)
                {
                    auto *line = reinterpret_cast<QRgb *>(mosaic.scanLine(y));
                    std::fill(line + left, line + right + 1, color);
                }
            }
        }

        m_lastImage  = contouredMosaic(std::move(mosaic), fullPhysical, physical, shape, scale, blockPixels);
        m_lastTarget = visibleTarget;
        m_lastKey    = cacheKey;
        ++m_cacheBuilds;
        painter.drawImage(m_lastTarget, m_lastImage);
    }
} // namespace GyanisScribe::Core
