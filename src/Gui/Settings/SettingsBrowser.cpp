#include "Gui/Settings/SettingsBrowser.h"

#include "Base/Text.h"
#include "Gui/Controls/Button.h"
#include "Gui/Settings/SettingsNavigation.h"
#include "Gui/Settings/SettingsPage.h"
#include "Gui/Settings/SettingsSearchEdit.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/DesignTokens.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPointer>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <utility>

namespace
{
    using namespace GyanisScribe::Gui;
    constexpr int kDirectoryPadding = kSpacingLarge;

    /** @brief 目录的 surface 底与右侧细分隔线由当前主题绘制，不创建额外卡片。 */
    class SettingsDirectory final : public QWidget
    {
    public:
        using QWidget::QWidget;

    protected:
        void paintEvent(QPaintEvent *event) override
        {
            QWidget::paintEvent(event);
            QPainter painter{this};
            const ThemePalette &palette = activePalette();
            const int border = themeBorderWidth(activeThemeKind());
            painter.fillRect(rect(), palette.surface);
            painter.fillRect(QRect(width() - border, 0, border, height()), palette.border);
        }
    };
} // namespace

namespace GyanisScribe::Gui
{
    SettingsBrowser::SettingsBrowser(QWidget *parent) : QWidget(parent)
    {
        setObjectName(QStringLiteral("settingsBrowser"));
        auto *root = new QHBoxLayout(this);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(0);

        auto *directory = new SettingsDirectory(this);
        m_directory = directory;
        m_directory->setObjectName(QStringLiteral("settingsDirectory"));
        m_directory->setFixedWidth(kSettingsNavWidthWide);
        auto *directoryLayout = new QVBoxLayout(m_directory);
        directoryLayout->setContentsMargins(0, kDirectoryPadding, 0, kDirectoryPadding);
        directoryLayout->setSpacing(kSpacingSmall);
        auto *searchHost = new QWidget(m_directory);
        searchHost->setAttribute(Qt::WA_TranslucentBackground);
        auto *searchLayout = new QHBoxLayout(searchHost);
        searchLayout->setContentsMargins(kSpacingLarge, 0, kSpacingLarge, 0);
        searchLayout->setSpacing(0);
        m_search = new SettingsSearchEdit(searchHost);
        m_search->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        searchLayout->addWidget(m_search);
        directoryLayout->addWidget(searchHost);
        m_navigation = new SettingsNavigation(m_directory);
        directoryLayout->addWidget(m_navigation, 1);
        root->addWidget(m_directory);

        m_stack = new QStackedWidget(this);
        m_stack->setObjectName(QStringLiteral("settingsContentStack"));
        root->addWidget(m_stack, 1);
        m_emptyState = new QWidget(m_stack);
        m_emptyState->setObjectName(QStringLiteral("settingsEmptyState"));
        auto *emptyOuter = new QVBoxLayout(m_emptyState);
        emptyOuter->setContentsMargins(0, 0, 0, 0);
        auto *emptyColumn = new QWidget(m_emptyState);
        emptyColumn->setAttribute(Qt::WA_TranslucentBackground);
        auto *emptyLayout = new QVBoxLayout(emptyColumn);
        emptyLayout->setContentsMargins(0, 0, 0, 0);
        emptyLayout->setSpacing(kSpacingMedium);
        emptyLayout->setAlignment(Qt::AlignCenter);
        auto *message = new QLabel(Base::uiText("没有匹配的设置"), emptyColumn);
        message->setObjectName(QStringLiteral("settingsSearchEmptyMessage"));
        message->setAlignment(Qt::AlignCenter);
        applyTextRole(*message, TextRole::Body);
        auto *reset = new Button(Base::uiText("清空搜索"), emptyColumn);
        reset->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        reset->setAccessibleName(Base::uiText("清空搜索"));
        emptyLayout->addWidget(message, 0, Qt::AlignCenter);
        emptyLayout->addWidget(reset, 0, Qt::AlignCenter);
        emptyOuter->addWidget(emptyColumn, 1);
        m_stack->addWidget(m_emptyState);

        connect(reset, &QPushButton::clicked, this, &SettingsBrowser::clearQuery);
        connect(m_search, &QLineEdit::textChanged, this, [this](const QString &)
        {
            refreshSearch();
        });
        connect(m_navigation, &SettingsNavigation::userActivated, this, [this](const QVariant &pageId)
        {
            if (m_syncing)
            {
                return;
            }
            open(pageId);
        });
    }

    qsizetype SettingsBrowser::entryIndex(const QVariant &pageId) const
    {
        if (!pageId.isValid())
        {
            return -1;
        }
        for (qsizetype index = 0; index < m_pages.size(); ++index)
        {
            if (m_pageIds.at(index) == pageId)
            {
                return index;
            }
        }
        return -1;
    }

    void SettingsBrowser::addPage(const QVariant &pageId, const QString &section, const QString &title,
                                  const QString &iconName, SettingsPage *page)
    {
        if (!pageId.isValid() || page == nullptr || entryIndex(pageId) >= 0)
        {
            return;
        }
        m_pageIds.append(pageId);
        m_pages.append(page);
        m_builders.emplace_back();
        m_matches.append(true);
        m_stack->addWidget(page);
        m_navigation->addEntry(pageId, section, title, iconName);
        page->setCompact(m_compact);
        if (!m_currentId.isValid())
        {
            applySelection(pageId, true);
        }
    }

    void SettingsBrowser::addLazyPage(const QVariant &pageId, const QString &section, const QString &title, const QString &iconName,
                                      std::function<SettingsPage *()> buildPage)
    {
        if (!pageId.isValid() || !buildPage || entryIndex(pageId) >= 0)
        {
            return;
        }
        m_pageIds.append(pageId);
        m_pages.append(nullptr);
        m_builders.append(std::move(buildPage));
        m_matches.append(true);
        m_navigation->addEntry(pageId, section, title, iconName);
        if (!m_currentId.isValid())
        {
            applySelection(pageId, true);
        }
    }

    SettingsPage *SettingsBrowser::ensurePage(const qsizetype index)
    {
        if (index < 0 || index >= m_pages.size())
        {
            return nullptr;
        }
        if (m_pages.at(index) != nullptr)
        {
            return m_pages.at(index);
        }
        const auto &builder = m_builders.at(index);
        SettingsPage *page   = builder ? builder() : nullptr;
        if (page == nullptr)
        {
            return nullptr;
        }
        m_pages[index] = page;
        m_stack->addWidget(page);
        page->setCompact(m_compact);
        return page;
    }

    void SettingsBrowser::open(const QVariant &pageId)
    {
        const qsizetype index = entryIndex(pageId);
        if (index >= 0)
        {
            if (!m_matches.at(index))
            {
                m_search->clear();
            }
            applySelection(pageId, true);
        }
    }

    void SettingsBrowser::setPageIcon(const QVariant &pageId, const QIcon &icon)
    {
        m_navigation->setEntryIcon(pageId, icon);
    }

    void SettingsBrowser::focusSearch()
    {
        m_search->setFocus(Qt::TabFocusReason);
        m_search->selectAll();
    }

    void SettingsBrowser::setCompact(const bool compact)
    {
        const int width = compact ? kSettingsNavWidthCompact : kSettingsNavWidthWide;
        m_directory->setFixedWidth(width);
        m_navigation->setCompact(compact);
        m_compact = compact;
        for (SettingsPage *page: std::as_const(m_pages))
        {
            if (page != nullptr)
            {
                page->setCompact(compact);
            }
        }
    }

    QVariant SettingsBrowser::currentPageId() const
    {
        return m_currentId;
    }

    SettingsPage *SettingsBrowser::currentPage() const
    {
        const qsizetype index = entryIndex(m_currentId);
        return index >= 0 ? m_pages.at(index) : nullptr;
    }

    SettingsNavigation *SettingsBrowser::navigation() const
    {
        return m_navigation;
    }

    SettingsSearchEdit *SettingsBrowser::searchEdit() const
    {
        return m_search;
    }

    void SettingsBrowser::applySelection(const QVariant &pageId, const bool visible)
    {
        if (!visible)
        {
            m_stack->setCurrentWidget(m_emptyState);
            return;
        }
        const qsizetype index = entryIndex(pageId);
        if (index < 0 || !m_matches.at(index))
        {
            return;
        }
        if (ensurePage(index) == nullptr)
        {
            return;
        }
        m_currentId = pageId;
        m_stack->setCurrentWidget(m_pages.at(index));
        m_syncing = true;
        [[maybe_unused]] const bool selected = m_navigation->selectPage(pageId);
        m_syncing = false;
        if (m_notifiedId != pageId)
        {
            m_notifiedId = pageId;
            emit currentPageChanged(pageId);
        }
    }

    void SettingsBrowser::refreshSearch()
    {
        const QString query = m_search->text();
        QPointer<QWidget> focused = QApplication::focusWidget();
        if (!query.trimmed().isEmpty())
        {
            // 搜索要对真实页头与分节做匹配：没打开过的页到这一步才构建
            for (qsizetype index = 0; index < m_pages.size(); ++index)
            {
                [[maybe_unused]] SettingsPage *built = ensurePage(index);
            }
        }
        for (qsizetype index = 0; index < m_pages.size(); ++index)
        {
            SettingsPage *page  = m_pages.at(index);
            // 空查询也要交给已建页面：它们要把上一次搜索藏起来的行与分节放回来；没建过的页面本来就没有过滤状态
            const bool matched = page != nullptr ? page->applySearchFilter(query) : query.trimmed().isEmpty();
            m_matches[index] = matched;
            m_syncing = true;
            m_navigation->setEntryVisible(m_pageIds.at(index), matched);
            m_syncing = false;
        }

        const QVariant current = m_currentId;
        const qsizetype currentIndex = entryIndex(current);
        if (currentIndex >= 0 && m_matches.at(currentIndex))
        {
            applySelection(current, true);
        }
        else
        {
            const QList<QVariant> matches = m_navigation->visiblePageIds();
            if (!matches.isEmpty())
            {
                applySelection(matches.first(), true);
            }
            else
            {
                applySelection(QVariant{}, false);
            }
        }
        if (focused != nullptr && !focused->isVisible())
        {
            focusSearch();
        }
    }

    void SettingsBrowser::clearQuery()
    {
        if (!m_search->text().isEmpty())
        {
            m_search->clear();
        }
        focusSearch();
    }
} // namespace GyanisScribe::Gui
