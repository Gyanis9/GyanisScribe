/**
 * @file GlassFrame.cpp
 * @brief 截图预览的玻璃包裹层实现
 * @author Gyanis
 * @date 2026-12-26
 * @version 0.1.0
 * @copyright Copyright (c) . All rights reserved.
 */

#include "Gui/Controls/GlassFrame.h"

#include "Core/Geometry/ContinuousCorner.h"
#include "Core/Image/ImageFit.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/DesignTokens.h"

#include <QLinearGradient>
#include <QPainterPath>
#include <QPen>

#include <algorithm>
#include <cmath>

namespace
{
    constexpr int    kShadowMargin      = 14;   ///< 宽控件下的投影留白
    constexpr int    kGlassBand         = 12;   ///< 宽控件下的玻璃带宽度
    constexpr qreal  kReferenceShortSide = 280.0; ///< 缩放的参考短边
    constexpr qreal  kMinimumScale      = 0.55; ///< 窄控件收缩下限
    constexpr int    kAmbientSide       = 28;   ///< 环境光取样的缩略边数
    constexpr int    kAmbientBlurRadius = 2;    ///< 缩略图上的盒式模糊半径
    constexpr qreal  kSheenEnd          = 0.62; ///< 顶部高光渐隐到外框高度的比例

    /// 把连续的轴向盒式模糊作用到一张不透明的小图上
    QImage blurAmbient(const QImage &image)
    {
        QImage proxy = image.scaled(kAmbientSide, kAmbientSide, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                           .convertToFormat(QImage::Format_ARGB32_Premultiplied);
        const int width  = proxy.width();
        const int height = proxy.height();
        QImage result{proxy.size(), QImage::Format_ARGB32_Premultiplied};
        // 两遍可分离的滑动窗口平均：先横向再纵向，边缘按夹取复制
        for (int pass = 0; pass < 2; ++pass)
        {
            const QImage &source = pass == 0 ? proxy : result;
            QImage       &target = pass == 0 ? result : proxy;
            for (int y = 0; y < height; ++y)
            {
                for (int x = 0; x < width; ++x)
                {
                    int red = 0, green = 0, blue = 0, alpha = 0, count = 0;
                    for (int offset = -kAmbientBlurRadius; offset <= kAmbientBlurRadius; ++offset)
                    {
                        const int sx = pass == 0 ? std::clamp(x + offset, 0, width - 1) : x;
                        const int sy = pass == 0 ? y : std::clamp(y + offset, 0, height - 1);
                        const QRgb pixel = source.pixel(sx, sy);
                        red += qRed(pixel);
                        green += qGreen(pixel);
                        blue += qBlue(pixel);
                        alpha += qAlpha(pixel);
                        ++count;
                    }
                    target.setPixel(x, y, qRgba(red / count, green / count, blue / count, alpha / count));
                }
            }
        }
        return result;
    }
} // namespace

namespace GyanisScribe::Gui
{
    GlassFrameMetrics glassFrameMetrics(const QSize &boundsSize)
    {
        const int shortSide = std::min(boundsSize.width(), boundsSize.height());
        if (shortSide <= 0)
        {
            return {};
        }
        const qreal scale = std::clamp(static_cast<qreal>(shortSide) / kReferenceShortSide, kMinimumScale, 1.0);
        GlassFrameMetrics metrics;
        metrics.shadowMargin = std::clamp(static_cast<int>(std::lround(kShadowMargin * scale)), 1, std::max(1, shortSide / 12));
        metrics.band         = std::clamp(static_cast<int>(std::lround(kGlassBand * scale)), 1, std::max(1, shortSide / 10));
        metrics.outerRadius  = std::max<qreal>(6.0, static_cast<qreal>(metrics.band) * 1.5);
        return metrics;
    }

    QRect glassImageRect(const QRect &bounds, const QSize &imageSize)
    {
        if (bounds.isEmpty() || imageSize.isEmpty() || imageSize.width() <= 0 || imageSize.height() <= 0)
        {
            return {};
        }
        const GlassFrameMetrics metrics = glassFrameMetrics(bounds.size());
        const int inset = metrics.shadowMargin + metrics.band;
        const QRect area = bounds.adjusted(inset, inset, -inset, -inset);
        if (area.isEmpty())
        {
            return {};
        }
        const QRect fitted = Core::displayRectFor(area.size(), imageSize);
        if (fitted.isEmpty())
        {
            return {};
        }
        return fitted.translated(area.topLeft());
    }

    void paintGlassFrame(QPainter &painter, const QRect &bounds, const QImage &image, const std::optional<QRect> &highlight, const QColor &highlightColor)
    {
        if (image.isNull() || bounds.isEmpty())
        {
            return;
        }
        const QRect imageRect = glassImageRect(bounds, image.size());
        if (imageRect.isEmpty())
        {
            return;
        }
        const GlassFrameMetrics metrics = glassFrameMetrics(bounds.size());
        const ThemePalette &palette     = activePalette();
        const ThemeKind     kind        = activeThemeKind();
        const bool          highContrast = kind == ThemeKind::HighContrast;
        const bool          dark         = palette.windowBackground.lightness() < 128;
        const qreal         radius       = metrics.outerRadius;
        const QRectF        aperture{QRectF{imageRect}.adjusted(-1.0, -1.0, 1.0, 1.0)};
        const QRectF        outer{QRectF{imageRect}.adjusted(-metrics.band, -metrics.band, metrics.band, metrics.band)};

        painter.save();
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

        // 1. 柔和投影：从最外层向内层层叠出，透明度按平滑曲线递增，叠出渐隐的软边
        if (!highContrast && metrics.shadowMargin > 0)
        {
            const QColor ink = dark ? QColor{0, 0, 0} : palette.text;
            const int    maxAlpha = dark ? 110 : 30;
            painter.setPen(Qt::NoPen);
            for (int step = metrics.shadowMargin; step >= 1; --step)
            {
                const qreal t = static_cast<qreal>(metrics.shadowMargin - step + 1) / static_cast<qreal>(metrics.shadowMargin);
                const qreal eased = t * t * (3.0 - 2.0 * t);
                QColor layer = ink;
                layer.setAlpha(static_cast<int>(std::lround(maxAlpha * eased)));
                const QRectF ringRect = outer.adjusted(-step, -step, step, step);
                painter.fillPath(Core::continuousCornerPath(ringRect, Core::cornerShapeForRadius(radius + step)), layer);
            }
        }

        // 2. 整圈玻璃带：外圆内方的环形路径，以模糊截图作环境光，再罩主题底色与顶部高光
        const QPainterPath glassPath = Core::continuousCornerPath(outer, Core::cornerShapeForRadius(radius));
        QPainterPath       holePath;
        holePath.addRect(QRectF{imageRect});
        const QPainterPath ring = glassPath.subtracted(holePath);

        painter.save();
        painter.setClipPath(ring);
        // 环境光带透明度：模糊截图作为半透明背板，窗体底色仍会透过来一点
        painter.setOpacity(highContrast ? 1.0 : 0.80);
        painter.drawImage(outer, blurAmbient(image));
        painter.setOpacity(1.0);
        QColor tint = highContrast ? palette.hover : palette.surface;
        tint.setAlpha(highContrast ? 255 : 130);
        painter.fillRect(outer, tint);
        if (!highContrast)
        {
            QColor sheenColor = Qt::white;
            sheenColor.setAlpha(dark ? 40 : 170);
            QColor fade = sheenColor;
            fade.setAlpha(0);
            QLinearGradient sheen{outer.topLeft(), QPointF{outer.left(), outer.top() + outer.height() * kSheenEnd}};
            sheen.setColorAt(0.0, sheenColor);
            sheen.setColorAt(1.0, fade);
            painter.fillPath(ring, sheen);
        }
        painter.restore();

        // 3. 外沿描边：高对比度下用主题描边宽度（2px）实线围合
        const int  rimWidth = highContrast ? std::max(1, themeBorderWidth(kind)) : 1;
        QColor     rimColor = palette.borderStrong;
        if (!highContrast)
        {
            rimColor.setAlpha(dark ? 190 : 255);
        }
        Core::paintContinuousCorner(painter, outer, Core::cornerShapeForRadius(radius), Qt::NoBrush, QPen{rimColor, static_cast<qreal>(rimWidth)});

        // 4. 内沿高光：贴着玻璃孔的一圈细亮线，让玻璃像包在图片前面而不是底色块
        if (!highContrast)
        {
            QColor edge = Qt::white;
            edge.setAlpha(dark ? 46 : 210);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen{edge, 1.0});
            const qreal innerRadius = std::min<qreal>(radius - 1.0, static_cast<qreal>(metrics.band) * 0.6);
            painter.drawPath(Core::continuousCornerPath(aperture, Core::cornerShapeForRadius(std::max<qreal>(innerRadius, 2.0))));
        }

        // 5. 图片本体：整幅等比落入玻璃孔，不裁角、不裁边，标注内容完整保留
        painter.drawImage(QRectF{imageRect}, image);

        // 6. 可选的叠加高亮框（识别行定位），颜色取调用方给的主题主色
        if (highlight.has_value() && !highlight->isEmpty())
        {
            const QColor penColor = highlightColor.isValid() ? highlightColor : palette.accent;
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing, false);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen{penColor, 2.0});
            painter.drawRect(*highlight);
            painter.restore();
        }
        painter.restore();
    }

    GlassFrameWidget::GlassFrameWidget(QWidget *parent) : QWidget(parent)
    {
        setAutoFillBackground(false);
    }

    void GlassFrameWidget::setImage(const QImage &image)
    {
        m_image = image;
        update();
    }

    void GlassFrameWidget::setHighlight(const std::optional<QRect> &highlight, const QColor &color)
    {
        m_highlight      = highlight;
        m_highlightColor = color;
        update();
    }

    QRect GlassFrameWidget::imageRect() const
    {
        if (m_image.isNull())
        {
            return {};
        }
        return glassImageRect(rect(), m_image.size());
    }

    void GlassFrameWidget::paintEvent(QPaintEvent *event)
    {
        Q_UNUSED(event);
        QPainter painter{this};
        paintGlassFrame(painter, rect(), m_image, m_highlight, m_highlightColor);
    }

    GlassImagePreview::GlassImagePreview(QWidget *parent) : QLabel(parent)
    {
        setAutoFillBackground(false);
    }

    void GlassImagePreview::setImage(const QImage &image)
    {
        m_image = image;
        update();
    }

    void GlassImagePreview::paintEvent(QPaintEvent *event)
    {
        Q_UNUSED(event);
        QPainter painter{this};
        paintGlassFrame(painter, rect(), m_image);
    }
} // namespace GyanisScribe::Gui
