#include "Core/Rewind/FrameRingBuffer.h"

#include <QColor>
#include <QImage>

#include <gtest/gtest.h>

#include <unordered_set>
#include <vector>

using GyanisScribe::Core::FrameRingBuffer;
using GyanisScribe::Core::RewindFrameSample;

namespace
{
    RewindFrameSample makeSample(const quint64 id, const qint64 monotonicMs, const int bytes)
    {
        RewindFrameSample sample;
        sample.id            = id;
        sample.monotonicMs   = monotonicMs;
        sample.capturedAt    = QDateTime::currentDateTime();
        sample.encodedPixels = QByteArray(bytes, 'x');
        sample.thumbnail     = QImage(2, 2, QImage::Format_ARGB32_Premultiplied);
        sample.thumbnail.fill(Qt::red);
        sample.logicalSize       = QSize(100, 50);
        sample.devicePixelRatio  = 2.0;
        sample.screenName        = QStringLiteral("FakeScreen-1");
        sample.screenLogicalRect = QRect(0, 0, 100, 50);
        return sample;
    }
} // namespace

/**
 * @brief 钉住追加后能按样本号取回，且视图快照与读数同步增长
 */
TEST(FrameRingBuffer, AppendsAndFindsById)
{
    FrameRingBuffer buffer(10, 5, 1);
    ASSERT_TRUE(buffer.append(makeSample(1, 0, 10)).has_value());
    ASSERT_TRUE(buffer.append(makeSample(2, 200, 10)).has_value());

    EXPECT_EQ(buffer.stats().sampleCount, 2);
    EXPECT_TRUE(buffer.sampleById(1).has_value());
    EXPECT_FALSE(buffer.sampleById(99).has_value());
    EXPECT_EQ(buffer.views().size(), 2U);
}

/**
 * @brief 钉住时间跨度超过时长上限时从最旧一端淘汰，后到的帧保留
 */
TEST(FrameRingBuffer, EvictsByTime)
{
    FrameRingBuffer buffer(5, 5, 1);
    ASSERT_TRUE(buffer.append(makeSample(1, 0, 10)).has_value());
    ASSERT_TRUE(buffer.append(makeSample(2, 2000, 10)).has_value());
    ASSERT_TRUE(buffer.append(makeSample(3, 6000, 10)).has_value());

    EXPECT_EQ(buffer.stats().sampleCount, 2);
    EXPECT_FALSE(buffer.sampleById(1).has_value());
    EXPECT_TRUE(buffer.sampleById(3).has_value());
}

/**
 * @brief 钉住唯一编码字节超出预算时淘汰最旧的帧
 */
TEST(FrameRingBuffer, EvictsByBytes)
{
    FrameRingBuffer buffer(10, 5, 1);
    ASSERT_TRUE(buffer.append(makeSample(1, 0, 600 * 1024)).has_value());
    ASSERT_TRUE(buffer.append(makeSample(2, 200, 600 * 1024)).has_value());

    EXPECT_EQ(buffer.stats().sampleCount, 1);
    EXPECT_TRUE(buffer.sampleById(2).has_value());
}

/**
 * @brief 钉住未变化帧共用同一份编码字节时只按一份记账
 */
TEST(FrameRingBuffer, SharedEncodedBytesCountOnce)
{
    FrameRingBuffer  buffer(10, 5, 1);
    const QByteArray shared(6, 'x');

    auto first           = makeSample(1, 0, 0);
    auto second          = makeSample(2, 200, 0);
    first.encodedPixels  = shared;
    second.encodedPixels = shared;

    ASSERT_TRUE(buffer.append(first).has_value());
    ASSERT_TRUE(buffer.append(second).has_value());
    EXPECT_EQ(buffer.stats().uniquePixelBytes, 6);
    EXPECT_EQ(buffer.stats().sampleCount, 2);
}

/**
 * @brief 钉住单帧本身就超预算时拒绝追加，缓冲保持为空
 */
TEST(FrameRingBuffer, SingleOversizedFrameIsRejected)
{
    FrameRingBuffer buffer(10, 5, 1);
    const auto      result = buffer.append(makeSample(1, 0, 2 * 1024 * 1024));
    EXPECT_FALSE(result.has_value());
    EXPECT_EQ(buffer.stats().sampleCount, 0);
}

/**
 * @brief 钉住缩略图把单帧顶超预算时整帧拒收，已有历史一帧不丢
 * @details 旧实现先收下再淘汰旧帧、最后撤回新帧，结果串起之前的历史被清空。
 */
TEST(FrameRingBuffer, ThumbnailOversizedFrameIsRejectedWithoutDroppingHistory)
{
    FrameRingBuffer buffer(10, 5, 1);
    ASSERT_TRUE(buffer.append(makeSample(1, 0, 10)).has_value());

    auto huge = makeSample(2, 200, 600 * 1024);
    huge.thumbnail = QImage(512, 512, QImage::Format_ARGB32_Premultiplied);
    huge.thumbnail.fill(Qt::red);
    ASSERT_GT(static_cast<qint64>(huge.thumbnail.sizeInBytes()) + 600 * 1024, 1024 * 1024);

    const auto result = buffer.append(huge);
    EXPECT_FALSE(result.has_value()) << "像素加缩略图已超预算，单帧该被拒收";
    EXPECT_EQ(buffer.stats().sampleCount, 1) << "拒收新帧时把已有历史也挤掉了";
    EXPECT_TRUE(buffer.sampleById(1).has_value());
}

/**
 * @brief 钉住缩短时长上限后立即按新上限淘汰
 */
TEST(FrameRingBuffer, ReconfigureShorterDurationEvicts)
{
    FrameRingBuffer buffer(30, 5, 1);
    ASSERT_TRUE(buffer.append(makeSample(1, 0, 10)).has_value());
    ASSERT_TRUE(buffer.append(makeSample(2, 6000, 10)).has_value());

    buffer.reconfigure(5, 5, 1);
    EXPECT_EQ(buffer.stats().sampleCount, 1);
}

/**
 * @brief 钉住清空后样本与视图都为 0
 */
TEST(FrameRingBuffer, ClearDropsEverything)
{
    FrameRingBuffer buffer(10, 5, 1);
    ASSERT_TRUE(buffer.append(makeSample(1, 0, 10)).has_value());
    buffer.clear();
    EXPECT_EQ(buffer.stats().sampleCount, 0);
    EXPECT_EQ(buffer.stats().uniquePixelBytes, 0);
    EXPECT_EQ(buffer.stats().thumbnailBytes, 0);
    EXPECT_TRUE(buffer.views().empty());
}

/**
 * @brief 钉住隐式共享的 QImage 缩略图只按一份记账，最后一个共享样本离开才扣减
 * @details 心跳帧的缩略图是上一帧 QImage 的值拷贝，两块 QImage 不是同一对象但指着同一份像素。
 */
TEST(FrameRingBuffer, SharedThumbnailBytesCountOnce)
{
    FrameRingBuffer buffer(10, 5, 1);
    auto            first           = makeSample(1, 0, 16);
    first.thumbnail                 = QImage(8, 8, QImage::Format_ARGB32_Premultiplied);
    first.thumbnail.fill(Qt::red);
    auto second           = makeSample(2, 100, 16);
    second.thumbnail      = first.thumbnail;
    const qint64 thumbSize = first.thumbnail.sizeInBytes();
    ASSERT_GT(thumbSize, 0);
    ASSERT_NE(first.thumbnail.constBits(), nullptr);
    EXPECT_EQ(second.thumbnail.constBits(), first.thumbnail.constBits()) << "前提：两个 QImage 共享同一块像素";

    ASSERT_TRUE(buffer.append(first).has_value());
    ASSERT_TRUE(buffer.append(second).has_value());
    auto stats = buffer.stats();
    EXPECT_EQ(stats.sampleCount, 2);
    EXPECT_EQ(stats.thumbnailBytes, thumbSize) << "共享缩略图被按两份记了";
    EXPECT_EQ(stats.uniquePixelBytes, 32) << "两份编码像素各自独立，应各记一份";

    // 时间窗缩到 0 只会挤掉最旧的第一帧（至少留一帧）；第二帧仍引用同一张缩略图，字节数不能提前扣掉
    buffer.reconfigure(0, 5, 1);
    stats = buffer.stats();
    EXPECT_FALSE(buffer.sampleById(1).has_value());
    ASSERT_TRUE(buffer.sampleById(2).has_value());
    EXPECT_EQ(stats.sampleCount, 1);
    EXPECT_EQ(stats.thumbnailBytes, thumbSize);
    EXPECT_EQ(stats.uniquePixelBytes, 16);

    buffer.clear();
    stats = buffer.stats();
    EXPECT_EQ(stats.sampleCount, 0);
    EXPECT_EQ(stats.thumbnailBytes, 0);
    EXPECT_EQ(stats.uniquePixelBytes, 0);
}

/**
 * @brief 300 样本混合共享与淘汰时，运行总量始终等于对在库样本重新去重算出的字节数
 * @details 编码像素每 4 帧换一份新数据，缩略图每 5 帧换一张新图，其余帧与更早的帧共享；
 *          预算 1 MB 放不下 75 份 16 KiB 编码像素和 60 张 64 B 缩略图，会同时触发字节淘汰，
 *          每 100 ms 一帧也会让早期帧被时长上限淘汰。
 */
TEST(FrameRingBuffer, ThreeHundredSamplesTrackSharedBytesThroughEviction)
{
    constexpr int kSampleCount = 300;
    constexpr int kPixelBytes  = 16 * 1024;
    FrameRingBuffer buffer(30, 10, 1);
    std::vector<QByteArray> uniqueEncoded;
    std::vector<QImage>     uniqueThumbnails;
    QByteArray              currentEncoded;
    QImage                  currentThumbnail;

    for (int i = 0; i < kSampleCount; ++i)
    {
        RewindFrameSample sample;
        sample.id          = static_cast<quint64>(i + 1);
        sample.monotonicMs = static_cast<qint64>(i) * 100;
        if (i % 4 == 0)
        {
            currentEncoded = QByteArray(kPixelBytes, static_cast<char>('a' + (i % 26)));
            uniqueEncoded.push_back(currentEncoded);
        }
        if (i % 5 == 0)
        {
            currentThumbnail = QImage(4, 4, QImage::Format_ARGB32_Premultiplied);
            currentThumbnail.fill(QColor::fromHsv((i * 37) % 360, 200, 200));
            uniqueThumbnails.push_back(currentThumbnail);
        }
        sample.encodedPixels = currentEncoded;
        sample.thumbnail     = currentThumbnail;

        ASSERT_TRUE(buffer.append(sample).has_value()) << "样本 " << i;

        // 用 sampleById 逐帧取出在库样本，独立重算去重字节数，与 stats() 的运行总量对照
        qint64               expectedEncoded  = 0;
        qint64               expectedThumb    = 0;
        qint64               oldestMonotonic  = -1;
        qint64               newestMonotonic  = -1;
        int                  missingInIteration = 0;
        std::unordered_set<const void *> seenEncoded;
        std::unordered_set<const void *> seenThumb;
        for (int id = 1; id <= i + 1; ++id)
        {
            const auto live = buffer.sampleById(static_cast<quint64>(id));
            if (!live)
            {
                ++missingInIteration;
                continue;
            }
            if (oldestMonotonic < 0)
            {
                oldestMonotonic = live->monotonicMs;
            }
            newestMonotonic = live->monotonicMs;
            if (seenEncoded.insert(live->encodedPixels.constData()).second)
            {
                expectedEncoded += live->encodedPixels.size();
            }
            if (seenThumb.insert(live->thumbnail.constBits()).second)
            {
                expectedThumb += live->thumbnail.sizeInBytes();
            }
        }

        const auto liveStats = buffer.stats();
        ASSERT_EQ(liveStats.sampleCount, (i + 1) - missingInIteration) << "样本 " << i;
        EXPECT_EQ(liveStats.uniquePixelBytes, expectedEncoded) << "样本 " << i;
        EXPECT_EQ(liveStats.thumbnailBytes, expectedThumb) << "样本 " << i;
        EXPECT_FALSE(liveStats.overBudget) << "样本 " << i;
        EXPECT_LE(newestMonotonic - oldestMonotonic, 30000) << "样本 " << i;
        // 每 4 帧一份 16 KiB：300 帧里最早的那些一定会被预算挤掉；缩略图共享也不能漏扣
        if (liveStats.sampleCount < i + 1)
        {
            EXPECT_FALSE(buffer.sampleById(1).has_value()) << "样本 " << i;
        }
        ASSERT_TRUE(buffer.sampleById(static_cast<quint64>(i + 1)).has_value());
        EXPECT_EQ(buffer.stats().sampleCount, liveStats.sampleCount);
    }

    const auto finalStats = buffer.stats();
    const int  evictedCount = kSampleCount - finalStats.sampleCount;
    EXPECT_GT(evictedCount, 0);
    EXPECT_LT(finalStats.sampleCount, kSampleCount);
    EXPECT_GT(finalStats.thumbnailBytes, 0);
    EXPECT_GT(finalStats.uniquePixelBytes, 0);
    // 每帧只在追加时记入一次、淘汰时解除一次；读 stats() 与查找样本都不再访问记账表
    EXPECT_EQ(buffer.accountingSampleVisitsForTesting(), static_cast<std::size_t>(kSampleCount + evictedCount));
    EXPECT_LE(buffer.accountingSampleVisitsForTesting(), static_cast<std::size_t>(2 * kSampleCount));

    buffer.clear();
    EXPECT_EQ(buffer.stats().sampleCount, 0);
    EXPECT_EQ(buffer.stats().uniquePixelBytes, 0);
    EXPECT_EQ(buffer.stats().thumbnailBytes, 0);
}
