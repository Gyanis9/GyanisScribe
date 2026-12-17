// 确认框的用例：默认动作必须是取消、Esc 与取消同解、破坏性动作铺 danger 色、告知形态只有一枚按钮。

#include "Gui/Controls/Button.h"
#include "Gui/Controls/MessageDialog.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/SquircleStyle.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QColor>
#include <QDialog>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QPalette>
#include <QPushButton>
#include <QTimer>
#include <QWidget>

#include <memory>

namespace
{
    std::unique_ptr<QApplication> application;

    class MessageDialogEnvironment : public ::testing::Environment
    {
    public:
        void SetUp() override
        {
            // 像素判据按逻辑像素取样，真机缩放会让同一个采样点落到别处
            qputenv("QT_SCALE_FACTOR", "1");
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestControlsChrome";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
            GyanisScribe::Gui::SquircleStyle::install();
        }

        void TearDown() override
        {
            application.reset();
        }
    };

    [[maybe_unused]] ::testing::Environment *const environment = ::testing::AddGlobalTestEnvironment(new MessageDialogEnvironment);

    GyanisScribe::Gui::MessageDialogRequest makeRequest(const bool destructive)
    {
        return GyanisScribe::Gui::MessageDialogRequest{.title       = QStringLiteral("删除模板"),
                                                       .body        = QStringLiteral("确定删除当前选中的自定义模板吗？删除后无法恢复。"),
                                                       .confirmText = QStringLiteral("删除"),
                                                       .cancelText  = QStringLiteral("取消"),
                                                       .destructive = destructive};
    }
} // namespace

TEST(MessageDialog, CancelIsTheDefaultAndBodyIsPlainText)
{
    GyanisScribe::Gui::MessageDialog dialog{makeRequest(true)};
    EXPECT_EQ(dialog.windowTitle(), QStringLiteral("删除模板"));

    auto *body    = dialog.findChild<QLabel *>(QStringLiteral("messageDialogBody"));
    auto *confirm = dialog.findChild<QPushButton *>(QStringLiteral("messageDialogConfirm"));
    auto *cancel  = dialog.findChild<QPushButton *>(QStringLiteral("messageDialogCancel"));
    ASSERT_NE(body, nullptr) << "正文要以 messageDialogBody 命名供用例核对";
    ASSERT_NE(confirm, nullptr);
    ASSERT_NE(cancel, nullptr);

    EXPECT_EQ(body->text(), QStringLiteral("确定删除当前选中的自定义模板吗？删除后无法恢复。"));
    EXPECT_EQ(body->textFormat(), Qt::PlainText) << "带尖括号的模板名不该被当成富文本";
    EXPECT_EQ(confirm->text(), QStringLiteral("删除"));
    EXPECT_EQ(cancel->text(), QStringLiteral("取消"));
    EXPECT_TRUE(cancel->isDefault()) << "回车会落到删除上";
    EXPECT_FALSE(confirm->isDefault());
}

TEST(MessageDialog, EscapeRejectsAndConfirmAccepts)
{
    GyanisScribe::Gui::MessageDialog dialog{makeRequest(false)};
    auto                           *confirm = dialog.findChild<QPushButton *>(QStringLiteral("messageDialogConfirm"));
    ASSERT_NE(confirm, nullptr);

    // 构造完 result() 本来就是 Rejected；先置成 Accepted，Esc 在没人接的情况下才不会被误判成通过
    dialog.done(static_cast<int>(QDialog::Accepted));
    ASSERT_EQ(dialog.result(), static_cast<int>(QDialog::Accepted)) << "前提：先让对话框带上已接受的结果";

    QKeyEvent escape{QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier};
    QApplication::sendEvent(&dialog, &escape);
    EXPECT_EQ(dialog.result(), static_cast<int>(QDialog::Rejected)) << "Esc 没有取消";

    dialog.done(static_cast<int>(QDialog::Rejected));
    confirm->click();
    EXPECT_EQ(dialog.result(), static_cast<int>(QDialog::Accepted)) << "确认按钮没有接受";
}

/**
 * @brief 钉住破坏性按钮铺 danger 而不是主色
 * @details 主色底表示「推荐你点这个」，拿它标删除等于说反话。这里在宿主里放一颗按钮抓图取样：
 *          破坏性档取色板 danger，普通档仍是 controlFill。
 */
TEST(MessageDialog, DestructiveButtonPaintsDangerInsteadOfAccent)
{
    QWidget host;
    host.resize(160, 60);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});

    auto *plain = new GyanisScribe::Gui::Button{QStringLiteral("取消"), &host};
    plain->setGeometry(10, 10, 120, 30);

    auto *danger = new GyanisScribe::Gui::Button{QStringLiteral("删除"), &host};
    danger->setDestructive(true);
    danger->setGeometry(10, 44, 120, 30);

    host.resize(160, 90);
    host.show();
    QCoreApplication::processEvents();

    const QImage image = host.grab().toImage();
    // 取样点靠按钮左侧：正中落着标签文字，抗锯齿会把它与底色混成第三种颜色
    EXPECT_EQ(image.pixelColor(20, 25), GyanisScribe::Gui::activePalette().controlFill);
    EXPECT_EQ(image.pixelColor(20, 59), GyanisScribe::Gui::activePalette().danger) << "破坏性档没有铺 danger";
    EXPECT_TRUE(danger->destructive());
    EXPECT_FALSE(plain->destructive());
}

/**
 * @brief 告知形态（cancelText 留空）只有一枚按钮，且它自己就是默认
 * @details QMessageBox::information 对应用例：解析失败、名单写错这类事只能让用户知道。
 *          给两枚按钮等于逼他先做一次没有意义的选择，取消键留着还会让 Esc 落空。
 */
TEST(MessageDialog, InformFormHasASingleDefaultButton)
{
    GyanisScribe::Gui::MessageDialog dialog{GyanisScribe::Gui::MessageDialogRequest{
        .title = QStringLiteral("排除名单无效"), .body = QStringLiteral("第 2 行不是可执行文件名"), .confirmText = QStringLiteral("知道了")}};

    auto *confirm = dialog.findChild<QPushButton *>(QStringLiteral("messageDialogConfirm"));
    ASSERT_NE(confirm, nullptr) << "告知框也要以 messageDialogConfirm 命名供用例核对";
    EXPECT_EQ(confirm->text(), QStringLiteral("知道了"));
    EXPECT_EQ(dialog.findChild<QPushButton *>(QStringLiteral("messageDialogCancel")), nullptr) << "告知框不该有取消键";
    EXPECT_TRUE(confirm->isDefault()) << "单键时它就是默认，回车与 Esc 都该收场";
}

/**
 * @brief inform 会真的起模态循环，点那枚按钮就返回
 * @details 只测构造函数不够：inform 自己 exec，卡住了调用方的栈。用定时器在嵌套循环里替用户按。
 */
TEST(MessageDialog, InformClosesOnItsOnlyButton)
{
    QTimer driver;
    driver.setInterval(1);
    bool clicked = false;
    QObject::connect(&driver, &QTimer::timeout, &driver,
                     [&clicked]
                     {
                         auto *dialog = qobject_cast<GyanisScribe::Gui::MessageDialog *>(QApplication::activeModalWidget());
                         if (dialog == nullptr)
                         {
                             return;
                         }
                         auto *confirm = dialog->findChild<QPushButton *>(QStringLiteral("messageDialogConfirm"));
                         EXPECT_NE(confirm, nullptr);
                         if (confirm != nullptr)
                         {
                             clicked = true;
                             confirm->click();
                         }
                     });
    driver.start();
    GyanisScribe::Gui::MessageDialog::inform(
        nullptr, GyanisScribe::Gui::MessageDialogRequest{
                     .title = QStringLiteral("自定义贴图尺寸"), .body = QStringLiteral("无法读取该尺寸"), .confirmText = QStringLiteral("知道了")});
    driver.stop();

    EXPECT_TRUE(clicked) << "inform 没等到按钮就返回了，弹窗可能没起来";
}

/**
 * @brief 钉住对话框标题的半粗字重来自角色规格，主题刷新重放后不会掉回正文的 400
 * @details 手工在标题上 setWeight(DemiBold) 会在 reapplyTextRole 时被正文角色覆盖；
 *          标题必须是一个能重放字重的角色，且字号仍与正文同档。
 */
TEST(MessageDialog, TitleKeepsItsDemiBoldWeightWhenTheThemeReplays)
{
    GyanisScribe::Gui::MessageDialog dialog{makeRequest(false)};
    auto                           *title = dialog.findChild<QLabel *>(QStringLiteral("messageDialogTitle"));
    auto                           *body  = dialog.findChild<QLabel *>(QStringLiteral("messageDialogBody"));
    ASSERT_NE(title, nullptr);
    ASSERT_NE(body, nullptr);

    EXPECT_EQ(static_cast<int>(title->font().weight()), 600) << "标题起始字重不是半粗";
    EXPECT_EQ(title->font().pointSize(), body->font().pointSize()) << "标题字号不该比正文大一档";
    EXPECT_EQ(static_cast<int>(body->font().weight()), 400);

    // 模拟 ThemeManager::refresh 对每个控件做的事：切档后重放角色
    for (const auto kind : {GyanisScribe::Gui::ThemeKind::Dark, GyanisScribe::Gui::ThemeKind::Light, GyanisScribe::Gui::ThemeKind::HighContrast})
    {
        GyanisScribe::Gui::setTextThemeKind(kind);
        GyanisScribe::Gui::reapplyTextRole(*title);
        GyanisScribe::Gui::reapplyTextRole(*body);
        EXPECT_EQ(static_cast<int>(title->font().weight()), 600) << "主题重放把标题的半粗覆盖回了正文的字重";
        EXPECT_EQ(title->font().pointSize(), body->font().pointSize());
        EXPECT_EQ(static_cast<int>(body->font().weight()), 400);
    }
    GyanisScribe::Gui::setTextThemeKind(GyanisScribe::Gui::ThemeKind::Light);
}
