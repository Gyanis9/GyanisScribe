// 标注窗初始摆放：区域截图原位、没有区域时居中、长图与超尺寸画布贴条并夹进屏内。

#include "Core/Annotation/AnnotationWindowLayout.h"

#include <QRect>
#include <QSize>

#include <gtest/gtest.h>

using GyanisScribe::Core::layoutAnnotationWindow;

/**
 * @brief 钉住区域截图落在原桌面位置
 * @details 窗口偏出去一格，用户就会觉得自己框的和看到的那块对不上。
 */
TEST(AnnotationWindowLayout, RegionCaptureKeepsTheCapturedDesktopPosition)
{
    const QRect window = layoutAnnotationWindow(QSize{200, 100}, QRect{100, 100, 200, 100},
                                                QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040});
    EXPECT_EQ(window, QRect(100, 100, 200, 100)) << "区域截图的窗口没对齐原来那块桌面";
}

/**
 * @brief 钉住没有区域时在可用区居中
 * @details 空白画布与窗口截图都走这条；可用区扣掉了任务栏，居中要按它算而不是整块屏。
 */
TEST(AnnotationWindowLayout, BlankRegionCentersInAvailableArea)
{
    const QRect window = layoutAnnotationWindow(QSize{200, 100}, QRect{}, QRect{0, 0, 1920, 1080},
                                                QRect{0, 40, 1920, 1000});
    EXPECT_EQ(window, QRect(860, 490, 200, 100)) << "没在可用区里居中";
}

/**
 * @brief 钉住整屏截图铺满屏
 * @details 画布与屏同大也算「放得下」，此时位置取区域左上，正好是屏幕左上。
 */
TEST(AnnotationWindowLayout, FullScreenCanvasFillsTheScreen)
{
    const QRect window = layoutAnnotationWindow(QSize{1920, 1080}, QRect{0, 0, 1920, 1080},
                                                QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040});
    EXPECT_EQ(window, QRect(0, 0, 1920, 1080)) << "整屏画布没铺满屏";
}

/**
 * @brief 钉住副屏的全局原点
 * @details 副屏左边是正的 1920，算位置时不能把它当成 0。
 */
TEST(AnnotationWindowLayout, NonZeroScreenOriginIsRespected)
{
    const QRect window = layoutAnnotationWindow(QSize{200, 100}, QRect{2000, 100, 200, 100},
                                                QRect{1920, 0, 1920, 1080}, QRect{1920, 0, 1920, 1040});
    EXPECT_EQ(window, QRect(2000, 100, 200, 100)) << "副屏上的窗口丢了屏原点";
}

/**
 * @brief 钉住长图贴条：高度收到屏高，纵向贴屏顶，横向贴区域左边
 * @details 五千像素高的画布全塞进窗口就没有编辑空间；贴条才能从顶端往上翻着看。
 */
TEST(AnnotationWindowLayout, LongCanvasStopsAtScreenHeightAndAnchorsToStrip)
{
    const QRect window = layoutAnnotationWindow(QSize{600, 5000}, QRect{500, 100, 600, 5000},
                                                QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040});
    EXPECT_EQ(window, QRect(500, 0, 600, 1080)) << "长图没贴到屏顶与区域左边";
}

/**
 * @brief 钉住超尺寸画布被整体夹回屏内
 * @details 区域起点在屏右边附近，画布又比屏宽；只贴区域左边会剩半截在屏外。
 */
TEST(AnnotationWindowLayout, OversizedCanvasIsClampedIntoTheScreen)
{
    const QRect window = layoutAnnotationWindow(QSize{1000, 400}, QRect{700, 300, 1000, 400},
                                                QRect{0, 0, 800, 600}, QRect{0, 0, 800, 600});
    EXPECT_EQ(window, QRect(0, 0, 800, 400)) << "超尺寸画布没夹回屏内";
}

/**
 * @brief 钉住区域跨出屏边时退回居中
 * @details 区域只有一部分落在屏内就摆不回去；这时宁可居中，也不要顺着区域左上角把窗口推到屏外。
 */
TEST(AnnotationWindowLayout, RegionThatCannotFitStillCenters)
{
    const QRect window = layoutAnnotationWindow(QSize{200, 100}, QRect{1800, 1000, 200, 100},
                                                QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040});
    EXPECT_EQ(window, QRect(860, 470, 200, 100)) << "区域跨出屏边后没退回居中";
}

/**
 * @brief 钉住超尺寸画布没有区域时贴屏左边
 * @details 没有区域可对齐，横向只能取屏左边；取屏左下角或居中都会把条子摆到意外位置。
 */
TEST(AnnotationWindowLayout, OversizedCanvasWithNoRegionAnchorsToScreenLeft)
{
    const QRect window = layoutAnnotationWindow(QSize{600, 5000}, QRect{}, QRect{0, 0, 1920, 1080},
                                                QRect{0, 0, 1920, 1040});
    EXPECT_EQ(window, QRect(0, 0, 600, 1080)) << "超尺寸画布没贴屏左边与屏顶";
}
