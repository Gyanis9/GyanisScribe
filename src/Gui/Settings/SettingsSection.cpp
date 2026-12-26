#include "Gui/Settings/SettingsSection.h"

#include "Base/Text.h"
#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/DesignTokens.h"

#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>

#include <utility>

namespace
{
    using namespace GyanisScribe::Gui;
    constexpr int kSubsectionTopPadding = kSpacingMedium + kSpacingSmall;
} // namespace

namespace GyanisScribe::Gui
{
    SettingsSection::SettingsSection(QString title, QString description, QWidget *parent)
        : SettingsSection(std::move(title), std::move(description), false, parent)
    {
    }

    SettingsSection::SettingsSection(QString title, QString description, const bool subsection, QWidget *parent)
        : QWidget(parent), m_subsection(subsection)
    {
        setAttribute(Qt::WA_TranslucentBackground);
        m_layout = new QVBoxLayout(this);
        m_layout->setContentsMargins(0, subsection ? kSubsectionTopPadding : 0, 0, 0);
        m_layout->setSpacing(0);
        m_titleLabel = new QLabel(std::move(title), this);
        m_titleLabel->setObjectName(subsection ? QStringLiteral("settingsSubsectionTitle") : QStringLiteral("settingsSectionTitle"));
        m_titleLabel->setWordWrap(true);
        m_titleLabel->setTextFormat(Qt::PlainText);
        m_titleLabel->setAccessibleName(subsection ? Base::uiText("应用内快捷键的分组标题") : m_titleLabel->text());
        applyTextRole(*m_titleLabel, TextRole::Body);
        m_layout->addWidget(m_titleLabel);

        if (!description.isEmpty())
        {
            auto *hint = new QLabel(std::move(description), this);
            hint->setObjectName(QStringLiteral("settingsSectionHint"));
            hint->setWordWrap(true);
            hint->setTextFormat(Qt::PlainText);
            applyTextRole(*hint, TextRole::Body);
            m_layout->addWidget(hint);
        }
        m_entriesLayout = new QVBoxLayout;
        m_entriesLayout->setContentsMargins(0, kSpacingMedium, 0, 0);
        m_entriesLayout->setSpacing(0);
        m_layout->addLayout(m_entriesLayout);
    }

    QString SettingsSection::title() const
    {
        return m_titleLabel->text();
    }

    QLabel *SettingsSection::titleLabel() const
    {
        return m_titleLabel;
    }

    SettingsRow *SettingsSection::addRow(const QString &title, const QString &description, QWidget *field,
                                         const SettingsRowPlacement placement, QStringList aliases)
    {
        auto *row = new SettingsRow(title, description, field, placement, std::move(aliases), this);
        m_entries.append(row);
        m_entriesLayout->addWidget(row);
        updateDividers();
        emit preferredColumnsChanged();
        return row;
    }

    SettingsSection *SettingsSection::addSubsection(const QString &title)
    {
        auto *subsection = new SettingsSection(title, {}, true, this);
        m_entries.append(subsection);
        m_entriesLayout->addWidget(subsection);
        connect(subsection, &SettingsSection::preferredColumnsChanged, this, &SettingsSection::preferredColumnsChanged);
        updateDividers();
        emit preferredColumnsChanged();
        return subsection;
    }

    QList<SettingsRow *> SettingsSection::rows(const bool includeSubsections) const
    {
        QList<SettingsRow *> result;
        for (QWidget *entry: m_entries)
        {
            if (auto *row = qobject_cast<SettingsRow *>(entry))
            {
                result.append(row);
            }
            else if (includeSubsections)
            {
                if (auto *subsection = qobject_cast<SettingsSection *>(entry))
                {
                    result.append(subsection->rows(true));
                }
            }
        }
        return result;
    }

    void SettingsSection::updateDividers()
    {
        bool hasVisibleRow = false;
        for (SettingsRow *row: rows(false))
        {
            const bool visible = !row->isHidden();
            row->setShowTopDivider(visible && hasVisibleRow);
            if (visible)
            {
                hasVisibleRow = true;
            }
        }
    }

    void SettingsSection::setSearchFilter(const QStringView query, const bool wholePage)
    {
        const QString needle = query.trimmed().toString();
        const bool showAll = wholePage || needle.isEmpty();
        bool anyMatch = showAll;
        for (QWidget *entry: m_entries)
        {
            if (auto *row = qobject_cast<SettingsRow *>(entry))
            {
                const bool visible = showAll || row->matchesName(needle);
                row->setVisible(visible);
                anyMatch = anyMatch || visible;
            }
            else if (auto *subsection = qobject_cast<SettingsSection *>(entry))
            {
                subsection->setSearchFilter(needle, showAll);
                const bool visible = !subsection->isHidden();
                anyMatch = anyMatch || visible;
            }
        }
        setVisible(showAll || anyMatch);
        updateDividers();
    }

    void SettingsSection::paintEvent(QPaintEvent *event)
    {
        QWidget::paintEvent(event);
        if (m_subsection || m_entries.isEmpty())
        {
            return;
        }
        const QRect entries = m_entriesLayout->geometry();
        if (entries.isEmpty())
        {
            return;
        }
        // 卡片上移 1px，让首行顶部的实测分隔线像素（y=0）保持 palette.border；可见的卡片描边在行上方 1px。
        const QRectF bounds(0, entries.y() - 1, width(), entries.height() + 1);
        const ThemeKind kind = activeThemeKind();
        const ThemePalette &palette = activePalette();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QPen pen{palette.borderStrong, static_cast<qreal>(themeBorderWidth(kind))};
        const Core::CornerShape shape = Core::cornerShapeFor(Core::CornerRole::Panel, bounds.size());
        Core::paintContinuousCorner(painter, bounds, shape, palette.surface, pen);
    }
} // namespace GyanisScribe::Gui
