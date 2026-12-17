#include "Core/Ocr/PpOcrInput.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace GyanisScribe::Core
{
    namespace
    {
        // 检测的归一化系数按 B、G、R 的平面顺序排列。PaddleOCR 的检测模型用 ImageNet 统计量训练，
        // 训练时喂进网络的是 cv2 读出的 BGR 图，所以 0.485 这一项对应 B 通道而不是 R 通道
        constexpr std::array<float, 3> kDetMean = {0.485F, 0.456F, 0.406F};
        constexpr std::array<float, 3> kDetStd  = {0.229F, 0.224F, 0.225F};

        // 识别模型把像素线性映射到 [-1, 1]，等价于均值与标准差都取 0.5
        constexpr std::array<float, 3> kRecMean = {0.5F, 0.5F, 0.5F};
        constexpr std::array<float, 3> kRecStd  = {0.5F, 0.5F, 0.5F};

        constexpr int kRecMinWidth = 16;

        int roundUp(const int value, const int multiple) noexcept
        {
            return (value + multiple - 1) / multiple * multiple;
        }

        /**
         * @brief 判断像素能否直接按 QRgb 解读
         * @details RGB32 与 ARGB32 在内存里就是本机字节序的 0xAARRGGBB，可以直接按 QRgb 取色。
         * 预乘格式的颜色已经乘过 alpha，直接取通道会偏暗；RGBX8888/RGBA8888 是字节序排列，通道位置相反。
         * 这些格式都得先经 convertToFormat(RGB32) 还原成不透明 RGB 再读
         * @param format 图像格式
         * @return 可按 QRgb 直接读取时为 true
         */
        bool isQrgb32Format(const QImage::Format format) noexcept
        {
            return format == QImage::Format_RGB32 || format == QImage::Format_ARGB32;
        }

        /**
         * @brief 把任意图像转成可按 QRgb 直接读取的图，已经是目标格式时不做转换
         * @param image 源图
         * @return 与源图共享数据的 RGB32/ARGB32 图
         */
        QImage ensureQrgb32(const QImage &image)
        {
            return isQrgb32Format(image.format()) ? image : image.convertToFormat(QImage::Format_RGB32);
        }

        /**
         * @brief 把 QRgb 布局的图拆成三个通道平面并归一化，结果写进调用方提供的张量以复用缓冲区
         * @param rgb 已可按 QRgb 直接读取的图
         * @param mean 三个通道的均值，按 B、G、R 顺序
         * @param stdDev 三个通道的标准差，按 B、G、R 顺序
         * @param scaleX 原图到这里的横向比例
         * @param scaleY 原图到这里的纵向比例
         * @param tensor 输出张量；仅 resize 已有 data，不重新分配已够用的容量
         * @return rgb 为空时返回 false 并清空 tensor
         */
        bool fillPlanarTensor(const QImage &rgb, const std::array<float, 3> &mean, const std::array<float, 3> &stdDev, const double scaleX, const double scaleY,
                              PpOcrTensor &tensor)
        {
            if (rgb.isNull() || rgb.width() <= 0 || rgb.height() <= 0)
            {
                tensor = {};
                return false;
            }

            const auto width     = static_cast<size_t>(rgb.width());
            const auto height    = static_cast<size_t>(rgb.height());
            const auto planeSize = width * height;
            tensor.width         = rgb.width();
            tensor.height        = rgb.height();
            tensor.scaleX        = scaleX;
            tensor.scaleY        = scaleY;
            tensor.data.resize(planeSize * 3U);

            float       *bluePlane  = tensor.data.data();
            float       *greenPlane = bluePlane + planeSize;
            float       *redPlane   = greenPlane + planeSize;
            for (size_t y = 0; y < height; ++y)
            {
                const auto  *line      = reinterpret_cast<const QRgb *>(rgb.constScanLine(static_cast<int>(y)));
                const size_t rowOffset = y * width;
                for (size_t x = 0; x < width; ++x)
                {
                    const QRgb pixel      = line[x];
                    const auto index      = rowOffset + x;
                    bluePlane[index]      = (qBlue(pixel) / 255.0F - mean[0]) / stdDev[0];
                    greenPlane[index]     = (qGreen(pixel) / 255.0F - mean[1]) / stdDev[1];
                    redPlane[index]       = (qRed(pixel) / 255.0F - mean[2]) / stdDev[2];
                }
            }
            return true;
        }

        /**
         * @brief 把一张行文本图缩放到识别网络的固定高度并写入张量
         * @param region 已经裁好的行文本图，可以是只读视图
         * @param height 目标高度
         * @param maxWidth 宽度上限
         * @param tensor 输出张量，容量够用时不重新分配
         * @return region 为空或缩放失败时返回 false 并清空 tensor
         */
        bool fillRecInput(const QImage &region, const int height, const int maxWidth, PpOcrTensor &tensor)
        {
            if (region.isNull() || region.width() <= 0 || region.height() <= 0 || height <= 0)
            {
                tensor = {};
                return false;
            }

            const double aspectWidth = static_cast<double>(height) * static_cast<double>(region.width()) / static_cast<double>(region.height());
            const int    upperBound   = std::max(maxWidth, kRecMinWidth);
            const int    resizedWidth = std::clamp(static_cast<int>(std::lround(aspectWidth)), kRecMinWidth, upperBound);

            // smoothScaled 对 RGB32/ARGB32 系列保持原格式，此时不必再整幅转换一遍
            const QImage scaled = region.scaled(resizedWidth, height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            const QImage rgb    = ensureQrgb32(scaled);
            return fillPlanarTensor(rgb, kRecMean, kRecStd,
                                    static_cast<double>(resizedWidth) / static_cast<double>(region.width()),
                                    static_cast<double>(height) / static_cast<double>(region.height()), tensor);
        }
    } // namespace

    PpOcrTensor buildDetInput(const QImage &image, const int maxSide)
    {
        if (image.isNull())
        {
            return {};
        }

        const int    longestSide   = std::max(image.width(), image.height());
        const double scale         = longestSide > maxSide ? static_cast<double>(maxSide) / static_cast<double>(longestSide) : 1.0;
        const int    resizedWidth  = std::max(1, static_cast<int>(std::lround(static_cast<double>(image.width()) * scale)));
        const int    resizedHeight = std::max(1, static_cast<int>(std::lround(static_cast<double>(image.height()) * scale)));

        const QImage resized = ensureQrgb32(image.scaled(resizedWidth, resizedHeight, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));

        // 先补成黑色像素再统一归一化，与训练时的预处理顺序一致；只补右侧与下缘，左上角原点不动
        QImage canvas(roundUp(resizedWidth, kPpOcrDetMultiple), roundUp(resizedHeight, kPpOcrDetMultiple), QImage::Format_RGB32);
        canvas.fill(qRgb(0, 0, 0));
        for (int y = 0; y < resizedHeight; ++y)
        {
            std::memcpy(canvas.scanLine(y), resized.constScanLine(y), static_cast<size_t>(resizedWidth) * sizeof(QRgb));
        }

        PpOcrTensor tensor;
        fillPlanarTensor(canvas, kDetMean, kDetStd,
                         static_cast<double>(resizedWidth) / static_cast<double>(image.width()),
                         static_cast<double>(resizedHeight) / static_cast<double>(image.height()), tensor);
        return tensor;
    }

    PpOcrTensor buildRecInput(const QImage &crop, const int height, const int maxWidth)
    {
        PpOcrTensor tensor;
        if (!crop.isNull())
        {
            fillRecInput(crop, height, maxWidth, tensor);
        }
        return tensor;
    }

    bool buildRecInputFromRegion(const QImage &image, const QRect &region, PpOcrTensor &input, const int height, const int maxWidth)
    {
        if (image.isNull() || region.isEmpty() || !image.rect().contains(region))
        {
            input = {};
            return false;
        }

        // RGB32/ARGB32 可以借只读视图直接读原图内存，省掉一次整块裁剪拷贝；视图只在本函数内存活。
        // 其它格式（含带色表的索引图）仍走拷贝，色表跟着拷贝走才不会丢
        if (isQrgb32Format(image.format()))
        {
            constexpr qsizetype kBytesPerPixel = 4;
            const uchar *origin = image.constScanLine(region.top()) + region.left() * kBytesPerPixel;
            const QImage view(origin, region.width(), region.height(), image.bytesPerLine(), image.format());
            return fillRecInput(view, height, maxWidth, input);
        }
        return fillRecInput(image.copy(region), height, maxWidth, input);
    }

} // namespace GyanisScribe::Core
