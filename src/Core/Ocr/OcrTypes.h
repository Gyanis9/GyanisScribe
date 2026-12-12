/**
 * @file OcrTypes.h
 * @brief 识别结果的值类型
 * @author Gyanis
 * @date 2026-10-09
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QRect>
#include <QString>
#include <QVector>

#include <optional>

namespace GyanisScribe::Core
{

    /**
     * @brief 一个被认出的词
     * @details 方框与传给后端的那张图同一坐标系（物理像素）：本层不认识 DPI，换算成画布逻辑坐标
     *          由调用方按截图倍比做。text 保留后端原样，不在这里做空白折叠或去噪，
     *          后处理一改，调用方就没法区分「识别错了」与「被清洗过」。
     */
    struct OcrWord
    {
        QString text;        ///< 词文本
        QRect   boundingBox; ///< 在原图坐标系里的位置（与传入引擎的那张图同一坐标）
    };

    /**
     * @brief 一行识别结果
     * @details words 保持后端给出的从左到右顺序，本层不重排：行内顺序一旦被改，
     *          下游按词框排版（Markdown 的缩进与列表）就失去了原始依据。
     *          boundingBox 是整行的外接框，含行内空白，与各词的框不是简单相加关系。
     */
    struct OcrLine
    {
        QVector<OcrWord> words;       ///< 行内词，按从左到右的顺序
        QRect            boundingBox; ///< 整行的外接框

        /**
         * @brief 把行内词拼成一行文本
         * @return 词之间以空格相连的文本
         * @note 中日韩文本原本没有空格，拼接时补空格是最不坏的选择：
         *       不补就会把两个词粘成一段谁也查不到的串
         */
        [[nodiscard]] QString text() const;
    };

    /**
     * @brief 一次识别的完整结果
     * @details 一行都没认出来也是成功结果（isEmpty() 为真），与「识别失败」是两件事：
     *          失败走的是 Base::Expected 的错误通道，界面据「空结果」说「没找到文字」、
     *          据错误说「识别没跑成」，两种提示不能混。
     */
    struct OcrResult
    {
        QString               language;          ///< 实际用的语言标签，如 zh-Hans、en
        QVector<OcrLine>      lines;             ///< 按从上到下顺序的行
        std::optional<double> averageConfidence; ///< 平均置信度，0-1；后端给不出这一路读数时为空，不拿 0 冒充「认得很差」

        /**
         * @brief 把所有行拼成整段文本
         * @return 行间以换行相连的文本；没有行时返回空串
         */
        [[nodiscard]] QString text() const;

        /**
         * @brief 是否为空结果
         * @return true 表示一行都没认出来（不等于识别失败）
         */
        [[nodiscard]] bool isEmpty() const noexcept;
    };

} // namespace GyanisScribe::Core
