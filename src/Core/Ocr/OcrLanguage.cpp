#include "Core/Ocr/OcrLanguage.h"

#include "Base/Text.h"

#include <array>
#include <cstddef>
#include <string_view>

namespace
{
    /// 标签与界面名按下标互指，两张表顺序必须一致
    constexpr std::array<std::string_view, 2> kLanguageTags   = {"zh-Hans", "en"};
    /// 界面名用母语自称（endonym），与系统语言列表的写法一致
    constexpr std::array<std::string_view, 2> kLanguageLabels = {"简体中文", "English"};
} // namespace

namespace GyanisScribe::Core
{

    QStringList supportedOcrLanguageTags()
    {
        // 标签是本程序对外的词表，后端各自的叫法在引擎内部映射，界面不接触映射表
        QStringList tags;
        for (const auto &tag: kLanguageTags)
        {
            tags.append(QString::fromUtf8(tag.data(), static_cast<int>(tag.size())));
        }
        return tags;
    }

    QString ocrLanguageLabel(const QString &tag)
    {
        for (std::size_t index = 0; index < kLanguageTags.size(); ++index)
        {
            if (QString::fromUtf8(kLanguageTags[index].data(), static_cast<int>(kLanguageTags[index].size())) == tag)
            {
                return GyanisScribe::Base::uiText(kLanguageLabels[index]);
            }
        }
        return tag;
    }

    QStringList ocrLanguageLabels(const QStringList &tags)
    {
        QStringList labels;
        for (const auto &tag: tags)
        {
            labels.append(ocrLanguageLabel(tag));
        }
        return labels;
    }

} // namespace GyanisScribe::Core
