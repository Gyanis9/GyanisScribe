/**
 * @file RecordingSinks.h
 * @brief 录屏帧的去处：接口、PNG 序列实现与丢弃用的空实现
 * @author Gyanis
 * @date 2026-10-10
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Types.h"

#include <QImage>

#include <filesystem>

namespace GyanisScribe::Core
{

    /// 帧序列的文件名格式：六位数够九十九万帧（15 帧率下约 18 小时），再长就该分段而不是加位数
    inline constexpr const char *kFrameFilePattern = "%06d.png";

    /**
     * @brief 第 index 帧的文件名
     * @param index 帧序号，从 0 开始
     * @return 形如 000000.png 的文件名
     * @details ffmpeg 的图像序列输入按同一个模板认文件，序号必须定宽补零，
     *          否则第 10 帧会排到第 2 帧前面，成品顺序就乱了。
     */
    [[nodiscard]] std::filesystem::path frameFileName(int index);

    /**
     * @brief 帧落地的去处
     * @details 会话层只认识这个接口：用例可以塞一个只数帧数的假去处，
     *          真实现负责写盘。把「什么时候该写一帧」与「帧怎么落盘」分开，
     *          前者才有可判定的用例。
     */
    class IRecordingSink
    {
    public:
        IRecordingSink()                                  = default;
        virtual ~IRecordingSink()                         = default;
        IRecordingSink(const IRecordingSink &)            = delete;
        IRecordingSink &operator=(const IRecordingSink &) = delete;

        /**
         * @brief 写一帧
         * @param frame 抓到的画面（物理像素）
         * @param index 帧序号，从 0 开始且连续
         * @return 成功返回空载荷；失败返回带路径与原因的错误
         */
        [[nodiscard]] virtual Base::Expected<void> write(const QImage &frame, int index) = 0;

        /**
         * @brief 收尾：把这一轮写的东西定下来
         * @return 成功返回空载荷；失败返回原因
         */
        [[nodiscard]] virtual Base::Expected<void> seal() = 0;

        /**
         * @brief 已经写下的帧数
         * @return 到此刻成功落盘的帧数；失败的那一帧不计，因此它也是「下一帧该用的序号」的前一位
         */
        [[nodiscard]] virtual int writtenFrames() const = 0;
    };

    /**
     * @brief 按 PNG 序列落盘的去处
     * @details 选 PNG 而不是直接管住 ffmpeg 的 stdin：一是逐帧写文件让「暂停」变成「不写」这种简单事，
     *          二是编码失败时源帧还在，可以换参数重编码而不用重录一遍。
     * @warning 磁盘开销按「帧数 × 单帧大小」涨：1080p 一帧 PNG 约 1-3 MB，15 帧率录十分钟就是 GB 级。
     *          上限由 RecorderConfig::maximumDurationSeconds 兜着，真要做长录屏得换成管道喂 rawvideo。
     */
    class PngSequenceSink final : public IRecordingSink
    {
    public:
        /**
         * @brief 指定落盘目录
         * @param directory 帧序列目录，调用方须在开录前建好；本类不创建它
         */
        explicit PngSequenceSink(std::filesystem::path directory);

        /**
         * @brief 写一帧 PNG，文件名为定宽序号
         * @param frame 画面，按物理像素原样写盘，不缩放也不转格式
         * @param index 帧序号，决定文件名；同一序号重写会覆盖上一份
         * @return 成功返回空载荷；空图返回 InvalidArgument，目录不存在、不可写或磁盘满返回 FileWriteFailed 并带上路径
         * @details 重写接口：本实现不建目录，目录由调用方在开录前备好——建目录那一步失败要报在
         *          「开始录制」上，而不是等到第一帧才冒出来。写失败不推进「已写帧数」，
         *          这样调用方重试同一帧仍是同一个序号，不会在序列里留一个洞。
         */
        [[nodiscard]] Base::Expected<void> write(const QImage &frame, int index) override;

        /**
         * @brief 收尾：检查至少写过一帧
         * @return 成功返回空载荷；一帧都没有时返回 InternalError，别把一个空目录交给编码器
         * @details 重写接口：接口只要求「把写的东西定下来」，PNG 序列没有需要收口的容器，
         *          于是这一层只剩「空目录不许下传」这一条判据；别的实现（如管道）仍要在这里关流。
         */
        [[nodiscard]] Base::Expected<void> seal() override;

        /**
         * @brief 已写帧数
         * @return 本目录里成功写下的帧数；写失败的那一帧不计
         */
        [[nodiscard]] int writtenFrames() const override;

        /**
         * @brief 帧序列目录
         * @return 构造时给的目录，第一次 write() 之后一定已存在
         * @note 返回的是本对象内部的路径，调用方不要长期持有引用
         */
        [[nodiscard]] const std::filesystem::path &directory() const noexcept;

    private:
        std::filesystem::path m_directory; ///< 帧序列目录
        int                   m_written{}; ///< 已写帧数
    };

} // namespace GyanisScribe::Core
