/**
 * @file RewindTypes.h
 * @brief 回溯缓冲的公共值类型
 * @author Gyanis
 * @date 2026-11-08
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QImage>
#include <QRect>
#include <QSize>
#include <QString>

namespace GyanisScribe::Core
{

    /// 回溯缓冲对外的状态
    /// @details PausedByExclusion 与 PausedByLock 是「有意不抓」，PausedByError 是「抓不着」：
    ///          前两者恢复条件一消失就自动接上，后者要等下一次抓帧成功才回到 Buffering。
    enum class RewindStatus
    {
        Disabled,          ///< 功能关闭
        Buffering,         ///< 正常抓帧
        PausedByExclusion, ///< 排除的程序在前台
        PausedByLock,      ///< 已锁屏
        PausedByError,     ///< 连续抓帧/编码失败
    };

    /// 一条可回选的帧样本
    /// @details encodedPixels 与上一帧共享同一份字节（画面没变时直接指过去），
    ///          因此字节预算按「唯一像素」记账，不是按样本数乘单帧大小。
    ///          monotonicMs 走单调时钟用于算间隔，capturedAt 只用来展示，两者不可互相换算。
    struct RewindFrameSample
    {
        quint64    id          = 0;        ///< 单调递增的样本号
        qint64     monotonicMs = 0;        ///< 抓帧时刻，单调时钟
        QDateTime  capturedAt;             ///< 展示用本地时间
        QByteArray encodedPixels;          ///< 编码后的整帧，未变化时与上一帧共享
        QImage     thumbnail;              ///< 选择器缩略图
        QSize      logicalSize;            ///< 该屏逻辑尺寸
        qreal      devicePixelRatio = 1.0; ///< 该屏缩放因子
        QString    screenName;             ///< 抓的是哪块屏
        QRect      screenLogicalRect;      ///< 该屏的全局逻辑矩形
        bool       isCandidate = false;    ///< 画面变化或前台窗口变化
        QString    foregroundTitle;        ///< 抓帧时的前台窗口标题，可为空
    };

    /// 选择器需要的只读视图
    /// @details 只搬选择器真正要画的那几格，不搬 encodedPixels：
    ///          归档后要清缓冲，视图必须能在样本被淘汰之后仍然独立成立。
    struct RewindFrameView
    {
        quint64   id = 0;              ///< 样本号
        QImage    thumbnail;           ///< 缩略图
        QDateTime capturedAt;          ///< 展示时间
        bool      isCandidate = false; ///< 是否候选帧
        QString   foregroundTitle;     ///< 前台窗口标题，可为空
    };

    /// 缓冲读数
    /// @details uniquePixelBytes 与 thumbnailBytes 分开记：赚出预算的是整帧像素，
    ///          缩略图属于随样本数线性增长的固定开销，混在一起就看不出淘汰是否有效。
    ///          overBudget 是「此刻已超出」，不是错误——环形缓冲下一轮就会淘汰到线下。
    struct RewindBufferStats
    {
        int    sampleCount         = 0;     ///< 样本数
        qint64 uniquePixelBytes    = 0;     ///< 唯一编码像素字节
        qint64 thumbnailBytes      = 0;     ///< 缩略图字节
        qint64 coveredMilliseconds = 0;     ///< 覆盖时长
        bool   overBudget          = false; ///< 是否超出字节预算
    };

    /// 编码后的帧与缩略图
    /// @details 两格一起产、一起交：编码与缩图是同一次读图算出来的，
    ///          拆成两次调用就要把整帧再多解一遍。
    struct RewindEncodedFrame
    {
        QByteArray encodedPixels; ///< 编码后的整帧
        QImage     thumbnail;     ///< 缩略图
    };

} // namespace GyanisScribe::Core
