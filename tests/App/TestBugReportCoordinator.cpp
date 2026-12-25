// 报告协调器的直测：环境信息只认截图来源、同一时刻只开一扇；
// 扫描结果按 cacheKey 对号入座，旧窗迟到的结果不落新窗，忙时只排最新一张；
// 码识别后端缺席不拖住文字打码，引擎不可用与底图对不上都落到不可用状态，
// 空底图与空成品两条拒绝面各自拦住，析构还要等在飞的识别收场；
// 扫描吃的是检查底图，码框并入命中清单（矩阵与一维扩张）；
// 拒收的窗不认旧图迟到的结果、同一帧重开不扫两遍，迟到的失败不翻转它。
// 码识别走后台线程：与文字识别接力而不占界面线程，旧窗迟到的码结果不落新窗，析构等它收工。

#include "App/BugReportCoordinator.h"

#include "Base/Logger.h"
#include "Base/Text.h"
#include "Core/BugReport/BugReport.h"
#include "Core/Ocr/IOcrEngine.h"
#include "Core/Ocr/OcrTypes.h"
#include "Core/Privacy/RedactionGeometry.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/BugReport/BugReportDialog.h"
#include "Plugins/Barcode/BarcodeDecoder.h"

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QImage>
#include <QRect>
#include <QScreen>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTime>
#include <QTimeZone>
#include <QWidget>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

using GyanisScribe::App::BugReportCoordinator;
using GyanisScribe::Base::Error;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Base::Expected;
using GyanisScribe::Core::IOcrEngine;
using GyanisScribe::Core::OcrLine;
using GyanisScribe::Core::OcrResult;
using GyanisScribe::Core::OcrWord;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Core::BugReport::BugReportCaptureContext;
using GyanisScribe::Core::BugReport::RedactionState;
using GyanisScribe::Gui::BugReportDialog;
using GyanisScribe::Plugins::BarcodeReading;

namespace
{
    /// 界面线程上等一次扫描落地的最长时限：到点判红，而不是让用例挂住
    constexpr qint64 kWaitPatienceMs = 5'000;

    /// 单飞用例里等假引擎进入识别体的时限
    constexpr std::chrono::seconds kEnterPatience{5};

    std::unique_ptr<QApplication> application;

    /**
     * @brief 造一张纯色图
     * @param size 图像尺寸
     * @param color 填充色
     * @return ARGB32 预乘格式的图
     */
    QImage makeImage(const QSize &size, const QColor &color)
    {
        QImage image{size, QImage::Format_ARGB32_Premultiplied};
        image.fill(color);
        return image;
    }

    /**
     * @brief 造一张有纹理的图：纯色图上马赛克前后逐像素相同，判不出打码有没有落
     * @param size 图像尺寸
     * @return ARGB32 预乘格式的图
     */
    QImage makePatternImage(const QSize &size)
    {
        QImage image{size, QImage::Format_ARGB32_Premultiplied};
        for (int y = 0; y < size.height(); ++y)
        {
            auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
            for (int x = 0; x < size.width(); ++x)
            {
                line[x] = qRgba((x * 7 + y * 3) % 256, (x * 11) % 256, (y * 13) % 256, 255);
            }
        }
        return image;
    }

    /**
     * @brief 造一份能命中手机号的结果
     * @return 一行一个手机号词、词框落在图内的结果
     */
    OcrResult makePhoneResult()
    {
        OcrResult result;
        result.language = QStringLiteral("zh-Hans");
        result.lines    = {OcrLine{{OcrWord{QStringLiteral("13800138000"), QRect{40, 30, 80, 20}}}, QRect{40, 30, 80, 20}}};
        return result;
    }

    /**
     * @brief 造一份截图来源信息
     * @return 屏幕名、时刻、尺寸与前台窗口都齐的上下文字
     */
    BugReportCaptureContext makeContext()
    {
        BugReportCaptureContext context;
        context.logicalSize      = QSize{200, 100};
        context.devicePixelRatio = 1.0;
        context.screenName       = QStringLiteral("DISPLAY9");
        context.capturedAt       = QDateTime{QDate{2026, 11, 12}, QTime{15, 30, 12}, QTimeZone::fromSecondsAheadOfUtc(8 * 3600)};
        context.windowTitle      = QStringLiteral("记事本");
        context.processName      = QStringLiteral("notepad.exe");
        return context;
    }

    /// 一个码都没认出来的码识别函数
    std::function<Expected<std::vector<BarcodeReading>>(const QImage &)> emptyBarcodeReader()
    {
        return [](const QImage &) { return Expected<std::vector<BarcodeReading>>{std::vector<BarcodeReading>{}}; };
    }

    /**
     * @brief 有界等待：条件成立才返回，超时返回最后一次判定
     * @param predicate 要等的条件
     * @param patienceMs 最长等待毫秒数
     * @return 最后一次判定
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
     * @brief 可注入的识别后端替身
     * @details 成功/失败由构造时给的结果决定；可用性可关；闸门打开后 recognize() 会停在内部直到 release()，
     *          让单飞用例把第二次请求压在识别途中。所有字段由同一把锁保护，测试线程与工作线程各读一侧。
     */
    class FakeOcrEngine final : public IOcrEngine
    {
    public:
        /**
         * @brief 构造
         * @param outcome 每次 recognize() 的返回值
         */
        explicit FakeOcrEngine(Expected<OcrResult> outcome) : m_outcome(std::move(outcome))
        {
        }

        /**
         * @brief 后端显示名
         * @return 固定为测试替身
         */
        [[nodiscard]] QString name() const override
        {
            return QStringLiteral("测试替身");
        }

        /**
         * @brief 本后端此刻能不能用
         * @return m_available 的读数
         */
        [[nodiscard]] bool isAvailable() const override
        {
            std::scoped_lock lock(m_mutex);
            return m_available;
        }

        /**
         * @brief 不可用的原因
         * @return 可用时为空串，否则为 m_unavailableReason
         */
        [[nodiscard]] QString unavailableReason() const override
        {
            std::scoped_lock lock(m_mutex);
            return m_available ? QString{} : m_unavailableReason;
        }

        /**
         * @brief 可选语言标签
         * @return 与真实词表同形的两项
         */
        [[nodiscard]] QStringList supportedLanguages() const override
        {
            return {QStringLiteral("zh-Hans"), QStringLiteral("en")};
        }

        /**
         * @brief 记下这次调用并返回进入时那一份结果
         * @param image 收到的图，记下来给「扫的是哪一张」的用例断言
         * @param language 记下来给用例断言
         * @return 进入识别体时 m_outcome 的读数
         * @details 结果与慢完成档在进入时取走：用例会在第一张还压在闸门里时换掉下一次的返回值。
         *          睡眠放在锁外——睡着的时候用例还要读调用次数与收到的图。
         */
        [[nodiscard]] Expected<OcrResult> recognize(const QImage &image, const QString &language) override
        {
            Expected<OcrResult>               outcome;
            std::chrono::milliseconds         delay{0};
            std::shared_ptr<std::atomic<int>> finished;
            {
                std::unique_lock lock(m_mutex);
                ++m_recognizeCalls;
                m_lastLanguage = language;
                m_lastImage    = image;
                m_entered      = true;
                outcome        = m_outcome;
                delay          = m_completionDelay;
                finished       = m_finishedCounter;
                m_condition.notify_all();

                // 闸门打开时停在识别体内；每次放行只解一张，下一张仍会停住等用例再放
                if (m_gated)
                {
                    m_condition.wait(lock, [this] { return m_released; });
                    m_released = false;
                }
            }
            if (delay.count() > 0)
            {
                std::this_thread::sleep_for(delay);
            }
            if (finished != nullptr)
            {
                finished->fetch_add(1, std::memory_order_relaxed);
            }
            return outcome;
        }

        /// 换掉之后每次识别的返回值；已在识别体内的那一次不受影响
        void setOutcome(Expected<OcrResult> outcome)
        {
            std::scoped_lock lock(m_mutex);
            m_outcome = std::move(outcome);
        }

        /// 关掉可用性并给出原因；只在请求之前调用
        void setUnavailable(QString reason)
        {
            std::scoped_lock lock(m_mutex);
            m_available         = false;
            m_unavailableReason = std::move(reason);
        }

        /// 让识别睡一会儿再返回，并在返回前给用例的计数器加一：析构等待用例靠它判先后
        void setSlowCompletion(std::chrono::milliseconds delay, std::shared_ptr<std::atomic<int>> finishedCounter)
        {
            std::scoped_lock lock(m_mutex);
            m_completionDelay = delay;
            m_finishedCounter = std::move(finishedCounter);
        }

        /// 打开闸门：recognize() 会停住直到 release()
        void setGated()
        {
            std::scoped_lock lock(m_mutex);
            m_gated = true;
        }

        /// 放行停在 recognize() 里的这一次；下一次仍会停住
        void release()
        {
            {
                std::scoped_lock lock(m_mutex);
                m_released = true;
            }
            m_condition.notify_all();
        }

        /// 彻底打开闸门：之后进来的识别不再停住
        void openGate()
        {
            {
                std::scoped_lock lock(m_mutex);
                m_gated    = false;
                m_released = true;
            }
            m_condition.notify_all();
        }

        /// 等假引擎真的进入识别体，返回是否在时限内进入
        [[nodiscard]] bool waitUntilEntered(std::chrono::milliseconds timeout)
        {
            std::unique_lock lock(m_mutex);
            return m_condition.wait_for(lock, timeout, [this] { return m_entered; });
        }

        /// 已进入识别体的次数
        [[nodiscard]] int recognizeCalls() const
        {
            std::scoped_lock lock(m_mutex);
            return m_recognizeCalls;
        }

        /// 最近一次收到的语言标签
        [[nodiscard]] QString lastLanguage() const
        {
            std::scoped_lock lock(m_mutex);
            return m_lastLanguage;
        }

        /// 最近一次收到的图
        [[nodiscard]] QImage lastImage() const
        {
            std::scoped_lock lock(m_mutex);
            return m_lastImage;
        }

    private:
        Expected<OcrResult>               m_outcome;                ///< 下一次识别的返回值，进入识别体时取走
        bool                              m_available = true;       ///< 可用性
        QString                           m_unavailableReason;      ///< 不可用原因
        bool                              m_gated          = false; ///< 是否在 recognize() 里等 release()
        bool                              m_released       = false; ///< 闸门是否已放行
        bool                              m_entered        = false; ///< 是否已进入过识别体
        int                               m_recognizeCalls = 0;     ///< 进入识别体的次数
        QString                           m_lastLanguage;           ///< 最近一次的语言标签
        QImage                            m_lastImage;              ///< 最近一次收到的图
        std::chrono::milliseconds         m_completionDelay{0};     ///< 慢完成档的睡眠时长
        std::shared_ptr<std::atomic<int>> m_finishedCounter;        ///< 慢完成档返回前递增的计数器
        mutable std::mutex                m_mutex;                  ///< 保护上面全部字段
        std::condition_variable           m_condition;              ///< 进入与放行的通知
    };

    /**
     * @brief 用例提前返回时也放行闸门
     * @details 协调器析构会等工作线程认完；若 ASSERT 失败直接返回而闸门还关着，
     *          析构就会挂住。守卫声明在协调器之后，先于它析构，保证退出路径都会放行。
     */
    class GateReleaseGuard final
    {
    public:
        /**
         * @brief 绑一个假引擎
         * @param engine 要放行的引擎
         */
        explicit GateReleaseGuard(FakeOcrEngine &engine) : m_engine(engine)
        {
        }

        /// 析构即彻底打开闸门：用例中途 ASSERT 失败时也不会把工作线程留在里面
        ~GateReleaseGuard()
        {
            m_engine.openGate();
        }

        GateReleaseGuard(const GateReleaseGuard &)            = delete;
        GateReleaseGuard &operator=(const GateReleaseGuard &) = delete;

    private:
        FakeOcrEngine &m_engine; ///< 要放行的引擎，不拥有
    };

    /**
     * @brief 可注入的码识别替身
     * @details 每次调用在入口取走队列里的下一条结果（队列空则给一个码都没认出的成功结果），
     *          记下调用次数、调用线程与收到的图；按次放行的闸门让用例单独卡住某一次调用，
     *          把「旧窗那一次先回来、新窗那一次还在跑」这个次序钉死。字段由同一把锁保护，
     *          测试线程与工作线程各读一侧。
     */
    class FakeBarcodeReader final
    {
    public:
        /// 一次码识别的返回值类型
        using Outcome = Expected<std::vector<BarcodeReading>>;

        /**
         * @brief 摆好下一次（或接下来几次）调用要返回的结果
         * @param outcome 这一次调用的返回值，先进先出
         */
        void enqueueOutcome(Outcome outcome)
        {
            std::scoped_lock lock(m_mutex);
            m_outcomes.push_back(std::move(outcome));
        }

        /// 打开闸门：之后的每次调用都停在入口，直到该次调用被 release()
        void setGated()
        {
            std::scoped_lock lock(m_mutex);
            m_gated = true;
        }

        /// 让识别睡一会儿再返回，并在返回前给用例的计数器加一：析构等待用例靠它判先后
        void setSlowCompletion(std::chrono::milliseconds delay, std::shared_ptr<std::atomic<int>> finishedCounter)
        {
            std::scoped_lock lock(m_mutex);
            m_completionDelay = delay;
            m_finishedCounter = std::move(finishedCounter);
        }

        /**
         * @brief 线程池那边真正跑的码识别体
         * @param image 收到的检测图，记下来给用例断言
         * @return 入口取走的结果
         * @details 先置调用次数并通知再进闸门：测试线程要能等到「这一次已经压在闸门里」。
         *          睡眠放在锁外——睡着的时候用例还要读调用次数与收到的图。
         */
        [[nodiscard]] Outcome read(const QImage &image)
        {
            Outcome                           outcome{std::vector<BarcodeReading>{}};
            std::chrono::milliseconds         delay{0};
            std::shared_ptr<std::atomic<int>> finished;
            {
                std::unique_lock lock(m_mutex);
                ++m_calls;
                if (m_calls == 1)
                {
                    m_firstCallThread = std::this_thread::get_id();
                }
                m_lastImage = image;
                if (!m_outcomes.empty())
                {
                    outcome = std::move(m_outcomes.front());
                    m_outcomes.pop_front();
                }
                delay    = m_completionDelay;
                finished = m_finishedCounter;
                m_condition.notify_all();

                // 闸门按次放行：放了一次之后下一次仍会停住，用例可以把两次调用的先后分开摆
                if (m_gated && m_released.count(m_calls) == 0)
                {
                    const int waitingCall = m_calls;
                    m_condition.wait(lock, [this, waitingCall] { return !m_gated || m_released.count(waitingCall) != 0; });
                }
            }
            if (delay.count() > 0)
            {
                std::this_thread::sleep_for(delay);
            }
            if (finished != nullptr)
            {
                finished->fetch_add(1, std::memory_order_relaxed);
            }
            return outcome;
        }

        /// 放行闸门里的第 callId 次调用（从 1 起数）；其他还压在闸门里的调用不受影响
        void release(int callId)
        {
            {
                std::scoped_lock lock(m_mutex);
                m_released.insert(callId);
            }
            m_condition.notify_all();
        }

        /// 彻底打开闸门并放行所有压在里面的调用
        void openGate()
        {
            {
                std::scoped_lock lock(m_mutex);
                m_gated = false;
            }
            m_condition.notify_all();
        }

        /// 已进入识别体的次数
        [[nodiscard]] int calls() const
        {
            std::scoped_lock lock(m_mutex);
            return m_calls;
        }

        /// 第一次调用所在的线程
        [[nodiscard]] std::thread::id firstCallThread() const
        {
            std::scoped_lock lock(m_mutex);
            return m_firstCallThread;
        }

        /// 最近一次收到的图
        [[nodiscard]] QImage lastImage() const
        {
            std::scoped_lock lock(m_mutex);
            return m_lastImage;
        }

    private:
        std::deque<Outcome>               m_outcomes;              ///< 还没被取走的结果，先进先出
        bool                              m_gated = false;         ///< 是否逐次停在入口等 release()
        std::set<int>                     m_released;              ///< 已被放行的调用序号（从 1 起）
        int                               m_calls = 0;             ///< 进入识别体的累计次数
        std::thread::id                   m_firstCallThread;       ///< 第一次调用所在线程
        QImage                            m_lastImage;             ///< 最近一次收到的检测图
        std::chrono::milliseconds         m_completionDelay{0};    ///< 慢完成档的睡眠时长
        std::shared_ptr<std::atomic<int>> m_finishedCounter;       ///< 慢完成档返回前递增的计数器
        mutable std::mutex                m_mutex;                 ///< 保护上面全部字段
        std::condition_variable           m_condition;             ///< 进入与逐次放行的通知
    };

    /**
     * @brief 用例提前返回时也放行码识别闸门
     * @details 与 GateReleaseGuard 同一条理由：协调器析构会等工作线程回来，
     *          守卫声明在协调器之后，先于它析构，保证退出路径都会放行。
     */
    class BarcodeGateReleaseGuard final
    {
    public:
        /**
         * @brief 绑一个假码识别器
         * @param reader 要放行的替身
         */
        explicit BarcodeGateReleaseGuard(FakeBarcodeReader &reader) : m_reader(reader)
        {
        }

        /// 析构即彻底打开闸门
        ~BarcodeGateReleaseGuard()
        {
            m_reader.openGate();
        }

        BarcodeGateReleaseGuard(const BarcodeGateReleaseGuard &)            = delete;
        BarcodeGateReleaseGuard &operator=(const BarcodeGateReleaseGuard &) = delete;

    private:
        FakeBarcodeReader &m_reader; ///< 要放行的替身，不拥有
    };

    class BugReportCoordinatorFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestAppBugReport";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);

            // 日志只留错误级并落到临时目录：码识别失败那条用例会写一条 warning，控制台上不该被它冲散
            const auto logDirectory = std::filesystem::temp_directory_path() / "GyanisScribe-BugReportCoordinator-logs";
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
            m_iniFile           = std::filesystem::temp_directory_path() / std::format("GyanisScribe-BugReportCoordinator-{}.ini", caseName);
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
} // namespace

TEST_F(BugReportCoordinatorFixture, OpensOneDialogAndUsesTheCaptureContext)
{
    auto                 engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{makePhoneResult()});
    auto                *fake   = engine.get();
    BugReportCoordinator coordinator{*m_settings, std::move(engine), emptyBarcodeReader()};

    QWidget    parent;
    const auto context = makeContext();
    coordinator.openReport(makeImage(QSize{200, 100}, QColor{30, 60, 90}), makeImage(QSize{200, 100}, QColor{30, 60, 90}), context, &parent);

    auto *dialog = coordinator.dialogForTesting();
    ASSERT_NE(dialog, nullptr);
    EXPECT_TRUE(dialog->isVisible());
    EXPECT_EQ(dialog->windowModality(), Qt::WindowModal);
    EXPECT_EQ(dialog->environmentForTesting().screenName, context.screenName);
    EXPECT_EQ(dialog->environmentForTesting().capturedAt, context.capturedAt);
    EXPECT_EQ(dialog->environmentForTesting().logicalSize, context.logicalSize);
    EXPECT_EQ(dialog->environmentForTesting().physicalSize, (QSize{200, 100}));
    EXPECT_EQ(dialog->environmentForTesting().windowTitle, context.windowTitle);
    EXPECT_EQ(dialog->environmentForTesting().processName, context.processName);
    EXPECT_TRUE(waitUntil([dialog] { return dialog->redactionForTesting().state == RedactionState::Masked; })) << "扫描结果没有落到对话框";
    EXPECT_GT(fake->recognizeCalls(), 0);
    EXPECT_FALSE(coordinator.isScanningForTesting());
    EXPECT_TRUE(dialog->reportText().contains(QStringLiteral("DISPLAY9")));
    EXPECT_TRUE(dialog->reportText().contains(QStringLiteral("记事本")));

    coordinator.openReport(makeImage(QSize{200, 100}, QColor{1, 2, 3}), makeImage(QSize{200, 100}, QColor{1, 2, 3}), context, &parent);
    EXPECT_EQ(coordinator.dialogForTesting(), dialog) << "第二次打开叠了一扇新窗";
    EXPECT_EQ(parent.findChildren<BugReportDialog *>().size(), 1);
    EXPECT_EQ(fake->recognizeCalls(), 1) << "已有报告窗时再打开只该抬窗，不该重新扫一遍";
}

TEST_F(BugReportCoordinatorFixture, UnavailableEngineLandsInUnavailableState)
{
    auto engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{OcrResult{}});
    engine->setUnavailable(QStringLiteral("没有后端"));
    BugReportCoordinator coordinator{*m_settings, std::move(engine), emptyBarcodeReader()};
    QWidget              parent;
    coordinator.openReport(makeImage(QSize{100, 50}, QColor{10, 20, 30}), makeImage(QSize{100, 50}, QColor{10, 20, 30}), makeContext(), &parent);
    auto *dialog = coordinator.dialogForTesting();
    ASSERT_NE(dialog, nullptr);
    EXPECT_EQ(dialog->redactionForTesting().state, RedactionState::Unavailable);
    EXPECT_TRUE(dialog->reportText().contains(QStringLiteral("没有后端")));
}

TEST_F(BugReportCoordinatorFixture, ClosingDuringAScanIgnoresTheLateResultAndQueuesTheNextDialog)
{
    auto  engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{makePhoneResult()});
    auto *fake   = engine.get();
    fake->setGated();
    BugReportCoordinator coordinator{*m_settings, std::move(engine), emptyBarcodeReader()};
    GateReleaseGuard     releaseGuard{*fake};
    QWidget              parent;

    coordinator.openReport(makeImage(QSize{200, 100}, QColor{20, 40, 60}), makeImage(QSize{200, 100}, QColor{20, 40, 60}), makeContext(), &parent);
    auto *first = coordinator.dialogForTesting();
    ASSERT_NE(first, nullptr);
    ASSERT_TRUE(fake->waitUntilEntered(kEnterPatience));
    EXPECT_TRUE(coordinator.isScanningForTesting());
    first->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(coordinator.dialogForTesting(), nullptr) << "关掉的报告窗还挂在协调器上";

    coordinator.openReport(makeImage(QSize{200, 100}, QColor{60, 40, 20}), makeImage(QSize{200, 100}, QColor{60, 40, 20}), makeContext(), &parent);
    auto *second = coordinator.dialogForTesting();
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(second->redactionForTesting().state, RedactionState::Pending) << "上一轮没回来时新窗不该假装在扫";

    // 新窗等的是新的一张：换掉之后的返回值，迟到的那份手机号结果就不该再出现
    fake->setOutcome(Expected<OcrResult>{OcrResult{}});
    fake->release();
    ASSERT_TRUE(waitUntil([fake] { return fake->recognizeCalls() >= 2; }, 10'000)) << "放行后没有开始补扫排队的这一张";
    EXPECT_EQ(second->redactionForTesting().state, RedactionState::Pending) << "旧图迟到的结果落进了新窗";

    fake->release();
    EXPECT_TRUE(waitUntil([second] { return second->redactionForTesting().state == RedactionState::NoHits; }, 10'000)) << "第二扇窗没有拿到自己的结果";
    EXPECT_FALSE(coordinator.isScanningForTesting());
    EXPECT_EQ(fake->recognizeCalls(), 2);
    EXPECT_EQ(parent.findChildren<BugReportDialog *>().size(), 1);
}

TEST_F(BugReportCoordinatorFixture, BarcodeFailureStillMasksTextPii)
{
    auto                 engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{makePhoneResult()});
    BugReportCoordinator coordinator{*m_settings, std::move(engine),
                                     [](const QImage &) { return Expected<std::vector<BarcodeReading>>{std::unexpected(Error{ErrorCode::DependencyMissing, "没有码后端"})}; }};
    QWidget              parent;
    coordinator.openReport(makeImage(QSize{200, 100}, QColor{10, 20, 30}), makeImage(QSize{200, 100}, QColor{10, 20, 30}), makeContext(), &parent);
    auto *dialog = coordinator.dialogForTesting();
    ASSERT_NE(dialog, nullptr);
    ASSERT_TRUE(waitUntil([dialog] { return dialog->redactionForTesting().state == RedactionState::Masked; })) << "缺可选码后端拖住了文字打码";
    EXPECT_EQ(dialog->redactionForTesting().maskedCount, 1);
}

TEST_F(BugReportCoordinatorFixture, PlatformUnsupportedBarcodeMakesReportUnavailable)
{
    auto                 engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{makePhoneResult()});
    BugReportCoordinator coordinator{*m_settings, std::move(engine),
                                     [](const QImage &) { return Expected<std::vector<BarcodeReading>>{std::unexpected(Error{ErrorCode::PlatformUnsupported, "平台拒绝读码"})}; }};
    QWidget              parent;
    coordinator.openReport(makeImage(QSize{200, 100}, QColor{10, 20, 30}), makeImage(QSize{200, 100}, QColor{10, 20, 30}), makeContext(), &parent);
    auto *dialog = coordinator.dialogForTesting();
    ASSERT_NE(dialog, nullptr);
    ASSERT_TRUE(waitUntil([dialog] { return dialog->redactionForTesting().state == RedactionState::Unavailable; })) << "真实读码失败被当成没有码放行";
    EXPECT_TRUE(dialog->redactionForTesting().unavailableReason.contains(QStringLiteral("平台拒绝读码"))) << dialog->redactionForTesting().unavailableReason.toStdString();
    EXPECT_TRUE(dialog->reportText().contains(GyanisScribe::Base::uiText("本次不保存截图"))) << "读码失败后仍允许保存未检查的截图";
}

TEST_F(BugReportCoordinatorFixture, ThrowingBarcodeReaderLeavesTheDialogUnavailableWithReason)
{
    auto                 engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{makePhoneResult()});
    BugReportCoordinator coordinator{*m_settings, std::move(engine), [](const QImage &) -> Expected<std::vector<BarcodeReading>> { throw std::runtime_error("boom"); }};
    QWidget              parent;
    coordinator.openReport(makeImage(QSize{200, 100}, QColor{10, 20, 30}), makeImage(QSize{200, 100}, QColor{10, 20, 30}), makeContext(), &parent);
    auto *dialog = coordinator.dialogForTesting();
    ASSERT_NE(dialog, nullptr);
    EXPECT_TRUE(waitUntil([dialog] { return dialog->redactionForTesting().state == RedactionState::Unavailable; })) << "码识别抛出异常后对话框卡在 Pending";
    EXPECT_TRUE(dialog->redactionForTesting().unavailableReason.contains(QStringLiteral("boom"))) << dialog->redactionForTesting().unavailableReason.toStdString();
    EXPECT_TRUE(dialog->reportText().contains(GyanisScribe::Base::uiText("本次不保存截图"))) << "码识别异常后仍允许保存未检查的截图";
}

TEST_F(BugReportCoordinatorFixture, DetectionImageWithoutMatchingSizeSkipsTheScan)
{
    auto                 engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{makePhoneResult()});
    auto                *fake   = engine.get();
    BugReportCoordinator coordinator{*m_settings, std::move(engine), emptyBarcodeReader()};
    QWidget              parent;

    coordinator.openReport(makeImage(QSize{200, 100}, QColor{10, 20, 30}), makeImage(QSize{100, 50}, QColor{10, 20, 30}), makeContext(), &parent);
    auto *dialog = coordinator.dialogForTesting();
    ASSERT_NE(dialog, nullptr);
    EXPECT_EQ(dialog->redactionForTesting().state, RedactionState::Unavailable);
    EXPECT_EQ(fake->recognizeCalls(), 0) << "底图对不上还去认，结果框会整体错位";

    dialog->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    coordinator.openReport(makeImage(QSize{200, 100}, QColor{10, 20, 30}), QImage{}, makeContext(), &parent);
    auto *nullDetectionDialog = coordinator.dialogForTesting();
    ASSERT_NE(nullDetectionDialog, nullptr);
    EXPECT_EQ(nullDetectionDialog->redactionForTesting().state, RedactionState::Unavailable);
    EXPECT_EQ(fake->recognizeCalls(), 0) << "没有检查底图时不该凭空认一遍";
}

TEST_F(BugReportCoordinatorFixture, RejectedDetectionDoesNotArmTheKeyForALateScan)
{
    auto  engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{makePhoneResult()});
    auto *fake   = engine.get();
    fake->setGated();
    BugReportCoordinator coordinator{*m_settings, std::move(engine), emptyBarcodeReader()};
    GateReleaseGuard     releaseGuard{*fake};
    QWidget              parent;

    // 同一份检测图数据：第一次开窗用它当成品和底图，扫描压进闸门里
    const QImage detection = makeImage(QSize{200, 100}, QColor{20, 40, 60});

    coordinator.openReport(detection, detection, makeContext(), &parent);
    auto *first = coordinator.dialogForTesting();
    ASSERT_NE(first, nullptr);
    ASSERT_TRUE(fake->waitUntilEntered(kEnterPatience)) << "第一扇窗没有开始识别";
    first->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    ASSERT_EQ(coordinator.dialogForTesting(), nullptr) << "关掉的报告窗还挂在协调器上";

    // 新成品只有 100x50，底图仍是还在飞的那张 200x100：这扇窗只能自查
    coordinator.openReport(makeImage(QSize{100, 50}, QColor{90, 60, 30}), detection, makeContext(), &parent);
    auto *second = coordinator.dialogForTesting();
    ASSERT_NE(second, nullptr);
    ASSERT_EQ(second->redactionForTesting().state, RedactionState::Unavailable);

    // 旧图的结果若被当成新窗的结果，会把 200x100 的框落到 100x50 的成品上
    fake->release();
    ASSERT_TRUE(waitUntil([&coordinator] { return !coordinator.isScanningForTesting(); }, 10'000)) << "放行后旧扫描没有收尾";
    EXPECT_EQ(second->redactionForTesting().state, RedactionState::Unavailable) << "旧窗迟到的结果落进了拒收的窗";
    EXPECT_EQ(fake->recognizeCalls(), 1) << "尺寸对不上的窗不该再发起识别";
}

TEST_F(BugReportCoordinatorFixture, ReopeningWithTheSameFrameDoesNotQueueASecondScan)
{
    auto  engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{makePhoneResult()});
    auto *fake   = engine.get();
    fake->setGated();
    BugReportCoordinator coordinator{*m_settings, std::move(engine), emptyBarcodeReader()};
    GateReleaseGuard     releaseGuard{*fake};
    QWidget              parent;

    const QImage detection = makeImage(QSize{200, 100}, QColor{20, 40, 60});

    coordinator.openReport(detection, detection, makeContext(), &parent);
    auto *first = coordinator.dialogForTesting();
    ASSERT_NE(first, nullptr);
    ASSERT_TRUE(fake->waitUntilEntered(kEnterPatience)) << "第一扇窗没有开始识别";
    first->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    ASSERT_EQ(coordinator.dialogForTesting(), nullptr) << "关掉的报告窗还挂在协调器上";

    // 重开用的还是同一张底图：它正在扫，结果回来就能落进这扇窗，不该再排一次
    coordinator.openReport(detection, detection, makeContext(), &parent);
    auto *second = coordinator.dialogForTesting();
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(second->redactionForTesting().state, RedactionState::Pending) << "上一轮没回来时新窗不该假装在扫";

    fake->release();
    ASSERT_TRUE(waitUntil([second] { return second->redactionForTesting().state == RedactionState::Masked; }, 10'000)) << "同一张图的结果没有落进重开的窗";

    // 仍在扫说明同一帧又被排了一轮：等它进入识别体，让调用次数把这个错误说出来
    if (coordinator.isScanningForTesting())
    {
        static_cast<void>(waitUntil([fake] { return fake->recognizeCalls() > 1; }, 1'000));
    }
    EXPECT_EQ(fake->recognizeCalls(), 1) << "同一帧被排进了第二次扫描";
    EXPECT_FALSE(coordinator.isScanningForTesting()) << "已经出结果了还在扫，说明同一张图又被排了一轮";
    EXPECT_EQ(second->redactionForTesting().state, RedactionState::Masked) << "重复扫描把已经打好的码翻成了不可用";
}

/**
 * @brief 钉住没有检查底图时给的是「没有底图」，不是「尺寸不一致」
 * @details 两种毛病给的出路不同：一个是没传底图（调用方的问题），一个是尺寸对不上（坐标会错位）。
 */
TEST_F(BugReportCoordinatorFixture, ANullDetectionImageGetsItsOwnReason)
{
    auto                 engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{makePhoneResult()});
    BugReportCoordinator coordinator{*m_settings, std::move(engine), emptyBarcodeReader()};
    QWidget              parent;

    coordinator.openReport(makeImage(QSize{200, 100}, QColor{10, 20, 30}), QImage{}, makeContext(), &parent);
    auto *dialog = coordinator.dialogForTesting();
    ASSERT_NE(dialog, nullptr);
    EXPECT_EQ(dialog->redactionForTesting().state, RedactionState::Unavailable);
    EXPECT_TRUE(dialog->redactionForTesting().unavailableReason.contains(QStringLiteral("没有可用于检查的底图"))) << "没有底图却报成了尺寸不一致";
    EXPECT_FALSE(dialog->reportText().contains(QStringLiteral("尺寸不一致"))) << "两句原因串了";
}

/**
 * @brief 钉住注入构造既没给引擎也没给平台能力时不崩，而是走「后端不可用」
 * @details 这条构造是给用例用的：漏传两者时原先会在 ensureScanner 里解引用空指针。
 */
TEST_F(BugReportCoordinatorFixture, InjectionWithoutEngineOrIntegrationLandsInUnavailable)
{
    BugReportCoordinator coordinator{*m_settings, nullptr, emptyBarcodeReader()};
    QWidget              parent;

    coordinator.openReport(makeImage(QSize{200, 100}, QColor{10, 20, 30}), makeImage(QSize{200, 100}, QColor{10, 20, 30}), makeContext(), &parent);
    auto *dialog = coordinator.dialogForTesting();
    ASSERT_NE(dialog, nullptr);
    EXPECT_EQ(dialog->redactionForTesting().state, RedactionState::Unavailable);
    EXPECT_TRUE(dialog->redactionForTesting().unavailableReason.contains(QStringLiteral("本机没有可用的文字识别后端"))) << "空引擎没走到既有的不可用文案";
    EXPECT_FALSE(coordinator.isScanningForTesting());
}

/**
 * @brief 钉住协调器析构会等在飞识别收场再返回
 * @details 判据是「析构返回时假引擎的返回计数器已经是 1」：这是先后关系，不是秒表。
 *          计数器放在用例自己手里，协调器连同引擎一起析构之后仍然读得到。
 */
TEST_F(BugReportCoordinatorFixture, DestroyingDuringAScanWaitsForTheWorker)
{
    auto finished = std::make_shared<std::atomic<int>>(0);
    auto engine   = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{makePhoneResult()});
    auto *fake    = engine.get();
    fake->setSlowCompletion(std::chrono::milliseconds{200}, finished);
    QWidget parent;

    {
        BugReportCoordinator coordinator{*m_settings, std::move(engine), emptyBarcodeReader()};
        coordinator.openReport(makeImage(QSize{200, 100}, QColor{20, 40, 60}), makeImage(QSize{200, 100}, QColor{20, 40, 60}), makeContext(), &parent);
        ASSERT_NE(coordinator.dialogForTesting(), nullptr);
        ASSERT_TRUE(fake->waitUntilEntered(kEnterPatience)) << "识别没有进入识别体，这一条判不出析构等不等";
    }

    EXPECT_EQ(finished->load(), 1) << "析构没等在飞识别收完就返回了";
}

/**
 * @brief 钉住二维码框并进命中清单
 * @details 码框来自码识别、不来自 OCR：没有一行文字时它仍要成为一条命中项。
 */
TEST_F(BugReportCoordinatorFixture, MatrixBarcodeBoxJoinsTheRedactionList)
{
    auto                 engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{OcrResult{}});
    BugReportCoordinator coordinator{
            *m_settings, std::move(engine),
            [](const QImage &)
            {
                return Expected<std::vector<BarcodeReading>>{std::vector<BarcodeReading>{
                        BarcodeReading{QStringLiteral("https://example.com"), QStringLiteral("QR Code"), true, QRect{150, 60, 40, 40}}}};
            }};
    QWidget parent;
    const QImage frame = makePatternImage(QSize{200, 100});
    coordinator.openReport(frame, frame, makeContext(), &parent);
    auto *dialog = coordinator.dialogForTesting();
    ASSERT_NE(dialog, nullptr);
    ASSERT_TRUE(waitUntil([dialog] { return dialog->redactionForTesting().state == RedactionState::Masked; })) << "二维码命中没有进打码状态";
    EXPECT_EQ(dialog->redactionForTesting().maskedCount, 1);
    EXPECT_NE(dialog->reportImageForTesting().pixel(170, 80), frame.pixel(170, 80)) << "码框落点没有被打码";
}

/**
 * @brief 钉住一维码的扫描线框会向上扩张到码体
 * @details zxing 给一维码的是细扫描线；不扩张就打不到条码本体，用户以为码清了其实还能读出来。
 */
TEST_F(BugReportCoordinatorFixture, OneDimensionalBarcodeExpandsToTheBody)
{
    auto                 engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{OcrResult{}});
    BugReportCoordinator coordinator{
            *m_settings, std::move(engine),
            [](const QImage &)
            {
                return Expected<std::vector<BarcodeReading>>{std::vector<BarcodeReading>{
                        BarcodeReading{QStringLiteral("6901234567892"), QStringLiteral("EAN-13"), false, QRect{60, 48, 80, 2}}}};
            }};
    QWidget parent;
    const QImage frame = makePatternImage(QSize{200, 100});
    coordinator.openReport(frame, frame, makeContext(), &parent);
    auto *dialog = coordinator.dialogForTesting();
    ASSERT_NE(dialog, nullptr);
    ASSERT_TRUE(waitUntil([dialog] { return dialog->redactionForTesting().state == RedactionState::Masked; })) << "一维码命中没有进打码状态";

    const QImage processed = dialog->reportImageForTesting();
    // 扫描线自己带上下各 kRedactionPaddingPixels 的外扩：只看那条带子以上的行，
    // 否则把扩张改成恒等也照样有像素变化
    const int scanlinePaddedTop = 48 - GyanisScribe::Core::Privacy::kRedactionPaddingPixels;
    int       changedAbove      = 0;
    for (int y = 30; y < scanlinePaddedTop; ++y)
    {
        for (int x = 62; x < 138; ++x)
        {
            if (processed.pixel(x, y) != frame.pixel(x, y))
            {
                ++changedAbove;
            }
        }
    }
    EXPECT_GT(changedAbove, 0) << "一维码没有按最小高度向上扩张：扫描线上方的条码本体没被打码";
}

/**
 * @brief 钉住扫描吃的是检查底图，不是报告成品
 * @details 两张图同尺寸不同内容：夹具原先两图同内容，把底图换成成品也照样绿。
 */
TEST_F(BugReportCoordinatorFixture, TheScanRunsOnTheDetectionImageNotTheReportImage)
{
    auto  engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{OcrResult{}});
    auto *fake   = engine.get();
    BugReportCoordinator coordinator{*m_settings, std::move(engine), emptyBarcodeReader()};
    QWidget              parent;

    const QImage reportImage    = makeImage(QSize{200, 100}, QColor{180, 20, 20});
    const QImage detectionImage = makePatternImage(QSize{200, 100});
    coordinator.openReport(reportImage, detectionImage, makeContext(), &parent);
    auto *dialog = coordinator.dialogForTesting();
    ASSERT_NE(dialog, nullptr);
    ASSERT_TRUE(waitUntil([fake] { return fake->recognizeCalls() > 0; })) << "扫描没有发起";
    const auto received = fake->lastImage();
    ASSERT_FALSE(received.isNull()) << "假引擎没记下收到的图";
    EXPECT_EQ(received.pixel(5, 5), detectionImage.pixel(5, 5)) << "扫描吃的不是检查底图";
    EXPECT_NE(received.pixel(5, 5), reportImage.pixel(5, 5)) << "前提：两张图必须不同内容，否则这条判据分不出来";
    EXPECT_TRUE(waitUntil([dialog] { return dialog->redactionForTesting().state == RedactionState::NoHits; })) << "扫描没有收尾";
}

/**
 * @brief 钉住环境信息只认截图来源，不拿当前屏幕与当前时间顶替
 */
TEST_F(BugReportCoordinatorFixture, EnvironmentComesFromTheCaptureContextNotTheCurrentScreen)
{
    auto                 engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{makePhoneResult()});
    BugReportCoordinator coordinator{*m_settings, std::move(engine), emptyBarcodeReader()};
    QWidget              parent;

    const auto *screen = QGuiApplication::primaryScreen();
    ASSERT_NE(screen, nullptr);
    auto context       = makeContext();
    context.screenName = QStringLiteral("DISPLAY-远");
    context.capturedAt = QDateTime{QDate{2020, 3, 4}, QTime{5, 6, 7}, QTimeZone::fromSecondsAheadOfUtc(8 * 3600)};
    ASSERT_NE(context.screenName, screen->name()) << "与当前屏同名就分不出取的是哪一份";

    coordinator.openReport(makeImage(QSize{200, 100}, QColor{30, 60, 90}), makeImage(QSize{200, 100}, QColor{30, 60, 90}), context, &parent);
    auto *dialog = coordinator.dialogForTesting();
    ASSERT_NE(dialog, nullptr);
    EXPECT_EQ(dialog->environmentForTesting().screenName, context.screenName) << "屏幕名被当前屏顶替";
    EXPECT_EQ(dialog->environmentForTesting().capturedAt, context.capturedAt) << "截图时刻被当前时间顶替";
    EXPECT_TRUE(dialog->reportText().contains(QStringLiteral("2020-03-04 05:06:07 UTC+08:00"))) << "报告里的时刻不是截图来源那一刻";
}

/**
 * @brief 钉住没有成品图时不开窗、不置钥匙、不发起识别
 */
TEST_F(BugReportCoordinatorFixture, NullReportImageOpensNothing)
{
    auto  engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{makePhoneResult()});
    auto *fake   = engine.get();
    BugReportCoordinator coordinator{*m_settings, std::move(engine), emptyBarcodeReader()};
    QWidget              parent;

    coordinator.openReport(QImage{}, makeImage(QSize{200, 100}, QColor{10, 20, 30}), makeContext(), &parent);
    EXPECT_EQ(coordinator.dialogForTesting(), nullptr) << "没有成品可写却开了一扇窗";
    EXPECT_FALSE(coordinator.isScanningForTesting());
    EXPECT_EQ(fake->recognizeCalls(), 0);
    EXPECT_TRUE(parent.findChildren<BugReportDialog *>().isEmpty());
}

/**
 * @brief 钉住旧图迟到的检查失败不会把被拒窗的原因换掉
 * @details 与 late-success 那一条同形：窗 B 因尺寸被拒之后自己写了一条原因，
 *          窗 A 那张图随后失败，失败只属于 A，不能覆盖 B。
 */
TEST_F(BugReportCoordinatorFixture, ARejectedWindowKeepsItsOwnReasonWhenAnOldScanFailsLate)
{
    auto  engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{std::unexpected(Error{ErrorCode::PlatformUnsupported, "识别后端在扫描途中断了"})});
    auto *fake   = engine.get();
    fake->setGated();
    BugReportCoordinator coordinator{*m_settings, std::move(engine), emptyBarcodeReader()};
    GateReleaseGuard     releaseGuard{*fake};
    QWidget              parent;

    const QImage detection = makeImage(QSize{200, 100}, QColor{20, 40, 60});
    coordinator.openReport(detection, detection, makeContext(), &parent);
    auto *first = coordinator.dialogForTesting();
    ASSERT_NE(first, nullptr);
    ASSERT_TRUE(fake->waitUntilEntered(kEnterPatience)) << "第一扇窗没有开始识别";
    first->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    ASSERT_EQ(coordinator.dialogForTesting(), nullptr) << "关掉的报告窗还挂在协调器上";

    // 新成品只有 100×50，底图仍是还在飞的那张 200×100：这扇窗只能自查
    coordinator.openReport(makeImage(QSize{100, 50}, QColor{90, 60, 30}), detection, makeContext(), &parent);
    auto *second = coordinator.dialogForTesting();
    ASSERT_NE(second, nullptr);
    ASSERT_EQ(second->redactionForTesting().state, RedactionState::Unavailable);
    const auto ownReason = second->redactionForTesting().unavailableReason;
    ASSERT_TRUE(ownReason.contains(QStringLiteral("尺寸不一致"))) << ownReason.toStdString();

    fake->release();
    ASSERT_TRUE(waitUntil([&coordinator] { return !coordinator.isScanningForTesting(); }, 10'000)) << "放行后旧扫描没有收尾";
    EXPECT_EQ(second->redactionForTesting().state, RedactionState::Unavailable);
    EXPECT_EQ(second->redactionForTesting().unavailableReason, ownReason) << "旧图迟到的失败把被拒窗的原因换掉了";
    EXPECT_EQ(fake->recognizeCalls(), 1) << "尺寸对不上的窗不该再发起识别";
}

/**
 * @brief 钉住码识别在后台线程里跑：文字识别可以先收工，界面线程不被整图扫码占住
 * @details 判据一：码识别调用所在的线程不是用例线程（界面线程）；判据二：
 *          OCR 已给出手机号而码识别还压在闸门里时，窗仍是扫描中，没有被提前当成结果落地；
 *          放行后才出现遮罩。用的是先后关系，不是秒表。
 */
TEST_F(BugReportCoordinatorFixture, BarcodeRunsOffTheGuiThreadWhileOcrCanFinishFirst)
{
    auto  engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{makePhoneResult()});
    auto *ocr    = engine.get();
    FakeBarcodeReader barcode;
    barcode.setGated();
    BugReportCoordinator coordinator{*m_settings, std::move(engine), [&barcode](const QImage &image) { return barcode.read(image); }};
    BarcodeGateReleaseGuard guard{barcode};
    QWidget              parent;

    const QImage reportImage    = makeImage(QSize{200, 100}, QColor{180, 20, 20});
    const QImage detectionImage = makePatternImage(QSize{200, 100});
    coordinator.openReport(reportImage, detectionImage, makeContext(), &parent);
    auto *dialog = coordinator.dialogForTesting();
    ASSERT_NE(dialog, nullptr);
    // 码识别由界面线程上回来的文字结果发起，等它必须一边抽事件一边等：直接阻塞会卡住发起它的那一步
    ASSERT_TRUE(waitUntil([&barcode] { return barcode.calls() >= 1; }, 10'000)) << "码识别没有进入识别体";
    EXPECT_NE(barcode.firstCallThread(), std::this_thread::get_id()) << "码识别跑在了界面线程上";
    EXPECT_TRUE(ocr->recognizeCalls() >= 1) << "前提取样：文字识别得先起跑";
    EXPECT_EQ(dialog->redactionForTesting().state, RedactionState::Pending) << "码识别还没回来就落了结果";
    EXPECT_TRUE(coordinator.isScanningForTesting()) << "码识别在飞时扫描状态却是闲的";
    const auto received = barcode.lastImage();
    EXPECT_EQ(received.pixel(5, 5), detectionImage.pixel(5, 5)) << "码识别吃的不是检查底图";
    EXPECT_NE(received.pixel(5, 5), reportImage.pixel(5, 5)) << "前提：两张图必须不同内容";

    barcode.release(1);
    ASSERT_TRUE(waitUntil([dialog] { return dialog->redactionForTesting().state == RedactionState::Masked; })) << "放行后文字打码没有落地";
    EXPECT_EQ(dialog->redactionForTesting().maskedCount, 1);
    EXPECT_FALSE(coordinator.isScanningForTesting());
    EXPECT_EQ(barcode.calls(), 1);
}

/**
 * @brief 钉住关窗重开后，上一扇窗迟到的码结果不落进新窗，也不丢新窗那一次
 * @details 第一轮码识别压在闸门里时关窗、开第二扇：新窗的文字识别先完成，它的码任务只能攒着
 *          （同一时刻只跑一条码识别）。放行旧的：它凭窗代次被丢掉，攒着的新任务立刻补跑；
 *          新任务还压在闸门里时窗仍是扫描中，最后才拿到自己那份空结果。
 */
TEST_F(BugReportCoordinatorFixture, LateBarcodeFromAClosedWindowDoesNotLandInTheNextOne)
{
    auto  engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{OcrResult{}});
    auto *ocr    = engine.get();
    FakeBarcodeReader barcode;
    barcode.setGated();
    barcode.enqueueOutcome(Expected<std::vector<BarcodeReading>>{std::vector<BarcodeReading>{
            BarcodeReading{QStringLiteral("https://old.example"), QStringLiteral("QR Code"), true, QRect{0, 0, 60, 60}}}});
    BugReportCoordinator coordinator{*m_settings, std::move(engine), [&barcode](const QImage &image) { return barcode.read(image); }};
    BarcodeGateReleaseGuard guard{barcode};
    QWidget              parent;

    const QImage frameA = makeImage(QSize{200, 100}, QColor{20, 40, 60});
    coordinator.openReport(frameA, frameA, makeContext(), &parent);
    auto *first = coordinator.dialogForTesting();
    ASSERT_NE(first, nullptr);
    ASSERT_TRUE(waitUntil([&barcode] { return barcode.calls() >= 1; }, 10'000)) << "第一扇窗的码识别没有进入识别体";
    ASSERT_TRUE(ocr->recognizeCalls() >= 1);
    first->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    ASSERT_EQ(coordinator.dialogForTesting(), nullptr) << "关掉的报告窗还挂在协调器上";

    const QImage frameB = makePatternImage(QSize{200, 100});
    coordinator.openReport(frameB, frameB, makeContext(), &parent);
    auto *second = coordinator.dialogForTesting();
    ASSERT_NE(second, nullptr);
    ASSERT_TRUE(waitUntil([ocr] { return ocr->recognizeCalls() >= 2; }, 10'000)) << "新窗的文字识别没有起跑";
    ASSERT_TRUE(waitUntil([&coordinator] { return coordinator.hasQueuedBarcodeForTesting(); }, 10'000)) << "新窗的码任务没有被攒下";
    EXPECT_EQ(barcode.calls(), 1) << "同一时刻只该跑一条码识别";
    EXPECT_EQ(second->redactionForTesting().state, RedactionState::Pending);

    barcode.release(1);
    ASSERT_TRUE(waitUntil([&barcode] { return barcode.calls() >= 2; }, 10'000)) << "旧任务回来后没有补跑攒着的新任务";
    EXPECT_EQ(second->redactionForTesting().state, RedactionState::Pending) << "旧窗迟到的码落进了新窗";
    EXPECT_TRUE(coordinator.isScanningForTesting());
    EXPECT_FALSE(coordinator.hasQueuedBarcodeForTesting());

    barcode.release(2);
    ASSERT_TRUE(waitUntil([second] { return second->redactionForTesting().state == RedactionState::NoHits; }, 10'000)) << "第二扇窗没有拿到自己的结果";
    EXPECT_EQ(second->redactionForTesting().maskedCount, 0) << "旧窗那一条码被当成了新窗的命中";
    EXPECT_EQ(barcode.calls(), 2);
    EXPECT_FALSE(coordinator.isScanningForTesting());
    EXPECT_EQ(parent.findChildren<BugReportDialog *>().size(), 1);
}

/**
 * @brief 钉住协调器析构会等在飞的码识别收场再返回
 * @details 与文字识别那条同形：假码识别睡一会儿，返回前给用例手里的计数器加一；
 *          协调器连同引擎一起析构之后仍读得到。判的是先后关系，不是秒表。
 */
TEST_F(BugReportCoordinatorFixture, DestroyingDuringABarcodeScanWaitsForTheWorker)
{
    auto finished = std::make_shared<std::atomic<int>>(0);
    FakeBarcodeReader barcode;
    barcode.setSlowCompletion(std::chrono::milliseconds{200}, finished);
    QWidget parent;

    {
        auto engine = std::make_unique<FakeOcrEngine>(Expected<OcrResult>{OcrResult{}});
        BugReportCoordinator coordinator{*m_settings, std::move(engine), [&barcode](const QImage &image) { return barcode.read(image); }};
        const QImage frame = makePatternImage(QSize{200, 100});
        coordinator.openReport(frame, frame, makeContext(), &parent);
        ASSERT_NE(coordinator.dialogForTesting(), nullptr);
        ASSERT_TRUE(waitUntil([&barcode] { return barcode.calls() >= 1; }, 10'000)) << "码识别没有进入识别体，这一条判不出析构等不等";
    }

    EXPECT_EQ(finished->load(), 1) << "析构没等在飞码识别收完就返回了";
    EXPECT_EQ(barcode.calls(), 1);
}
