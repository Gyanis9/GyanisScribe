#include "Core/Annotation/ImageBlur.h"

#include <QRgb>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace GyanisScribe::Core
{
    namespace
    {
        /// 倒数乘法的定点小数位数：sum / span == (sum * ceil(2^52 / span)) >> 52，在 sum * (span - 1) < 2^52 时与整除逐位相等
        constexpr int      kAverageShift       = 52;
        constexpr quint64  kAverageOne         = quint64{1} << kAverageShift;
        /// 通道和上限是 255 * span，此范围内 255 * span * (span - 1) < 2^52，倒数乘法的结果与 / span 完全一致
        constexpr qint64   kReciprocalSpanMax  = 4000000;

        /// 一像素的平均值：四个通道共用窗口宽度的倒数，把每像素每通道的 64 位除法换成一次乘法加右移。
        /// reciprocal 为 0 表示窗口大到定点近似不再精确，退回整除（真实半径连 200 万像素都到不了，只防极端入参）
        [[nodiscard]] QRgb averageOf(const qint64 sumRed, const qint64 sumGreen, const qint64 sumBlue, const qint64 sumAlpha, const qint64 count, const quint64 reciprocal)
        {
            if (reciprocal == 0)
            {
                return qRgba(static_cast<int>(sumRed / count), static_cast<int>(sumGreen / count), static_cast<int>(sumBlue / count), static_cast<int>(sumAlpha / count));
            }
            const auto quotient = [reciprocal](const qint64 sum) { return static_cast<int>((static_cast<quint64>(sum) * reciprocal) >> kAverageShift); };
            return qRgba(quotient(sumRed), quotient(sumGreen), quotient(sumBlue), quotient(sumAlpha));
        }

        /// 给窗口宽度算定点倒数：ceil(2^52 / count)；count 超出精确范围时返回 0 让调用方退回整除
        [[nodiscard]] quint64 reciprocalFor(const qint64 count)
        {
            if (count > kReciprocalSpanMax)
            {
                return 0;
            }
            return (kAverageOne + static_cast<quint64>(count) - 1) / static_cast<quint64>(count);
        }

        /// 沿行滑一遍窗口；行首与行尾按夹取采样，避免四边渗黑
        void blurRows(QImage &image, const int radius)
        {
            const auto width  = image.width();
            const auto span   = 2 * radius + 1;
            const auto reciprocal = reciprocalFor(span);
            auto       buffer = std::vector<QRgb>(static_cast<std::size_t>(width));

            for (int y = 0; y < image.height(); ++y)
            {
                auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));

                qint64 sumRed   = 0;
                qint64 sumGreen = 0;
                qint64 sumBlue  = 0;
                qint64 sumAlpha = 0;
                for (int offset = -radius; offset <= radius; ++offset)
                {
                    const auto pixel = line[std::clamp(offset, 0, width - 1)];
                    sumRed += qRed(pixel);
                    sumGreen += qGreen(pixel);
                    sumBlue += qBlue(pixel);
                    sumAlpha += qAlpha(pixel);
                }

                for (int x = 0; x < width; ++x)
                {
                    buffer[static_cast<std::size_t>(x)] = averageOf(sumRed, sumGreen, sumBlue, sumAlpha, span, reciprocal);

                    // 窗口右移一格：去掉最左那个像素、加上右边新进来的那个
                    const auto leaving  = line[std::clamp(x - radius, 0, width - 1)];
                    const auto entering = line[std::clamp(x + radius + 1, 0, width - 1)];
                    sumRed += qRed(entering) - qRed(leaving);
                    sumGreen += qGreen(entering) - qGreen(leaving);
                    sumBlue += qBlue(entering) - qBlue(leaving);
                    sumAlpha += qAlpha(entering) - qAlpha(leaving);
                }

                std::copy(buffer.begin(), buffer.end(), line);
            }
        }

        /// 沿列滑一遍窗口：与行那一路同一套算法，只是跨行取
        void blurColumns(QImage &image, const int radius)
        {
            const auto height = image.height();
            const auto span   = 2 * radius + 1;
            const auto reciprocal = reciprocalFor(span);
            auto       buffer = std::vector<QRgb>(static_cast<std::size_t>(height));

            for (int x = 0; x < image.width(); ++x)
            {
                const auto pixelAt = [&image, x](const int y) { return reinterpret_cast<const QRgb *>(image.constScanLine(y))[x]; };

                qint64 sumRed   = 0;
                qint64 sumGreen = 0;
                qint64 sumBlue  = 0;
                qint64 sumAlpha = 0;
                for (int offset = -radius; offset <= radius; ++offset)
                {
                    const auto pixel = pixelAt(std::clamp(offset, 0, height - 1));
                    sumRed += qRed(pixel);
                    sumGreen += qGreen(pixel);
                    sumBlue += qBlue(pixel);
                    sumAlpha += qAlpha(pixel);
                }

                for (int y = 0; y < height; ++y)
                {
                    buffer[static_cast<std::size_t>(y)] = averageOf(sumRed, sumGreen, sumBlue, sumAlpha, span, reciprocal);

                    const auto leaving  = pixelAt(std::clamp(y - radius, 0, height - 1));
                    const auto entering = pixelAt(std::clamp(y + radius + 1, 0, height - 1));
                    sumRed += qRed(entering) - qRed(leaving);
                    sumGreen += qGreen(entering) - qGreen(leaving);
                    sumBlue += qBlue(entering) - qBlue(leaving);
                    sumAlpha += qAlpha(entering) - qAlpha(leaving);
                }

                for (int y = 0; y < height; ++y)
                {
                    reinterpret_cast<QRgb *>(image.scanLine(y))[x] = buffer[static_cast<std::size_t>(y)];
                }
            }
        }
    } // namespace

    QImage boxBlurred(const QImage &source, const int radius)
    {
        if (source.isNull() || radius <= 0)
        {
            return source;
        }

        auto image = source.convertToFormat(QImage::Format_ARGB32);
        for (int pass = 0; pass < kBlurPasses; ++pass)
        {
            blurRows(image, radius);
            blurColumns(image, radius);
        }
        return image;
    }
} // namespace GyanisScribe::Core
