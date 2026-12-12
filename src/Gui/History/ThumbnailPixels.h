/**
 * @file ThumbnailPixels.h
 * @brief 缩略图像素解码：在调用线程上读图并裁出 1x/2x/3x 三档
 * @author Gyanis
 * @date 2026-11-09
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QImage>
#include <QString>

namespace GyanisScribe::Gui
{
    /**
     * @brief 缩略图最高的设备像素比档位
     * @details 再高的缩放比按 3 档放大，1x/2x/3x 覆盖现有屏幕；三档一律生成，
     *          不做按屏裁剪，每张的位图合计约 0.5 MiB。
     */
    inline constexpr int kLargestThumbnailDevicePixelRatio = 3;

    /**
     * @brief 一次缩略图解码的产物；界面线程只拿它组装图标与写缓存
     * @details 三档一起产出：用完再按屏幕补别的档位，就要为同一张图反复回读像素。
     *          它们不值得各拆一个结构——界面线程只把三档全塞进一张多分辨率图标里。
     */
    struct DecodedThumbnail
    {
        QImage oneX;                        ///< 96 见方
        QImage twoX;                        ///< 192 见方
        QImage threeX;                      ///< 288 见方
        bool   readFailed          = false; ///< 像素没读出来，界面线程改摆兜底图标
        bool   decodedOffGuiThread = false; ///< 解码确实发生在界面线程之外
    };

    /**
     * @brief 读一张成品并在当前线程上裁成 1x/2x/3x 三档
     * @param displayPath 成品路径的显示用文本
     * @return 三档像素，外加读失败与线程判断两枚读数；不碰图标、缓存与列表
     * @details 交给工作线程的 lambda 只按值捕获路径：调用方在解码途中析构时任务照样跑完，
     *          不会碰到已经不在的对象。
     */
    [[nodiscard]] DecodedThumbnail decodeThumbnailPixels(const QString &displayPath);

    /**
     * @brief 缩略图缓存键：路径、修改时间（毫秒）与文件大小
     * @param displayPath 成品路径的显示用文本
     * @return 三段以竖线分隔的键
     * @details 修改时间与大小各管一路：只换内容、保留时间戳的覆盖只能靠大小看出来。
     */
    [[nodiscard]] QString thumbnailCacheKey(const QString &displayPath);

    /// 这一张缩略图在缓存里占多少字节：三档位图合计，圆角与透明通道都按 ARGB32 四字节算
    [[nodiscard]] int thumbnailCacheCost(const DecodedThumbnail &decoded) noexcept;

    /**
     * @brief 两处缩略图缓存共用的字节预算
     * @details 一条三档合计 504 KiB，32 MiB 放得下 65 条，仍然覆盖一屏加大半屏滚动；
     *          原来按 128 条算约 63 MiB 一个视图，历史与记忆库同时开着就是 126 MiB 常驻。
     *          收起来的这半边要重解码的是第一轮被挤掉的离屏图，代价是多跑几轮工作线程。
     *          按字节而不是按条数计价：三档像素数与源图无关、恒定生成，字节数就是从缓存里
     *          真实被占走的内存；按条数在条目大小悬殊时（兜底图标几百字节、正常一条 504 KiB）
     *          会让上限浮动到没法解释。
     */
    inline constexpr int kThumbnailCacheBudgetBytes = 32 * 1024 * 1024;

} // namespace GyanisScribe::Gui
