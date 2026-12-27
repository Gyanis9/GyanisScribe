// 步骤截图批扫器的直测：逐张识别、命中即覆写、读不出的记失败；第二批在跑时当场收尾而不是打断第一批。
// 命中图用渐变而不是纯色：马赛克在一整块同色上平均出来的像素与原图逐点相同，
// 「字节变了」这条判据就会为了错误的原因成立，判不出覆写有没有真的发生。

#include "App/StepsAutoRedactor.h"

#include "Base/Logger.h"
#include "Base/Types.h"
#include "Core/Ocr/IOcrEngine.h"
#include "Core/Ocr/OcrTypes.h"
#include "Core/Privacy/RedactImage.h"
#include "Core/Privacy/RedactionGeometry.h"
#include "Core/Settings/SettingsStore.h"
#include "Plugins/Barcode/BarcodeDecoder.h"

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QImage>
#include <QPainter>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>

#include <gtest/gtest.h>

#if defined(GYANISSCRIBE_HAS_ZXING)
#include <ZXing/BarcodeFormat.h>
#include <ZXing/CreateBarcode.h>
#include <ZXing/WriteBarcode.h>
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

using GyanisScribe::App::StepsAutoRedactor;
using GyanisScribe::Base::Error;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Base::Expected;
using GyanisScribe::Core::IOcrEngine;
using GyanisScribe::Core::OcrLine;
using GyanisScribe::Core::OcrResult;
using GyanisScribe::Core::OcrWord;
using GyanisScribe::Core::SettingsStore;

namespace
{
    /// 界面线程上等一批落地的最长时限：到点判红，而不是让用例挂住
    constexpr qint64 kWaitPatienceMs = 5'000;

    /**
     * @brief 命中框：落在图片内部，四边都留出余量
     * @return 假引擎与判据共用的那一块矩形
     */
    QRect hitBox()
    {
        return QRect{10, 10, 120, 20};
    }

    /// 假引擎对任意正常图给出的那一行手机号
    OcrResult phoneResult()
    {
        OcrLine line;
        line.boundingBox = hitBox();
        line.words       = {OcrWord{QStringLiteral("13800138000"), hitBox()}};

        OcrResult result;
        result.language = QStringLiteral("zh-Hans");
        result.lines    = {line};
        return result;
    }

    /**
     * @brief 对任意图都返回一个手机号的假引擎
     * @details 批扫器不挑后端，只看结果里有没有命中；文本固定写成一个合法的 11 位号码，
     *          行框与词框都取 hitBox，命中项的物理框因此可预期。
     */
    class PhoneEngine final : public IOcrEngine
    {
    public:
        /**
         * @brief 后端显示名
         * @return 固定为批扫替身
         */
        [[nodiscard]] QString name() const override
        {
            return QStringLiteral("批扫替身");
        }

        /**
         * @brief 本后端此刻能不能用
         * @return 恒为可用
         */
        [[nodiscard]] bool isAvailable() const override
        {
            return true;
        }

        /**
         * @brief 不可用的原因
         * @return 用例不动这一格，为空串
         */
        [[nodiscard]] QString unavailableReason() const override
        {
            return {};
        }

        /**
         * @brief 可选语言标签
         * @return 与本仓识别链同形的一项
         */
        [[nodiscard]] QStringList supportedLanguages() const override
        {
            return {QStringLiteral("zh-Hans")};
        }

        /**
         * @brief 返回一行手机号
         * @param image 交进来的那张图，用例只看它是不是真的送到了
         * @param language 不使用
         * @return 一行「13800138000」的结果；空图返回失败
         */
        [[nodiscard]] Expected<OcrResult> recognize(const QImage &image, const QString &) override
        {
            ++calls;
            if (image.isNull())
            {
                return std::unexpected(Error{ErrorCode::InvalidArgument, "交进来的图是空图"});
            }

            return phoneResult();
        }

        int calls = 0; ///< 进入识别体的次数
    };

    /// 让假引擎停在识别中，并记录它跑在哪个线程
    struct RecognitionGate
    {
        std::mutex              mutex;
        std::condition_variable changed;
        bool                    entered         = false; ///< 已经进入识别体
        bool                    released        = false; ///< 允许识别返回
        bool                    throwOnRelease  = false; ///< 放行后抛异常，验证逐张兜底
        int                     calls           = 0;     ///< 进入识别体的次数
        std::thread::id         workerThread;            ///< 进入识别体的线程

        /// 从工作线程进入：记下已进入，然后等放行
        void enter()
        {
            std::unique_lock lock{mutex};
            ++calls;
            workerThread = std::this_thread::get_id();
            entered      = true;
            changed.notify_all();
            changed.wait(lock, [this] { return released; });
        }

        /// 放行所有等待的识别
        void release()
        {
            {
                const std::lock_guard lock{mutex};
                released = true;
            }
            changed.notify_all();
        }

        [[nodiscard]] bool hasEntered()
        {
            const std::lock_guard lock{mutex};
            return entered;
        }

        [[nodiscard]] int callCount()
        {
            const std::lock_guard lock{mutex};
            return calls;
        }
    };

    /**
     * @brief 停在识别里的假引擎：返回值与 PhoneEngine 相同，另可放行后抛异常
     */
    class GatedEngine final : public IOcrEngine
    {
    public:
        explicit GatedEngine(std::shared_ptr<RecognitionGate> gate) : m_gate(std::move(gate))
        {
        }

        [[nodiscard]] QString name() const override
        {
            return QStringLiteral("闸门替身");
        }

        [[nodiscard]] bool isAvailable() const override
        {
            return true;
        }

        [[nodiscard]] QString unavailableReason() const override
        {
            return {};
        }

        [[nodiscard]] QStringList supportedLanguages() const override
        {
            return {QStringLiteral("zh-Hans")};
        }

        [[nodiscard]] Expected<OcrResult> recognize(const QImage &image, const QString &) override
        {
            if (image.isNull())
            {
                return std::unexpected(Error{ErrorCode::InvalidArgument, "交进来的图是空图"});
            }
            m_gate->enter();
            if (m_gate->throwOnRelease)
            {
                throw std::runtime_error("识别后端突然抛错");
            }
            return phoneResult();
        }

    private:
        std::shared_ptr<RecognitionGate> m_gate; ///< 用例用来卡住与放行
    };

    /**
     * @brief 总是自报不可用的假引擎：批扫不该拿图去调它
     */
    class UnavailableEngine final : public IOcrEngine
    {
    public:
        [[nodiscard]] QString name() const override
        {
            return QStringLiteral("不可用替身");
        }

        [[nodiscard]] bool isAvailable() const override
        {
            return false;
        }

        [[nodiscard]] QString unavailableReason() const override
        {
            return QStringLiteral("识别模型不在");
        }

        [[nodiscard]] QStringList supportedLanguages() const override
        {
            return {};
        }

        [[nodiscard]] Expected<OcrResult> recognize(const QImage &, const QString &) override
        {
            ++calls;
            return std::unexpected(Error{ErrorCode::DependencyMissing, "不该被调用"});
        }

        int calls = 0; ///< 不应该有任何一次
    };

    /// 作用域内保证放行，断言失败早退也不会把工作线程留在闸门里
    struct GateReleaseGuard
    {
        std::shared_ptr<RecognitionGate> gate;
        ~GateReleaseGuard()
        {
            gate->release();
        }
    };

    std::unique_ptr<QApplication> application;

    class StepsAutoRedactorFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestStepsAutoRedactor";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);

            // 日志只留错误级并落到临时目录：协调器每一张都会说一句「正在检查」，控制台上不该被它冲散
            const auto logDirectory = std::filesystem::temp_directory_path() / "GyanisScribe-StepsAutoRedactor-logs";
            static_cast<void>(GyanisScribe::Base::Logger::initialize(logDirectory, GyanisScribe::Base::Severity::Error));
        }

        static void TearDownTestSuite()
        {
            GyanisScribe::Base::Logger::shutdown();
            application.reset();
        }

        void SetUp() override
        {
            const auto caseName = ::testing::UnitTest::GetInstance()->current_test_info()->name();
            m_iniFile           = std::filesystem::temp_directory_path() / std::format("GyanisScribe-StepsAutoRedactor-{}.ini", caseName);
            std::error_code ignored;
            std::filesystem::remove(m_iniFile, ignored);
            m_settings = std::make_unique<SettingsStore>(m_iniFile);
        }

        void TearDown() override
        {
            m_settings.reset();
            std::error_code ignored;
            std::filesystem::remove(m_iniFile, ignored);
        }

        std::filesystem::path          m_iniFile;
        std::unique_ptr<SettingsStore> m_settings;
    };

    /**
     * @brief 在界面线程上等一个判据成立
     * @tparam Predicate 判据类型
     * @param predicate 要等到成立的那一条
     * @param patienceMs 最长等待毫秒数
     * @return 最后由判据给出的结果
     */
    template<typename Predicate>
    [[nodiscard]] bool waitUntil(Predicate predicate, const qint64 patienceMs = kWaitPatienceMs)
    {
        QElapsedTimer watch;
        watch.start();
        while (watch.elapsed() < patienceMs)
        {
            if (predicate())
            {
                return true;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }
        return predicate();
    }

    /**
     * @brief 写一张渐变 PNG 当步骤截图
     * @param path 目标文件
     * @param size 像素尺寸
     * @return 写成功为 true
     * @details 渐变让每一块马赛克的均值都与其覆盖的像素不同，覆写与否在像素上分得出来
     */
    bool writeGradientPng(const std::filesystem::path &path, const QSize &size)
    {
        QImage image{size, QImage::Format_ARGB32_Premultiplied};
        for (int y = 0; y < size.height(); ++y)
        {
            for (int x = 0; x < size.width(); ++x)
            {
                image.setPixelColor(x, y, QColor{(x * 255) / size.width(), (y * 255) / size.height(), 128});
            }
        }
        return image.save(QString::fromStdWString(path.wstring()), "PNG");
    }

    /**
     * @brief 读一个文件的全部字节
     * @param path 目标文件
     * @return 文件内容；读不出来时为空
     */
    std::vector<char> readBytes(const std::filesystem::path &path)
    {
        std::ifstream stream{path, std::ios::binary};
        return std::vector<char>{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
    }

#if defined(GYANISSCRIBE_HAS_ZXING)
    /**
     * @brief 自造一张带静区的 Code128 灰度图
     * @param payload 码里承载的文本
     * @param scale 每个模块放大到的像素数
     * @return 自带像素副本的图
     */
    QImage renderCode128(const std::string &payload, const int scale)
    {
        const auto         barcode  = ZXing::CreateBarcodeFromText(payload, ZXing::CreatorOptions{ZXing::BarcodeFormat::Code128});
        const ZXing::Image rendered = ZXing::WriteBarcodeToImage(barcode, ZXing::WriterOptions{}.scale(scale).addQuietZones(true));
        return QImage{rendered.data(), rendered.width(), rendered.height(), rendered.rowStride(), QImage::Format_Grayscale8}.copy();
    }
#endif
} // namespace

/// 三张图里两张命中、一张读不出来：命中即覆写，坏图原样留着并记失败
TEST_F(StepsAutoRedactorFixture, RedactsHitsAndCountsFailures)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());

    const auto root   = std::filesystem::path{directory.path().toStdWString()};
    const auto first  = root / "step-001.png";
    const auto second = root / "step-002.png";
    const auto broken = root / "step-003.png";
    ASSERT_TRUE(writeGradientPng(first, QSize{240, 160}));
    ASSERT_TRUE(writeGradientPng(second, QSize{240, 160}));
    // 零字节文件：QImage 读出来是空图，批扫器该把它记成失败而不是当成没命中
    std::ofstream emptyFile{broken, std::ios::binary};
    ASSERT_TRUE(emptyFile.good());
    emptyFile.close();
    ASSERT_TRUE(readBytes(broken).empty()) << "坏图应当是零字节";

    const QImage originalFirst{QString::fromStdWString(first.wstring())};
    ASSERT_FALSE(originalFirst.isNull());
    const std::vector<char> beforeFirst  = readBytes(first);
    const std::vector<char> beforeSecond = readBytes(second);
    ASSERT_FALSE(beforeFirst.empty());

    auto              engine = std::make_unique<PhoneEngine>();
    auto             *fake   = engine.get();
    StepsAutoRedactor redactor{*m_settings, std::move(engine)};

    int  scanned  = 0;
    int  redacted = 0;
    int  failed   = 0;
    bool finished = false;
    std::vector<std::size_t> redactedIndices;
    redactor.run({StepsAutoRedactor::StepImage{first, 1.0}, StepsAutoRedactor::StepImage{second, 1.0}, StepsAutoRedactor::StepImage{broken, 1.0}},
                 [&](const int scannedCount, const int redactedCount, const int failedCount, const std::vector<std::size_t> &indices)
                 {
                     scanned  = scannedCount;
                     redacted = redactedCount;
                     failed   = failedCount;
                     redactedIndices = indices;
                     finished = true;
                 });

    ASSERT_TRUE(waitUntil([&] { return finished; })) << "一批没有收尾";
    EXPECT_FALSE(redactor.isRunning());
    EXPECT_EQ(scanned, 3) << "三张都要过一遍";
    EXPECT_EQ(redacted, 2) << "两张命中应当被抓出来";
    EXPECT_EQ(failed, 1) << "零字节那张应当记成失败";
    EXPECT_EQ(redactedIndices, (std::vector<std::size_t>{0, 1})) << "只回报实际覆写的原下标";
    EXPECT_EQ(fake->calls, 2) << "坏图不该送到引擎";

    // 命中的两张真的被覆写；坏图一个字节都没动
    EXPECT_TRUE(readBytes(first) != beforeFirst) << "命中的图字节没变";
    EXPECT_TRUE(readBytes(second) != beforeSecond) << "命中的图字节没变";
    EXPECT_TRUE(readBytes(broken).empty()) << "坏图不该被写进东西";

    // 覆写发生在命中框里：同一块矩形内重读出来的像素与原来不同
    const QImage redactedFirst{QString::fromStdWString(first.wstring())};
    ASSERT_EQ(redactedFirst.size(), originalFirst.size());
    const QRect box     = hitBox();
    int         changed = 0;
    for (int y = box.top(); y <= box.bottom(); ++y)
    {
        for (int x = box.left(); x <= box.right(); ++x)
        {
            if (redactedFirst.pixelColor(x, y) != originalFirst.pixelColor(x, y))
            {
                ++changed;
            }
        }
    }
    EXPECT_GT(changed, 0) << "命中框里应当有像素被马赛克改掉";
}

/// 一批没跑完又来一批：后来这次当场收尾，第一批照旧跑完
TEST_F(StepsAutoRedactorFixture, FinishesTheSecondRunImmediately)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());

    const auto root   = std::filesystem::path{directory.path().toStdWString()};
    const auto first  = root / "step-001.png";
    const auto second = root / "step-002.png";
    ASSERT_TRUE(writeGradientPng(first, QSize{240, 160}));
    ASSERT_TRUE(writeGradientPng(second, QSize{240, 160}));

    auto              engine = std::make_unique<PhoneEngine>();
    StepsAutoRedactor redactor{*m_settings, std::move(engine)};

    int  redacted = 0;
    bool finished = false;
    std::vector<std::size_t> redactedIndices;
    redactor.run({StepsAutoRedactor::StepImage{first, 1.0}, StepsAutoRedactor::StepImage{second, 1.0}},
                 [&](const int, const int redactedCount, const int, const std::vector<std::size_t> &indices)
                 {
                     redacted = redactedCount;
                     redactedIndices = indices;
                     finished = true;
                 });

    bool secondDone = false;
    redactor.run({StepsAutoRedactor::StepImage{first, 1.0}}, [&](const int, const int, const int, const std::vector<std::size_t> &indices) { secondDone = indices.empty(); });
    // 调用方拿这一次的回调去开审核窗：不同步收尾就会让那扇窗永远等下去
    EXPECT_TRUE(secondDone) << "第二批的调用方没有被当场收尾";
    EXPECT_TRUE(redactor.isRunning()) << "第一批还在跑";

    ASSERT_TRUE(waitUntil([&] { return finished; })) << "第一批没有收尾";
    EXPECT_EQ(redacted, 2) << "第一批的图不该被第二批顶掉";
    EXPECT_EQ(redactedIndices, (std::vector<std::size_t>{0, 1}));
    EXPECT_FALSE(redactor.isRunning());
}

/// 识别在后台跑时界面事件照常处理；这一批没收尾前再来一批仍当场收尾，读数属于第一批
TEST_F(StepsAutoRedactorFixture, RecognitionLeavesGuiResponsiveAndSecondRunKeepsFirstBatchCounts)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());

    const auto root = std::filesystem::path{directory.path().toStdWString()};
    const auto shot = root / "step-background.png";
    ASSERT_TRUE(writeGradientPng(shot, QSize{240, 160}));
    const std::vector<char> before = readBytes(shot);

    const auto gate = std::make_shared<RecognitionGate>();
    GateReleaseGuard releaseGuard{gate};
    auto             engine = std::make_unique<GatedEngine>(gate);
    auto            *fake   = engine.get();
    StepsAutoRedactor redactor{*m_settings, std::move(engine)};

    int  scanned  = 0;
    int  redacted = 0;
    int  failed   = 0;
    bool finished = false;
    std::vector<std::size_t> redactedIndices;
    redactor.run({StepsAutoRedactor::StepImage{shot, 1.0}},
                 [&](const int scannedCount, const int redactedCount, const int failedCount, const std::vector<std::size_t> &indices)
                 {
                     scanned  = scannedCount;
                     redacted = redactedCount;
                     failed   = failedCount;
                     redactedIndices = indices;
                     finished = true;
                 });
    ASSERT_TRUE(redactor.isRunning());
    ASSERT_TRUE(waitUntil([&] { return gate->hasEntered(); })) << "后台没有进入识别";
    EXPECT_NE(gate->workerThread, std::this_thread::get_id()) << "识别应当在非界面线程跑";

    // 工作线程还卡在识别里，界面线程必须还能把事件循环转起来
    bool guiTimerFired = false;
    QTimer::singleShot(0, [&] { guiTimerFired = true; });
    EXPECT_TRUE(waitUntil([&] { return guiTimerFired; })) << "识别期间界面事件被堵住";

    int  busyScanned  = -1;
    int  busyRedacted = -1;
    int  busyFailed   = -1;
    bool busyFinished = false;
    std::vector<std::size_t> busyIndices{99};
    redactor.run({StepsAutoRedactor::StepImage{root / "not-read.png", 1.0}},
                 [&](const int scannedCount, const int redactedCount, const int failedCount, const std::vector<std::size_t> &indices)
                 {
                     busyScanned  = scannedCount;
                     busyRedacted = redactedCount;
                     busyFailed   = failedCount;
                     busyIndices  = indices;
                     busyFinished = true;
                 });
    EXPECT_TRUE(busyFinished) << "上一批没跑完时应当当场收尾";
    EXPECT_EQ(busyScanned, 1) << "读数应当属于正在跑的第一批";
    EXPECT_EQ(busyRedacted, 0);
    EXPECT_EQ(busyFailed, 0);
    EXPECT_TRUE(busyIndices.empty()) << "还没扫出新结果时不能把旧命中下标当成本批结果";
    EXPECT_TRUE(redactor.isRunning());
    EXPECT_FALSE(finished) << "放行之前第一批不该被第二批顶掉";
    EXPECT_EQ(readBytes(shot), before) << "识别还没回来不该覆写原图";

    gate->release();
    ASSERT_TRUE(waitUntil([&] { return finished; })) << "放行后第一批没有收尾";
    EXPECT_FALSE(redactor.isRunning());
    EXPECT_EQ(scanned, 1);
    EXPECT_EQ(redacted, 1);
    EXPECT_EQ(failed, 0);
    EXPECT_EQ(redactedIndices, (std::vector<std::size_t>{0}));
    EXPECT_EQ(gate->callCount(), 1) << "第二批不排队，不该再调用识别";
    EXPECT_EQ(fake->name(), QStringLiteral("闸门替身"));
    EXPECT_TRUE(readBytes(shot) != before) << "识别回来后第一批应当打码覆写";
}

/// 单张识别抛异常只记这一张失败，后面的图照做，原图保留
TEST_F(StepsAutoRedactorFixture, EngineExceptionCountsEachImageAsFailedWithoutBlockingTheRest)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());

    const auto root   = std::filesystem::path{directory.path().toStdWString()};
    const auto first  = root / "step-throw-1.png";
    const auto second = root / "step-throw-2.png";
    ASSERT_TRUE(writeGradientPng(first, QSize{240, 160}));
    ASSERT_TRUE(writeGradientPng(second, QSize{240, 160}));
    const std::vector<char> beforeFirst  = readBytes(first);
    const std::vector<char> beforeSecond = readBytes(second);

    const auto gate = std::make_shared<RecognitionGate>();
    gate->throwOnRelease = true;
    auto              engine = std::make_unique<GatedEngine>(gate);
    StepsAutoRedactor redactor{*m_settings, std::move(engine)};

    int  scanned  = 0;
    int  redacted = 0;
    int  failed   = 0;
    bool finished = false;
    std::vector<std::size_t> redactedIndices{99};
    redactor.run({StepsAutoRedactor::StepImage{first, 1.0}, StepsAutoRedactor::StepImage{second, 1.0}},
                 [&](const int scannedCount, const int redactedCount, const int failedCount, const std::vector<std::size_t> &indices)
                 {
                     scanned  = scannedCount;
                     redacted = redactedCount;
                     failed   = failedCount;
                     redactedIndices = indices;
                     finished = true;
                 });
    ASSERT_TRUE(waitUntil([&] { return gate->hasEntered(); }));
    gate->release();
    ASSERT_TRUE(waitUntil([&] { return finished; })) << "一张抛异常不该让整批停在后台";
    EXPECT_FALSE(redactor.isRunning());
    EXPECT_EQ(scanned, 2);
    EXPECT_EQ(redacted, 0);
    EXPECT_EQ(failed, 2);
    EXPECT_TRUE(redactedIndices.empty()) << "失败的不是本次覆写的命中下标";
    EXPECT_EQ(gate->callCount(), 2) << "第一张抛异常后第二张仍应当送识别";
    EXPECT_EQ(readBytes(first), beforeFirst) << "抛异常的图应当原样保留";
    EXPECT_EQ(readBytes(second), beforeSecond) << "抛异常的图应当原样保留";
}

/// 后端自报不可用：每张都记失败、不调识别、不改图（与原来经隐私协调器时同一口径）
TEST_F(StepsAutoRedactorFixture, UnavailableEngineFailsEveryImageWithoutRecognizing)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());

    const auto root   = std::filesystem::path{directory.path().toStdWString()};
    const auto first  = root / "step-unavailable-1.png";
    const auto second = root / "step-unavailable-2.png";
    ASSERT_TRUE(writeGradientPng(first, QSize{240, 160}));
    ASSERT_TRUE(writeGradientPng(second, QSize{240, 160}));
    const std::vector<char> beforeFirst  = readBytes(first);
    const std::vector<char> beforeSecond = readBytes(second);

    auto              engine = std::make_unique<UnavailableEngine>();
    auto             *fake   = engine.get();
    StepsAutoRedactor redactor{*m_settings, std::move(engine)};

    int  scanned  = 0;
    int  redacted = 0;
    int  failed   = 0;
    bool finished = false;
    std::vector<std::size_t> redactedIndices{99};
    redactor.run({StepsAutoRedactor::StepImage{first, 1.0}, StepsAutoRedactor::StepImage{second, 1.0}},
                 [&](const int scannedCount, const int redactedCount, const int failedCount, const std::vector<std::size_t> &indices)
                 {
                     scanned  = scannedCount;
                     redacted = redactedCount;
                     failed   = failedCount;
                     redactedIndices = indices;
                     finished = true;
                 });
    ASSERT_TRUE(waitUntil([&] { return finished; })) << "一批没有收尾";
    EXPECT_FALSE(redactor.isRunning());
    EXPECT_EQ(scanned, 2);
    EXPECT_EQ(redacted, 0);
    EXPECT_EQ(failed, 2);
    EXPECT_TRUE(redactedIndices.empty());
    EXPECT_EQ(fake->calls, 0) << "不可用的后端不该被调用";
    EXPECT_EQ(readBytes(first), beforeFirst);
    EXPECT_EQ(readBytes(second), beforeSecond);
}

/// 识别还没回来时销毁批扫器：析构等后台做完，已经拆线不再回调调用方
TEST_F(StepsAutoRedactorFixture, DestroyingWhileRecognizingWaitsAndDoesNotDeliver)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());

    const auto root = std::filesystem::path{directory.path().toStdWString()};
    const auto shot = root / "step-teardown.png";
    ASSERT_TRUE(writeGradientPng(shot, QSize{240, 160}));

    const auto gate = std::make_shared<RecognitionGate>();
    GateReleaseGuard releaseGuard{gate};
    auto             engine   = std::make_unique<GatedEngine>(gate);
    auto             redactor = std::make_unique<StepsAutoRedactor>(*m_settings, std::move(engine));
    bool             finished = false;
    redactor->run({StepsAutoRedactor::StepImage{shot, 1.0}},
                  [&](const int, const int, const int, const std::vector<std::size_t> &) { finished = true; });
    ASSERT_TRUE(waitUntil([&] { return gate->hasEntered(); }));

    // 析构会阻塞等这批收尾，所以必须由另一条线程放行；稍等一会确保析构已经开始等
    std::thread releaser{[gate]
                         {
                             std::this_thread::sleep_for(std::chrono::milliseconds{100});
                             gate->release();
                         }};
    redactor.reset();
    releaser.join();
    EXPECT_EQ(gate->callCount(), 1) << "析构应当等这一张识别返回后才继续";
    EXPECT_TRUE(gate->hasEntered());
    EXPECT_FALSE(finished) << "对象已开始析构，旧的收尾回调不该再触发";
}

/// 2 倍屏的步骤截图按物理像素存，马赛克框与块边长要按逻辑像素折算后再画回物理像素
TEST_F(StepsAutoRedactorFixture, HighDpiMosaicUsesLogicalSize)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());

    const auto root = std::filesystem::path{directory.path().toStdWString()};
    const auto shot = root / "step-hidpi.png";
    const QSize physicalSize{2000, 1200};
    const QSize logicalSize{physicalSize.width() / 2, physicalSize.height() / 2};
    ASSERT_TRUE(writeGradientPng(shot, physicalSize));

    const QImage original{QString::fromStdWString(shot.wstring())};
    ASSERT_FALSE(original.isNull());
    const std::vector<char> before = readBytes(shot);

    auto              engine = std::make_unique<PhoneEngine>();
    StepsAutoRedactor redactor{*m_settings, std::move(engine)};

    int  redacted = -1;
    bool finished = false;
    redactor.run({StepsAutoRedactor::StepImage{shot, 2.0}},
                 [&](const int, const int redactedCount, const int, const std::vector<std::size_t> &)
                 {
                     redacted = redactedCount;
                     finished = true;
                 });
    ASSERT_TRUE(waitUntil([&] { return finished; })) << "一批没有收尾";
    ASSERT_EQ(redacted, 1) << "命中手机号的图应当打码成功";
    EXPECT_TRUE(readBytes(shot) != before);

    // 手机号框在逻辑坐标里四边各留 2 逻辑像素，再折回物理像素就是马赛克实际覆盖的区域
    const auto logicalRect = GyanisScribe::Core::Privacy::logicalRedactionRect(hitBox(), original.size(), logicalSize);
    ASSERT_TRUE(logicalRect.has_value());
    EXPECT_GE(logicalRect->height() * 2, 24) << "2 倍屏上一块马赛克至少占 24 物理像素高";
    const QRect physicalRect{logicalRect->x() * 2, logicalRect->y() * 2, logicalRect->width() * 2, logicalRect->height() * 2};
    EXPECT_EQ(physicalRect.top(), 6) << "2 逻辑像素的留边在 2 倍屏上是 4 物理像素，10 物理框顶到 6";

    const QImage result{QString::fromStdWString(shot.wstring())};
    ASSERT_EQ(result.size(), original.size());

    // 留边内应当真的被马赛克盖住：框顶 6、7 两行在旧实现里会露出来
    int covered = 0;
    for (int y = physicalRect.top(); y <= physicalRect.bottom(); ++y)
    {
        for (int x = physicalRect.left(); x <= physicalRect.right(); ++x)
        {
            if (result.pixelColor(x, y) != original.pixelColor(x, y))
            {
                ++covered;
            }
        }
    }
    EXPECT_GT(covered, 0) << "折算后的打码范围里没有像素被改掉";
    EXPECT_NE(result.pixelColor(physicalRect.center().x(), physicalRect.top()), original.pixelColor(physicalRect.center().x(), physicalRect.top()))
            << "2 倍屏上框顶的留边像素应当被马赛克覆盖";

    // 网格钉在整框物理左上角、块宽按逻辑 12 换算成物理 24：28 物理像素高的区域是
    // 一整排 24 行的块加 4 行的裁短尾块，块内每行都是该块可见源像素的面积均值。
    // 取中央一整列（离左右圆角 5 像素以上，只受行块均值影响）：若误按 12 物理像素切块，第 13 行起就会换色。
    constexpr int kPhysicalBlock = 24;
    ASSERT_EQ(physicalRect.height(), kPhysicalBlock + 4) << "靶子区域应当是一整块加 4 像素尾块";
    const int    centerX = physicalRect.center().x();
    const int    cellLeft  = physicalRect.left() + ((centerX - physicalRect.left()) / kPhysicalBlock) * kPhysicalBlock;
    const int    cellRight = qMin(cellLeft + kPhysicalBlock - 1, physicalRect.right());
    const auto   blockMean = [&original](const QRect &block)
    {
        quint64 sum[3] = {0, 0, 0};
        for (int y = block.top(); y <= block.bottom(); ++y)
        {
            for (int x = block.left(); x <= block.right(); ++x)
            {
                const QColor pixel = original.pixelColor(x, y);
                sum[0] += static_cast<quint64>(pixel.red());
                sum[1] += static_cast<quint64>(pixel.green());
                sum[2] += static_cast<quint64>(pixel.blue());
            }
        }
        const quint64 count = static_cast<quint64>(block.width()) * static_cast<quint64>(block.height());
        const auto    mean  = [count](const quint64 total) { return static_cast<int>((total + count / 2) / count); };
        return QColor(mean(sum[0]), mean(sum[1]), mean(sum[2]));
    };
    const QRect fullBlock{cellLeft, physicalRect.top(), cellRight - cellLeft + 1, kPhysicalBlock};
    const QRect tailBlock{cellLeft, physicalRect.top() + kPhysicalBlock, cellRight - cellLeft + 1, physicalRect.height() - kPhysicalBlock};
    ASSERT_EQ(fullBlock.width(), kPhysicalBlock) << "中央列应落在一整块 24 像素宽的格子里";
    ASSERT_EQ(tailBlock.width(), kPhysicalBlock);
    const QColor fullColor = blockMean(fullBlock);
    const QColor tailColor = blockMean(tailBlock);
    for (int y = fullBlock.top(); y <= fullBlock.bottom(); ++y)
    {
        ASSERT_EQ(result.pixelColor(centerX, y), fullColor) << "整块内部颜色应当一致且等于该块源像素均值，y=" << y;
    }
    for (int y = tailBlock.top(); y <= tailBlock.bottom(); ++y)
    {
        ASSERT_EQ(result.pixelColor(centerX, y), tailColor) << "裁短尾块内部颜色应当一致且等于该块源像素均值，y=" << y;
    }
    EXPECT_NE(fullColor, tailColor) << "块边界应落在第 24 个物理像素之后（逻辑 12 × 2 倍屏）";
}

#if defined(GYANISSCRIBE_HAS_ZXING)
/// 2 倍屏上一维条码的扫描线框按逻辑像素撑到至少 32 逻辑高，落到物理像素至少 64 高
TEST_F(StepsAutoRedactorFixture, HighDpiBarcodeScanlineUsesLogicalSize)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());

    const auto root = std::filesystem::path{directory.path().toStdWString()};
    const auto shot = root / "step-barcode-hidpi.png";
    const QSize logicalSize{1000, 600};
    QImage    canvas{QSize{2000, 1200}, QImage::Format_ARGB32_Premultiplied};
    canvas.fill(Qt::white);
    const QImage code = renderCode128("GYANIS-2026-1217", 1);
    ASSERT_FALSE(code.isNull());
    {
        QPainter painter(&canvas);
        painter.drawImage(QPoint{900, 600}, code);
    }
    ASSERT_TRUE(canvas.save(QString::fromStdWString(shot.wstring()), "PNG"));

    const QImage original{QString::fromStdWString(shot.wstring())};
    ASSERT_FALSE(original.isNull());
    const auto readings = GyanisScribe::Plugins::readBarcodes(original);
    ASSERT_TRUE(readings.has_value()) << "自造的 Code128 没认出来";
    const auto oneDimensional = std::ranges::find_if(*readings, [](const GyanisScribe::Plugins::BarcodeReading &reading) { return !reading.matrix; });
    ASSERT_NE(oneDimensional, readings->end()) << "没有认出一维码";
    const QRect expanded = GyanisScribe::Core::Privacy::expandBarcodeScanline(oneDimensional->box, original.size(), logicalSize);
    EXPECT_GE(expanded.height(), 64) << "2 倍屏上扫描线框扩到物理高度应至少 64";
    const auto logicalRect = GyanisScribe::Core::Privacy::logicalRedactionRect(expanded, original.size(), logicalSize);
    ASSERT_TRUE(logicalRect.has_value());
    EXPECT_GE(logicalRect->height(), 32) << "展开后的框换算成逻辑高度应至少 32";

    auto              engine = std::make_unique<PhoneEngine>();
    StepsAutoRedactor redactor{*m_settings, std::move(engine)};
    int               redacted = -1;
    bool              finished = false;
    redactor.run({StepsAutoRedactor::StepImage{shot, 2.0}},
                 [&](const int, const int redactedCount, const int, const std::vector<std::size_t> &)
                 {
                     redacted = redactedCount;
                     finished = true;
                 });
    ASSERT_TRUE(waitUntil([&] { return finished; })) << "一批没有收尾";
    ASSERT_EQ(redacted, 1);

    // 与直接用同一逻辑尺寸调用核心打码的产物逐像素比对：码框展开与马赛克块都必须按这个折算。
    // 期望框按同一批识别结果逐个算出来（含可能出现的额外码），坏掉任何一条框都会在逐像素比对里露馅
    std::vector<QRect> expectedBoxes;
    expectedBoxes.reserve(readings->size() + 1);
    for (const auto &reading: *readings)
    {
        const QRect box = reading.matrix ? reading.box.normalized().intersected(original.rect())
                                         : GyanisScribe::Core::Privacy::expandBarcodeScanline(reading.box, original.size(), logicalSize);
        if (!box.isEmpty())
        {
            expectedBoxes.push_back(box);
        }
    }
    expectedBoxes.push_back(hitBox());
    const auto expected = GyanisScribe::Core::Privacy::redactImage(original, expectedBoxes, GyanisScribe::Core::ToolKind::Mosaic, logicalSize,
                                                                  GyanisScribe::Core::kMosaicBlockSizes[GyanisScribe::Core::kDefaultMosaicBlockStep]);
    ASSERT_TRUE(expected.has_value()) << expected.error().message;
    const QImage result{QString::fromStdWString(shot.wstring())};
    ASSERT_FALSE(result.isNull());
    EXPECT_EQ(result.convertToFormat(QImage::Format_RGB32), expected->image.convertToFormat(QImage::Format_RGB32))
            << "自动打码的产物与按逻辑尺寸打码的结果不一致";

    // 旧实现把物理尺寸当逻辑尺寸：同一识别框只撑到 57 物理像素，到不了 64 的下限
    const QRect unscaled = GyanisScribe::Core::Privacy::expandBarcodeScanline(oneDimensional->box, original.size(), original.size());
    EXPECT_LT(unscaled.height(), 64) << "用例没区分出旧实现的物理高度折算";
}
#endif

/// 非「缺可选后端」的码识别错误必须让整张记失败并保留原图，不能静默当没有敏感信息
TEST_F(StepsAutoRedactorFixture, BarcodeFailureMarksImageFailedUnlessBackendIsMissing)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto root = std::filesystem::path{directory.path().toStdWString()};
    const auto shot = root / "step-barcode-failure.png";
    ASSERT_TRUE(writeGradientPng(shot, QSize{240, 160}));
    const std::vector<char> original = readBytes(shot);

    for (const auto code: {ErrorCode::InternalError, ErrorCode::PlatformUnsupported})
    {
        auto engine = std::make_unique<PhoneEngine>();
        StepsAutoRedactor redactor{*m_settings, std::move(engine), nullptr,
                                   [code](const QImage &) -> Expected<std::vector<GyanisScribe::Plugins::BarcodeReading>>
                                   { return std::unexpected(Error{code, "识别后端失败"}); }};
        int  scanned = -1, redacted = -1, failed = -1;
        bool finished = false;
        redactor.run({StepsAutoRedactor::StepImage{shot, 1.0}}, [&](const int s, const int r, const int f, const std::vector<std::size_t> &)
        {
            scanned = s; redacted = r; failed = f; finished = true;
        });
        ASSERT_TRUE(waitUntil([&] { return finished; }));
        EXPECT_EQ(scanned, 1);
        EXPECT_EQ(redacted, 0);
        EXPECT_EQ(failed, 1);
        EXPECT_EQ(readBytes(shot), original) << "失败的图片不应被覆写";
    }

    {
        auto engine = std::make_unique<PhoneEngine>();
        StepsAutoRedactor redactor{*m_settings, std::move(engine), nullptr,
                                   [](const QImage &) -> Expected<std::vector<GyanisScribe::Plugins::BarcodeReading>>
                                   { return std::unexpected(Error{ErrorCode::DependencyMissing, "没带可选码识别后端"}); }};
        int  redacted = -1, failed = -1;
        bool finished = false;
        redactor.run({StepsAutoRedactor::StepImage{shot, 1.0}}, [&](const int, const int r, const int f, const std::vector<std::size_t> &)
        {
            redacted = r; failed = f; finished = true;
        });
        ASSERT_TRUE(waitUntil([&] { return finished; }));
        EXPECT_EQ(redacted, 1) << "缺可选码识别后端时仍应完成文本打码";
        EXPECT_EQ(failed, 0);
        EXPECT_TRUE(readBytes(shot) != original);
    }
}
