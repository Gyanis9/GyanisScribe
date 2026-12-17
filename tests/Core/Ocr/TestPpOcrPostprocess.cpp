#include "Core/Ocr/PpOcrPostprocess.h"

#include <QRect>

#include <gtest/gtest.h>

#include <vector>

namespace Core = GyanisScribe::Core;

namespace
{
    /// 把概率图上以 x、y 为左上角的一块矩形区域填成固定值
    void fillBlock(std::vector<float> &map, const int width, const int x, const int y, const int w, const int h, const float value)
    {
        for (int row = y; row < y + h; ++row)
        {
            for (int column = x; column < x + w; ++column)
            {
                map[static_cast<size_t>(row) * static_cast<size_t>(width) + static_cast<size_t>(column)] = value;
            }
        }
    }

    /// 把一个时间步上指定类别的分数抬成峰值，同一步其余类别保持为 0
    void setPeak(std::vector<float> &logits, const int timeSteps, const int classes, const int step, const int classIndex, const float value)
    {
        ASSERT_LT(step, timeSteps);
        logits[static_cast<size_t>(step) * static_cast<size_t>(classes) + static_cast<size_t>(classIndex)] = value;
    }
} // namespace

/// 后处理都是无状态函数，空 fixture 只为按组聚合用例
class PpOcrPostprocessFixture : public ::testing::Test
{
};

TEST_F(PpOcrPostprocessFixture, ExtractsTwoBoxesInReadingOrder)
{
    std::vector<float> map(40 * 24, 0.0F);
    fillBlock(map, 40, 4, 4, 6, 4, 0.9F);
    fillBlock(map, 40, 20, 14, 6, 4, 0.9F);
    const auto boxes = Core::extractTextBoxes(map.data(), 40, 24);
    ASSERT_EQ(boxes.size(), 2);
    EXPECT_EQ(boxes[0].rect, QRect(2, 2, 10, 8)); // 外扩 max(2, round(0.2*4))=2
    EXPECT_EQ(boxes[1].rect, QRect(18, 12, 10, 8));
    EXPECT_NEAR(boxes[0].score, 0.9F, 1e-4F);
}

TEST_F(PpOcrPostprocessFixture, DropsTinyAndLowScoreBlocksAndClampsToImage)
{
    std::vector<float> map(20 * 20, 0.0F);
    map[5 * 20 + 5] = 0.9F;                 // 面积 1
    fillBlock(map, 20, 10, 10, 3, 3, 0.4F); // 低分
    fillBlock(map, 20, 0, 0, 4, 4, 0.9F);   // 贴边
    const auto boxes = Core::extractTextBoxes(map.data(), 20, 20);
    ASSERT_EQ(boxes.size(), 1);
    EXPECT_EQ(boxes[0].rect, QRect(0, 0, 6, 6)); // 外扩 2 后夹回 0..19
}

TEST_F(PpOcrPostprocessFixture, DropsComponentsThinnerThanThreePixels)
{
    std::vector<float> map(12 * 8, 0.0F);
    fillBlock(map, 12, 3, 3, 3, 1, 0.9F); // 面积与分数都够，但高只有 1 像素
    const auto boxes = Core::extractTextBoxes(map.data(), 12, 8);
    EXPECT_TRUE(boxes.isEmpty()) << "1×3 的细条被当成了文本行";
}

TEST_F(PpOcrPostprocessFixture, DecodesCtcWithRepeatsAndBlank)
{
    const QStringList dict{"a", "b", "c"};
    std::vector<float> logits(6 * 4, 0.0F); // blank 加 3 个字符
    setPeak(logits, 6, 4, 0, 1, 0.9F); setPeak(logits, 6, 4, 1, 1, 0.9F);
    setPeak(logits, 6, 4, 2, 0, 0.9F); setPeak(logits, 6, 4, 3, 2, 0.8F);
    setPeak(logits, 6, 4, 4, 3, 0.7F); setPeak(logits, 6, 4, 5, 0, 0.9F);
    const auto decoded = Core::decodeCtc(logits.data(), 6, 4, dict);
    EXPECT_EQ(decoded.text, QStringLiteral("abc"));
    EXPECT_NEAR(decoded.confidence, 0.8, 1e-6);
}

TEST_F(PpOcrPostprocessFixture, DecodesAllBlankToEmptyText)
{
    const QStringList dict{"a"};
    std::vector<float> logits(4 * 2, 0.0F); // 每步 blank 最高
    for (int t = 0; t < 4; ++t) { logits[t * 2] = 0.9F; }
    const auto decoded = Core::decodeCtc(logits.data(), 4, 2, dict);
    EXPECT_TRUE(decoded.text.isEmpty()); EXPECT_DOUBLE_EQ(decoded.confidence, 0.0);
}

TEST_F(PpOcrPostprocessFixture, DecodesTheTrailingSpaceClassAsSpace)
{
    const QStringList dict{"a"}; // 类 0=blank, 1='a', 2=use_space_char 空格
    std::vector<float> logits(3 * 3, 0.0F);
    setPeak(logits, 3, 3, 0, 1, 0.9F); setPeak(logits, 3, 3, 1, 2, 0.9F);
    setPeak(logits, 3, 3, 2, 1, 0.9F);
    const auto decoded = Core::decodeCtc(logits.data(), 3, 3, dict);
    EXPECT_EQ(decoded.text, QStringLiteral("a a"));
}

TEST_F(PpOcrPostprocessFixture, JoinsTransitivelyOverlappingBoxesIntoSortedRow)
{
    // 高框同时压住左上与右上的矮框：两个矮框彼此不重叠，仍属同一行，并按左边界排序
    std::vector<float> map(60 * 48, 0.0F);
    fillBlock(map, 60, 24, 4, 6, 18, 0.9F);  // 高框，顶 4 底 21
    fillBlock(map, 60, 44, 5, 6, 5, 0.9F);   // 右上矮框，顶 5 底 9
    fillBlock(map, 60, 4, 14, 6, 5, 0.9F);   // 左下矮框，顶 14 底 18
    fillBlock(map, 60, 4, 38, 6, 4, 0.9F);   // 隔开的下一行

    const auto boxes = Core::extractTextBoxes(map.data(), 60, 48);
    ASSERT_EQ(boxes.size(), 4);
    EXPECT_EQ(boxes[0].rect, QRect(2, 12, 10, 9));   // 同一行先按左边界排
    EXPECT_EQ(boxes[1].rect, QRect(22, 2, 10, 22));
    EXPECT_EQ(boxes[2].rect, QRect(42, 3, 10, 9));
    EXPECT_EQ(boxes[3].rect, QRect(2, 36, 10, 8));   // 下一行仍在最后
}

TEST_F(PpOcrPostprocessFixture, KeepsNormallySeparatedBoxesInDifferentRows)
{
    // 回归：行分组不能把不同高度的普通两行并到一起
    std::vector<float> map(40 * 40, 0.0F);
    fillBlock(map, 40, 4, 4, 6, 5, 0.9F);   // 顶 4 底 8 -> 框 y 2..10
    fillBlock(map, 40, 20, 4, 6, 5, 0.9F);  // 同一行右侧
    fillBlock(map, 40, 4, 24, 6, 5, 0.9F);  // 顶 24 底 28 -> 框 y 22..30

    const auto boxes = Core::extractTextBoxes(map.data(), 40, 40);
    ASSERT_EQ(boxes.size(), 3);
    EXPECT_EQ(boxes[0].rect, QRect(2, 2, 10, 9));
    EXPECT_EQ(boxes[1].rect, QRect(18, 2, 10, 9));
    EXPECT_EQ(boxes[2].rect, QRect(2, 22, 10, 9));
}

TEST_F(PpOcrPostprocessFixture, DecodesManyGlyphsAcrossWideClassTable)
{
    // 真模型字表 18708 条、时间步数百：拆块拼接的结果必须和逐字追加一致
    constexpr int kClasses = 500;
    constexpr int kSteps   = 60;
    QStringList dict;
    for (int index = 0; index < kClasses - 2; ++index)
    {
        dict.append(QStringLiteral("字") + QString::number(index));
    }
    std::vector<float> logits(static_cast<size_t>(kSteps) * static_cast<size_t>(kClasses), 0.0F);
    QString expected;
    double confidenceSum = 0.0;
    int kept = 0;
    for (int step = 0; step < kSteps; ++step)
    {
        const int glyphClass = 1 + (step * 7) % (kClasses - 2); // 每步不同字，避开重复合并
        const float peak     = 0.5F + 0.005F * static_cast<float>(step);
        setPeak(logits, kSteps, kClasses, step, glyphClass, peak);
        expected += dict.at(glyphClass - 1);
        confidenceSum += peak;
        ++kept;
        if (step % 10 == 9)
        {
            setPeak(logits, kSteps, kClasses, step, kClasses - 1, 0.95F); // 空格类覆盖该步
            expected.chop(dict.at(glyphClass - 1).size());
            expected += QLatin1Char(' ');
            confidenceSum -= peak;
            confidenceSum += 0.95F;
        }
    }
    const auto decoded = Core::decodeCtc(logits.data(), kSteps, kClasses, dict);
    EXPECT_EQ(decoded.text, expected);
    EXPECT_NEAR(decoded.confidence, confidenceSum / kept, 1e-5);
}

TEST_F(PpOcrPostprocessFixture, TieOnTopScoreKeepsEarlierClass)
{
    const QStringList dict{"a", "b"};
    std::vector<float> logits(2 * 4, 0.0F);
    logits[0 * 4 + 2] = 0.8F; logits[0 * 4 + 1] = 0.8F; // 类 1 与类 2 平分，取较早的 'a'
    logits[1 * 4 + 3] = 0.7F;                           // 空格
    const auto decoded = Core::decodeCtc(logits.data(), 2, 4, dict);
    EXPECT_EQ(decoded.text, QStringLiteral("a "));
}
