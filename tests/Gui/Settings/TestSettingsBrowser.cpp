// 设置浏览器：只按可见名称筛选，保留真实页面、值和键盘焦点。
#include "Gui/Controls/Button.h"
#include "Gui/Controls/CheckBox.h"
#include "Gui/Controls/ComboBox.h"
#include "Gui/Controls/LineEdit.h"
#include "Gui/Settings/SettingsBrowser.h"
#include "Gui/Settings/SettingsNavigation.h"
#include "Gui/Settings/SettingsPage.h"
#include "Gui/Settings/SettingsRow.h"
#include "Gui/Settings/SettingsSearchEdit.h"
#include "Gui/Settings/SettingsSection.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/ThemeManager.h"
#include "SettingsGuiTestSupport.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QPalette>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QSize>
#include <QStringList>
#include <QTest>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

using GyanisScribe::Gui::activeThemeKind;
using GyanisScribe::Gui::Button;
using GyanisScribe::Gui::ComboBox;
using GyanisScribe::Gui::LineEdit;
using GyanisScribe::Gui::SettingsBrowser;
using GyanisScribe::Gui::SettingsPage;
using GyanisScribe::Gui::SettingsRow;
using GyanisScribe::Gui::SettingsSearchEdit;
using GyanisScribe::Gui::SettingsSection;
using GyanisScribe::Gui::setTextThemeKind;
using GyanisScribe::Gui::ThemeKind;
using SettingsGuiTestSupport::applyTheme;
using SettingsGuiTestSupport::settle;

namespace
{
    struct Catalog
    {
        QList<SettingsPage *> pages;
        QList<SettingsRow *> rows;
        QList<SettingsSection *> groups;
        SettingsPage *general = nullptr;
        SettingsPage *memory = nullptr;
        SettingsPage *history = nullptr;
        SettingsPage *shortcut = nullptr;
        SettingsRow *appearance = nullptr;
        SettingsRow *ocrEngine = nullptr;
        SettingsRow *color = nullptr;
        SettingsRow *language = nullptr;
        SettingsRow *recordGeneral = nullptr;
        SettingsRow *model = nullptr;
        SettingsRow *memoryAlias = nullptr;
        SettingsRow *recordShortcut = nullptr;
        LineEdit *draft = nullptr;
        QLineEdit *historyFilter = nullptr;
        QLineEdit *memoryFilter = nullptr;
    };

    SettingsRow *addStandardRow(SettingsSection *group, Catalog &catalog, const QString &title, QWidget *field,
                               const QString &description = {}, const QStringList &aliases = {})
    {
        SettingsRow *row = group->addRow(title, description, field, GyanisScribe::Gui::SettingsRowPlacement::Inline, aliases);
        catalog.rows.append(row);
        return row;
    }

    Catalog addCatalog(SettingsBrowser &browser)
    {
        Catalog catalog;
        catalog.general = new SettingsPage(QStringLiteral("通用"), QStringLiteral("管理界面语言与历史记录。"));
        auto *interfaceGroup = catalog.general->addSection(QStringLiteral("界面与语言"));
        catalog.groups.append(interfaceGroup);
        catalog.draft = new LineEdit;
        catalog.draft->setText(QStringLiteral("未保存草稿"));
        catalog.draft->setToolTip(QStringLiteral("独特提示词"));
        catalog.appearance = addStandardRow(interfaceGroup, catalog, QStringLiteral("外观"), catalog.draft, QStringLiteral("独特说明词"));
        auto *language = new ComboBox;
        language->addItems({QStringLiteral("简体中文"), QStringLiteral("English")});
        catalog.language = addStandardRow(interfaceGroup, catalog, QStringLiteral("界面语言"), language, {}, {QStringLiteral("界面显示语言")});
        auto *indexGroup = catalog.general->addSection(QStringLiteral("识别与索引"));
        catalog.groups.append(indexGroup);
        catalog.ocrEngine = addStandardRow(indexGroup, catalog, QStringLiteral("OCR Engine"), new LineEdit);
        auto *color = new LineEdit;
        color->setText(QStringLiteral("独特路径数据"));
        catalog.color = addStandardRow(indexGroup, catalog, QStringLiteral("识别颜色"), color);
        auto *historyGroup = catalog.general->addSection(QStringLiteral("历史记录"));
        catalog.groups.append(historyGroup);
        catalog.recordGeneral = addStandardRow(historyGroup, catalog, QStringLiteral("记录设置"), new LineEdit);

        catalog.memory = new SettingsPage(QStringLiteral("记忆库"), QStringLiteral("管理记忆索引与模型。"));
        auto *memoryGroup = catalog.memory->addSection(QStringLiteral("索引"));
        catalog.groups.append(memoryGroup);
        auto *model = new ComboBox;
        model->addItems({QStringLiteral("默认模型"), QStringLiteral("本地模型")});
        catalog.model = addStandardRow(memoryGroup, catalog, QStringLiteral("记录索引模型"), model);
        auto *memoryCheck = new GyanisScribe::Gui::CheckBox;
        memoryCheck->setAccessibleName(QStringLiteral("记忆库搜索别名"));
        memoryCheck->setText(QStringLiteral("此值不应成为外显标题"));
        catalog.memoryAlias = addStandardRow(memoryGroup, catalog, QStringLiteral("启用记忆索引"), memoryCheck, {});
        catalog.memoryFilter = new QLineEdit(catalog.memory->contentWidget());
        catalog.memoryFilter->setText(QStringLiteral("记忆私有搜索词"));
        catalog.memory->addBodyWidget(catalog.memoryFilter);

        catalog.shortcut = new SettingsPage(QStringLiteral("快捷键"), QStringLiteral("管理全局与应用内快捷键。"));
        auto *shortcutGroup = catalog.shortcut->addSection(QStringLiteral("全局快捷键"));
        catalog.groups.append(shortcutGroup);
        catalog.recordShortcut = addStandardRow(shortcutGroup, catalog, QStringLiteral("截图快捷键"), new LineEdit, QStringLiteral("按下后开始截图"));

        catalog.history = new SettingsPage(QStringLiteral("历史"), QStringLiteral("查看已保存的截图历史。"));
        catalog.historyFilter = new QLineEdit(catalog.history->contentWidget());
        catalog.historyFilter->setText(QStringLiteral("历史私有搜索词"));
        catalog.history->addBodyWidget(catalog.historyFilter);

        catalog.pages = {catalog.general, catalog.memory, catalog.history, catalog.shortcut};
        for (SettingsPage *page: catalog.pages)
        {
            for (SettingsSection *section: page->sections())
            {
                for (SettingsRow *row: section->rows())
                {
                    EXPECT_NE(catalog.rows.indexOf(row), -1);
                }
            }
        }
        browser.addPage(QStringLiteral("opaque/general"), QStringLiteral("常规"), QStringLiteral("通用"), QStringLiteral("Settings"), catalog.general);
        browser.addPage(QStringLiteral("opaque/memory"), QStringLiteral("数据"), QStringLiteral("记忆库"), QStringLiteral("Memory"), catalog.memory);
        browser.addPage(QStringLiteral("opaque/history"), QStringLiteral("数据"), QStringLiteral("历史"), QStringLiteral("History"), catalog.history);
        browser.addPage(QStringLiteral("opaque/shortcut"), QStringLiteral("常规"), QStringLiteral("快捷键"), QStringLiteral("Hotkey"), catalog.shortcut);
        return catalog;
    }

    class SettingsBrowserTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            m_previousStyleSheet = qApp->styleSheet();
            m_previousPalette = qApp->palette();
            m_previousThemeKind = activeThemeKind();
            applyTheme(ThemeKind::Light);
        }

        void TearDown() override
        {
            setTextThemeKind(m_previousThemeKind);
            qApp->setPalette(m_previousPalette);
            qApp->setStyleSheet(m_previousStyleSheet);
        }

        struct Host : QWidget
        {
            Host()
            {
                setObjectName(QStringLiteral("appRoot"));
                resize(1180, 760);
                auto *outer = new QVBoxLayout(this);
                outer->setContentsMargins(0, 0, 0, 0);
                browser = new SettingsBrowser(this);
                outer->addWidget(browser);
                catalog = addCatalog(*browser);
                show();
                settle();
            }

            SettingsBrowser *browser = nullptr;
            Catalog catalog;
            int escapedToWindow = 0;

        protected:
            void keyPressEvent(QKeyEvent *event) override
            {
                if (event->key() == Qt::Key_Escape)
                {
                    ++escapedToWindow;
                }
                QWidget::keyPressEvent(event);
            }
        };

        static QList<QVariant> ids(const QStringList &values)
        {
            QList<QVariant> result;
            for (const QString &value: values)
            {
                result.append(value);
            }
            return result;
        }

        static bool rowShown(const SettingsRow *row)
        {
            return !row->isHidden() && row->isVisible();
        }

        static QStringList visibleLabels(const QWidget &root)
        {
            QStringList result;
            for (const QLabel *label: root.findChildren<QLabel *>())
            {
                if (label->isVisible())
                {
                    result.append(label->text());
                }
            }
            return result;
        }

    private:
        QString m_previousStyleSheet;
        QPalette m_previousPalette;
        ThemeKind m_previousThemeKind = ThemeKind::Light;
    };

    TEST_F(SettingsBrowserTest, TrimsAndMatchesVisibleNamesCaseInsensitively)
    {
        Host host;
        SettingsBrowser &browser = *host.browser;
        Catalog &catalog = host.catalog;
        SettingsSearchEdit *search = browser.searchEdit();
        ASSERT_NE(search, nullptr);
        EXPECT_EQ(search->objectName(), QStringLiteral("settingsSearch"));
        EXPECT_FALSE(search->placeholderText().isEmpty());
        EXPECT_FALSE(search->accessibleName().isEmpty());
        EXPECT_EQ(browser.navigation()->count(), 6);
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        EXPECT_EQ(browser.currentPage(), catalog.general);

        search->setText(QStringLiteral("  ocr e  "));
        settle();
        EXPECT_EQ(browser.navigation()->visiblePageIds(), ids({QStringLiteral("opaque/general")}));
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        EXPECT_TRUE(rowShown(catalog.ocrEngine));
        EXPECT_FALSE(catalog.ocrEngine->titleLabel()->isHidden());
        EXPECT_TRUE(catalog.appearance->isHidden());
        EXPECT_TRUE(catalog.color->isHidden());
        EXPECT_TRUE(catalog.language->isHidden());
        EXPECT_TRUE(catalog.recordGeneral->isHidden());
        EXPECT_TRUE(catalog.groups.at(0)->isHidden());
        EXPECT_FALSE(catalog.groups.at(1)->isHidden());
        EXPECT_TRUE(catalog.groups.at(2)->isHidden());

        search->setText(QStringLiteral("显示语言"));
        settle();
        EXPECT_FALSE(catalog.language->isHidden());
        EXPECT_FALSE(catalog.groups.at(0)->isHidden());
        EXPECT_TRUE(catalog.appearance->isHidden());
        EXPECT_TRUE(catalog.groups.at(1)->isHidden());
        EXPECT_TRUE(catalog.groups.at(2)->isHidden());

        search->setText(QStringLiteral("色"));
        settle();
        EXPECT_FALSE(catalog.color->isHidden());
        EXPECT_FALSE(catalog.groups.at(1)->isHidden());
        EXPECT_TRUE(catalog.groups.at(0)->isHidden());
        EXPECT_TRUE(catalog.ocrEngine->isHidden());

        search->setText(QStringLiteral("记忆库"));
        settle();
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/memory"));
        EXPECT_EQ(browser.currentPage(), catalog.memory);
        for (SettingsRow *row: catalog.memory->sections().first()->rows())
        {
            EXPECT_TRUE(rowShown(row));
        }
        EXPECT_EQ(catalog.general->isVisible(), false);
        EXPECT_FALSE(catalog.recordGeneral->isVisible());
        EXPECT_TRUE(catalog.general->sections().at(0)->isHidden());

        search->setText(QStringLiteral("记忆库搜索别名"));
        settle();
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/memory"));
        ASSERT_NE(catalog.memoryAlias, nullptr);
        EXPECT_TRUE(rowShown(catalog.memoryAlias));
        EXPECT_FALSE(rowShown(catalog.model));
        EXPECT_EQ(catalog.memoryAlias->field()->accessibleName(), QStringLiteral("记忆库搜索别名"));
        EXPECT_FALSE(rowShown(catalog.model));
        EXPECT_EQ(catalog.model->field()->accessibleName().isEmpty(), false);

        for (const QString &hiddenText: {QStringLiteral("独特说明词"), QStringLiteral("独特提示词"), QStringLiteral("独特路径数据"),
                                         QStringLiteral("记忆私有搜索词"), QStringLiteral("历史私有搜索词"), QStringLiteral("此值不应成为外显标题")})
        {
            search->setText(hiddenText);
            settle();
            EXPECT_TRUE(browser.navigation()->visiblePageIds().isEmpty()) << hiddenText.toStdString();
            EXPECT_FALSE(browser.currentPage()->isVisible());
        }
    }

    TEST_F(SettingsBrowserTest, EmptyQueryRestoresEverythingWithoutRebuilding)
    {
        Host host;
        SettingsBrowser &browser = *host.browser;
        Catalog &catalog = host.catalog;
        SettingsSearchEdit *search = browser.searchEdit();
        const QList<SettingsRow *> rows = catalog.rows;
        const QList<SettingsSection *> groups = catalog.groups;
        const QList<SettingsPage *> pages = catalog.pages;
        QPointer<LineEdit> draft = catalog.draft;
        const int draftValue = catalog.language->field()->property("currentIndex").toInt();
        search->setText(QStringLiteral("显示语言"));
        settle();
        EXPECT_TRUE(catalog.appearance->isHidden());
        catalog.draft->setText(QStringLiteral("筛选时尚未保存的草稿"));
        search->setText(QString());
        settle();
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        EXPECT_EQ(browser.navigation()->visiblePageIds(), ids({QStringLiteral("opaque/general"), QStringLiteral("opaque/shortcut"),
                                                             QStringLiteral("opaque/memory"), QStringLiteral("opaque/history")}));
        for (SettingsRow *row: rows)
        {
            if (row->parentWidget()->isVisible())
            {
                EXPECT_TRUE(rowShown(row));
            }
            else
            {
                EXPECT_FALSE(row->isHidden());
            }
        }
        for (SettingsSection *group: groups)
        {
            EXPECT_FALSE(group->isHidden());
            EXPECT_FALSE(group->titleLabel()->isHidden());
        }
        for (const SettingsPage *page: pages)
        {
            EXPECT_EQ(catalog.pages.contains(const_cast<SettingsPage *>(page)), true);
        }
        EXPECT_EQ(catalog.rows, rows);
        EXPECT_EQ(catalog.groups, groups);
        EXPECT_EQ(catalog.draft, draft.data());
        EXPECT_EQ(catalog.draft->text(), QStringLiteral("筛选时尚未保存的草稿"));
        EXPECT_EQ(catalog.language->field()->property("currentIndex").toInt(), draftValue);
        EXPECT_EQ(browser.currentPage(), catalog.general);
    }

    TEST_F(SettingsBrowserTest, ExplicitOpenRestoresAFilteredOutPageAndKeepsUnknownIdsInert)
    {
        Host host;
        SettingsBrowser &browser = *host.browser;
        Catalog &catalog = host.catalog;
        SettingsSearchEdit *search = browser.searchEdit();
        QSignalSpy changed{&browser, &SettingsBrowser::currentPageChanged};
        ASSERT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        search->setText(QStringLiteral("ocr e"));
        settle();
        ASSERT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        EXPECT_EQ(browser.navigation()->visiblePageIds(), ids({QStringLiteral("opaque/general")}));
        EXPECT_EQ(changed.count(), 0);

        browser.open(QStringLiteral("no-such-page"));
        settle();
        EXPECT_EQ(search->text(), QStringLiteral("ocr e"));
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        EXPECT_EQ(browser.navigation()->visiblePageIds(), ids({QStringLiteral("opaque/general")}));
        EXPECT_EQ(changed.count(), 0);

        browser.open(QStringLiteral("opaque/memory"));
        settle();
        EXPECT_TRUE(search->text().isEmpty());
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/memory"));
        EXPECT_EQ(browser.currentPage(), catalog.memory);
        EXPECT_TRUE(catalog.memory->isVisible());
        EXPECT_FALSE(catalog.general->isVisible());
        EXPECT_EQ(browser.navigation()->visiblePageIds().size(), 4);
        EXPECT_TRUE(rowShown(catalog.model));
        EXPECT_TRUE(rowShown(catalog.memoryAlias));
        EXPECT_EQ(catalog.memoryFilter->text(), QStringLiteral("记忆私有搜索词"));
        EXPECT_EQ(changed.count(), 1);
    }

    TEST_F(SettingsBrowserTest, NoResultsShowsSharedEmptyStateAndClearRestoresSelectedPage)
    {
        Host host;
        SettingsBrowser &browser = *host.browser;
        Catalog &catalog = host.catalog;
        SettingsSearchEdit *search = browser.searchEdit();
        browser.open(QStringLiteral("opaque/history"));
        settle();
        search->setText(QStringLiteral("zzzz-no-such-setting"));
        settle();
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/history"));
        EXPECT_TRUE(browser.navigation()->visiblePageIds().isEmpty());
        EXPECT_EQ(browser.navigation()->count(), 6);
        for (SettingsPage *page: catalog.pages)
        {
            EXPECT_FALSE(page->isVisible());
        }
        EXPECT_EQ(visibleLabels(browser), QStringList{QStringLiteral("没有匹配的设置")});
        QStringList visibleButtons;
        for (QPushButton *button: browser.findChildren<QPushButton *>())
        {
            if (button->isVisible())
            {
                visibleButtons.append(button->text());
            }
        }
        ASSERT_EQ(visibleButtons.size(), 1);
        EXPECT_EQ(visibleButtons.first(), QStringLiteral("清空搜索"));
        QTest::mouseClick(browser.findChild<QPushButton *>(), Qt::LeftButton);
        settle();
        EXPECT_TRUE(search->text().isEmpty());
        EXPECT_EQ(QApplication::focusWidget(), search);
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/history"));
        EXPECT_EQ(browser.currentPage(), catalog.history);
        EXPECT_TRUE(catalog.history->isVisible());
        EXPECT_EQ(browser.navigation()->visiblePageIds().size(), 4);
        EXPECT_FALSE(catalog.historyFilter->text().isEmpty());
        search->setText(QStringLiteral("外观"));
        settle();
        ASSERT_FALSE(search->text().isEmpty());
        QToolButton *clear = search->findChild<QToolButton *>();
        ASSERT_NE(clear, nullptr);
        ASSERT_TRUE(clear->isVisible());
        QTest::mouseClick(clear, Qt::LeftButton);
        settle();
        EXPECT_TRUE(search->text().isEmpty());
        EXPECT_EQ(QApplication::focusWidget(), search);
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        EXPECT_EQ(browser.currentPage(), catalog.general);
        EXPECT_EQ(catalog.rows.size(), 8);
        for (SettingsRow *row: catalog.rows)
        {
            EXPECT_FALSE(row->isHidden());
        }
    }

    TEST_F(SettingsBrowserTest, KeepsCurrentHitOtherwiseSelectsFirstDirectoryHitAndNotifiesOnlyOnRealChange)
    {
        Host host;
        SettingsBrowser &browser = *host.browser;
        Catalog &catalog = host.catalog;
        SettingsSearchEdit *search = browser.searchEdit();
        browser.open(QStringLiteral("opaque/memory"));
        settle();
        QSignalSpy changed{&browser, &SettingsBrowser::currentPageChanged};
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/memory"));
        search->setText(QStringLiteral("记录"));
        settle();
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/memory"));
        EXPECT_EQ(changed.count(), 0);
        EXPECT_TRUE(rowShown(catalog.model));
        EXPECT_FALSE(rowShown(catalog.color));
        search->setText(QStringLiteral("外观"));
        settle();
        EXPECT_EQ(changed.count(), 1);
        EXPECT_EQ(changed.at(0).at(0).toString(), QStringLiteral("opaque/general"));
        search->setText(QStringLiteral("外观不存在的后缀"));
        settle();
        EXPECT_EQ(changed.count(), 1);
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        EXPECT_FALSE(browser.currentPage()->isVisible());
        search->setText(QStringLiteral("模型"));
        settle();
        EXPECT_EQ(changed.count(), 2);
        EXPECT_EQ(changed.at(1).at(0).toString(), QStringLiteral("opaque/memory"));
        search->setText(QStringLiteral("记录索引模型"));
        settle();
        EXPECT_EQ(changed.count(), 2);
        search->setText(QStringLiteral("截图"));
        settle();
        EXPECT_EQ(changed.count(), 3);
        EXPECT_EQ(changed.at(2).at(0).toString(), QStringLiteral("opaque/shortcut"));
        EXPECT_EQ(browser.currentPage(), catalog.shortcut);
        EXPECT_TRUE(rowShown(catalog.recordShortcut));
        EXPECT_EQ(search->text(), QStringLiteral("截图"));
        search->setText(QString());
        settle();
        EXPECT_EQ(changed.count(), 3);
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/shortcut"));
        EXPECT_TRUE(catalog.shortcut->isVisible());
    }

    TEST_F(SettingsBrowserTest, FocusMovesToSearchOnlyWhenEditorIsHiddenAndPageInternalsStayIndependent)
    {
        Host host;
        SettingsBrowser &browser = *host.browser;
        Catalog &catalog = host.catalog;
        SettingsSearchEdit *search = browser.searchEdit();
        host.activateWindow();
        catalog.draft->setFocus(Qt::OtherFocusReason);
        settle();
        ASSERT_EQ(QApplication::focusWidget(), catalog.draft);
        catalog.historyFilter->setText(QStringLiteral("历史筛选仍在"));
        catalog.memoryFilter->setText(QStringLiteral("记忆筛选仍在"));
        search->setText(QStringLiteral("模型"));
        settle();
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/memory"));
        EXPECT_EQ(QApplication::focusWidget(), search);
        EXPECT_EQ(search->text(), QStringLiteral("模型"));
        EXPECT_FALSE(catalog.appearance->isVisible());
        EXPECT_EQ(catalog.historyFilter->text(), QStringLiteral("历史筛选仍在"));
        EXPECT_EQ(catalog.memoryFilter->text(), QStringLiteral("记忆筛选仍在"));
        EXPECT_EQ(catalog.draft->text(), QStringLiteral("未保存草稿"));
        EXPECT_TRUE(search->hasFocus());
        search->clear();
        settle();
        EXPECT_EQ(QApplication::focusWidget(), search);
        EXPECT_EQ(catalog.historyFilter->text(), QStringLiteral("历史筛选仍在"));
        EXPECT_EQ(catalog.memoryFilter->text(), QStringLiteral("记忆筛选仍在"));

        search->setText(QStringLiteral("记录设置"));
        settle();
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        EXPECT_TRUE(catalog.language->isHidden());
        EXPECT_EQ(QApplication::focusWidget(), search);

        search->setText(QStringLiteral("外观"));
        settle();
        ASSERT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        const QList<QVariant> visiblePages = browser.navigation()->visiblePageIds();
        const QString query = search->text();
        browser.navigation()->setFocus(Qt::TabFocusReason);
        settle();
        EXPECT_EQ(QApplication::focusWidget(), browser.navigation());
        EXPECT_EQ(search->text(), query);
        EXPECT_EQ(browser.navigation()->visiblePageIds(), visiblePages);
        host.resize(860, 560);
        browser.setCompact(true);
        settle();
        EXPECT_EQ(browser.navigation()->width(), 176);
        EXPECT_EQ(search->text(), query);
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        EXPECT_EQ(browser.navigation()->visiblePageIds(), visiblePages);
        applyTheme(ThemeKind::Dark);
        settle();
        EXPECT_EQ(search->text(), query);
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        EXPECT_EQ(browser.navigation()->visiblePageIds(), visiblePages);
        EXPECT_TRUE(rowShown(catalog.appearance));
        EXPECT_FALSE(rowShown(catalog.ocrEngine));
        applyTheme(ThemeKind::Light);
        settle();
        EXPECT_EQ(search->text(), query);
        EXPECT_FALSE(rowShown(catalog.ocrEngine));
        applyTheme(ThemeKind::Dark);
        settle();
    }

    TEST_F(SettingsBrowserTest, CompositionKeysStayWithInputMethod)
    {
        Host host;
        SettingsBrowser &browser = *host.browser;
        SettingsSearchEdit *search = browser.searchEdit();
        host.activateWindow();
        search->setFocus(Qt::TabFocusReason);
        settle();
        EXPECT_EQ(QApplication::focusWidget(), search);
        search->setText(QStringLiteral("已有文字"));
        search->selectAll();
        QInputMethodEvent preedit{QStringLiteral("zhong"), QList<QInputMethodEvent::Attribute>{}};
        QApplication::sendEvent(search, &preedit);
        settle();
        EXPECT_TRUE(search->isComposing());
        const QString textBeforeKeys = search->text();
        const QString selectionBeforeKeys = search->selectedText();
        QTest::keyClick(search, Qt::Key_Escape);
        settle();
        EXPECT_EQ(search->text(), textBeforeKeys);
        EXPECT_EQ(search->selectedText(), selectionBeforeKeys);
        EXPECT_TRUE(search->isComposing());
        QTest::keyClick(search, Qt::Key_Return);
        settle();
        EXPECT_EQ(search->text(), textBeforeKeys);
        EXPECT_EQ(search->selectedText(), selectionBeforeKeys);
        EXPECT_TRUE(search->isComposing());
        QInputMethodEvent commit;
        commit.setCommitString(QStringLiteral("中"));
        QApplication::sendEvent(search, &commit);
        settle();
        EXPECT_FALSE(search->isComposing());
        EXPECT_TRUE(search->text().contains(QStringLiteral("中")));
        // 组词期间交给输入法的按键可以传回窗口；只从退出组词后的基线核对清空键是否被吞掉。
        const int escapedBeforeClear = host.escapedToWindow;
        QTest::keyClick(host.windowHandle(), Qt::Key_Escape);
        settle();
        EXPECT_TRUE(search->text().isEmpty());
        EXPECT_EQ(QApplication::focusWidget(), search);
        EXPECT_EQ(host.escapedToWindow, escapedBeforeClear);
        QTest::keyClick(host.windowHandle(), Qt::Key_Escape);
        settle();
        EXPECT_EQ(host.escapedToWindow, escapedBeforeClear + 1);
        EXPECT_TRUE(search->text().isEmpty());
        EXPECT_EQ(QApplication::focusWidget(), search);
    }

    TEST_F(SettingsBrowserTest, FocusSearchSelectsTextAndTabVisitsSearchDirectoryThenFirstOperableField)
    {
        Host host;
        SettingsBrowser &browser = *host.browser;
        Catalog &catalog = host.catalog;
        SettingsSearchEdit *search = browser.searchEdit();
        host.activateWindow();
        search->setText(QStringLiteral("外观"));
        settle();
        ASSERT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        ASSERT_TRUE(rowShown(catalog.appearance));
        browser.navigation()->setFocus(Qt::MouseFocusReason);
        settle();
        ASSERT_NE(QApplication::focusWidget(), search);
        browser.focusSearch();
        settle();
        EXPECT_EQ(QApplication::focusWidget(), search);
        EXPECT_EQ(search->selectedText(), QStringLiteral("外观"));
        EXPECT_EQ(browser.currentPageId().toString(), QStringLiteral("opaque/general"));
        QTest::keyClick(search, Qt::Key_Tab);
        settle();
        EXPECT_EQ(QApplication::focusWidget(), browser.navigation()) << (QApplication::focusWidget() == nullptr ? "null" : QApplication::focusWidget()->metaObject()->className());
        QTest::keyClick(browser.navigation(), Qt::Key_Tab);
        settle();
        EXPECT_EQ(QApplication::focusWidget(), catalog.draft) << (QApplication::focusWidget() == nullptr ? "null" : QApplication::focusWidget()->metaObject()->className());
    }
} // namespace
