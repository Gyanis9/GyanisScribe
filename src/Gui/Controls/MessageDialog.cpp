#include "Gui/Controls/MessageDialog.h"

#include "Gui/Controls/Button.h"
#include "Gui/Theme/DesignTokens.h"

#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWidget>

namespace GyanisScribe::Gui
{
    bool MessageDialog::confirm(QWidget *parent, const MessageDialogRequest &request)
    {
        MessageDialog dialog{request, parent};
        return dialog.exec() == QDialog::Accepted;
    }

    void MessageDialog::inform(QWidget *parent, const MessageDialogRequest &request)
    {
        MessageDialog dialog{request, parent};
        dialog.exec();
    }

    MessageDialog::MessageDialog(const MessageDialogRequest &request, QWidget *parent) : QDialog(parent)
    {
        setWindowTitle(request.title);
        setObjectName(QStringLiteral("messageDialog"));
        setMinimumWidth(460);

        auto *outer = new QVBoxLayout{this};
        outer->setContentsMargins(0, 0, 0, 0);
        outer->setSpacing(0);

        // 顶层窗口的底色由 appRoot 那条样式表规则铺，与 StepConsentDialog 同一套
        auto *panel = new QWidget{this};
        panel->setObjectName(QStringLiteral("appRoot"));
        outer->addWidget(panel);

        auto *root = new QVBoxLayout{panel};
        root->setContentsMargins(kSpacingLarge, kSpacingLarge, kSpacingLarge, kSpacingLarge);
        root->setSpacing(kSpacingMedium);

        // 标题走 DemiBold 而不是 Bold：中文在 Bold 下会糊成一团，字号仍留在正文档
        auto *title = new QLabel{request.title, panel};
        title->setObjectName(QStringLiteral("messageDialogTitle"));
        title->setWordWrap(true);
        applyTextRole(*title, TextRole::Body);
        auto titleFont = title->font();
        titleFont.setWeight(QFont::DemiBold);
        title->setFont(titleFont);
        root->addWidget(title);

        auto *body = new QLabel{request.body, panel};
        body->setObjectName(QStringLiteral("messageDialogBody"));
        body->setAccessibleName(request.title);
        body->setTextFormat(Qt::PlainText);
        body->setWordWrap(true);
        // 一行铺满整窗宽的长句读起来要回头数，收到正文的阅读宽度就折行
        body->setMaximumWidth(kIntroMaximumWidth);
        applyTextRole(*body, TextRole::Body);
        root->addWidget(body);

        auto *buttons = new QHBoxLayout;
        buttons->setSpacing(kSpacingSmall);
        root->addLayout(buttons);
        buttons->addStretch(1);

        // 取消键留空就是「只告知」：单枚按钮自己当默认，回车与 Esc 都收场
        const bool twoButtons = !request.cancelText.isEmpty();
        if (twoButtons)
        {
            auto *cancel = new Button{request.cancelText, panel};
            cancel->setObjectName(QStringLiteral("messageDialogCancel"));
            // 默认动作是取消：这些框都在问「要不要丢掉东西」，误按回车不该直接确认
            cancel->setDefault(true);
            buttons->addWidget(cancel);
            QObject::connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        }

        auto *accept = new Button{request.confirmText, panel};
        accept->setObjectName(QStringLiteral("messageDialogConfirm"));
        // 铺在对话框底上的 controlFill 与底只差一点：不补描边就只剩一串文字
        accept->setOutlineVisible(true);
        accept->setDefault(!twoButtons);
        accept->setDestructive(request.destructive);
        buttons->addWidget(accept);

        QObject::connect(accept, &QPushButton::clicked, this, &QDialog::accept);
    }

    MessageDialog::~MessageDialog() = default;

} // namespace GyanisScribe::Gui
