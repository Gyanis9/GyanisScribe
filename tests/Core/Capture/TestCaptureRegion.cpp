// 捕获区域与刷新判定：种类决定区域，屏内到全局只加一次屏原点。

#include "Core/Capture/CaptureRegion.h"

#include <QPoint>
#include <QRect>
#include <QSize>

#include <gtest/gtest.h>

using GyanisScribe::Base::CapturedImage;
using GyanisScribe::Core::captureRegionFor;
using GyanisScribe::Core::CaptureKind;
using GyanisScribe::Core::refreshDispositionFor;
using GyanisScribe::Core::RefreshDisposition;
using GyanisScribe::Core::regionAfterCanvasCrop;
using GyanisScribe::Core::screenLocalRegion;

/**
 * @brief 钉住整屏不看帧里的区域、窗口截图才用它
 * @details 最大化的窗口截图与整屏截图同尺寸：按尺寸推断会把整屏区域换成窗口那块，
 *          窗口贴错位置、F5 也只能刷新一角。
 */
TEST(CaptureRegion, FullScreenIgnoresAWindowShapedLogicalRegion)
{
    CapturedImage image;
    image.logicalSize   = QSize{200, 100};
    image.logicalRegion = QRect{100, 100, 200, 100};

    EXPECT_EQ(captureRegionFor(CaptureKind::FullScreen, image, QRect{0, 0, 1920, 1080}), QRect(0, 0, 1920, 1080));
    EXPECT_EQ(captureRegionFor(CaptureKind::Window, image, QRect{0, 0, 1920, 1080}), QRect(100, 100, 200, 100));

    image.logicalRegion = {};
    EXPECT_TRUE(captureRegionFor(CaptureKind::Window, image, QRect{0, 0, 1920, 1080}).isNull()) << "没有区域的窗口截图不该造出区域";
}

/**
 * @brief 钉住副屏原点只加一次
 * @details 帧里的区域已经是屏内坐标；换算漏一次会落到主屏上，多加一次会跑到屏外。
 */
TEST(CaptureRegion, NonZeroScreenOriginIsAddedOnce)
{
    CapturedImage image;
    image.logicalRegion = QRect{50, 60, 200, 100};
    EXPECT_EQ(captureRegionFor(CaptureKind::InteractiveRegion, image, QRect{1920, 0, 1920, 1080}), QRect(1970, 60, 200, 100));
}

/**
 * @brief 钉住长图用交付帧的区域
 * @details 长截图交付的是拼接结果，区域记在帧上；这一格决定 F5 能不能判断「长图不可刷新」。
 */
TEST(CaptureRegion, LongCaptureUsesTheDeliveredRegion)
{
    CapturedImage image;
    image.logicalRegion = QRect{500, 100, 600, 5000};
    EXPECT_EQ(captureRegionFor(CaptureKind::LongCapture, image, QRect{0, 0, 1920, 1080}), QRect(500, 100, 600, 5000));
    EXPECT_EQ(captureRegionFor(CaptureKind::LongCapture, image, QRect{1920, 0, 1920, 1080}), QRect(2420, 100, 600, 5000));
}

/**
 * @brief 钉住空白画布没有区域
 * @details 白板不是屏上的任何一块；给它伪造一块区域会让窗口贴到桌面上某处，F5 也会抓回一块不相干的画面。
 */
TEST(CaptureRegion, BlankCanvasHasNoRegion)
{
    CapturedImage image;
    image.logicalRegion = QRect{10, 20, 200, 100};
    EXPECT_TRUE(captureRegionFor(CaptureKind::BlankCanvas, image, QRect{0, 0, 1920, 1080}).isNull());
}

/**
 * @brief 钉住整屏与尺寸对得上的区域都能刷新
 * @details 整屏的记账区域就是屏几何，与画布同尺寸时重抓整块屏拿回同一块。
 */
TEST(CaptureRegion, RefreshAllowsFullScreenAndMatchingRegion)
{
    const QSize screen{1920, 1080};
    EXPECT_EQ(refreshDispositionFor(CaptureKind::FullScreen, QRect{0, 0, 1920, 1080}, screen), RefreshDisposition::Allowed);
    EXPECT_EQ(refreshDispositionFor(CaptureKind::InteractiveRegion, QRect{100, 100, 200, 100}, QSize{200, 100}), RefreshDisposition::Allowed);
}

/**
 * @brief 钉住长图即使尺寸恰好对上也不许刷新
 * @details 长图的交付帧是拼接结果，重抓整块屏拿不回拼好的长图；放行会把用户的长图换成一块屏。
 */
TEST(CaptureRegion, RefreshRefusesLongEvenWithMatchingSize)
{
    EXPECT_EQ(refreshDispositionFor(CaptureKind::LongCapture, QRect{100, 100, 200, 100}, QSize{200, 100}), RefreshDisposition::LongCapture);
}

/**
 * @brief 钉住空区域与尺寸不一致各自被拒
 * @details 空区域没有可抓的地方；尺寸不一致说明画布已经换过，按旧区域重抓会错位。
 */
TEST(CaptureRegion, RefreshRefusesMissingOrMismatchedRegion)
{
    EXPECT_EQ(refreshDispositionFor(CaptureKind::InteractiveRegion, QRect{}, QSize{200, 100}), RefreshDisposition::MissingRegion);
    EXPECT_EQ(refreshDispositionFor(CaptureKind::InteractiveRegion, QRect{0, 0, 200, 100}, QSize{400, 200}), RefreshDisposition::SizeMismatch);
}

/**
 * @brief 钉住本地裁剪之后区域跟着缩到同一块
 * @details 局部矩形是画布坐标，加到全局区域原点上才是桌面坐标。
 */
TEST(CaptureRegion, RegionAfterCanvasCropMapsBackToGlobal)
{
    EXPECT_EQ(regionAfterCanvasCrop(QRect{2000, 100, 200, 100}, QRect{10, 20, 150, 80}), QRect(2010, 120, 150, 80));
}

/**
 * @brief 钉住源区域为空时裁剪后仍为空
 * @details 空白画布与没有区域的窗口截图本来就没有可记账的区域，裁剪不该凭空造一个。
 */
TEST(CaptureRegion, RegionAfterCanvasCropWithEmptySourceStaysEmpty)
{
    EXPECT_TRUE(regionAfterCanvasCrop(QRect{}, QRect{10, 20, 150, 80}).isNull());
}

/**
 * @brief 钉住屏内换算只减原点
 * @details 抓帧要屏内坐标；减错或不减会抓到主屏或屏外。
 */
TEST(CaptureRegion, ScreenLocalRegionSubtractsOrigin)
{
    EXPECT_EQ(screenLocalRegion(QRect{2000, 100, 200, 100}, QPoint{1920, 0}), QRect(80, 100, 200, 100));
    EXPECT_TRUE(screenLocalRegion(QRect{}, QPoint{1920, 0}).isNull());
}
