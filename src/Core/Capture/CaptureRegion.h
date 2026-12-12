/**
 * @file CaptureRegion.h
 * @brief 本轮捕获种类、它对应的真实区域，以及刷新截图与本地裁剪的区域换算
 * @author Gyanis
 * @date 2026-11-15
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Types.h"

#include <QPoint>
#include <QRect>
#include <QSize>

namespace GyanisScribe::Core
{

    /**
     * @brief 这一轮截图是从哪个入口起的
     * @details 种类只由入口写入：最大化的窗口截图与整屏截图尺寸相同，按图像尺寸猜会把整屏的
     *          刷新能力报废，或者让窗口贴到错误的位置。
     */
    enum class CaptureKind
    {
        InteractiveRegion, ///< 交互框选：含回溯换帧与元素拾取
        FullScreen,        ///< 整屏截图
        LastRegion,        ///< 重复上次选区
        Window,            ///< 前台窗口所在的那块屏
        LongCapture,       ///< 滚动长截图
        BlankCanvas        ///< 空白画布
    };

    /**
     * @brief 按捕获种类算出这一轮的真实捕获区域
     * @param kind 入口写入的捕获种类
     * @param image 抓到的帧，它的 logicalRegion 是这块屏内的逻辑矩形
     * @param screenGeometry 该屏的全局几何，用来把屏内矩形换成全局坐标
     * @return 全局逻辑坐标的区域；整屏取屏几何，空白画布与没有区域的帧返回空矩形
     * @note 帧里的区域已经是屏内坐标，换全局只加一次屏原点；多加一次会落到屏外。
     */
    [[nodiscard]] QRect captureRegionFor(CaptureKind kind, const Base::CapturedImage &image, const QRect &screenGeometry);

    /// 刷新截图这一按的结论
    /// @details 四种结论各自对应一句用户提示，判定次序固定为「长图 → 缺区域 → 尺寸不符」：
    ///          先判长图是因为长图的尺寸往往恰好对上，而它根本没法按区域重抓。
    enum class RefreshDisposition
    {
        Allowed,       ///< 可以按记账的区域重抓
        LongCapture,   ///< 滚动长截图：只能重新截取
        MissingRegion, ///< 没记到区域
        SizeMismatch   ///< 记账区域的尺寸与当前画布对不上
    };

    /**
     * @brief 判断刷新截图这一按能不能重抓
     * @param kind 本轮捕获种类
     * @param captureRegion 记账的捕获区域，全局逻辑坐标
     * @param canvasLogicalSize 当前画布的逻辑尺寸
     * @return 结论；长图先于空区域，空区域先于尺寸不一致
     * @details 长图即使尺寸恰好对上也不能刷新：交付帧只是拼接结果，重抓一块屏拿不回拼好的长图。
     */
    [[nodiscard]] RefreshDisposition refreshDispositionFor(CaptureKind kind, const QRect &captureRegion, const QSize &canvasLogicalSize);

    /**
     * @brief 本地裁剪之后把捕获区域跟着缩到同一块
     * @param captureRegion 裁剪前的捕获区域，全局逻辑坐标
     * @param localCanvasRect 裁剪后画布在旧画布里的局部矩形
     * @return 新的全局区域；源区域为空时仍为空
     * @note 源区域为空表示这一轮本来就没有可记账的区域，裁剪不该凭空造一个。
     */
    [[nodiscard]] QRect regionAfterCanvasCrop(const QRect &captureRegion, const QRect &localCanvasRect);

    /**
     * @brief 把全局区域换成某块屏内的坐标
     * @param globalRegion 全局逻辑区域
     * @param screenOrigin 该屏几何的左上角
     * @return 屏内逻辑区域；输入为空时返回空
     */
    [[nodiscard]] QRect screenLocalRegion(const QRect &globalRegion, const QPoint &screenOrigin);

} // namespace GyanisScribe::Core
