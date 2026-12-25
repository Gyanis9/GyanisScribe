// 审核窗的几条主路径：改写说明与调序、补一步、导出、放弃与关闭确认；按钮可用状态跟着步骤数走。
// 用例绕开文件对话框、抓屏与原生确认框，只走公开接口，原生弹窗留给按钮槽与默认回调。

#include "Gui/Steps/StepReviewWindow.h"

#include "Base/Paths.h"
#include "Base/Types.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Settings/SettingsStore.h"
#include "Core/Steps/StepSession.h"
#include "Core/Steps/StepTypes.h"

#include <QApplication>
#include <QColor>
#include <QDateTime>
#include <QDialog>
#include <QFile>
#include <QIcon>
#include <QImage>
#include <QKeyEvent>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <sstream>

using GyanisScribe::Base::Error;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Base::Expected;
using GyanisScribe::Core::RecordedStep;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Core::StepKind;
using GyanisScribe::Core::StepSession;
using GuiStepReviewWindow = GyanisScribe::Gui::StepReviewWindow;
using GyanisScribe::Gui::suggestedStepExportPath;

namespace
{
    /// 让窗口可见但不真的落到桌面上；关闭与可见性用例需要 show 之后的状态
    void showWithoutTouchingDesktop(QWidget *window)
    {
        window->setAttribute(Qt::WA_DontShowOnScreen);
        window->show();
    }

    /// 可控后台导出栅栏：worker 到达后等放行；断言失败展开时也幂等放行，避免窗口析构死等。
    class ExportTestGate
    {
    public:
        ExportTestGate() = default;
        // 只有测试栈上的所有者负责在失败展开时放行；按值捕进钩子的副本析构不能提前把栅栏打开
        ExportTestGate(const ExportTestGate &other) : m_state(other.m_state), m_releasesOnDestruction(false)
        {
        }

        ExportTestGate &operator=(const ExportTestGate &) = delete;

        void enter() const
        {
            m_state->enteredPromise.set_value();
            m_state->released.wait();
        }

        [[nodiscard]] std::shared_future<void> entered() const
        {
            return m_state->entered;
        }

        void release() const
        {
            std::call_once(m_state->releaseOnce, [this] { m_state->releasePromise.set_value(); });
        }

        ~ExportTestGate()
        {
            if (!m_releasesOnDestruction)
            {
                return;
            }
            try
            {
                release();
            } catch (...)
            {
            }
        }

    private:
        // worker 可能晚于 GUI 栈上的守卫才调度。把网关按值捕获进钩子，共享状态由钩子持有的一份和
        // 守卫共同持有；查看 entered() 的线程只拿到 future。这样守卫提前放行并析构后，迟到的 worker 也不会悬空。
        struct State
        {
            std::promise<void> enteredPromise;
            std::shared_future<void> entered = enteredPromise.get_future().share();
            std::promise<void> releasePromise;
            std::shared_future<void> released = releasePromise.get_future().share();
            std::once_flag releaseOnce;
        };

        std::shared_ptr<State> m_state = std::make_shared<State>();
        bool                   m_releasesOnDestruction = true;
    };

    class StepReviewWindow : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            const auto name = ::testing::UnitTest::GetInstance()->current_test_info()->name();
            m_ini           = std::filesystem::temp_directory_path() / std::format("GyanisScribe-StepsReview-{}.ini", name);
            std::error_code ignored;
            std::filesystem::remove(m_ini, ignored);
            m_settings = std::make_unique<SettingsStore>(m_ini);
            m_session  = std::make_unique<StepSession>();
            m_root     = std::make_unique<QTemporaryDir>();
            ASSERT_TRUE(m_root->isValid());

            const auto begun = m_session->begin(std::filesystem::path{m_root->path().toStdWString()} / L"steps");
            ASSERT_TRUE(begun.has_value()) << begun.error().message;
        }

        void TearDown() override
        {
            m_session->cleanup();
            m_session.reset();
            m_settings.reset();
            m_root.reset();
            std::error_code ignored;
            std::filesystem::remove(m_ini, ignored);
        }

        void appendStep(const QString &description, const StepKind kind = StepKind::Manual, const QColor &color = QColor{190, 40, 40})
        {
            RecordedStep step;
            step.kind           = kind;
            step.at             = QDateTime::currentDateTime();
            step.description    = description;
            const auto appended = m_session->append(step);
            ASSERT_TRUE(appended.has_value()) << appended.error().message;

            QImage image{64, 36, QImage::Format_ARGB32_Premultiplied};
            image.fill(color);
            const auto attached = m_session->attachImage(m_session->count() - 1, image);
            ASSERT_TRUE(attached.has_value()) << attached.error().message;
        }

        std::unique_ptr<GuiStepReviewWindow> makeWindow(int *captureCalls = nullptr)
        {
            return std::make_unique<GuiStepReviewWindow>(*m_session, *m_settings,
                                                         [captureCalls]
                                                         {
                                                             if (captureCalls != nullptr)
                                                             {
                                                                 ++*captureCalls;
                                                             }
                                                             QImage image{200, 100, QImage::Format_ARGB32_Premultiplied};
                                                             image.fill(Qt::red);
                                                             return Expected<QImage>{image};
                                                         });
        }

        std::filesystem::path          m_ini;
        std::unique_ptr<SettingsStore> m_settings;
        std::unique_ptr<StepSession>   m_session;
        std::unique_ptr<QTemporaryDir> m_root;
    };
} // namespace

/// 列表行带序号、类型与说明，窗标题按设计稿写「步骤记录」
TEST_F(StepReviewWindow, RowsCarryNumberKindAndDescription)
{
    appendStep(QStringLiteral("打开设置"), StepKind::Click);
    appendStep(QString{}, StepKind::WindowChange);
    appendStep(QStringLiteral("手动改过"), StepKind::Manual);
    auto window = makeWindow();

    EXPECT_EQ(window->windowTitle(), QStringLiteral("步骤记录"));

    auto *list = window->findChild<QListWidget *>(QStringLiteral("stepList"));
    ASSERT_NE(list, nullptr);
    ASSERT_EQ(list->count(), 3);
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("1. 点击 · 打开设置"));
    EXPECT_EQ(list->item(1)->text(), QStringLiteral("2. 切换窗口")) << "说明与类型标签相同时不该写两遍";
    EXPECT_EQ(list->item(2)->text(), QStringLiteral("3. 手动补充 · 手动改过"));
}

/// 说明编辑落到会话，删除与补步增量同步列表，上移下移带着选中项一起走
TEST_F(StepReviewWindow, EditsDescriptionDeleteMoveAndManual)
{
    appendStep(QStringLiteral("第一步"));
    appendStep(QStringLiteral("第二步"));
    auto window = makeWindow();

    auto *list        = window->findChild<QListWidget *>(QStringLiteral("stepList"));
    auto *description = window->findChild<QLineEdit *>(QStringLiteral("stepDescription"));
    auto *addManual   = window->findChild<QPushButton *>(QStringLiteral("stepAddManual"));
    auto *remove      = window->findChild<QPushButton *>(QStringLiteral("stepDelete"));
    auto *moveUp      = window->findChild<QPushButton *>(QStringLiteral("stepMoveUp"));
    auto *moveDown    = window->findChild<QPushButton *>(QStringLiteral("stepMoveDown"));
    ASSERT_NE(list, nullptr);
    ASSERT_NE(description, nullptr);
    ASSERT_NE(addManual, nullptr);
    ASSERT_NE(remove, nullptr);
    ASSERT_NE(moveUp, nullptr);
    ASSERT_NE(moveDown, nullptr);

    ASSERT_EQ(list->count(), 2);
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("1. 手动补充 · 第一步"));
    EXPECT_EQ(list->item(1)->text(), QStringLiteral("2. 手动补充 · 第二步"));
    EXPECT_FALSE(list->item(0)->icon().isNull()) << "列表项没有缩略图";
    EXPECT_EQ(list->currentRow(), 0);

    description->setText(QStringLiteral("改过的说明"));
    description->editingFinished();
    ASSERT_EQ(m_session->steps()[0].description, QStringLiteral("改过的说明"));
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("1. 手动补充 · 改过的说明"));

    remove->click();
    ASSERT_EQ(m_session->count(), 1u);
    ASSERT_EQ(list->count(), 1);
    EXPECT_EQ(m_session->steps()[0].description, QStringLiteral("第二步"));
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("1. 手动补充 · 第二步"));
    EXPECT_FALSE(list->item(0)->icon().isNull()) << "删除前一步后剩下的缩略图没了";

    addManual->click();
    ASSERT_EQ(m_session->count(), 2u);
    ASSERT_EQ(list->count(), 2);
    EXPECT_EQ(m_session->steps()[1].description, QStringLiteral("手动补充"));
    EXPECT_EQ(list->item(1)->text(), QStringLiteral("2. 手动补充"));
    EXPECT_EQ(list->currentRow(), 1);

    moveUp->click();
    ASSERT_EQ(m_session->count(), 2u);
    EXPECT_EQ(m_session->steps()[0].description, QStringLiteral("手动补充"));
    EXPECT_EQ(m_session->steps()[1].description, QStringLiteral("第二步"));
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("1. 手动补充"));
    EXPECT_EQ(list->item(1)->text(), QStringLiteral("2. 手动补充 · 第二步"));
    EXPECT_EQ(list->currentRow(), 0) << "上移后选中项没有跟着这一步";

    moveDown->click();
    ASSERT_EQ(m_session->count(), 2u);
    EXPECT_EQ(m_session->steps()[0].description, QStringLiteral("第二步"));
    EXPECT_EQ(m_session->steps()[1].description, QStringLiteral("手动补充"));
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("1. 手动补充 · 第二步"));
    EXPECT_EQ(list->item(1)->text(), QStringLiteral("2. 手动补充"));
    EXPECT_EQ(list->currentRow(), 1) << "下移后选中项没有跟着这一步";
}

/// 编辑途中选中项换了，文字仍写回开始编辑的那一行，编辑框随后切到新行
TEST_F(StepReviewWindow, DescriptionEditFollowsTheRowBeingEdited)
{
    appendStep(QStringLiteral("第一步"));
    appendStep(QStringLiteral("第二步"));
    auto window = makeWindow();

    auto *list        = window->findChild<QListWidget *>(QStringLiteral("stepList"));
    auto *description = window->findChild<QLineEdit *>(QStringLiteral("stepDescription"));
    ASSERT_NE(list, nullptr);
    ASSERT_NE(description, nullptr);
    ASSERT_EQ(list->currentRow(), 0);

    description->setCursorPosition(description->text().size());
    QTest::keyClicks(description, QStringLiteral("X"));
    ASSERT_EQ(description->text(), QStringLiteral("第一步X")) << "前提没造出来：键盘输入没有进编辑框";

    // 模拟选中项在 editingFinished 之前换到第二行：这段文字不该改投第二行
    list->setCurrentRow(1);

    EXPECT_EQ(m_session->steps()[0].description, QStringLiteral("第一步X")) << "编辑期间换行把第一行的修改丢了";
    EXPECT_EQ(m_session->steps()[1].description, QStringLiteral("第二步"));
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("1. 手动补充 · 第一步X"));
    EXPECT_EQ(description->text(), QStringLiteral("第二步")) << "编辑框没有切到新选中项的说明";
}

/// 调序前先把编辑框里那一段写回它自己那一行：refresh 会让行换位，顺序反过来就写错了行
TEST_F(StepReviewWindow, ReorderingWritesBackTheEditBeforeRebuildingTheList)
{
    appendStep(QStringLiteral("第一步"));
    appendStep(QStringLiteral("第二步"));
    auto window = makeWindow();

    auto *list        = window->findChild<QListWidget *>(QStringLiteral("stepList"));
    auto *description = window->findChild<QLineEdit *>(QStringLiteral("stepDescription"));
    auto *moveDown    = window->findChild<QPushButton *>(QStringLiteral("stepMoveDown"));
    ASSERT_NE(list, nullptr);
    ASSERT_NE(description, nullptr);
    ASSERT_NE(moveDown, nullptr);
    ASSERT_EQ(list->currentRow(), 0);

    description->setCursorPosition(description->text().size());
    QTest::keyClicks(description, QStringLiteral("X"));
    ASSERT_EQ(description->text(), QStringLiteral("第一步X")) << "前提没造出来：键盘输入没有进编辑框";

    moveDown->click();

    ASSERT_EQ(m_session->count(), 2u);
    EXPECT_EQ(m_session->steps()[1].description, QStringLiteral("第一步X")) << "下移时那段没写完的说明丢了";
    EXPECT_EQ(m_session->steps()[0].description, QStringLiteral("第二步")) << "没写完的说明被写进了换过来的那一行";
}

/// 删除末行后选中相邻项；删到空列表时编辑与导出都收起来
TEST_F(StepReviewWindow, DeletingRowsReselectsNeighbourAndHandlesEmptyList)
{
    appendStep(QStringLiteral("第一步"));
    appendStep(QStringLiteral("第二步"));
    auto window = makeWindow();

    auto *list        = window->findChild<QListWidget *>(QStringLiteral("stepList"));
    auto *description = window->findChild<QLineEdit *>(QStringLiteral("stepDescription"));
    auto *remove      = window->findChild<QPushButton *>(QStringLiteral("stepDelete"));
    auto *exportPdf   = window->findChild<QPushButton *>(QStringLiteral("stepExportPdf"));
    ASSERT_NE(list, nullptr);
    ASSERT_NE(description, nullptr);
    ASSERT_NE(remove, nullptr);
    ASSERT_NE(exportPdf, nullptr);

    list->setCurrentRow(1);
    remove->click();
    ASSERT_EQ(m_session->count(), 1u);
    EXPECT_EQ(list->currentRow(), 0) << "删掉最后一行后应选中相邻的上一行";
    EXPECT_EQ(description->text(), QStringLiteral("第一步"));

    remove->click();
    EXPECT_EQ(m_session->count(), 0u);
    EXPECT_EQ(list->count(), 0);
    EXPECT_TRUE(description->text().isEmpty());
    EXPECT_FALSE(description->isEnabled());
    EXPECT_FALSE(remove->isEnabled());
    EXPECT_FALSE(exportPdf->isEnabled());
}

/// 导出两条出口都落出真实文件，状态行给出结果
TEST_F(StepReviewWindow, ExportsHtmlAndPdf)
{
    appendStep(QStringLiteral("第一步"));
    auto window = makeWindow();

    const auto htmlPath = std::filesystem::path{m_root->path().toStdWString()} / L"tutorial.html";
    window->exportHtml(htmlPath);
    window->waitForExportForTesting();
    EXPECT_FALSE(window->isExportingForTesting());
    const auto html = window->lastExportResultForTesting();
    ASSERT_TRUE(html.has_value());
    ASSERT_TRUE(html->has_value()) << html->error().message;
    ASSERT_TRUE(std::filesystem::exists(htmlPath));
    EXPECT_GT(std::filesystem::file_size(htmlPath), 0u);
    EXPECT_TRUE(window->statusText().contains(QStringLiteral("HTML"))) << window->statusText().toStdString();

    const auto pdfPath = std::filesystem::path{m_root->path().toStdWString()} / L"tutorial.pdf";
    window->exportPdf(pdfPath);
    window->waitForExportForTesting();
    EXPECT_FALSE(window->isExportingForTesting());
    const auto pdf = window->lastExportResultForTesting();
    ASSERT_TRUE(pdf.has_value());
    ASSERT_TRUE(pdf->has_value()) << pdf->error().message;
    ASSERT_TRUE(std::filesystem::exists(pdfPath));
    EXPECT_GT(std::filesystem::file_size(pdfPath), 2048u);
    EXPECT_TRUE(window->statusText().contains(QStringLiteral("PDF"))) << window->statusText().toStdString();
}

/// 默认导出路径落在设置里的截图目录，文件名带固定的日期与时刻
TEST_F(StepReviewWindow, SuggestsExportPathFromSettings)
{
    const auto outputDirectory = std::filesystem::path{m_root->path().toStdWString()} / L"exports";
    const auto stored          = m_settings->setValue(GyanisScribe::Core::kPathScreenshot, GyanisScribe::Base::Paths::toDisplayText(outputDirectory));
    ASSERT_TRUE(stored.has_value()) << stored.error().message;

    const QDateTime moment{QDate{2026, 11, 11}, QTime{12, 34, 56}};
    const auto      pdfPath = suggestedStepExportPath(*m_settings, moment, QStringLiteral("pdf"));
    EXPECT_EQ(pdfPath.parent_path(), outputDirectory);
    EXPECT_EQ(pdfPath.filename().wstring(), L"GyanisScribe_教程_20261111_123456.pdf");

    const auto htmlPath = suggestedStepExportPath(*m_settings, moment, QStringLiteral("html"));
    EXPECT_EQ(htmlPath.parent_path(), outputDirectory);
    EXPECT_EQ(htmlPath.extension().wstring(), L".html");
}

/// 放弃后临时目录与步骤都没了，并发出一次 discardConfirmed
TEST_F(StepReviewWindow, DiscardCleansTemp)
{
    appendStep(QStringLiteral("第一步"));
    auto window = makeWindow();

    QSignalSpy confirmed{window.get(), &GuiStepReviewWindow::discardConfirmed};
    ASSERT_TRUE(confirmed.isValid());
    const auto temp = m_session->tempDirectory();
    ASSERT_FALSE(temp.empty());
    ASSERT_TRUE(std::filesystem::exists(temp));

    window->discardWithoutConfirmationForTesting();
    EXPECT_TRUE(m_session->tempDirectory().empty());
    EXPECT_EQ(m_session->count(), 0u);
    EXPECT_FALSE(std::filesystem::exists(temp));
    EXPECT_EQ(confirmed.count(), 1);
    EXPECT_EQ(window->result(), static_cast<int>(QDialog::Accepted));
}

/// 关闭确认选「否」时窗口留着、步骤与临时图都不动
TEST_F(StepReviewWindow, CloseDeclinedKeepsWindowAndTemp)
{
    appendStep(QStringLiteral("第一步"));
    appendStep(QStringLiteral("第二步"));
    auto window = makeWindow();
    showWithoutTouchingDesktop(window.get());

    int askedSteps = 0;
    window->setDiscardConfirmation(
            [&askedSteps](const int stepCount)
            {
                askedSteps = stepCount;
                return false;
            });
    QSignalSpy confirmed{window.get(), &GuiStepReviewWindow::discardConfirmed};
    ASSERT_TRUE(confirmed.isValid());
    const auto temp = m_session->tempDirectory();

    EXPECT_FALSE(window->close());
    EXPECT_EQ(askedSteps, 2);
    EXPECT_TRUE(window->isVisible()) << "拒绝放弃后窗口不该关";
    EXPECT_EQ(m_session->count(), 2u);
    EXPECT_TRUE(std::filesystem::exists(temp));
    EXPECT_EQ(confirmed.count(), 0);
}

/// 关闭确认选「是」时清理会话、发信号并以 Accepted 收场
TEST_F(StepReviewWindow, CloseAcceptedCleansAndConfirms)
{
    appendStep(QStringLiteral("第一步"));
    auto window = makeWindow();
    showWithoutTouchingDesktop(window.get());

    int askedSteps = 0;
    window->setDiscardConfirmation(
            [&askedSteps](const int stepCount)
            {
                askedSteps = stepCount;
                return true;
            });
    QSignalSpy confirmed{window.get(), &GuiStepReviewWindow::discardConfirmed};
    ASSERT_TRUE(confirmed.isValid());
    const auto temp = m_session->tempDirectory();

    EXPECT_TRUE(window->close());
    EXPECT_EQ(askedSteps, 1);
    EXPECT_EQ(confirmed.count(), 1);
    EXPECT_EQ(window->result(), static_cast<int>(QDialog::Accepted));
    EXPECT_EQ(m_session->count(), 0u);
    EXPECT_FALSE(std::filesystem::exists(temp));
}

/// Esc 与关闭走同一条确认路径：先拒绝再接受各试一次
TEST_F(StepReviewWindow, EscapeAsksTheSameConfirmation)
{
    appendStep(QStringLiteral("第一步"));
    auto window = makeWindow();
    showWithoutTouchingDesktop(window.get());

    int  askedSteps = 0;
    bool answer     = false;
    window->setDiscardConfirmation(
            [&askedSteps, &answer](int)
            {
                ++askedSteps;
                return answer;
            });
    QSignalSpy confirmed{window.get(), &GuiStepReviewWindow::discardConfirmed};
    ASSERT_TRUE(confirmed.isValid());

    QKeyEvent escape{QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier};
    QApplication::sendEvent(window.get(), &escape);
    EXPECT_EQ(askedSteps, 1);
    EXPECT_TRUE(window->isVisible()) << "拒绝放弃后 Esc 不该关窗";
    EXPECT_EQ(confirmed.count(), 0);

    answer = true;
    QKeyEvent acceptEscape{QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier};
    QApplication::sendEvent(window.get(), &acceptEscape);
    EXPECT_EQ(askedSteps, 2);
    EXPECT_EQ(confirmed.count(), 1);
    EXPECT_EQ(window->result(), static_cast<int>(QDialog::Accepted));
    EXPECT_EQ(m_session->count(), 0u);
}

/// 空会话没有可确认的内容：不弹确认，直接清理关闭
TEST_F(StepReviewWindow, CloseWithoutStepsSkipsConfirmation)
{
    auto window = makeWindow();
    showWithoutTouchingDesktop(window.get());

    int askedTimes = 0;
    window->setDiscardConfirmation(
            [&askedTimes](int)
            {
                ++askedTimes;
                return false;
            });
    QSignalSpy confirmed{window.get(), &GuiStepReviewWindow::discardConfirmed};
    ASSERT_TRUE(confirmed.isValid());
    const auto temp = m_session->tempDirectory();
    ASSERT_TRUE(std::filesystem::exists(temp));

    EXPECT_TRUE(window->close()) << "空会话关窗不该被确认拦住";
    EXPECT_EQ(askedTimes, 0) << "空会话不该弹确认";
    EXPECT_EQ(confirmed.count(), 1);
    EXPECT_EQ(window->result(), static_cast<int>(QDialog::Accepted));
    EXPECT_TRUE(m_session->tempDirectory().empty());
    EXPECT_FALSE(std::filesystem::exists(temp));
}

/// 空会话只能补步；一旦有步，删除、调序与两条导出跟着解禁
TEST_F(StepReviewWindow, ButtonsFollowStepCount)
{
    auto window = makeWindow();

    auto *addManual   = window->findChild<QPushButton *>(QStringLiteral("stepAddManual"));
    auto *remove      = window->findChild<QPushButton *>(QStringLiteral("stepDelete"));
    auto *moveUp      = window->findChild<QPushButton *>(QStringLiteral("stepMoveUp"));
    auto *moveDown    = window->findChild<QPushButton *>(QStringLiteral("stepMoveDown"));
    auto *exportHtml  = window->findChild<QPushButton *>(QStringLiteral("stepExportHtml"));
    auto *exportPdf   = window->findChild<QPushButton *>(QStringLiteral("stepExportPdf"));
    auto *description = window->findChild<QLineEdit *>(QStringLiteral("stepDescription"));
    auto *discard     = window->findChild<QPushButton *>(QStringLiteral("stepDiscard"));
    auto *status      = window->findChild<QLabel *>(QStringLiteral("stepStatus"));
    ASSERT_NE(addManual, nullptr);
    ASSERT_NE(remove, nullptr);
    ASSERT_NE(moveUp, nullptr);
    ASSERT_NE(moveDown, nullptr);
    ASSERT_NE(exportHtml, nullptr);
    ASSERT_NE(exportPdf, nullptr);
    ASSERT_NE(description, nullptr);
    ASSERT_NE(discard, nullptr);
    ASSERT_NE(status, nullptr);
    EXPECT_EQ(status->text(), window->statusText());

    EXPECT_TRUE(addManual->isEnabled()) << "空会话也要能补一步";
    EXPECT_FALSE(remove->isEnabled());
    EXPECT_FALSE(moveUp->isEnabled());
    EXPECT_FALSE(moveDown->isEnabled());
    EXPECT_FALSE(exportHtml->isEnabled());
    EXPECT_FALSE(exportPdf->isEnabled());
    EXPECT_FALSE(description->isEnabled());

    addManual->click();
    ASSERT_EQ(m_session->count(), 1u);
    EXPECT_TRUE(remove->isEnabled());
    EXPECT_FALSE(moveUp->isEnabled()) << "只有一步时上移没有去处";
    EXPECT_FALSE(moveDown->isEnabled()) << "只有一步时下移没有去处";
    EXPECT_TRUE(exportHtml->isEnabled());
    EXPECT_TRUE(exportPdf->isEnabled());
    EXPECT_TRUE(description->isEnabled());
}

/// 补步时审核窗先离开屏幕，抓完不论成败都恢复
TEST_F(StepReviewWindow, ManualStepHidesWindowAroundCapture)
{
    appendStep(QStringLiteral("已有的一步"));
    int                  captureCalls = 0;
    GuiStepReviewWindow *windowPtr    = nullptr;
    GuiStepReviewWindow  window{*m_session, *m_settings, [&captureCalls, &windowPtr]() -> Expected<QImage>
                                {
                                   ++captureCalls;
                                   EXPECT_FALSE(windowPtr->isVisible()) << "抓屏时审核窗还在屏幕上";
                                   QImage image{200, 100, QImage::Format_ARGB32_Premultiplied};
                                   image.fill(Qt::red);
                                   return image;
                                }};
    windowPtr = &window;
    showWithoutTouchingDesktop(&window);
    ASSERT_TRUE(window.isVisible());

    window.addManualStepForTesting();
    EXPECT_EQ(captureCalls, 1);
    EXPECT_TRUE(window.isVisible()) << "补步成功后审核窗没有恢复";
    EXPECT_EQ(m_session->count(), 2u);
}

/// 抓屏回调失败时窗口照样恢复，步数不变，原因原样进状态行
TEST_F(StepReviewWindow, ManualCaptureFailureLeavesStepsAndShowsReason)
{
    appendStep(QStringLiteral("已有的一步"));
    int                  captureCalls = 0;
    GuiStepReviewWindow *windowPtr    = nullptr;
    GuiStepReviewWindow  window{*m_session, *m_settings, [&captureCalls, &windowPtr]() -> Expected<QImage>
                                {
                                   ++captureCalls;
                                   EXPECT_FALSE(windowPtr->isVisible()) << "抓屏时审核窗还在屏幕上";
                                   return std::unexpected(Error{ErrorCode::ScreenUnavailable, "抓屏失败原因"});
                                }};
    windowPtr = &window;
    showWithoutTouchingDesktop(&window);

    window.addManualStepForTesting();
    EXPECT_EQ(captureCalls, 1);
    EXPECT_TRUE(window.isVisible()) << "抓屏失败后审核窗没有恢复";
    EXPECT_EQ(m_session->count(), 1u);
    EXPECT_TRUE(window.statusText().contains(QStringLiteral("抓屏失败原因"))) << window.statusText().toStdString();
}

/// 空会话直接导出也要给出中文原因，不能落出空文件
TEST_F(StepReviewWindow, ExportRejectsEmptySession)
{
    auto       window = makeWindow();
    const auto path   = std::filesystem::path{m_root->path().toStdWString()} / L"empty.pdf";

    window->exportPdf(path);
    window->waitForExportForTesting();
    const auto exported = window->lastExportResultForTesting();
    ASSERT_TRUE(exported.has_value());
    ASSERT_FALSE(exported->has_value());
    EXPECT_FALSE(exported->error().message.empty());
    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_FALSE(window->statusText().isEmpty());
}

/// 导出在后台线程执行，不阻塞 GUI：运行中第二个导出被忽略，按钮禁用，结束后恢复
TEST_F(StepReviewWindow, ExportsOnWorkerThreadAndRejectsConcurrentExport)
{
    appendStep(QStringLiteral("第一步"));
    auto window = makeWindow();
    ExportTestGate gate;
    QThread *workerThread = nullptr;
    window->setExportWorkerHookForTesting([&, gate]() {
        workerThread = QThread::currentThread();
        gate.enter();
    });

    auto *exportHtmlButton = window->findChild<QPushButton *>(QStringLiteral("stepExportHtml"));
    auto *exportPdfButton  = window->findChild<QPushButton *>(QStringLiteral("stepExportPdf"));
    ASSERT_NE(exportHtmlButton, nullptr);
    ASSERT_NE(exportPdfButton, nullptr);

    const auto htmlPath = std::filesystem::path{m_root->path().toStdWString()} / L"worker.html";
    const auto pdfPath  = std::filesystem::path{m_root->path().toStdWString()} / L"ignored.pdf";
    window->exportHtml(htmlPath);
    ASSERT_TRUE(window->isExportingForTesting());
    EXPECT_FALSE(exportHtmlButton->isEnabled());
    EXPECT_FALSE(exportPdfButton->isEnabled());
    EXPECT_EQ(gate.entered().wait_for(std::chrono::seconds(5)), std::future_status::ready) << "后台导出没有启动";
    EXPECT_NE(workerThread, QThread::currentThread()) << "导出不应在 GUI 线程执行";
    EXPECT_NE(workerThread, nullptr);
    EXPECT_FALSE(window->statusText().contains(QStringLiteral("已导出"))) << "导出尚未放行，状态行不该已写成功";

    // 上一次导出仍在进行：再次调用必须直接忽略，不能覆盖状态或并发写第二个文件
    const auto statusBefore = window->statusText();
    window->exportPdf(pdfPath);
    EXPECT_TRUE(window->isExportingForTesting());
    EXPECT_EQ(window->statusText(), statusBefore);

    gate.release();
    window->waitForExportForTesting();
    EXPECT_FALSE(window->isExportingForTesting());
    EXPECT_TRUE(exportHtmlButton->isEnabled());
    EXPECT_TRUE(exportPdfButton->isEnabled());
    ASSERT_TRUE(window->lastExportResultForTesting().has_value());
    ASSERT_TRUE(window->lastExportResultForTesting()->has_value()) << window->lastExportResultForTesting()->error().message;
    EXPECT_TRUE(std::filesystem::exists(htmlPath));
    EXPECT_FALSE(std::filesystem::exists(pdfPath)) << "并发期间被忽略的导出不应写出文件";
    EXPECT_TRUE(window->statusText().contains(QStringLiteral("HTML"))) << window->statusText().toStdString();
}

/// worker 抛异常时转成失败结果：旧目标原样保留，状态行显示原因，随后可继续导出
TEST_F(StepReviewWindow, WorkerExceptionIsReportedAndKeepsExistingFile)
{
    appendStep(QStringLiteral("第一步"));
    auto window = makeWindow();

    const auto htmlPath = std::filesystem::path{m_root->path().toStdWString()} / L"existing.html";
    {
        std::ofstream oldFile{htmlPath, std::ios::binary};
        oldFile << "OLD-HTML-MUST-SURVIVE";
    }
    window->setExportWorkerHookForTesting([] { throw std::runtime_error("worker exploded"); });
    window->exportHtml(htmlPath);
    window->waitForExportForTesting();

    EXPECT_FALSE(window->isExportingForTesting());
    const auto result = window->lastExportResultForTesting();
    ASSERT_TRUE(result.has_value());
    ASSERT_FALSE(result->has_value());
    EXPECT_EQ(result->error().code, ErrorCode::InternalError);
    EXPECT_TRUE(QString::fromStdString(result->error().message).contains(QStringLiteral("worker exploded")));
    EXPECT_TRUE(window->statusText().contains(QStringLiteral("worker exploded")));
    {
        std::ifstream oldFile{htmlPath, std::ios::binary};
        const std::string oldBytes{std::istreambuf_iterator<char>{oldFile}, std::istreambuf_iterator<char>{}};
        EXPECT_EQ(oldBytes, std::string{"OLD-HTML-MUST-SURVIVE"});
    }
    auto *exportPdfButton = window->findChild<QPushButton *>(QStringLiteral("stepExportPdf"));
    ASSERT_NE(exportPdfButton, nullptr);
    EXPECT_TRUE(exportPdfButton->isEnabled());

    window->setExportWorkerHookForTesting({});
    window->exportHtml(htmlPath);
    window->waitForExportForTesting();
    ASSERT_TRUE(window->lastExportResultForTesting().has_value());
    ASSERT_TRUE(window->lastExportResultForTesting()->has_value()) << window->lastExportResultForTesting()->error().message;
    ASSERT_TRUE(std::filesystem::file_size(htmlPath) > 23u);
}

/// 入队前异常必须完整回滚：不残留导出中状态，记录本次错误，按钮可用，随后原路径可正常导出
TEST_F(StepReviewWindow, ExportLaunchExceptionRollsBackAndCanRetry)
{
    appendStep(QStringLiteral("提交失败前就存在的步骤"));
    auto window = makeWindow();
    auto *htmlButton = window->findChild<QPushButton *>(QStringLiteral("stepExportHtml"));
    auto *pdfButton = window->findChild<QPushButton *>(QStringLiteral("stepExportPdf"));
    auto *description = window->findChild<QLineEdit *>(QStringLiteral("stepDescription"));
    ASSERT_NE(htmlButton, nullptr);
    ASSERT_NE(pdfButton, nullptr);
    ASSERT_NE(description, nullptr);
    const auto htmlPath = std::filesystem::path{m_root->path().toStdWString()} / L"launch-retry.html";
    const auto pdfPath = std::filesystem::path{m_root->path().toStdWString()} / L"launch-retry.pdf";
    {
        std::ofstream oldFile{htmlPath, std::ios::binary};
        oldFile << "OLD-HTML-BEFORE-LAUNCH-FAILURE";
    }
    window->setExportLaunchHookForTesting([] { throw std::runtime_error("launch allocation failed"); });
    window->exportHtml(htmlPath);

    EXPECT_FALSE(window->isExportingForTesting());
    EXPECT_TRUE(htmlButton->isEnabled());
    EXPECT_TRUE(pdfButton->isEnabled());
    EXPECT_TRUE(description->isEnabled());
    EXPECT_TRUE(window->statusText().contains(QStringLiteral("launch allocation failed"))) << window->statusText().toStdString();
    const auto failed = window->lastExportResultForTesting();
    ASSERT_TRUE(failed.has_value());
    ASSERT_FALSE(failed->has_value());
    EXPECT_EQ(failed->error().code, ErrorCode::InternalError);
    {
        std::ifstream oldFile{htmlPath, std::ios::binary};
        const std::string oldBytes{std::istreambuf_iterator<char>{oldFile}, std::istreambuf_iterator<char>{}};
        EXPECT_EQ(oldBytes, std::string{"OLD-HTML-BEFORE-LAUNCH-FAILURE"});
    }

    window->setExportLaunchHookForTesting({});
    window->exportPdf(pdfPath);
    ASSERT_TRUE(window->isExportingForTesting());
    window->waitForExportForTesting();
    ASSERT_TRUE(window->lastExportResultForTesting().has_value());
    ASSERT_TRUE(window->lastExportResultForTesting()->has_value()) << window->lastExportResultForTesting()->error().message;
    EXPECT_GT(std::filesystem::file_size(pdfPath), 2048u);
    EXPECT_TRUE(pdfButton->isEnabled());
    EXPECT_TRUE(window->statusText().contains(QStringLiteral("PDF")));
}

/// 启动前异常也可直接析构：没有遗留活动标记或虚假的等待对象，不挂死
TEST_F(StepReviewWindow, LaunchExceptionLeavesNothingToWaitForOnDestruction)
{
    appendStep(QStringLiteral("析构前回滚"));
    auto window = makeWindow();
    window->setExportLaunchHookForTesting([] { throw std::runtime_error("cannot enqueue export"); });
    const auto path = std::filesystem::path{m_root->path().toStdWString()} / L"never-started.pdf";
    window->exportPdf(path);
    EXPECT_FALSE(window->isExportingForTesting());
    EXPECT_FALSE(std::filesystem::exists(path));
    window.reset();
    EXPECT_FALSE(std::filesystem::exists(path));
}

/// 已入队但通知回接失败：保留原 worker 等待并结算真实产物，不误报失败；随后仍可导出，且不挂死
TEST_F(StepReviewWindow, ExportAttachExceptionSettlesOriginalWorkerAndCanRetry)
{
    appendStep(QStringLiteral("回接失败也必须写出的步骤"));
    auto window = makeWindow();
    auto *htmlButton = window->findChild<QPushButton *>(QStringLiteral("stepExportHtml"));
    auto *pdfButton = window->findChild<QPushButton *>(QStringLiteral("stepExportPdf"));
    ASSERT_NE(htmlButton, nullptr);
    ASSERT_NE(pdfButton, nullptr);

    ExportTestGate gate;
    std::atomic<bool> attachCalled{false};
    window->setExportWorkerHookForTesting([gate] { gate.enter(); });
    window->setExportAttachHookForTesting([&] {
        // 任务已入队但 worker 仍被栅栏挡住，窗口此刻必须已经持有它，且不能放行第二个导出。
        EXPECT_TRUE(window->isExportingForTesting());
        EXPECT_FALSE(htmlButton->isEnabled());
        EXPECT_FALSE(pdfButton->isEnabled());
        attachCalled = true;
        throw std::runtime_error("完成通知回接失败");
    });
    std::thread releaser{[gate] {
        if (gate.entered().wait_for(std::chrono::seconds(5)) == std::future_status::ready)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        gate.release();
    }};

    const auto htmlPath = std::filesystem::path{m_root->path().toStdWString()} / L"attach-failed.html";
    const auto pdfPath = std::filesystem::path{m_root->path().toStdWString()} / L"attach-retry.pdf";
    window->exportHtml(htmlPath);
    releaser.join();

    EXPECT_TRUE(attachCalled.load());
    EXPECT_FALSE(window->isExportingForTesting());
    EXPECT_TRUE(htmlButton->isEnabled());
    EXPECT_TRUE(pdfButton->isEnabled());
    ASSERT_TRUE(window->lastExportResultForTesting().has_value());
    ASSERT_TRUE(window->lastExportResultForTesting()->has_value()) << window->lastExportResultForTesting()->error().message;
    EXPECT_FALSE(window->statusText().contains(QStringLiteral("完成通知回接失败")));
    EXPECT_TRUE(window->statusText().contains(QStringLiteral("HTML"))) << window->statusText().toStdString();
    ASSERT_TRUE(std::filesystem::exists(htmlPath));
    EXPECT_GT(std::filesystem::file_size(htmlPath), 512u);

    window->setExportAttachHookForTesting({});
    window->setExportWorkerHookForTesting({});
    window->exportPdf(pdfPath);
    window->waitForExportForTesting();
    ASSERT_TRUE(window->lastExportResultForTesting().has_value());
    ASSERT_TRUE(window->lastExportResultForTesting()->has_value()) << window->lastExportResultForTesting()->error().message;
    EXPECT_GT(std::filesystem::file_size(pdfPath), 2048u);
    EXPECT_TRUE(pdfButton->isEnabled());
}


/// 后台导出挂起时所有改步骤的入口都被挡住：步骤表与界面不变，成功提示只对应提交时的快照
TEST_F(StepReviewWindow, ExportLocksEditsAndSuccessMatchesSubmittedSnapshot)
{
    appendStep(QStringLiteral("导出的第一步"));
    appendStep(QStringLiteral("导出的第二步"));
    auto window = makeWindow();
    ExportTestGate gate;
    QThread *prepareThread = nullptr;
    QThread *guiThread     = QThread::currentThread();
    window->setExportPrepareHookForTesting([&, gate](std::size_t position) {
        if (position == 0)
        {
            prepareThread = QThread::currentThread();
            gate.enter();
        }
    });

    auto *list        = window->findChild<QListWidget *>(QStringLiteral("stepList"));
    auto *description = window->findChild<QLineEdit *>(QStringLiteral("stepDescription"));
    auto *remove      = window->findChild<QPushButton *>(QStringLiteral("stepDelete"));
    auto *moveDown    = window->findChild<QPushButton *>(QStringLiteral("stepMoveDown"));
    auto *addManual   = window->findChild<QPushButton *>(QStringLiteral("stepAddManual"));
    auto *exportHtml  = window->findChild<QPushButton *>(QStringLiteral("stepExportHtml"));
    auto *exportPdf   = window->findChild<QPushButton *>(QStringLiteral("stepExportPdf"));
    ASSERT_NE(list, nullptr);
    ASSERT_NE(description, nullptr);
    ASSERT_NE(remove, nullptr);
    ASSERT_NE(moveDown, nullptr);
    ASSERT_NE(addManual, nullptr);
    ASSERT_NE(exportHtml, nullptr);
    ASSERT_NE(exportPdf, nullptr);

    // 先实际键入一段尚未 editingFinished 的编辑，确保导出的快照包含用户正在看的文字
    description->setText(QStringLiteral("最后一次提交"));
    ASSERT_TRUE(description->isEnabled());
    description->setCursorPosition(description->text().size());
    QTest::keyClicks(description, QStringLiteral("X"));
    ASSERT_EQ(description->text(), QStringLiteral("最后一次提交X")) << "前提没造出来：键入没有进编辑框";
    const auto htmlPath = std::filesystem::path{m_root->path().toStdWString()} / L"snapshot.html";
    window->exportHtml(htmlPath);
    const bool enteredPrepare = gate.entered().wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    if (!enteredPrepare)
    {
        gate.release();
    }
    ASSERT_TRUE(enteredPrepare) << "worker 没有进入读图准备";
    ASSERT_NE(prepareThread, nullptr);
    EXPECT_NE(prepareThread, guiThread) << "读图与标注准备不应在 GUI 线程";

    // 导出期间改步骤的控件全部禁用；即便程序化发完成信号或在禁用控件上敲键，也不得改动快照对应的会话
    EXPECT_FALSE(description->isEnabled());
    EXPECT_FALSE(remove->isEnabled());
    EXPECT_FALSE(moveDown->isEnabled());
    EXPECT_FALSE(addManual->isEnabled());
    EXPECT_FALSE(exportHtml->isEnabled());
    EXPECT_FALSE(exportPdf->isEnabled());
    QTest::keyClicks(description, QStringLiteral("Y"));
    description->editingFinished();
    remove->click();
    moveDown->click();
    addManual->click();
    exportPdf->click();
    EXPECT_EQ(m_session->count(), 2u);
    EXPECT_EQ(m_session->steps()[0].description, QStringLiteral("最后一次提交X")) << "导出前已提交的说明没进快照，或导出中被改到会话";
    EXPECT_EQ(m_session->steps()[1].description, QStringLiteral("导出的第二步"));
    EXPECT_EQ(list->count(), 2);
    EXPECT_TRUE(window->isExportingForTesting());

    gate.release();
    window->waitForExportForTesting();
    EXPECT_FALSE(window->isExportingForTesting());
    ASSERT_TRUE(window->lastExportResultForTesting().has_value());
    ASSERT_TRUE(window->lastExportResultForTesting()->has_value()) << window->lastExportResultForTesting()->error().message;
    EXPECT_TRUE(description->isEnabled());
    EXPECT_TRUE(remove->isEnabled());
    EXPECT_TRUE(moveDown->isEnabled());
    EXPECT_TRUE(addManual->isEnabled());
    EXPECT_TRUE(exportHtml->isEnabled());
    EXPECT_TRUE(exportPdf->isEnabled());
    EXPECT_EQ(description->text(), QStringLiteral("最后一次提交X"));

    // 导出文件与完成后界面上的步骤、说明一致；旧快照文字不会出现在结果里
    QFile file{QString::fromStdWString(htmlPath.wstring())};
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    const QString html = QString::fromUtf8(file.readAll());
    EXPECT_TRUE(html.contains(QStringLiteral("最后一次提交X")));
    EXPECT_TRUE(html.contains(QStringLiteral("导出的第二步")));
    EXPECT_FALSE(html.contains(QStringLiteral("导出的第一步")));
    EXPECT_TRUE(window->statusText().contains(QStringLiteral("HTML")));
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path{m_root->path().toStdWString()} / L"ignored.pdf"));

    // 导出结束后恢复编辑，再导出反映新的步骤集合，旧的成功提示不会被误当作新内容的导出结果
    window->setExportPrepareHookForTesting({});
    description->setText(QStringLiteral("完成后改的说明"));
    description->editingFinished();
    ASSERT_EQ(m_session->steps()[0].description, QStringLiteral("完成后改的说明"));
    const auto secondPath = std::filesystem::path{m_root->path().toStdWString()} / L"snapshot-again.html";
    window->exportHtml(secondPath);
    window->waitForExportForTesting();
    ASSERT_TRUE(window->lastExportResultForTesting().has_value());
    ASSERT_TRUE(window->lastExportResultForTesting()->has_value()) << window->lastExportResultForTesting()->error().message;
    QFile secondFile{QString::fromStdWString(secondPath.wstring())};
    ASSERT_TRUE(secondFile.open(QIODevice::ReadOnly));
    const QString secondHtml = QString::fromUtf8(secondFile.readAll());
    EXPECT_TRUE(secondHtml.contains(QStringLiteral("完成后改的说明")));
    EXPECT_FALSE(secondHtml.contains(QStringLiteral("最后一次提交X")));
    EXPECT_TRUE(window->statusText().contains(QStringLiteral("HTML")));
}

/// 准备阶段阻塞在工作线程读盘时 GUI 事件循环仍在转；计时给宽裕余量，只验证不被同步等待
TEST_F(StepReviewWindow, PrepareKeepsGuiEventLoopResponsive)
{
    appendStep(QStringLiteral("第一步"));
    auto window = makeWindow();
    ExportTestGate gate;
    QThread *prepareThread = nullptr;
    QThread *guiThread     = QThread::currentThread();
    window->setExportPrepareHookForTesting([&, gate](std::size_t) {
        prepareThread = QThread::currentThread();
        gate.enter();
    });

    const auto htmlPath = std::filesystem::path{m_root->path().toStdWString()} / L"responsive.html";
    // worker 阻塞时由 GUI 事件循环计时唤醒，再排空窗口事件：从真实 exportHtml 调用到定时器回调都在测
    QEventLoop loop;
    bool       timerFired = false;
    QElapsedTimer timer;
    timer.start();
    QTimer::singleShot(150, &loop, [&] {
        timerFired = true;
        loop.quit();
    });
    window->exportHtml(htmlPath);
    const bool enteredPrepare = gate.entered().wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    if (!enteredPrepare)
    {
        gate.release();
    }
    ASSERT_TRUE(enteredPrepare) << "worker 没有进入读图准备";
    EXPECT_NE(prepareThread, guiThread) << "读图准备钩子或标注不应在 GUI 线程";
    loop.exec();
    EXPECT_TRUE(timerFired);
    EXPECT_LT(timer.elapsed(), 1000) << "准备读图阶段阻塞了 GUI 事件循环";
    EXPECT_TRUE(window->isExportingForTesting());
    EXPECT_TRUE(window->statusText().contains(QStringLiteral("正在导出")));

    gate.release();
    window->waitForExportForTesting();
    ASSERT_TRUE(window->lastExportResultForTesting().has_value());
    ASSERT_TRUE(window->lastExportResultForTesting()->has_value()) << window->lastExportResultForTesting()->error().message;
    EXPECT_TRUE(std::filesystem::exists(htmlPath));
    EXPECT_FALSE(window->isExportingForTesting());
}

/// 放弃时若导出仍在进行，先等后台写完再删临时目录，不留下正在被读取的已删目录
TEST_F(StepReviewWindow, DiscardWaitsForRunningExportBeforeCleaningTempDirectory)
{
    appendStep(QStringLiteral("第一步"));
    auto window = makeWindow();
    const auto tempRoot = m_session->tempDirectory();
    ASSERT_FALSE(tempRoot.empty());
    ASSERT_TRUE(std::filesystem::exists(tempRoot));

    std::promise<void>       startedPromise;
    auto                     started = startedPromise.get_future();
    std::promise<void>       gatePromise;
    std::shared_future<void> gate = gatePromise.get_future().share();
    std::atomic<bool>        workerFinished{false};
    window->setExportWorkerHookForTesting([&]() {
        startedPromise.set_value();
        gate.wait();
    });

    QSignalSpy confirmed{window.get(), &GuiStepReviewWindow::discardConfirmed};
    const auto path = std::filesystem::path{m_root->path().toStdWString()} / L"discard.html";
    window->exportHtml(path);

    std::thread releaser{[&]() {
        started.wait();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        gatePromise.set_value();
    }};
    window->discardWithoutConfirmationForTesting();
    releaser.join();

    EXPECT_FALSE(window->isExportingForTesting());
    EXPECT_EQ(m_session->count(), 0u);
    EXPECT_FALSE(std::filesystem::exists(tempRoot));
    EXPECT_EQ(confirmed.count(), 1);
    EXPECT_TRUE(std::filesystem::exists(path)) << "放弃等待了导出但导出文件没有写完";
    EXPECT_GT(std::filesystem::file_size(path), 0u);
}

/// 窗口析构时导出仍在进行：安全等待后台结束，不访问已销毁对象、不删正在写的临时文件
TEST_F(StepReviewWindow, DestructionWaitsForRunningExportSafely)
{
    appendStep(QStringLiteral("第一步"));
    std::promise<void>       startedPromise;
    auto                     started = startedPromise.get_future();
    std::promise<void>       gatePromise;
    std::shared_future<void> gate = gatePromise.get_future().share();
    const auto               pdfPath = std::filesystem::path{m_root->path().toStdWString()} / L"destroyed.pdf";
    {
        auto window = makeWindow();
        window->setExportWorkerHookForTesting([&]() {
            startedPromise.set_value();
            gate.wait();
        });
        window->exportPdf(pdfPath);

        std::thread releaser{[&]() {
            started.wait();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            gatePromise.set_value();
        }};
        window.reset();
        releaser.join();
    }

    ASSERT_TRUE(std::filesystem::exists(pdfPath));
    EXPECT_GT(std::filesystem::file_size(pdfPath), 2048u);
    std::ifstream pdf{pdfPath, std::ios::binary};
    std::string header(4, ' ');
    pdf.read(header.data(), 4);
    EXPECT_EQ(header, "%PDF");
}

/// 调序、删除、补步都只挪动或新增受影响的行：已有行指针与已有图标复用，被删步骤的缓存被淘汰
TEST_F(StepReviewWindow, ReusesItemsAndIconsWhenReorderingDeletingAndAppending)
{
    appendStep(QStringLiteral("第一步"));
    appendStep(QStringLiteral("第二步"));
    auto window = makeWindow();

    auto *list     = window->findChild<QListWidget *>(QStringLiteral("stepList"));
    auto *moveDown = window->findChild<QPushButton *>(QStringLiteral("stepMoveDown"));
    auto *remove   = window->findChild<QPushButton *>(QStringLiteral("stepDelete"));
    auto *addManual = window->findChild<QPushButton *>(QStringLiteral("stepAddManual"));
    ASSERT_NE(list, nullptr);
    ASSERT_NE(moveDown, nullptr);
    ASSERT_NE(remove, nullptr);
    ASSERT_NE(addManual, nullptr);
    ASSERT_EQ(list->count(), 2);
    EXPECT_EQ(window->iconBuildCountForTesting(), 2) << "两行应各建一次图标";
    EXPECT_EQ(window->iconCacheSizeForTesting(), 2);

    QListWidgetItem *first  = list->item(0);
    QListWidgetItem *second = list->item(1);
    ASSERT_FALSE(first->icon().isNull());
    ASSERT_FALSE(second->icon().isNull());
    const qint64 firstIcon  = first->icon().cacheKey();
    const qint64 secondIcon = second->icon().cacheKey();
    ASSERT_NE(firstIcon, 0);
    ASSERT_NE(secondIcon, 0);
    ASSERT_NE(firstIcon, secondIcon);

    // 下移当前行：两行应互换位置，行对象与图标都不重建，文本按最终显示序号改写
    moveDown->click();
    ASSERT_EQ(m_session->count(), 2u);
    ASSERT_EQ(list->count(), 2);
    EXPECT_EQ(list->item(0), second) << "调序后第一行不是原来的第二个行对象";
    EXPECT_EQ(list->item(1), first) << "调序后第二行不是原来的第一个行对象";
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("1. 手动补充 · 第二步"));
    EXPECT_EQ(list->item(1)->text(), QStringLiteral("2. 手动补充 · 第一步"));
    EXPECT_EQ(list->currentRow(), 1);
    EXPECT_EQ(list->item(0)->icon().cacheKey(), secondIcon) << "调序不应重建或替换图标";
    EXPECT_EQ(list->item(1)->icon().cacheKey(), firstIcon) << "调序不应重建或替换图标";
    EXPECT_EQ(window->iconBuildCountForTesting(), 2) << "调序不应重建图标";
    EXPECT_EQ(window->iconCacheSizeForTesting(), 2);

    // 删除当前行（原第一步）：剩下的那一步 index 被 bumpIndices 改成 1，图标命中缓存、行对象保留
    remove->click();
    ASSERT_EQ(m_session->count(), 1u);
    ASSERT_EQ(m_session->steps()[0].description, QStringLiteral("第二步"));
    ASSERT_EQ(m_session->steps()[0].index, 1) << "前提没造出来：删除后剩余步骤的显示序号应被重排";
    ASSERT_EQ(list->count(), 1);
    EXPECT_EQ(list->item(0), second) << "删除别的行不应重建剩下的行";
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("1. 手动补充 · 第二步"));
    EXPECT_EQ(list->item(0)->icon().cacheKey(), secondIcon) << "显示序号变了不该让按身份的图标缓存失效";
    EXPECT_EQ(window->iconBuildCountForTesting(), 2) << "删除只应淘汰，不应重建剩余行图标";
    EXPECT_EQ(window->iconCacheSizeForTesting(), 1) << "被删步骤的图标仍留在缓存里";

    // 补一步：只为新增的那一步建一个图标，原有行对象与图标继续复用
    addManual->click();
    ASSERT_EQ(m_session->count(), 2u);
    ASSERT_EQ(list->count(), 2);
    EXPECT_EQ(list->item(0), second) << "补步不应重建已有行";
    EXPECT_EQ(list->item(0)->icon().cacheKey(), secondIcon);
    EXPECT_EQ(list->item(1)->text(), QStringLiteral("2. 手动补充"));
    EXPECT_EQ(list->currentRow(), 1);
    ASSERT_FALSE(list->item(1)->icon().isNull()) << "新增步骤没有缩略图图标";
    EXPECT_NE(list->item(1)->icon().cacheKey(), secondIcon);
    EXPECT_EQ(window->iconBuildCountForTesting(), 3) << "只该为新增的一步构建一次图标";
    EXPECT_EQ(window->iconCacheSizeForTesting(), 2);
}

/// 同一列表行换了缩略图：淘汰旧图标的缓存条目，只重建这一条的图标
TEST_F(StepReviewWindow, ReplacesIconCacheEntryWhenThumbnailChanges)
{
    appendStep(QStringLiteral("第一步"));
    auto window = makeWindow();

    auto *list = window->findChild<QListWidget *>(QStringLiteral("stepList"));
    ASSERT_NE(list, nullptr);
    ASSERT_EQ(list->count(), 1);
    ASSERT_EQ(window->iconBuildCountForTesting(), 1);
    ASSERT_EQ(window->iconCacheSizeForTesting(), 1);
    const qint64 oldIconKey = list->item(0)->icon().cacheKey();
    ASSERT_NE(oldIconKey, 0);

    QImage replacement{80, 45, QImage::Format_ARGB32_Premultiplied};
    replacement.fill(QColor{20, 160, 60});
    const auto attached = m_session->attachImage(0, replacement);
    ASSERT_TRUE(attached.has_value()) << attached.error().message;
    window->refresh();

    ASSERT_EQ(list->count(), 1);
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("1. 手动补充 · 第一步"));
    ASSERT_FALSE(list->item(0)->icon().isNull());
    EXPECT_NE(list->item(0)->icon().cacheKey(), oldIconKey) << "缩略图换了，列表图标还是旧的";
    EXPECT_EQ(window->iconBuildCountForTesting(), 2) << "同一缩略图身份应只建一次";
    EXPECT_EQ(window->iconCacheSizeForTesting(), 1) << "旧缩略图的缓存条目没有淘汰";

    // 内容没变的再次刷新完全命中缓存，不应再构建图标
    window->refresh();
    EXPECT_EQ(window->iconBuildCountForTesting(), 2);
    EXPECT_EQ(window->iconCacheSizeForTesting(), 1);
    ASSERT_EQ(list->count(), 1);
    EXPECT_FALSE(list->item(0)->icon().isNull());
}

/// 没有缩略图的步骤：调序与删除复用行对象、改写序号文本，且根本不构建图标
TEST_F(StepReviewWindow, ReordersRowsWithoutThumbnailsWithoutRebuildingIcons)
{
    const auto appendPlain = [this](const QString &description, const QString &windowTitle)
    {
        RecordedStep step;
        step.kind        = StepKind::Manual;
        step.at          = QDateTime::currentDateTime();
        step.description = description;
        step.windowTitle = windowTitle;
        const auto appended = m_session->append(step);
        ASSERT_TRUE(appended.has_value()) << appended.error().message;
    };
    appendPlain(QStringLiteral("无图第一步"), QStringLiteral("第一窗口"));
    appendPlain(QStringLiteral("无图第二步"), QStringLiteral("第二窗口"));
    auto window = makeWindow();

    auto *list     = window->findChild<QListWidget *>(QStringLiteral("stepList"));
    auto *moveDown = window->findChild<QPushButton *>(QStringLiteral("stepMoveDown"));
    auto *remove   = window->findChild<QPushButton *>(QStringLiteral("stepDelete"));
    ASSERT_NE(list, nullptr);
    ASSERT_NE(moveDown, nullptr);
    ASSERT_NE(remove, nullptr);
    ASSERT_EQ(list->count(), 2);
    QListWidgetItem *first  = list->item(0);
    QListWidgetItem *second = list->item(1);
    EXPECT_TRUE(first->icon().isNull());
    EXPECT_TRUE(second->icon().isNull());
    ASSERT_EQ(window->iconBuildCountForTesting(), 0) << "没有缩略图不该构建图标";
    ASSERT_EQ(window->iconCacheSizeForTesting(), 0);

    moveDown->click();
    ASSERT_EQ(m_session->count(), 2u);
    ASSERT_EQ(list->count(), 2);
    EXPECT_EQ(list->item(0), second);
    EXPECT_EQ(list->item(1), first);
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("1. 手动补充 · 无图第二步"));
    EXPECT_EQ(list->item(1)->text(), QStringLiteral("2. 手动补充 · 无图第一步"));
    EXPECT_EQ(list->item(0)->toolTip(), QStringLiteral("窗口：第二窗口"));
    EXPECT_TRUE(list->item(0)->icon().isNull());
    EXPECT_TRUE(list->item(1)->icon().isNull());
    EXPECT_EQ(window->iconBuildCountForTesting(), 0) << "调序不该为无图步骤建图标";
    EXPECT_EQ(window->iconCacheSizeForTesting(), 0);

    remove->click();
    ASSERT_EQ(m_session->count(), 1u);
    ASSERT_EQ(list->count(), 1);
    EXPECT_EQ(list->item(0), second);
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("1. 手动补充 · 无图第二步"));
    EXPECT_TRUE(list->item(0)->icon().isNull());
    EXPECT_EQ(window->iconBuildCountForTesting(), 0);
    EXPECT_EQ(window->iconCacheSizeForTesting(), 0);
}
