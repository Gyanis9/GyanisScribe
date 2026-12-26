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
        constexpr int kActiveRole = Qt::UserRole + 4;
        constexpr int kCollapsedRole = Qt::UserRole + 5;
        constexpr int kLeadGapRole = Qt::UserRole + 6;
        constexpr int kFilterVisibleRole = Qt::UserRole + 7;
        // 子项比标题多缩进一档：图标列落在展开箭头右侧，文字列再让出一截，层级一眼可辨。
        constexpr int kDisclosureInset = 12;
        constexpr int kDisclosureSize = 22;
        constexpr int kDisclosureGlyphSize = 11;
        constexpr int kDisclosureToTextGap = 6;
        constexpr int kChildIconInset = 30;
        constexpr int kIconSize = 16;
        constexpr int kChildIconToTextGap = 10;
        constexpr int kTextRightInset = 16;
        constexpr int kActiveDotSize = 6;
        constexpr int kHeaderTextInset = kDisclosureInset + kDisclosureSize + kDisclosureToTextGap;
        constexpr int kHeaderTextRightInset = kTextRightInset + kActiveDotSize + 10;
        constexpr int kChildTextInset = kChildIconInset + kIconSize + kChildIconToTextGap;
        constexpr int kPageMinimumHeight = 32;
        constexpr int kHeaderMinimumHeight = 36;
        constexpr int kPageTextVerticalInset = 6;
        constexpr int kHeaderTextVerticalInset = 8;
        /// 每个分组在标题上方留出的呼吸间距；单页同名分组没有标题时由首个页面继承这段间距
        constexpr int kSectionLeadGap = 12;

        bool sameIdentity(const QVariant &left, const QVariant &right)
        {
            return left.isValid() && right.isValid() && left.userType() == right.userType() && left == right;
        }

        /// 展开箭头：向下的折角表示展开，向右的折角表示折叠；只用线条，不依赖平台图标主题
        void drawDisclosure(QPainter *painter, const QPointF &center, const bool collapsed, const QColor &ink, const bool highContrast)
        {
            constexpr qreal half = 3.4;
            constexpr qreal offset = 1.6;
            QPainterPath path;
            if (collapsed)
            {
                path.moveTo(center.x() - offset, center.y() - half);
                path.lineTo(center.x() + offset + 0.4, center.y());
                path.lineTo(center.x() - offset, center.y() + half);
            }
            else
            {
                path.moveTo(center.x() - half, center.y() - offset);
                path.lineTo(center.x(), center.y() + offset + 0.4);
                path.lineTo(center.x() + half, center.y() - offset);
            }
            painter->setPen(QPen{ink, highContrast ? 2.0 : 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin});
            painter->setBrush(Qt::NoBrush);
            painter->drawPath(path);
        }

        /// 目录项自绘：分组标题读作标题，子项读作导航项；各自的悬停、按下与归属反馈互不混用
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
                // 标题行故意不设 ItemIsEnabled，以免被键盘或鼠标当成普通选项；因此标题的可用态要跟随视图本身。
                const bool enabled = header ? (opt.widget == nullptr || opt.widget->isEnabled())
                                            : (opt.state & QStyle::State_Enabled) != 0;
                bool hovered = index.data(kHoverRole).toBool() && enabled;
                bool pressed = index.data(kPressedRole).toBool() && enabled;
                const bool selected = (opt.state & QStyle::State_Selected) != 0;
                const bool active = header && index.data(kActiveRole).toBool();
                const bool collapsed = header && index.data(kCollapsedRole).toBool();
                const int leadGap = header || index.data(kLeadGapRole).toBool() ? kSectionLeadGap : 0;
                const QRectF bounds{opt.rect};
                const QRectF row{bounds.left(), bounds.top() + leadGap, bounds.width(), bounds.height() - leadGap};
                const bool highContrast = activeThemeKind() == ThemeKind::HighContrast;
                painter->save();
                painter->setRenderHint(QPainter::Antialiasing, true);
                // 先铺满行底：标题没有整行高亮，未铺底时视口露出的会是透明/未定义的抓帧像素。
                painter->fillRect(opt.rect, palette.surface);
                if (header)
                {
                    // 父级没有整行选中底：常态只是一个标题，悬停与按下只点亮箭头底座，
                    // 当前所在分组用 accentSoft 底座 + 主色箭头 + 右侧圆点标出归属。
                    const QRectF chip{row.left() + kDisclosureInset, row.center().y() - kDisclosureSize / 2.0,
                                      kDisclosureSize, kDisclosureSize};
                    QColor chipFill = Qt::transparent;
                    bool hasChip = false;
                    if (pressed)
                    {
                        chipFill = palette.pressed;
                        hasChip = true;
                    }
                    else if (hovered)
                    {
                        chipFill = palette.hover;
                        hasChip = true;
                    }
                    else if (active)
                    {
                        chipFill = palette.accentSoft;
                        hasChip = true;
                    }
                    if (hasChip)
                    {
                        const QPen chipOutline = active && highContrast
                                ? QPen{palette.accent, static_cast<qreal>(themeBorderWidth(ThemeKind::HighContrast))}
                                : QPen{Qt::NoPen};
                        Core::paintContinuousCorner(*painter, chip, Core::cornerShapeFor(Core::CornerRole::Compact, chip.size()), chipFill, chipOutline);
                    }
                    const QColor ink = !enabled ? palette.secondaryText : active ? palette.accent : (hovered || pressed) ? palette.text : palette.secondaryText;
                    drawDisclosure(painter, chip.center(), collapsed, ink, highContrast);
                    if (active)
                    {
                        const QPointF dot{row.right() - kTextRightInset - kActiveDotSize / 2.0, row.center().y()};
                        painter->setPen(Qt::NoPen);
                        painter->setBrush(enabled ? palette.accent : palette.secondaryText);
                        painter->drawEllipse(dot, kActiveDotSize / 2.0, kActiveDotSize / 2.0);
                    }
                    painter->setFont(opt.font);
                    painter->setPen(enabled ? palette.text : palette.secondaryText);
                    const QRectF textBounds{row.left() + kHeaderTextInset, row.top(),
                                            row.width() - kHeaderTextInset - kHeaderTextRightInset, row.height()};
                    const QFontMetrics metrics{opt.font};
                    painter->drawText(textBounds, Qt::AlignLeft | Qt::AlignVCenter,
                                      metrics.elidedText(opt.text, Qt::ElideRight, static_cast<int>(textBounds.width())));
                }
                else
                {
                    // 高对比度保留满宽描边，其余主题用内缩的暖中性圆角底作为选中、悬停与按下反馈。
                    const QRectF pill = highContrast ? row : row.adjusted(8.0, 2.0, -8.0, -2.0);
                    const Core::CornerShape pillShape = Core::cornerShapeFor(Core::CornerRole::Compact, row.size());
                    QColor fillColor = palette.surface;
                    if (pressed)
                    {
                        fillColor = palette.pressed;
                    }
                    else if (selected)
                    {
                        fillColor = palette.accentSoft;
                    }
                    else if (hovered)
                    {
                        fillColor = palette.hover;
                    }
                    const QPen outline = selected && highContrast
                            ? QPen{palette.accent, static_cast<qreal>(themeBorderWidth(ThemeKind::HighContrast))}
                            : QPen{Qt::NoPen};
                    Core::paintContinuousCorner(*painter, pill, pillShape, fillColor, outline);
                    const bool emphasized = enabled && (selected || hovered || pressed);
                    painter->setFont(opt.font);
                    painter->setPen(emphasized ? palette.text : palette.secondaryText);
                    const QRectF textBounds{row.left() + kChildTextInset, row.top(),
                                            row.width() - kChildTextInset - kTextRightInset, row.height()};
                    const QFontMetrics metrics{opt.font};
                    painter->drawText(textBounds, Qt::AlignLeft | Qt::AlignVCenter,
                                      metrics.elidedText(opt.text, Qt::ElideRight, static_cast<int>(textBounds.width())));
                    if (!opt.icon.isNull())
                    {
                        // 静息子项的图标也压轻一档，悬停、按下与选中时回到实色；高对比度不降对比。
                        if (!enabled || emphasized || highContrast)
                        {
                            painter->setOpacity(1.0);
                        }
                        else
                        {
                            painter->setOpacity(0.78);
                        }
                        const QRect iconBounds{opt.rect.left() + kChildIconInset, static_cast<int>(row.center().y() - kIconSize / 2.0),
                                               kIconSize, kIconSize};
                        opt.icon.paint(painter, iconBounds, Qt::AlignCenter, enabled ? QIcon::Normal : QIcon::Disabled);
                    }
                }
                if (leadGap > 0 && index.data(kLeadGapRole).toBool())
                {
                    // 无标题的单页分组：顶部分隔线把独立页面与上一组子项分开
                    const QRect line{opt.rect.left() + kChildIconInset, opt.rect.top(), opt.rect.width() - kChildIconInset - kDisclosureInset, 1};
                    painter->fillRect(line, palette.border);
                }
                painter->restore();
            }

            QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
            {
                QStyleOptionViewItem opt{option};
                initStyleOption(&opt, index);
                const QFontMetrics metrics{opt.font};
                const bool header = index.data(kHeaderRole).toBool();
                const bool lead = header || index.data(kLeadGapRole).toBool();
                const int verticalInset = header ? kHeaderTextVerticalInset : kPageTextVerticalInset;
                const int height = std::max(header ? kHeaderMinimumHeight : kPageMinimumHeight, metrics.height() + 2 * verticalInset)
                        + (lead ? kSectionLeadGap : 0);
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
        setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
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
        item->setData(kFilterVisibleRole, true);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        item->setFont(font());
        if (!iconName.isEmpty())
        {
            item->setIcon(QIcon{QStringLiteral(":/icons/%1.svg").arg(iconName)});
        }
        insertItem(insertAt, item);
        group->pages.append(item);
        m_entries.append(Entry{pageId, item});
        applyEntryFonts();
        updateSectionHeaders();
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
        if (item == nullptr || !item->data(kFilterVisibleRole).toBool())
        {
            return false;
        }
        m_updating = true;
        // 先立当前身份再刷新分组：折叠的分组因选中项回归而展开，之后才可能选中那一行
        m_currentId = pageId;
        updateSectionHeaders();
        setCurrentItem(item, QItemSelectionModel::ClearAndSelect);
        m_updating = false;
        viewport()->update();
        return true;
    }

    QList<QVariant> SettingsNavigation::visiblePageIds() const
    {
        QList<QVariant> ids;
        for (int row = 0; row < count(); ++row)
        {
            const QListWidgetItem *item = this->item(row);
            // 搜索匹配与折叠是两回事：被用户折进分组的页面仍算可见匹配，搜索选中它时会自动展开分组
            if (item->data(kFilterVisibleRole).toBool() && (item->flags() & Qt::ItemIsSelectable) != 0)
            {
                ids.append(item->data(kPageIdRole));
            }
        }
        return ids;
    }

    bool SettingsNavigation::isSectionExpanded(const QString &section) const
    {
        const Section *group = findSection(section);
        return group == nullptr || !group->collapsed;
    }

    void SettingsNavigation::setEntryVisible(const QVariant &pageId, const bool visible)
    {
        QListWidgetItem *item = findEntryItem(pageId);
        if (item == nullptr)
        {
            return;
        }
        item->setData(kFilterVisibleRole, visible);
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
        updateSectionHeaders();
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
            updateSectionHeaders();
            viewport()->update();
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
        updateSectionHeaders();
        viewport()->update();
        emit userActivated(id);
    }

    void SettingsNavigation::updateSectionHeaders()
    {
        bool hasPreviousGroup = false;
        for (Section &section: m_sections)
        {
            int visibleCount = 0;
            QListWidgetItem *onlyVisible = nullptr;
            bool active = false;
            for (QListWidgetItem *page: section.pages)
            {
                if (!page->data(kFilterVisibleRole).toBool())
                {
                    continue;
                }
                ++visibleCount;
                if (onlyVisible == nullptr)
                {
                    onlyVisible = page;
                }
                active = active || sameIdentity(page->data(kPageIdRole), m_currentId);
            }
            const bool headerHidden = visibleCount == 0 || (visibleCount == 1 && onlyVisible->text() == section.name);
            // 当前选中项所在分组始终保持展开，折叠只发生在别的分组上
            if (active)
            {
                section.collapsed = false;
            }
            const bool collapsed = !headerHidden && section.collapsed && visibleCount > 1;
            section.header->setHidden(headerHidden);
            section.header->setData(kActiveRole, !headerHidden && active);
            section.header->setData(kCollapsedRole, collapsed);
            section.header->setData(kLeadGapRole, true);
            if (headerHidden)
            {
                section.header->setData(kHoverRole, false);
                section.header->setData(kPressedRole, false);
            }
            bool firstChild = true;
            for (QListWidgetItem *page: section.pages)
            {
                const bool filterVisible = page->data(kFilterVisibleRole).toBool();
                const bool pageHidden = !filterVisible || collapsed;
                page->setHidden(pageHidden);
                // 标题隐藏的单页分组继承分组的顶部呼吸间距，使它与普通分组之间仍有清楚的段落感
                page->setData(kLeadGapRole, headerHidden && filterVisible && firstChild && hasPreviousGroup);
                if (filterVisible && firstChild)
                {
                    firstChild = false;
                }
                if (pageHidden)
                {
                    page->setData(kHoverRole, false);
                    page->setData(kPressedRole, false);
                }
            }
            hasPreviousGroup = hasPreviousGroup || !headerHidden;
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
        // 分组标题比子项大一档并加粗：字号、字重与颜色三层同时拉开差距
        QFont headerFont = pageFont;
        if (headerFont.pointSize() > 0)
        {
            headerFont.setPointSize(std::max(headerFont.pointSize(), kTextRolePointSizeBody + 1));
        }
        headerFont.setWeight(QFont::Bold);
        for (const Section &section: m_sections)
        {
            section.header->setFont(headerFont);
            for (QListWidgetItem *page: section.pages)
            {
                page->setFont(pageFont);
            }
        }
    }

    void SettingsNavigation::toggleSection(QListWidgetItem *header)
    {
        for (Section &section: m_sections)
        {
            if (section.header != header)
            {
                continue;
            }
            if (section.collapsed)
            {
                section.collapsed = false;
            }
            else
            {
                // 当前选中项所在分组不收起；只有多页的标题分组才可折叠
                if (header->data(kActiveRole).toBool() || header->isHidden())
                {
                    return;
                }
                int visibleCount = 0;
                for (const QListWidgetItem *page: section.pages)
                {
                    visibleCount += page->data(kFilterVisibleRole).toBool() ? 1 : 0;
                }
                if (visibleCount <= 1)
                {
                    return;
                }
                section.collapsed = true;
            }
            updateSectionHeaders();
            viewport()->update();
            return;
        }
    }

    void SettingsNavigation::clearPressed()
    {
        if (m_pressedItem != nullptr)
        {
            m_pressedItem->setData(kPressedRole, false);
            m_pressedItem = nullptr;
        }
        m_pressedId = QVariant{};
        viewport()->update();
    }

    void SettingsNavigation::mousePressEvent(QMouseEvent *event)
    {
        if (event->button() == Qt::LeftButton)
        {
            clearPressed();
            if (QListWidgetItem *item = itemAt(event->position().toPoint());
                item != nullptr && !item->isHidden() &&
                ((item->flags() & Qt::ItemIsSelectable) != 0 || item->data(kHeaderRole).toBool()))
            {
                m_pressedItem = item;
                if ((item->flags() & Qt::ItemIsSelectable) != 0)
                {
                    m_pressedId = item->data(kPageIdRole);
                }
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
            QListWidgetItem *pressed = m_pressedItem;
            const bool onHeader = pressed != nullptr && pressed->data(kHeaderRole).toBool();
            clearPressed();
            if (onHeader && pressed == itemAt(event->position().toPoint()) && !pressed->isHidden())
            {
                toggleSection(pressed);
            }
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
                for (Section &section: m_sections)
                {
                    section.header->setData(kHoverRole, false);
                    for (QListWidgetItem *page: section.pages)
                    {
                        page->setData(kHoverRole, false);
                    }
                }
                viewport()->update();
            }
            else if (event->type() == QEvent::MouseMove || event->type() == QEvent::HoverMove || event->type() == QEvent::HoverEnter)
            {
                const QPoint position = event->type() == QEvent::MouseMove
                        ? static_cast<QMouseEvent *>(event)->position().toPoint()
                        : static_cast<QHoverEvent *>(event)->position().toPoint();
                QListWidgetItem *hovered = itemAt(position);
                if (hovered != nullptr && hovered->isHidden())
                {
                    hovered = nullptr;
                }
                for (Section &section: m_sections)
                {
                    // 父级与子项各自记录自己的悬停：标题悬停只点亮展开箭头底座，子项悬停才铺整行胶囊
                    section.header->setData(kHoverRole, hovered == section.header);
                    for (QListWidgetItem *page: section.pages)
                    {
                        page->setData(kHoverRole, hovered == page);
                    }
                }
                viewport()->update();
            }
        }
        return ListWidget::eventFilter(watched, event);
    }
} // namespace GyanisScribe::Gui
