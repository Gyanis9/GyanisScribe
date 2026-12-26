#include "Gui/Settings/SettingsSearchEdit.h"

#include "Base/Text.h"
#include "Gui/Theme/DesignTokens.h"

#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QPen>

namespace GyanisScribe::Gui
{
    SettingsSearchEdit::SettingsSearchEdit(QWidget *parent) : LineEdit(parent)
    {
        setObjectName(QStringLiteral("settingsSearch"));
        setPlaceholderText(Base::uiText("搜索设置"));
        setAccessibleName(Base::uiText("搜索设置"));
        setClearButtonEnabled(true);
        // 给左侧放大镜留位，文字从图标右边开始，与图标相距约 8px
        setTextMargins(25, 0, 0, 0);
        connect(this, &QLineEdit::textChanged, this, &SettingsSearchEdit::onTextChanged);
    }

    void SettingsSearchEdit::paintEvent(QPaintEvent *event)
    {
        LineEdit::paintEvent(event);
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing, true);
        const qreal centerY = height() / 2.0;
        QPen pen{activePalette().secondaryText, 1.3};
        pen.setCapStyle(Qt::RoundCap);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        const QRectF lens{13.0, centerY - 6.5, 11.0, 11.0};
        painter.drawEllipse(lens);
        painter.drawLine(QPointF{lens.right() - 1.8, lens.bottom() - 1.8}, QPointF{lens.right() + 3.2, lens.bottom() + 3.2});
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
