#include "Core/History/HistoryRules.h"
#include "Core/History/HistoryStore.h"
#include "Core/History/HistoryTypes.h"

#include "Core/Settings/SettingsKeys.h"
#include "Core/Settings/SettingsStore.h"

#include <gtest/gtest.h>

#include <QDate>
#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTime>
#include <QVariant>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#ifdef _WIN32
#include <process.h>
#endif

using GyanisScribe::Core::HistoryEntry;
using GyanisScribe::Core::HistoryKind;
using GyanisScribe::Core::historyKindLabel;
using GyanisScribe::Core::historyKindToken;
using GyanisScribe::Core::HistoryRetentionPolicy;
using GyanisScribe::Core::HistoryStore;
using GyanisScribe::Core::kDefaultMaximumEntries;
using GyanisScribe::Core::kDefaultRetentionDays;
using GyanisScribe::Core::matchesFilter;
using GyanisScribe::Core::parseHistoryKind;
using GyanisScribe::Core::policyFromSettings;
using GyanisScribe::Core::pruneForPolicy;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Core::sortNewestFirst;

namespace
{
    /// 一个固定的判「过期」用的时刻：用例里的时间一律由调用方给，不靠机器时钟
    const QDateTime kNow{QDate{2026, 10, 10}, QTime{12, 0}};

    /// 「两个上限都放开」的策略写法，避免用默认值当不限（默认值是 200 条 / 30 天）
    const HistoryRetentionPolicy kNoLimits{.maximumEntries = 0, .retentionDays = 0};

    /**
     * @brief 路径在清单与提示里的写法：通用分隔符 + UTF-8
     * @param path 要换算的路径
     * @return 与 HistoryStore 落盘那一套相同的字符串
     * @details 用 u8string 而不是 generic_string()：Windows 上临时目录一旦落在装不下的码页里，
     *          narrow 版本会换成另一串字节，路径断言就白比了。
     */
    std::string pathTextOf(const std::filesystem::path &path)
    {
        const auto utf8 = path.generic_u8string();
        return std::string{reinterpret_cast<const char *>(utf8.data()), utf8.size()};
    }

    /**
     * @brief 读回清单里的 entries 数组
     * @param manifestPath 清单路径
     * @return 读到的数组；文件不在、打不开或根不是对象时返回空
     * @details 用 optional 而不是空数组：清单消失或写成坏 JSON 时，空数组会让「清空后没有记录」
     *          这类断言假绿——要测的恰恰是文件还在且形状对。
     */
    std::optional<QJsonArray> manifestEntries(const std::filesystem::path &manifestPath)
    {
        QFile file{QString::fromStdWString(manifestPath.wstring())};
        if (!file.open(QIODevice::ReadOnly))
        {
            return std::nullopt;
        }
        const auto document = QJsonDocument::fromJson(file.readAll());
        if (!document.isObject())
        {
            return std::nullopt;
        }
        return document.object().value(QStringLiteral("entries")).toArray();
    }

    /// 把 entries 数组写成一份清单：用例造前提共用这一处，省得每处各抄一遍落盘
    void writeManifest(const std::filesystem::path &manifestPath, const QJsonArray &entries)
    {
        QJsonObject root;
        root.insert(QStringLiteral("entries"), entries);
        QFile file{QString::fromStdWString(manifestPath.wstring())};
        ASSERT_TRUE(file.open(QIODevice::WriteOnly)) << "造不出用例前提：清单写不进去";
        file.write(QJsonDocument{root}.toJson());
    }

    /// 一条字段齐全、读得懂的记录
    QJsonObject goodRecord(const std::filesystem::path &artifact)
    {
        QJsonObject record;
        record.insert(QStringLiteral("path"), QString::fromStdString(pathTextOf(artifact)));
        record.insert(QStringLiteral("kind"), QStringLiteral("Screenshot"));
        record.insert(QStringLiteral("moment"), QStringLiteral("2026-10-10T12:00:00.000"));
        record.insert(QStringLiteral("width"), 10);
        record.insert(QStringLiteral("height"), 10);
        return record;
    }

    /// 造一条记录；路径由调用方给，是否真的存在由用例决定
    HistoryEntry makeEntry(const std::string &name, const int daysAgo, const HistoryKind kind)
    {
        return HistoryEntry{
                .moment   = kNow.addDays(-daysAgo),
                .kind     = kind,
                .filePath = std::filesystem::path{name},
                .size     = QSize{800, 600},
        };
    }

    /**
     * @brief 给每条用例一份独立的临时目录
     * @details 历史清单与假成品文件都是共用资源，并行跑（ctest -j）时两条用例写同一份
     *          history.json 会互相裁掉对方的记录。
     */
    class HistoryFixture : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            m_directory = std::filesystem::temp_directory_path() / std::format("GyanisScribe-History-{}", ::testing::UnitTest::GetInstance()->current_test_info()->name());
            std::error_code cleanup;
            std::filesystem::remove_all(m_directory, cleanup);
            std::filesystem::create_directories(m_directory);
            m_storePath = m_directory / "history.json";
        }

        void TearDown() override
        {
            std::error_code cleanup;
            std::filesystem::remove_all(m_directory, cleanup);
        }

        /// 在临时目录里放一份「成品文件」，让 exists() 认它
        [[nodiscard]] std::filesystem::path makeArtifact(const std::string &name) const
        {
            const auto path = m_directory / name;
            std::ofstream{path} << "x";
            return path;
        }

        [[nodiscard]] std::filesystem::path storePath() const
        {
            return m_storePath;
        }

        std::filesystem::path m_directory; ///< 本用例的临时目录
        std::filesystem::path m_storePath; ///< 历史清单路径
    };

#ifdef _WIN32
    /**
     * @brief 用 ACL 临时拒绝所有人读目录，让目录里条目的 stat 返回 ERROR_ACCESS_DENIED
     * @details 没有可注入的 stat 接口时，这是复现「网络盘断开 / 无权限」最接近的窗口行为；
     *          析构时恢复，用例中途失败也不会把临时目录锁死。
     */
    class TemporaryAclDeny
    {
    public:
        explicit TemporaryAclDeny(const std::filesystem::path &directory) : m_directory(directory)
        {
            m_active = run(L"/deny \"*S-1-1-0:(OI)(CI)(F)\"");
        }

        ~TemporaryAclDeny()
        {
            restore();
        }

        TemporaryAclDeny(const TemporaryAclDeny &)            = delete;
        TemporaryAclDeny &operator=(const TemporaryAclDeny &) = delete;

        [[nodiscard]] bool active() const
        {
            return m_active;
        }

        void restore()
        {
            if (m_active)
            {
                m_active = false;
                (void)run(L"/remove:d \"*S-1-1-0\"");
            }
        }

    private:
        [[nodiscard]] bool run(const std::wstring &arguments) const
        {
            const std::wstring command = L"icacls \"" + m_directory.wstring() + L"\" " + arguments + L" > nul 2>&1";
            return ::_wsystem(command.c_str()) == 0;
        }

        std::filesystem::path m_directory;
        bool                  m_active = false;
    };
#endif

} // namespace

/**
 * @brief 钉住类别的存储标记与中文名各归一处，且能互相读回
 * @details 标记写进盘、中文名给人看；两者混用会让改一次中文文案等于换一次文件格式。
 */
TEST(HistoryKindTable, TokensRoundTripAndLabelsAreChinese)
{
    EXPECT_EQ(historyKindToken(HistoryKind::Screenshot), "Screenshot");
    EXPECT_EQ(historyKindToken(HistoryKind::Recording), "Recording");
    EXPECT_EQ(historyKindLabel(HistoryKind::Screenshot), QString::fromUtf8("截图"));
    EXPECT_EQ(historyKindLabel(HistoryKind::Recording), QString::fromUtf8("录屏"));

    for (const auto kind: {HistoryKind::Screenshot, HistoryKind::Recording})
    {
        const auto parsed = parseHistoryKind(historyKindToken(kind));
        ASSERT_TRUE(static_cast<bool>(parsed));
        EXPECT_EQ(*parsed, kind);
    }

    const auto rejected = parseHistoryKind("picture");
    ASSERT_FALSE(static_cast<bool>(rejected));
    EXPECT_NE(rejected.error().message.find("Screenshot"), std::string::npos) << "拒绝文案要把可用标记列出来";
    EXPECT_NE(rejected.error().message.find("Recording"), std::string::npos);
}

/**
 * @brief 钉住列表次序是时间倒序、同一时刻按路径升序
 * @details 并列时不给确定次序，同一份历史文件两次运行会给出不同列表，用例钉不住也就算了，
 *          用户也会以为记录在自己换位。
 */
TEST(HistoryOrdering, NewestFirstWithDeterministicTieBreak)
{
    QVector<HistoryEntry> table;
    table.push_back(makeEntry("a-old", 5, HistoryKind::Screenshot));
    table.push_back(makeEntry("z-new", 0, HistoryKind::Recording));
    table.push_back(makeEntry("b-same-second", 1, HistoryKind::Screenshot));
    table.push_back(makeEntry("a-same-second", 1, HistoryKind::Screenshot));

    sortNewestFirst(table);

    ASSERT_EQ(table.size(), 4);
    EXPECT_EQ(table[0].filePath.filename().string(), "z-new");
    EXPECT_EQ(table[1].filePath.filename().string(), "a-same-second") << "同一时刻按路径升序，a 在 b 前";
    EXPECT_EQ(table[2].filePath.filename().string(), "b-same-second");
    EXPECT_EQ(table[3].filePath.filename().string(), "a-old");
}

/**
 * @brief 钉住保留策略的两条上限与「0 表示不限」
 * @details 先按时长再按条数；0 走保留而不是清空——把 0 当成「一条都不留」会让用户的整片历史消失。
 */
TEST(HistoryPolicy, LimitsApplyAsDaysThenCountWithZeroMeaningUnlimited)
{
    QVector<HistoryEntry> table;
    table.push_back(makeEntry("newest.png", 0, HistoryKind::Screenshot));
    table.push_back(makeEntry("middle.png", 3, HistoryKind::Screenshot));
    table.push_back(makeEntry("oldest.png", 40, HistoryKind::Screenshot));

    const auto counted = pruneForPolicy(table, HistoryRetentionPolicy{.maximumEntries = 2, .retentionDays = 0}, kNow);
    ASSERT_EQ(counted.size(), 2);
    EXPECT_EQ(counted[0].filePath.filename().string(), "newest.png");
    EXPECT_EQ(counted[1].filePath.filename().string(), "middle.png");

    const auto dated = pruneForPolicy(table, HistoryRetentionPolicy{.maximumEntries = 0, .retentionDays = 10}, kNow);
    ASSERT_EQ(dated.size(), 2) << "40 天前那条已过 10 天的窗口";
    EXPECT_EQ(dated[1].filePath.filename().string(), "middle.png");

    const auto unlimited = pruneForPolicy(table, HistoryRetentionPolicy{.maximumEntries = 0, .retentionDays = 0}, kNow);
    EXPECT_EQ(unlimited.size(), 3) << "两个上限都是 0 时必须一条都不裁";
}

/**
 * @brief 钉住配置里的保留策略读法：缺省给默认值，负数按不限并留话
 * @details 把 -1 当成「最多 -1 条」会让刚写进去的下一条立刻被裁掉，看起来像历史功能坏了。
 */
TEST_F(HistoryFixture, PolicyReadingDefaultsAndNegativeFallsBackToUnlimited)
{
    const auto    iniPath = m_directory / "settings.ini";
    SettingsStore store{iniPath};

    EXPECT_EQ(policyFromSettings(store).maximumEntries, kDefaultMaximumEntries);
    EXPECT_EQ(policyFromSettings(store).retentionDays, kDefaultRetentionDays);

    ASSERT_TRUE(static_cast<bool>(store.setValue(GyanisScribe::Core::kHistoryMaximumEntries, QVariant{3})));
    ASSERT_TRUE(static_cast<bool>(store.setValue(GyanisScribe::Core::kHistoryRetentionDays, QVariant{-7})));
    ASSERT_TRUE(store.sync().has_value());

    const auto policy = policyFromSettings(store);
    EXPECT_EQ(policy.maximumEntries, 3);
    EXPECT_EQ(policy.retentionDays, 0) << "负天数按「不限时长」处理，不当上限用";
}

/**
 * @brief 钉住筛选同时查文件名、类别中文名与日期
 * @details 用户记得的是「上周的截图」而不是文件名；三处都不查的筛选等于只能按文件名找。
 */
TEST(HistoryFilter, QueryMatchesNameKindLabelAndDate)
{
    const auto entry = makeEntry("GyanisScribe_20261010_083000_000.png", 0, HistoryKind::Screenshot);

    EXPECT_TRUE(matchesFilter(entry, QString{}, std::nullopt));
    EXPECT_TRUE(matchesFilter(entry, QStringLiteral("20261010"), std::nullopt));
    EXPECT_TRUE(matchesFilter(entry, QStringLiteral("scribe_"), std::nullopt)) << "文件名匹配不分大小写";
    EXPECT_TRUE(matchesFilter(entry, QString::fromUtf8("截图"), std::nullopt));
    EXPECT_TRUE(matchesFilter(entry, QStringLiteral("2026-10-10"), std::nullopt));
    EXPECT_FALSE(matchesFilter(entry, QStringLiteral("录屏"), std::nullopt));
    EXPECT_FALSE(matchesFilter(entry, QStringLiteral("不存在的词"), std::nullopt));

    EXPECT_TRUE(matchesFilter(entry, QString{}, HistoryKind::Screenshot));
    EXPECT_FALSE(matchesFilter(entry, QString{}, HistoryKind::Recording));
}

/**
 * @brief 钉住写进去的记录能原样读回来
 * @details 时间、类别、尺寸、路径四个字段就是「重新贴图」与「重新识别」需要的全部信息，
 *          少一个就得回去打开文件才知道那张图是什么。
 */
TEST_F(HistoryFixture, StoreRoundTripsEveryField)
{
    HistoryStore store{storePath()};
    const auto   artifact = makeArtifact("shot.png");
    const auto   entry    = HistoryEntry{.moment = kNow, .kind = HistoryKind::Recording, .filePath = artifact, .size = QSize{1280, 720}};

    ASSERT_TRUE(static_cast<bool>(store.append(entry, kNoLimits, kNow)));

    const auto loaded = store.load(kNoLimits, kNow);
    ASSERT_TRUE(static_cast<bool>(loaded));
    ASSERT_EQ(loaded->entries.size(), 1);
    EXPECT_EQ(loaded->entries[0].moment, kNow);
    EXPECT_EQ(loaded->entries[0].kind, HistoryKind::Recording);
    EXPECT_EQ(loaded->entries[0].filePath, artifact);
    EXPECT_EQ(loaded->entries[0].size, QSize(1280, 720));
    EXPECT_EQ(loaded->skippedRecords, 0);
}

/**
 * @brief 钉住成品被用户删掉之后不再列出这一条
 * @details 点一张不存在的图，界面上是什么都不出；少列一条至少不会误导。
 */
TEST_F(HistoryFixture, StoreDropsRecordsWhoseFileIsGone)
{
    HistoryStore store{storePath()};
    const auto   kept = makeArtifact("kept.png");

    ASSERT_TRUE(static_cast<bool>(store.append(HistoryEntry{.moment = kNow, .kind = HistoryKind::Screenshot, .filePath = kept, .size = QSize{10, 10}}, kNoLimits, kNow)));
    ASSERT_TRUE(static_cast<bool>(
            store.append(HistoryEntry{.moment = kNow.addDays(-1), .kind = HistoryKind::Screenshot, .filePath = m_directory / "gone.png", .size = QSize{10, 10}}, kNoLimits, kNow)));

    const auto loaded = store.load(kNoLimits, kNow);
    ASSERT_TRUE(static_cast<bool>(loaded));
    EXPECT_EQ(loaded->entries.size(), 1) << "文件不在的那条不该出现在列表里";
    EXPECT_EQ(loaded->entries[0].filePath, kept);
}

/**
 * @brief 钉住「检查成品存在时 stat 失败」不能当成成品已删除：记录保留，不因网络盘或权限抖动丢历史
 * @details Windows 上非法路径字符会被 STL 当作「不存在」并清掉 error_code，造不出 stat 失败；
 *          这里用 ACL 临时拒绝读目录（子项 stat 返回 ERROR_ACCESS_DENIED），这才是断网/无权限的真实形态。
 *          恢复 ACL 的动作在析构里做，断言提前返回也不会把临时目录锁死。
 */
TEST_F(HistoryFixture, StoreKeepsRecordsWhoseExistenceCheckFailed)
{
#ifndef _WIN32
    GTEST_SKIP() << "用 ACL 制造 stat 失败是 Windows 行为";
#else
    HistoryStore store{storePath()};
    const auto   kept   = makeArtifact("kept.png");
    const auto   locked = m_directory / "locked";
    std::filesystem::create_directories(locked);
    const auto probe = locked / "artifact.png";
    std::ofstream{probe} << "x";
    const TemporaryAclDeny deny{locked};
    if (!deny.active())
    {
        GTEST_SKIP() << "这台机器上 icacls 拒绝目录读取失败，造不出 stat 出错的前提";
    }
    std::error_code probeError;
    ASSERT_FALSE(std::filesystem::exists(probe, probeError));
    ASSERT_TRUE(static_cast<bool>(probeError)) << "前提不成立：这个路径居然 stat 成功了";

    ASSERT_TRUE(static_cast<bool>(store.append(HistoryEntry{.moment = kNow, .kind = HistoryKind::Screenshot, .filePath = kept, .size = QSize{10, 10}}, kNoLimits, kNow)));
    ASSERT_TRUE(static_cast<bool>(store.append(HistoryEntry{.moment = kNow, .kind = HistoryKind::Screenshot, .filePath = probe, .size = QSize{10, 10}}, kNoLimits, kNow)));

    const auto loaded = store.load(kNoLimits, kNow);
    ASSERT_TRUE(static_cast<bool>(loaded)) << loaded.error().message;
    EXPECT_EQ(loaded->entries.size(), 2) << "stat 报错不等于文件不见，这条记录应保留";
    EXPECT_TRUE(std::ranges::any_of(loaded->entries, [&probe](const HistoryEntry &entry) { return entry.filePath == probe; }));
#endif
}

/**
 * @brief 钉住清单本身 stat 失败时整体报错、不返回空表：否则下一次写入会把用户清单覆盖成空
 */
TEST_F(HistoryFixture, StoreLoadReportsAnUncheckableManifestInsteadOfAnEmptyHistory)
{
#ifndef _WIN32
    GTEST_SKIP() << "用 ACL 制造 stat 失败是 Windows 行为";
#else
    const auto locked = m_directory / "locked";
    std::filesystem::create_directories(locked);
    const auto storePath = locked / "history.json";
    {
        std::ofstream{storePath} << R"({"entries": []})";
    }
    HistoryStore       store{storePath};
    TemporaryAclDeny   deny{locked};
    if (!deny.active())
    {
        GTEST_SKIP() << "这台机器上 icacls 拒绝目录读取失败，造不出 stat 出错的前提";
    }

    const auto loaded = store.load(kNoLimits, kNow);
    ASSERT_FALSE(static_cast<bool>(loaded));
    EXPECT_NE(loaded.error().message.find("无法检查历史清单"), std::string::npos) << loaded.error().message;

    const auto cleared = store.clear();
    EXPECT_FALSE(static_cast<bool>(cleared)) << "清单读不到时也不该假装清空成功";

    deny.restore();
    const auto recovered = store.load(kNoLimits, kNow);
    ASSERT_TRUE(static_cast<bool>(recovered)) << recovered.error().message;
    EXPECT_TRUE(recovered->entries.isEmpty());
#endif
}
 
 /**
 * @brief 钉住追加时按路径去重并按策略裁剪
 * @details 同一路径记两条会让删除一次只去掉一半；裁剪发生在写入之前，清单不会无限长。
 */
TEST_F(HistoryFixture, StoreReplacesSamePathAndPrunesOnAppend)
{
    HistoryStore store{storePath()};
    const auto   first  = makeArtifact("a.png");
    const auto   second = makeArtifact("b.png");
    const auto   third  = makeArtifact("c.png");
    const auto   policy = HistoryRetentionPolicy{.maximumEntries = 2, .retentionDays = 0};

    ASSERT_TRUE(static_cast<bool>(store.append(HistoryEntry{.moment = kNow.addDays(-2), .kind = HistoryKind::Screenshot, .filePath = first, .size = QSize{10, 10}}, policy, kNow)));
    ASSERT_TRUE(
            static_cast<bool>(store.append(HistoryEntry{.moment = kNow.addDays(-1), .kind = HistoryKind::Screenshot, .filePath = second, .size = QSize{10, 10}}, policy, kNow)));
    ASSERT_TRUE(static_cast<bool>(store.append(HistoryEntry{.moment = kNow, .kind = HistoryKind::Screenshot, .filePath = third, .size = QSize{10, 10}}, policy, kNow)));

    const auto loaded = store.load(policy, kNow);
    ASSERT_TRUE(static_cast<bool>(loaded));
    ASSERT_EQ(loaded->entries.size(), 2);
    EXPECT_EQ(loaded->entries[0].filePath, third);
    EXPECT_EQ(loaded->entries[1].filePath, second) << "最旧的一条已被条数上限裁掉";

    // 同一张图再记一次：换成新的时间，而不是并列两条
    ASSERT_TRUE(static_cast<bool>(store.append(HistoryEntry{.moment = kNow.addSecs(60), .kind = HistoryKind::Screenshot, .filePath = third, .size = QSize{20, 20}}, policy, kNow)));
    const auto again = store.load(policy, kNow);
    ASSERT_TRUE(static_cast<bool>(again));
    ASSERT_EQ(again->entries.size(), 2);
    EXPECT_EQ(again->entries[0].filePath, third) << "同一路径只能有一条，第二条不该是同一张图的旧记录";
    EXPECT_EQ(again->entries[1].filePath, second);
    EXPECT_EQ(again->entries[0].size, QSize(20, 20));
}

/**
 * @brief 钉住删除只去掉记录、不碰成品文件，且删不存在的项要报错
 * @details 用户的图由用户自己删；报「删掉了」而文件还在，或反过来静默删文件，都是最难查的那种不一致。
 */
TEST_F(HistoryFixture, RemoveClearsRecordOnlyAndRejectsUnknownPath)
{
    HistoryStore store{storePath()};
    const auto   artifact = makeArtifact("only-record.png");
    ASSERT_TRUE(static_cast<bool>(store.append(HistoryEntry{.moment = kNow, .kind = HistoryKind::Screenshot, .filePath = artifact, .size = QSize{10, 10}}, kNoLimits, kNow)));

    ASSERT_TRUE(static_cast<bool>(store.remove(artifact)));
    EXPECT_TRUE(std::filesystem::exists(artifact)) << "从历史里删掉不等于把成品文件删了";

    const auto loaded = store.load(kNoLimits, kNow);
    ASSERT_TRUE(static_cast<bool>(loaded));
    EXPECT_TRUE(loaded->entries.isEmpty());

    const auto missing = store.remove(m_directory / "never-was.png");
    ASSERT_FALSE(static_cast<bool>(missing));
    EXPECT_NE(missing.error().message.find("没有这条记录"), std::string::npos);
}

/**
 * @brief 钉住清空清单只清记录，并且留下的是能读的空清单
 * @details 两条各钉一件事：成品文件不许跟着一起消失（那是用户的东西，不是一键点击该做的），
 *          而清空后必须写得回一份读得懂的清单——留下一份截断的文件，下次启动就是「历史读不出来」。
 */
TEST_F(HistoryFixture, ClearEmptiesTheManifestAndKeepsTheArtifacts)
{
    HistoryStore store{storePath()};
    const auto   first  = makeArtifact("clear-first.png");
    const auto   second = makeArtifact("clear-second.png");
    for (const auto &path: {first, second})
    {
        ASSERT_TRUE(static_cast<bool>(store.append(HistoryEntry{.moment = kNow, .kind = HistoryKind::Screenshot, .filePath = path, .size = QSize{8, 8}}, kNoLimits, kNow)));
    }

    ASSERT_TRUE(static_cast<bool>(store.clear()));
    EXPECT_TRUE(std::filesystem::exists(first)) << "清列表把成品文件也删了";
    EXPECT_TRUE(std::filesystem::exists(second));

    const auto loaded = store.load(kNoLimits, kNow);
    ASSERT_TRUE(static_cast<bool>(loaded)) << "清空后清单读不出来了";
    EXPECT_TRUE(loaded->entries.isEmpty());
}

/**
 * @brief 钉住整份读不懂的清单仍整体报错并指出文件位置
 * @details 单条坏记录改为跳过，但根 JSON 都读不出来时没有任何可用的记录表，
 *          报错里必须给出文件位置让用户能删掉重建。
 */
TEST_F(HistoryFixture, CorruptManifestFailsWithPlaceToFix)
{
    {
        std::ofstream broken{storePath()};
        broken << "{ not json";
    }
    HistoryStore store{storePath()};
    const auto   unparsable = store.load(kNoLimits, kNow);
    ASSERT_FALSE(static_cast<bool>(unparsable));
    EXPECT_NE(unparsable.error().message.find("格式无效"), std::string::npos);
    EXPECT_NE(unparsable.error().message.find(pathTextOf(storePath())), std::string::npos) << "报错里没有清单路径，用户不知道去修哪一份";
}

/**
 * @brief 钉住根对象里 entries 缺失或不是数组时整份报错，不当成空清单覆盖
 * @details 空清单是一份合法的 entries: []；字段缺失或类型不对时按空数组处理，
 *          下一次 append/remove 就会把用户原来的记录全写没。
 */
TEST_F(HistoryFixture, ManifestWithoutAnEntriesArrayIsRejectedWithoutOverwriting)
{
    const auto artifact = makeArtifact("kept.png");
    const auto cases = {
            QJsonObject{},
            QJsonObject{{QStringLiteral("entries"), QJsonValue{QStringLiteral("not-an-array")}}},
            QJsonObject{{QStringLiteral("entries"), QJsonValue{QJsonObject{}}}},
    };

    for (const auto &root: cases)
    {
        {
            QFile file{QString::fromStdWString(storePath().wstring())};
            ASSERT_TRUE(file.open(QIODevice::WriteOnly));
            file.write(QJsonDocument{root}.toJson());
        }
        QFile before{QString::fromStdWString(storePath().wstring())};
        ASSERT_TRUE(before.open(QIODevice::ReadOnly));
        const auto original = before.readAll();
        before.close();

        HistoryStore store{storePath()};
        const auto   loaded = store.load(kNoLimits, kNow);
        ASSERT_FALSE(static_cast<bool>(loaded)) << "entries 不是数组却被当成空清单读出来了";
        EXPECT_NE(loaded.error().message.find("entries"), std::string::npos) << "报错没有说清问题在 entries 字段：" << loaded.error().message;

        const auto appended = store.append(HistoryEntry{.moment = kNow, .kind = HistoryKind::Screenshot, .filePath = artifact, .size = QSize{10, 10}}, kNoLimits, kNow);
        ASSERT_FALSE(static_cast<bool>(appended)) << "清单形状不对时 append 仍把清单覆盖了";
        const auto removed = store.remove(artifact);
        ASSERT_FALSE(static_cast<bool>(removed)) << "清单形状不对时 remove 仍把清单覆盖了";

        QFile after{QString::fromStdWString(storePath().wstring())};
        ASSERT_TRUE(after.open(QIODevice::ReadOnly));
        EXPECT_EQ(after.readAll(), original) << "报错之后原来的清单被改写了";
    }
}

/**
 * @brief 钉住一条坏记录只被跳过、原因留下，且写回时原样保留
 * @details 一条手改坏的记录不该让整份历史都读不出；坏条目也不能在下次 append 时被吞掉，
 *          否则用户修好那一格的机会也一起没了。只有 clear() 才整份清空。
 */
TEST_F(HistoryFixture, OneBadRecordIsSkippedAndPreserved)
{
    const auto artifact = makeArtifact("kept.png");

    QJsonObject bad;
    bad.insert(QStringLiteral("path"), QStringLiteral("broken.png"));
    bad.insert(QStringLiteral("kind"), QStringLiteral("picture"));
    bad.insert(QStringLiteral("moment"), QStringLiteral("2026-10-10T12:00:00.000"));
    writeManifest(storePath(), QJsonArray{goodRecord(artifact), bad});

    HistoryStore store{storePath()};
    const auto   loaded = store.load(kNoLimits, kNow);
    ASSERT_TRUE(static_cast<bool>(loaded)) << "一条坏记录把整份历史都判成了读不出";
    ASSERT_EQ(loaded->entries.size(), 1);
    EXPECT_EQ(loaded->entries[0].filePath, artifact) << "好记录没有留下";
    EXPECT_EQ(loaded->skippedRecords, 1);
    ASSERT_FALSE(loaded->firstProblem.empty()) << "跳过了一条却没有留下原因，界面无从提示";
    EXPECT_NE(loaded->firstProblem.find(pathTextOf(storePath())), std::string::npos) << "跳过原因里没有清单路径，用户不知道去改哪一份：" << loaded->firstProblem;
    EXPECT_NE(loaded->firstProblem.find("修正"), std::string::npos) << "跳过原因里没有修法，用户只能看着记录被跳过：" << loaded->firstProblem;
    EXPECT_NE(loaded->firstProblem.find("重建"), std::string::npos) << "跳过原因里没有「删掉清单重建」这一条路：" << loaded->firstProblem;

    const auto added = makeArtifact("added.png");
    ASSERT_TRUE(static_cast<bool>(store.append(HistoryEntry{.moment = kNow, .kind = HistoryKind::Screenshot, .filePath = added, .size = QSize{10, 10}}, kNoLimits, kNow)));

    const auto addedText = QString::fromStdString(pathTextOf(added));
    // 整对象比对：只比 path+kind 时，写回时被截断或改写别的字段（比如 moment）也照样绿
    const auto containsBad = [&bad](const QJsonArray &entries)
    { return std::any_of(entries.begin(), entries.end(), [&bad](const QJsonValue &value) { return value.toObject() == bad; }); };
    const auto containsAdded = [&addedText](const QJsonArray &entries)
    {
        return std::any_of(entries.begin(), entries.end(),
                           [&addedText](const QJsonValue &value) { return value.toObject().value(QStringLiteral("path")).toString() == addedText; });
    };

    const auto afterAppend = manifestEntries(storePath());
    ASSERT_TRUE(afterAppend.has_value()) << "append 后清单读不回来：文件不在、打不开或根 JSON 坏了";
    ASSERT_EQ(afterAppend->size(), 3) << "append 后清单条目数不对";
    EXPECT_TRUE(containsBad(*afterAppend)) << "append 之后坏记录被改写或吞掉了，用户再也没有机会修好它";
    EXPECT_TRUE(containsAdded(*afterAppend)) << "append 的新记录没有写进清单";

    ASSERT_TRUE(static_cast<bool>(store.remove(added)));
    const auto afterRemove = manifestEntries(storePath());
    ASSERT_TRUE(afterRemove.has_value()) << "remove 后清单读不回来：文件不在、打不开或根 JSON 坏了";
    ASSERT_EQ(afterRemove->size(), 2) << "remove 后清单条目数不对";
    EXPECT_TRUE(containsBad(*afterRemove)) << "remove 之后坏记录被改写或吞掉了";
    EXPECT_FALSE(containsAdded(*afterRemove)) << "remove 没有去掉那条记录";

    ASSERT_TRUE(static_cast<bool>(store.clear()));
    const auto afterClearFile = manifestEntries(storePath());
    ASSERT_TRUE(afterClearFile.has_value()) << "clear() 之后清单不见了或根 JSON 坏了";
    EXPECT_TRUE(afterClearFile->isEmpty()) << "clear() 之后清单里还留着记录";
    const auto afterClear = store.load(kNoLimits, kNow);
    ASSERT_TRUE(static_cast<bool>(afterClear));
    EXPECT_TRUE(afterClear->entries.isEmpty());
    EXPECT_EQ(afterClear->skippedRecords, 0);
}

/**
 * @brief 钉住三种跳过原因各自说得清，且都带清单位置与修法
 * @details 缺字段、类别不认识、时间读不出是三种不同的坏法：只报「有记录读不懂」，
 *          用户不知道改哪一格；三种原因都要点名清单文件，并给出改记录、删清单两条路。
 */
TEST_F(HistoryFixture, SkipReasonsNameTheProblemAndHowToFixIt)
{
    HistoryStore store{storePath()};

    QJsonObject missingField;
    missingField.insert(QStringLiteral("path"), QStringLiteral("missing-moment.png"));
    missingField.insert(QStringLiteral("kind"), QStringLiteral("Screenshot"));

    QJsonObject unknownKind = goodRecord(m_directory / "unknown-kind.png");
    unknownKind.insert(QStringLiteral("kind"), QStringLiteral("picture"));

    QJsonObject badMoment = goodRecord(m_directory / "bad-moment.png");
    badMoment.insert(QStringLiteral("moment"), QStringLiteral("昨天下午"));

    const std::array cases = {
            std::pair{missingField, std::string{"缺 path、kind 或 moment"}},
            std::pair{unknownKind, std::string{"picture"}},
            std::pair{badMoment, std::string{"昨天下午"}},
    };
    for (const auto &[record, fragment]: cases)
    {
        SCOPED_TRACE(fragment);
        writeManifest(storePath(), QJsonArray{record});
        const auto loaded = store.load(kNoLimits, kNow);
        ASSERT_TRUE(static_cast<bool>(loaded)) << "一条坏记录把整份历史都判成了读不出";
        ASSERT_EQ(loaded->skippedRecords, 1);
        EXPECT_TRUE(loaded->entries.isEmpty()) << "坏记录不该混进好记录里";
        EXPECT_NE(loaded->firstProblem.find(fragment), std::string::npos) << "跳过原因没有说清坏在哪：" << loaded->firstProblem;
        EXPECT_NE(loaded->firstProblem.find(pathTextOf(storePath())), std::string::npos) << "跳过原因里没有清单路径：" << loaded->firstProblem;
        EXPECT_NE(loaded->firstProblem.find("修正"), std::string::npos) << "跳过原因里没有改记录这条修法：" << loaded->firstProblem;
        EXPECT_NE(loaded->firstProblem.find("重建"), std::string::npos) << "跳过原因里没有删掉清单重建这条修法：" << loaded->firstProblem;
    }
}

/**
 * @brief 钉住清单文件不存在时是空历史而不是错误
 * @details 第一次启动没有 history.json 是正常形状，报「打不开」会让用户以为软件坏了。
 */
TEST_F(HistoryFixture, AbsentManifestLoadsAsEmptyHistory)
{
    HistoryStore store{m_directory / "does-not-exist.json"};
    const auto   loaded = store.load(kNoLimits, kNow);
    ASSERT_TRUE(static_cast<bool>(loaded));
    EXPECT_TRUE(loaded->entries.isEmpty());
}
