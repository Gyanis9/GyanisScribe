#include "Gui/Settings/SettingsRow.h"

#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Settings/SettingsPage.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/DesignTokens.h"

#include <QEnterEvent>

#include <QAbstractSpinBox>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QFontMetrics>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>

#include <algorithm>
#include <utility>

namespace
{
    using namespace GyanisScribe::Gui;

    constexpr int kRowPaddingX = kSpacingLarge;
    constexpr int kRowPaddingY = kSpacingMedium;
    constexpr int kTextToFieldGap = kSpacingLarge + kSpacingSmall;
    constexpr int kTitleToFieldGap = kSpacingMedium;
    constexpr int kMinimumRowHeight = 48;
    constexpr int kMinimumDescribedRowHeight = 64;
    constexpr int kMinimumTextEm = 12;
    constexpr int kInlineControlSlotHeight = 28;
    constexpr int kCheckIndicatorMinimumWidth = 20;
    constexpr int kCheckIndicatorMaximumWidth = 24;

    /// 清空前保留复选框原可访问名；没有名字时退回原可见正文。
    QString takeCheckName(QCheckBox *check)
    {
        if (check == nullptr)
        {
            return {};
        }
        const QString originalName = check->accessibleName();
        const QString originalText = check->text();
        check->setText({});
        check->setAccessibleName(originalName.isEmpty() ? originalText : originalName);
        return check->accessibleName();
    }

    void appendUniqueName(QStringList &names, const QString &name)
    {
        if (!name.isEmpty() && !names.contains(name))
        {
            names.append(name);
        }
    }
} // namespace

namespace GyanisScribe::Gui
{
    SettingsRow::SettingsRow(QString title, QString description, QWidget *field, const SettingsRowPlacement placement,
                             QStringList aliases, QWidget *parent)
        : QWidget(parent), m_field(field), m_placement(placement)
    {
        setAttribute(Qt::WA_TranslucentBackground);
        QSizePolicy policy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        policy.setHeightForWidth(true);
        setSizePolicy(policy);
        m_checkBox = qobject_cast<QCheckBox *>(m_field);
        const QString checkAlias = takeCheckName(m_checkBox);
        if (m_checkBox != nullptr && !description.isEmpty())
        {
            m_checkBox->setAccessibleDescription(description);
        }
        appendUniqueName(m_searchNames, title);
        for (const QString &alias: std::as_const(aliases))
        {
            appendUniqueName(m_searchNames, alias);
        }
        appendUniqueName(m_searchNames, checkAlias);

        m_titleLabel = new QLabel(title, this);
        m_titleLabel->setWordWrap(true);
        m_titleLabel->setTextFormat(Qt::PlainText);
        applyTextRole(*m_titleLabel, TextRole::Body);
        m_titleLabel->installEventFilter(this);

        m_descriptionLabel = new QLabel(description, this);
        m_descriptionLabel->setObjectName(QStringLiteral("settingsRowDescription"));
        m_descriptionLabel->setWordWrap(true);
        m_descriptionLabel->setTextFormat(Qt::PlainText);
        applyTextRole(*m_descriptionLabel, TextRole::Body);
        m_descriptionLabel->installEventFilter(this);
        updateDescriptionVisibility();

        if (m_field != nullptr)
        {
            m_field->setParent(this);
            if (m_field->accessibleName().isEmpty() && m_field->focusPolicy() != Qt::NoFocus)
            {
                m_field->setAccessibleName(title);
            }
            m_field->installEventFilter(this);
            for (QPushButton *button: m_field->findChildren<QPushButton *>())
            {
                button->setMinimumWidth(std::max(button->minimumWidth(), kFieldButtonWidth));
                button->ensurePolished();
            }
            if (m_checkBox != nullptr)
            {
                m_titleLabel->setBuddy(m_checkBox);
            }
        }
        setMinimumHeight(description.isEmpty() ? kMinimumRowHeight : kMinimumDescribedRowHeight);
        ensurePolished();
        applyWidth(width());
    }

    QLabel *SettingsRow::titleLabel() const
    {
        return m_titleLabel;
    }

    QLabel *SettingsRow::descriptionLabel() const
    {
        return m_descriptionLabel;
    }

    QWidget *SettingsRow::field() const
    {
        return m_field;
    }

    QStringList SettingsRow::searchNames() const
    {
        return m_searchNames;
    }

    bool SettingsRow::matchesName(const QStringView query) const
    {
        const QString needle = query.trimmed().toString();
        return !needle.isEmpty() && std::any_of(m_searchNames.cbegin(), m_searchNames.cend(), [&needle](const QString &name)
        {
            return name.contains(needle, Qt::CaseInsensitive);
        });
    }

    int SettingsRow::preferredColumnWidth() const
    {
        if (m_field == nullptr || m_placement == SettingsRowPlacement::Below)
        {
            return 0;
        }
        if (m_placement == SettingsRowPlacement::Shortcut)
        {
            return kSettingsRowWidth;
        }
        if (m_checkBox != nullptr)
        {
            return std::clamp(m_field->sizeHint().width(), kCheckIndicatorMinimumWidth, kCheckIndicatorMaximumWidth);
        }
        const int width = std::max(m_field->sizeHint().width(), m_field->minimumSizeHint().width());
        if (qobject_cast<QAbstractSpinBox *>(m_field) != nullptr)
        {
            return std::clamp(width, kNumericFieldMinimumWidth, kNumericFieldMaximumWidth);
        }
        if (qobject_cast<QComboBox *>(m_field) != nullptr)
        {
            return std::clamp(width, kComboFieldMinimumWidth, kComboFieldMaximumWidth);
        }
        return std::clamp(width, 0, kFieldMaximumWidth);
    }

    void SettingsRow::setInlineColumnWidth(const int width)
    {
        const int column = std::max(0, width);
        if (column == m_inlineColumnWidth)
        {
            return;
        }
        m_inlineColumnWidth = column;
        applyWidth(this->width());
    }

    void SettingsRow::setShowTopDivider(const bool visible)
    {
        if (visible == m_showTopDivider)
        {
            return;
        }
        m_showTopDivider = visible;
        update();
    }

    void SettingsRow::updateDescriptionVisibility()
    {
        m_descriptionLabel->setVisible(!m_descriptionLabel->text().isEmpty());
    }

    bool SettingsRow::isFoldedAt(const int rowWidth) const
    {
        if (m_placement == SettingsRowPlacement::Below || m_field == nullptr)
        {
            return true;
        }
        const int available = std::max(0, rowWidth - 2 * kRowPaddingX);
        const int textWidth = std::max(0, available - std::max(m_inlineColumnWidth, preferredColumnWidth()) - kTextToFieldGap);
        const QFontMetrics metrics(m_titleLabel->font());
        const int emWidth = std::max(1, metrics.horizontalAdvance(QStringLiteral("M")));
        return textWidth < kMinimumTextEm * emWidth || metrics.horizontalAdvance(m_titleLabel->text()) > textWidth;
    }

    int SettingsRow::titleWidthAt(const int rowWidth) const
    {
        const int available = std::max(0, rowWidth - 2 * kRowPaddingX);
        if (m_placement == SettingsRowPlacement::Below || isFoldedAt(rowWidth))
        {
            return available;
        }
        const int column = std::max({m_inlineColumnWidth, preferredColumnWidth(), fieldWidthAt(rowWidth)});
        return std::max(0, available - column - kTextToFieldGap);
    }

    int SettingsRow::fieldWidthAt(const int rowWidth) const
    {
        const int available = std::max(0, rowWidth - 2 * kRowPaddingX);
        return m_placement == SettingsRowPlacement::Below ? available : std::min(available, preferredColumnWidth());
    }

    int SettingsRow::fieldHeightAt(const int fieldWidth) const
    {
        if (m_field == nullptr)
        {
            return 0;
        }
        int height = std::max({m_field->sizeHint().height(), m_field->minimumSizeHint().height(), m_field->minimumHeight()});
        if (m_field->hasHeightForWidth())
        {
            height = std::max(height, m_field->heightForWidth(fieldWidth));
        }
        return height;
    }

    int SettingsRow::textHeightAt(const int textWidth) const
    {
        auto labelHeight = [textWidth](const QLabel *label) {
            if (label->isHidden() || label->text().isEmpty())
            {
                return 0;
            }
            return std::max(label->heightForWidth(textWidth), label->sizeHint().height());
        };
        return labelHeight(m_titleLabel) + labelHeight(m_descriptionLabel);
    }

    void SettingsRow::applyWidth(const int rowWidth)
    {
        m_folded = isFoldedAt(rowWidth);
        if (m_field != nullptr)
        {
            const int fieldWidth = fieldWidthAt(rowWidth);
            if (m_placement == SettingsRowPlacement::Below)
            {
                if (m_field->maximumWidth() != QWIDGETSIZE_MAX)
                {
                    m_field->setMinimumWidth(0);
                    m_field->setMaximumWidth(QWIDGETSIZE_MAX);
                }
            }
            else if (m_field->minimumWidth() != fieldWidth || m_field->maximumWidth() != fieldWidth)
            {
                m_field->setMinimumWidth(0);
                m_field->setMaximumWidth(QWIDGETSIZE_MAX);
                m_field->setFixedWidth(fieldWidth);
            }
        }
        relayout();
        updateGeometry();
    }

    void SettingsRow::relayout()
    {
        const int rowWidth = width();
        const int available = std::max(0, rowWidth - 2 * kRowPaddingX);
        const int textWidth = std::max(0, titleWidthAt(rowWidth));
        const int textHeight = textHeightAt(textWidth);
        const int titleHeight = m_titleLabel->isHidden() ? 0 : std::max(m_titleLabel->heightForWidth(textWidth), m_titleLabel->sizeHint().height());
        m_titleLabel->setGeometry(kRowPaddingX, kRowPaddingY, textWidth, titleHeight);
        const int descriptionHeight = m_descriptionLabel->isHidden() ? 0 : std::max(m_descriptionLabel->heightForWidth(textWidth), m_descriptionLabel->sizeHint().height());
        m_descriptionLabel->setGeometry(kRowPaddingX, kRowPaddingY + titleHeight, textWidth, descriptionHeight);
        if (m_field == nullptr)
        {
            return;
        }
        const int fieldWidth = fieldWidthAt(rowWidth);
        const int fieldHeight = fieldHeightAt(fieldWidth);
        if (m_folded)
        {
            m_field->setGeometry(kRowPaddingX, kRowPaddingY + textHeight + kTitleToFieldGap, fieldWidth, fieldHeight);
            return;
        }
        const int lineHeight = std::max(QFontMetrics(m_titleLabel->font()).height(), kInlineControlSlotHeight);
        const int singleLineTitleHeight = m_descriptionLabel->isHidden() ? std::max(lineHeight, fieldHeight) : std::max(lineHeight, m_titleLabel->heightForWidth(textWidth));
        m_titleLabel->setGeometry(kRowPaddingX, kRowPaddingY, textWidth, singleLineTitleHeight);
        m_descriptionLabel->setGeometry(kRowPaddingX, kRowPaddingY + singleLineTitleHeight, textWidth, m_descriptionLabel->heightForWidth(textWidth));
        const int slot = std::max(lineHeight, fieldHeight);
        m_field->setGeometry(kRowPaddingX + available - fieldWidth, kRowPaddingY + (slot - fieldHeight) / 2, fieldWidth, fieldHeight);
    }

    QSize SettingsRow::sizeHint() const
    {
        const int textWidth = kMinimumTextEm * 10;
        const int preferredWidth = std::min(kSettingsPageMaxContentWidth, 2 * kRowPaddingX + textWidth + kTextToFieldGap + std::max(m_inlineColumnWidth, preferredColumnWidth()));
        return {preferredWidth, heightForWidth(std::max(width(), preferredWidth))};
    }

    QSize SettingsRow::minimumSizeHint() const
    {
        return {0, (m_descriptionLabel->isHidden() ? kMinimumRowHeight : kMinimumDescribedRowHeight)};
    }

    bool SettingsRow::hasHeightForWidth() const
    {
        return m_field != nullptr;
    }

    int SettingsRow::heightForWidth(const int candidateWidth) const
    {
        const int textWidth = std::max(0, titleWidthAt(candidateWidth));
        const int textHeight = textHeightAt(textWidth);
        const int floor = m_descriptionLabel->isHidden() ? kMinimumRowHeight : kMinimumDescribedRowHeight;
        if (m_field == nullptr)
        {
            return std::max(floor, 2 * kRowPaddingY + textHeight);
        }
        const int fieldWidth = fieldWidthAt(candidateWidth);
        const int fieldHeight = fieldHeightAt(fieldWidth);
        if (!isFoldedAt(candidateWidth))
        {
            const int lineHeight = std::max(QFontMetrics(m_titleLabel->font()).height(), kInlineControlSlotHeight);
            return std::max({floor, 2 * kRowPaddingY + textHeight, 2 * kRowPaddingY + std::max(lineHeight, fieldHeight)});
        }
        return std::max(floor, 2 * kRowPaddingY + textHeight + kTitleToFieldGap + fieldHeight);
    }

    bool SettingsRow::eventFilter(QObject *watched, QEvent *event)
    {
        if (watched == m_titleLabel && m_checkBox != nullptr && event->type() == QEvent::MouseButtonRelease)
        {
            const auto *mouse = static_cast<const QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton && m_checkBox->isEnabled())
            {
                m_checkBox->click();
            }
            return false;
        }
        return QWidget::eventFilter(watched, event);
    }

    bool SettingsRow::event(QEvent *event)
    {
        if (event->type() == QEvent::LayoutRequest)
        {
            applyWidth(width());
        }
        return QWidget::event(event);
    }

    void SettingsRow::resizeEvent(QResizeEvent *event)
    {
        QWidget::resizeEvent(event);
        applyWidth(event->size().width());
    }

    void SettingsRow::changeEvent(QEvent *event)
    {
        QWidget::changeEvent(event);
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
        {
            applyWidth(width());
        }
    }

    void SettingsRow::showEvent(QShowEvent *event)
    {
        QWidget::showEvent(event);
        applyWidth(width());
    }

    void SettingsRow::paintEvent(QPaintEvent *event)
    {
        QWidget::paintEvent(event);
        QPainter painter(this);
        if (m_hovered && isEnabled())
        {
            // 悬停底色内缩 1px，避免压住分组卡片的描边。
            const QRectF bounds = QRectF(rect()).adjusted(1, 1, -1, -1);
            const ThemePalette &palette = activePalette();
            if (activeThemeKind() == ThemeKind::HighContrast)
            {
                painter.fillRect(bounds, palette.hover);
            }
            else
            {
                const Core::CornerShape shape = Core::cornerShapeFor(Core::CornerRole::Compact, bounds.size());
                Core::paintContinuousCorner(painter, bounds, shape, palette.hover, QPen{Qt::NoPen});
            }
        }
        if (!m_showTopDivider)
        {
            return;
        }
        painter.fillRect(0, 0, width(), themeBorderWidth(activeThemeKind()), activePalette().border);
    }

    void SettingsRow::enterEvent(QEnterEvent *event)
    {
        QWidget::enterEvent(event);
        if (!m_hovered)
        {
            m_hovered = true;
            update();
        }
    }

    void SettingsRow::leaveEvent(QEvent *event)
    {
        QWidget::leaveEvent(event);
        if (m_hovered)
        {
            m_hovered = false;
            update();
        }
    }
} // namespace GyanisScribe::Gui
