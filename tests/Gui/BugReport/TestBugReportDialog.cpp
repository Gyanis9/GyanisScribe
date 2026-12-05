// 报告窗用例：字段与开关驱动预览、检查中禁写、自动打码默认全选、
// 不可用时只存文字、预览按保存产物出链接而复制只带文字。

#include "Base/Text.h"
#include "Core/Annotation/AnnotationTool.h"
#include "Core/BugReport/BugReport.h"
#include "Core/Privacy/PiiTypes.h"
#include "Gui/BugReport/BugReportDialog.h"
#include "Gui/Privacy/PrivacyReviewDialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QDate>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFormLayout>
#include <QGuiApplication>
#include <QImage>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPushButton>
#include <QScreen>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QTime>
#include <QTimer>
#include <QTimeZone>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using GyanisScribe::Base::uiText;
using GyanisScribe::Core::BugReport::bugReportDialogInitialSize;
using GyanisScribe::Core::BugReport::BugReportEnvironment;
using GyanisScribe::Core::BugReport::RedactionState;
using GyanisScribe::Core::Privacy::PiiItem;
using GyanisScribe::Core::Privacy::PiiKind;
using GyanisScribe::Gui::BugReportDialog;
using GyanisScribe::Gui::PrivacyReviewDialog;

namespace
{
    std::unique_ptr<QApplication> application;

    class BugReportDialogFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestGuiBugReport";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }

        static QImage makeImage()
        {
            QImage image{QSize{200, 100}, QImage::Format_ARGB32_Premultiplied};
            for (int y = 0; y < image.height(); ++y)
            {
                auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
                for (int x = 0; x < image.width(); ++x)
                {
                    line[x] = qRgba((x * 9 + y * 5) % 256, (x * 3) % 256, (y * 7) % 256, 255);
                }
            }
            return image;
        }

        static BugReportEnvironment makeEnvironment()
        {
            BugReportEnvironment environment;
            environment.appName          = QStringLiteral("智录");
            environment.appVersion       = QStringLiteral("0.0.1");
            environment.osName           = QStringLiteral("Windows 11 Version 23H2");
            environment.osVersion        = QStringLiteral("10.0.26100");
            environment.architecture     = QStringLiteral("x86_64");
            environment.qtVersion        = QStringLiteral("6.12.0");
            environment.screenName       = QStringLiteral("DISPLAY2");
            environment.logicalSize      = QSize{200, 100};
            environment.physicalSize     = QSize{200, 100};
            environment.devicePixelRatio = 1.0;
            environment.capturedAt       = QDateTime{QDate{2026, 11, 12}, QTime{15, 30, 12}, QTimeZone::fromSecondsAheadOfUtc(8 * 3600)};
            environment.windowTitle      = QStringLiteral("机密窗口");
            environment.processName      = QStringLiteral("notepad.exe");
            return environment;
        }

        static std::unique_ptr<BugReportDialog> makeDialog()
        {
            return std::make_unique<BugReportDialog>(makeImage(), makeEnvironment(), std::filesystem::path{"C:/reports/report.md"});
        }

        static PiiItem makePhoneItem()
        {
            return PiiItem{PiiKind::Phone, QRect{40, 30, 80, 20}, QStringLiteral("138****8000")};
        }

        static PiiItem makeEmailItem()
        {
            return PiiItem{PiiKind::Email, QRect{40, 62, 100, 18}, QStringLiteral("a***@example.com")};
        }

        static void setText(BugReportDialog &dialog, const QString &objectName, const QString &text)
        {
            auto *edit = dialog.findChild<QLineEdit *>(objectName);
            ASSERT_NE(edit, nullptr) << objectName.toStdString();
            edit->setText(text);
        }

        static void setMultiline(BugReportDialog &dialog, const QString &objectName, const QString &text)
        {
            auto *edit = dialog.findChild<QTextEdit *>(objectName);
            ASSERT_NE(edit, nullptr) << objectName.toStdString();
            edit->setPlainText(text);
        }

        /// 系统剪贴板是进程外资源：别的程序短暂占用时写入会落空，读写都按有界重试
        static void setClipboardAndWait(const QString &text)
        {
            QElapsedTimer watch;
            watch.start();
            for (;;)
            {
                QGuiApplication::clipboard()->setText(text);
                if (QGuiApplication::clipboard()->text() == text || watch.elapsed() > 2'000)
                {
                    return;
                }
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            }
        }
    };

    /**
     * @brief 在模态审核窗的事件循环里驱动它
     * @param drive 拿到审核窗后要做的事
     * @param driven 驱动是否真的执行过：为假说明没找到审核窗，用例必须据此判红
     * @details 审核窗由 adjustRedactions() 里的 exec() 现建。兜底定时器走顶层面板的另一条查找路，
     *          并负责把没被驱动的窗取消掉，用例不会挂在模态循环里。
     */
    void driveReviewDialog(const std::function<void(PrivacyReviewDialog &)> &drive, bool &driven)
    {
        auto *fallback = new QTimer{qApp};
        fallback->setSingleShot(true);
        fallback->setInterval(3'000);
        QObject::connect(fallback, &QTimer::timeout, qApp,
                         [fallback]
                         {
                             // 驱动没找到窗时兜底把它取消：只认活动窗会一起落空，所以从顶层窗里找
                             for (auto *widget: QApplication::topLevelWidgets())
                             {
                                 if (auto *review = qobject_cast<PrivacyReviewDialog *>(widget); review != nullptr && review->isVisible())
                                 {
                                     review->reject();
                                     break;
                                 }
                             }
                             fallback->deleteLater();
                         });
        fallback->start();

        QTimer::singleShot(0, qApp,
                           [drive, &driven]
                           {
                               auto *review = qobject_cast<PrivacyReviewDialog *>(QApplication::activeModalWidget());
                               if (review == nullptr)
                               {
                                   return; // 兜底定时器会把它取消，driven 保持假
                               }
                               driven = true;
                               // 兜底不在这里停：驱动体里的断言早退时模态循环还开着，
                               // 停了就再没有第二只手去取消它；兜底自己会在 3 秒后收场
                               drive(*review);
                           });
    }

    /// 扫描线按 width*4 连续比对只对 32 位 ARGB 成立
    bool isArgb32(const QImage &image)
    {
        return image.format() == QImage::Format_ARGB32_Premultiplied || image.format() == QImage::Format_ARGB32;
    }

    /// 两张图逐像素是否相同
    bool sameImage(const QImage &left, const QImage &right)
    {
        if (!isArgb32(left) || !isArgb32(right))
        {
            return false;
        }
        if (left.size() != right.size())
        {
            return false;
        }
        for (int y = 0; y < left.height(); ++y)
        {
            if (std::memcmp(left.constScanLine(y), right.constScanLine(y), static_cast<std::size_t>(left.width()) * 4U) != 0)
            {
                return false;
            }
        }
        return true;
    }
} // namespace

TEST_F(BugReportDialogFixture, StartsPendingAndBlocksEveryWriteAction)
{
    auto  dialog = makeDialog();
    auto *copy   = dialog->findChild<QPushButton *>(QStringLiteral("bugReportCopy"));
    auto *save   = dialog->findChild<QPushButton *>(QStringLiteral("bugReportSave"));
    auto *adjust = dialog->findChild<QPushButton *>(QStringLiteral("bugReportAdjust"));
    ASSERT_NE(copy, nullptr);
    ASSERT_NE(save, nullptr);
    ASSERT_NE(adjust, nullptr);
    EXPECT_FALSE(copy->isEnabled());
    EXPECT_FALSE(save->isEnabled());
    EXPECT_FALSE(adjust->isEnabled());

    setClipboardAndWait(QStringLiteral("保持不变"));
    const auto copied = dialog->copyReport();
    EXPECT_FALSE(copied.has_value());
    EXPECT_TRUE(copied.error().message.find("正在检查") != std::string::npos);
    EXPECT_EQ(QGuiApplication::clipboard()->text(), QStringLiteral("保持不变"));
    EXPECT_FALSE(dialog->saveReport(std::filesystem::path{"C:/reports/report.md"}).has_value());
}

TEST_F(BugReportDialogFixture, FieldsAndTogglesDriveThePreviewText)
{
    auto dialog = makeDialog();
    setText(*dialog, QStringLiteral("bugReportTitle"), QStringLiteral("保存失败"));
    setMultiline(*dialog, QStringLiteral("bugReportSteps"), QStringLiteral("1. 打开记事本\n2. 按 Ctrl+S"));
    setMultiline(*dialog, QStringLiteral("bugReportExpected"), QStringLiteral("文件保存成功"));
    setMultiline(*dialog, QStringLiteral("bugReportActual"), QStringLiteral("弹窗提示路径无效"));
    setMultiline(*dialog, QStringLiteral("bugReportNotes"), QStringLiteral("复现三次"));

    auto *preview = dialog->findChild<QTextEdit *>(QStringLiteral("bugReportPreview"));
    ASSERT_NE(preview, nullptr);
    EXPECT_EQ(preview->toPlainText(), dialog->reportText());
    EXPECT_TRUE(dialog->reportText().startsWith(QStringLiteral("# 保存失败\n")));
    EXPECT_TRUE(dialog->reportText().contains(QStringLiteral("2. 按 Ctrl+S")));

    auto *systemToggle = dialog->findChild<QCheckBox *>(QStringLiteral("bugReportSystemToggle"));
    auto *windowToggle = dialog->findChild<QCheckBox *>(QStringLiteral("bugReportWindowToggle"));
    ASSERT_NE(systemToggle, nullptr);
    ASSERT_NE(windowToggle, nullptr);
    EXPECT_TRUE(systemToggle->isChecked());

    windowToggle->setChecked(false);
    EXPECT_FALSE(dialog->reportText().contains(QStringLiteral("机密窗口")));
    EXPECT_FALSE(dialog->reportText().contains(QStringLiteral("notepad.exe")));
    EXPECT_FALSE(dialog->reportText().contains(QStringLiteral("## 窗口")));

    systemToggle->setChecked(false);
    EXPECT_FALSE(dialog->reportText().contains(QStringLiteral("## 环境")));
    EXPECT_EQ(preview->toPlainText(), dialog->reportText());
}

TEST_F(BugReportDialogFixture, WindowTitleNeverBecomesTheDefaultTitle)
{
    auto dialog = makeDialog();
    EXPECT_TRUE(dialog->reportText().startsWith(QStringLiteral("# 截图问题反馈\n")));
    EXPECT_TRUE(dialog->reportText().contains(QStringLiteral("机密窗口"))) << "环境段仍应带窗口标题";
}

TEST_F(BugReportDialogFixture, ScanResultMasksAllHitsAndDoesNotLeakSamples)
{
    auto       dialog = makeDialog();
    const auto before = dialog->reportImageForTesting().copy();
    dialog->setScanResult({makePhoneItem()});

    EXPECT_EQ(dialog->redactionForTesting().state, RedactionState::Masked);
    EXPECT_EQ(dialog->redactionForTesting().maskedCount, 1);
    EXPECT_EQ(dialog->redactionForTesting().toolLabel, QStringLiteral("马赛克"));
    EXPECT_TRUE(dialog->reportText().contains(uiText("已对 1 处敏感信息打码（马赛克）")));
    EXPECT_FALSE(dialog->reportText().contains(QStringLiteral("138****8000")));
    EXPECT_FALSE(dialog->reportText().contains(QStringLiteral("手机号")));

    int changed = 0;
    for (int y = 28; y < 52; ++y)
    {
        for (int x = 38; x < 122; ++x)
        {
            if (before.pixel(x, y) != dialog->reportImageForTesting().pixel(x, y))
            {
                ++changed;
            }
        }
    }
    EXPECT_GT(changed, 0) << "自动打码没有改到命中框";
    EXPECT_EQ(before.pixel(5, 5), dialog->reportImageForTesting().pixel(5, 5)) << "框外被改了";

    auto *copy   = dialog->findChild<QPushButton *>(QStringLiteral("bugReportCopy"));
    auto *save   = dialog->findChild<QPushButton *>(QStringLiteral("bugReportSave"));
    auto *adjust = dialog->findChild<QPushButton *>(QStringLiteral("bugReportAdjust"));
    ASSERT_NE(copy, nullptr);
    ASSERT_NE(save, nullptr);
    ASSERT_NE(adjust, nullptr);
    EXPECT_TRUE(copy->isEnabled());
    EXPECT_TRUE(save->isEnabled());
    EXPECT_TRUE(adjust->isEnabled());
}

TEST_F(BugReportDialogFixture, PrivacyNoteAndToggleLabelsMatchTheCopyContract)
{
    auto dialog = makeDialog();

    auto *note = dialog->findChild<QLabel *>(QStringLiteral("bugReportPrivacyNote"));
    ASSERT_NE(note, nullptr) << "报告窗顶部缺少隐私说明";
    EXPECT_EQ(note->text(), uiText("只在本机生成，不会上传；自动打码只处理识别到的敏感信息，发送前请自行检查。"));

    auto *systemToggle = dialog->findChild<QCheckBox *>(QStringLiteral("bugReportSystemToggle"));
    auto *windowToggle = dialog->findChild<QCheckBox *>(QStringLiteral("bugReportWindowToggle"));
    ASSERT_NE(systemToggle, nullptr);
    ASSERT_NE(windowToggle, nullptr);
    EXPECT_EQ(systemToggle->text(), uiText("包含系统与环境信息"));
    EXPECT_EQ(systemToggle->accessibleName(), uiText("包含系统与环境信息"));
    EXPECT_EQ(windowToggle->text(), uiText("包含前台窗口信息"));
    EXPECT_EQ(windowToggle->accessibleName(), uiText("包含前台窗口信息"));
}

TEST_F(BugReportDialogFixture, EmptyScanResultMeansNoHitsAndSavesBothFiles)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto dialog = makeDialog();
    dialog->setScanResult({});
    EXPECT_EQ(dialog->redactionForTesting().state, RedactionState::NoHits);
    EXPECT_TRUE(dialog->reportText().contains(uiText("未检出可打码的敏感信息")));

    const auto chosen = std::filesystem::path{directory.path().toStdWString()} / "my report";
    ASSERT_TRUE(dialog->saveReport(chosen).has_value());

    auto markdownPath = chosen;
    markdownPath.replace_extension(L".md");
    auto pngPath = chosen;
    pngPath.replace_extension(L".png");
    EXPECT_TRUE(std::filesystem::exists(markdownPath));
    EXPECT_TRUE(std::filesystem::exists(pngPath));

    QFile markdown{QString::fromStdWString(markdownPath.wstring())};
    ASSERT_TRUE(markdown.open(QIODevice::ReadOnly));
    const auto text = QString::fromUtf8(markdown.readAll());
    EXPECT_TRUE(text.contains(QStringLiteral("![截图](<my report.png>)")));
    EXPECT_TRUE(text.contains(uiText("未检出可打码的敏感信息")));
}

TEST_F(BugReportDialogFixture, UnavailableScanSavesTextOnlyAndNeverAnImage)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto dialog = makeDialog();
    dialog->setScanUnavailable(QStringLiteral("本机没有可用的文字识别后端"));

    EXPECT_EQ(dialog->redactionForTesting().state, RedactionState::Unavailable);
    EXPECT_TRUE(dialog->reportText().contains(uiText("不可用（本机没有可用的文字识别后端）")));
    EXPECT_TRUE(dialog->reportText().contains(uiText("本次不保存截图")));

    const auto chosen = std::filesystem::path{directory.path().toStdWString()} / "report.md";
    ASSERT_TRUE(dialog->saveReport(chosen).has_value());
    EXPECT_TRUE(std::filesystem::exists(chosen));
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path{directory.path().toStdWString()} / "report.png")) << "自动打码不可用时仍落了截图";

    QFile markdown{QString::fromStdWString(chosen.wstring())};
    ASSERT_TRUE(markdown.open(QIODevice::ReadOnly));
    const auto text = QString::fromUtf8(markdown.readAll());
    EXPECT_FALSE(text.contains(QStringLiteral("![截图]")));
    EXPECT_TRUE(text.contains(uiText("截图：未附带（本段只含文字）。")));
}

/**
 * @brief 钉住预览展示「现在保存会得到什么」，复制仍是纯文字
 * @details 预览是给用户核对产物用的：会落图的两档要带图片链接；剪贴板里只放文字，
 *          两边因此允许不同文，这也正是复制按钮提示语不许再写「预览里的」的原因。
 */
TEST_F(BugReportDialogFixture, PreviewShowsTheSavedShapeWhileCopyStaysTextOnly)
{
    auto  dialog  = makeDialog();
    auto *preview = dialog->findChild<QTextEdit *>(QStringLiteral("bugReportPreview"));
    ASSERT_NE(preview, nullptr);

    // 检查中：两侧同文，都不带图
    EXPECT_EQ(preview->toPlainText(), dialog->reportText());
    EXPECT_TRUE(preview->toPlainText().contains(uiText("截图：未附带（本段只含文字）。")));

    // 没检出：保存会带原图，预览要显示链接
    dialog->setScanResult({});
    EXPECT_TRUE(preview->toPlainText().contains(QStringLiteral("![截图](<report.png>)"))) << "预览没按保存产物出图片链接";
    EXPECT_FALSE(preview->toPlainText().contains(uiText("截图：未附带（本段只含文字）。"))) << "预览还在说没带截图";
    EXPECT_TRUE(dialog->reportText().contains(uiText("截图：未附带（本段只含文字）。"))) << "复制用的文字不该带上截图";

    // 已打码同样会落图
    dialog->setScanResult({makePhoneItem()});
    EXPECT_TRUE(preview->toPlainText().contains(QStringLiteral("![截图](<report.png>)")));

    // 系统剪贴板是进程外资源：别的程序短暂占用时那一次写入会落空，用户的做法就是再按一次
    QString       copied;
    QElapsedTimer watch;
    watch.start();
    do
    {
        EXPECT_TRUE(dialog->copyReport().has_value());
        copied = QGuiApplication::clipboard()->text();
        if (copied == dialog->reportText())
        {
            break;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    } while (watch.elapsed() < 2'000);
    ASSERT_TRUE(dialog->statusText().contains(QStringLiteral("已复制"))) << "复制成功没有反馈";
    EXPECT_EQ(copied, dialog->reportText());
    EXPECT_FALSE(copied.contains(QStringLiteral("![截图]"))) << "剪贴板里出现了图片链接";

    auto *copy = dialog->findChild<QPushButton *>(QStringLiteral("bugReportCopy"));
    ASSERT_NE(copy, nullptr);
    EXPECT_EQ(copy->toolTip(), uiText("把报告文字复制到剪贴板；只含文字，不含截图。")) << "复制提示还在暗示两者同文";
}

TEST_F(BugReportDialogFixture, MaskedSaveWritesTheRedactedPngAndLinksIt)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto       dialog = makeDialog();
    const auto before = dialog->reportImageForTesting().copy();
    dialog->setScanResult({makePhoneItem()});
    ASSERT_EQ(dialog->redactionForTesting().state, RedactionState::Masked);

    const auto base = std::filesystem::path{directory.path().toStdWString()} / "masked";
    ASSERT_TRUE(dialog->saveReport(base).has_value());

    auto pngPath = base;
    pngPath.replace_extension(L".png");
    const QImage saved{QString::fromStdWString(pngPath.wstring())};
    ASSERT_FALSE(saved.isNull()) << "保存的 PNG 读不回来";
    EXPECT_EQ(saved.size(), before.size());

    // 命中框在 40..120 × 30..50；中心这点写的是 m_originalImage 时会与原图逐像素相同
    EXPECT_NE(saved.pixel(80, 40), before.pixel(80, 40)) << "保存的 PNG 没带上自动打码";
    EXPECT_EQ(saved.pixel(190, 95), before.pixel(190, 95)) << "框外的像素被改了";

    auto markdownPath = base;
    markdownPath.replace_extension(L".md");
    QFile markdown{QString::fromStdWString(markdownPath.wstring())};
    ASSERT_TRUE(markdown.open(QIODevice::ReadOnly));
    const auto text = QString::fromUtf8(markdown.readAll());
    EXPECT_TRUE(text.contains(QStringLiteral("![截图](<masked.png>)")));
}

TEST_F(BugReportDialogFixture, RefusesToOverwriteAnExistingSiblingPng)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto root = std::filesystem::path{directory.path().toStdWString()};

    auto pngPath = root / "report";
    pngPath.replace_extension(L".png");
    const QByteArray sentinel{"旧图占位"};
    {
        QFile png{QString::fromStdWString(pngPath.wstring())};
        ASSERT_TRUE(png.open(QIODevice::WriteOnly));
        ASSERT_EQ(png.write(sentinel), sentinel.size());
    }

    auto dialog = makeDialog();
    dialog->setScanResult({});
    const auto saved = dialog->saveReport(root / "report");

    ASSERT_FALSE(saved.has_value());
    EXPECT_NE(saved.error().message.find("同名图片已存在"), std::string::npos) << saved.error().message;
    EXPECT_FALSE(std::filesystem::exists(root / "report.md")) << "保存失败却留下了报告";
    EXPECT_TRUE(dialog->statusText().contains(QStringLiteral("同名图片已存在")));

    QFile png{QString::fromStdWString(pngPath.wstring())};
    ASSERT_TRUE(png.open(QIODevice::ReadOnly));
    EXPECT_EQ(png.readAll(), sentinel) << "拒绝保存却改动了盘上的旧图";
}

TEST_F(BugReportDialogFixture, SavedPathGetsMarkdownAndPngSiblings)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto dialog = makeDialog();
    dialog->setScanResult({});
    const auto base = std::filesystem::path{directory.path().toStdWString()} / "report";
    ASSERT_TRUE(dialog->saveReport(base).has_value());
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path{directory.path().toStdWString()} / "report.md"));
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path{directory.path().toStdWString()} / "report.png"));
}

/**
 * @brief 钉住对话框显示后的有效尺寸走夹取函数：不是硬编码的 1000×760
 * @details 夹取逻辑本身由 TestCoreBugReport 的表驱动用例钉住；这里钉的是「构造函数真的按当前屏幕算」。
 *          尺寸要在显示之后读：Qt 只对已显示的窗口应用版面最小尺寸，未显示的窗读到的只是 resize 的原值。
 */
TEST_F(BugReportDialogFixture, InitialSizeFollowsTheScreenAvailableArea)
{
    auto dialog = makeDialog();
    dialog->setAttribute(Qt::WA_DontShowOnScreen);
    dialog->show();
    QApplication::processEvents();
    ASSERT_TRUE(dialog->layout()->activate());

    const auto *screen = dialog->screen();
    ASSERT_NE(screen, nullptr);
    const auto available = screen->availableGeometry().size();
    const auto artwork   = dialog->minimumSizeHint();
    EXPECT_EQ(dialog->size(), bugReportDialogInitialSize(available).expandedTo(artwork)) << "初始尺寸没按当前屏幕的可用区域夹取";
    // 窗体的实际最小尺寸是版面最小尺寸（左预览与报告预览的下限决定），可用区域比它小时窗仍会超出屏外；
    // 这是版面设计的既有约束，不在本次夹取里
    if (available.width() >= artwork.width() && available.height() >= artwork.height())
    {
        EXPECT_LE(dialog->width(), available.width());
        EXPECT_LE(dialog->height(), available.height());
    } else
    {
        // 可用区域装不下版面最小尺寸：窗会超出屏外，这是版面设计的既有约束
        EXPECT_TRUE(dialog->width() > available.width() || dialog->height() > available.height()) << "可用区域装不下版面最小尺寸，窗却没有超出屏外";
    }
}

/**
 * @brief 钉住「调整打码」在左列、压在打码状态行下、位于 Markdown 预览之上
 * @details 判据用纵向次序而不是父对象：所有控件都直接挂在对话框上，只有坐标能分清它在哪一栏。
 */
TEST_F(BugReportDialogFixture, AdjustButtonSitsInTheLeftColumnUnderTheStatus)
{
    auto dialog = makeDialog();
    dialog->setAttribute(Qt::WA_DontShowOnScreen);
    dialog->show();
    QApplication::processEvents();
    ASSERT_TRUE(dialog->layout()->activate());

    auto *imagePreview    = dialog->findChild<QLabel *>(QStringLiteral("bugReportPreviewImage"));
    auto *redactionStatus = dialog->findChild<QLabel *>(QStringLiteral("bugReportRedactionStatus"));
    auto *markdownPreview = dialog->findChild<QTextEdit *>(QStringLiteral("bugReportPreview"));
    auto *adjust          = dialog->findChild<QPushButton *>(QStringLiteral("bugReportAdjust"));
    auto *copy            = dialog->findChild<QPushButton *>(QStringLiteral("bugReportCopy"));
    ASSERT_NE(imagePreview, nullptr);
    ASSERT_NE(redactionStatus, nullptr);
    ASSERT_NE(markdownPreview, nullptr);
    ASSERT_NE(adjust, nullptr);
    ASSERT_NE(copy, nullptr);

    EXPECT_GT(adjust->geometry().top(), imagePreview->geometry().bottom()) << "调整打码没在预览图下方";
    EXPECT_GE(adjust->geometry().top(), redactionStatus->geometry().bottom()) << "调整打码没压在打码状态行下面";
    EXPECT_LT(adjust->geometry().top(), markdownPreview->geometry().top()) << "调整打码落进了底部动作行";
    EXPECT_GT(copy->geometry().top(), markdownPreview->geometry().bottom()) << "复制按钮仍在底部动作行";
}

/**
 * @brief 钉住右栏五个字段共用同一条左缘与右缘，标签列统一左对齐
 * @details 「标题」是行编辑，其余四个是多行文本区，两者由不同自绘类铺底；只要表单的字段增长策略
 *          一松，标题就会缩成自己 sizeHint 的宽度，右栏看上去就参差了。标签列右对齐时短标签
 *          贴着字段右缘、左缘随字数参差，整列看着是斜的，所以这里连对齐方式一起钉住。
 */
TEST_F(BugReportDialogFixture, FieldsShareOneColumnAndLabelsAlignLeft)
{
    auto dialog = makeDialog();
    dialog->setAttribute(Qt::WA_DontShowOnScreen);
    dialog->show();
    QApplication::processEvents();
    ASSERT_TRUE(dialog->layout()->activate());

    auto *form = dialog->findChild<QFormLayout *>();
    ASSERT_NE(form, nullptr) << "没找到右栏的表单布局";
    EXPECT_EQ(form->labelAlignment() & Qt::AlignHorizontal_Mask, Qt::AlignLeft) << "标签列又回到右对齐";
    EXPECT_EQ(form->fieldGrowthPolicy(), QFormLayout::AllNonFixedFieldsGrow) << "字段不再拉满可用宽度";

    const auto field = [&dialog](const char *name)
    {
        QWidget *widget = dialog->findChild<QWidget *>(QString::fromLatin1(name));
        EXPECT_NE(widget, nullptr) << name;
        return widget;
    };
    const auto *reference = field("bugReportTitle");
    ASSERT_NE(reference, nullptr);
    const QRect first = reference->geometry();
    for (const char *name: {"bugReportSteps", "bugReportExpected", "bugReportActual", "bugReportNotes"})
    {
        const auto *other = field(name);
        ASSERT_NE(other, nullptr);
        EXPECT_EQ(other->geometry().left(), first.left()) << name << " 左缘没跟标题对齐";
        EXPECT_EQ(other->geometry().width(), first.width()) << name << " 宽度没跟标题一致";
    }
}

/**
 * @brief 钉住重新发起检查会清掉上一次的复制/保存状态
 * @details 状态行说的是「上一次操作的结果」：新的一轮检查还没落地时，它挂着的旧读数会让人以为本轮已经存过。
 */
TEST_F(BugReportDialogFixture, RestartingAScanClearsThePreviousActionStatus)
{
    auto dialog = makeDialog();
    dialog->setScanResult({});
    ASSERT_TRUE(dialog->copyReport().has_value()) << "前提：先留下一条操作状态";
    ASSERT_FALSE(dialog->statusText().isEmpty()) << "前提：状态行确实写上了字";

    dialog->setScanRunning();
    EXPECT_TRUE(dialog->statusText().isEmpty()) << "重扫开始了，上一次的复制状态还挂在状态行上";
    EXPECT_EQ(dialog->redactionForTesting().state, RedactionState::Pending);
}

/**
 * @brief 钉住预览里的图片文件名走与保存相同的路径换算
 * @details 建议路径是 .markdown 时保存会落 .md 与 .png，预览里的链接必须同名，否则用户对不上文件。
 */
TEST_F(BugReportDialogFixture, PreviewImageNameFollowsTheSuggestedPath)
{
    auto dialog = std::make_unique<BugReportDialog>(makeImage(), makeEnvironment(), std::filesystem::path{std::wstring{L"D:/reports/崩溃现场.markdown"}});
    dialog->setScanResult({});
    auto *preview = dialog->findChild<QTextEdit *>(QStringLiteral("bugReportPreview"));
    ASSERT_NE(preview, nullptr);
    EXPECT_TRUE(preview->toPlainText().contains(QStringLiteral("![截图](<崩溃现场.png>)"))) << "预览里的文件名没走与保存相同的路径换算";
}

/**
 * @brief 钉住报告写失败时回收本次刚写的截图
 * @details 把 .md 目标做成同名目录逼 QSaveFile 失败：盘上不许留下没有正文的孤立 PNG。
 */
TEST_F(BugReportDialogFixture, MarkdownWriteFailureRemovesThePngItJustWrote)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto root = std::filesystem::path{directory.path().toStdWString()};
    ASSERT_TRUE(std::filesystem::create_directory(root / "report.md")) << "前提：同名目录要建得出来";

    auto dialog = makeDialog();
    dialog->setScanResult({}); // NoHits：保存会先落 PNG 再写 .md
    const auto saved = dialog->saveReport(root / "report");

    ASSERT_FALSE(saved.has_value()) << "报告写不进去却报了成功";
    EXPECT_NE(saved.error().message.find("无法写入"), std::string::npos) << saved.error().message;
    EXPECT_FALSE(std::filesystem::exists(root / "report.png")) << "报告写失败却把刚写的截图留在盘上";
    EXPECT_TRUE(std::filesystem::is_directory(root / "report.md")) << "前提：同名目录不该被保存改写";
    EXPECT_TRUE(dialog->statusText().contains(QStringLiteral("无法写入"))) << "失败原因没落到状态行";
}

/**
 * @brief 钉住调整打码的完整链路：模态审核窗里改勾选与工具，确认后预览与计数一起更新
 */
TEST_F(BugReportDialogFixture, AdjustRedactionsAppliesTheNewSelectionAndTool)
{
    auto dialog = makeDialog();
    dialog->setScanResult({makePhoneItem(), makeEmailItem()});
    ASSERT_EQ(dialog->redactionForTesting().maskedCount, 2);
    ASSERT_EQ(dialog->redactionForTesting().toolLabel, QStringLiteral("马赛克"));
    const auto original = dialog->reportImageForTesting().copy();

    bool driven = false;
    driveReviewDialog(
            [](PrivacyReviewDialog &review)
            {
                auto *list  = review.findChild<QListWidget *>(QStringLiteral("privacyList"));
                auto *style = review.findChild<QComboBox *>(QStringLiteral("privacyStyle"));
                auto *apply = review.findChild<QPushButton *>(QStringLiteral("privacyApply"));
                ASSERT_NE(list, nullptr);
                ASSERT_NE(style, nullptr);
                ASSERT_NE(apply, nullptr);
                ASSERT_NE(list->item(1), nullptr);
                EXPECT_TRUE(list->item(1)->text().contains(QStringLiteral("邮箱"))) << "前提：第 1 行是邮箱项";
                list->item(1)->setCheckState(Qt::Unchecked);
                style->setCurrentIndex(1);
                apply->click();
            },
            driven);
    dialog->adjustRedactions();
    ASSERT_TRUE(driven) << "模态审核窗没有被驱动，这一条的判据不成立";

    EXPECT_EQ(dialog->redactionForTesting().state, RedactionState::Masked);
    EXPECT_EQ(dialog->redactionForTesting().maskedCount, 1) << "取消勾选的那一项仍被打码";
    EXPECT_EQ(dialog->redactionForTesting().toolLabel, QStringLiteral("高斯模糊"));
    EXPECT_TRUE(dialog->reportText().contains(uiText("已对 1 处敏感信息打码（高斯模糊）"))) << "报告摘要没跟着新选择走";
    EXPECT_NE(dialog->reportImageForTesting().pixel(80, 40), original.pixel(80, 40)) << "留下的那一项没有按新方式重渲染";
}

/**
 * @brief 钉住取消审核窗后打码状态与截图原样不动
 */
TEST_F(BugReportDialogFixture, CancellingTheReviewKeepsTheCurrentRedaction)
{
    auto dialog = makeDialog();
    dialog->setScanResult({makePhoneItem(), makeEmailItem()});
    ASSERT_EQ(dialog->redactionForTesting().state, RedactionState::Masked) << "前提：调整入口只在已打码时进模态循环";
    const auto before = dialog->reportImageForTesting().copy();

    bool driven = false;
    driveReviewDialog(
            [](PrivacyReviewDialog &review)
            {
                auto *style  = review.findChild<QComboBox *>(QStringLiteral("privacyStyle"));
                auto *cancel = review.findChild<QPushButton *>(QStringLiteral("privacyCancel"));
                ASSERT_NE(style, nullptr);
                ASSERT_NE(cancel, nullptr);
                ASSERT_EQ(review.selectedRows().size(), 2U) << "前提：两行都还勾着，取消后才没有别的路可走";
                style->setCurrentIndex(1);
                cancel->click();
            },
            driven);
    dialog->adjustRedactions();
    ASSERT_TRUE(driven) << "模态审核窗没有被驱动，这一条的判据不成立";

    EXPECT_EQ(dialog->redactionForTesting().state, RedactionState::Masked);
    EXPECT_EQ(dialog->redactionForTesting().maskedCount, 2);
    EXPECT_EQ(dialog->redactionForTesting().toolLabel, QStringLiteral("马赛克"));
    EXPECT_TRUE(sameImage(before, dialog->reportImageForTesting())) << "取消之后截图被重渲染了";
}

/**
 * @brief 钉住空勾选被接受时不动打码状态
 * @details 应用按钮在空勾选时是灰的，这里直接 accept() 模拟「守卫拿到的输入」，
 *          钉住 adjustRedactions 自己的空行号守卫。
 */
TEST_F(BugReportDialogFixture, ApplyingAnEmptySelectionLeavesTheRedactionAlone)
{
    auto dialog = makeDialog();
    dialog->setScanResult({makePhoneItem(), makeEmailItem()});
    ASSERT_EQ(dialog->redactionForTesting().state, RedactionState::Masked) << "前提：调整入口只在已打码时进模态循环";
    const auto before = dialog->reportImageForTesting().copy();

    bool driven = false;
    driveReviewDialog(
            [](PrivacyReviewDialog &review)
            {
                auto *selectNone = review.findChild<QPushButton *>(QStringLiteral("privacySelectNone"));
                ASSERT_NE(selectNone, nullptr);
                selectNone->click();
                ASSERT_TRUE(review.selectedRows().empty()) << "前提：一项都没勾";
                review.accept();
            },
            driven);
    dialog->adjustRedactions();
    ASSERT_TRUE(driven) << "模态审核窗没有被驱动，这一条的判据不成立";

    EXPECT_EQ(dialog->redactionForTesting().state, RedactionState::Masked) << "空勾选把打码状态改掉了";
    EXPECT_EQ(dialog->redactionForTesting().maskedCount, 2);
    EXPECT_TRUE(sameImage(before, dialog->reportImageForTesting())) << "空勾选把截图重渲染了";
}
