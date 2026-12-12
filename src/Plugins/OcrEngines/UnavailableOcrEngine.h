/**
 * @file UnavailableOcrEngine.h
 * @brief 没有可用识别后端时的桩实现
 * @author Gyanis
 * @date 2026-10-09
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Text.h"
#include "Core/Ocr/IOcrEngine.h"

namespace GyanisScribe::Plugins
{

    /**
     * @brief 「本机认不出字」的那一份后端
     * @details 识别模型或运行库没就位、或本平台没有编进任何后端时用它：识别一律返回 DependencyMissing 并写清怎么补，
     *          而不是回一个空结果——空结果与「一行都没认出来」长得一样，用户会以为是图不清楚。
     */
    class UnavailableOcrEngine : public Core::IOcrEngine
    {
    public:
        /**
         * @brief 用给出的原因构造桩
         * @param reason 为什么没有后端，中文且要含替代做法
         */
        explicit UnavailableOcrEngine(
                QString reason = GyanisScribe::Base::uiText("本程序没有可用的文字识别后端。请重新安装本程序以恢复识别模型，或在设置的 OCR 页把模型目录指过去"));

        /**
         * @brief 析构桩
         */
        ~UnavailableOcrEngine() override;

        /**
         * @brief 固定交回显示名「无可用识别后端」，让人一眼看出本机缺后端；接口语义见 Core::IOcrEngine::name()
         * @return 「无可用识别后端」
         */
        [[nodiscard]] QString name() const override;

        /**
         * @brief 恒交回假：这份桩本身的存在就是「本机没有后端」；接口语义见 Core::IOcrEngine::isAvailable()
         * @return 恒为 false
         */
        [[nodiscard]] bool isAvailable() const override;

        /**
         * @brief 原样交回构造时传进来的那句话，不做改写；接口语义见 Core::IOcrEngine::unavailableReason()
         * @return 构造时给的那句话
         */
        [[nodiscard]] QString unavailableReason() const override;

        /**
         * @brief 恒交回空表：没有后端就没有可声明的语言；接口语义见 Core::IOcrEngine::supportedLanguages()
         * @return 空列表：没有后端就没有语言可言
         */
        [[nodiscard]] QStringList supportedLanguages() const override;

        /**
         * @brief 不碰入参，直接按构造时给的原因回 DependencyMissing；接口语义见 Core::IOcrEngine::recognize()
         * @param image 待识别图，本实现不使用
         * @param language 语言标签，本实现不使用
         * @return 恒为失败：DependencyMissing + 构造时给的原因
         */
        [[nodiscard]] Base::Expected<Core::OcrResult> recognize(const QImage &image, const QString &language) override;

    private:
        QString m_reason; ///< 为什么没有后端
    };

} // namespace GyanisScribe::Plugins
