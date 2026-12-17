// 文字识别协调器的直测：结果窗按自己的图重认、被取代的旧代次不回写设置与窗口、
// 窗口自己发起的失败要清掉旧结果、别的图失败不动旧窗、配置里不规范的标签在入口归一。
// 假后端把 recognize() 停在门闩上，用例控制旧、新两条完成的先后；判据是假后端收到的图/语言、
// 窗口正文/状态/选中的语言与配置里的值。

#include "App/OcrCoordinator.h"

#include "Base/Logger.h"
#include "Base/Types.h"
#include "Core/Ocr/IOcrEngine.h"
#include "Core/Ocr/OcrLanguage.h"
#include "Core/Ocr/OcrTypes.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/Controls/Toast.h"
#include "Gui/Ocr/OcrResultWindow.h"
#include "Gui/Resources/IconProvider.h"
#include "Gui/Theme/ThemeManager.h"

#include <QApplication>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QEventLoop>
#include <QImage>
#include <QPointer>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTextEdit>
#include <QToolButton>
#include <QWidget>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <thread>
#include <utility>
#include <vector>

using GyanisScribe::App::OcrCoordinator;
using GyanisScribe::Base::Error;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Base::Expected;
using GyanisScribe::Core::IOcrEngine;
using GyanisScribe::Core::kOcrLanguage;
using GyanisScribe::Core::OcrLine;
using GyanisScribe::Core::OcrResult;
using GyanisScribe::Core::OcrWord;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Gui::IconProvider;
using GyanisScribe::Gui::OcrResultWindow;
using GyanisScribe::Gui::ThemeManager;
using GyanisScribe::Gui::ToastKind;

namespace
{
    /// 假后端停在门闩上的最长等待：比用例把界面循环转起来要的时间宽得多，又保证没人放行时能收尾
    constexpr std::chrono::milliseconds kGatePatience{5'000};

    /// 用例等条件成立的最长等待
    constexpr std::chrono::milliseconds kWaitPatience{5'000};

    std::unique_ptr<QApplication> application;

    /// 假后端认不了时报给协调器的原文
    QString failureText()
    {
        return QStringLiteral("假后端说这一门语言它认不了");
    }

    /// 造一张纯色图：识别结果只按尺寸区分是哪一张
    QImage makeImage(const int width, const int height)
    {
        QImage image{QSize{width, height}, QImage::Format_ARGB32};
        image.fill(QColor{180, 180, 180});
        return image;
    }

    /// 一次 recognize() 调用的现场：认的哪门语言、哪张图
    struct Invocation
    {
        QString language;  ///< 请求的语言标签
        QSize   imageSize; ///< 送去认的那张图的尺寸
    };

    /// 协调器发给用户的一条提示：正文与语义种类
    struct UserMessage
    {
        QString   text; ///< 提示正文
        ToastKind kind; ///< 语义种类
    };

    /**
     * @brief 可以停在门闩上的假识别后端
     * @details 每次 recognize() 记下语言与图的尺寸；setGated(true) 时进来的调用等 release() 放行。
     *          返回值按尺寸与语言造一行词，用例据正文认出屏上摆的是哪一张图、哪一门语言。
     *          观测字段全由 m_mutex 保护，测试线程与工作线程各读各的。
     */
    class GatedOcrEngine final : public IOcrEngine
    {
    public:
        /** @brief 后端显示名 @return 固定为测试替身 */
        [[nodiscard]] QString name() const override
        {
            return QStringLiteral("假后端");
        }

        /** @brief 本后端此刻能不能用 @return 恒为 true */
        [[nodiscard]] bool isAvailable() const override
        {
            return true;
        }

        /** @brief 不可用的原因 @return 空串 */
        [[nodiscard]] QString unavailableReason() const override
        {
            return {};
        }

        /** @brief 可选语言标签 @return 与真实词表同形的两项 */
        [[nodiscard]] QStringList supportedLanguages() const override
        {
            return {QStringLiteral("zh-Hans"), QStringLiteral("en")};
        }

        /**
         * @brief 认一张图：记下现场，按闸门与 m_failNext 决定等不等、成不成
         * @param image 待识别的图，正文里带上它的尺寸
         * @param language 请求的语言，正文里带上它
         * @return 成功时一行正文为「宽x高@语言」的结果；被要求失败时返回认不了的错误
         */
        [[nodiscard]] Expected<OcrResult> recognize(const QImage &image, const QString &language) override
        {
            bool gated = false;
            {
                const std::lock_guard guard{m_mutex};
                m_invocations.push_back(Invocation{language, image.size()});
                gated = m_gated;
            }
            if (gated)
            {
                // 没人放行就等个上限自己收尾：永不返回的用例不是好用例
                static_cast<void>(m_gate.try_acquire_for(kGatePatience));
            }

            bool fail = false;
            {
                const std::lock_guard guard{m_mutex};
                fail       = m_failNext;
                m_failNext = false;
            }
            ++m_completed;
            if (fail)
            {
                return std::unexpected(Error{ErrorCode::InternalError, "假后端说这一门语言它认不了"});
            }

            OcrResult result;
            result.language          = language;
            result.averageConfidence = 0.9;
            OcrLine line;
            line.boundingBox = QRect{0, 0, 8, 8};
            line.words       = {OcrWord{QStringLiteral("%1x%2@%3").arg(image.width()).arg(image.height()).arg(language), QRect{0, 0, 8, 8}}};
            result.lines     = {line};
            return result;
        }

        /** @brief 开关闸门：只影响之后进来的调用 @param gated true 表示进来后等 release() */
        void setGated(const bool gated)
        {
            const std::lock_guard guard{m_mutex};
            m_gated = gated;
        }

        /** @brief 让下一次完成的调用失败 @param fail true 表示返回认不了的错误 */
        void setFailNext(const bool fail)
        {
            const std::lock_guard guard{m_mutex};
            m_failNext = fail;
        }

        /// 放开一次门闩，让一次被拦住的识别走完
        void release()
        {
            m_gate.release();
        }

        /// 给足余量放行所有等在门闩上的调用（用例提前返回时的清理用）
        void releaseAll()
        {
            m_gate.release(8);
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
            if (index < 0 || static_cast<std::size_t>(index) >= m_invocations.size())
            {
                return std::nullopt;
            }
            return m_invocations[static_cast<std::size_t>(index)];
        }

        /// 已经返回的调用次数（成功与失败都算）
        [[nodiscard]] int completedCount() const
        {
            return m_completed;
        }

    private:
        mutable std::mutex          m_mutex;            ///< 保护 m_invocations、m_gated、m_failNext
        std::vector<Invocation>     m_invocations;      ///< 按调用顺序记下的现场
        bool                        m_gated   = false;  ///< 进来的调用是否要等门闩
        bool                        m_failNext = false; ///< 下一次完成的调用是否要失败
        std::counting_semaphore<16> m_gate{0};          ///< 门闩：release 一次放行一次调用
        std::atomic<int>            m_completed{0};     ///< 已经返回的调用次数
    };

    /**
     * @brief 用例提前返回时也放行闸门
     * @details 协调器析构会等工作线程认完；若 ASSERT 失败直接返回而闸门还关着，析构就要等到门闩超时。
     *          守卫声明在协调器之后，先于它析构，退出路径都会先放行。
     */
    class GateReleaseGuard final
    {
    public:
        /** @brief 绑一个假引擎 @param engine 要放行的引擎 */
        explicit GateReleaseGuard(GatedOcrEngine &engine) : m_engine(engine)
        {
        }

        /// 析构即放行
        ~GateReleaseGuard()
        {
            m_engine.releaseAll();
        }

        GateReleaseGuard(const GateReleaseGuard &)            = delete;
        GateReleaseGuard &operator=(const GateReleaseGuard &) = delete;

    private:
        GatedOcrEngine &m_engine; ///< 要放行的引擎，不拥有
    };

    /**
     * @brief 有界轮询等条件成立，其间把界面循环转起来
     * @param predicate 要等的条件
     * @return 条件成立返回 true；等到上限仍不成立返回 false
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

    /// 当前顶层的识别结果窗；没有则返回空
    OcrResultWindow *findOcrWindow()
    {
        for (auto *widget: QApplication::topLevelWidgets())
        {
            if (auto *window = qobject_cast<OcrResultWindow *>(widget))
            {
                return window;
            }
        }
        return nullptr;
    }

    /// 结果窗里的「重新识别」按钮；没有则返回空
    QToolButton *findRerunButton(OcrResultWindow &window)
    {
        for (auto *button: window.findChildren<QToolButton *>())
        {
            if (button->accessibleName() == QString::fromUtf8("重新识别"))
            {
                return button;
            }
        }
        return nullptr;
    }

    /// 结果窗文本框里的正文；找不到文本框返回空串
    QString bodyText(const OcrResultWindow &window)
    {
        const auto *text = window.findChild<QTextEdit *>();
        return text == nullptr ? QString{} : text->toPlainText();
    }

    class OcrCoordinatorFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestOcrCoordinator";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);

            // 日志只留错误级并落到临时目录：失败用例会写一条，控制台上不该被 info 冲散
            const auto logDirectory = std::filesystem::temp_directory_path() / "GyanisScribe-OcrCoordinator-logs";
            static_cast<void>(GyanisScribe::Base::Logger::initialize(logDirectory, GyanisScribe::Base::Severity::Error));
        }

        static void TearDownTestSuite()
        {
            GyanisScribe::Base::Logger::shutdown();
            application.reset();
        }

        void SetUp() override
        {
            // INI 按用例名给独立路径：并行跑时两条用例共写一份配置会互相踩掉语言
            m_iniFile = std::filesystem::temp_directory_path() / std::format("GyanisScribe-OcrCoordinator-{}.ini", ::testing::UnitTest::GetInstance()->current_test_info()->name());
            std::error_code ignored;
            std::filesystem::remove(m_iniFile, ignored);
        }

        void TearDown() override
        {
            // 结果窗是顶层窗口，协调器析构不会带走它：每条用例收尾都清掉，免得下一条拿到上一个窗。
            // 先把要删的窗挑出来再删：顶层列表里可能还挂着它的下拉弹层容器，删窗会连带那个子窗一起释放，
            // 边遍历边删会解引用已经释放的指针。
            std::vector<QPointer<OcrResultWindow>> windows;
            for (auto *widget: QApplication::topLevelWidgets())
            {
                if (auto *window = qobject_cast<OcrResultWindow *>(widget))
                {
                    windows.emplace_back(window);
                }
            }
            for (const auto &window: windows)
            {
                delete window.data();
            }
            std::error_code ignored;
            std::filesystem::remove(m_iniFile, ignored);
        }

        std::filesystem::path m_iniFile; ///< 本用例的 INI 路径，收尾时删掉
    };
} // namespace

/**
 * @brief 钉住结果窗的重认认的是窗口自己显示的图 A，不是协调器后来收到的图 C
 * @details 窗口摆着 A 的结果时又来了图 C 的请求（停在门闩上）；用户对着窗口 A 点「重新识别」，
 *          这一条被攒下。先放行 C、再放行重认：C 是被取代的旧代次，不许顶掉窗口里的 A；
 *          重认那一条送到后端的必须是 40x20 的 A，不能是 60x30 的 C。
 */
TEST_F(OcrCoordinatorFixture, WindowRetryRecognizesTheWindowsOwnImageNotALaterRequest)
{
    SettingsStore settings{m_iniFile};
    ThemeManager  theme{settings};
    IconProvider  icons;

    auto  engine = std::make_unique<GatedOcrEngine>();
    auto *fake   = engine.get();
    OcrCoordinator   coordinator{settings, std::move(engine), icons, theme};
    GateReleaseGuard releaseGuard{*fake};

    coordinator.requestRecognition(makeImage(40, 20));
    ASSERT_TRUE(waitUntil([&] { return findOcrWindow() != nullptr; })) << "第一张图的识别结果没有开出结果窗";
    auto *window = findOcrWindow();
    ASSERT_NE(window, nullptr);
    ASSERT_EQ(bodyText(*window), QStringLiteral("40x20@zh-Hans"));

    // 窗口显示 A 时又来了图 C 的请求：它停在门闩上，窗口还没被换掉
    fake->setGated(true);
    coordinator.requestRecognition(makeImage(60, 30));
    ASSERT_TRUE(waitUntil([&] { return fake->invocationCount() == 2; })) << "第二张图的识别没有开始";

    // 用户对着窗口 A 点「重新识别」：这一条被攒下（C 还在跑），但带的必须是窗口自己的图 A
    auto *rerun = findRerunButton(*window);
    ASSERT_NE(rerun, nullptr) << "结果窗里没有「重新识别」按钮";
    rerun->click();

    fake->release();
    ASSERT_TRUE(waitUntil([&] { return fake->invocationCount() == 3; })) << "窗口重认的那一条没轮到";
    const auto retried = fake->invocationAt(2);
    ASSERT_TRUE(retried.has_value());
    EXPECT_EQ(retried->language, QStringLiteral("zh-Hans"));
    EXPECT_EQ(retried->imageSize, QSize(40, 20)) << "窗口重认拿的是协调器后来收到的图 C，不是窗口自己显示的图 A";
    EXPECT_EQ(bodyText(*window), QStringLiteral("40x20@zh-Hans")) << "被取代的图 C 结果顶掉了窗口里图 A 的内容";
    EXPECT_NE(window->statusText().indexOf(QString::fromUtf8("40×20")), -1) << window->statusText().toStdString();

    fake->release();
    ASSERT_TRUE(waitUntil([&] { return fake->completedCount() == 3; })) << "窗口重认没有认完";
    EXPECT_EQ(findOcrWindow(), window) << "同一条识别链的结果窗不该被换成新窗口";
    EXPECT_EQ(bodyText(*window), QStringLiteral("40x20@zh-Hans"));
    EXPECT_EQ(window->selectedLanguage(), QStringLiteral("zh-Hans"));
}

/**
 * @brief 钉住被取代的旧代次成功回来时不写设置、不开窗，当前代次的结果才落地
 * @details 旧语言 zh-Hans 的 A 还停在门闩上，用户已把设置改成 en 并要认 C；放行旧的 A 之后，
 *          配置必须仍是 en、屏上不能出现 A 的旧结果窗；放行新的 C 才开出 60x30@en 的窗。
 */
TEST_F(OcrCoordinatorFixture, SupersededResultDoesNotOverwriteWindowOrLanguageSetting)
{
    SettingsStore settings{m_iniFile};
    ASSERT_TRUE(settings.setValue(kOcrLanguage, QStringLiteral("zh-Hans")));
    ThemeManager theme{settings};
    IconProvider icons;

    auto  engine = std::make_unique<GatedOcrEngine>();
    auto *fake   = engine.get();
    fake->setGated(true);
    OcrCoordinator   coordinator{settings, std::move(engine), icons, theme};
    GateReleaseGuard releaseGuard{*fake};

    // 第一条（旧语言 zh-Hans、图 A）停在门闩上
    coordinator.requestRecognition(makeImage(40, 20));
    ASSERT_TRUE(waitUntil([&] { return fake->invocationCount() == 1; })) << "第一条识别没开始";

    // 用户把语言换成 en，又截了图 C 发起新请求：这一条被攒着
    ASSERT_TRUE(settings.setValue(kOcrLanguage, QStringLiteral("en")));
    coordinator.requestRecognition(makeImage(60, 30));

    // 放行旧的 zh-Hans：它是被取代的旧代次，不许开窗、不许把设置写回 zh-Hans
    fake->release();
    ASSERT_TRUE(waitUntil([&] { return fake->invocationCount() == 2; })) << "攒着的新一条没被认出去";
    EXPECT_EQ(findOcrWindow(), nullptr) << "旧代次的结果开出了窗口";
    EXPECT_EQ(settings.stringValue(kOcrLanguage, QString{}), QStringLiteral("en")) << "旧代次把语言设置写回了旧值";

    fake->release();
    ASSERT_TRUE(waitUntil([&] { return findOcrWindow() != nullptr; })) << "当前代次的结果没开窗";
    auto *window = findOcrWindow();
    ASSERT_NE(window, nullptr);
    EXPECT_EQ(bodyText(*window), QStringLiteral("60x30@en")) << "开窗的结果不是用户最后要的那一张图/那一门语言";
    EXPECT_EQ(window->selectedLanguage(), QStringLiteral("en"));
    EXPECT_EQ(settings.stringValue(kOcrLanguage, QString{}), QStringLiteral("en"));
}

/**
 * @brief 钉住窗口自己发起的重认失败后旧结果让位、选中的语言留着，再点重认仍带这张图与这门语言
 * @details 窗口里把语言切到 English 后重认失败：屏上不能还留着 zh-Hans 的旧字被复制/导出，
 *          下拉停在 English，配置不被写成没认成的 en，失败提示走危险色。
 */
TEST_F(OcrCoordinatorFixture, FailedWindowRetryClearsOldResultAndKeepsLanguage)
{
    SettingsStore settings{m_iniFile};
    ThemeManager  theme{settings};
    IconProvider  icons;

    auto  engine = std::make_unique<GatedOcrEngine>();
    auto *fake   = engine.get();
    OcrCoordinator   coordinator{settings, std::move(engine), icons, theme};
    GateReleaseGuard releaseGuard{*fake};

    std::vector<UserMessage> messages;
    QObject::connect(&coordinator, &OcrCoordinator::messageForUser, [&messages](const QString &text, const ToastKind kind) { messages.push_back(UserMessage{text, kind}); });

    coordinator.requestRecognition(makeImage(40, 20));
    ASSERT_TRUE(waitUntil([&] { return findOcrWindow() != nullptr; })) << "第一张图的识别结果没有开出结果窗";
    auto *window = findOcrWindow();
    ASSERT_NE(window, nullptr);
    ASSERT_EQ(window->selectedLanguage(), QStringLiteral("zh-Hans"));

    // 窗口里把语言切到 English：这一条是窗口按自己的图发起的
    fake->setGated(true);
    auto *languageBox = window->findChild<QComboBox *>();
    ASSERT_NE(languageBox, nullptr);
    languageBox->setCurrentIndex(languageBox->findText(QString::fromUtf8("English")));
    ASSERT_TRUE(waitUntil([&] { return fake->invocationCount() == 2; })) << "换语言没有触发重认";
    const auto retried = fake->invocationAt(1);
    ASSERT_TRUE(retried.has_value());
    EXPECT_EQ(retried->language, QStringLiteral("en"));
    EXPECT_EQ(retried->imageSize, QSize(40, 20));

    fake->setFailNext(true);
    fake->release();
    ASSERT_TRUE(waitUntil([&] { return window->statusText().contains(QString::fromUtf8("文字识别失败")); })) << "窗口重认失败后状态行没有写失败原因";
    EXPECT_TRUE(bodyText(*window).isEmpty()) << "失败后旧语言的文字还留在文本框里";
    EXPECT_FALSE(window->hasMarkdownAction()) << "失败后还允许复制/导出旧结果";
    EXPECT_EQ(window->selectedLanguage(), QStringLiteral("en")) << "失败把用户刚选的语言改回了旧值";
    EXPECT_EQ(settings.stringValue(kOcrLanguage, QString{}), QStringLiteral("zh-Hans")) << "失败把语言设置写成了没认成的那一门";
    ASSERT_FALSE(messages.empty());
    EXPECT_EQ(messages.back().kind, ToastKind::Danger) << "失败提示没有走危险色";
    EXPECT_TRUE(messages.back().text.contains(failureText())) << messages.back().text.toStdString();

    // 失败后点「重新识别」仍带这张图与用户选的语言
    int     requested = 0;
    QImage  requestedImage;
    QString requestedLanguage;
    QObject::connect(window, &OcrResultWindow::recognizeRequested, window,
                     [&requested, &requestedImage, &requestedLanguage](const QImage &image, const QString &language)
                     {
                         ++requested;
                         requestedImage    = image;
                         requestedLanguage = language;
                     });
    auto *rerun = findRerunButton(*window);
    ASSERT_NE(rerun, nullptr);
    rerun->click();
    EXPECT_EQ(requested, 1);
    EXPECT_EQ(requestedImage.size(), QSize(40, 20)) << "失败把窗口的底图弄丢了";
    EXPECT_EQ(requestedLanguage, QStringLiteral("en")) << "失败把用户选的语言弄丢了";

    // 守卫收尾前把这一条重认放行，免得协调器析构白等门闩
    fake->release();
    ASSERT_TRUE(waitUntil([&] { return fake->completedCount() == 3; }));
}

/**
 * @brief 钉住另一张图的请求失败时，窗口里显示着的旧结果与状态原样留着
 * @details 窗口摆着图 A 的 zh-Hans 结果，用户另截的图 C 识别失败：提示只该走气泡，
 *          不能把 A 的结果清成失败页。
 */
TEST_F(OcrCoordinatorFixture, FailureOfAnotherImagesRequestLeavesWindowIntact)
{
    SettingsStore settings{m_iniFile};
    ThemeManager  theme{settings};
    IconProvider  icons;

    auto  engine = std::make_unique<GatedOcrEngine>();
    auto *fake   = engine.get();
    OcrCoordinator   coordinator{settings, std::move(engine), icons, theme};
    GateReleaseGuard releaseGuard{*fake};

    std::vector<UserMessage> messages;
    QObject::connect(&coordinator, &OcrCoordinator::messageForUser, [&messages](const QString &text, const ToastKind kind) { messages.push_back(UserMessage{text, kind}); });

    coordinator.requestRecognition(makeImage(40, 20));
    ASSERT_TRUE(waitUntil([&] { return findOcrWindow() != nullptr; })) << "第一张图的识别结果没有开出结果窗";
    auto *window = findOcrWindow();
    ASSERT_NE(window, nullptr);
    const QString shownStatus = window->statusText();
    ASSERT_EQ(bodyText(*window), QStringLiteral("40x20@zh-Hans"));

    // 另起一张图 C 的识别，它失败时窗口里显示的还是图 A 的结果，不能跟着被清掉
    fake->setGated(true);
    fake->setFailNext(true);
    coordinator.requestRecognition(makeImage(60, 30));
    ASSERT_TRUE(waitUntil([&] { return fake->invocationCount() == 2; })) << "第二张图的识别没有开始";
    fake->release();
    ASSERT_TRUE(waitUntil([&] { return !messages.empty() && messages.back().kind == ToastKind::Danger; })) << "另一张图识别失败没有给人看的提示";
    EXPECT_TRUE(messages.back().text.contains(QString::fromUtf8("文字识别失败"))) << messages.back().text.toStdString();
    EXPECT_TRUE(messages.back().text.contains(failureText())) << messages.back().text.toStdString();

    EXPECT_EQ(window->statusText(), shownStatus) << "别的图失败把窗口里的状态行改了";
    EXPECT_EQ(bodyText(*window), QStringLiteral("40x20@zh-Hans")) << "别的图失败把窗口里的旧结果清掉了";
    EXPECT_TRUE(window->hasMarkdownAction());
    EXPECT_EQ(window->selectedLanguage(), QStringLiteral("zh-Hans"));
    EXPECT_EQ(settings.stringValue(kOcrLanguage, QString{}), QStringLiteral("zh-Hans"));
    EXPECT_TRUE(waitUntil([&] { return fake->completedCount() == 2; }));
}

/**
 * @brief 钉住配置里大小写不规范的语言在入口归一，送给后端的与写回设置的都是规范标签
 * @details 设置里存的是旧写法 EN；引擎按其词表只认 en。入口不归一就会把 EN 原样交给后端，
 *          认成后写回设置与下拉查找的写法也对不上。
 */
TEST_F(OcrCoordinatorFixture, ConfiguredLanguageTagIsCanonicalizedForEngineAndSetting)
{
    SettingsStore settings{m_iniFile};
    ASSERT_TRUE(settings.setValue(kOcrLanguage, QStringLiteral("EN")));
    ThemeManager theme{settings};
    IconProvider icons;

    auto  engine = std::make_unique<GatedOcrEngine>();
    auto *fake   = engine.get();
    OcrCoordinator   coordinator{settings, std::move(engine), icons, theme};
    GateReleaseGuard releaseGuard{*fake};

    coordinator.requestRecognition(makeImage(40, 20));
    ASSERT_TRUE(waitUntil([&] { return findOcrWindow() != nullptr; })) << "识别结果没有开窗";
    auto *window = findOcrWindow();
    ASSERT_NE(window, nullptr);

    const auto invocation = fake->invocationAt(0);
    ASSERT_TRUE(invocation.has_value());
    EXPECT_EQ(invocation->language, QStringLiteral("en")) << "配置里的大小写不规范，送后端前没有归一成词表里的规范标签";
    EXPECT_EQ(bodyText(*window), QStringLiteral("40x20@en"));
    EXPECT_EQ(window->selectedLanguage(), QStringLiteral("en"));
    EXPECT_EQ(settings.stringValue(kOcrLanguage, QString{}), QStringLiteral("en")) << "规范标签没有写回设置";
}
