/**
 * @file OcrLanguage.h
 * @brief 识别语言的平台中立词表：设置页下拉与默认档的真源
 * @author Gyanis
 * @date 2026-10-16
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QString>
#include <QStringList>

namespace GyanisScribe::Core
{

    /// 用户可见的默认语言标签（也是设置项 Ocr/Language 的默认值）
    constexpr const char *kDefaultOcrLanguage = "zh-Hans";

    /**
     * @brief 本程序认识的语言标签
     * @return 供设置页下拉用的标签列表，顺序即显示顺序
     */
    [[nodiscard]] QStringList supportedOcrLanguageTags();

    /**
     * @brief 语言标签的界面名
     * @param tag 语言标签，如 zh-Hans
     * @return 下拉框与状态行里出现的正式语言名，如 简体中文；认不出的标签原样返回
     * @details 标签与界面名分开：配置、导出与后端映射只认标签，改界面叫法不该动已经写下的配置；
     *          认不出的标签原样交出，旧配置里的值不会在界面变成空白
     */
    [[nodiscard]] QString ocrLanguageLabel(const QString &tag);

    /**
     * @brief 一组语言标签的界面名
     * @param tags 语言标签
     * @return 逐个换成界面名后的列表，顺序不变；提示里列举可用语言时用
     */
    [[nodiscard]] QStringList ocrLanguageLabels(const QStringList &tags);

} // namespace GyanisScribe::Core
