// 设置页公共外壳：页头固定、正文独立纵向滚动，页头与正文共用限宽网格。
#include "Gui/Controls/ScrollBar.h"
#include "Gui/Settings/SettingsPage.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/SquircleStyle.h"
#include "Gui/Theme/ThemeManager.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCoreApplication>
#include <QImage>
#include <QLabel>
#include <QPalette>
#include <QPointer>
#include <QPoint>
#include <QScrollArea>
#include <QScrollBar>
#include <QVBoxLayout>
#include <QWidget>

#include <memory>

using GyanisScribe::Gui::activePalette;
using GyanisScribe::Gui::activeThemeKind;
using GyanisScribe::Gui::buildApplicationPalette;
using GyanisScribe::Gui::kSettingsBodyInsetCompact;
using GyanisScribe::Gui::kSettingsBodyInsetWide;
using GyanisScribe::Gui::kSettingsNavWidthCompact;
using GyanisScribe::Gui::kSettingsNavWidthWide;
using GyanisScribe::Gui::kSettingsPageMaxContentWidth;
using GyanisScribe::Gui::kTextRolePointSizeBody;
using GyanisScribe::Gui::kTextRolePointSizePageTitle;
using GyanisScribe::Gui::paletteFor;
using GyanisScribe::Gui::SettingsPage;
using GyanisScribe::Gui::setTextThemeKind;
using GyanisScribe::Gui::TextRole;
using GyanisScribe::Gui::ThemeKind;
using GyanisScribe::Gui::ThemeManager;

namespace
{
    std::unique_ptr<QApplication> application;

    class SettingsGuiEnvironment final : public ::testing::Environment
    {
    public:
        void SetUp() override
        {
            // 像素断言按逻辑像素取样，与现有控件测试一样排除桌面缩放差异。
            qputenv("QT_SCALE_FACTOR", "1");
            static int   argumentCount = 1;
            static char  argumentZero[] = "TestGuiSettings";
            static char *arguments[] = {argumentZero, nullptr};
            application = std::make_unique<QApplication>(argumentCount, arguments);
            GyanisScribe::Gui::SquircleStyle::install();
        }

        void TearDown() override
        {
            application.reset();
        }
    };

    [[maybe_unused]] ::testing::Environment *const environment = ::testing::AddGlobalTestEnvironment(new SettingsGuiEnvironment);

    class SettingsPageTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            m_previousStyleSheet = qApp->styleSheet();
            m_previousPalette    = qApp->palette();
            m_previousThemeKind  = activeThemeKind();
        }

        void TearDown() override
        {
            setTextThemeKind(m_previousThemeKind);
            qApp->setPalette(m_previousPalette);
            qApp->setStyleSheet(m_previousStyleSheet);
        }

        static QString longIntro()
        {
            return QStringLiteral("这一页的说明会随着设置窗收窄而折行，原意保持不变；它不设固定行高，也不把整页铺成圆角卡片。长句仍然说明每个选项的作用与生效时机。").repeated(4);
        }

        /** 把主题挂到进程样式上，再创建页壳；后续换主题测试会重复进入。 */
        static void applyTheme(const ThemeKind kind)
        {
            setTextThemeKind(kind);
            qApp->setPalette(buildApplicationPalette(paletteFor(kind)));
            qApp->setStyleSheet(ThemeManager::styleSheetFor(kind));
        }

        static void settle()
        {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            QCoreApplication::processEvents();
        }

        /** 临时宿主：页壳填满右页，root 名与主窗一致以便取主题画布色。 */
        struct Host
        {
            Host(const int width, const int height, const QString &intro)
            {
                host.setObjectName(QStringLiteral("appRoot"));
                host.resize(width, height);
                auto *outer = new QVBoxLayout(&host);
                outer->setContentsMargins(0, 0, 0, 0);
                page = new SettingsPage(QStringLiteral("通用设置"), intro, &host);
                outer->addWidget(page);
                host.show();
                settle();
            }

            QWidget      host;
            SettingsPage *page = nullptr;
        };

        /** 页头与正文各一条列；正文标签文字从网格左缘再内缩 16px。 */
        static void expectColumns(const Host &view, const int inset, const int expectedWidth, const int hostWidth)
        {
            const auto *page = view.page;
            ASSERT_EQ(page->width(), hostWidth);
            const QPoint pageOrigin = page->mapTo(&view.host, QPoint(0, 0));
            QWidget *header = page->titleLabel()->parentWidget();
            ASSERT_NE(header, nullptr);
            ASSERT_EQ(page->introLabel()->parentWidget(), header);
            const QPoint headerOrigin = header->mapTo(&view.host, QPoint(0, 0));
            EXPECT_EQ(headerOrigin.x() - pageOrigin.x(), inset);
            EXPECT_EQ(headerOrigin.y() - pageOrigin.y(), 28);
            EXPECT_EQ(header->width(), expectedWidth);
            auto *scroll = page->scrollArea();
            EXPECT_EQ(scroll->mapTo(&view.host, QPoint(0, 0)).x() - pageOrigin.x(), inset);
            EXPECT_EQ(scroll->width(), expectedWidth);
            EXPECT_EQ(scroll->mapTo(&view.host, QPoint(0, 0)).y(), headerOrigin.y() + header->height() + 16);
            EXPECT_EQ(scroll->mapTo(&view.host, QPoint(0, 0)).y() - (page->introLabel()->mapTo(&view.host, QPoint(0, 0)).y() + page->introLabel()->height()), 16);
            EXPECT_EQ(page->titleLabel()->mapTo(&view.host, QPoint(0, 0)).x() - pageOrigin.x(), inset + 16);
            EXPECT_EQ(page->introLabel()->mapTo(&view.host, QPoint(0, 0)).x(), page->titleLabel()->mapTo(&view.host, QPoint(0, 0)).x());
            EXPECT_EQ(page->titleLabel()->width(), expectedWidth - 32);
            EXPECT_EQ(page->introLabel()->width(), expectedWidth - 32);
            EXPECT_EQ(page->contentWidget()->width(), expectedWidth);
            EXPECT_EQ(page->contentWidget()->mapTo(&view.host, QPoint(0, 0)).x(), pageOrigin.x() + inset);
        }

        QString  m_previousStyleSheet;
        QPalette m_previousPalette;
        ThemeKind m_previousThemeKind = ThemeKind::Light;
    };

    TEST_F(SettingsPageTest, ConstantsAndHeaderUseTheSharedSemanticRoles)
    {
        EXPECT_EQ(kSettingsPageMaxContentWidth, 820);
        EXPECT_EQ(kSettingsNavWidthWide, 224);
        EXPECT_EQ(kSettingsNavWidthCompact, 176);
        EXPECT_EQ(kSettingsBodyInsetWide, 32);
        EXPECT_EQ(kSettingsBodyInsetCompact, 24);

        applyTheme(ThemeKind::Light);
        Host view(1180, 760, QStringLiteral("管理界面语言、历史记录与启动行为。"));
        const auto *title = view.page->titleLabel();
        const auto *intro = view.page->introLabel();
        ASSERT_NE(title, nullptr);
        ASSERT_NE(intro, nullptr);
        EXPECT_EQ(title->objectName(), QStringLiteral("pageTitle"));
        EXPECT_EQ(intro->objectName(), QStringLiteral("pageHint"));
        EXPECT_EQ(title->text(), QStringLiteral("通用设置"));
        EXPECT_EQ(intro->text(), QStringLiteral("管理界面语言、历史记录与启动行为。"));
        EXPECT_EQ(title->accessibleName(), title->text());
        EXPECT_EQ(intro->accessibleName(), intro->text());
        EXPECT_EQ(title->accessibleDescription(), intro->text());
        EXPECT_EQ(title->property("uiTextRole").toInt(), static_cast<int>(TextRole::PageTitle));
        EXPECT_EQ(intro->property("uiTextRole").toInt(), static_cast<int>(TextRole::Body));
        EXPECT_EQ(title->font().pointSize(), kTextRolePointSizePageTitle);
        EXPECT_EQ(title->font().weight(), QFont::Weight(600));
        EXPECT_EQ(intro->font().pointSize(), kTextRolePointSizeBody);
        EXPECT_EQ(intro->font().weight(), QFont::Weight(400));
        EXPECT_TRUE(title->wordWrap());
        EXPECT_TRUE(intro->wordWrap());
        EXPECT_EQ(view.page->findChildren<QLabel *>(QStringLiteral("pageTitle")).size(), 1);
    }

    TEST_F(SettingsPageTest, OnlyTheBodyScrollsAndTheHeaderStaysFixed)
    {
        applyTheme(ThemeKind::Light);
        Host view(955, 600, QStringLiteral("说明不随正文滚走。"));
        auto *body = new QWidget(view.page->contentWidget());
        body->setObjectName(QStringLiteral("tallBody"));
        body->setMinimumHeight(1400);
        view.page->addBodyWidget(body);
        settle();

        auto *scroll = view.page->scrollArea();
        auto *content = view.page->contentWidget();
        ASSERT_EQ(scroll->objectName(), QStringLiteral("settingsScroll"));
        ASSERT_EQ(content->objectName(), QStringLiteral("settingsPageContent"));
        EXPECT_EQ(scroll->widget(), content);
        EXPECT_TRUE(scroll->widgetResizable());
        EXPECT_EQ(scroll->frameShape(), QFrame::NoFrame);
        EXPECT_EQ(scroll->horizontalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);
        EXPECT_EQ(scroll->horizontalScrollBar()->maximum(), 0);
        auto *bar = qobject_cast<GyanisScribe::Gui::ScrollBar *>(scroll->verticalScrollBar());
        ASSERT_NE(bar, nullptr);
        EXPECT_EQ(bar->orientation(), Qt::Vertical);
        EXPECT_GT(bar->maximum(), 0);

        const int titleY = view.page->titleLabel()->mapTo(&view.host, QPoint(0, 0)).y();
        const int introY = view.page->introLabel()->mapTo(&view.host, QPoint(0, 0)).y();
        const int bodyY  = body->mapTo(&view.host, QPoint(0, 0)).y();
        const int start  = bar->value();
        bar->setValue(start + (bar->maximum() - start) / 2);
        settle();
        EXPECT_GT(bar->value(), start);
        EXPECT_EQ(view.page->titleLabel()->mapTo(&view.host, QPoint(0, 0)).y(), titleY);
        EXPECT_EQ(view.page->introLabel()->mapTo(&view.host, QPoint(0, 0)).y(), introY);
        EXPECT_EQ(body->mapTo(&view.host, QPoint(0, 0)).y(), bodyY - (bar->value() - start));
        EXPECT_GT(body->height(), 0);

        // 滚到底时最后的内容仍完整可达，正文底部有实际留白而非被视口裁断。
        bar->setValue(bar->maximum());
        settle();
        const int bodyBottom = body->mapTo(&view.host, QPoint(0, 0)).y() + body->height();
        const int viewportBottom = scroll->viewport()->mapTo(&view.host, QPoint(0, 0)).y() + scroll->viewport()->height();
        EXPECT_LE(bodyBottom, viewportBottom);
        EXPECT_GE(viewportBottom - bodyBottom, 16);
    }

    TEST_F(SettingsPageTest, AddingBodyWidgetsKeepsTheOriginalInstancesAndOneHeader)
    {
        applyTheme(ThemeKind::Light);
        Host view(955, 720, QStringLiteral("说明。"));
        auto *title = view.page->titleLabel();
        auto *intro = view.page->introLabel();
        auto *scroll = view.page->scrollArea();
        auto *content = view.page->contentWidget();
        auto *bar = scroll->verticalScrollBar();
        const auto scrollPointer = scroll;
        QPointer<QWidget> bodyOne = new QWidget(view.page->contentWidget());
        bodyOne->setMinimumHeight(40);
        QPointer<QWidget> bodyTwo = new QWidget(view.page->contentWidget());
        bodyTwo->setMinimumHeight(40);
        view.page->addBodyWidget(bodyOne);
        view.page->addBodyWidget(bodyTwo);
        settle();
        EXPECT_EQ(bodyOne->parentWidget(), content);
        EXPECT_EQ(bodyTwo->parentWidget(), content);
        EXPECT_EQ(bodyOne->parentWidget()->findChildren<QWidget *>().count(bodyOne.data()), 1);
        EXPECT_EQ(view.page->titleLabel(), title);
        EXPECT_EQ(view.page->introLabel(), intro);
        EXPECT_EQ(view.page->scrollArea(), scrollPointer);
        EXPECT_EQ(view.page->scrollArea()->verticalScrollBar(), bar);
        EXPECT_EQ(view.page->contentWidget(), content);
        EXPECT_EQ(view.page->findChildren<QLabel *>(QStringLiteral("pageTitle")).size(), 1);
        EXPECT_EQ(view.page->findChildren<QLabel *>(QStringLiteral("pageHint")).size(), 1);
    }

    TEST_F(SettingsPageTest, ColumnsClampTo820AndKeepTheGridOnCompactAndWideHosts)
    {
        applyTheme(ThemeKind::Light);
        Host view(955, 760, longIntro());
        auto *body = new QWidget(view.page->contentWidget());
        body->setMinimumHeight(32);
        view.page->addBodyWidget(body);
        settle();
        expectColumns(view, 32, 820, 955);
        const auto *title = view.page->titleLabel();
        const auto *intro = view.page->introLabel();
        const auto *scroll = view.page->scrollArea();
        const auto *content = view.page->contentWidget();
        const auto *bar = scroll->verticalScrollBar();
        const int wideHeight = intro->height();
        EXPECT_GT(wideHeight, 0);
        EXPECT_EQ(wideHeight, intro->heightForWidth(intro->width()));

        view.page->setCompact(true);
        view.host.resize(683, 760);
        settle();
        expectColumns(view, 24, 683 - 48, 683);
        EXPECT_GT(intro->height(), wideHeight);
        EXPECT_EQ(intro->height(), intro->heightForWidth(intro->width()));
        EXPECT_EQ(view.page->titleLabel(), title);
        EXPECT_EQ(view.page->introLabel(), intro);
        EXPECT_EQ(view.page->scrollArea(), scroll);
        EXPECT_EQ(view.page->contentWidget(), content);
        EXPECT_EQ(scroll->verticalScrollBar(), bar);
        EXPECT_EQ(body->parentWidget(), content);

        view.page->setCompact(true);
        settle();
        expectColumns(view, 24, 635, 683);
        EXPECT_EQ(view.page->titleLabel(), title);
        EXPECT_EQ(view.page->scrollArea(), scroll);
        EXPECT_EQ(scroll->verticalScrollBar(), bar);

        view.page->setCompact(false);
        view.host.resize(955, 760);
        settle();
        expectColumns(view, 32, 820, 955);
        EXPECT_EQ(view.page->titleLabel(), title);
        EXPECT_EQ(view.page->introLabel(), intro);
        EXPECT_EQ(view.page->scrollArea(), scroll);
        EXPECT_EQ(view.page->contentWidget(), content);
        EXPECT_EQ(scroll->verticalScrollBar(), bar);
    }

    TEST_F(SettingsPageTest, CanvasAndEmptyScrollBodyStayTransparentInEveryTheme)
    {
        for (const ThemeKind kind: {ThemeKind::Light, ThemeKind::Dark, ThemeKind::HighContrast})
        {
            applyTheme(kind);
            Host view(955, 620, longIntro());
            auto *body = new QWidget(view.page->contentWidget());
            body->setMinimumHeight(40);
            view.page->addBodyWidget(body);
            settle();
            const QImage image = view.host.grab().toImage();
            const QColor expected = activePalette().windowBackground;
            const QPoint blankOutside(view.host.width() - 8, view.host.height() - 8);
            EXPECT_EQ(image.pixelColor(blankOutside).rgb(), expected.rgb()) << static_cast<int>(kind);
            auto *viewport = view.page->scrollArea()->viewport();
            const QPoint blankInViewport = viewport->mapTo(&view.host, QPoint(viewport->width() / 2, viewport->height() - 8));
            EXPECT_EQ(image.pixelColor(blankInViewport).rgb(), expected.rgb()) << static_cast<int>(kind);
            EXPECT_EQ(view.page->titleLabel()->palette().color(QPalette::WindowText).rgb(), activePalette().text.rgb()) << static_cast<int>(kind);
            EXPECT_EQ(view.page->introLabel()->palette().color(QPalette::WindowText).rgb(), activePalette().secondaryText.rgb()) << static_cast<int>(kind);
            EXPECT_GT(body->height(), 0);
        }
    }

} // namespace
