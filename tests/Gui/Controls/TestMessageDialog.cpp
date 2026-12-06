// 确认框的用例：默认动作必须是取消、Esc 与取消同解、破坏性动作铺 danger 色。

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
