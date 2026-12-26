/**
 * @file TestSettingsNavigation.cpp
 * @brief 设置目录的分组、身份、输入状态与主题回归
 */

#include "Gui/Controls/FocusRing.h"
#include "Gui/Settings/SettingsNavigation.h"
#include "Gui/Settings/SettingsPage.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/ThemeManager.h"
#include "SettingsGuiTestSupport.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QEvent>
#include <QFont>
#include <QImage>
#include <QList>
#include <QListWidgetItem>
#include <QPalette>
#include <QPoint>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QVBoxLayout>
#include <QWidget>

#include <array>
#include <cmath>
#include <memory>
#include <string>

using GyanisScribe::Gui::activePalette;
using GyanisScribe::Gui::activeThemeKind;
using GyanisScribe::Gui::FocusRingController;
using GyanisScribe::Gui::FocusRingOverlay;
using GyanisScribe::Gui::kSettingsNavWidthCompact;
using GyanisScribe::Gui::kSettingsNavWidthWide;
using GyanisScribe::Gui::paletteFor;
using GyanisScribe::Gui::setTextThemeKind;
using GyanisScribe::Gui::SettingsNavigation;
using GyanisScribe::Gui::ThemeKind;
using SettingsGuiTestSupport::applyTheme;
using SettingsGuiTestSupport::settle;

namespace
{
    constexpr int kHostWidth = 280;
    constexpr int kHostHeight = 680;
    constexpr int kHostMargin = 24;

    const QStringList &catalogIds()
    {
        static const QStringList ids{
            QStringLiteral("opaque/common"), QStringLiteral("opaque/theme"), QStringLiteral("opaque/hotkey"),
            QStringLiteral("opaque/capture"), QStringLiteral("opaque/annotation"), QStringLiteral("opaque/pin"),
            QStringLiteral("opaque/record"), QStringLiteral("opaque/ocr"), QStringLiteral("opaque/history"),
            QStringLiteral("opaque/memory"), QStringLiteral("opaque/about"),
        };
        return ids;
    }

    void addCatalog(SettingsNavigation &nav)
    {
        const QString common = QStringLiteral("常规");
        const QString capture = QStringLiteral("采集与识别");
        const QString data = QStringLiteral("数据");
        nav.addEntry(catalogIds().at(0), common, QStringLiteral("通用"), QStringLiteral("Settings"));
        nav.addEntry(catalogIds().at(1), common, QStringLiteral("主题"), QStringLiteral("Theme"));
        nav.addEntry(catalogIds().at(2), common, QStringLiteral("快捷键"), QStringLiteral("Hotkey"));
        nav.addEntry(catalogIds().at(3), capture, QStringLiteral("截图"), QStringLiteral("Capture"));
        nav.addEntry(catalogIds().at(4), capture, QStringLiteral("标注"), QStringLiteral("Annotation"));
        nav.addEntry(catalogIds().at(5), capture, QStringLiteral("贴图"), QStringLiteral("Pin"));
        nav.addEntry(catalogIds().at(6), capture, QStringLiteral("录屏"), QStringLiteral("Record"));
        nav.addEntry(catalogIds().at(7), capture, QStringLiteral("文字识别"), QStringLiteral("Ocr"));
        nav.addEntry(catalogIds().at(8), data, QStringLiteral("历史"), QStringLiteral("History"));
        nav.addEntry(catalogIds().at(9), data, QStringLiteral("记忆库"), QStringLiteral("Memory"));
        nav.addEntry(catalogIds().at(10), QStringLiteral("关于"), QStringLiteral("关于"), QStringLiteral("About"));
    }

    class SettingsNavigationTest : public ::testing::Test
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
            Host()
            {
                widget.setObjectName(QStringLiteral("appRoot"));
                widget.resize(kHostWidth, kHostHeight);
                auto *outer = new QVBoxLayout(&widget);
                outer->setContentsMargins(kHostMargin, kHostMargin, kHostMargin, kHostMargin);
                outer->setSpacing(0);
                nav = new SettingsNavigation(&widget);
                outer->addWidget(nav);
                widget.show();
                settle();
            }

            QWidget               widget;
            SettingsNavigation   *nav = nullptr;
        };

        static QListWidgetItem *findPage(const SettingsNavigation &nav, const QString &label)
        {
            for (int row = 0; row < nav.count(); ++row)
            {
                QListWidgetItem *item = nav.item(row);
                if (item->text() == label && (item->flags() & Qt::ItemIsSelectable) != 0)
                {
                    return item;
                }
            }
            return nullptr;
        }

        static QListWidgetItem *findHeader(const SettingsNavigation &nav, const QString &label)
        {
            for (int row = 0; row < nav.count(); ++row)
            {
                QListWidgetItem *item = nav.item(row);
                if (item->text() == label && (item->flags() & Qt::ItemIsSelectable) == 0)
                {
                    return item;
                }
            }
            return nullptr;
        }

        static QPoint fillPoint(const SettingsNavigation &nav, const QListWidgetItem *item)
        {
            const QRect rect = nav.visualItemRect(item);
            return {rect.right() - 24, rect.center().y()};
        }

        static QColor colorAt(const SettingsNavigation &nav, const QPoint &point)
        {
            return nav.viewport()->grab().toImage().pixelColor(point);
        }

        static std::string colorName(const QColor &color)
        {
            return color.name(QColor::HexRgb).toStdString();
        }

        static void expectColor(const QColor &actual, const QColor &expected, const std::string &context)
        {
            EXPECT_EQ(actual.rgb(), expected.rgb()) << context << ": actual " << colorName(actual) << ", expected " << colorName(expected);
        }

        static void movePointer(SettingsNavigation &nav, const QPoint &point)
        {
            QMouseEvent move{QEvent::MouseMove, point, nav.viewport()->mapToGlobal(point),
                             Qt::NoButton, Qt::NoButton, Qt::NoModifier};
            QApplication::sendEvent(nav.viewport(), &move);
            settle();
        }

        static void leaveViewport(SettingsNavigation &nav)
        {
            QEvent leave{QEvent::Leave};
            QApplication::sendEvent(nav.viewport(), &leave);
            settle();
        }

    private:
        QString  m_previousStyleSheet;
        QPalette m_previousPalette;
        ThemeKind m_previousThemeKind = ThemeKind::Light;
    };

    TEST_F(SettingsNavigationTest, GroupsEntriesByFirstSectionOccurrenceInCallOrder)
    {
        Host host;
        SettingsNavigation &nav = *host.nav;
        addCatalog(nav);

        const QStringList expectedTexts{
            QStringLiteral("常规"), QStringLiteral("通用"), QStringLiteral("主题"), QStringLiteral("快捷键"),
            QStringLiteral("采集与识别"), QStringLiteral("截图"), QStringLiteral("标注"), QStringLiteral("贴图"),
            QStringLiteral("录屏"), QStringLiteral("文字识别"), QStringLiteral("数据"), QStringLiteral("历史"),
            QStringLiteral("记忆库"), QStringLiteral("关于"), QStringLiteral("关于"),
        };
        QStringList actualTexts;
        for (int row = 0; row < nav.count(); ++row)
        {
            actualTexts.append(nav.item(row)->text());
        }
        EXPECT_EQ(actualTexts, expectedTexts);

        QList<QVariant> visibleIds;
        for (const QVariant &id: nav.visiblePageIds())
        {
            visibleIds.append(id);
        }
        QList<QVariant> expectedIds;
        for (const QString &id: catalogIds())
        {
            expectedIds.append(QVariant{id});
        }
        EXPECT_EQ(nav.visiblePageIds(), expectedIds);
        for (const QString &section: {QStringLiteral("常规"), QStringLiteral("采集与识别"), QStringLiteral("数据"), QStringLiteral("关于")})
        {
            const QListWidgetItem *header = findHeader(nav, section);
            ASSERT_NE(header, nullptr) << section.toStdString();
            EXPECT_EQ(header->flags() & (Qt::ItemIsSelectable | Qt::ItemIsEnabled), Qt::NoItemFlags);
            EXPECT_FALSE(nav.selectPage(QVariant{section}));
        }

        SettingsNavigation interleaved;
        interleaved.addEntry(QStringLiteral("id/a"), QStringLiteral("第一组"), QStringLiteral("A"));
        interleaved.addEntry(QStringLiteral("id/b"), QStringLiteral("第二组"), QStringLiteral("B"));
        interleaved.addEntry(QStringLiteral("id/c"), QStringLiteral("第一组"), QStringLiteral("C"));
        interleaved.addEntry(QStringLiteral("id/d"), QStringLiteral("第三组"), QStringLiteral("D"));
        interleaved.addEntry(QStringLiteral("id/e"), QStringLiteral("第二组"), QStringLiteral("E"));
        QStringList interleavedTexts;
        for (int row = 0; row < interleaved.count(); ++row)
        {
            interleavedTexts.append(interleaved.item(row)->text());
        }
        const QStringList expectedInterleaved{
            QStringLiteral("第一组"), QStringLiteral("A"), QStringLiteral("C"),
            QStringLiteral("第二组"), QStringLiteral("B"), QStringLiteral("E"),
            QStringLiteral("第三组"), QStringLiteral("D"),
        };
        EXPECT_EQ(interleavedTexts, expectedInterleaved);
        QList<QVariant> expectedInterleavedIds;
        for (const QString &id: {QStringLiteral("id/a"), QStringLiteral("id/c"), QStringLiteral("id/b"), QStringLiteral("id/e"), QStringLiteral("id/d")})
        {
            expectedInterleavedIds.append(QVariant{id});
        }
        EXPECT_EQ(interleaved.visiblePageIds(), expectedInterleavedIds);
    }

    TEST_F(SettingsNavigationTest, SelectionAndKeyboardDependOnOpaquePageIdentity)
    {
        Host host;
        SettingsNavigation &nav = *host.nav;
        addCatalog(nav);
        QSignalSpy spy{&nav, &SettingsNavigation::userActivated};
        const QString themeId = catalogIds().at(1);
        QListWidgetItem *theme = findPage(nav, QStringLiteral("主题"));
        ASSERT_NE(theme, nullptr);
        const int themeRow = nav.row(theme);
        EXPECT_GE(themeRow, 2);
        EXPECT_FALSE(nav.currentPageId().isValid());

        EXPECT_TRUE(nav.selectPage(themeId));
        settle();
        EXPECT_EQ(nav.currentPageId().toString(), themeId);
        EXPECT_EQ(nav.currentRow(), themeRow);
        EXPECT_EQ(nav.currentItem(), theme);
        const QList<QListWidgetItem *> selected = nav.selectedItems();
        ASSERT_EQ(selected.size(), 1);
        EXPECT_EQ(selected.first(), theme);
        EXPECT_TRUE(theme->isSelected());
        EXPECT_EQ(spy.count(), 0);

        EXPECT_TRUE(nav.selectPage(themeId));
        settle();
        EXPECT_EQ(spy.count(), 0);
        EXPECT_FALSE(nav.selectPage(QStringLiteral("opaque/missing")));
        EXPECT_EQ(nav.currentPageId().toString(), themeId);
        EXPECT_EQ(nav.selectedItems().size(), 1);
        EXPECT_EQ(nav.selectedItems().first(), theme);

        const QString memoryId = catalogIds().at(9);
        EXPECT_TRUE(nav.selectPage(memoryId));
        settle();
        EXPECT_EQ(nav.currentPageId().toString(), memoryId);
        EXPECT_NE(nav.currentRow(), themeRow);
        EXPECT_EQ(nav.selectedItems().size(), 1);
        EXPECT_EQ(nav.selectedItems().first(), nav.currentItem());
        EXPECT_EQ(spy.count(), 0);
    }

    TEST_F(SettingsNavigationTest, RealPointerAndArrowKeysSkipHeadersAndReemitOnlyOnChange)
    {
        Host host;
        SettingsNavigation &nav = *host.nav;
        addCatalog(nav);
        QSignalSpy spy{&nav, &SettingsNavigation::userActivated};
        QWidget *viewport = nav.viewport();

        QListWidgetItem *theme = findPage(nav, QStringLiteral("主题"));
        QListWidgetItem *hotkey = findPage(nav, QStringLiteral("快捷键"));
        QListWidgetItem *capture = findPage(nav, QStringLiteral("截图"));
        ASSERT_NE(theme, nullptr);
        ASSERT_NE(hotkey, nullptr);
        ASSERT_NE(capture, nullptr);
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, fillPoint(nav, theme));
        settle();
        EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(1));
        EXPECT_EQ(spy.count(), 1);
        EXPECT_EQ(spy.at(0).at(0).toString(), catalogIds().at(1));
        EXPECT_EQ(nav.selectedItems().size(), 1);
        EXPECT_EQ(nav.selectedItems().first(), theme);

        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, fillPoint(nav, theme));
        settle();
        EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(1));
        EXPECT_EQ(spy.count(), 1);

        QListWidgetItem *dataHeader = findHeader(nav, QStringLiteral("数据"));
        ASSERT_NE(dataHeader, nullptr);
        const QRect dataHeaderRect = nav.visualItemRect(dataHeader);
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, dataHeaderRect.center());
        settle();
        EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(1));
        EXPECT_EQ(nav.selectedItems().size(), 1);
        EXPECT_EQ(nav.selectedItems().first(), theme);
        EXPECT_EQ(nav.currentItem(), theme);
        EXPECT_EQ(spy.count(), 1);

        nav.setFocus(Qt::MouseFocusReason);
        settle();
        QTest::keyClick(&nav, Qt::Key_Down);
        settle();
        EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(2));
        EXPECT_EQ(spy.count(), 2);
        EXPECT_EQ(spy.at(1).at(0).toString(), catalogIds().at(2));
        EXPECT_EQ(nav.selectedItems().size(), 1);
        EXPECT_EQ(nav.selectedItems().first(), hotkey);
        EXPECT_EQ(nav.currentItem(), hotkey);

        QTest::keyClick(&nav, Qt::Key_Down);
        settle();
        EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(3));
        EXPECT_EQ(nav.currentRow(), nav.row(capture));
        EXPECT_EQ(nav.selectedItems().size(), 1);
        EXPECT_EQ(nav.selectedItems().first(), capture);
        EXPECT_EQ(spy.count(), 3);

        QTest::keyClick(&nav, Qt::Key_Up);
        settle();
        EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(2));
        EXPECT_EQ(nav.currentRow(), nav.row(hotkey));
        EXPECT_EQ(spy.count(), 4);

        QListWidgetItem *common = findPage(nav, QStringLiteral("通用"));
        ASSERT_NE(common, nullptr);
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, fillPoint(nav, common));
        settle();
        const int commonSignals = spy.count();
        EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(0));
        nav.setFocus(Qt::MouseFocusReason);
        QTest::keyClick(&nav, Qt::Key_Up);
        settle();
        EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(0));
        EXPECT_EQ(nav.selectedItems().size(), 1);
        EXPECT_EQ(nav.selectedItems().first(), common);
        EXPECT_EQ(spy.count(), commonSignals);

        QListWidgetItem *about = findPage(nav, QStringLiteral("关于"));
        ASSERT_NE(about, nullptr);
        EXPECT_TRUE(nav.selectPage(catalogIds().at(10)));
        settle();
        nav.setFocus(Qt::MouseFocusReason);
        QTest::keyClick(&nav, Qt::Key_Down);
        settle();
        EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(10));
        EXPECT_EQ(nav.selectedItems().size(), 1);
        EXPECT_EQ(nav.selectedItems().first(), about);
        EXPECT_EQ(spy.count(), commonSignals);
    }

    TEST_F(SettingsNavigationTest, SinglePageSectionSharingThePageNameDoesNotRepeatTheHeader)
    {
        Host host;
        SettingsNavigation &nav = *host.nav;
        addCatalog(nav);
        nav.resize(kSettingsNavWidthWide, 640);
        settle();
        QListWidgetItem *aboutHeader = findHeader(nav, QStringLiteral("关于"));
        QListWidgetItem *about = findPage(nav, QStringLiteral("关于"));
        ASSERT_NE(aboutHeader, nullptr);
        ASSERT_NE(about, nullptr);
        EXPECT_TRUE(aboutHeader->isHidden());
        EXPECT_TRUE(nav.visualItemRect(aboutHeader).isEmpty());
        EXPECT_FALSE(about->icon().isNull());
        int visibleHeaders = 0;
        for (int row = 0; row < nav.count(); ++row)
        {
            const QListWidgetItem *item = nav.item(row);
            visibleHeaders += !item->isHidden() && item->data(Qt::UserRole + 1).toBool();
        }
        EXPECT_EQ(visibleHeaders, 3);

        QSignalSpy spy{&nav, &SettingsNavigation::userActivated};
        const QRect aboutRect = nav.visualItemRect(about);
        ASSERT_FALSE(aboutRect.isEmpty());
        QTest::mouseClick(nav.viewport(), Qt::LeftButton, Qt::NoModifier, aboutRect.center());
        settle();
        EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(10));
        EXPECT_EQ(spy.count(), 1);
    }

    TEST_F(SettingsNavigationTest, SectionHeaderFollowsVisibleSameNamedPages)
    {
        Host host;
        SettingsNavigation &nav = *host.nav;
        const QString section = QStringLiteral("同名");
        nav.addEntry(QStringLiteral("same"), section, section);
        nav.addEntry(QStringLiteral("other"), section, QStringLiteral("其他"));
        nav.addEntry(QStringLiteral("another"), section, QStringLiteral("另一页"));
        QListWidgetItem *header = findHeader(nav, section);
        ASSERT_NE(header, nullptr);
        EXPECT_FALSE(header->isHidden());

        nav.setEntryVisible(QStringLiteral("other"), false);
        nav.setEntryVisible(QStringLiteral("another"), false);
        settle();
        EXPECT_TRUE(header->isHidden());

        nav.setEntryVisible(QStringLiteral("other"), true);
        settle();
        EXPECT_FALSE(header->isHidden());

        nav.setEntryVisible(QStringLiteral("same"), false);
        nav.setEntryVisible(QStringLiteral("other"), false);
        settle();
        EXPECT_TRUE(header->isHidden());

        nav.setEntryVisible(QStringLiteral("other"), true);
        settle();
        EXPECT_FALSE(header->isHidden());

        nav.setEntryVisible(QStringLiteral("same"), true);
        nav.setEntryVisible(QStringLiteral("another"), true);
        settle();
        EXPECT_FALSE(header->isHidden());
        EXPECT_EQ(nav.visiblePageIds().size(), 3);
    }

    TEST_F(SettingsNavigationTest, HidingAndRestoringPagesKeepsIdentityAndSkipsEmptySections)
    {
        Host host;
        SettingsNavigation &nav = *host.nav;
        addCatalog(nav);
        QSignalSpy spy{&nav, &SettingsNavigation::userActivated};
        EXPECT_TRUE(nav.selectPage(catalogIds().at(4)));
        settle();
        QListWidgetItem *header = findHeader(nav, QStringLiteral("采集与识别"));
        ASSERT_NE(header, nullptr);

        for (int index = 3; index <= 7; ++index)
        {
            nav.setEntryVisible(catalogIds().at(index), false);
            settle();
        }
        EXPECT_TRUE(header->isHidden());
        EXPECT_FALSE(nav.currentPageId().isValid());
        EXPECT_TRUE(nav.selectedItems().isEmpty());
        EXPECT_EQ(spy.count(), 0);
        EXPECT_EQ(nav.visiblePageIds().size(), 6);
        EXPECT_FALSE(nav.visiblePageIds().contains(catalogIds().at(4)));

        nav.setEntryVisible(catalogIds().at(4), true);
        settle();
        EXPECT_FALSE(header->isHidden());
        EXPECT_FALSE(nav.currentPageId().isValid());
        EXPECT_TRUE(nav.selectedItems().isEmpty());
        EXPECT_EQ(spy.count(), 0);
        EXPECT_TRUE(nav.selectPage(catalogIds().at(4)));
        settle();
        EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(4));
        EXPECT_EQ(nav.selectedItems().size(), 1);
        EXPECT_EQ(spy.count(), 0);

        nav.setEntryVisible(QStringLiteral("opaque/second-missing"), false);
        settle();
        EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(4));
        EXPECT_EQ(nav.selectedItems().size(), 1);
        EXPECT_EQ(spy.count(), 0);
        nav.setEntryVisible(QStringLiteral("opaque/missing"), false);
        EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(4));
    }

    TEST_F(SettingsNavigationTest, IconReplacementAndCompactWidthTouchOnlyTheirTarget)
    {
        Host host;
        SettingsNavigation &nav = *host.nav;
        addCatalog(nav);
        nav.resize(kSettingsNavWidthWide, 640);
        settle();
        QListWidgetItem *capture = findPage(nav, QStringLiteral("截图"));
        QListWidgetItem *ocr = findPage(nav, QStringLiteral("文字识别"));
        ASSERT_NE(capture, nullptr);
        ASSERT_NE(ocr, nullptr);
        EXPECT_EQ(nav.width(), kSettingsNavWidthWide);
        EXPECT_EQ(nav.visualItemRect(capture).width(), nav.viewport()->width());
        const qint64 otherIconKey = ocr->icon().cacheKey();
        QPixmap pixmap{16, 16};
        pixmap.fill(QColor{244, 91, 47});
        const QIcon replacement{pixmap};
        nav.setEntryIcon(catalogIds().at(3), replacement);
        settle();
        EXPECT_EQ(capture->icon().pixmap(16).toImage().pixelColor(8, 8), QColor(244, 91, 47));
        EXPECT_EQ(ocr->icon().cacheKey(), otherIconKey);
        nav.setEntryIcon(QStringLiteral("opaque/missing"), QIcon{});
        EXPECT_EQ(capture->icon().pixmap(16).toImage().pixelColor(8, 8), QColor(244, 91, 47));

        const int wideHeight = nav.visualItemRect(capture).height();
        nav.setCompact(true);
        settle();
        EXPECT_EQ(nav.width(), kSettingsNavWidthCompact);
        EXPECT_EQ(nav.viewport()->width(), kSettingsNavWidthCompact);
        EXPECT_EQ(nav.visualItemRect(capture).width(), kSettingsNavWidthCompact);
        EXPECT_EQ(nav.visualItemRect(capture).height(), wideHeight);
        EXPECT_EQ(capture->icon().pixmap(16).toImage().pixelColor(8, 8), QColor(244, 91, 47));
        EXPECT_EQ(nav.currentPageId().isValid(), false);

        QFont enlarged = nav.font();
        enlarged.setPointSize(16);
        nav.setFont(enlarged);
        nav.doItemsLayout();
        settle();
        EXPECT_GT(nav.visualItemRect(capture).height(), wideHeight);
        EXPECT_GT(nav.visualItemRect(ocr).height(), wideHeight);

        nav.setCompact(false);
        settle();
        EXPECT_EQ(nav.width(), kSettingsNavWidthWide);
        EXPECT_EQ(nav.visualItemRect(ocr).width(), kSettingsNavWidthWide);
    }

    TEST_F(SettingsNavigationTest, EveryThemePaintsRolesPressedHoverFocusAndReadableHeaders)
    {
        Host host;
        SettingsNavigation &nav = *host.nav;
        addCatalog(nav);
        QWidget *viewport = nav.viewport();
        for (const ThemeKind kind: {ThemeKind::Light, ThemeKind::Dark, ThemeKind::HighContrast})
        {
            const std::string themeName = kind == ThemeKind::Light ? "light" : kind == ThemeKind::Dark ? "dark" : "contrast";
            applyTheme(kind);
            settle();
            const auto palette = activePalette();
            EXPECT_EQ(paletteFor(kind).surface.rgb(), activePalette().surface.rgb());
            EXPECT_TRUE(nav.selectPage(catalogIds().at(1)));
            settle();
            QListWidgetItem *theme = findPage(nav, QStringLiteral("主题"));
            QListWidgetItem *common = findPage(nav, QStringLiteral("通用"));
            QListWidgetItem *capture = findPage(nav, QStringLiteral("截图"));
            ASSERT_NE(theme, nullptr);
            ASSERT_NE(common, nullptr);
            ASSERT_NE(capture, nullptr);
            const QRect selectedRect = nav.visualItemRect(theme);

            expectColor(colorAt(nav, fillPoint(nav, theme)), palette.accentSoft, themeName + " selected fill");
            int accentColumns = 0;
            for (int x = selectedRect.left(); x < selectedRect.left() + 6; ++x)
            {
                if (colorAt(nav, QPoint{x, selectedRect.center().y()}) == palette.accent)
                {
                    ++accentColumns;
                }
            }
            if (kind == ThemeKind::HighContrast)
            {
                // 高对比度保留满宽 2px 焦点式描边，其余主题使用内缩的暖中性圆角底。
                EXPECT_EQ(accentColumns, 2) << themeName << ": selected border";
                expectColor(colorAt(nav, QPoint{selectedRect.left() + 1, selectedRect.center().y()}), palette.accent, themeName + " selected border");
            }
            else
            {
                EXPECT_EQ(accentColumns, 0) << themeName << ": selected item uses a neutral pill without an accent strip";
            }

            movePointer(nav, fillPoint(nav, common));
            expectColor(colorAt(nav, fillPoint(nav, common)), palette.hover, themeName + " hover fill");

            QTest::mousePress(viewport, Qt::LeftButton, Qt::NoModifier, fillPoint(nav, capture));
            settle();
            expectColor(colorAt(nav, fillPoint(nav, capture)), palette.pressed, themeName + " pressed fill");
            QTest::mouseRelease(viewport, Qt::LeftButton, Qt::NoModifier, fillPoint(nav, capture));
            settle();
            expectColor(colorAt(nav, fillPoint(nav, capture)), palette.accentSoft, themeName + " released selected fill");
            EXPECT_EQ(nav.currentPageId().toString(), catalogIds().at(3));

            leaveViewport(nav);
            settle();
            expectColor(colorAt(nav, fillPoint(nav, common)), palette.surface, themeName + " after leave");
            movePointer(nav, fillPoint(nav, common));
            expectColor(colorAt(nav, fillPoint(nav, common)), palette.hover, themeName + " hover before press");
            QTest::mousePress(viewport, Qt::LeftButton, Qt::NoModifier, fillPoint(nav, common));
            settle();
            expectColor(colorAt(nav, fillPoint(nav, common)), palette.pressed, themeName + " pressed before leave");
            leaveViewport(nav);
            settle();
            expectColor(colorAt(nav, fillPoint(nav, common)), palette.accentSoft, themeName + " pressed reset by leave");
            QTest::mouseRelease(viewport, Qt::LeftButton, Qt::NoModifier, fillPoint(nav, common));
            settle();

            QTest::mousePress(viewport, Qt::LeftButton, Qt::NoModifier, fillPoint(nav, capture));
            settle();
            expectColor(colorAt(nav, fillPoint(nav, capture)), palette.pressed, themeName + " pressed before blur");
            nav.clearFocus();
            settle();
            expectColor(colorAt(nav, fillPoint(nav, capture)), palette.accentSoft, themeName + " pressed reset by blur");
            QTest::mouseRelease(viewport, Qt::LeftButton, Qt::NoModifier, fillPoint(nav, capture));
            settle();

            // 一级分类是分组标题：更大、更粗、用正文主色，点按只在展开箭头底座上给反馈。
            QListWidgetItem *header = findHeader(nav, QStringLiteral("数据"));
            ASSERT_NE(header, nullptr);
            EXPECT_EQ(header->font().weight(), QFont::Bold);
            EXPECT_EQ(header->font().pointSize(), theme->font().pointSize() + 1);
            EXPECT_EQ(theme->font().weight(), QFont::Normal);
            EXPECT_EQ(theme->font().pointSize(), 10);
            const QRect headerRect = nav.visualItemRect(header);
            // 展开状态用向下的箭头；折叠后换成向右的箭头，并隐藏该组子项。
            const auto disclosureInk = [&](const QRect &row)
            {
                const QImage shot = viewport->grab().toImage();
                int strongest = 765;
                for (int y = row.top(); y <= row.bottom(); ++y)
                {
                    for (int x = row.left() + 12; x <= row.left() + 34; ++x)
                    {
                        const QColor pixel = shot.pixelColor(x, y);
                        const int distance = std::abs(pixel.red() - palette.secondaryText.red()) +
                                             std::abs(pixel.green() - palette.secondaryText.green()) +
                                             std::abs(pixel.blue() - palette.secondaryText.blue());
                        strongest = std::min(strongest, distance);
                    }
                }
                return strongest;
            };
            EXPECT_LE(disclosureInk(headerRect), 6) << themeName << ": expanded disclosure uses secondary ink";
            const auto textInkNear = [&](const QRect &row, const QColor &candidate, const int fromX)
            {
                const QImage shot = viewport->grab().toImage();
                int nearest = 765;
                for (int y = row.top(); y <= row.bottom(); ++y)
                {
                    for (int x = fromX; x <= row.right() - 4; ++x)
                    {
                        const QColor pixel = shot.pixelColor(x, y);
                        const int distance = std::abs(pixel.red() - candidate.red()) +
                                             std::abs(pixel.green() - candidate.green()) +
                                             std::abs(pixel.blue() - candidate.blue());
                        nearest = std::min(nearest, distance);
                    }
                }
                return nearest;
            };
            EXPECT_LE(textInkNear(headerRect, palette.text, headerRect.left() + 30), 6) << themeName << ": enabled header uses primary text";
            // 单击标题只切换展开状态，不改变当前选中项。
            const QVariant beforeToggle = nav.currentPageId();
            QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, fillPoint(nav, header));
            settle();
            EXPECT_EQ(nav.currentPageId(), beforeToggle);
            EXPECT_FALSE(nav.isSectionExpanded(QStringLiteral("数据")));
            EXPECT_TRUE(findPage(nav, QStringLiteral("历史"))->isHidden());
            EXPECT_TRUE(findPage(nav, QStringLiteral("记忆库"))->isHidden());
            EXPECT_LE(disclosureInk(headerRect), 6) << themeName << ": collapsed disclosure uses secondary ink";
            QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, fillPoint(nav, header));
            settle();
            EXPECT_TRUE(nav.isSectionExpanded(QStringLiteral("数据")));
            EXPECT_FALSE(findPage(nav, QStringLiteral("历史"))->isHidden());
            // 父级悬停与按下只点亮箭头底座，不铺整行；与子项胶囊反馈明显不同。
            const QRect hoveredHeader = nav.visualItemRect(header);
            ASSERT_FALSE(hoveredHeader.isEmpty());
            movePointer(nav, QPoint{hoveredHeader.left() + 23, hoveredHeader.center().y()});
            expectColor(colorAt(nav, QPoint{hoveredHeader.left() + 17, hoveredHeader.center().y()}), palette.hover, themeName + " header hover chip");
            expectColor(colorAt(nav, fillPoint(nav, header)), palette.surface, themeName + " header row outside chip stays quiet");
            QTest::mousePress(viewport, Qt::LeftButton, Qt::NoModifier, fillPoint(nav, header));
            settle();
            expectColor(colorAt(nav, QPoint{hoveredHeader.left() + 17, hoveredHeader.center().y()}), palette.pressed, themeName + " header pressed chip");
            QTest::mouseRelease(viewport, Qt::LeftButton, Qt::NoModifier, fillPoint(nav, header));
            settle();
            // 按下与抬起落在同一标题上：这次点击把刚展开的分组再次收起，当前页未变。
            EXPECT_FALSE(nav.isSectionExpanded(QStringLiteral("数据")));
            EXPECT_EQ(nav.currentPageId(), beforeToggle);
            nav.setEnabled(false);
            settle();
            EXPECT_LE(textInkNear(headerRect, palette.secondaryText, headerRect.left() + 30), 6) << themeName << ": disabled header stays readable";
            nav.setEnabled(true);
            settle();
            // 当前页切回已折叠分组时自动展开，归属提示随之回来。
            EXPECT_TRUE(nav.selectPage(QStringLiteral("opaque/history")));
            settle();
            EXPECT_TRUE(nav.isSectionExpanded(QStringLiteral("数据")));
            EXPECT_EQ(nav.currentPageId().toString(), QStringLiteral("opaque/history"));
            EXPECT_FALSE(findPage(nav, QStringLiteral("历史"))->isHidden());
            leaveViewport(nav);
            settle();
        }
    }

    TEST_F(SettingsNavigationTest, KeyboardFocusShowsTheSharedSingleRingOutsideTheDirectory)
    {
        Host host;
        SettingsNavigation &nav = *host.nav;
        addCatalog(nav);
        const auto palette = activePalette();
        auto controller = std::make_unique<FocusRingController>([] { return activePalette(); });
        controller->setThemeKind(ThemeKind::Light);
        qApp->installEventFilter(controller.get());
        nav.setFocus(Qt::TabFocusReason);
        settle();

        const auto overlays = host.widget.findChildren<FocusRingOverlay *>();
        EXPECT_EQ(overlays.size(), 1);
        if (!overlays.isEmpty())
        {
            const QRect target = nav.geometry().translated(nav.parentWidget()->mapTo(&host.widget, QPoint{0, 0}));
            EXPECT_EQ(overlays.first()->geometry(), target.adjusted(-6, -6, 6, 6));
            EXPECT_TRUE(overlays.first()->isVisible());
            const QImage shot = host.widget.grab().toImage();
            const QColor ring = shot.pixelColor(target.left() - 1, target.center().y());
            EXPECT_GT(ring.blue(), ring.red() + 18) << "keyboard focus must draw a visible accent ring";
            EXPECT_TRUE(ring.blue() > ring.red() + 18) << "focus ring must be the accent, not the surface";
        }
        qApp->removeEventFilter(controller.get());
        controller.reset();
    }
} // namespace
