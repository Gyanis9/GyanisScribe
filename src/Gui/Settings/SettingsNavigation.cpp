#include "Gui/Settings/SettingsNavigation.h"
#include "Base/Text.h"
#include "Gui/Settings/SettingsPage.h"

#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/DesignTokens.h"

#include <QAbstractItemView>
#include <QEvent>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QHoverEvent>
#include <QIcon>
#include <QListWidgetItem>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>

namespace GyanisScribe::Gui
{
    namespace
    {
        constexpr int kPageIdRole = Qt::UserRole;
        constexpr int kHeaderRole = Qt::UserRole + 1;
        constexpr int kHoverRole = Qt::UserRole + 2;
        constexpr int kPressedRole = Qt::UserRole + 3;
        constexpr int kIconInset = 16;
        constexpr int kIconSize = 16;
        constexpr int kIconToTextGap = 12;
        constexpr int kTextRightInset = 16;
        constexpr int kPageMinimumHeight = 36;
        constexpr int kHeaderMinimumHeight = 32;
        constexpr int kTextVerticalInset = 8;
        constexpr int kTextHorizontalInset = 7;

        bool sameIdentity(const QVariant &left, const QVariant &right)
        {
            return left.isValid() && right.isValid() && left.userType() == right.userType() && left == right;
        }

        /// 目录项自绘：底、左标识、文字和图标都不依赖平台样式的高亮层
        class NavigationDelegate final : public QStyledItemDelegate
        {
        public:
            explicit NavigationDelegate(QObject *parent) : QStyledItemDelegate(parent)
            {
            }

            void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
            {
                QStyleOptionViewItem opt{option};
                initStyleOption(&opt, index);
                const ThemePalette &palette = activePalette();
                const bool header = index.data(kHeaderRole).toBool();
                const bool enabled = (opt.state & QStyle::State_Enabled) != 0;
                const bool hovered = index.data(kHoverRole).toBool();
                const bool pressed = index.data(kPressedRole).toBool();
                const bool selected = (opt.state & QStyle::State_Selected) != 0;
                const QRectF bounds{opt.rect};
                const Core::CornerShape shape = Core::cornerShapeFor(Core::CornerRole::Compact);
                painter->save();
                painter->setRenderHint(QPainter::Antialiasing, true);
                if (!header)
                {
                    const bool highContrast = activeThemeKind() == ThemeKind::HighContrast;
                    QColor fillColor = palette.surface;
                    if (enabled && pressed)
                    {
                        fillColor = palette.pressed;
                    }
                    else if (selected)
                    {
                        fillColor = palette.accentSoft;
                    }
                    else if (enabled && hovered)
                    {
                        fillColor = palette.hover;
                    }
                    const QPen outline = selected && highContrast
                            ? QPen{palette.accent, static_cast<qreal>(themeBorderWidth(ThemeKind::HighContrast))}
                            : QPen{Qt::NoPen};
                    Core::paintContinuousCorner(*painter, bounds, shape, fillColor, outline);
                    if (selected && !highContrast)
                    {
                        const QPainterPath path = Core::continuousCornerPath(bounds, shape);
                        painter->save();
                        painter->setClipPath(path);
                        painter->fillRect(QRectF{bounds.left(), bounds.top(), static_cast<qreal>(kSpacingHairline), bounds.height()}, palette.accent);
                        painter->restore();
                    }
                }
                else
                {
                    painter->fillRect(opt.rect, palette.surface);
                }
                painter->setFont(opt.font);
                painter->setPen(header || !enabled ? palette.secondaryText : palette.text);
                const QRectF textBounds{bounds.left() + kIconInset + kIconSize + kIconToTextGap, bounds.top(),
                                        bounds.width() - kIconInset - kIconSize - kIconToTextGap - kTextRightInset, bounds.height()};
                const QFontMetrics metrics{opt.font};
                const QString text = metrics.elidedText(opt.text, Qt::ElideRight, static_cast<int>(textBounds.width()));
                painter->drawText(textBounds, Qt::AlignLeft | Qt::AlignVCenter, text);
                if (!header && !opt.icon.isNull())
                {
                    const QRect iconBounds{opt.rect.left() + kIconInset, opt.rect.top() + (opt.rect.height() - kIconSize) / 2,
                                           kIconSize, kIconSize};
                    opt.icon.paint(painter, iconBounds, Qt::AlignCenter, enabled ? QIcon::Normal : QIcon::Disabled);
                }
                painter->restore();
            }

            QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
            {
                QStyleOptionViewItem opt{option};
                initStyleOption(&opt, index);
                const QFontMetrics metrics{opt.font};
                const bool header = index.data(kHeaderRole).toBool();
                const int height = std::max(header ? kHeaderMinimumHeight : kPageMinimumHeight, metrics.height() + 2 * kTextVerticalInset);
                const auto *view = qobject_cast<const QAbstractItemView *>(parent());
                const int width = view != nullptr && view->viewport() != nullptr ? view->viewport()->width() : opt.rect.width();
                return {std::max(0, width), height};
            }
        };
    } // namespace

    SettingsNavigation::SettingsNavigation(QWidget *parent) : ListWidget(parent)
    {
        setObjectName(QStringLiteral("settingsNavigation"));
        setAccessibleName(Base::uiText("设置导航"));
        setSurfaceVisible(false);
        setSelectionMode(QAbstractItemView::SingleSelection);
        setEditTriggers(QAbstractItemView::NoEditTriggers);
        setIconSize(QSize{kIconSize, kIconSize});
        setItemDelegate(new NavigationDelegate{this});
        setProperty("uiItemViewFocusRing", true);
        viewport()->installEventFilter(this);
        connect(this, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *current, QListWidgetItem *) { onCurrentItemChanged(current); });
        setCompact(false);
    }

    void SettingsNavigation::resizeEvent(QResizeEvent *event)
    {
        ListWidget::resizeEvent(event);
        doItemsLayout();
        viewport()->update();
    }

    bool SettingsNavigation::event(QEvent *event)
    {
        if (event->type() == QEvent::Paint)
        {
            QPainter painter{this};
            painter.fillRect(rect(), activePalette().surface);
        }
        return ListWidget::event(event);
    }

    void SettingsNavigation::addEntry(const QVariant &pageId, const QString &section, const QString &label, const QString &iconName)
    {
        if (!pageId.isValid() || findEntryItem(pageId) != nullptr)
        {
            return;
        }
        Section *group = findSection(section);
        if (group == nullptr)
        {
            auto *header = new QListWidgetItem(section, this);
            header->setFlags(Qt::NoItemFlags);
            header->setData(kHeaderRole, true);
            group = &m_sections.emplaceBack();
            group->name = section;
            group->header = header;
        }
        const int insertAt = row(group->header) + 1 + static_cast<int>(group->pages.size());
        auto *item = new QListWidgetItem(label, nullptr);
        item->setData(kPageIdRole, pageId);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        item->setFont(font());
        if (!iconName.isEmpty())
        {
            item->setIcon(QIcon{QStringLiteral(":/icons/%1.svg").arg(iconName)});
        }
        insertItem(insertAt, item);
        group->pages.append(item);
        m_entries.append(Entry{pageId, item});
        updateSectionHeaders();
        applyEntryFonts();
    }

    QVariant SettingsNavigation::currentPageId() const
    {
        return m_currentId;
    }

    QListWidgetItem *SettingsNavigation::findEntryItem(const QVariant &pageId) const
    {
        for (const Entry &entry: m_entries)
        {
            if (sameIdentity(entry.id, pageId))
            {
                return entry.item;
            }
        }
        return nullptr;
    }

    SettingsNavigation::Section *SettingsNavigation::findSection(const QString &name)
    {
        for (Section &section: m_sections)
        {
            if (section.name == name)
            {
                return &section;
            }
        }
        return nullptr;
    }

    const SettingsNavigation::Section *SettingsNavigation::findSection(const QString &name) const
    {
        for (const Section &section: m_sections)
        {
            if (section.name == name)
            {
                return &section;
            }
        }
        return nullptr;
    }

    bool SettingsNavigation::selectPage(const QVariant &pageId)
    {
        QListWidgetItem *item = findEntryItem(pageId);
        if (item == nullptr || item->isHidden())
        {
            return false;
        }
        m_updating = true;
        setCurrentItem(item, QItemSelectionModel::ClearAndSelect);
        m_currentId = pageId;
        m_updating = false;
        return true;
    }

    QList<QVariant> SettingsNavigation::visiblePageIds() const
    {
        QList<QVariant> ids;
        for (int row = 0; row < count(); ++row)
        {
            const QListWidgetItem *item = this->item(row);
            if (!item->isHidden() && (item->flags() & Qt::ItemIsSelectable) != 0)
            {
                ids.append(item->data(kPageIdRole));
            }
        }
        return ids;
    }

    void SettingsNavigation::setEntryVisible(const QVariant &pageId, const bool visible)
    {
        QListWidgetItem *item = findEntryItem(pageId);
        if (item == nullptr)
        {
            return;
        }
        item->setHidden(!visible);
        updateSectionHeaders();
        if (!visible && sameIdentity(m_currentId, pageId))
        {
            m_updating = true;
            clearSelection();
            setCurrentItem(nullptr);
            m_currentId = QVariant{};
            m_updating = false;
        }
        if (!visible && sameIdentity(m_pressedId, pageId))
        {
            clearPressed();
        }
        viewport()->update();
    }

    void SettingsNavigation::setEntryIcon(const QVariant &pageId, const QIcon &icon)
    {
        QListWidgetItem *item = findEntryItem(pageId);
        if (item == nullptr)
        {
            return;
        }
        item->setIcon(icon);
        viewport()->update();
    }

    void SettingsNavigation::setCompact(const bool compact)
    {
        m_compact = compact;
        setFixedWidth(compact ? kSettingsNavWidthCompact : kSettingsNavWidthWide);
        viewport()->update();
    }

    void SettingsNavigation::onCurrentItemChanged(QListWidgetItem *current)
    {
        if (m_updating)
        {
            return;
        }
        if (current == nullptr)
        {
            m_currentId = QVariant{};
            return;
        }
        if (current->data(kHeaderRole).toBool() || (current->flags() & Qt::ItemIsSelectable) == 0)
        {
            return;
        }
        const QVariant id = current->data(kPageIdRole);
        if (sameIdentity(id, m_currentId))
        {
            return;
        }
        m_currentId = id;
        emit userActivated(id);
    }

    void SettingsNavigation::updateSectionHeaders()
    {
        for (const Section &section: m_sections)
        {
            int visibleCount = 0;
            const QListWidgetItem *visiblePage = nullptr;
            for (const QListWidgetItem *page: section.pages)
            {
                if (!page->isHidden())
                {
                    visiblePage = page;
                    ++visibleCount;
                }
            }
            section.header->setHidden(visibleCount == 0 || (visibleCount == 1 && visiblePage->text() == section.name));
        }
    }

    void SettingsNavigation::applyEntryFonts()
    {
        QFont pageFont = font();
        if (pageFont.pointSize() > 0 && pageFont.pointSize() < kTextRolePointSizeBody)
        {
            pageFont.setPointSize(kTextRolePointSizeBody);
        }
        pageFont.setWeight(QFont::Normal);
        QFont headerFont = pageFont;
        headerFont.setWeight(QFont::DemiBold);
        for (const Section &section: m_sections)
        {
            section.header->setFont(headerFont);
            for (QListWidgetItem *page: section.pages)
            {
                page->setFont(pageFont);
            }
        }
    }

    void SettingsNavigation::clearPressed()
    {
        if (!m_pressedId.isValid())
        {
            return;
        }
        if (QListWidgetItem *item = findEntryItem(m_pressedId); item != nullptr)
        {
            item->setData(kPressedRole, false);
        }
        m_pressedId = QVariant{};
        viewport()->update();
    }

    void SettingsNavigation::mousePressEvent(QMouseEvent *event)
    {
        if (event->button() == Qt::LeftButton)
        {
            clearPressed();
            if (QListWidgetItem *item = itemAt(event->position().toPoint()); item != nullptr && (item->flags() & Qt::ItemIsSelectable) != 0)
            {
                m_pressedId = item->data(kPageIdRole);
                item->setData(kPressedRole, true);
                viewport()->update();
            }
        }
        ListWidget::mousePressEvent(event);
    }

    void SettingsNavigation::mouseReleaseEvent(QMouseEvent *event)
    {
        if (event->button() == Qt::LeftButton)
        {
            clearPressed();
        }
        ListWidget::mouseReleaseEvent(event);
    }

    void SettingsNavigation::focusOutEvent(QFocusEvent *event)
    {
        clearPressed();
        ListWidget::focusOutEvent(event);
    }

    void SettingsNavigation::changeEvent(QEvent *event)
    {
        if (event->type() == QEvent::FontChange)
        {
            applyEntryFonts();
        }
        ListWidget::changeEvent(event);
    }

    bool SettingsNavigation::eventFilter(QObject *watched, QEvent *event)
    {
        if (watched == viewport())
        {
            if (event->type() == QEvent::Leave)
            {
                clearPressed();
                for (const Entry &entry: m_entries)
                {
                    entry.item->setData(kHoverRole, false);
                }
                viewport()->update();
            }
            else if (event->type() == QEvent::MouseMove || event->type() == QEvent::HoverMove || event->type() == QEvent::HoverEnter)
            {
                const QPoint position = event->type() == QEvent::MouseMove
                        ? static_cast<QMouseEvent *>(event)->position().toPoint()
                        : static_cast<QHoverEvent *>(event)->position().toPoint();
                QListWidgetItem *hovered = itemAt(position);
                if (hovered != nullptr && (hovered->data(kHeaderRole).toBool() || hovered->isHidden()))
                {
                    hovered = nullptr;
                }
                const QVariant hoveredId = hovered != nullptr ? hovered->data(kPageIdRole) : QVariant{};
                for (const Entry &entry: m_entries)
                {
                    entry.item->setData(kHoverRole, sameIdentity(entry.id, hoveredId));
                }
                viewport()->update();
            }
        }
        return ListWidget::eventFilter(watched, event);
    }
} // namespace GyanisScribe::Gui
