#include "Core/History/HistoryStore.h"

#include "Base/Logger.h"
#include "Base/Paths.h"
#include "Base/Text.h"

#include <QByteArray>
#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>
#include <format>
#include <string>

namespace
{
    using GyanisScribe::Base::Error;
    using GyanisScribe::Base::ErrorCode;
    using GyanisScribe::Base::Expected;
    using GyanisScribe::Core::HistoryEntry;

    /// 清单里各字段的键名：写在纸上就是协议，改名等于换格式
    constexpr const char *kRootKeyEntries = "entries";
    constexpr const char *kKeyPath        = "path";
    constexpr const char *kKeyKind        = "kind";
    constexpr const char *kKeyMoment      = "moment";
    constexpr const char *kKeyWidth       = "width";
    constexpr const char *kKeyHeight      = "height";

    /**
     * @brief 造一条带中文文案的错误
     * @param code 错误码
     * @param message 说清原因与下一步的那句话
     * @return 填好的 Error
     */
    Error makeError(const ErrorCode code, std::string message)
    {
        return Error{.code = code, .message = std::move(message)};
    }

    /// 成品路径在清单里的写法：通用分隔符 + UTF-8 字节
    std::string pathToText(const std::filesystem::path &path)
    {
        const auto utf8 = path.generic_u8string();
        return std::string{reinterpret_cast<const char *>(utf8.data()), utf8.size()};
    }

    /**
     * @brief 把清单里的 UTF-8 路径读回 path
     * @param text 清单里的那串字符
     * @return 成品路径
     * @details 走 u8string 而不是 narrow string：Windows 上 narrow 会按本地 ANSI 码页解释，
     *          中文用户名下的截图目录就变成另一条不存在的路。
     */
    std::filesystem::path pathFromText(const QString &text)
    {
        const auto utf8 = text.toUtf8();
        return std::filesystem::path{std::u8string{reinterpret_cast<const char8_t *>(utf8.constData()), static_cast<std::size_t>(utf8.size())}};
    }

    /**
     * @brief 给一条坏记录的原因补上清单位置与修复办法
     * @param problem 逐条解析时记下的原因
     * @param manifestPath 清单文件位置
     * @return 可直接进日志与气泡的一句话
     * @details 只说「第几条」时用户不知道去改哪份文件；点名路径并给出改记录、删清单两条路，
     *          日志与界面共用这一份文案，不必各自再拼。
     */
    std::string withPlaceToFix(std::string problem, const std::filesystem::path &manifestPath)
    {
        return GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("{}。清单：{}。请修正该条记录，或删除该清单文件让软件重建（输出文件不受影响）"), problem,
                                            pathToText(manifestPath));
    }
} // namespace

namespace GyanisScribe::Core
{
    HistoryStore::HistoryStore(std::filesystem::path storagePath) : m_storagePath(std::move(storagePath))
    {
    }

    std::filesystem::path HistoryStore::defaultStoragePath()
    {
        return Base::Paths::applicationDataDirectory() / "history.json";
    }

    Expected<HistoryLoadResult> HistoryStore::load(const HistoryRetentionPolicy &policy, const QDateTime &now) const
    {
        auto raw = readRaw();
        if (!raw)
        {
            return Expected<HistoryLoadResult>{std::unexpected{raw.error()}};
        }

        // 成品已经不在了的记录先丢掉：列表里点一张不存在的图，比列表少一条更难解释
        const auto before = raw->entries.size();
        // 读不到不等于文件不见了：网络盘断开或暂时没权限时 stat 会失败，这时保留条目并记一笔，
        // 不能凭一个 error_code 把用户历史里的记录删掉。只有确定不存在（exists==false 且无错）才丢弃。
        int existenceErrors = 0;
        raw->entries.erase(std::remove_if(raw->entries.begin(), raw->entries.end(),
                                           [&existenceErrors](const HistoryEntry &entry)
                                           {
                                               std::error_code existsError;
                                               const bool      exists = std::filesystem::exists(entry.filePath, existsError);
                                               if (existsError)
                                               {
                                                   ++existenceErrors;
                                                   Base::Logger::warning(std::format("检查历史成品是否存在时出错，本次先保留该条：{}（{}）", pathToText(entry.filePath),
                                                                                    existsError.message()));
                                                   return false;
                                               }
                                               return !exists;
                                           }),
                           raw->entries.end());
        if (existenceErrors > 0)
        {
            Base::Logger::warning(std::format("历史里有 {} 条成品暂时无法检查是否存在，这次仍照常列出", existenceErrors));
        }
        if (const auto dropped = before - raw->entries.size(); dropped > 0)
        {
            Base::Logger::info(std::format("历史清单里有 {} 条的成品文件已经不在了，这次不再列出", dropped));
        }

        return Expected<HistoryLoadResult>{HistoryLoadResult{
                .entries        = pruneForPolicy(raw->entries, policy, now),
                .skippedRecords = raw->skipped,
                .firstProblem   = std::move(raw->firstProblem),
        }};
    }

    Expected<void> HistoryStore::append(const HistoryEntry &entry, const HistoryRetentionPolicy &policy, const QDateTime &now)
    {
        auto raw = readRaw();
        if (!raw)
        {
            return Expected<void>{std::unexpected{raw.error()}};
        }

        // 同一路径只留一条：同一张图被记进两次时，后写的这条覆盖前一条，而不是并列两行
        raw->entries.erase(std::remove_if(raw->entries.begin(), raw->entries.end(), [&entry](const HistoryEntry &existing) { return existing.filePath == entry.filePath; }),
                           raw->entries.end());
        raw->entries.push_back(entry);

        return writeRaw(pruneForPolicy(raw->entries, policy, now), raw->badRecords);
    }

    Expected<void> HistoryStore::remove(const std::filesystem::path &filePath)
    {
        auto raw = readRaw();
        if (!raw)
        {
            return Expected<void>{std::unexpected{raw.error()}};
        }

        const auto found = std::ranges::find(raw->entries, filePath, &HistoryEntry::filePath);
        if (found == raw->entries.end())
        {
            return Expected<void>{std::unexpected{
                    makeError(ErrorCode::InvalidArgument,
                              GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("历史清单里没有这条记录：{}。请刷新列表后再试一次"), pathToText(filePath)))}};
        }

        raw->entries.erase(found);
        return writeRaw(raw->entries, raw->badRecords);
    }

    Expected<void> HistoryStore::clear()
    {
        // 原子替换那条路已经由 writeRaw 兜着：空清单也走同一次替换，不留「先清空再写」的中间窗口。
        // 坏记录也在这里一并丢掉：用户点的是清空整份清单，不是只清读得懂的那一半
        return writeRaw({}, {});
    }

    Expected<HistoryStore::RawHistory> HistoryStore::readRaw() const
    {
        std::error_code existsError;
        const bool manifestExists = std::filesystem::exists(m_storagePath, existsError);
        if (existsError)
        {
            // 查不到「有没有」不是「没有」：按空表返回再写回去会把整份历史清单覆盖成空。
            return Expected<RawHistory>{std::unexpected{makeError(
                    ErrorCode::FileWriteFailed,
                    GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("无法检查历史清单是否存在：{}（{}）。请确认路径可访问后重试；这次不会覆盖或清空它"),
                                                 pathToText(m_storagePath), existsError.message()))}};
        }
        if (!manifestExists)
        {
            return Expected<RawHistory>{RawHistory{}};
        }

        QFile file{QString::fromStdWString(m_storagePath.wstring())};
        if (!file.open(QIODevice::ReadOnly))
        {
            return Expected<RawHistory>{std::unexpected{
                    makeError(ErrorCode::FileWriteFailed,
                              GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("无法打开历史清单：{}。请检查该文件是否被其他程序占用，或删除该文件让软件重建。"),
                                                           pathToText(m_storagePath)))}};
        }
        const auto bytes = file.readAll();
        if (file.error() != QFileDevice::NoError)
        {
            Base::Logger::warning(std::format("读历史清单时出错：{}（{}）", pathToText(m_storagePath), file.errorString().toStdString()));
            return Expected<RawHistory>{std::unexpected{makeError(
                    ErrorCode::FileWriteFailed,
                    GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("读取历史清单时出错：{}。请检查该文件是否被其他程序占用，或删除该文件让软件重建。"),
                                                 pathToText(m_storagePath)))}};
        }

        const auto document = QJsonDocument::fromJson(bytes);
        if (document.isNull() || !document.isObject())
        {
            return Expected<RawHistory>{std::unexpected{makeError(
                    ErrorCode::InvalidArgument,
                    GyanisScribe::Base::uiFormat(
                            GyanisScribe::Base::uiTextUtf8("历史清单格式无效：{}。可删除该文件让软件重建（输出文件不受影响），或按 {{\"entries\": [...]}} 的结构修复"),
                            pathToText(m_storagePath)))}};
        }

        const auto entries = document.object().value(QLatin1String{kRootKeyEntries});
        if (!entries.isArray())
        {
            return Expected<RawHistory>{std::unexpected{makeError(
                    ErrorCode::InvalidArgument,
                    GyanisScribe::Base::uiFormat(
                            GyanisScribe::Base::uiTextUtf8("历史清单格式无效：{}。entries 字段缺失或不是数组；可删除该文件让软件重建（输出文件不受影响），或按 {{\"entries\": [...]}} 的结构修复"),
                            pathToText(m_storagePath)))}};
        }
        const auto array = entries.toArray();
        RawHistory raw;
        raw.entries.reserve(static_cast<int>(array.size()));
        // 单条读不懂只跳过这一条：原始 JSON 一并留下，下一次写回时原样接上，用户还有机会修好它
        const auto skipRecord = [&raw, &array](const int index, std::string problem)
        {
            raw.badRecords.append(array.at(index));
            ++raw.skipped;
            if (raw.firstProblem.empty())
            {
                raw.firstProblem = std::move(problem);
            }
        };
        for (auto index = 0; index < array.size(); ++index)
        {
            const auto item       = array.at(index).toObject();
            const auto pathText   = item.value(QLatin1String{kKeyPath}).toString();
            const auto kindText   = item.value(QLatin1String{kKeyKind}).toString();
            const auto momentText = item.value(QLatin1String{kKeyMoment}).toString();
            if (pathText.isEmpty() || kindText.isEmpty() || momentText.isEmpty())
            {
                skipRecord(index, GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("历史清单第 {} 条缺 path、kind 或 moment"), index + 1));
                continue;
            }

            auto kind = parseHistoryKind(kindText.toStdString());
            if (!kind)
            {
                skipRecord(index, GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("历史清单第 {} 条：{}"), index + 1, kind.error().message));
                continue;
            }
            const auto moment = QDateTime::fromString(momentText, Qt::ISODateWithMs);
            if (!moment.isValid())
            {
                skipRecord(index, GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("历史清单第 {} 条的时间 \"{}\" 无法读取。请用 2026-10-10T08:30:00.000 这种写法"),
                                                               index + 1, momentText.toStdString()));
                continue;
            }

            raw.entries.push_back(HistoryEntry{
                    .moment   = moment,
                    .kind     = *kind,
                    .filePath = pathFromText(pathText),
                    .size     = QSize{item.value(QLatin1String{kKeyWidth}).toInt(), item.value(QLatin1String{kKeyHeight}).toInt()},
            });
        }
        if (!raw.firstProblem.empty())
        {
            raw.firstProblem = withPlaceToFix(std::move(raw.firstProblem), m_storagePath);
        }

        return Expected<RawHistory>{std::move(raw)};
    }

    Expected<void> HistoryStore::writeRaw(const QVector<HistoryEntry> &entries, const QJsonArray &badRecords) const
    {
        QJsonArray array;
        for (const auto &entry: entries)
        {
            QJsonObject item;
            item.insert(QLatin1String{kKeyPath}, QString::fromStdString(pathToText(entry.filePath)));
            item.insert(QLatin1String{kKeyKind}, QString::fromUtf8(historyKindToken(entry.kind).data(), static_cast<qsizetype>(historyKindToken(entry.kind).size())));
            item.insert(QLatin1String{kKeyMoment}, entry.moment.toString(Qt::ISODateWithMs));
            item.insert(QLatin1String{kKeyWidth}, entry.size.width());
            item.insert(QLatin1String{kKeyHeight}, entry.size.height());
            array.append(item);
        }
        // 坏记录原样接在好记录后面：它们仍是用户文件的一部分，只有 clear() 才整份丢弃
        for (const auto &record: badRecords)
        {
            array.append(record);
        }

        QJsonObject root;
        root.insert(QLatin1String{kRootKeyEntries}, array);

        std::error_code directoryError;
        std::filesystem::create_directories(m_storagePath.parent_path(), directoryError);
        // 目录建不起来还在往下走，报出来的会是「打开文件失败」，把真正的原因盖掉
        if (directoryError)
        {
            Base::Logger::error(std::format("历史目录建不了：{}（{}）", pathToText(m_storagePath.parent_path()), directoryError.message()));
        }

        // QSaveFile 先写临时名、成功才替换：中途失败留下截断清单，下次启动就连历史都读不出
        QSaveFile file{QString::fromStdWString(m_storagePath.wstring())};
        if (!file.open(QIODevice::WriteOnly))
        {
            Base::Logger::error(std::format("历史清单写不了：{}", pathToText(m_storagePath)));
            return Expected<void>{std::unexpected{
                    makeError(ErrorCode::FileWriteFailed,
                              GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("历史清单写不了：{}。请确认这个目录还能写，或先把软件设的截图目录改到一个可写位置"),
                                                           pathToText(m_storagePath)))}};
        }
        // 短写会留下「清单看起来写成了、其实少了尾巴」的状态：commit 只看替换成没成
        const auto payload = QJsonDocument{root}.toJson(QJsonDocument::Indented);
        if (file.write(payload) != payload.size())
        {
            Base::Logger::error(std::format("历史清单没写完：{}", pathToText(m_storagePath)));
            return Expected<void>{std::unexpected{
                    makeError(ErrorCode::FileWriteFailed,
                              GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("历史清单没写完：{}。请检查磁盘空间，或换一个可写的目录"),
                                                           pathToText(m_storagePath)))}};
        }
        if (!file.commit())
        {
            return Expected<void>{std::unexpected{
                    makeError(ErrorCode::FileWriteFailed,
                              GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("历史清单无法保存：{}。请重试一次，或换一个可写的目录"), pathToText(m_storagePath)))}};
        }
        return Expected<void>{};
    }

} // namespace GyanisScribe::Core
