/**
 * @file FrameRingBuffer.h
 * @brief 按时间与字节上限淘汰的回溯帧环形缓冲
 * @author Gyanis
 * @date 2026-11-08
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Types.h"
#include "Core/Rewind/RewindTypes.h"

#include <deque>
#include <optional>
#include <unordered_map>
#include <vector>

namespace GyanisScribe::Core
{
    /**
     * @brief 回溯帧环形缓冲
     * @details 只保存编码后的样本；未变化帧共用同一份 QByteArray，心跳帧还会共用同一个 QImage，
     *          字节预算按唯一数据指针记账（编码像素与缩略图各记一份，共享同一份数据的只算一次）。
     *          追加时先按时间、再按字节淘汰最旧；单帧本身超预算时拒绝追加，不静默产出空缓冲。
     *          占用按运行总量增量维护，追加、淘汰与读 stats() 都不再遍历整段样本。
     * @note 只在 GUI 线程使用，内部不加锁。
     */
    class FrameRingBuffer
    {
    public:
        /**
         * @brief 建缓冲
         * @param bufferSeconds 时间上限，5–30 秒
         * @param frameRate 目标帧率，2–10
         * @param memoryBudgetMb 像素预算，单位 MB
         */
        FrameRingBuffer(int bufferSeconds, int frameRate, int memoryBudgetMb);

        /**
         * @brief 追加一个样本
         * @param sample 样本；encodedPixels 不能为空
         * @return 成功返回空；单帧超预算或样本无效返回错误
         */
        [[nodiscard]] Base::Expected<void> append(RewindFrameSample sample);

        /// 清空全部样本
        void clear();

        /// 选择器快照；只复制缩略图与元数据，不复制整帧
        [[nodiscard]] std::vector<RewindFrameView> views() const;

        /**
         * @brief 按样本号取样本
         * @param id 样本号
         * @return 找到返回样本副本；没有该号返回空
         */
        [[nodiscard]] std::optional<RewindFrameSample> sampleById(quint64 id) const;

        /// 当前读数
        [[nodiscard]] RewindBufferStats stats() const;

        /**
         * @brief 应用新容量
         * @param bufferSeconds 新的时间上限
         * @param frameRate 新的帧率
         * @param memoryBudgetMb 新的预算
         * @details 立即按新上限淘汰；若淘汰到只剩一帧仍超预算则清空并记日志。
         */
        void reconfigure(int bufferSeconds, int frameRate, int memoryBudgetMb);

        /// 供测试核对增量记账的结构计数：每追加、淘汰一个样本只访问它一次，读读数不遍历样本
        [[nodiscard]] std::size_t accountingSampleVisitsForTesting() const noexcept
        {
            return m_accountingVisits;
        }

    private:
        /// 一份共享数据的记账：只要还有样本指着它，字节就不能从总量里扣掉
        struct AccountedData
        {
            qint64 bytes      = 0;
            int    references = 0;
        };

        /// 记入一个样本引用的编码像素与缩略图数据；数据首次出现才累加字节
        void retainSample(const RewindFrameSample &sample);
        /// 解除一个样本的引用；共享同一份数据的最后一个样本离开时才扣减字节
        void releaseSample(const RewindFrameSample &sample);
        /// 数据指针的引用计数增减；表里只留仍有样本引用的指针，免得复用的地址被错当成同一份数据
        static void retainData(std::unordered_map<const void *, AccountedData> &refs, qint64 &totalBytes, const void *key, qint64 bytes);
        static void releaseData(std::unordered_map<const void *, AccountedData> &refs, qint64 &totalBytes, const void *key);
        /// 按时间上限与内存预算从旧到新淘汰；至少留一帧，留不下由追加方撤回并报错
        void                 evictUntilWithinLimits();

        std::deque<RewindFrameSample>                   m_samples;
        std::unordered_map<const void *, AccountedData> m_pixelRefs;      ///< 编码像素数据指针 → 引用数
        std::unordered_map<const void *, AccountedData> m_thumbnailRefs;  ///< 缩略图像素指针 → 引用数
        qint64                                          m_uniquePixelBytes = 0; ///< 在用的唯一编码像素字节
        qint64                                          m_thumbnailBytes   = 0; ///< 在用的唯一缩略图字节
        std::size_t                                     m_accountingVisits = 0; ///< 记账访问的样本次数
        int                                             m_bufferSeconds     = 10;
        int                                             m_frameRate         = 5;
        qint64                                          m_memoryBudgetBytes = 100LL * 1024 * 1024;
    };
} // namespace GyanisScribe::Core
