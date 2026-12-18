#include "Gui/Settings/SettingsSearchEdit.h"

#include "Base/Text.h"

#include <QInputMethodEvent>
#include <QKeyEvent>

namespace GyanisScribe::Gui
{
    SettingsSearchEdit::SettingsSearchEdit(QWidget *parent) : LineEdit(parent)
    {
        setObjectName(QStringLiteral("settingsSearch"));
        setPlaceholderText(Base::uiText("搜索设置"));
        setAccessibleName(Base::uiText("搜索设置"));
        setClearButtonEnabled(true);
        connect(this, &QLineEdit::textChanged, this, &SettingsSearchEdit::onTextChanged);
    }

    bool SettingsSearchEdit::isComposing() const noexcept
    {
        return m_composing;
    }

    void SettingsSearchEdit::inputMethodEvent(QInputMethodEvent *event)
    {
        m_composing = !event->preeditString().isEmpty();
        LineEdit::inputMethodEvent(event);
    }

    void SettingsSearchEdit::keyPressEvent(QKeyEvent *event)
    {
        if (!m_composing && event->key() == Qt::Key_Escape && !text().isEmpty())
        {
            clear();
            setFocus(Qt::OtherFocusReason);
            event->accept();
            return;
        }
        LineEdit::keyPressEvent(event);
    }

    void SettingsSearchEdit::onTextChanged(const QString &text)
    {
        if (!m_composing && text.isEmpty())
        {
            setFocus(Qt::OtherFocusReason);
        }
    }
} // namespace GyanisScribe::Gui
