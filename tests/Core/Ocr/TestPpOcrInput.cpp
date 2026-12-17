#include "Core/Ocr/PpOcrInput.h"

#include <QImage>
#include <QRect>

#include <gtest/gtest.h>

#include <vector>

namespace Core = GyanisScribe::Core;

/// 输入构造器没有共享状态，空 fixture 只为按组聚合用例
class PpOcrInputFixture : public ::testing::Test
{
};

TEST_F(PpOcrInputFixture, DetInputResizesLongSideAndPadsToMultipleOf32)
{
    QImage image(100, 50, QImage::Format_RGB32); image.fill(qRgb(255, 255, 255));
    const auto input = Core::buildDetInput(image, 96);
    EXPECT_EQ(input.width, 96); EXPECT_EQ(input.height, 64);   // 96x48 -> 补到 64
    EXPECT_DOUBLE_EQ(input.scaleX, 0.96); EXPECT_DOUBLE_EQ(input.scaleY, 0.96);
    EXPECT_EQ(input.data.size(), 3u * 96u * 64u);
}
TEST_F(PpOcrInputFixture, DetInputUsesBgrAndPaddleNormalization)
{
    QImage image(32, 32, QImage::Format_RGB32); image.fill(qRgb(255, 0, 0)); // 纯红
    const auto input = Core::buildDetInput(image, 32);
    // 三通道按平面排开：三块等长的平面依次是 B、G、R，纯色图每块取首元素即可
    const auto planeSize = static_cast<size_t>(input.width) * static_cast<size_t>(input.height);
    EXPECT_NEAR(input.data[0], (0.0/255 - 0.485)/0.229, 1e-4);             // B
    EXPECT_NEAR(input.data[planeSize], (0.0/255 - 0.456)/0.224, 1e-4);     // G
    EXPECT_NEAR(input.data[planeSize * 2], (255.0/255 - 0.406)/0.225, 1e-4); // R
}
TEST_F(PpOcrInputFixture, RecInputTargetsHeight48AndClampsWidth)
{
    QImage wide(5000, 30, QImage::Format_RGB32); wide.fill(Qt::white);
    EXPECT_EQ(Core::buildRecInput(wide).width, 2400);
    QImage normal(100, 30, QImage::Format_RGB32); normal.fill(Qt::white);
    const auto rec = Core::buildRecInput(normal);
    EXPECT_EQ(rec.height, 48); EXPECT_EQ(rec.width, 160);       // round(48*100/30)
    QImage narrow(10, 48, QImage::Format_RGB32); narrow.fill(Qt::white);
    EXPECT_EQ(Core::buildRecInput(narrow).width, 16);           // 下限夹取
}

namespace
{
    /// 造一张每个像素都不同的彩色图，用来核对取区域的结果与先复制再缩放完全一致
    QImage makePatternedImage(const int width, const int height, const QImage::Format format)
    {
        QImage image(width, height, format);
        for (int y = 0; y < height; ++y)
        {
            for (int x = 0; x < width; ++x)
            {
                image.setPixel(x, y, qRgb((x * 3 + y) % 256, (x + y * 5) % 256, (x * y) % 256));
            }
        }
        return image;
    }
} // namespace

TEST_F(PpOcrInputFixture, RecInputFromRegionMatchesBuildingFromCopiedCrop)
{
    const QImage image = makePatternedImage(400, 200, QImage::Format_RGB32);
    const QRect region(37, 21, 180, 53);

    Core::PpOcrTensor fromRegion;
    ASSERT_TRUE(Core::buildRecInputFromRegion(image, region, fromRegion));
    const Core::PpOcrTensor reference = Core::buildRecInput(image.copy(region));
    ASSERT_EQ(fromRegion.width, reference.width);
    ASSERT_EQ(fromRegion.height, reference.height);
    EXPECT_DOUBLE_EQ(fromRegion.scaleX, reference.scaleX);
    EXPECT_DOUBLE_EQ(fromRegion.scaleY, reference.scaleY);
    ASSERT_EQ(fromRegion.data.size(), reference.data.size());
    for (size_t i = 0; i < reference.data.size(); ++i)
    {
        EXPECT_NEAR(fromRegion.data[i], reference.data[i], 1e-6F) << "元素 " << i;
    }
}

TEST_F(PpOcrInputFixture, RecInputFromRegionConvertsNonRgb32FormatsLikeCopiedCrop)
{
    const QRect region(11, 7, 90, 31);
    for (const QImage::Format format: {QImage::Format_ARGB32_Premultiplied, QImage::Format_RGBA8888, QImage::Format_Grayscale8})
    {
        const QImage image = makePatternedImage(140, 60, format);
        Core::PpOcrTensor fromRegion;
        ASSERT_TRUE(Core::buildRecInputFromRegion(image, region, fromRegion)) << static_cast<int>(format);
        const Core::PpOcrTensor reference = Core::buildRecInput(image.copy(region));
        ASSERT_EQ(fromRegion.width, reference.width);
        ASSERT_EQ(fromRegion.height, reference.height);
        ASSERT_EQ(fromRegion.data.size(), reference.data.size());
        for (size_t i = 0; i < reference.data.size(); ++i)
        {
            EXPECT_NEAR(fromRegion.data[i], reference.data[i], 1e-5F) << "格式 " << static_cast<int>(format) << " 元素 " << i;
        }
    }
}

TEST_F(PpOcrInputFixture, RecInputFromRegionReusesBufferAcrossBoxes)
{
    const QImage image = makePatternedImage(600, 300, QImage::Format_RGB32);
    Core::PpOcrTensor input;

    ASSERT_TRUE(Core::buildRecInputFromRegion(image, QRect(0, 0, 420, 60), input)); // 420x60 -> 宽 336
    const int widestWidth = input.width;
    const auto widestSize = input.data.size();
    const float *const widestStorage = input.data.data();
    ASSERT_GT(widestWidth, 0);

    ASSERT_TRUE(Core::buildRecInputFromRegion(image, QRect(30, 80, 90, 45), input)); // 更小的框
    EXPECT_LT(input.width, widestWidth);
    EXPECT_LT(input.data.size(), widestSize);
    EXPECT_EQ(input.data.data(), widestStorage) << "更小的框不该重新分配识别输入缓冲";

    ASSERT_TRUE(Core::buildRecInputFromRegion(image, QRect(0, 0, 420, 60), input)); // 回到最宽
    EXPECT_EQ(input.width, widestWidth);
    EXPECT_EQ(input.data.size(), widestSize);
    EXPECT_EQ(input.data.data(), widestStorage) << "容量够的框不该重新分配识别输入缓冲";
}

TEST_F(PpOcrInputFixture, RecInputFromRegionRejectsInvalidRegionAndClearsPreviousInput)
{
    const QImage image = makePatternedImage(120, 80, QImage::Format_RGB32);
    Core::PpOcrTensor input;
    ASSERT_TRUE(Core::buildRecInputFromRegion(image, QRect(0, 0, 60, 30), input));
    ASSERT_FALSE(input.data.empty());

    const std::vector<QRect> invalid{QRect(), QRect(-1, 0, 10, 10), QRect(100, 0, 30, 10), QRect(0, 60, 10, 30), QRect(0, 0, 121, 10)};
    for (const QRect &region: invalid)
    {
        Core::PpOcrTensor fresh;
        ASSERT_TRUE(Core::buildRecInputFromRegion(image, QRect(0, 0, 60, 30), fresh));
        EXPECT_FALSE(Core::buildRecInputFromRegion(image, region, fresh)) << region.x() << "," << region.y() << " " << region.width() << "x" << region.height();
        EXPECT_TRUE(fresh.data.empty());
        EXPECT_EQ(fresh.width, 0);
        EXPECT_EQ(fresh.height, 0);
    }

    Core::PpOcrTensor nullImageInput;
    EXPECT_FALSE(Core::buildRecInputFromRegion(QImage(), QRect(0, 0, 10, 10), nullImageInput));
    EXPECT_TRUE(nullImageInput.data.empty());
}
