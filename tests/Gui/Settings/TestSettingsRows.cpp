/**
 * @file TestSettingsRows.cpp
 * @brief 设置行与分组的排版、交互和筛选回归
 */

#include "Gui/Controls/Button.h"
#include "Gui/Controls/CheckBox.h"
#include "Gui/Controls/ComboBox.h"
#include "Gui/Controls/FocusRing.h"
#include "Gui/Controls/SpinBox.h"
#include "Gui/Settings/SettingsPage.h"
#include "Gui/Settings/SettingsRow.h"
#include "Gui/Settings/SettingsSection.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/ThemeManager.h"
#include "SettingsGuiTestSupport.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTest>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <cmath>

using GyanisScribe::Gui::activePalette;
using GyanisScribe::Gui::activeThemeKind;
using GyanisScribe::Gui::CheckBox;
using GyanisScribe::Gui::ComboBox;
using GyanisScribe::Gui::kComboFieldMaximumWidth;
using GyanisScribe::Gui::kComboFieldMinimumWidth;
using GyanisScribe::Gui::kNumericFieldMaximumWidth;
using GyanisScribe::Gui::kNumericFieldMinimumWidth;
using GyanisScribe::Gui::paletteFor;
using GyanisScribe::Gui::setTextThemeKind;
using GyanisScribe::Gui::SettingsPage;
using GyanisScribe::Gui::SettingsRow;
using GyanisScribe::Gui::SettingsRowPlacement;
using GyanisScribe::Gui::SettingsSection;
using GyanisScribe::Gui::SpinBox;
using GyanisScribe::Gui::TextRole;
using GyanisScribe::Gui::ThemeKind;
using GyanisScribe::Gui::ThemeManager;
using SettingsGuiTestSupport::applyTheme;
using SettingsGuiTestSupport::settle;

namespace
{
    class SettingsRowTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            m_previousStyleSheet = qApp->styleSheet();
            m_previousPalette    = qApp->palette();
            m_previousThemeKind  = activeThemeKind();
            applyTheme(ThemeKind::Light);
        }

        void TearDown() override
        {
            setTextThemeKind(m_previousThemeKind);
            qApp->setPalette(m_previousPalette);
            qApp->setStyleSheet(m_previousStyleSheet);
        }

        struct Host
        {
            Host(const int width, const int height)
            {
                host.setObjectName(QStringLiteral("appRoot"));
                host.resize(width, height);
                auto *outer = new QVBoxLayout(&host);
                outer->setContentsMargins(0, 0, 0, 0);
                page = new SettingsPage(QStringLiteral("通用设置"), QStringLiteral("本页说明"), &host);
                outer->addWidget(page);
                host.show();
                settle();
            }

            QWidget     host;
            SettingsPage *page = nullptr;
        };

        static QPoint originIn(const QWidget *widget, const QWidget *ancestor)
        {
            return widget->mapTo(ancestor, QPoint(0, 0));
        }

        static int rightExclusiveIn(const QWidget *widget, const QWidget *ancestor)
        {
            return widget->mapTo(ancestor, QPoint(widget->width(), 0)).x();
        }

        static ComboBox *makeCombo()
        {
            auto *combo = new ComboBox;
            combo->addItems({QStringLiteral("浅色"), QStringLiteral("深色"), QStringLiteral("跟随系统")});
            return combo;
        }

    private:
        QString  m_previousStyleSheet;
        QPalette m_previousPalette;
        ThemeKind m_previousThemeKind = ThemeKind::Light;
    };

    TEST_F(SettingsRowTest, InlineFieldsKeepShortRangesAndShareTheRightEdge)
    {
        Host view(955, 800);
        auto *section = view.page->addSection(QStringLiteral("通用"));
        auto *spin    = new SpinBox;
        spin->setRange(0, 999);
        auto *combo = makeCombo();
        auto *check = new CheckBox;
        check->setText(QStringLiteral("保存最近截图"));
        auto *spinRow = section->addRow(QStringLiteral("步骤截图数量"), QStringLiteral("说明"), spin);
        auto *comboRow = section->addRow(QStringLiteral("主题"), QString{}, combo);
        auto *checkRow = section->addRow(QStringLiteral("保存最近截图"), QString{}, check, SettingsRowPlacement::Inline,
                                         {QStringLiteral("保存最近截图")});
        settle();

        EXPECT_GE(spin->width(), kNumericFieldMinimumWidth);
        EXPECT_LE(spin->width(), kNumericFieldMaximumWidth);
        EXPECT_GE(combo->width(), kComboFieldMinimumWidth);
        EXPECT_LE(combo->width(), kComboFieldMaximumWidth);
        for (auto *row: {spinRow, comboRow, checkRow})
        {
            QWidget *field = row->field();
            ASSERT_NE(field, nullptr);
            EXPECT_EQ(rightExclusiveIn(field, row), row->width() - 16) << row->titleLabel()->text().toStdString();
            EXPECT_EQ(originIn(row->titleLabel(), row).x(), 16);
            const int textRight = row->titleLabel()->mapTo(row, QPoint(row->titleLabel()->width() - 1, 0)).x();
            const int fieldLeft = field->mapTo(row, QPoint(0, 0)).x();
            EXPECT_GE(fieldLeft - textRight - 1, 24) << row->titleLabel()->text().toStdString();
        }
        EXPECT_EQ(originIn(spin, view.page).x(), originIn(combo, view.page).x() + combo->width() - spin->width());
        for (auto *row: {spinRow, comboRow})
        {
            QWidget *field = row->field();
            ASSERT_NE(field, nullptr);
            EXPECT_EQ(originIn(field, row).y() + field->height() / 2,
                      originIn(row->titleLabel(), row).y() + row->titleLabel()->height() / 2);
            EXPECT_LE(originIn(field, row).y() + field->height(), row->height());
            EXPECT_LE(originIn(row->titleLabel(), row).y() + row->titleLabel()->height(), row->height());
            EXPECT_LE(originIn(row->descriptionLabel(), row).y() + row->descriptionLabel()->height(), row->height());
        }
        EXPECT_GE(spinRow->height(), 48);
        EXPECT_GE(checkRow->height(), 48);
        EXPECT_GE(spinRow->titleLabel()->height(), 16);
        EXPECT_EQ(spin->accessibleName(), QStringLiteral("步骤截图数量"));
    }

    TEST_F(SettingsRowTest, BelowPathFieldTakesTheRowWidthAndKeepsBrowseClickable)
    {
        Host view(955, 800);
        auto *section = view.page->addSection(QStringLiteral("保存"));
        auto *field   = new QWidget;
        auto *layout  = new QHBoxLayout(field);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(8);
        auto *editor = new QLineEdit;
        auto *browse = new GyanisScribe::Gui::Button(QStringLiteral("浏览…"));
        layout->addWidget(editor, 1);
        layout->addWidget(browse);
        auto *row = section->addRow(QStringLiteral("截图保存目录"), QStringLiteral("新截图会写入这个目录。"), field, SettingsRowPlacement::Below);
        int clicks = 0;
        QObject::connect(browse, &QPushButton::clicked, [&clicks] { ++clicks; });
        settle();

        EXPECT_EQ(field->width(), row->width() - 32);
        EXPECT_GT(editor->width(), 300);
        EXPECT_GE(browse->width(), 80);
        EXPECT_TRUE(browse->isVisible());
        EXPECT_EQ(rightExclusiveIn(browse, row), row->width() - 16);
        const int buttonWidth = browse->width();
        const int headingBottom = originIn(row->descriptionLabel(), row).y() + row->descriptionLabel()->height();
        EXPECT_GE(originIn(field, row).y(), headingBottom + 12);
        EXPECT_GE(row->height(), 64);
        QTest::mouseClick(browse, Qt::LeftButton);
        EXPECT_EQ(clicks, 1);

        view.page->setCompact(true);
        view.host.resize(683, 800);
        settle();
        EXPECT_EQ(view.page->contentWidget()->width(), 635);
        EXPECT_EQ(field->width(), row->width() - 32);
        EXPECT_LE(editor->width(), view.page->contentWidget()->width());
        EXPECT_LT(editor->width(), 500);
        EXPECT_LE(std::abs(browse->width() - buttonWidth), 1);
        EXPECT_EQ(rightExclusiveIn(browse, row), row->width() - 16);
        EXPECT_EQ(field->parentWidget(), row);
    }

    TEST_F(SettingsRowTest, SectionsSpaceHeadingsAndDrawDividersOnlyBetweenAdjacentRows)
    {
        Host view(955, 950);
        auto *first = view.page->addSection(QStringLiteral("第一组"));
        auto *a1    = first->addRow(QStringLiteral("问候"), QString{}, new SpinBox);
        auto *a2    = first->addRow(QStringLiteral("主题"), QString{}, makeCombo());
        auto *a3    = first->addRow(QStringLiteral("语言"), QString{}, makeCombo());
        auto *second = view.page->addSection(QStringLiteral("第二组"));
        auto *b1     = second->addRow(QStringLiteral("记录步骤"), QString{}, new CheckBox);
        auto *b2     = second->addRow(QStringLiteral("备份目录"), QString{}, new QLineEdit, SettingsRowPlacement::Below);
        settle();
        QWidget *content = view.page->contentWidget();

        const int headingBottom = originIn(first->titleLabel(), content).y() + first->titleLabel()->height();
        EXPECT_EQ(originIn(a1, content).y() - headingBottom, 12);
        const int firstBottom = originIn(a3, content).y() + a3->height();
        EXPECT_EQ(originIn(second->titleLabel(), content).y() - firstBottom, 32);
        EXPECT_GT(a2->height(), 0);
        EXPECT_EQ(a1->parentWidget(), first);
        EXPECT_EQ(b1->parentWidget(), second);
        EXPECT_EQ(second->rows().size(), 2);
        EXPECT_EQ(first->rows().size(), 3);

        const QImage image = view.host.grab().toImage();
        auto pixelAt = [&](const QWidget *widget, const QPoint &point) {
            return image.pixelColor(widget->mapTo(&view.host, point));
        };
        const QColor border = activePalette().border;
        const int lineX = first->width() - 6;
        EXPECT_EQ(pixelAt(a2, QPoint(lineX, 0)), border);
        EXPECT_EQ(pixelAt(a3, QPoint(lineX, 0)), border);
        EXPECT_NE(pixelAt(a1, QPoint(lineX, 0)), border);
        EXPECT_NE(pixelAt(a1, QPoint(lineX, 1)), border);
        EXPECT_EQ(pixelAt(b2, QPoint(second->width() - 6, 0)), border);

        applyTheme(ThemeKind::HighContrast);
        settle();
        const QImage highContrast = view.host.grab().toImage();
        const QColor strongBorder   = activePalette().border;
        const QColor strongColor    = [&](const QWidget *widget, const QPoint &point) {
            return highContrast.pixelColor(widget->mapTo(&view.host, point));
        }(a2, QPoint(lineX, 0));
        EXPECT_EQ(strongColor, strongBorder);
        EXPECT_EQ(highContrast.pixelColor(a2->mapTo(&view.host, QPoint(lineX, 1))), strongBorder);
    }

    TEST_F(SettingsRowTest, SubsectionsOwnTheirDividersAndDoNotSplitTheParentRows)
    {
        Host view(955, 650);
        auto *section = view.page->addSection(QStringLiteral("快捷键"));
        auto *first = section->addRow(QStringLiteral("截图"), QString{}, new QLineEdit);
        auto *middle = section->addRow(QStringLiteral("录屏"), QString{}, new QLineEdit);
        auto *subsection = section->addSubsection(QStringLiteral("应用内快捷键"));
        auto *insideFirst = subsection->addRow(QStringLiteral("新建标签"), QString{}, new QLineEdit);
        auto *insideSecond = subsection->addRow(QStringLiteral("关闭标签"), QString{}, new QLineEdit);
        auto *last = section->addRow(QStringLiteral("恢复默认"), QString{}, new QLineEdit);
        settle();
        ASSERT_EQ(section->rows().size(), 3);
        ASSERT_EQ(section->rows(true).size(), 5);
        const QImage image = view.host.grab().toImage();
        const QColor border = activePalette().border;
        const auto topPixel = [&](const SettingsRow *row) {
            return image.pixelColor(row->mapTo(&view.host, QPoint(row->width() - 6, 0)));
        };
        EXPECT_NE(topPixel(first), border);
        EXPECT_EQ(topPixel(middle), border);
        EXPECT_NE(topPixel(insideFirst), border) << "子节的首行不应接在父级行的分隔线上";
        EXPECT_EQ(topPixel(insideSecond), border);
        EXPECT_EQ(topPixel(last), border);
    }

    TEST_F(SettingsRowTest, LongDescriptionsWrapGrowAndFoldToBelowWithoutOverlap)
    {
        Host view(955, 800);
        view.page->setCompact(true);
        view.host.resize(683, 800);
        auto *section = view.page->addSection(QStringLiteral("说明较多的分组"));
        auto *spin    = new SpinBox;
        spin->setRange(0, 100);
        QPointer<SpinBox> field = spin;
        auto *row = section->addRow(QStringLiteral("一个需要折成多行才能读完的设置项标题").repeated(3),
                                    QStringLiteral("这段说明在窄窗口里会随字体放大而增加行数；字段始终不能压住说明，也不能把文字挤出行的底边。").repeated(5),
                                    spin);
        settle();
        QLabel *title       = row->titleLabel();
        QLabel *description = row->descriptionLabel();
        ASSERT_NE(description, nullptr);
        EXPECT_GE(row->height(), 64);
        EXPECT_GT(description->height(), 20);
        EXPECT_LE(originIn(description, row).y(), originIn(title, row).y() + title->height());
        EXPECT_LE(originIn(description, row).y() + description->height(), originIn(spin, row).y());
        const int initialHeight = row->height();
        const int initialDescHeight = description->height();
        EXPECT_EQ(row->field(), field.data());

        for (QLabel *label: {title, description})
        {
            QFont font = label->font();
            font.setPointSizeF(font.pointSizeF() * 2.0);
            label->setFont(font);
        }
        settle();
        EXPECT_GT(description->height(), initialDescHeight);
        if (originIn(description, row).y() + description->height() <= originIn(spin, row).y() - 12)
        {
            // 宽到两倍字号仍能共线时，继续缩窄到必须折叠。
            view.host.resize(420, 800);
            settle();
        }
        EXPECT_GE(originIn(spin, row).y(), originIn(description, row).y() + description->height() + 12);
        EXPECT_GT(row->height(), initialHeight);
        EXPECT_EQ(row->field(), field.data());
        EXPECT_EQ(spin->parentWidget(), row);
        EXPECT_LE(originIn(spin, row).y() + spin->height(), row->height());
        EXPECT_LE(originIn(spin, row).x() + spin->width(), row->width());
        EXPECT_GT(spin->width(), 0);
        EXPECT_EQ(view.page->scrollArea()->horizontalScrollBar()->maximum(), 0);
    }

    TEST_F(SettingsRowTest, CheckBoxRowKeepsOneVisibleLabelAccessibilityAndOriginalTogglePath)
    {
        Host view(955, 800);
        auto *section = view.page->addSection(QStringLiteral("捕获"));
        auto *check   = new CheckBox;
        check->setText(QStringLiteral("捕获鼠标指针"));
        check->setAccessibleName(QStringLiteral("含鼠标指针"));
        check->setToolTip(QStringLiteral("开启后，截图中保留鼠标形状。"));
        QSignalSpy toggles(check, &QCheckBox::toggled);
        auto *row = section->addRow(QStringLiteral("捕获鼠标指针"), QStringLiteral("截图中会绘制鼠标的形状与位置。"), check, SettingsRowPlacement::Inline,
                                    {QStringLiteral("含鼠标指针")});
        settle();
        ASSERT_NE(row, nullptr);
        QLabel *title = row->titleLabel();
        EXPECT_TRUE(check->text().isEmpty());
        EXPECT_EQ(title->text(), QStringLiteral("捕获鼠标指针"));
        EXPECT_EQ(check->accessibleName(), QStringLiteral("含鼠标指针"));
        EXPECT_EQ(check->accessibleDescription(), QStringLiteral("截图中会绘制鼠标的形状与位置。"));
        EXPECT_EQ(check->toolTip(), QStringLiteral("开启后，截图中保留鼠标形状。"));
        EXPECT_EQ(title->buddy(), check);
        EXPECT_FALSE(title->focusPolicy() & Qt::TabFocus);
        EXPECT_TRUE(check->focusPolicy() & Qt::TabFocus);
        EXPECT_EQ(row->searchNames(), QStringList({QStringLiteral("捕获鼠标指针"), QStringLiteral("含鼠标指针")}));
        EXPECT_TRUE(row->matchesName(QStringView(QStringLiteral("  鼠标  "))));
        EXPECT_FALSE(row->matchesName(QStringLiteral("长说明")));
        EXPECT_GE(row->height(), 64);
        EXPECT_LE(originIn(check, row).y() + check->height(), row->height());

        // 点可见标题只走 buddy 同一个 toggled，不重复触发。
        QTest::mouseClick(title, Qt::LeftButton, Qt::NoModifier, title->rect().center());
        QCoreApplication::processEvents();
        EXPECT_TRUE(check->isChecked());
        EXPECT_EQ(toggles.count(), 1);
        const QRect indicator = CheckBox::indicatorRectForTesting(*check);
        EXPECT_EQ(indicator.size(), QSize(20, 20));
        QTest::mouseClick(check, Qt::LeftButton, Qt::NoModifier, indicator.center());
        QCoreApplication::processEvents();
        EXPECT_FALSE(check->isChecked());
        EXPECT_EQ(toggles.count(), 2);

        check->setFocus(Qt::TabFocusReason);
        QCoreApplication::processEvents();
        ASSERT_TRUE(check->hasFocus());
        QTest::keyClick(check, Qt::Key_Space);
        QCoreApplication::processEvents();
        EXPECT_TRUE(check->isChecked());
        EXPECT_EQ(toggles.count(), 3);

        check->setEnabled(false);
        EXPECT_TRUE(title->isEnabled());
        EXPECT_EQ(title->text(), QStringLiteral("捕获鼠标指针"));
        QTest::mouseClick(check, Qt::LeftButton, Qt::NoModifier, indicator.center());
        QCoreApplication::processEvents();
        EXPECT_TRUE(check->isChecked());
        EXPECT_EQ(toggles.count(), 3);
    }

    TEST_F(SettingsRowTest, PlainCheckBoxWithoutAccessibleAliasFallsBackToItsOriginalVisibleText)
    {
        Host view(955, 800);
        auto *section = view.page->addSection(QStringLiteral("热键"));
        auto *check   = new QCheckBox(QStringLiteral("允许单键作为全局热键"));
        auto *row = section->addRow(QStringLiteral("允许单键作为全局热键"), QString{}, check, SettingsRowPlacement::Inline,
                                    {QStringLiteral("允许单键作为全局热键")});
        settle();
        ASSERT_NE(row, nullptr);
        EXPECT_TRUE(check->text().isEmpty());
        EXPECT_EQ(check->accessibleName(), QStringLiteral("允许单键作为全局热键"));
        EXPECT_EQ(row->titleLabel()->buddy(), check);
        QSignalSpy toggles(check, &QCheckBox::toggled);
        QTest::mouseClick(row->titleLabel(), Qt::LeftButton, Qt::NoModifier, row->titleLabel()->rect().center());
        QCoreApplication::processEvents();
        EXPECT_TRUE(check->isChecked());
        EXPECT_EQ(toggles.count(), 1);
        EXPECT_LE(check->width(), 24);
    }

    TEST_F(SettingsRowTest, SectionFilterMatchesNamesAndAliasesAndRestoresWithoutRebuilding)
    {
        Host view(955, 800);
        auto *first  = view.page->addSection(QStringLiteral("外观"));
        auto *theme = first->addRow(QStringLiteral("主题"), QString{}, makeCombo(), SettingsRowPlacement::Inline,
                                    {QStringLiteral("Appearance")});
        auto *accent = first->addRow(QStringLiteral("界面语言"), QString{}, makeCombo());
        auto *shortcutSection = view.page->addSection(QStringLiteral("快捷键"));
        auto *fixed = shortcutSection->addRow(QStringLiteral("粘贴"), QString{}, new QLineEdit);
        auto *inside = shortcutSection->addSubsection(QStringLiteral("应用内快捷键"));
        auto *familyRow = inside->addRow(QStringLiteral("新建标签"), QString{}, new QLineEdit);
        settle();
        EXPECT_EQ(shortcutSection->rows(false).size(), 1);
        ASSERT_EQ(shortcutSection->rows(true).size(), 2);
        EXPECT_EQ(shortcutSection->rows(true).at(0), fixed);
        EXPECT_EQ(shortcutSection->rows(true).at(1), familyRow);
        EXPECT_EQ(inside->title(), QStringLiteral("应用内快捷键"));
        EXPECT_EQ(inside->rows().size(), 1);

        first->setSearchFilter(QStringLiteral("  appearance  "), false);
        settle();
        EXPECT_TRUE(theme->isVisible());
        EXPECT_FALSE(accent->isVisible());
        EXPECT_TRUE(first->titleLabel()->isVisible());
        EXPECT_TRUE(first->isVisible());
        EXPECT_TRUE(theme->field() != nullptr);

        first->setSearchFilter(QStringLiteral("不存在"), false);
        settle();
        EXPECT_FALSE(first->isVisible());
        shortcutSection->setSearchFilter(QStringLiteral("新建"), false);
        settle();
        EXPECT_TRUE(shortcutSection->isVisible());
        EXPECT_TRUE(shortcutSection->titleLabel()->isVisible());
        EXPECT_FALSE(fixed->isVisible());
        EXPECT_TRUE(inside->isVisible());
        EXPECT_TRUE(inside->titleLabel()->isVisible());
        EXPECT_TRUE(familyRow->isVisible());
        shortcutSection->setSearchFilter(QStringLiteral("粘贴"), false);
        settle();
        EXPECT_TRUE(fixed->isVisible());
        EXPECT_FALSE(inside->isVisible());
        shortcutSection->setSearchFilter(QString{}, true);
        settle();
        EXPECT_TRUE(fixed->isVisible());
        EXPECT_TRUE(familyRow->isVisible());
        EXPECT_TRUE(inside->isVisible());
        EXPECT_FALSE(first->isVisible());
        first->setSearchFilter(QString{}, true);
        settle();
        EXPECT_TRUE(first->isVisible());
        EXPECT_TRUE(accent->isVisible());
    }

    /** @brief 长标题折行后说明与右列字段各占自己的位置，不互相重叠 */
    TEST_F(SettingsRowTest, FoldedLongTitleKeepsDescriptionAndFieldSeparate)
    {
        Host view(683, 800);
        view.page->setCompact(true);
        auto *section = view.page->addSection(QStringLiteral("常用设置"));
        auto *row = section->addRow(
                QStringLiteral("允许单独启用这项功能并在重启之后继续保留当前选择，即使其他选项没有改变。").repeated(2),
                QStringLiteral("这段说明在标题折成多行后仍应完整显示，并为右侧的开关留出独立的位置，不能压在文字上面。"),
                new CheckBox);
        settle();

        const QRect titleTitle = row->titleLabel()->geometry();
        const QRect description = row->descriptionLabel()->geometry();
        const QRect field = row->field()->geometry();
        ASSERT_TRUE(row->descriptionLabel()->isVisibleTo(row));
        ASSERT_GT(titleTitle.height(), 30) << "窄行标题没有折行，回归的前置条件未成立";
        EXPECT_GE(description.top(), titleTitle.bottom() + 1);
        EXPECT_GE(field.top(), description.bottom() + 1);
        EXPECT_LE(field.bottom(), row->height() - 13);
        EXPECT_LE(description.bottom(), row->height() - 13);
        EXPECT_EQ(view.page->scrollArea()->horizontalScrollBar()->maximum(), 0);
    }

    TEST_F(SettingsRowTest, CompactAvailableWidthHasNoHorizontalOverflow)
    {
        Host view(683, 800);
        view.page->setCompact(true);
        settle();
        ASSERT_EQ(view.page->contentWidget()->width(), 635);
        auto *section = view.page->addSection(QStringLiteral("常用设置"));
        auto *spin    = new SpinBox;
        auto *combo   = makeCombo();
        auto *check   = new CheckBox;
        check->setText(QStringLiteral("记录最近使用过的截图路径并在历史里展示"));
        auto *below = new QLineEdit;
        auto *spinRow  = section->addRow(QStringLiteral("一个很长的设置项名称用于验证窄页内左侧文字列能够真实折行且不压到右侧字段"), QString{}, spin);
        auto *comboRow = section->addRow(QStringLiteral("记录方式"), QStringLiteral("说明文字会先占满可用宽度再自然折行。").repeated(3), combo);
        auto *checkRow = section->addRow(QStringLiteral("保留历史记录"), QString{}, check);
        auto *belowRow = section->addRow(QStringLiteral("截图保存目录"), QStringLiteral("路径说明。"), below, SettingsRowPlacement::Below);
        settle();
        EXPECT_EQ(view.page->scrollArea()->horizontalScrollBar()->maximum(), 0);
        for (auto *row: {spinRow, comboRow, checkRow, belowRow})
        {
            EXPECT_GE(row->height(), row->descriptionLabel()->isVisibleTo(row) ? 64 : 48);
            EXPECT_LE(row->width(), view.page->contentWidget()->width());
            EXPECT_LE(originIn(row->titleLabel(), row).x() + row->titleLabel()->width(), row->width());
            EXPECT_LE(originIn(row->field(), row).x() + row->field()->width(), row->width() - 16 + 1);
            EXPECT_LE(originIn(row->descriptionLabel(), row).y() + row->descriptionLabel()->height(), row->height());
            EXPECT_LE(row->field()->mapTo(row, QPoint(0, row->field()->height() - 1)).y(), row->height() - 1);
        }
        EXPECT_TRUE(comboRow->field() != nullptr);
        EXPECT_GT(checkRow->height(), 0);
        EXPECT_GT(view.page->contentWidget()->height(), 0);
    }

    /**
     * @brief 聚焦的字段随正文滚动、换行重排后，焦点环仍与它的当前矩形重合
     * @details 控件只调整内容，不重建行与字段；较长的页要滚到字段所在处再放大行文字，
     *          外圈落在当前字段边缘，而不是留在重排前的位置。
     */
    TEST_F(SettingsRowTest, FocusRingTracksFieldThroughScrollAndLargeTypeReflow)
    {
        Host view(683, 420);
        view.page->setCompact(true);
        auto *section = view.page->addSection(QStringLiteral("长页里的字段"));
        for (int index = 0; index < 6; ++index)
        {
            auto *spin = new SpinBox;
            spin->setRange(0, 100);
            section->addRow(index == 4 ? QStringLiteral("聚焦字段所在的设置项") : QStringLiteral("前面的设置项"),
                            QStringLiteral("折行重排后说明、标题与字段各自保留自己的位置。"), spin);
        }
        settle();
        auto *scroll = view.page->scrollArea();
        ASSERT_NE(scroll, nullptr);
        auto *target = section->rows().at(4)->field();
        ASSERT_NE(target, nullptr);
        scroll->ensureWidgetVisible(target, 0, 40);
        settle();

        struct RingGuard
        {
            RingGuard() : controller([] { return paletteFor(activeThemeKind()); })
            {
                controller.setThemeKind(ThemeKind::Light);
                qApp->installEventFilter(&controller);
            }

            ~RingGuard()
            {
                qApp->removeEventFilter(&controller);
            }

            GyanisScribe::Gui::FocusRingController controller;
        } ring;

        target->setFocus(Qt::TabFocusReason);
        settle();
        ASSERT_TRUE(target->hasFocus());
        const auto overlays = view.page->findChildren<GyanisScribe::Gui::FocusRingOverlay *>();
        ASSERT_EQ(overlays.size(), 1);
        auto *overlay = overlays.front();
        const auto expectedGeometry = [target, overlay]
        {
            return QRect{target->mapTo(overlay->parentWidget(), QPoint(0, 0)), target->size()}.adjusted(-6, -6, 6, 6);
        };
        const auto ringCoversTarget = [&]
        {
            EXPECT_TRUE(overlay->isVisible());
            EXPECT_EQ(overlay->geometry(), expectedGeometry());
            const QPoint fieldTopLeft = target->mapTo(&view.host, QPoint(0, 0));
            const QImage shot = view.host.grab().toImage();
            const QColor rim = shot.pixelColor(fieldTopLeft.x() - 1, fieldTopLeft.y() + target->height() / 2);
            EXPECT_GT(rim.blue(), rim.red() + 18) << "聚焦字段的边缘没有当前的内环";
        };
        ringCoversTarget();
        const QPoint beforeScroll = overlay->mapTo(&view.host, QPoint(0, 0));
        QScrollBar *bar = scroll->verticalScrollBar();
        // 聚焦滚动可能恰好把字段停到视口边缘，先确保有可回退的滚动量再验焦点环跟随。
        bar->setValue(bar->value() >= 36 ? bar->value() - 36 : std::min(36, bar->maximum()));
        settle();
        ASSERT_GT(bar->value(), 0);
        ASSERT_TRUE(target->isVisible());
        EXPECT_NE(overlay->mapTo(&view.host, QPoint(0, 0)), beforeScroll);
        ringCoversTarget();

        for (QLabel *label: {section->rows().at(4)->titleLabel(), section->rows().at(4)->descriptionLabel()})
        {
            QFont font = label->font();
            font.setPointSizeF(font.pointSizeF() * 2.0);
            label->setFont(font);
        }
        for (int turn = 0; turn < 3; ++turn)
        {
            settle();
        }
        EXPECT_EQ(section->rows().at(4)->field(), target);
        scroll->ensureWidgetVisible(target, 0, 40);
        settle();
        ringCoversTarget();
        EXPECT_EQ(scroll->horizontalScrollBar()->maximum(), 0);
    }

    /** @brief 页面先于分组显示且有富余高度时，短行保持内容高度而不被拉伸。 */
    TEST_F(SettingsRowTest, RowsKeepIntrinsicHeightWhenViewportHasSpareSpace)
    {
        Host view(955, 800);
        auto *section = view.page->addSection(QStringLiteral("界面主题"));
        auto *comboRow = section->addRow(QStringLiteral("配色方案"), {}, makeCombo());
        auto *checkRow = section->addRow(QStringLiteral("启用动画"), {}, new CheckBox);
        settle();
        ASSERT_GT(view.page->scrollArea()->viewport()->height(), comboRow->height() + checkRow->height() + section->titleLabel()->height());
        EXPECT_EQ(comboRow->height(), static_cast<const QWidget *>(comboRow)->heightForWidth(comboRow->width()));
        EXPECT_EQ(checkRow->height(), static_cast<const QWidget *>(checkRow)->heightForWidth(checkRow->width()));
        EXPECT_LE(originIn(comboRow->field(), comboRow).y() + comboRow->field()->height(), comboRow->height());
        EXPECT_LE(originIn(checkRow->field(), checkRow).y() + checkRow->field()->height(), checkRow->height());
    }
} // namespace
