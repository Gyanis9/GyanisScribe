#include "Core/Ocr/OcrTextExporter.h"

#include "Base/Paths.h"
#include "Base/Text.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSaveFile>

#include <format>

namespace GyanisScribe::Core
{

    QString toTxt(const OcrResult &result)
    {
        return result.text();
    }

    QString toJson(const OcrResult &result, const QSize &imageSize)
    {
        QJsonArray lineEntries;
        for (const auto &line: result.lines)
        {
            QJsonArray wordEntries;
            for (const auto &word: line.words)
            {
                QJsonObject wordEntry;
                wordEntry.insert(QStringLiteral("text"), word.text);
                wordEntry.insert(QStringLiteral("box"), QJsonObject{
                                                                {QStringLiteral("x"), word.boundingBox.x()},
                                                                {QStringLiteral("y"), word.boundingBox.y()},
                                                                {QStringLiteral("width"), word.boundingBox.width()},
                                                                {QStringLiteral("height"), word.boundingBox.height()},
                                                        });
                wordEntries.append(wordEntry);
            }

            QJsonObject lineEntry;
            lineEntry.insert(QStringLiteral("text"), line.text());
            lineEntry.insert(QStringLiteral("words"), wordEntries);
            lineEntries.append(lineEntry);
        }

        QJsonObject root;
        root.insert(QStringLiteral("language"), result.language);
        // 后端给不出这一路读数时导出 null：0 是一个读数，null 才说的是「这个后端不报置信度」
        root.insert(QStringLiteral("averageConfidence"), result.averageConfidence ? QJsonValue{*result.averageConfidence} : QJsonValue{});
        // 方框坐标只在原图那一套坐标里成立，尺寸一起存出去才可能核对
        root.insert(QStringLiteral("imageSize"), QJsonObject{
                                                         {QStringLiteral("width"), imageSize.width()},
                                                         {QStringLiteral("height"), imageSize.height()},
                                                 });
        root.insert(QStringLiteral("lines"), lineEntries);

        return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
    }

    Base::Expected<void> writeTextFile(const std::filesystem::path &filePath, const QString &text)
    {
        if (const auto parent = filePath.parent_path(); !parent.empty())
        {
            if (const auto ensured = Base::Paths::ensureDirectory(parent); !ensured)
            {
                return std::unexpected(ensured.error());
            }
        }

        QSaveFile output(Base::Paths::toDisplayText(filePath));
        if (!output.open(QIODevice::WriteOnly))
        {
            return std::unexpected(Base::Error{Base::ErrorCode::FileWriteFailed,
                                               GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("识别结果写不出去：{}（{}）。请换一个可写的目录，或直接复制到剪贴板"),
                                                                            Base::Paths::toDisplayText(filePath).toStdString(), output.errorString().toStdString())});
        }

        // 短写（磁盘满、配额到顶）不看返回值，就等于把半份识别结果当成保存成功交回去
        const auto payload = text.toUtf8();
        if (output.write(payload) != payload.size())
        {
            return std::unexpected(Base::Error{Base::ErrorCode::FileWriteFailed,
                                               GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("识别结果没写完：{}（{}）。请检查磁盘空间后重试"),
                                                                            Base::Paths::toDisplayText(filePath).toStdString(), output.errorString().toStdString())});
        }
        if (!output.commit())
        {
            return std::unexpected(Base::Error{Base::ErrorCode::FileWriteFailed,
                                               GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("识别结果未保存：{}（{}）。请检查磁盘空间后重试"),
                                                                            Base::Paths::toDisplayText(filePath).toStdString(), output.errorString().toStdString())});
        }
        return {};
    }

} // namespace GyanisScribe::Core
