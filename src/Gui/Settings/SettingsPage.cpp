#include "Gui/Settings/SettingsPage.h"

#include "Gui/Controls/ScrollBar.h"
#include "Gui/Settings/SettingsSection.h"
#include "Gui/Theme/DesignTokens.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QScrollArea>
#include <QVBoxLayout>

#include <algorithm>

namespace
{
    /// 列内文字相对网格的内缩；与设置行的文字起点共线。
    constexpr int kColumnTextInset = GyanisScribe::Gui::kSpacingLarge;
    /// 页头内部上下留白：下方 16px 保证说明与滚动正文之间的呼吸。
    constexpr int kHeaderTopPadding    = 28;
    constexpr int kHeaderBottomPadding = GyanisScribe::Gui::kSpacingLarge;
    /// 正文底部留白：滚到底时最后一条设置不贴视口下缘。
    constexpr int kBodyBottomPadding = 24;
    constexpr int kBetweenSections = 2 * GyanisScribe::Gui::kSpacingLarge;

    /**
     * @brief 给页头与正文各加一层左右留白，内部列限宽并左对齐
     * @param content 最大宽 820 的页头或正文内容
     * @param insetLayout 外层布局，返回给页壳用于切档
     * @return 已挂好内容的外层容器
     * @note 横排的尾项吃掉列限宽之后的剩余宽度；列自身保持 Expanding，但设布局对齐
     *       会让Qt按 sizeHint 压扁折行标签，所以限宽与左对齐都放进布局里处理。
     */
    QWidget *wrapColumn(QWidget *content, QHBoxLayout *&insetLayout, QWidget *parent)
    {
        auto *outer = new QWidget(parent);
        outer->setAttribute(Qt::WA_TranslucentBackground);
        insetLayout = new QHBoxLayout(outer);
        insetLayout->setSpacing(0);
        content->setMaximumWidth(GyanisScribe::Gui::kSettingsPageMaxContentWidth);
        // 高度自己的内容说了算；宽度把两侧留白之外的可用宽度交给列。
        content->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        insetLayout->addWidget(content, 1);
        insetLayout->addStretch();
        return outer;
    }
} // namespace

namespace GyanisScribe::Gui
{
    SettingsPage::SettingsPage(const QString &title, const QString &intro, QWidget *parent) : QWidget(parent)
    {
        setAttribute(Qt::WA_TranslucentBackground);
        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(0);

        m_header = new QWidget;
        m_header->setAttribute(Qt::WA_TranslucentBackground);
        auto *headerOuter = new QVBoxLayout(m_header);
        headerOuter->setContentsMargins(0, kHeaderTopPadding, 0, kHeaderBottomPadding);
        headerOuter->setSpacing(0);

        // 页头与正文各自一层横边距；共享这一属性，切档时同步。
        auto *headerColumn = new QWidget(m_header);
        headerColumn->setAttribute(Qt::WA_TranslucentBackground);
        auto *headerColumnLayout = new QVBoxLayout(headerColumn);
        headerColumnLayout->setContentsMargins(kColumnTextInset, 0, kColumnTextInset, 0);
        headerColumnLayout->setSpacing(kSpacingSmall);

        m_title = new QLabel(title, headerColumn);
        m_title->setObjectName(QStringLiteral("pageTitle"));
        m_title->setWordWrap(true);
        m_title->setTextFormat(Qt::PlainText);
        applyTextRole(*m_title, TextRole::PageTitle);
        m_title->setAccessibleName(title);

        m_intro = new QLabel(intro, headerColumn);
        m_intro->setObjectName(QStringLiteral("pageHint"));
        m_intro->setWordWrap(true);
        m_intro->setTextFormat(Qt::PlainText);
        applyTextRole(*m_intro, TextRole::Body);
        m_intro->setAccessibleName(intro);
        m_title->setAccessibleDescription(intro);
        if (intro.isEmpty())
        {
            m_intro->hide();
        }
        headerColumnLayout->addWidget(m_title);
        headerColumnLayout->addWidget(m_intro);
        headerOuter->addWidget(wrapColumn(headerColumn, m_headerOuter, m_header));
        root->addWidget(m_header);

        m_scroll = new QScrollArea;
        m_scroll->setObjectName(QStringLiteral("settingsScroll"));
        m_scroll->setFrameShape(QFrame::NoFrame);
        m_scroll->setFocusPolicy(Qt::NoFocus);
        m_scroll->setWidgetResizable(true);
        m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        m_scroll->setVerticalScrollBar(new ScrollBar{Qt::Vertical, m_scroll});
        m_scroll->setHorizontalScrollBar(new ScrollBar{Qt::Horizontal, m_scroll});
        // 样式表已把滚动区及视口设为透明；只关自动填底，不设 WA_TranslucentBackground。
        // 后者同时禁用系统背景绘制，抓帧时视口会露出未绘制的缓冲色。
        m_scroll->viewport()->setAutoFillBackground(false);
        m_scroll->setAutoFillBackground(false);
        m_scroll->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

        m_content = new QWidget;
        m_content->setObjectName(QStringLiteral("settingsPageContent"));
        m_content->setAutoFillBackground(false);
        m_contentBody = new QVBoxLayout(m_content);
        m_contentBody->setContentsMargins(0, 0, 0, kBodyBottomPadding);
        m_contentBody->setSpacing(0);
        // 视口有富余高度时内容仍按行的自然高度排；否则可纵扩的行会被拉开。
        m_contentBody->setAlignment(Qt::AlignTop);
        m_scroll->setWidget(m_content);
        root->addWidget(wrapColumn(m_scroll, m_scrollOuter, this), 1);
        setCompact(false);
    }

    void SettingsPage::setCompact(const bool compact)
    {
        const int inset = compact ? kSettingsBodyInsetCompact : kSettingsBodyInsetWide;
        m_headerOuter->setContentsMargins(inset, 0, inset, 0);
        m_scrollOuter->setContentsMargins(inset, 0, inset, 0);
    }

    SettingsSection *SettingsPage::addSection(const QString &title, const QString &description)
    {
        auto *section = new SettingsSection(title, description);
        const int insertionIndex = m_contentBody->indexOf(m_sections.isEmpty() ? nullptr : m_sections.last()) + 1;
        const int sectionIndex = insertionIndex + (m_sections.isEmpty() ? 0 : 1);
        if (!m_sections.isEmpty())
        {
            m_contentBody->insertSpacerItem(insertionIndex, new QSpacerItem(0, kBetweenSections, QSizePolicy::Minimum, QSizePolicy::Fixed));
        }
        m_contentBody->insertWidget(sectionIndex, section);
        m_sections.append(section);
        connect(section, &SettingsSection::preferredColumnsChanged, this, [this]
        {
            int width = 0;
            for (SettingsSection *item: std::as_const(m_sections))
            {
                for (SettingsRow *row: item->rows(true))
                {
                    width = std::max(width, row->preferredColumnWidth());
                }
            }
            if (width == m_nextColumnWidth)
            {
                return;
            }
            m_nextColumnWidth = width;
            for (SettingsSection *item: std::as_const(m_sections))
            {
                for (SettingsRow *row: item->rows(true))
                {
                    row->setInlineColumnWidth(width);
                }
            }
            updateGeometry();
            update();
        });
        return section;
    }

    QList<SettingsSection *> SettingsPage::sections() const
    {
        return m_sections;
    }

    bool SettingsPage::applySearchFilter(const QStringView query)
    {
        const QString needle = query.trimmed().toString();
        const bool wholePage = !needle.isEmpty() && m_title->text().contains(needle, Qt::CaseInsensitive);
        bool anyMatch = wholePage;
        for (SettingsSection *section: std::as_const(m_sections))
        {
            section->setSearchFilter(needle, wholePage);
            anyMatch = anyMatch || !section->isHidden();
        }
        return needle.isEmpty() || anyMatch;
    }

    void SettingsPage::addBodyWidget(QWidget *widget)
    {
        if (widget == nullptr)
        {
            return;
        }
        m_contentBody->addWidget(widget);
    }

    QLabel *SettingsPage::titleLabel() const
    {
        return m_title;
    }

    QLabel *SettingsPage::introLabel() const
    {
        return m_intro;
    }

    QScrollArea *SettingsPage::scrollArea() const
    {
        return m_scroll;
    }

    QWidget *SettingsPage::contentWidget() const
    {
        return m_content;
    }
} // namespace GyanisScribe::Gui
