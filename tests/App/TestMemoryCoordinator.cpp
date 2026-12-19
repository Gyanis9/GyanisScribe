// 记忆协调器的直测：首次授权只攒一条截图、开启后才入库；关闭时只停队列不删库；
// OCR 失败保留行并可重试；启动恢复待识别行；移除、清空与重建索引都按路径与来源收口。
// 假引擎按调用顺序给结果，并用临时数据库与临时设置目录隔离每条用例。

#include "App/MemoryCoordinator.h"

#include "Base/Logger.h"
#include "Core/Capture/SourceInfo.h"
#include "Core/Memory/MemoryIndex.h"
#include "Core/Memory/MemoryTypes.h"
#include "Core/Ocr/IOcrEngine.h"
#include "Core/Ocr/OcrLanguage.h"
#include "Core/Ocr/OcrTypes.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/Controls/Toast.h"

#include <QColor>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QMetaType>
#include <QSignalSpy>
#include <QSize>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QVariant>

#include <gtest/gtest.h>

#include <atomic>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

Q_DECLARE_METATYPE(GyanisScribe::Gui::ToastKind)

using Coordinator = GyanisScribe::App::MemoryCoordinator;
using GyanisScribe::Base::Error;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Base::Expected;
using GyanisScribe::Core::CaptureSourceInfo;
using GyanisScribe::Core::IOcrEngine;
using GyanisScribe::Core::kDefaultOcrLanguage;
using GyanisScribe::Core::kMaxOcrTextBytes;
using GyanisScribe::Core::kMemoryConsentAsked;
using GyanisScribe::Core::kMemoryEnabled;
using GyanisScribe::Core::kMemoryLastPruneAt;
using GyanisScribe::Core::MemoryIndex;
using GyanisScribe::Core::MemoryQuery;
using GyanisScribe::Core::MemoryResult;
using GyanisScribe::Core::MemorySource;
using GyanisScribe::Core::MemoryStats;
using GyanisScribe::Core::MemoryUpsert;
using GyanisScribe::Core::OcrLine;
using GyanisScribe::Core::OcrResult;
using GyanisScribe::Core::OcrWord;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Gui::ToastKind;

namespace
{
    /// 等一次识别落地的最长时限：到点判红，而不是让用例挂住
    constexpr int kWaitPatienceMs = 5'000;

    std::unique_ptr<QCoreApplication> application;

    std::filesystem::path pathFromQString(const QString &text)
    {
        return std::filesystem::path(text.toStdWString());
    }

    QString displayPath(const std::filesystem::path &path)
    {
        return QString::fromStdWString(path.wstring());
    }

    /// 造一份一行一词的识别结果
    OcrResult makeResult(const QString &text)
    {
        OcrResult result;
        result.language = QString::fromUtf8(kDefaultOcrLanguage);

        OcrLine line;
        line.boundingBox = QRect{0, 0, 16, 8};
        line.words       = {OcrWord{text, QRect{0, 0, 16, 8}}};
        result.lines     = {line};
        return result;
    }

    Expected<OcrResult> failedResult()
    {
        return std::unexpected(Error{ErrorCode::InternalError, "测试替身：识别失败"});
    }

    /**
     * @brief 按顺序返回预设结果的识别后端
     * @details 预设用完后再被调用会返回失败，让「多调了一次」直接暴露；可用性可切换，供暂停与恢复的用例。
     */
    class FakeOcrEngine final : public IOcrEngine
    {
    public:
        explicit FakeOcrEngine(std::deque<Expected<OcrResult>> outcomes) : m_outcomes(std::move(outcomes))
        {
        }

        [[nodiscard]] QString name() const override
        {
            return QStringLiteral("测试替身");
        }

        [[nodiscard]] bool isAvailable() const override
        {
            std::scoped_lock lock(m_mutex);
            return m_available;
        }

        [[nodiscard]] QString unavailableReason() const override
        {
            std::scoped_lock lock(m_mutex);
            return m_available ? QString{} : m_unavailableReason;
        }

        [[nodiscard]] QStringList supportedLanguages() const override
        {
            return {QStringLiteral("zh-Hans"), QStringLiteral("en")};
        }

        [[nodiscard]] Expected<OcrResult> recognize(const QImage &, const QString &language) override
        {
            std::scoped_lock lock(m_mutex);
            ++m_calls;
            m_languages.append(language);
            if (m_outcomes.empty())
            {
                return std::unexpected(Error{ErrorCode::InternalError, "测试替身：没有更多预设的识别结果"});
            }

            Expected<OcrResult> outcome = std::move(m_outcomes.front());
            m_outcomes.pop_front();
            return outcome;
        }

        /// 关掉可用性并给出原因；只在请求之前调用
        void setUnavailable(QString reason)
        {
            std::scoped_lock lock(m_mutex);
            m_available         = false;
            m_unavailableReason = std::move(reason);
        }

        /// 恢复可用性
        void setAvailable()
        {
            std::scoped_lock lock(m_mutex);
            m_available = true;
            m_unavailableReason.clear();
        }

        /// 已进入识别体的次数
        [[nodiscard]] int calls() const
        {
            std::scoped_lock lock(m_mutex);
            return m_calls;
        }

        /// 每次识别收到的语言标签
        [[nodiscard]] QStringList languages() const
        {
            std::scoped_lock lock(m_mutex);
            return m_languages;
        }

    private:
        mutable std::mutex              m_mutex;             ///< 保护下面全部字段
        std::deque<Expected<OcrResult>> m_outcomes;          ///< 按调用顺序发放的结果
        bool                            m_available = true;  ///< 可用性
        QString                         m_unavailableReason; ///< 不可用原因
        int                             m_calls = 0;         ///< 进入识别体的次数
        QStringList                     m_languages;         ///< 每次收到的语言标签
    };

    std::optional<MemoryResult> findResult(MemoryIndex &index, const std::filesystem::path &path)
    {
        auto results = index.search(MemoryQuery{});
        if (!results)
        {
            return std::nullopt;
        }
        for (const MemoryResult &result: *results)
        {
            if (result.filePath == path)
            {
                return result;
            }
        }
        return std::nullopt;
    }

    bool hasStatus(MemoryIndex &index, const std::filesystem::path &path, const QString &status)
    {
        const auto result = findResult(index, path);
        return result.has_value() && result->ocrStatus == status;
    }

    /// 等条件成立，期间处理事件；到点返回 false，交给用例断言
    bool waitUntil(const std::function<bool()> &condition, const int timeoutMs = kWaitPatienceMs)
    {
        QElapsedTimer timer;
        timer.start();
        while (!condition())
        {
            if (timer.elapsed() >= timeoutMs)
            {
                return false;
            }
            QTest::qWait(10);
        }
        return true;
    }

    int resultCount(MemoryIndex &index)
    {
        auto results = index.search(MemoryQuery{});
        return results ? static_cast<int>(results->size()) : -1;
    }

    /// 直接从数据库读回某条目的 OCR 字符数与截断标记；search 的摘要看不全这两列
    std::optional<std::pair<int, bool>> storedOcrSummary(const std::filesystem::path &databasePath, const std::filesystem::path &shotPath)
    {
        static std::atomic<int> connectionCounter{0};
        const QString           connectionName = QStringLiteral("TestMemoryCoordinatorRaw-%1").arg(connectionCounter.fetch_add(1));

        std::optional<std::pair<int, bool>> summary;
        {
            QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
            database.setDatabaseName(displayPath(databasePath));
            if (database.open())
            {
                QSqlQuery query{database};
                query.prepare(QStringLiteral("SELECT length(ocr_text), truncated FROM items WHERE path_key = ?"));
                query.addBindValue(MemoryIndex::pathKey(shotPath));
                if (query.exec() && query.next())
                {
                    summary = std::make_pair(query.value(0).toInt(), query.value(1).toInt() != 0);
                }
            }
            database.close();
        }
        QSqlDatabase::removeDatabase(connectionName);
        return summary;
    }

    class MemoryCoordinator : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestAppMemoryCoordinator";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QCoreApplication>(argumentCount, arguments);

            qRegisterMetaType<MemoryStats>("GyanisScribe::Core::MemoryStats");
            qRegisterMetaType<GyanisScribe::Gui::ToastKind>("GyanisScribe::Gui::ToastKind");

            const auto logDirectory = std::filesystem::temp_directory_path() / "GyanisScribe-MemoryCoordinator-logs";
            static_cast<void>(GyanisScribe::Base::Logger::initialize(logDirectory, GyanisScribe::Base::Severity::Error));
        }

        static void TearDownTestSuite()
        {
            GyanisScribe::Base::Logger::shutdown();
            application.reset();
        }

        void SetUp() override
        {
            ASSERT_TRUE(m_temp.isValid());
        }

        [[nodiscard]] std::filesystem::path root() const
        {
            return pathFromQString(m_temp.path());
        }

        [[nodiscard]] std::filesystem::path settingsPath() const
        {
            return root() / "settings.ini";
        }

        [[nodiscard]] std::filesystem::path databasePath() const
        {
            return root() / "memory-index.sqlite";
        }

        [[nodiscard]] std::filesystem::path makeShot(const QString &name, const QColor &color, const QSize &size = QSize{32, 24}) const
        {
            const auto path = root() / std::filesystem::path{name.toStdWString()};
            QImage     image{size, QImage::Format_ARGB32};
            image.fill(color);
            EXPECT_TRUE(image.save(displayPath(path), "PNG"));
            return path;
        }

        QTemporaryDir m_temp; ///< 这一格用例自己的临时目录
    };
} // namespace

/**
 * @brief 第一张可索引截图只触发授权，不入库也不识别
 */
TEST_F(MemoryCoordinator, FirstScreenshotAsksForConsentWithoutIndexing)
{
    SettingsStore settings{settingsPath()};

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("授权后文本"))});
    auto       *fake   = engine.get();
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    QSignalSpy  consent(&coordinator, &Coordinator::consentRequested);

    coordinator.start();
    coordinator.noteScreenshot(makeShot(QStringLiteral("first.png"), Qt::red), QSize{32, 24}, CaptureSourceInfo{QStringLiteral("notepad.exe"), QStringLiteral("标题")});

    EXPECT_TRUE(coordinator.needsConsent());
    EXPECT_EQ(consent.count(), 1) << "第一张截图应当只问一次授权";
    EXPECT_EQ(resultCount(coordinator.index()), 0) << "授权前不该建立索引行";
    EXPECT_EQ(fake->calls(), 0) << "授权前不该开始识别";

    coordinator.noteScreenshot(makeShot(QStringLiteral("second.png"), Qt::blue), QSize{32, 24}, CaptureSourceInfo{});
    EXPECT_EQ(consent.count(), 1) << "等待回答期间再来截图不该重复请求授权";
}

/**
 * @brief 同意后写下两个设置，并把等待中的那一条入库、识别完成
 */
TEST_F(MemoryCoordinator, ResolvingConsentEnablesAndIndexesThePendingShot)
{
    SettingsStore settings{settingsPath()};

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("识别文本"))});
    auto       *fake   = engine.get();
    Coordinator coordinator{settings, databasePath(), std::move(engine)};

    coordinator.start();
    const auto shot = makeShot(QStringLiteral("pending.png"), Qt::green);
    coordinator.noteScreenshot(shot, QSize{32, 24}, CaptureSourceInfo{QStringLiteral("Notepad.EXE"), QStringLiteral("无标题")});
    ASSERT_TRUE(coordinator.needsConsent());

    coordinator.resolveConsent(true);

    EXPECT_TRUE(settings.boolValue(kMemoryEnabled, false));
    EXPECT_TRUE(settings.boolValue(kMemoryConsentAsked, false));
    EXPECT_FALSE(coordinator.needsConsent());

    ASSERT_TRUE(findResult(coordinator.index(), shot).has_value()) << "同意后等待中的截图没有入库";
    EXPECT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), shot, QStringLiteral("done")); }));

    const auto result = findResult(coordinator.index(), shot);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->ocrSnippet, QStringLiteral("识别文本"));
    EXPECT_EQ(result->processName, QStringLiteral("notepad")) << "进程名应归一为去掉 .exe 的小写名";
    EXPECT_EQ(result->windowTitle, QStringLiteral("无标题"));
    EXPECT_EQ(fake->calls(), 1);
    ASSERT_EQ(fake->languages().size(), 1);
    EXPECT_EQ(fake->languages().first(), QString::fromUtf8(kDefaultOcrLanguage));
}

/**
 * @brief 暂不授权会记住已问过并丢掉等待中的截图，之后不再主动询问
 */
TEST_F(MemoryCoordinator, DecliningConsentRemembersAndDropsTheShot)
{
    SettingsStore settings{settingsPath()};

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{});
    auto       *fake   = engine.get();
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    QSignalSpy  consent(&coordinator, &Coordinator::consentRequested);

    coordinator.start();
    coordinator.noteScreenshot(makeShot(QStringLiteral("declined.png"), Qt::yellow), QSize{32, 24}, CaptureSourceInfo{});
    ASSERT_EQ(consent.count(), 1);

    coordinator.resolveConsent(false);

    EXPECT_FALSE(settings.boolValue(kMemoryEnabled, true));
    EXPECT_TRUE(settings.boolValue(kMemoryConsentAsked, false));
    EXPECT_FALSE(coordinator.needsConsent());
    EXPECT_EQ(resultCount(coordinator.index()), 0) << "暂不授权不该留下索引行";
    EXPECT_EQ(fake->calls(), 0);

    coordinator.noteScreenshot(makeShot(QStringLiteral("later.png"), Qt::magenta), QSize{32, 24}, CaptureSourceInfo{});
    EXPECT_EQ(consent.count(), 1) << "已经问过之后不该再请求授权";
    EXPECT_EQ(resultCount(coordinator.index()), 0);
}

/**
 * @brief 关闭状态且已经问过授权时，截图直接丢弃
 */
TEST_F(MemoryCoordinator, DisabledCoordinatorDoesNotIndex)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, false).has_value());
    ASSERT_TRUE(settings.setValue(kMemoryConsentAsked, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{});
    auto       *fake   = engine.get();
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    QSignalSpy  consent(&coordinator, &Coordinator::consentRequested);

    coordinator.start();
    coordinator.noteScreenshot(makeShot(QStringLiteral("disabled.png"), Qt::cyan), QSize{32, 24}, CaptureSourceInfo{QStringLiteral("chrome.exe"), QStringLiteral("网页")});

    EXPECT_EQ(resultCount(coordinator.index()), 0);
    EXPECT_EQ(consent.count(), 0);
    EXPECT_EQ(fake->calls(), 0);
}

/**
 * @brief 排除列表先于授权判断：被排除的程序既不询问授权也不入库
 */
TEST_F(MemoryCoordinator, ExcludedProcessSkipsConsent)
{
    SettingsStore settings{settingsPath()};

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{});
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    QSignalSpy  consent(&coordinator, &Coordinator::consentRequested);

    coordinator.start();
    coordinator.setExcludedProcesses({QStringLiteral("Notepad.EXE")});
    coordinator.noteScreenshot(makeShot(QStringLiteral("excluded.png"), Qt::red), QSize{32, 24}, CaptureSourceInfo{QStringLiteral("notepad.exe"), QStringLiteral("标题")});

    EXPECT_EQ(consent.count(), 0) << "排除名单里的程序不该触发首次授权";
    EXPECT_TRUE(coordinator.needsConsent()) << "排除的判断不该顺手把授权问题用过";
    EXPECT_EQ(resultCount(coordinator.index()), 0);

    coordinator.noteScreenshot(makeShot(QStringLiteral("allowed.png"), Qt::blue), QSize{32, 24}, CaptureSourceInfo{QStringLiteral("chrome.exe"), QStringLiteral("网页")});
    EXPECT_EQ(consent.count(), 1) << "不在排除名单里的第一张截图仍应询问授权";
}

/**
 * @brief 截图任务按入队顺序识别，不因后一张到来而乱序
 */
TEST_F(MemoryCoordinator, CaptureQueueKeepsFifoOrder)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());
    ASSERT_TRUE(settings.setValue(kMemoryConsentAsked, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("第一张")), makeResult(QStringLiteral("第二张"))});
    auto       *fake   = engine.get();
    Coordinator coordinator{settings, databasePath(), std::move(engine)};

    coordinator.start();
    const auto first  = makeShot(QStringLiteral("first.png"), Qt::red);
    const auto second = makeShot(QStringLiteral("second.png"), Qt::blue);

    coordinator.noteScreenshot(first, QSize{32, 24}, CaptureSourceInfo{});
    coordinator.noteScreenshot(second, QSize{32, 24}, CaptureSourceInfo{});

    EXPECT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), first, QStringLiteral("done")) && hasStatus(coordinator.index(), second, QStringLiteral("done")); }));

    const auto firstResult  = findResult(coordinator.index(), first);
    const auto secondResult = findResult(coordinator.index(), second);
    ASSERT_TRUE(firstResult.has_value());
    ASSERT_TRUE(secondResult.has_value());
    EXPECT_EQ(firstResult->ocrSnippet, QStringLiteral("第一张")) << "先入队的截图应当先识别";
    EXPECT_EQ(secondResult->ocrSnippet, QStringLiteral("第二张"));
    EXPECT_EQ(fake->calls(), 2);
}

/**
 * @brief 识别失败保留行与错误，重试后状态回到完成
 */
TEST_F(MemoryCoordinator, OcrFailureKeepsRowAndRetryRecovers)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{failedResult(), makeResult(QStringLiteral("重试文本"))});
    auto       *fake   = engine.get();
    Coordinator coordinator{settings, databasePath(), std::move(engine)};

    coordinator.start();
    const auto shot = makeShot(QStringLiteral("retry.png"), Qt::darkGreen);
    coordinator.noteScreenshot(shot, QSize{32, 24}, CaptureSourceInfo{});

    EXPECT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), shot, QStringLiteral("failed")); }));
    const auto failed = findResult(coordinator.index(), shot);
    ASSERT_TRUE(failed.has_value());
    EXPECT_EQ(failed->ocrStatus, QStringLiteral("failed"));
    EXPECT_EQ(fake->calls(), 1);

    coordinator.retryOcr(failed->id);

    EXPECT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), shot, QStringLiteral("done")); }));
    const auto recovered = findResult(coordinator.index(), shot);
    ASSERT_TRUE(recovered.has_value());
    EXPECT_EQ(recovered->ocrSnippet, QStringLiteral("重试文本"));
    EXPECT_EQ(fake->calls(), 2);
}

/**
 * @brief 重新识别失败保留上一次的文本与指纹，旧文本仍可被搜到
 */
TEST_F(MemoryCoordinator, FailedRetryKeepsPreviousTextSearchable)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("旧文本 报价单")), failedResult()});
    auto       *fake   = engine.get();
    Coordinator coordinator{settings, databasePath(), std::move(engine)};

    coordinator.start();
    const auto shot = makeShot(QStringLiteral("failed-retry-text.png"), Qt::darkYellow);
    coordinator.noteScreenshot(shot, QSize{32, 24}, CaptureSourceInfo{});
    ASSERT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), shot, QStringLiteral("done")); }));

    const auto succeeded = findResult(coordinator.index(), shot);
    ASSERT_TRUE(succeeded.has_value());
    ASSERT_EQ(succeeded->ocrSnippet, QStringLiteral("旧文本 报价单"));

    coordinator.retryOcr(succeeded->id);

    ASSERT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), shot, QStringLiteral("failed")); }));
    const auto failed = findResult(coordinator.index(), shot);
    ASSERT_TRUE(failed.has_value());
    EXPECT_EQ(failed->ocrStatus, QStringLiteral("failed"));
    EXPECT_EQ(failed->ocrSnippet, QStringLiteral("旧文本 报价单")) << "重新识别失败不该清掉上一次的文本";
    EXPECT_EQ(failed->dhash, succeeded->dhash) << "重新识别失败不该清掉指纹";
    EXPECT_EQ(fake->calls(), 2);

    MemoryQuery query;
    query.text      = QStringLiteral("报价");
    const auto hits = coordinator.index().search(query);
    ASSERT_TRUE(hits.has_value());
    ASSERT_EQ(hits->size(), 1U) << "旧文本应当仍留在全文索引里";
    EXPECT_EQ(hits->front().id, succeeded->id);
}

/**
 * @brief 启动时把库中的待识别行重新入队并写回文本
 */
TEST_F(MemoryCoordinator, PendingRowsAreRecoveredOnStart)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("恢复文本"))});
    auto       *fake   = engine.get();
    Coordinator coordinator{settings, databasePath(), std::move(engine)};

    const auto shot = makeShot(QStringLiteral("pending-recovered.png"), Qt::darkBlue);
    ASSERT_TRUE(coordinator.index().open().has_value());
    MemoryUpsert entry;
    entry.filePath    = shot;
    entry.source      = MemorySource::Capture;
    entry.capturedAt  = QDateTime::currentDateTime();
    entry.size        = QSize{32, 24};
    entry.processName = QStringLiteral("code");
    ASSERT_TRUE(coordinator.index().upsertPending(entry).has_value());

    coordinator.start();

    EXPECT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), shot, QStringLiteral("done")); }));
    const auto result = findResult(coordinator.index(), shot);
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->ocrSnippet, QStringLiteral("恢复文本"));
    EXPECT_EQ(fake->calls(), 1);
}

/**
 * @brief 按路径删除、清截图来源与清空全部各自只动该动的行
 */
TEST_F(MemoryCoordinator, RemoveAndClearUpdateRows)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("一")), makeResult(QStringLiteral("二"))});
    Coordinator coordinator{settings, databasePath(), std::move(engine)};

    coordinator.start();
    const auto first  = makeShot(QStringLiteral("first.png"), Qt::red);
    const auto second = makeShot(QStringLiteral("second.png"), Qt::blue);
    coordinator.noteScreenshot(first, QSize{32, 24}, CaptureSourceInfo{});
    coordinator.noteScreenshot(second, QSize{32, 24}, CaptureSourceInfo{});
    EXPECT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), first, QStringLiteral("done")) && hasStatus(coordinator.index(), second, QStringLiteral("done")); }));

    const auto   imported = makeShot(QStringLiteral("imported.png"), Qt::gray);
    MemoryUpsert importEntry;
    importEntry.filePath   = imported;
    importEntry.source     = MemorySource::Import;
    importEntry.capturedAt = QDateTime::currentDateTime();
    importEntry.size       = QSize{32, 24};
    ASSERT_TRUE(coordinator.index().upsertPending(importEntry).has_value());

    coordinator.removePath(first);
    EXPECT_FALSE(findResult(coordinator.index(), first).has_value()) << "按路径删除没有去掉对应的行";
    EXPECT_TRUE(findResult(coordinator.index(), second).has_value());
    EXPECT_TRUE(findResult(coordinator.index(), imported).has_value());

    coordinator.clearCaptureEntries();
    EXPECT_FALSE(findResult(coordinator.index(), second).has_value()) << "清截图来源没有删掉截图行";
    EXPECT_TRUE(findResult(coordinator.index(), imported).has_value()) << "清截图来源误删了导入行";

    coordinator.clearAll();
    EXPECT_EQ(resultCount(coordinator.index()), 0);
}

/**
 * @brief 清截图与清空落盘失败时不丢内存里的待识别队列与行，解锁后仍能把它们识别完
 * @details 另一连接持有写锁让 DELETE 失败；失败后队列、已知条目与运行状态都该原样保留，
 *          恢复写锁后新截图进来触发下一轮识别，三张都该依次完成，而不是只剩新来的那一张。
 */
TEST_F(MemoryCoordinator, ClearFailureKeepsRowsAndPendingWork)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());
    ASSERT_TRUE(settings.setValue(kMemoryConsentAsked, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("一")), makeResult(QStringLiteral("二")), makeResult(QStringLiteral("三"))});
    auto       *fake   = engine.get();
    fake->setUnavailable(QStringLiteral("测试替身：识别后端不可用"));
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    QSignalSpy  messages(&coordinator, &Coordinator::messageForUser);
    QSignalSpy  changed(&coordinator, &Coordinator::changed);

    coordinator.start();
    const auto first  = makeShot(QStringLiteral("first.png"), Qt::red);
    const auto second = makeShot(QStringLiteral("second.png"), Qt::blue);
    const auto third  = makeShot(QStringLiteral("third.png"), Qt::green);
    coordinator.noteScreenshot(first, QSize{32, 24}, CaptureSourceInfo{});
    coordinator.noteScreenshot(second, QSize{32, 24}, CaptureSourceInfo{});
    EXPECT_EQ(fake->calls(), 0);

    const auto   imported = makeShot(QStringLiteral("imported.png"), Qt::gray);
    MemoryUpsert importEntry;
    importEntry.filePath   = imported;
    importEntry.source     = MemorySource::Import;
    importEntry.capturedAt = QDateTime::currentDateTime();
    importEntry.size       = QSize{32, 24};
    ASSERT_TRUE(coordinator.index().upsertPending(importEntry).has_value());
    messages.clear();
    changed.clear();

    static std::atomic<int> lockCounter{0};
    const QString           lockName = QStringLiteral("TestMemoryCoordinatorLock-%1").arg(lockCounter.fetch_add(1));
    {
        QSqlDatabase lock = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), lockName);
        lock.setDatabaseName(displayPath(databasePath()));
        ASSERT_TRUE(lock.open());
        QSqlQuery lockQuery{lock};
        ASSERT_TRUE(lockQuery.exec(QStringLiteral("BEGIN IMMEDIATE"))) << lockQuery.lastError().text().toStdString();

        coordinator.clearCaptureEntries();
        ASSERT_EQ(messages.count(), 1) << "删除失败应给一条提示";
        EXPECT_EQ(messages.last().at(1).value<ToastKind>(), ToastKind::Danger);
        EXPECT_EQ(changed.count(), 0) << "库没变就不该发 changed";
        EXPECT_EQ(resultCount(coordinator.index()), 3) << "失败的清截图不该删掉任何行";

        coordinator.clearAll();
        ASSERT_EQ(messages.count(), 2) << "清空失败应再给一条提示";
        EXPECT_EQ(messages.last().at(1).value<ToastKind>(), ToastKind::Danger);
        EXPECT_EQ(changed.count(), 0) << "清空失败不该发 changed";
        EXPECT_EQ(resultCount(coordinator.index()), 3) << "失败的清空不该删掉截图行或导入行";

        EXPECT_TRUE(lockQuery.exec(QStringLiteral("ROLLBACK")));
        lock.close();
    }
    QSqlDatabase::removeDatabase(lockName);

    fake->setAvailable();
    coordinator.noteScreenshot(third, QSize{32, 24}, CaptureSourceInfo{});
    ASSERT_TRUE(waitUntil(
            [&]
            {
                return hasStatus(coordinator.index(), first, QStringLiteral("done")) && hasStatus(coordinator.index(), second, QStringLiteral("done"))
                    && hasStatus(coordinator.index(), third, QStringLiteral("done"));
            }))
        << "解锁后原队列应继续把三张截图都识别完";
    EXPECT_EQ(fake->calls(), 3);
    const auto firstResult = findResult(coordinator.index(), first);
    const auto secondResult = findResult(coordinator.index(), second);
    ASSERT_TRUE(firstResult.has_value());
    ASSERT_TRUE(secondResult.has_value());
    EXPECT_EQ(firstResult->ocrSnippet, QStringLiteral("一"));
    EXPECT_EQ(secondResult->ocrSnippet, QStringLiteral("二"));
    EXPECT_TRUE(findResult(coordinator.index(), imported).has_value()) << "失败的清空不该动导入行";
}

/**
 * @brief 清空失败不丢还没授权的截图，用户随后授权仍能把那一张入库并识别
 */
TEST_F(MemoryCoordinator, ClearFailureKeepsPendingConsent)
{
    SettingsStore settings{settingsPath()};

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("授权后文本"))});
    auto       *fake   = engine.get();
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    QSignalSpy  consent(&coordinator, &Coordinator::consentRequested);
    QSignalSpy  messages(&coordinator, &Coordinator::messageForUser);

    coordinator.start();
    const auto first  = makeShot(QStringLiteral("first.png"), Qt::red);
    const auto second = makeShot(QStringLiteral("second.png"), Qt::blue);
    coordinator.noteScreenshot(first, QSize{32, 24}, CaptureSourceInfo{});
    ASSERT_EQ(consent.count(), 1);

    static std::atomic<int> lockCounter{0};
    const QString           lockName = QStringLiteral("TestMemoryCoordinatorLock-%1").arg(lockCounter.fetch_add(1));
    {
        QSqlDatabase lock = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), lockName);
        lock.setDatabaseName(displayPath(databasePath()));
        ASSERT_TRUE(lock.open());
        QSqlQuery lockQuery{lock};
        ASSERT_TRUE(lockQuery.exec(QStringLiteral("BEGIN IMMEDIATE"))) << lockQuery.lastError().text().toStdString();

        coordinator.clearAll();
        ASSERT_EQ(messages.count(), 1);
        EXPECT_EQ(messages.last().at(1).value<ToastKind>(), ToastKind::Danger);

        EXPECT_TRUE(lockQuery.exec(QStringLiteral("ROLLBACK")));
        lock.close();
    }
    QSqlDatabase::removeDatabase(lockName);

    coordinator.noteScreenshot(second, QSize{32, 24}, CaptureSourceInfo{});
    EXPECT_EQ(consent.count(), 1) << "清空失败后待授权的第一张不应被忘掉，否则会重复打扰用户";
    EXPECT_EQ(resultCount(coordinator.index()), 0);

    coordinator.resolveConsent(true);
    ASSERT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), first, QStringLiteral("done")); }));
    EXPECT_EQ(fake->calls(), 1);
    const auto stored = findResult(coordinator.index(), first);
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->ocrSnippet, QStringLiteral("授权后文本"));
}

/**
 * @brief 数据库打不开时发一次错误与一条中文提示，不崩溃
 */
TEST_F(MemoryCoordinator, DatabaseErrorSurfacesMessage)
{
    SettingsStore settings{settingsPath()};

    const auto blocker = root() / "not-a-directory";
    QFile      blockerFile{displayPath(blocker)};
    ASSERT_TRUE(blockerFile.open(QIODevice::WriteOnly));
    static_cast<void>(blockerFile.write("blocker"));
    blockerFile.close();

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{});
    Coordinator coordinator{settings, blocker / "memory-index.sqlite", std::move(engine)};
    QSignalSpy  databaseErrors(&coordinator, &Coordinator::databaseError);
    QSignalSpy  messages(&coordinator, &Coordinator::messageForUser);

    coordinator.start();

    ASSERT_EQ(databaseErrors.count(), 1) << "库打不开应发一次 databaseError";
    EXPECT_FALSE(databaseErrors.at(0).at(0).toString().isEmpty());
    ASSERT_EQ(messages.count(), 1) << "库打不开应给一条中文提示";
    EXPECT_FALSE(messages.at(0).at(0).toString().isEmpty());
    EXPECT_EQ(messages.at(0).at(1).value<ToastKind>(), ToastKind::Danger);
}

/**
 * @brief 重建索引修好打不开的库后发一次空串错误，表示界面可以收起横幅与重建入口
 * @details 数据库位置先被一个同名文件挡住，start() 打开失败并报错；清掉阻挡后重建索引应当成功，
 *          并且再发一条空串的 databaseError。界面只认这条恢复信号，否则错误横幅与重建按钮会一直留着。
 */
TEST_F(MemoryCoordinator, RebuildAfterOpenFailureEmitsRecovery)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());

    const auto blockedDirectory = root() / "blocked-directory";
    QFile      blocker{displayPath(blockedDirectory)};
    ASSERT_TRUE(blocker.open(QIODevice::WriteOnly));
    blocker.close();

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{});
    Coordinator coordinator{settings, blockedDirectory / "memory-index.sqlite", std::move(engine)};
    QSignalSpy  databaseErrors(&coordinator, &Coordinator::databaseError);

    coordinator.start();

    ASSERT_EQ(databaseErrors.count(), 1) << "库打不开应报一次错误";
    EXPECT_FALSE(databaseErrors.at(0).at(0).toString().isEmpty());
    EXPECT_FALSE(coordinator.index().isOpen());

    ASSERT_TRUE(std::filesystem::remove(blockedDirectory));
    ASSERT_TRUE(std::filesystem::create_directory(blockedDirectory));

    coordinator.rebuildIndex();

    ASSERT_TRUE(coordinator.index().isOpen()) << "清掉阻挡后重建出来的库应当能打开";
    ASSERT_EQ(databaseErrors.count(), 2) << "重建成功应再发一次信号表示恢复";
    EXPECT_TRUE(databaseErrors.at(1).at(0).toString().isEmpty()) << "恢复信号应带空串，界面据此收起横幅与重建按钮";
}

/**
 * @brief 重建索引把旧库改名留档，新库可打开且为空
 */
TEST_F(MemoryCoordinator, RebuildIndexMovesOldDatabaseAndReopens)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("旧文本"))});
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    QSignalSpy  changed(&coordinator, &Coordinator::changed);
    QSignalSpy  stats(&coordinator, &Coordinator::statsChanged);

    coordinator.start();
    const auto shot = makeShot(QStringLiteral("before-rebuild.png"), Qt::darkRed);
    coordinator.noteScreenshot(shot, QSize{32, 24}, CaptureSourceInfo{});
    EXPECT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), shot, QStringLiteral("done")); }));
    ASSERT_TRUE(std::filesystem::exists(databasePath()));

    coordinator.rebuildIndex();

    EXPECT_TRUE(coordinator.index().isOpen());
    const auto results = coordinator.index().search(MemoryQuery{});
    ASSERT_TRUE(results.has_value());
    EXPECT_TRUE(results->empty()) << "重建后新库应当是空的";

    bool foundCorrupt = false;
    for (const auto &entry: std::filesystem::directory_iterator(root()))
    {
        const QString name = QString::fromStdWString(entry.path().filename().wstring());
        if (name.startsWith(QStringLiteral("memory-index.corrupt-")) && name.endsWith(QStringLiteral(".sqlite")))
        {
            foundCorrupt = true;
        }
    }
    EXPECT_TRUE(foundCorrupt) << "旧库应改名为 memory-index.corrupt-<时间戳>.sqlite 留档";
    EXPECT_GT(changed.count(), 0);
    EXPECT_GT(stats.count(), 0);
}

/**
 * @brief 侧车文件搬不动时，旧主库改回原位并重新打开，索引仍可搜索
 * @details Windows 上被别的句柄占用且未共享删除的 -wal 无法改名；此时重建不能把旧库留在留档名下、
 *          让索引保持关闭。用例用 QFile 占住运行中的 -wal，模拟侧车改名失败，验证旧库与旧行都还在。
 */
TEST_F(MemoryCoordinator, RebuildRestoresOldDatabaseWhenSidecarMoveFails)
{
#ifndef Q_OS_WIN
    GTEST_SKIP() << "只有 Windows 的文件共享语义会挡住已打开文件的改名";
#else
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("旧文本"))});
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    coordinator.start();
    const auto shot = makeShot(QStringLiteral("before-sidecar-failure.png"), Qt::darkBlue);
    coordinator.noteScreenshot(shot, QSize{32, 24}, CaptureSourceInfo{});
    ASSERT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), shot, QStringLiteral("done")); }));

    std::filesystem::path walPath = databasePath();
    walPath += L"-wal";
    QFile wal{displayPath(walPath)};
    ASSERT_TRUE(wal.open(QIODevice::ReadWrite)) << "运行中的 WAL 应当存在且可打开";

    QSignalSpy databaseErrors(&coordinator, &Coordinator::databaseError);
    coordinator.rebuildIndex();

    EXPECT_TRUE(coordinator.index().isOpen()) << "侧车搬不动应回滚并重新打开旧库，不能让索引停用";
    ASSERT_TRUE(findResult(coordinator.index(), shot).has_value()) << "回滚后旧库里的行应当还能查到";
    ASSERT_FALSE(databaseErrors.isEmpty());
    EXPECT_FALSE(databaseErrors.last().at(0).toString().isEmpty()) << "重建失败应报错";
    for (const auto &entry: std::filesystem::directory_iterator(root()))
    {
        const QString name = QString::fromStdWString(entry.path().filename().wstring());
        EXPECT_FALSE(name.startsWith(QStringLiteral("memory-index.corrupt-"))) << "回滚后不应留下改名出去的旧库：" << name.toStdString();
    }

    wal.close();
#endif
}

/**
 * @brief 重建索引复用同一个索引对象，重建前拿到的引用仍能写入与搜索
 */
TEST_F(MemoryCoordinator, RebuildKeepsSameIndexObject)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{});
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    coordinator.start();
    ASSERT_TRUE(coordinator.index().isOpen());

    const MemoryIndex *before = &coordinator.index();
    coordinator.rebuildIndex();

    ASSERT_TRUE(coordinator.index().isOpen());
    ASSERT_EQ(before, &coordinator.index()) << "重建索引应复用同一个索引对象，不能让旧引用悬空";

    const auto   shot = makeShot(QStringLiteral("after-rebuild.png"), Qt::darkCyan);
    MemoryUpsert entry;
    entry.filePath   = shot;
    entry.source     = MemorySource::Capture;
    entry.capturedAt = QDateTime::currentDateTime();
    entry.size       = QSize{32, 24};
    ASSERT_TRUE(coordinator.index().upsertPending(entry).has_value());

    const auto results = before->search(MemoryQuery{});
    ASSERT_TRUE(results.has_value());
    ASSERT_EQ(results->size(), 1U) << "重建后的新库应能通过重建前的引用查到新行";
    EXPECT_EQ(results->front().filePath, shot);
}

/**
 * @brief 主键不在最近一页搜索结果里时，重试仍能按主键找到旧行
 */
TEST_F(MemoryCoordinator, RetryFindsRowOutsideRecentSearch)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());
    ASSERT_TRUE(settings.setValue(kMemoryConsentAsked, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("很久以前"))});
    auto       *fake   = engine.get();
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    ASSERT_TRUE(coordinator.index().open().has_value());

    // 最旧一行先入库并标记失败，随后 249 行完成；按时间倒序它不在最近 200 条里
    const auto moment     = QDateTime::currentDateTime();
    const auto oldestShot = makeShot(QStringLiteral("oldest.png"), Qt::darkMagenta);
    qint64     oldestId   = 0;
    for (int index = 0; index < 250; ++index)
    {
        MemoryUpsert entry;
        entry.filePath   = index == 0 ? oldestShot : root() / std::filesystem::path{QStringLiteral("synthetic-%1.png").arg(index).toStdWString()};
        entry.source     = MemorySource::Capture;
        entry.capturedAt = moment.addSecs(index);
        entry.size       = QSize{32, 24};

        const auto id = coordinator.index().upsertPending(entry);
        ASSERT_TRUE(id.has_value());
        if (index == 0)
        {
            oldestId = *id;
        } else
        {
            ASSERT_TRUE(coordinator.index().updateOcr(*id, QStringLiteral("第 %1 条").arg(index), QString{}, QStringLiteral("done"), QString{}, false).has_value());
        }
    }
    ASSERT_TRUE(coordinator.index().updateOcr(oldestId, QStringLiteral("旧文本"), QString{}, QStringLiteral("failed"), QStringLiteral("旧失败"), false).has_value());

    coordinator.retryOcr(oldestId);

    ASSERT_TRUE(waitUntil(
            [&]
            {
                const auto row = coordinator.index().findById(oldestId);
                return row.has_value() && row->has_value() && (*row)->ocrStatus == QStringLiteral("done");
            }))
            << "超过 200 行的旧主键应当仍能按主键重新入队";
    const auto retried = coordinator.index().findById(oldestId);
    ASSERT_TRUE(retried.has_value());
    ASSERT_TRUE(retried->has_value());
    EXPECT_EQ((*retried)->ocrSnippet, QStringLiteral("很久以前"));
    EXPECT_EQ(fake->calls(), 1);
}

/**
 * @brief 后端不可用时队列停住、只报一次，恢复后重试待识别行即可完成
 */
TEST_F(MemoryCoordinator, UnavailableEnginePausesUntilRetry)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());

    auto          engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("恢复后文本"))});
    auto         *fake   = engine.get();
    const QString reason = QStringLiteral("测试替身：识别后端不可用");
    fake->setUnavailable(reason);
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    QSignalSpy  availability(&coordinator, &Coordinator::ocrAvailabilityChanged);

    coordinator.start();

    ASSERT_TRUE(waitUntil([&] { return availability.count() >= 1; })) << "首个事件循环帧后应复查一次后端可用性";
    EXPECT_FALSE(availability.at(0).at(0).toBool());
    EXPECT_EQ(availability.at(0).at(1).toString(), reason);

    const auto shot = makeShot(QStringLiteral("paused.png"), Qt::darkMagenta);
    coordinator.noteScreenshot(shot, QSize{32, 24}, CaptureSourceInfo{});
    const auto pending = findResult(coordinator.index(), shot);
    ASSERT_TRUE(pending.has_value());
    EXPECT_EQ(pending->ocrStatus, QStringLiteral("pending")) << "后端不可用时条目应保持待识别";
    EXPECT_EQ(fake->calls(), 0);

    fake->setAvailable();
    coordinator.retryPending();

    EXPECT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), shot, QStringLiteral("done")); }));
    EXPECT_EQ(fake->calls(), 1);
    ASSERT_GE(availability.count(), 2);
    EXPECT_TRUE(availability.last().at(0).toBool()) << "后端恢复后应发一次可用";
    EXPECT_TRUE(availability.last().at(1).toString().isEmpty());
}

/**
 * @brief 后端在读图途中掉线时，那一条回到队头，恢复后仍会被识别
 * @details 病灶出现在「已出队、读图回来了、才发现在线」这一刻：条目此时不在队列里，
 *          只清运行位就再也轮不到它。判据落在恢复后第一张新截图进来时被识别的是谁——
 *          队头必须是掉线前那一条，否则它从此消失（库里一直停在待识别）。
 */
TEST_F(MemoryCoordinator, TaskDequeuedDuringReadSurvivesBackendLoss)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());
    ASSERT_TRUE(settings.setValue(kMemoryConsentAsked, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("掉线前那一张")), makeResult(QStringLiteral("掉线后那一张"))});
    auto       *fake   = engine.get();
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    QSignalSpy  availability(&coordinator, &Coordinator::ocrAvailabilityChanged);

    coordinator.start();
    const auto lost = makeShot(QStringLiteral("lost.png"), Qt::darkCyan);
    coordinator.noteScreenshot(lost, QSize{32, 24}, CaptureSourceInfo{});

    // 读图在别的线程上跑：趁它还没回来把后端关掉，落在 handlePrepared 的复查上
    fake->setUnavailable(QStringLiteral("测试替身：读图途中掉线"));
    ASSERT_TRUE(waitUntil([&] { return availability.count() >= 1; })) << "读图回来后应当察觉后端已不可用";
    EXPECT_FALSE(availability.last().at(0).toBool());
    EXPECT_EQ(fake->calls(), 0);
    EXPECT_EQ(resultCount(coordinator.index()), 1) << "掉线不该丢掉已入库的那一行";

    // 恢复后不再手动重试：正常来一张新截图就该把两条都推完
    fake->setAvailable();
    const auto next = makeShot(QStringLiteral("next.png"), Qt::darkYellow);
    coordinator.noteScreenshot(next, QSize{32, 24}, CaptureSourceInfo{});

    ASSERT_TRUE(waitUntil(
            [&]
            {
                return hasStatus(coordinator.index(), lost, QStringLiteral("done")) && hasStatus(coordinator.index(), next, QStringLiteral("done"));
            }))
            << "掉线时那条已出队的任务从此轮不到了";
    const auto lostRow = findResult(coordinator.index(), lost);
    ASSERT_TRUE(lostRow.has_value());
    EXPECT_EQ(lostRow->ocrSnippet, QStringLiteral("掉线前那一张")) << "队头应当还是掉线前那一条";
    EXPECT_EQ(fake->calls(), 2);
}

/**
 * @brief 关闭后不再收新截图，重新开启时把库里的待识别行恢复出来
 */
TEST_F(MemoryCoordinator, DisablingStopsQueueAndReEnablingRecoversPending)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());
    ASSERT_TRUE(settings.setValue(kMemoryConsentAsked, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("关闭前")), makeResult(QStringLiteral("重新开启后"))});
    auto       *fake   = engine.get();
    Coordinator coordinator{settings, databasePath(), std::move(engine)};

    coordinator.start();
    const auto first = makeShot(QStringLiteral("before-disable.png"), Qt::red);
    coordinator.noteScreenshot(first, QSize{32, 24}, CaptureSourceInfo{});
    EXPECT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), first, QStringLiteral("done")); }));
    EXPECT_EQ(fake->calls(), 1);

    coordinator.setEnabled(false);
    EXPECT_FALSE(settings.boolValue(kMemoryEnabled, true));
    EXPECT_TRUE(coordinator.index().isOpen()) << "关闭开关不该关掉数据库";

    const auto second = makeShot(QStringLiteral("while-disabled.png"), Qt::blue);
    coordinator.noteScreenshot(second, QSize{32, 24}, CaptureSourceInfo{});
    EXPECT_FALSE(findResult(coordinator.index(), second).has_value()) << "关闭后不该建立新索引";
    EXPECT_EQ(fake->calls(), 1);

    MemoryUpsert entry;
    entry.filePath   = second;
    entry.source     = MemorySource::Capture;
    entry.capturedAt = QDateTime::currentDateTime();
    entry.size       = QSize{32, 24};
    ASSERT_TRUE(coordinator.index().upsertPending(entry).has_value());

    coordinator.setEnabled(true);
    EXPECT_TRUE(settings.boolValue(kMemoryEnabled, false));
    EXPECT_TRUE(settings.boolValue(kMemoryConsentAsked, false));
    EXPECT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), second, QStringLiteral("done")); }));
    EXPECT_EQ(fake->calls(), 2);
}

/**
 * @brief 清理缺失文件时删行、发一次提示，再清一次不再重复提示
 */
TEST_F(MemoryCoordinator, PruneMissingRemovesRowsAndNotifiesOnce)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{});
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    coordinator.start();

    QSignalSpy messages(&coordinator, &Coordinator::messageForUser);
    QSignalSpy changed(&coordinator, &Coordinator::changed);

    const auto   missing = root() / "already-gone.png";
    MemoryUpsert entry;
    entry.filePath   = missing;
    entry.source     = MemorySource::Capture;
    entry.capturedAt = QDateTime::currentDateTime();
    entry.size       = QSize{32, 24};
    ASSERT_TRUE(coordinator.index().upsertPending(entry).has_value());
    ASSERT_EQ(resultCount(coordinator.index()), 1);

    coordinator.pruneMissing();

    EXPECT_EQ(resultCount(coordinator.index()), 0);
    ASSERT_EQ(messages.count(), 1) << "删掉缺失行应提示一次";
    EXPECT_EQ(messages.at(0).at(1).value<ToastKind>(), ToastKind::Information);
    EXPECT_GT(changed.count(), 0);

    coordinator.pruneMissing();
    EXPECT_EQ(messages.count(), 1) << "没有删行时不该重复提示";
}

/**
 * @brief 启动时的缺失行复查一天只做一次，隔得久了才再做
 */
TEST_F(MemoryCoordinator, StartupPrunesMissingRowsAtMostOnceADay)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());

    const auto missing = root() / "already-gone-today.png";
    qint64     now     = QDateTime::currentSecsSinceEpoch();
    {
        auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{});
        Coordinator seeder{settings, databasePath(), std::move(engine)};
        seeder.setClockForTesting([&now] { return now; });
        seeder.start();
        QCoreApplication::processEvents();
        QCoreApplication::processEvents();
        ASSERT_EQ(settings.stringValue(kMemoryLastPruneAt, QString{}), QString::number(now)) << "第一次启动查过一轮就把时刻记下来";

        MemoryUpsert entry;
        entry.filePath   = missing;
        entry.source     = MemorySource::Capture;
        entry.capturedAt = QDateTime::currentDateTime();
        entry.size       = QSize{32, 24};
        ASSERT_TRUE(seeder.index().upsertPending(entry).has_value());
        ASSERT_EQ(resultCount(seeder.index()), 1);
    }

    {
        auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{});
        Coordinator coordinator{settings, databasePath(), std::move(engine)};
        coordinator.setClockForTesting([&now] { return now; });
        coordinator.start();
        QCoreApplication::processEvents();
        QCoreApplication::processEvents();
        EXPECT_EQ(resultCount(coordinator.index()), 1) << "一天之内再次启动不该再全表复查缺失行";
        EXPECT_EQ(settings.stringValue(kMemoryLastPruneAt, QString{}), QString::number(now)) << "清理过就把时刻记下来，下一次从它起算";
    }

    // 表里没有记录时按「从没清过」算：上面那次清理已经把时刻写进设置，这里把它挪回两天前
    ASSERT_EQ(settings.stringValue(kMemoryLastPruneAt, QString{}), QString::number(now));
    now += 2 * 24 * 60 * 60;
    {
        auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{});
        Coordinator coordinator{settings, databasePath(), std::move(engine)};
        coordinator.setClockForTesting([&now] { return now; });
        QSignalSpy   messages(&coordinator, &Coordinator::messageForUser);
        coordinator.start();

        EXPECT_TRUE(waitUntil([&] { return resultCount(coordinator.index()) == 0; })) << "隔了一天应复查并清掉原图已不在的那一行";
        ASSERT_EQ(messages.count(), 1);
        EXPECT_EQ(messages.at(0).at(1).value<ToastKind>(), ToastKind::Information);
    }
}

/**
 * @brief 启动只同步开库：全表 stat 与待识别恢复都排到事件循环首帧之后
 * @details 判据是 start() 返回那一刻库已打开、但缺失行还在、识别引擎一次都没被叫；
 *          事件循环转起来之后两件事都做完。
 */
TEST_F(MemoryCoordinator, StartupDefersPruneAndRecoveryUntilAfterFirstEventLoopPass)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());
    ASSERT_TRUE(settings.setValue(kMemoryConsentAsked, true).has_value());

    const auto missing = root() / "deferred-startup-gone.png";
    const auto pending = makeShot(QStringLiteral("deferred-startup-pending.png"), Qt::darkGreen);
    {
        auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{});
        Coordinator seeder{settings, databasePath(), std::move(engine)};
        ASSERT_TRUE(seeder.index().open().has_value());
        for (const auto &path: {missing, pending})
        {
            MemoryUpsert entry;
            entry.filePath   = path;
            entry.source     = MemorySource::Capture;
            entry.capturedAt = QDateTime::currentDateTime();
            entry.size       = QSize{32, 24};
            ASSERT_TRUE(seeder.index().upsertPending(entry).has_value());
        }
        ASSERT_EQ(resultCount(seeder.index()), 2);
    }

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(QStringLiteral("首帧后恢复"))});
    auto       *fake   = engine.get();
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    coordinator.setClockForTesting([] { return qint64{10'000} * 24 * 60 * 60; });
    QSignalSpy  messages(&coordinator, &Coordinator::messageForUser);

    coordinator.start();

    ASSERT_TRUE(coordinator.index().isOpen()) << "开库仍要同步完成，界面才能立刻知道库的状态";
    EXPECT_EQ(resultCount(coordinator.index()), 2) << "start() 返回时还没轮到全表复查";
    EXPECT_EQ(fake->calls(), 0) << "start() 返回时还不该开始待识别恢复";
    EXPECT_FALSE(findResult(coordinator.index(), pending)->ocrSnippet.contains(QStringLiteral("首帧后恢复")));
    EXPECT_EQ(messages.count(), 0);

    EXPECT_TRUE(waitUntil([&] { return resultCount(coordinator.index()) == 1 && hasStatus(coordinator.index(), pending, QStringLiteral("done")); }));
    EXPECT_FALSE(findResult(coordinator.index(), missing).has_value());
    EXPECT_EQ(fake->calls(), 1);
    ASSERT_EQ(messages.count(), 1);
    EXPECT_EQ(messages.at(0).at(1).value<ToastKind>(), ToastKind::Information);
}

/**
 * @brief 进记忆页用的节流入口一天只复查一次，显式清理入口不受限
 */
TEST_F(MemoryCoordinator, MemoryPagePruneIsThrottledButExplicitPruneAlwaysRuns)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());
    qint64 now = 1'000'000;

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{});
    Coordinator coordinator{settings, databasePath(), std::move(engine)};
    coordinator.setClockForTesting([&now] { return now; });
    coordinator.start();
    EXPECT_TRUE(waitUntil([&] { return settings.stringValue(kMemoryLastPruneAt, QString{}) == QString::number(now); })) << "启动那一次复查应当记下时刻";

    const auto addMissing = [&](const QString &name)
    {
        MemoryUpsert entry;
        entry.filePath   = root() / name.toStdWString();
        entry.source     = MemorySource::Capture;
        entry.capturedAt = QDateTime::currentDateTime();
        entry.size       = QSize{32, 24};
        ASSERT_TRUE(coordinator.index().upsertPending(entry).has_value());
    };

    addMissing(QStringLiteral("throttled-a.png"));
    now += 23 * 60 * 60;
    coordinator.pruneMissingIfDue();
    EXPECT_EQ(resultCount(coordinator.index()), 1) << "一天之内进页不该全表复查";
    EXPECT_EQ(settings.stringValue(kMemoryLastPruneAt, QString{}), QString::number(now - 23 * 60 * 60));

    QSignalSpy messages(&coordinator, &Coordinator::messageForUser);
    coordinator.pruneMissing();
    EXPECT_EQ(resultCount(coordinator.index()), 0) << "显式清理入口不受节流限制";
    EXPECT_EQ(messages.count(), 1);
    EXPECT_EQ(settings.stringValue(kMemoryLastPruneAt, QString{}), QString::number(now)) << "显式清理同样刷新时刻";

    messages.clear();
    addMissing(QStringLiteral("throttled-b.png"));
    now += 24 * 60 * 60 - 1;
    coordinator.pruneMissingIfDue();
    EXPECT_EQ(resultCount(coordinator.index()), 1) << "差一秒满一天仍不该复查";
    now += 1;
    coordinator.pruneMissingIfDue();
    EXPECT_EQ(resultCount(coordinator.index()), 0) << "满一天后节流入口才复查";
    EXPECT_EQ(messages.count(), 1);
}

/**
 * @brief 超长识别文本按 UTF-8 字节截到上限，并在库里留下截断标记
 */
TEST_F(MemoryCoordinator, LongOcrTextIsTruncatedAndFlagged)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());

    const QString longText = QString(kMaxOcrTextBytes + 4'464, QLatin1Char('a'));
    auto          engine   = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{makeResult(longText)});
    Coordinator   coordinator{settings, databasePath(), std::move(engine)};

    coordinator.start();
    const auto shot = makeShot(QStringLiteral("long-text.png"), Qt::darkGray);
    coordinator.noteScreenshot(shot, QSize{32, 24}, CaptureSourceInfo{});
    EXPECT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), shot, QStringLiteral("done")); }));

    const auto summary = storedOcrSummary(databasePath(), shot);
    ASSERT_TRUE(summary.has_value()) << "读不回条目的 OCR 长度与截断标记";
    EXPECT_EQ(summary->first, kMaxOcrTextBytes);
    EXPECT_TRUE(summary->second) << "超过上限的文本应标记为已截断";
}

/**
 * @brief 一行都没认出来也算完成，文本为空而不是失败
 */
TEST_F(MemoryCoordinator, EmptyOcrResultIsDoneWithEmptyText)
{
    SettingsStore settings{settingsPath()};
    ASSERT_TRUE(settings.setValue(kMemoryEnabled, true).has_value());

    auto        engine = std::make_unique<FakeOcrEngine>(std::deque<Expected<OcrResult>>{OcrResult{}});
    Coordinator coordinator{settings, databasePath(), std::move(engine)};

    coordinator.start();
    const auto shot = makeShot(QStringLiteral("empty.png"), Qt::black);
    coordinator.noteScreenshot(shot, QSize{32, 24}, CaptureSourceInfo{});

    EXPECT_TRUE(waitUntil([&] { return hasStatus(coordinator.index(), shot, QStringLiteral("done")); }));
    const auto result = findResult(coordinator.index(), shot);
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->ocrSnippet.isEmpty());
}
