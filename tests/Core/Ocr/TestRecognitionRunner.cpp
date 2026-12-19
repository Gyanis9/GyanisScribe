// 识别搬运工的用例。一条假后端把 recognize() 停在门闩上等用例放行，四件事因此是可观察的：
// 引擎不在界面线程被调用、它阻塞期间界面循环还能接别的活、忙时后到的请求说了算、析构会等手上的识别跑完。

#include "Base/Types.h"
#include "Core/Ocr/IOcrEngine.h"
#include "Core/Ocr/OcrTypes.h"
#include "Core/Ocr/RecognitionRunner.h"

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QEventLoop>
#include <QImage>
#include <QMetaObject>
#include <QObject>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using GyanisScribe::Base::Error;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Base::Expected;
using GyanisScribe::Core::IOcrEngine;
using GyanisScribe::Core::OcrLine;
using GyanisScribe::Core::OcrResult;
using GyanisScribe::Core::OcrWord;
using GyanisScribe::Core::RecognitionRunner;

namespace
{
    // argv 的缓冲要活过 QApplication 的整个生命期，所以放在文件作用域
    char  applicationArgument[]  = "TestRecognitionRunner";
    char *applicationArguments[] = {applicationArgument, nullptr};

    std::unique_ptr<QApplication> application;

    /// 假后端停在门闩上的最长等待：比用例把界面循环转起来要的时间宽得多，
    /// 又保证「识别其实还堵在界面线程上」那一种实现能在有限时间内把控制权还给测试
    constexpr std::chrono::milliseconds kGatePatience{2000};

    /// 用例等条件成立的最长等待
    constexpr std::chrono::milliseconds kWaitPatience{2000};

    /// 假后端按语言分成败的暗号：不必为一条失败分支再配第二种后端
    const QString kFailingLanguage = QStringLiteral("fail");

    /// 一次 recognize() 调用的现场：谁调的、认的哪门语言、哪张图、门闩是被放开的还是自己等超时
    struct Invocation
    {
        std::thread::id thread;           ///< 调用发生在哪条线程
        QString         language;         ///< 请求的语言标签
        QSize           imageSize;        ///< 送去认的那张图的尺寸
        bool            released = false; ///< true 表示是用例放开的门闩
    };

    /**
     * @brief 会把 recognize() 停在门闩上的假后端
     * @details 观测面全是原子量或加锁快照，测试线程与工作线程各读各的，不靠调度先后。
     */
    class GatedOcrEngine final : public IOcrEngine
    {
    public:
        [[nodiscard]] QString name() const override
        {
            return QStringLiteral("假后端");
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
            return {QStringLiteral("zh-Hans"), QStringLiteral("en"), kFailingLanguage};
        }

        Expected<OcrResult> recognize(const QImage &image, const QString &language) override
        {
            {
                const std::lock_guard guard{m_mutex};
                m_invocations.push_back(Invocation{std::this_thread::get_id(), language, image.size(), false});
            }

            // 门闩：用例放开就走得快，没人放开就等个上限自己收尾——永不返回的用例不是好用例
            const bool released = m_gate.try_acquire_for(kGatePatience);

            {
                const std::lock_guard guard{m_mutex};
                m_invocations.back().released = released;
            }
            m_finished = true;

            if (language == kFailingLanguage)
            {
                return std::unexpected(Error{ErrorCode::InternalError, "假后端说这一门语言它认不了"});
            }

            OcrResult result;
            result.language          = language;
            result.averageConfidence = 0.9;
            OcrLine line;
            line.words       = {OcrWord{language, QRect{0, 0, 8, 8}}};
            line.boundingBox = QRect{0, 0, 8, 8};
            result.lines     = {line};
            return result;
        }

        /// 放开一次门闩，让一次被拦住的识别走完
        void release()
        {
            m_gate.release();
        }

        /// 已经进来的调用次数
        [[nodiscard]] int invocationCount() const
        {
            const std::lock_guard guard{m_mutex};
            return static_cast<int>(m_invocations.size());
        }

        /// 第 index 次调用的现场，越界返回空
        [[nodiscard]] std::optional<Invocation> invocationAt(const int index) const
        {
            const std::lock_guard guard{m_mutex};
            if (index < 0 || static_cast<size_t>(index) >= m_invocations.size())
            {
                return std::nullopt;
            }
            return m_invocations[static_cast<size_t>(index)];
        }

        /// 最近一次 recognize() 有没有返回
        [[nodiscard]] bool isFinished() const
        {
            return m_finished;
        }

    private:
        mutable std::mutex          m_mutex;           ///< 保护 m_invocations
        std::vector<Invocation>     m_invocations;     ///< 按调用顺序记下的现场
        std::counting_semaphore<16> m_gate{0};         ///< 门闩：用例 release 一次就放行一次调用
        std::atomic<bool>           m_finished{false}; ///< 最近一次调用是否已返回
    };

    /// 结果窗那一份「这一轮收到了什么」：两条槽各记一份，用例据此判先后
    /// 会抛异常的假后端：只抛一次，余下的调用正常返回，用来钉住「异常不 terminate、失败后还能继续干活」
    class ThrowingOcrEngine final : public IOcrEngine
    {
    public:
        [[nodiscard]] QString name() const override
        {
            return QStringLiteral("抛异常假后端");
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
            return {QStringLiteral("zh-Hans"), QStringLiteral("throw-std"), QStringLiteral("throw-int")};
        }

        Expected<OcrResult> recognize(const QImage &, const QString &language) override
        {
            m_calls.fetch_add(1);
            // 门闩让用例能在第一条抛异常前塞进 pending，看异常之后攒着的那一条还跑不跑
            const bool released = m_gate.try_acquire_for(kGatePatience);
            m_lastReleased      = released;
            if (language == QStringLiteral("throw-std"))
            {
                throw std::runtime_error{"假后端半路抛了标准异常"};
            }
            if (language == QStringLiteral("throw-int"))
            {
                throw 42;
            }
            OcrResult result;
            result.language          = language;
            result.averageConfidence = 0.9;
            OcrLine line;
            line.words       = {OcrWord{language, QRect{0, 0, 8, 8}}};
            line.boundingBox = QRect{0, 0, 8, 8};
            result.lines     = {line};
            return result;
        }

        [[nodiscard]] int callCount() const
        {
            return m_calls.load();
        }

        void release()
        {
            m_gate.release();
        }

    private:
        std::atomic<int> m_calls{0};
        std::counting_semaphore<16> m_gate{0};
        std::atomic<bool> m_lastReleased{false};
    };

    struct Deliveries
    {
        int             succeededCount = 0;
        int             failedCount    = 0;
        QImage          image;
        QString         language;
        QString         errorText;
        std::thread::id deliveryThread = std::thread::id{};
    };

    /**
     * @brief 有界轮询等条件成立，其间把界面循环转起来
     * @param predicate 要等的条件
     * @return 条件成立返回 true；等到上限仍不成立返回 false
     * @details 条件由被测方决定（调用进来了、结果回来了），不是「睡一个大家都够用的时长」：
     *          实现阻塞时这里等到的就是超时，用例据此判红而不是挂住。
     */
    template<typename Predicate>
    bool waitUntil(const Predicate &predicate)
    {
        const auto deadline = std::chrono::steady_clock::now() + kWaitPatience;
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (predicate())
            {
                return true;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        return predicate();
    }

    /// 一张能按尺寸认出来的图
    QImage makeImage(const int width, const int height)
    {
        QImage image{QSize{width, height}, QImage::Format_ARGB32};
        image.fill(QColor{180, 180, 180});
        return image;
    }

    /// 把 runner 的两条出口接到一份 Deliveries 上
    void collect(RecognitionRunner &runner, Deliveries &deliveries)
    {
        QObject::connect(&runner, &RecognitionRunner::succeeded,
                         [&deliveries](const QImage &image, const QString &language, const OcrResult &result)
                         {
                             ++deliveries.succeededCount;
                             deliveries.image          = image;
                             deliveries.language       = language;
                             deliveries.errorText      = result.isEmpty() ? QStringLiteral("空结果") : result.text();
                             deliveries.deliveryThread = std::this_thread::get_id();
                         });
        QObject::connect(&runner, &RecognitionRunner::failed,
                         [&deliveries](const Error &error)
                         {
                             ++deliveries.failedCount;
                             deliveries.errorText      = QString::fromStdString(error.message);
                             deliveries.deliveryThread = std::this_thread::get_id();
                         });
    }

    class RecognitionRunnerFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            int argumentCount = 1;
            application       = std::make_unique<QApplication>(argumentCount, applicationArguments);
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }
    };

    TEST_F(RecognitionRunnerFixture, EngineRunsOffTheGuiThreadWhileTheGuiLoopStillWorks)
    {
        GatedOcrEngine    engine;
        RecognitionRunner runner{engine};
        Deliveries        deliveries;
        collect(runner, deliveries);

        runner.request(makeImage(40, 20), QStringLiteral("zh-Hans"));

        ASSERT_TRUE(waitUntil([&] { return engine.invocationCount() >= 1; })) << "识别一次都没进来";
        // 调用已经返回、活却还没干完，这才证明 recognize() 不是跑在界面线程上
        EXPECT_FALSE(engine.isFinished()) << "request() 返回时识别已经跑完：它还堵在界面线程上";

        bool guiTickRan = false;
        QMetaObject::invokeMethod(&runner, [&guiTickRan] { guiTickRan = true; }, Qt::QueuedConnection);
        ASSERT_TRUE(waitUntil([&] { return guiTickRan; })) << "识别占用期间界面循环接不到别的活";
        EXPECT_FALSE(engine.isFinished()) << "界面循环转完之前识别就完了：门闩没起作用";

        engine.release();
        ASSERT_TRUE(waitUntil([&] { return deliveries.succeededCount == 1; })) << "放开门闩之后没收到结果";
        EXPECT_EQ(deliveries.deliveryThread, std::this_thread::get_id()) << "结果不在界面线程上送，控制器不能在这儿建窗口";
        EXPECT_EQ(deliveries.language, QStringLiteral("zh-Hans"));
        EXPECT_EQ(deliveries.image.size(), QSize(40, 20));
        EXPECT_EQ(deliveries.failedCount, 0);
    }

    TEST_F(RecognitionRunnerFixture, TheNewestRequestWinsWhileOneIsRunning)
    {
        GatedOcrEngine    engine;
        RecognitionRunner runner{engine};
        Deliveries        deliveries;
        collect(runner, deliveries);

        runner.request(makeImage(40, 20), QStringLiteral("zh-Hans"));
        ASSERT_TRUE(waitUntil([&] { return engine.invocationCount() >= 1; })) << "第一条识别没进来";

        // 忙时的第二条不排队堆叠，只把最新这一条攒着
        runner.request(makeImage(60, 30), QStringLiteral("en"));
        engine.release();

        ASSERT_TRUE(waitUntil([&] { return engine.invocationCount() == 2; })) << "攒着的最新一条没被认出去";
        const auto second = engine.invocationAt(1);
        ASSERT_TRUE(second.has_value());
        EXPECT_EQ(second->language, QStringLiteral("en")) << "第二条认的不是用户最后要的那门语言";
        EXPECT_EQ(second->imageSize, QSize(60, 30)) << "第二条认的不是用户最后要的那张图";

        engine.release();
        ASSERT_TRUE(waitUntil([&] { return deliveries.succeededCount == 2; })) << "第二条的结果没送到";
        EXPECT_EQ(deliveries.language, QStringLiteral("en"));
        EXPECT_EQ(deliveries.image.size(), QSize(60, 30)) << "最后落到界面的是旧那一张：方框会跟新图错位";
    }

    TEST_F(RecognitionRunnerFixture, FailureComesBackOnTheFailedChannel)
    {
        GatedOcrEngine    engine;
        RecognitionRunner runner{engine};
        Deliveries        deliveries;
        collect(runner, deliveries);

        runner.request(makeImage(40, 20), kFailingLanguage);
        ASSERT_TRUE(waitUntil([&] { return engine.invocationCount() >= 1; })) << "识别一次都没进来";
        engine.release();

        ASSERT_TRUE(waitUntil([&] { return deliveries.failedCount == 1; })) << "失败没走 failed 出口";
        EXPECT_EQ(deliveries.succeededCount, 0) << "失败的同时又报成功，界面会拿空结果开窗";
        EXPECT_NE(deliveries.errorText.indexOf(QStringLiteral("认不了")), -1) << deliveries.errorText.toStdString();
        EXPECT_EQ(deliveries.deliveryThread, std::this_thread::get_id());
    }

    /// 带编号出口收到的每一次完成：编号、图尺寸、语言
    struct TaggedDelivery
    {
        GyanisScribe::Core::OcrRequestId requestId = 0; ///< 随信号带回来的请求编号
        QSize                              imageSize;      ///< 结果对应的原图尺寸
        QString                            language;       ///< 请求时那一门语言
    };

    /**
     * @brief 钉住带编号的两条出口把 request() 发出的编号原样带回来
     * @details 协调器只靠这个编号认出「旧代次」：忙时被攒下的旧请求仍会先完成，
     *          它的信号必须带旧编号，后来的新请求带新编号，失败也一样。
     */
    TEST_F(RecognitionRunnerFixture, TaggedSignalsCarryTheIdOfTheRequestTheyFinished)
    {
        GatedOcrEngine    engine;
        RecognitionRunner runner{engine};
        std::vector<TaggedDelivery> succeeded;
        std::vector<GyanisScribe::Core::OcrRequestId> failed;
        QObject::connect(&runner, &RecognitionRunner::succeededForRequest,
                         [&succeeded](const GyanisScribe::Core::OcrRequestId id, const QImage &image, const QString &language, const OcrResult &)
                         { succeeded.push_back(TaggedDelivery{id, image.size(), language}); });
        QObject::connect(&runner, &RecognitionRunner::failedForRequest, [&failed](const GyanisScribe::Core::OcrRequestId id, const Error &) { failed.push_back(id); });

        const auto firstId = runner.request(makeImage(40, 20), QStringLiteral("zh-Hans"));
        ASSERT_TRUE(waitUntil([&] { return engine.invocationCount() >= 1; })) << "第一条识别没进来";
        const auto secondId = runner.request(makeImage(60, 30), QStringLiteral("en"));
        EXPECT_NE(firstId, secondId) << "每一条请求都要有自己的编号";
        engine.release();
        ASSERT_TRUE(waitUntil([&] { return succeeded.size() == 1; })) << "旧那一条认完没有带编号回来";
        EXPECT_EQ(succeeded[0].requestId, firstId) << "先回来的旧结果带成了后一条的编号";
        EXPECT_EQ(succeeded[0].imageSize, QSize(40, 20));
        EXPECT_EQ(succeeded[0].language, QStringLiteral("zh-Hans"));

        ASSERT_TRUE(waitUntil([&] { return engine.invocationCount() == 2; })) << "攒着的最新一条没被认出去";
        engine.release();
        ASSERT_TRUE(waitUntil([&] { return succeeded.size() == 2; })) << "后一条认完没回来";
        EXPECT_EQ(succeeded[1].requestId, secondId);
        EXPECT_EQ(succeeded[1].imageSize, QSize(60, 30));
        EXPECT_EQ(succeeded[1].language, QStringLiteral("en"));

        const auto failingId = runner.request(makeImage(40, 20), kFailingLanguage);
        ASSERT_TRUE(waitUntil([&] { return engine.invocationCount() == 3; })) << "失败那一条没进来";
        engine.release();
        ASSERT_TRUE(waitUntil([&] { return failed.size() == 1; })) << "失败没带编号走 failedForRequest";
        EXPECT_EQ(failed[0], failingId);
        EXPECT_EQ(succeeded.size(), 2u) << "失败不该同时报成功";
    }

    TEST_F(RecognitionRunnerFixture, DestructionWaitsForTheRecognitionInFlight)
    {
        // 引擎比 runner 活得久：析构不等的后果是工作线程在引擎身后继续用它，这里要钉住「等」
        GatedOcrEngine engine;
        auto           runner = std::make_unique<RecognitionRunner>(engine);

        runner->request(makeImage(40, 20), QStringLiteral("zh-Hans"));
        ASSERT_TRUE(waitUntil([&] { return engine.invocationCount() >= 1; })) << "识别一次都没进来";

        runner.reset();
        EXPECT_TRUE(engine.isFinished()) << "析构直接返回了：手上的识别还没跑完，引擎就已经没人管了";
    }

    TEST_F(RecognitionRunnerFixture, StandardExceptionsFromTheEngineComeBackOnTheFailedChannel)
    {
        ThrowingOcrEngine engine;
        RecognitionRunner runner{engine};
        Deliveries        deliveries;
        collect(runner, deliveries);

        runner.request(makeImage(40, 20), QStringLiteral("throw-std"));
        ASSERT_TRUE(waitUntil([&] { return engine.callCount() >= 1; })) << "异常那一条没进来";
        engine.release();
        ASSERT_TRUE(waitUntil([&] { return deliveries.failedCount == 1; })) << "引擎抛出的 std::exception 没走 failed 通道";
        EXPECT_EQ(deliveries.succeededCount, 0);
        EXPECT_NE(deliveries.errorText.indexOf(QStringLiteral("标准异常")), -1) << deliveries.errorText.toStdString();
        EXPECT_EQ(deliveries.deliveryThread, std::this_thread::get_id());
    }

    TEST_F(RecognitionRunnerFixture, NonStandardExceptionsDoNotEscapeAndPendingRequestStillRuns)
    {
        ThrowingOcrEngine engine;
        RecognitionRunner runner{engine};
        Deliveries        deliveries;
        collect(runner, deliveries);

        runner.request(makeImage(40, 20), QStringLiteral("throw-int"));
        ASSERT_TRUE(waitUntil([&] { return engine.callCount() >= 1; })) << "异常那一条没进来";
        runner.request(makeImage(32, 16), QStringLiteral("zh-Hans"));
        engine.release();
        ASSERT_TRUE(waitUntil([&] { return deliveries.failedCount == 1; })) << "非 std 异常没走 failed 通道";
        EXPECT_EQ(deliveries.succeededCount, 0);
        EXPECT_FALSE(deliveries.errorText.isEmpty());

        ASSERT_TRUE(waitUntil([&] { return engine.callCount() >= 2; })) << "异常之后攒着的那条没被认出去";
        engine.release();
        ASSERT_TRUE(waitUntil([&] { return deliveries.succeededCount == 1; })) << "异常之后的下一条请求没有完成";
        EXPECT_EQ(deliveries.language, QStringLiteral("zh-Hans"));
        EXPECT_EQ(deliveries.failedCount, 1);
    }

} // namespace
