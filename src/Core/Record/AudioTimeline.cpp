/**
 * @file AudioTimeline.cpp
 * @brief 取声各段的落盘合并：按单调时钟算出的段起点对齐到视频时间轴
 * @author Gyanis
 * @date 2026-12-19
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#include "Core/Record/AudioTimeline.h"

#include "Base/Paths.h"
#include "Base/Text.h"

#include <QtGlobal>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace
{
    constexpr qint64 kWavHeaderBytes = 44;

    struct WavFormat
    {
        quint16 channels   = 0;
        quint32 sampleRate = 0;
        quint16 blockAlign = 0;
        quint64 dataOffset = 0;
        quint64 dataBytes  = 0;
    };

    quint32 littleEndian32(const char *bytes)
    {
        const auto *p = reinterpret_cast<const unsigned char *>(bytes);
        return static_cast<quint32>(p[0]) | (static_cast<quint32>(p[1]) << 8) | (static_cast<quint32>(p[2]) << 16) | (static_cast<quint32>(p[3]) << 24);
    }

    quint16 littleEndian16(const char *bytes)
    {
        const auto *p = reinterpret_cast<const unsigned char *>(bytes);
        return static_cast<quint16>(static_cast<quint16>(p[0]) | (static_cast<quint16>(p[1]) << 8));
    }

    /// 读一个 RIFF wav 的格式与 data 位置；只认 16 位 PCM，别的形状不是这一层产出的东西
    GyanisScribe::Base::Expected<WavFormat> readWavFormat(std::ifstream &file, const std::filesystem::path &path)
    {
        const auto invalid = [&path](const std::string &why) -> GyanisScribe::Base::Expected<WavFormat>
        {
            return std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::InvalidArgument,
                                                             GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("取声段 {} 读不出时长：{}"),
                                                                                           GyanisScribe::Base::Paths::toDisplayText(path).toStdString(), why)});
        };
        char header[12];
        file.seekg(0);
        if (!file.read(header, sizeof header) || std::memcmp(header, "RIFF", 4) != 0 || std::memcmp(header + 8, "WAVE", 4) != 0)
        {
            return invalid("不是 RIFF/WAVE 文件");
        }
        file.seekg(0, std::ios::end);
        const auto fileSize = static_cast<quint64>(file.tellg());
        file.seekg(12);

        WavFormat format;
        bool      sawFmt  = false;
        bool      sawData = false;
        bool      isPcm   = false;
        while (file.tellg() >= 0 && static_cast<quint64>(file.tellg()) + 8 <= fileSize)
        {
            char chunk[8];
            if (!file.read(chunk, sizeof chunk))
            {
                break;
            }
            const auto id   = littleEndian32(chunk);
            const auto size = static_cast<quint64>(littleEndian32(chunk + 4));
            const auto body = static_cast<quint64>(file.tellg());
            if (id == littleEndian32("fmt "))
            {
                char fmt[16];
                if (size < 16 || body + 16 > fileSize || !file.read(fmt, sizeof fmt))
                {
                    return invalid("fmt 块太短");
                }
                const auto tag = littleEndian16(fmt);
                format.channels   = littleEndian16(fmt + 2);
                format.sampleRate = littleEndian32(fmt + 4);
                format.blockAlign = littleEndian16(fmt + 12);
                isPcm             = tag == 1 && littleEndian16(fmt + 14) == 16;
                sawFmt            = true;
            } else if (id == littleEndian32("data"))
            {
                format.dataOffset = body;
                // 收尾时 ffmpeg 会把长度写实；强杀留下的头可能写着 0 或 0xFFFFFFFF，按文件实际剩余字节兜底
                format.dataBytes = std::min(size, fileSize - body);
                sawData          = true;
                break;
            }
            // RIFF 的块按偶数字节对齐：奇数长度后面有一个填充字节
            const auto next = body + size + (size & 1u);
            if (next > fileSize)
            {
                break;
            }
            file.seekg(static_cast<std::streamoff>(next));
        }
        if (!sawFmt || !sawData || !isPcm || format.channels == 0 || format.sampleRate == 0 || format.blockAlign == 0 ||
            format.blockAlign != static_cast<quint16>(format.channels * 2))
        {
            return invalid("格式不是 16 位 PCM 或缺少 fmt/data 块");
        }
        return format;
    }

    void writeLe32(char *dst, const quint32 value)
    {
        for (int i = 0; i < 4; ++i)
        {
            dst[i] = static_cast<char>((value >> (8 * i)) & 0xFFu);
        }
    }

    void writeLe16(char *dst, const quint16 value)
    {
        dst[0] = static_cast<char>(value & 0xFFu);
        dst[1] = static_cast<char>((value >> 8) & 0xFFu);
    }

    /// 毫秒换算成采样帧数（48k 下 1 毫秒 = 48 帧）：先乘后除，避免低采样率把毫秒截成整毫秒
    quint64 framesForMs(const qint64 ms, const quint32 sampleRate)
    {
        if (ms <= 0)
        {
            return 0;
        }
        return static_cast<quint64>(ms) * sampleRate / 1000u;
    }
} // namespace

namespace GyanisScribe::Core
{
    Base::Expected<void> writeAlignedAudio(const std::vector<AudioSegment> &segments, const qint64 durationMs, const std::filesystem::path &outputWav)
    {
        const auto fail = [](const Base::ErrorCode code, const std::string &message)
        {
            return std::unexpected(Base::Error{code, message});
        };
        std::error_code ignored;
        std::filesystem::remove(outputWav, ignored);
        if (segments.empty())
        {
            return fail(Base::ErrorCode::InvalidArgument, "没有任何取声段可以合并");
        }

        std::vector<WavFormat> formats;
        formats.reserve(segments.size());
        for (const auto &segment: segments)
        {
            std::ifstream file{segment.wavFile, std::ios::binary};
            if (!file)
            {
                return fail(Base::ErrorCode::InvalidArgument, "取声段打不开：" + Base::Paths::toDisplayText(segment.wavFile).toStdString());
            }
            auto format = readWavFormat(file, segment.wavFile);
            if (!format)
            {
                return std::unexpected(format.error());
            }
            if (!formats.empty() && (format->channels != formats.front().channels || format->sampleRate != formats.front().sampleRate))
            {
                return fail(Base::ErrorCode::InvalidArgument, "各取声段的声道数或采样率不一致，无法对齐合并");
            }
            formats.push_back(*format);
        }

        const auto &format    = formats.front();
        const auto  blockByte = static_cast<quint64>(format.blockAlign);
        const auto  startFrame = [&](const AudioSegment &segment)
        {
            const auto bytes = framesForMs(segment.offsetMs, format.sampleRate) * blockByte;
            // 输出去掉头只剩 32 位长度字段，越界偏移夹到终点，不让它把游标算到 64 位之外
            return std::min(bytes, static_cast<quint64>(std::numeric_limits<quint32>::max() - 36u));
        };
        const auto totalBytes = framesForMs(durationMs, format.sampleRate) * blockByte;
        if (totalBytes > static_cast<quint64>(std::numeric_limits<quint32>::max()) - 36u)
        {
            return fail(Base::ErrorCode::InvalidArgument, "录制时长超出 wav 能表示的上限");
        }

        std::ofstream out{outputWav, std::ios::binary | std::ios::trunc};
        if (!out)
        {
            return fail(Base::ErrorCode::FileWriteFailed, "对齐取声后的 wav 写不进去：" + Base::Paths::toDisplayText(outputWav).toStdString());
        }
        char header[kWavHeaderBytes] = {};
        std::memcpy(header, "RIFF", 4);
        writeLe32(header + 4, static_cast<quint32>(36u + totalBytes));
        std::memcpy(header + 8, "WAVEfmt ", 8);
        writeLe32(header + 16, 16);
        writeLe16(header + 20, 1);
        writeLe16(header + 22, format.channels);
        writeLe32(header + 24, format.sampleRate);
        writeLe32(header + 28, static_cast<quint32>(format.sampleRate) * format.blockAlign);
        writeLe16(header + 32, format.blockAlign);
        writeLe16(header + 34, 16);
        std::memcpy(header + 36, "data", 4);
        writeLe32(header + 40, static_cast<quint32>(totalBytes));
        out.write(header, sizeof header);

        const std::vector<char> zeros(std::min<quint64>(std::max<quint64>(totalBytes, 1u), 1u << 16), 0);
        std::vector<char>       buffer(1u << 16);
        const auto              writeZeros = [&](quint64 bytes) -> bool
        {
            while (bytes > 0)
            {
                const auto step = std::min<quint64>(bytes, zeros.size());
                out.write(zeros.data(), static_cast<std::streamsize>(step));
                if (!out)
                {
                    return false;
                }
                bytes -= step;
            }
            return true;
        };

        // 先按段首排好：暂停恢复出来的各段本来就按时间递增，这里仍排序以容忍调用方乱序
        std::vector<std::size_t> order(segments.size());
        for (std::size_t i = 0; i < order.size(); ++i)
        {
            order[i] = i;
        }
        std::stable_sort(order.begin(), order.end(), [&](const std::size_t left, const std::size_t right) { return startFrame(segments[left]) < startFrame(segments[right]); });

        quint64 cursor = 0;
        bool    ok     = true;
        for (std::size_t k = 0; k < order.size() && ok; ++k)
        {
            const auto &segment   = segments[order[k]];
            const auto &segFmt    = formats[order[k]];
            const auto  segStart  = std::min(startFrame(segment), totalBytes);
            const auto  nextStart = k + 1 < order.size() ? std::min(startFrame(segments[order[k + 1]]), totalBytes) : totalBytes;
            // 段首晚于游标：中间那一段没有声音（恢复的那段进程起得晚、或首段缺了），补静音
            if (segStart > cursor)
            {
                ok = writeZeros(segStart - cursor);
                cursor = segStart;
            }
            if (!ok || cursor >= totalBytes)
            {
                break;
            }
            // 这一段最多写到下一段开头：取声收尾时会多写几百毫秒缓存，超过下一段的部分不能叠到下一段上
            const auto room = nextStart > cursor ? nextStart - cursor : 0u;
            const auto take = std::min({segFmt.dataBytes, room, totalBytes - cursor});
            if (take == 0)
            {
                continue;
            }
            std::ifstream in{segment.wavFile, std::ios::binary};
            in.seekg(static_cast<std::streamoff>(segFmt.dataOffset));
            quint64 copied = 0;
            while (copied < take && ok)
            {
                const auto step = std::min<quint64>(take - copied, buffer.size());
                if (!in.read(buffer.data(), static_cast<std::streamsize>(step)))
                {
                    ok = false;
                    break;
                }
                out.write(buffer.data(), static_cast<std::streamsize>(step));
                if (!out)
                {
                    ok = false;
                    break;
                }
                copied += step;
            }
            cursor += copied;
        }
        if (ok && cursor < totalBytes)
        {
            ok = writeZeros(totalBytes - cursor);
        }
        out.close();
        if (!ok || !out)
        {
            std::filesystem::remove(outputWav, ignored);
            return fail(Base::ErrorCode::FileWriteFailed, "对齐取声后的 wav 写到一半失败：" + Base::Paths::toDisplayText(outputWav).toStdString());
        }
        return {};
    }
} // namespace GyanisScribe::Core
