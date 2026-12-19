/**
 * @file AudioTimeline.h
 * @brief 取声各段的落盘合并：按单调时钟算出的段起点对齐到视频时间轴
 * @author Gyanis
 * @date 2026-12-19
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Types.h"

#include <QtGlobal>

#include <filesystem>
#include <vector>

namespace GyanisScribe::Core
{
    /**
     * @brief 一段取到的声音
     * @details offsetMs 是这一段开头在「录制虚拟时间」上的位置（倒计时与暂停不计），
     *          由调用方在起这一段取声进程的同一时刻用单调时钟算出来。
     */
    struct AudioSegment
    {
        std::filesystem::path wavFile;      ///< 这一段写出的 wav（16 位 PCM，48k 双声道）
        qint64                offsetMs = 0; ///< 段首在整轮录制时间轴上的偏移，毫秒
    };

    /**
     * @brief 把若干段取声按偏移合成一条与成品画面等长的 wav
     * @param segments 各段；空表或任一段不可读/格式不符时报错
     * @param durationMs 这一轮录了多久（不含倒计时与暂停），输出按它截齐/补静音
     * @param outputWav 合并后的输出路径
     * @return 成功返回空载荷；失败返回原因（不留半截输出文件）
     * @details 暂停在视频时间轴上被折叠成零长度，恢复后的段接着暂停前的位置；
     *          取声比录制短的那一截（进程还没写满缓存就停了）补静音，某段超过下一段起点时截到下一段起点。
     */
    [[nodiscard]] Base::Expected<void> writeAlignedAudio(const std::vector<AudioSegment> &segments, qint64 durationMs, const std::filesystem::path &outputWav);
} // namespace GyanisScribe::Core
