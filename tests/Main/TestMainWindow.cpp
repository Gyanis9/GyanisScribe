// 主窗口的接线判据：导航行—页内容—配置键三者要互指。
// 逐格核对的写法来自一个具体的坑：设置页的每一行都同时有「界面里的控件」和「另一头的读端」，
// 只测其中一头时，另一头改成别的键也照样全绿。
#include "App/CaptureIntent.h"
#include "App/CustomHotkeys.h"
#include "App/HotkeyLabels.h"
#include "Core/Hotkey/HotkeyManager.h"
#include "Main/MainWindow.h"
#include "OfflineUpdateNetwork.h"

#include "App/RewindCoordinator.h"
#include "App/TrayController.h"
#include "Core/Capture/IScreenCaptureSource.h"
#include "Gui/Memory/ImportProgressDialog.h"
#include "Plugins/Recording/FfmpegAudioDevices.h"
#include "Gui/Annotation/AnnotationToolbar.h"
#include "Core/Capture/ScreenUtils.h"
#include "Core/History/HistoryRules.h"
#include "Core/History/HistoryStore.h"
#include "Core/Memory/MemoryIndex.h"
#include "Gui/Memory/MemoryView.h"
#include "Core/Pin/PinLayout.h"
#include "Core/Pin/PinTransform.h"
#include "Core/Pick/PickGeometry.h"
#include "Platform/IPlatformIntegration.h"
#include "Core/Record/RecorderConfig.h"
#include "Core/Rewind/RewindConfig.h"
#include "Base/Logger.h"
#include "Core/Image/OutputDecoration.h"
#include "Base/Paths.h"
#include "Base/Text.h"
#include "Core/Settings/ISettingsStore.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Hotkey/HotkeyCombination.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/Controls/AppShortcuts.h"
#include "Gui/Controls/Button.h"
#include "Gui/Controls/CheckBox.h"
#include "Gui/Controls/ScrollBar.h"
#include "Gui/History/HistoryView.h"
#include "Gui/Settings/SettingsBrowser.h"
#include "Gui/Settings/SettingsNavigation.h"
#include "Gui/Settings/SettingsPage.h"
#include "Gui/Settings/SettingsSearchEdit.h"
#include "Gui/Settings/SettingsRow.h"
#include "Gui/Settings/SettingsSection.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Controls/HotkeyEdit.h"
#include "Gui/Controls/ListWidget.h"
#include "Gui/Controls/MessageDialog.h"
#include "Gui/Controls/SpinBox.h"
#include "Gui/Resources/IconProvider.h"
#include "Gui/Theme/Language.h"
#include "Gui/Theme/SquircleStyle.h"
#include "Gui/Theme/ThemeManager.h"

#include <gtest/gtest.h>

using GyanisScribe::App::UpdateVerdict;
using GyanisScribe::Main::screenCaptureLabels;
using GyanisScribe::Main::updateStatusHtml;
using GyanisScribe::TestSupport::OfflineUpdateNetwork;
using GyanisScribe::TestSupport::OfflineUpdateReply;

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QCoreApplication>
#include <QScopeGuard>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QFormLayout>
#include <QVBoxLayout>
#include <QFontMetrics>
#include <QComboBox>
#include <QByteArray>
#include <QIcon>
#include <QImage>
#include <QSet>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPixmap>
#include <QPoint>
#include <QPushButton>
#include <QSpinBox>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QToolButton>
#include <QResizeEvent>
#include <QShortcut>
#include <QSignalSpy>
#include <QTest>
#include <QWidget>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
    using GyanisScribe::Core::HistoryStore;
    using GyanisScribe::Core::SettingsStore;
    using GyanisScribe::Gui::AnnotationToolbar;
    using GyanisScribe::Gui::AppLanguage;
    using GyanisScribe::Gui::IconProvider;
    using GyanisScribe::Gui::ThemeManager;
    using GyanisScribe::Main::MainWindow;
    using GyanisScribe::Main::MainWindowPage;
    using GyanisScribe::Main::pageChoices;

    std::unique_ptr<QApplication> application;

    // argv 的缓冲要活在 QApplication 的整个生命周期里：Qt 只留指针不留副本，
    // 放在函数栈上的话之后任何一次 applicationDirPath() 都会读到已释放的内存
    inline static int   kArgumentCount  = 1;
    inline static char  kArgumentZero[] = "TestMainWindow";
    inline static char *kArguments[]    = {kArgumentZero, nullptr};

    QString toQString(const std::string_view text)
    {
        return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
    }

    /// 记录关于页交给系统的链接，不启动浏览器。
    class AboutUrlCapture final : public QObject
    {
        Q_OBJECT

    public:
        [[nodiscard]] const QList<QUrl> &urls() const noexcept
        {
            return m_urls;
        }

    public slots:
        void recordUrl(const QUrl &url)
        {
            m_urls.append(url);
        }

    private:
        QList<QUrl> m_urls;
    };

    /// 只临时接住本用例内的 http/https 入口，退出时恢复系统原有处理。
    struct AboutUrlGuard final
    {
        explicit AboutUrlGuard(AboutUrlCapture *capture) : m_capture(capture)
        {
            for (const auto *scheme: {"http", "https"})
            {
                QDesktopServices::setUrlHandler(QString::fromLatin1(scheme), m_capture, "recordUrl");
            }
        }

        ~AboutUrlGuard()
        {
            for (const auto *scheme: {"http", "https"})
            {
                QDesktopServices::unsetUrlHandler(QString::fromLatin1(scheme));
            }
        }

        AboutUrlCapture *m_capture;
    };

    /// 写盘必败的配置后端：只拦 setValue，读路径仍是真实那份 SettingsStore，用来钉住界面回滚与协调器读数
    class FailingSettingsStore final : public SettingsStore
    {
    public:
        using SettingsStore::SettingsStore;

        [[nodiscard]] GyanisScribe::Base::Expected<void> setValue(const std::string_view key, const QVariant &value) override
        {
            if (failWrites)
            {
                ++rejected;
                return std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::FileWriteFailed, message.toStdString()});
            }
            return SettingsStore::setValue(key, value);
        }

        bool    failWrites = false;
        int     rejected   = 0;
        QString message    = QStringLiteral("配置项写不进去：磁盘只读（测试注入）");
    };

    /// 只够构造协调器的最小抓帧来源：用例走不到抓帧，真被调用时直接报不可用
    class UnusedCaptureSource final : public GyanisScribe::Core::IScreenCaptureSource
    {
    public:
        [[nodiscard]] GyanisScribe::Base::Expected<GyanisScribe::Base::CapturedImage> grabScreen(const QString &) const override
        {
            return std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::ScreenUnavailable, "测试替身：不应抓帧"});
        }
        [[nodiscard]] GyanisScribe::Base::Expected<GyanisScribe::Base::CapturedImage> grabWindow(const quintptr) const override
        {
            return std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::ScreenUnavailable, "测试替身：不应抓帧"});
        }
    };

    /// 没有锁屏通知的平台：协调器读出配置后停在 Disabled，不抓帧也不碰真桌面
    class NoSessionPlatform final : public GyanisScribe::Platform::IPlatformIntegration
    {
    public:
        using IPlatformIntegration::IPlatformIntegration;
        [[nodiscard]] GyanisScribe::Platform::PlatformCapabilities capabilities() const noexcept override
        {
            return {};
        }
        [[nodiscard]] QString displayName() const override
        {
            return QStringLiteral("NoSession");
        }
        [[nodiscard]] std::unique_ptr<GyanisScribe::Platform::IHotkeyBackend> createHotkeyBackend() override
        {
            return {};
        }
        [[nodiscard]] GyanisScribe::Base::Expected<GyanisScribe::Platform::ForegroundWindow> foregroundWindow() const override
        {
            return GyanisScribe::Platform::ForegroundWindow{1, QStringLiteral("Editor")};
        }
        [[nodiscard]] GyanisScribe::Base::Expected<bool> autostartEnabled() const override
        {
            return false;
        }
        [[nodiscard]] GyanisScribe::Base::Expected<void> setAutostart(const bool) override
        {
            return {};
        }
        [[nodiscard]] GyanisScribe::Base::Expected<std::vector<GyanisScribe::Platform::ScreenWindow>> screenWindows() const override
        {
            return std::vector<GyanisScribe::Platform::ScreenWindow>{};
        }
        [[nodiscard]] GyanisScribe::Base::Expected<std::vector<QRect>> elementChainAtPoint(const QPoint &, const std::vector<quintptr> &) const override
        {
            return std::vector<QRect>{};
        }
    };

    /// 色板写盘可注入成败的主窗口：其余构造与生产同一条路，只在最后一环替换写文件
    class PaletteExportWindow final : public MainWindow
    {
    public:
        using MainWindow::MainWindow;

        [[nodiscard]] GyanisScribe::Base::Expected<void> writePaletteFile(const QString &path, const QByteArray &bytes) override
        {
            ++attempts;
            if (fail)
            {
                return std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::FileWriteFailed, std::string{"测试注入：磁盘写满"}});
            }
            // 成功出口仍走生产那份真实写盘：只记下字节会让「文件确实写出来了」这一条无从验起
            auto result = MainWindow::writePaletteFile(path, bytes);
            if (result)
            {
                written = bytes;
            }
            return result;
        }

        bool       fail     = true;
        int        attempts = 0;
        QByteArray written;
    };

    /// 造一张小 PNG：历史清单会丢掉成品不在的记录，路径上得先有真文件
    bool writeShot(const std::filesystem::path &path)
    {
        QImage image{QSize{64, 64}, QImage::Format_ARGB32};
        image.fill(QColor{40, 120, 200});
        return image.save(QString::fromStdWString(path.wstring()));
    }

    /// 用例名给的独立 INI：ctest 逐用例起进程，但同一台机器上并行跑时共写一份配置会互相盖掉
    class MainWindowFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            application = std::make_unique<QApplication>(kArgumentCount, kArguments);
            // 「更多」菜单是 Gui::Menu：原生菜单面板不装这一档代理就会盖住自绘高亮
            GyanisScribe::Gui::SquircleStyle::install();
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }

        void SetUp() override
        {
            const auto *info = ::testing::UnitTest::GetInstance()->current_test_info();
            m_directory      = std::filesystem::temp_directory_path() / std::format("GyanisScribeMainWindow.{}_{}", info->test_suite_name(), info->name());
            std::filesystem::remove_all(m_directory);
            std::filesystem::create_directories(m_directory);

            m_icons        = std::make_unique<IconProvider>();
            m_historyStore = std::make_unique<HistoryStore>(m_directory / "history.json");
            m_memoryIndex  = std::make_unique<GyanisScribe::Core::MemoryIndex>(m_directory / "memory.sqlite");
            ASSERT_TRUE(m_memoryIndex->open().has_value()) << "记忆索引没在临时目录里打开：这一组用例不许碰真实应用数据目录";
            m_store = makeStore();
            m_theme = std::make_unique<ThemeManager>(*m_store);
            // 生产里 AppController 先落主题再建窗口，QPalette 与 activePalette 同源于 ThemePalette；
            // 这一份装置也照这个次序起，否则自绘面按 Light 铺底、标签却还拿系统原生档的文字色
            m_theme->applyFromSettings();
        }

        void TearDown() override
        {
            // 窗口先于存储与网络替身析构：它只借引用，反过来会让连接落在已析构的对象上
            m_window.reset();
            m_updateNetwork.reset();
            m_theme.reset();
            m_store.reset();
            m_historyStore.reset();
            m_icons.reset();
            // 索引排最后：窗口与记忆页只借它的引用，反过来会让连接落在已析构的库上
            m_memoryIndex.reset();
            std::filesystem::remove_all(m_directory);
        }

        [[nodiscard]] std::unique_ptr<SettingsStore> makeStore() const
        {
            return std::make_unique<SettingsStore>(m_directory / "settings.ini");
        }

        /// 建窗口：WA_DontShowOnScreen 让 open() 里的 show() 不再真的弹一块窗口到桌面上
        /// globalHotkeys 默认给真值：这一份装置要测的是「能改」那一格，不能改的那一格由用例自己关掉它
        /// uiElements 默认关：动作条的元素拾取按钮只在能力位为真的平台上出现
        /// sceneCleanup 默认关：清场入口只在真有桌面操作后端的平台上出现
        /// captureExclusion 默认关：实时取景那一格只在能把遮罩排除在捕获之外的平台上可点，要用例自己打开它
        /// 能力表同时留在 m_capabilities 里：动作条的用例要按同一份表算出应当落点的条目
        void makeWindow(const bool globalHotkeys = true, const bool uiElements = false, const bool sceneCleanup = false, const bool captureExclusion = false)
        {
            m_integration                   = GyanisScribe::Platform::createPlatformIntegration();
            m_capabilities                  = GyanisScribe::Platform::PlatformCapabilities{};
            m_capabilities.globalHotkeys    = globalHotkeys;
            m_capabilities.uiElements       = uiElements;
            m_capabilities.sceneCleanup     = sceneCleanup;
            m_capabilities.captureExclusion = captureExclusion;
            m_window                        = std::make_unique<MainWindow>(*m_store, *m_theme, *m_icons, *m_historyStore, *m_memoryIndex, m_capabilities, *m_integration, nullptr, m_updateNetwork.get());
            m_window->setAttribute(Qt::WA_DontShowOnScreen);
        }

        /// 关掉窗口并把配置落盘，随后用例换一个 store 实例去读——「读到的是盘上那份」才算写通
        void closeWindowAndFlush()
        {
            m_window.reset();
            m_theme.reset();
            ASSERT_TRUE(m_store->sync().has_value());
            m_store.reset();
        }

        [[nodiscard]] GyanisScribe::Gui::SettingsBrowser *browser() const
        {
            return m_window->findChild<GyanisScribe::Gui::SettingsBrowser *>();
        }

        [[nodiscard]] GyanisScribe::Gui::SettingsNavigation *nav() const
        {
            const auto *settings = browser();
            return settings != nullptr ? settings->navigation() : nullptr;
        }

        [[nodiscard]] QStackedWidget *stack() const
        {
            return m_window->findChild<QStackedWidget *>(QStringLiteral("settingsContentStack"));
        }

        [[nodiscard]] QWidget *currentPage() const
        {
            return browser() != nullptr ? browser()->currentPage() : nullptr;
        }

        [[nodiscard]] QWidget *clickNav(MainWindowPage page)
        {
            const auto identity = QVariant::fromValue(static_cast<int>(page));
            auto *navigation = nav();
            if (navigation == nullptr)
            {
                return nullptr;
            }
            for (int row = 0; row < navigation->count(); ++row)
            {
                if (navigation->item(row)->data(Qt::UserRole) == identity)
                {
                    QTest::mouseClick(navigation->viewport(), Qt::LeftButton, Qt::NoModifier, navigation->visualItemRect(navigation->item(row)).center());
                    settleEvents();
                    return currentPage();
                }
            }
            return nullptr;
        }

        void settleEvents() const
        {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            QCoreApplication::processEvents();
        }

        /// 当前那一页里指定无障碍名的控件；找不到就是空指针，调用方据此报「这一页没有它」
        [[nodiscard]] QWidget *controlInCurrentPage(const std::string_view name) const
        {
            auto *page = currentPage();
            for (auto *child: page->findChildren<QWidget *>())
            {
                if (child->accessibleName() == toQString(name))
                {
                    return child;
                }
            }
            return nullptr;
        }

        /// 当前那一页的说明行文字；设置页没有它就不算「能自己上手」
        [[nodiscard]] QString introInCurrentPage() const
        {
            auto *page = stack()->currentWidget();
            for (auto *label: page->findChildren<QLabel *>())
            {
                if (label->objectName() == QStringLiteral("pageHint") && label->accessibleName() == label->text())
                {
                    return label->text();
                }
            }
            return {};
        }

        std::filesystem::path                            m_directory;
        std::unique_ptr<IconProvider>                    m_icons;
        std::unique_ptr<HistoryStore>                    m_historyStore;
        std::unique_ptr<GyanisScribe::Core::MemoryIndex> m_memoryIndex; ///< 记忆库页的索引，落在本用例的临时目录里
        std::unique_ptr<SettingsStore>                   m_store;
        std::unique_ptr<ThemeManager>                    m_theme;
        std::unique_ptr<MainWindow>                      m_window;
        std::unique_ptr<QNetworkAccessManager>           m_updateNetwork; ///< 用例指定的离线更新入口；默认不设置，窗口按生产路径自建
        /// 建窗口时那份能力表，动作条的用例按它算出预期条目
        GyanisScribe::Platform::PlatformCapabilities                  m_capabilities;
        std::unique_ptr<GyanisScribe::Platform::IPlatformIntegration> m_integration; ///< 平台动作（开机启动那一格要真对象）
    };

    /**
     * @brief 钉住「导航行、页容器、页内容」三者同序且每页都不是空的
     * @details 只数行数的话，把某一页的搭法接错分支照样全绿——导航与堆叠页都还是十行。
     *          所以每一页都要跳到它然后按无障碍名点一个真控件：错位、漏搭、页面空白三种坏法各自会红。
     */
    TEST_F(MainWindowFixture, NavRowsPagesAndContentsStayInOneOrder)
    {
        makeWindow();
        auto *navigation = nav();
        ASSERT_NE(navigation, nullptr);
        auto *pages = stack();
        ASSERT_NE(pages, nullptr);
        const auto table = pageChoices();
        ASSERT_EQ(table.size(), 11U);
        ASSERT_EQ(navigation->visiblePageIds().size(), static_cast<int>(table.size()));
        // 页面按需搭：窗口建好时只有占位空态和第一页（常规）进了堆叠，其余十页要打开或搜索时才建
        EXPECT_EQ(pages->count(), 2);
        EXPECT_EQ(m_window->findChildren<GyanisScribe::Gui::SettingsPage *>().size(), 1);
        std::set<int> identities;
        std::set<std::string_view> sections;
        std::set<QByteArray> iconBits;
        for (std::size_t index = 0; index < table.size(); ++index)
        {
            const auto &one = table[index];
            EXPECT_TRUE(identities.insert(static_cast<int>(one.page)).second);
            sections.insert(one.section);
            const auto identity = QVariant::fromValue(static_cast<int>(one.page));
            EXPECT_EQ(navigation->visiblePageIds().at(static_cast<qsizetype>(index)), identity);
            EXPECT_EQ(GyanisScribe::Main::indexOfMainWindowPage(one.page), static_cast<int>(index));
            QListWidgetItem *item = nullptr;
            for (int row = 0; row < navigation->count(); ++row)
            {
                if (navigation->item(row)->data(Qt::UserRole) == identity)
                {
                    item = navigation->item(row);
                    break;
                }
            }
            ASSERT_NE(item, nullptr);
            EXPECT_EQ(item->text(), toQString(one.label));
            EXPECT_EQ(item->data(Qt::UserRole + 1).toBool(), false);
            EXPECT_FALSE(item->icon().isNull());
            const auto image = item->icon().pixmap(QSize{20, 20}).toImage().convertToFormat(QImage::Format_ARGB32);
            iconBits.insert(QByteArray{reinterpret_cast<const char *>(image.constBits()), image.sizeInBytes()});
        }
        EXPECT_EQ(identities.size(), 11U);
        EXPECT_EQ(sections.size(), static_cast<std::size_t>(4));
        EXPECT_TRUE(sections.contains(std::string_view{"常规"}));
        EXPECT_TRUE(sections.contains(std::string_view{"采集与识别"}));
        EXPECT_TRUE(sections.contains(std::string_view{"数据"}));
        EXPECT_TRUE(sections.contains(std::string_view{"关于"}));
        EXPECT_EQ(iconBits.size(), 11U) << "每个目录页面应有自己的图标";
        int headers = 0;
        int visibleHeaders = 0;
        const QListWidgetItem *aboutHeader = nullptr;
        for (int row = 0; row < navigation->count(); ++row)
        {
            const auto *item = navigation->item(row);
            if (item->data(Qt::UserRole + 1).toBool())
            {
                ++headers;
                if (!item->isHidden())
                {
                    ++visibleHeaders;
                    EXPECT_NE(item->text(), QStringLiteral("关于"));
                }
                if (item->text() == toQString(std::string_view{"关于"}))
                {
                    aboutHeader = item;
                }
                EXPECT_FALSE(item->flags().testFlag(Qt::ItemIsSelectable));
                EXPECT_FALSE(item->flags().testFlag(Qt::ItemIsEnabled));
            }
        }
        EXPECT_EQ(headers, 4);
        EXPECT_EQ(visibleHeaders, 3);
        ASSERT_NE(aboutHeader, nullptr);
        EXPECT_TRUE(aboutHeader->isHidden());
        QSignalSpy changed{browser(), &GyanisScribe::Gui::SettingsBrowser::currentPageChanged};
        for (std::size_t index = 0; index < table.size(); ++index)
        {
            const auto &one = table[index];
            m_window->open(one.page);
            auto *visible = currentPage();
            ASSERT_NE(visible, nullptr);
            EXPECT_TRUE(visible->isVisible());
            EXPECT_EQ(browser()->currentPageId(), QVariant::fromValue(static_cast<int>(one.page)));
            EXPECT_EQ(nav()->currentPageId(), browser()->currentPageId());
            EXPECT_EQ(nav()->visiblePageIds().contains(nav()->currentPageId()), true);
            EXPECT_EQ(changed.count(), static_cast<int>(index));
            const auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
            ASSERT_NE(page, nullptr);
            EXPECT_TRUE(page->titleLabel()->text() == toQString(one.label));
            if (one.page != MainWindowPage::About && one.page != MainWindowPage::History && one.page != MainWindowPage::Memory)
            {
                EXPECT_FALSE(page->introLabel()->text().isEmpty());
            }
            EXPECT_EQ(pages->count(), static_cast<int>(index) + 2) << "首次打开第 " << index << " 页才建它";
            EXPECT_EQ(m_window->findChildren<GyanisScribe::Gui::SettingsPage *>().size(), static_cast<int>(index) + 1);
        }
        EXPECT_EQ(changed.count(), 10);
        EXPECT_EQ(pages->count(), static_cast<int>(table.size()) + 1);
    }


    TEST_F(MainWindowFixture, MemoryPageFollowsHistoryAndShowsTheEnableEntryWhenOff)
    {
        makeWindow();
        const auto table = pageChoices();
        ASSERT_EQ(table.size(), 11u) << "记忆库要作为第 11 页出现在导航表里";

        const auto memoryAt  = GyanisScribe::Main::indexOfMainWindowPage(MainWindowPage::Memory);
        const auto historyAt = GyanisScribe::Main::indexOfMainWindowPage(MainWindowPage::History);
        ASSERT_GE(memoryAt, 0) << "导航表里没有记忆库";
        ASSERT_GE(historyAt, 0) << "导航表里没有历史";
        EXPECT_EQ(memoryAt, historyAt + 1) << "记忆库没有紧跟历史";
        EXPECT_EQ(toQString(table[static_cast<std::size_t>(memoryAt)].label), QStringLiteral("记忆库"));
        EXPECT_EQ(toQString(table[static_cast<std::size_t>(memoryAt)].icon), QStringLiteral("Memory")) << "记忆库改用自己那张卡片+放大镜图标";
        EXPECT_NE(toQString(table[static_cast<std::size_t>(memoryAt)].icon), toQString(table[static_cast<std::size_t>(historyAt)].icon)) << "记忆库与历史不能共用同一枚图标";

        ASSERT_NE(nav(), nullptr);
        ASSERT_NE(stack(), nullptr);
        EXPECT_EQ(nav()->visiblePageIds().size(), 11);
        EXPECT_EQ(nav()->visiblePageIds().at(memoryAt), QVariant::fromValue(static_cast<int>(MainWindowPage::Memory)));

        m_window->open(MainWindowPage::Memory);
        auto *memoryPage = currentPage();
        ASSERT_NE(memoryPage, nullptr);
        EXPECT_EQ(stack()->currentWidget(), memoryPage);
        EXPECT_TRUE(memoryPage->isVisible()) << "打开记忆库页后它没有显示";
        EXPECT_NE(memoryPage->findChild<GyanisScribe::Gui::MemoryView *>(), nullptr) << "记忆库页里没有记忆视图";

        m_window->setMemoryEnabled(false);
        auto *enable = m_window->findChild<QPushButton *>(QStringLiteral("memoryEnable"));
        ASSERT_NE(enable, nullptr) << "记忆视图里没有开启按钮";
        EXPECT_TRUE(enable->isVisible()) << "关闭功能后启用入口应当露出来";
        m_window->setMemoryEnabled(true);
        EXPECT_FALSE(enable->isVisible()) << "开启后横幅上的启用按钮应当收起";
    }

    /**
     * @brief 钉住最小窗口宽下记忆库的两排动作都不出界
     * @details 760 宽时导入与「从记忆库移除」会被右缘裁掉；设置窗的最小宽就是按这一页的两排动作抬到 840 的。
     */
    TEST_F(MainWindowFixture, MemoryActionsFitAtTheMinimumWindowWidth)
    {
        makeWindow();
        m_window->setTrayMenuAvailable(true);
        m_window->setMemoryEnabled(true);
        m_window->open(MainWindowPage::Memory);
        m_window->resize(m_window->minimumWidth(), m_window->minimumHeight());
        QCoreApplication::processEvents();

        auto *memory = m_window->findChild<GyanisScribe::Gui::MemoryView *>();
        ASSERT_NE(memory, nullptr) << "记忆库页里没有记忆视图";
        for (const auto *name: {"memoryImport", "memoryPin", "memoryOpenFile", "memoryOpenFolder", "memoryRetry", "memoryRemove", "memoryExclude", "memoryClear"})
        {
            auto *button = memory->findChild<QPushButton *>(QString::fromLatin1(name));
            ASSERT_NE(button, nullptr) << name;
            ASSERT_TRUE(button->isVisible()) << name << " 在最小宽下没有露出来";
            const int right = button->mapTo(memory, QPoint{button->width(), 0}).x();
            EXPECT_LE(right, memory->width()) << name << " 的右缘 " << right << " 超出记忆库视图 " << memory->width();
        }
    }

    /**
     * @brief 钉住「进到记忆库页」的信号把导航行与 open() 两条路都算进来，且一次进入只报一次
     * @details 控制器靠这一条做清理与重读；只在 open() 里报的话，用户点导航行那一趟就没有人清理，
     *          已删的文件会一直挂在列表上。反过来两条路各报一次，就会清理两遍、提示两遍。
     */
    TEST_F(MainWindowFixture, MemoryPageShownFiresOncePerEntry)
    {
        makeWindow();
        const auto memoryAt = GyanisScribe::Main::indexOfMainWindowPage(MainWindowPage::Memory);
        ASSERT_GE(memoryAt, 0) << "导航表里没有记忆库";
        auto *navRows = nav();
        ASSERT_NE(navRows, nullptr);

        int shown = 0;
        QObject::connect(m_window.get(), &MainWindow::memoryPageShown, m_window.get(), [&shown] { ++shown; });

        m_window->open(MainWindowPage::Memory);
        EXPECT_EQ(shown, 1) << "open(Memory) 没有报出进入记忆库页";

        m_window->open(MainWindowPage::History);
        EXPECT_EQ(shown, 1) << "离开记忆库页也报了进入";

        m_window->open(MainWindowPage::Memory);
        EXPECT_EQ(shown, 2) << "从别的页再打开记忆库没有报出";
        EXPECT_EQ(navRows->currentPageId(), QVariant::fromValue(static_cast<int>(MainWindowPage::Memory)));

        EXPECT_NE(clickNav(MainWindowPage::History), nullptr);
        EXPECT_EQ(shown, 2) << "导航行切到别的页也报了进入";
        EXPECT_NE(clickNav(MainWindowPage::Memory), nullptr);
        EXPECT_EQ(shown, 3) << "导航行切到记忆库没有报出";
        EXPECT_EQ(browser()->currentPageId(), QVariant::fromValue(static_cast<int>(MainWindowPage::Memory)));
        EXPECT_NE(currentPage()->findChild<GyanisScribe::Gui::MemoryView *>(), nullptr);

        m_window->open(MainWindowPage::Memory);
        EXPECT_EQ(shown, 4) << "已经停在记忆库页时再打开没有报出";
    }

    /**
     * @brief 钉住通用页的「截图记忆」勾选与功能状态双向同步，并且不动 QWidget::setEnabled
     * @details 勾选是给用户看的开关，不是禁用整页：用 setEnabled 改名前的名字会把这一页整片灰掉。
     *          设置器回写勾选时不许再发 memoryEnabledToggled，否则控制器会收到一个自己造成的回声。
     */
    TEST_F(MainWindowFixture, MemoryToggleFollowsTheFeatureStateWithoutEcho)
    {
        makeWindow();
        m_window->open(MainWindowPage::General);
        auto *toggle = qobject_cast<QCheckBox *>(controlInCurrentPage("截图记忆"));
        ASSERT_NE(toggle, nullptr) << "通用页没有「截图记忆」勾选";
        EXPECT_FALSE(toggle->isChecked()) << "默认档是关";
        EXPECT_TRUE(toggle->isEnabled()) << "功能开关不该把整页禁用";

        int  toggles   = 0;
        bool lastValue = true;
        QObject::connect(m_window.get(), &MainWindow::memoryEnabledToggled, m_window.get(),
                         [&toggles, &lastValue](const bool enabled)
                         {
                             ++toggles;
                             lastValue = enabled;
                         });
        m_window->setMemoryEnabled(true);
        EXPECT_TRUE(toggle->isChecked()) << "设置器没把勾选摆到位";
        EXPECT_EQ(toggles, 0) << "设置器回写勾选时不该再发用户改动";

        toggle->setChecked(false);
        ASSERT_EQ(toggles, 1) << "用户取消勾选时没有发 memoryEnabledToggled";
        EXPECT_FALSE(lastValue);
    }

    /**
     * @brief 钉住主窗里每一个可操作控件都有无障碍名
     * @details 抽样只能证明抽到的那几个有名字；这里把整栋控件树逐页扫一遍：按钮、输入、下拉、
     *          数字框、滑块与列表视图一律要有 accessibleName。读屏用户拿到的「按钮 3」就是这里漏的。
     */
    TEST_F(MainWindowFixture, EveryInteractiveControlInTheMainWindowHasAnAccessibleName)
    {
        makeWindow();
        // 设置页按需搭：先把十一页都打开一遍，否则只扫到第一页，漏名的控件会躲在没搭的页里
        for (const auto &choice: pageChoices())
        {
            m_window->open(choice.page);
        }
        QStringList missing;
        const auto  check = [&missing](QWidget *root)
        {
            for (auto *widget: root->findChildren<QWidget *>())
            {
                const QLatin1StringView className{widget->metaObject()->className()};
                // Qt 自绘件的内部子件（滚动条、下拉弹出表、清除按钮、数字框内编辑）不是用户可操作项；
                // 滚动条按类型认，自绘的 Gui::ScrollBar 子类同样不算
                if (qobject_cast<QScrollBar *>(widget) != nullptr || className == "QComboBoxListView" || className == "QLineEditIconButton" ||
                    widget->objectName() == QStringLiteral("qt_spinbox_lineedit"))
                {
                    continue;
                }
                const bool interactive = qobject_cast<QAbstractButton *>(widget) != nullptr || qobject_cast<QLineEdit *>(widget) != nullptr ||
                                         qobject_cast<QComboBox *>(widget) != nullptr || qobject_cast<QAbstractSpinBox *>(widget) != nullptr ||
                                         qobject_cast<QAbstractSlider *>(widget) != nullptr || qobject_cast<QAbstractItemView *>(widget) != nullptr;
                if (interactive && widget->accessibleName().isEmpty())
                {
                    const auto *button = qobject_cast<QAbstractButton *>(widget);
                    missing << QStringLiteral("%1<%2> text=%3 parent=%4")
                                       .arg(QString::fromLatin1(widget->metaObject()->className()), widget->objectName(), button != nullptr ? button->text() : QString{},
                                            widget->parent() != nullptr ? QString::fromLatin1(widget->parent()->metaObject()->className()) : QString{});
                }
            }
        };
        check(m_window.get());
        EXPECT_TRUE(missing.isEmpty()) << "这些控件没有无障碍名：" << missing.join(QStringLiteral("、")).toStdString();
    }

    /**
     * @brief 钉住 Tab 能把每一页的可见控件走一遍，不落隐藏件、不卡在同一处
     * @details 实机 UIA 走查受前台锁时，焦点链本身可以在进程内逐键走：每按一次 Tab 取一次
     *          focusWidget，三件事必须成立——焦点真的换、落点可见、落点有可读名字；
     *          每页还要能走出四个以上落点再绕回起点（少于四个就是卡在某一处）。
     */
    TEST_F(MainWindowFixture, TabWalkVisitsVisibleNamedControlsWithoutTraps)
    {
        makeWindow();
        const auto describe = [](const QWidget *widget)
        {
            const auto *button = qobject_cast<const QAbstractButton *>(widget);
            return QStringLiteral("%1<%2>").arg(QString::fromLatin1(widget->metaObject()->className()), button != nullptr ? button->text() : widget->accessibleName());
        };

        for (const auto &choice: pageChoices())
        {
            m_window->open(choice.page);
            QCoreApplication::processEvents();
            // 从导航栏起走：不赌 show() 把焦点给了谁，起点自己摆
            nav()->setFocus(Qt::TabFocusReason);
            QCoreApplication::processEvents();
            QWidget *start = m_window->focusWidget();
            ASSERT_NE(start, nullptr) << choice.label;

            int stops = 0;
            for (; stops < 200; ++stops)
            {
                auto *focused = m_window->focusWidget();
                ASSERT_NE(focused, nullptr) << "第 " << stops << " 步焦点丢了：" << choice.label;
                EXPECT_TRUE(focused->isVisible()) << "Tab 落到了看不见的控件：" << describe(focused).toStdString();
                const auto *button = qobject_cast<QAbstractButton *>(focused);
                EXPECT_FALSE(focused->accessibleName().isEmpty() && (button == nullptr || button->text().isEmpty())) << "Tab 落点没有可读名字：" << describe(focused).toStdString();

                QKeyEvent tab{QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier};
                QApplication::sendEvent(focused, &tab);
                QCoreApplication::processEvents();
                if (m_window->focusWidget() == focused)
                {
                    ADD_FAILURE() << "Tab 卡在同一处：" << describe(focused).toStdString();
                    break;
                }
                if (m_window->focusWidget() == start)
                {
                    break;
                }
            }
            EXPECT_GT(stops, 3) << "这一页的 Tab 链太短或卡住了：" << choice.label;
        }
    }

    /**
     * @brief 钉住主窗几何跨会话记忆
     * @details 此前全仓没有 save/restoreGeometry：每次启动都回默认的 680×560 与系统摆的位置。
     *          判据走两趟真存盘：第一趟挪窗、关窗（析构即落盘），换一个 store 实例读回键；
     *          第二趟拿同一份盘建新窗，尺寸必须原样回来，位置回到同一处（给边框让一点余量）。
     */
    TEST_F(MainWindowFixture, WindowGeometrySurvivesARestart)
    {
        makeWindow();
        // 真走一次 show 再摆位置：saveGeometry 存的是带边框的几何，窗口没建过时两者同值，
        // 还原那一步按边框去估就会差出几像素——生产里用户看到的是已经显示过的窗口
        m_window->open(MainWindowPage::General);
        QCoreApplication::processEvents();
        // 宽度不硬写：窗口有布局最小宽，入参可能被撑大；高度这一档默认 560，600 一定落得下
        m_window->resize(900, 600);
        m_window->move(60, 60);
        QCoreApplication::processEvents();
        const QSize targetSize = m_window->size();
        ASSERT_EQ(targetSize.height(), 600) << "用例自己没摆出目标尺寸";
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_FALSE(reopened->stringValue(GyanisScribe::Core::kMainWindowGeometry, QString{}).isEmpty()) << "关窗时没把几何写进配置";

        m_store = makeStore();
        m_theme = std::make_unique<ThemeManager>(*m_store);
        makeWindow();
        m_window->open(MainWindowPage::General);
        QCoreApplication::processEvents();
        EXPECT_EQ(m_window->size(), targetSize) << "第二趟没落回上次的尺寸";
        // 还原发生在显示之前：Qt 按样式估的边框去落位，真边框到显示时才把窗口挪十几像素。
        // 未还原的默认位置是 (0,0)，容差 32 比到默认位置的距离小，突变跑不掉
        const auto restored = m_window->frameGeometry().topLeft();
        EXPECT_LE(std::abs(restored.x() - 60), 32) << "第二趟没落回上次的位置：" << restored.x();
        EXPECT_LE(std::abs(restored.y() - 60), 32) << "第二趟没落回上次的位置：" << restored.y();
    }

    /**
     * @brief 钉住存坏的几何不会把窗口开成怪形状
     * @details 手改配置文件与版本回退都会留下解不出几何的文本；这一格只要求回到构造时的默认尺寸，
     *          并且 restoreGeometry 自己得把这一份拒掉（不是把窗口挪到 (0,0) 或 0×0）。
     */
    TEST_F(MainWindowFixture, CorruptStoredGeometryFallsBackToTheDefaultSize)
    {
        ASSERT_TRUE(static_cast<bool>(m_store->setValue(GyanisScribe::Core::kMainWindowGeometry, QStringLiteral("AAAA"))));
        makeWindow();
        // 宽度下限由最宽一页的内容顶出来，所以这里比的是构造时算出的那一档，
        // 硬写 840 会在内容变宽时先红——判据要的是「回落」这个行为，不是某个数字
        const QSize fallback{std::max(GyanisScribe::Gui::kSettingsWindowDefaultWidth, m_window->minimumWidth()),
                             GyanisScribe::Gui::kSettingsWindowDefaultHeight};
        EXPECT_EQ(m_window->size(), fallback) << "坏几何没回落默认尺寸";
    }

    /**
     * @brief 设置页的名称靠左、字段靠右，文字与字段不相互遮挡
     * @details 短字段以页内公共右列为右缘，但各自按内容收宽；折行后的字段占整行。
     *          这里逐行量实际布局，行内边距统一 16，带说明的行仍满足最小高度。
     */
    TEST_F(MainWindowFixture, SettingsLabelsAlignLeftAndFieldsFollowTheLongestLabel)
    {
        makeWindow();
        m_window->open(MainWindowPage::General);
        settleEvents();
        auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
        ASSERT_NE(page, nullptr);
        constexpr int kRowInset = 16;
        int fieldCount = 0;
        for (auto *section: page->sections())
        {
            for (auto *row: section->rows(true))
            {
                ASSERT_NE(row, nullptr);
                auto *title = row->titleLabel();
                auto *field = row->field();
                ASSERT_NE(title, nullptr);
                ASSERT_NE(field, nullptr);
                const QRect titleRect{title->mapTo(row, QPoint{0, 0}), title->size()};
                EXPECT_EQ(titleRect.x(), kRowInset) << title->text().toStdString();
                EXPECT_TRUE(title->alignment().testFlag(Qt::AlignLeft)) << title->text().toStdString();
                const QRect fieldRect{field->mapTo(row, QPoint{0, 0}), field->size()};
                EXPECT_GT(fieldRect.width(), 0) << title->text().toStdString();
                EXPECT_EQ(fieldRect.x() + fieldRect.width(), row->width() - kRowInset) << title->text().toStdString();
                EXPECT_FALSE(fieldRect.intersects(titleRect)) << title->text().toStdString();
                if (!row->descriptionLabel()->isHidden())
                {
                    auto *description = row->descriptionLabel();
                    const QRect textRect{description->mapTo(row, QPoint{0, 0}), description->size()};
                    EXPECT_EQ(textRect.x(), kRowInset);
                    EXPECT_FALSE(fieldRect.intersects(textRect)) << description->text().toStdString();
                }
                const int floor = row->descriptionLabel()->isHidden() ? 48 : 64;
                EXPECT_GE(row->height(), floor) << title->text().toStdString();
                ++fieldCount;
            }
        }
        EXPECT_GT(fieldCount, 5) << "通用页的设置行没有构造出来";
    }

    /**
     * @brief 每页的名称列从同一内缩起排，短字段的右缘由该页公共右列决定
     * @details 不再要求跨页共用标签宽或字段左缘：各页正文可滚动、右列按本页最长短字段取值。
     *          字段始终不越过行的右内缩，折为整行的字段也不越界。
     */
    TEST_F(MainWindowFixture, SettingsFieldsShareOneLabelColumnAcrossPages)
    {
        makeWindow();
        const auto pages = {MainWindowPage::General, MainWindowPage::Capture, MainWindowPage::Annotation, MainWindowPage::Pin,
                            MainWindowPage::Record,  MainWindowPage::Ocr,     MainWindowPage::Theme};
        int fieldCount = 0;
        for (const auto pageId: pages)
        {
            m_window->open(pageId);
            settleEvents();
            auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
            ASSERT_NE(page, nullptr) << static_cast<int>(pageId);
            int pageRows = 0;
            for (auto *section: page->sections())
            {
                for (auto *row: section->rows(true))
                {
                    ASSERT_NE(row, nullptr);
                    auto *field = row->field();
                    ASSERT_NE(field, nullptr);
                    EXPECT_EQ(row->titleLabel()->mapTo(row, QPoint{0, 0}).x(), 16) << static_cast<int>(pageId);
                    const QRect fieldRect{field->mapTo(row, QPoint{0, 0}), field->size()};
                    EXPECT_GT(fieldRect.width(), 0) << static_cast<int>(pageId);
                    EXPECT_EQ(fieldRect.x() + fieldRect.width(), row->width() - 16)
                            << static_cast<int>(pageId) << " " << row->titleLabel()->text().toStdString();
                    EXPECT_GE(row->width(), 300) << static_cast<int>(pageId);
                    ++pageRows;
                    ++fieldCount;
                }
            }
            EXPECT_GT(pageRows, 0) << static_cast<int>(pageId) << " 这一页没有设置行";
        }
        EXPECT_GT(fieldCount, 20) << "标准设置行的覆盖太少";
    }

    /**
     * @brief 数字框与下拉按内容收宽并落在各自区间内，路径等长文本字段仍占满行内宽
     * @details 右列统一的是右缘与起点，不再把同页短字段强行拉成同一宽度；路径行不随之收窄。
     */
    TEST_F(MainWindowFixture, SettingsNumericAndComboFieldsSizeToTheirContent)
    {
        makeWindow();
        m_window->open(MainWindowPage::General);
        settleEvents();
        auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
        ASSERT_NE(page, nullptr);
        int spinCount = 0;
        int comboCount = 0;
        for (auto *section: page->sections())
        {
            for (auto *row: section->rows(true))
            {
                auto *field = row->field();
                ASSERT_NE(field, nullptr);
                if (auto *spin = qobject_cast<QAbstractSpinBox *>(field))
                {
                    EXPECT_LE(spin->width(), GyanisScribe::Gui::kNumericFieldMaximumWidth);
                    EXPECT_GE(spin->width(), GyanisScribe::Gui::kNumericFieldMinimumWidth);
                    ++spinCount;
                }
                if (auto *combo = qobject_cast<QComboBox *>(field))
                {
                    EXPECT_LE(combo->width(), GyanisScribe::Gui::kComboFieldMaximumWidth);
                    EXPECT_GE(combo->width(), GyanisScribe::Gui::kComboFieldMinimumWidth);
                    ++comboCount;
                }
            }
        }
        EXPECT_GT(spinCount, 0) << "通用页没有数字框，前提没构造出来";
        EXPECT_GT(comboCount, 0) << "通用页没有下拉框，前提没构造出来";

        m_window->open(MainWindowPage::Capture);
        settleEvents();
        auto *capture = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
        ASSERT_NE(capture, nullptr);
        for (auto *section: capture->sections())
        {
            for (auto *row: section->rows(true))
            {
                auto *edit = row->field()->findChild<QLineEdit *>();
                if (edit == nullptr || row->titleLabel()->text() != toQString("截图与标注输出目录"))
                {
                    continue;
                }
                // 路径行包含输入框与浏览按钮；外层字段占满整行内宽，输入框跟随它伸展。
                EXPECT_EQ(row->field()->width(), row->width() - 32);
                EXPECT_GE(edit->width(), GyanisScribe::Gui::kFieldMaximumWidth - 40) << "路径行被一起收窄了";
                return;
            }
        }
        FAIL() << "找不到截图输出目录行";
    }

    /**
     * @brief 行内按钮至少有可用最小宽、留在所属行内，并与相邻字段保持间隔
     * @details 不再固定全窗所有按钮的宽度；行内按钮可随文案取宽，但不能贴出右内缩或压住文字列。
     */
    TEST_F(MainWindowFixture, SettingsRowsAndInlineButtonsShareOneWidth)
    {
        makeWindow();
        const auto pages = {MainWindowPage::General, MainWindowPage::Capture, MainWindowPage::Annotation, MainWindowPage::Pin,
                            MainWindowPage::Record,  MainWindowPage::Ocr,     MainWindowPage::Theme};
        int rowCount = 0;
        int buttonCount = 0;
        for (const auto pageId: pages)
        {
            m_window->open(pageId);
            settleEvents();
            auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
            ASSERT_NE(page, nullptr) << static_cast<int>(pageId);
            for (auto *section: page->sections())
            {
                for (auto *row: section->rows(true))
                {
                    auto *field = row->field();
                    ASSERT_NE(field, nullptr);
                    const auto buttons = field->findChildren<QPushButton *>(QString(), Qt::FindDirectChildrenOnly);
                    if (buttons.isEmpty())
                    {
                        continue;
                    }
                    const QRect fieldRect{field->mapTo(row, QPoint{0, 0}), field->size()};
                    EXPECT_LE(fieldRect.x() + fieldRect.width(), row->width() - 16) << static_cast<int>(pageId);
                    for (auto *button: buttons)
                    {
                        const QRect buttonRect{button->mapTo(row, QPoint{0, 0}), button->size()};
                        EXPECT_GE(button->width(), GyanisScribe::Gui::kFieldButtonWidth)
                                << button->text().toStdString();
                        EXPECT_GE(buttonRect.x(), fieldRect.x()) << button->text().toStdString();
                        EXPECT_LE(buttonRect.x() + buttonRect.width(), fieldRect.x() + fieldRect.width())
                                << button->text().toStdString();
                        EXPECT_FALSE(buttonRect.intersects(QRect{row->titleLabel()->mapTo(row, QPoint{0, 0}), row->titleLabel()->size()}))
                                << button->text().toStdString();
                        ++buttonCount;
                    }
                    ++rowCount;
                }
            }
        }
        EXPECT_GE(rowCount, 5) << "带按钮的设置行没找到，前提构造不全";
        EXPECT_GT(buttonCount, rowCount) << "行内按钮数量不足";
    }

    /**
     * @brief 钉住会折行的说明拿到它折完需要的高度
     * @details 正文列宽度改变时，说明按实际宽度折行，标签高度必须容纳全部行。
     */
    TEST_F(MainWindowFixture, SettingsWordWrappedHintsGetTheirFullHeight)
    {
        makeWindow();
        const auto pages = {MainWindowPage::General, MainWindowPage::Capture, MainWindowPage::Annotation, MainWindowPage::Pin,
                            MainWindowPage::Record,  MainWindowPage::Ocr,     MainWindowPage::Theme};
        int hintCount = 0;
        for (const auto pageId: pages)
        {
            m_window->open(pageId);
            settleEvents();
            auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
            ASSERT_NE(page, nullptr) << static_cast<int>(pageId);
            for (auto *label: page->findChildren<QLabel *>())
            {
                if (!label->wordWrap() || !label->isVisible() || label->text().isEmpty() || label->width() <= 0)
                {
                    continue;
                }
                const int needed = label->heightForWidth(label->width());
                if (needed <= 0)
                {
                    continue;
                }
                EXPECT_GE(label->height(), needed) << label->text().toStdString();
                ++hintCount;
            }
        }
        EXPECT_GT(hintCount, 0) << "没有会折行的说明，前提没构造出来";
    }

    /**
     * @brief 设置行名使用正文角色，左对齐并允许折行，不在窄列里被挤成碎片
     * @details 与页头层级分开：行名 10pt 常规、组标题 10pt 半粗；可用宽不足时整行折到下方，
     *          文本区默认至少保留 12em。说明和标题都需拿到折行后的完整高度。
     */
    TEST_F(MainWindowFixture, SettingsLabelColumnStaysUnderItsCap)
    {
        makeWindow();
        const auto pages = {MainWindowPage::General, MainWindowPage::Capture, MainWindowPage::Annotation, MainWindowPage::Pin,
                            MainWindowPage::Record,  MainWindowPage::Ocr,     MainWindowPage::Theme};
        int checkedRows = 0;
        for (const auto pageId: pages)
        {
            m_window->open(pageId);
            settleEvents();
            auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
            ASSERT_NE(page, nullptr) << static_cast<int>(pageId);
            for (auto *section: page->sections())
            {
                for (auto *row: section->rows(true))
                {
                    auto *title = row->titleLabel();
                    ASSERT_NE(title, nullptr);
                    EXPECT_EQ(title->font().pointSizeF(), static_cast<qreal>(GyanisScribe::Gui::kTextRolePointSizeBody));
                    EXPECT_EQ(static_cast<QFont::Weight>(title->font().weight()), QFont::Normal);
                    EXPECT_TRUE(title->wordWrap()) << title->text().toStdString();
                    const int em = std::max(1, QFontMetrics{title->font()}.horizontalAdvance(QStringLiteral("M")));
                    EXPECT_GE(title->width(), 12 * em) << static_cast<int>(pageId) << " " << title->text().toStdString();
                    EXPECT_GE(title->height(), title->heightForWidth(title->width())) << title->text().toStdString();
                    auto *description = row->descriptionLabel();
                    if (!description->isHidden() && !description->text().isEmpty())
                    {
                        EXPECT_GE(description->height(), description->heightForWidth(description->width()))
                                << description->text().toStdString();
                    }
                    ++checkedRows;
                }
            }
        }
        EXPECT_GT(checkedRows, 20);
    }

    /**
     * @brief 钉住页头、行名、关于页与正文列从同一内缩网格起排，正文限宽 820
     * @details 宽窗剩余空间留在右侧，不把正文列居中成两边等宽；滚动正文不横向滚动。
     */
    TEST_F(MainWindowFixture, SettingsContentColumnStartsAtTheCardsPadding)
    {
        makeWindow();
        m_window->open(MainWindowPage::General);
        settleEvents();
        auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
        ASSERT_NE(page, nullptr);
        auto *content = page->contentWidget();
        ASSERT_NE(content, nullptr);
        const int columnLeft = content->mapTo(page, QPoint{0, 0}).x();
        EXPECT_EQ(columnLeft, GyanisScribe::Gui::kSettingsBodyInsetWide);
        EXPECT_LE(content->width(), GyanisScribe::Gui::kSettingsPageMaxContentWidth);
        const int rightMargin = page->width() - columnLeft - content->width();
        EXPECT_GT(rightMargin, columnLeft) << "正文列被居中了：两侧留白 " << columnLeft << " vs " << rightMargin;
        auto *title = page->titleLabel();
        ASSERT_NE(title, nullptr);
        EXPECT_EQ(title->mapTo(page, QPoint{0, 0}).x(), columnLeft + 16) << "页标题与设置行的文字起点不同线";
        EXPECT_EQ(page->scrollArea()->horizontalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);

        auto *about = qobject_cast<GyanisScribe::Gui::SettingsPage *>(clickNav(MainWindowPage::About));
        ASSERT_NE(about, nullptr);
        EXPECT_EQ(about->contentWidget()->mapTo(about, QPoint{0, 0}).x(), columnLeft);
        EXPECT_EQ(about->titleLabel()->mapTo(about, QPoint{0, 0}).x(), columnLeft + 16);
        EXPECT_LE(about->contentWidget()->width(), GyanisScribe::Gui::kSettingsPageMaxContentWidth);
    }

    /**
     * @brief 关于页与标准页共用同一限宽列与内缩，不再套第二层页卡
     * @details 翻页时正文与标题不横跳；关于页仍有独立正文内容与品牌块，不登记为设置行。
     */
    TEST_F(MainWindowFixture, AboutPageSharesTheFormsContentGrid)
    {
        makeWindow();
        const auto anchorFor = [this](const MainWindowPage pageId)
        {
            m_window->open(pageId);
            settleEvents();
            auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
            EXPECT_NE(page, nullptr) << static_cast<int>(pageId);
            if (page == nullptr)
            {
                return -1;
            }
            EXPECT_EQ(page->findChildren<GyanisScribe::Gui::SettingsPage *>().size(), 0)
                    << "正文内不应再嵌一层设置页壳";
            EXPECT_EQ(page->findChildren<QScrollArea *>(QStringLiteral("settingsScroll")).size(), 1)
                    << static_cast<int>(pageId) << " 应恰有一个正文滚动区";
            const int grid = page->titleLabel()->mapTo(page, QPoint{0, 0}).x();
            EXPECT_EQ(page->contentWidget()->mapTo(page, QPoint{0, 0}).x() + 16, grid);
            return grid;
        };
        const int generalGrid = anchorFor(MainWindowPage::General);
        const int aboutGrid = anchorFor(MainWindowPage::About);
        EXPECT_EQ(aboutGrid, generalGrid);
    }

    /**
     * @brief 钉住检查更新的状态行把服务端文案当纯文本，只有 http/https 成为链接
     * @details 版本标签与发布页地址都来自远端；不转义时一个带尖括号的标签会把整行吃成标记，
     *          而 javascript: 之类的地址也不该被摆成可点项。
     */
    TEST(MainWindowUpdateStatus, EscapesRemoteTextAndLinksOnlyHttp)
    {
        EXPECT_EQ(updateStatusHtml(UpdateVerdict{false, QStringLiteral("已是最新（0.0.1）"), QString{}}), QStringLiteral("已是最新（0.0.1）"));

        const auto markup = updateStatusHtml(UpdateVerdict{false, QStringLiteral("<b>新版</b> & <script>"), QString{}});
        EXPECT_EQ(markup.indexOf(QStringLiteral("<b>")), -1) << "远端文案被当成标记：" << markup.toStdString();
        EXPECT_NE(markup.indexOf(QStringLiteral("&lt;b&gt;")), -1) << markup.toStdString();
        EXPECT_NE(markup.indexOf(QStringLiteral("&amp;")), -1) << "与号没转义，一行里的实体可能被拆开";

        const auto linked = updateStatusHtml(UpdateVerdict{true, QStringLiteral("有新版本 <0.0.2>"), QStringLiteral("https://example.invalid/a?b=1&c=2")});
        EXPECT_TRUE(linked.startsWith(QStringLiteral("<a href=\""))) << linked.toStdString();
        EXPECT_TRUE(linked.endsWith(QStringLiteral("</a>"))) << linked.toStdString();
        EXPECT_NE(linked.indexOf(QStringLiteral("&lt;0.0.2&gt;")), -1) << "链接正文没转义：" << linked.toStdString();
        EXPECT_NE(linked.indexOf(QStringLiteral("&amp;c=2")), -1) << "地址里的与号没转义，属性会在那里断开";

        for (const QString &bad: {QStringLiteral("javascript:alert(1)"), QStringLiteral("file:///C:/Windows/System32/calc.exe"), QStringLiteral("https://"), QString{}})
        {
            const auto verdict = updateStatusHtml(UpdateVerdict{true, QStringLiteral("点这一行"), bad});
            EXPECT_EQ(verdict.indexOf(QStringLiteral("<a ")), -1) << "不是 http/https 的地址成了可点项：" << bad.toStdString();
            EXPECT_EQ(verdict, QStringLiteral("点这一行"));
        }
    }

    /**
     * @brief 钉住「单键也能当全局热键」的说明不再被右缘截断
     * @details 长句当勾选框标签时 QCheckBox 不折行，右侧句尾直接被裁（实测最右墨迹顶到内容区右缘）。
     *          改成短标签 + 一行会折行的说明；这条钉「勾选框文本是短名」「说明行开了折行且排成两行以上」。
     */
    TEST_F(MainWindowFixture, HotkeySingleKeyExplanationWrapsInsteadOfClipping)
    {
        makeWindow();
        m_window->open(MainWindowPage::Hotkey);
        settleEvents();
        auto *page = stack()->currentWidget();
        ASSERT_NE(page, nullptr);

        QCheckBox *simpleCheck = nullptr;
        for (auto *check: page->findChildren<QCheckBox *>())
        {
            if (check->accessibleName() == GyanisScribe::Base::uiText("允许单键作为全局热键"))
            {
                ASSERT_TRUE(check->text().isEmpty()) << "复选框重复显示了行名";
                simpleCheck = check;
                break;
            }
        }
        ASSERT_NE(simpleCheck, nullptr) << "单键那一档没找到（短标签没落上）";

        QLabel *hint = nullptr;
        for (auto *label: page->findChildren<QLabel *>())
        {
            if (label->text().contains(GyanisScribe::Base::uiText("允许将字母")))
            {
                hint = label;
                break;
            }
        }
        ASSERT_NE(hint, nullptr) << "单键说明行没找到：长句还挂在勾选框上";
        EXPECT_TRUE(hint->wordWrap()) << "说明行没开折行，长句还是会被右缘裁掉";
        const QFontMetrics metrics{hint->font()};
        // 折成两行或一行装得下都算「没被裁」；只按行数判会在窄一档字体/宽度下假红
        EXPECT_TRUE(hint->height() >= metrics.lineSpacing() * 3 / 2 || hint->width() >= metrics.horizontalAdvance(hint->text())) << "说明既没折行也没装下全文";
    }

    /**
     * @brief 钉住「不透明度数字框的范围」与读端判据同解，并把写进去的值读回来
     * @details 数字框能给出 0 而读端拒 0，用户就会存下一个自己用不了的值；
     *          反过来写通读通才算这一行不是空控件。
     */
    TEST_F(MainWindowFixture, PinOpacityRowWritesTheKeyPinWindowReads)
    {
        makeWindow();
        m_window->open(MainWindowPage::Pin);
        auto *spin = qobject_cast<QSpinBox *>(controlInCurrentPage("默认不透明度"));
        ASSERT_NE(spin, nullptr);
        EXPECT_EQ(spin->value(), GyanisScribe::Core::kDefaultOpacityPercent) << "没有存过时要显示完全不透明";
        EXPECT_EQ(spin->minimum(), 1) << "下限要与 parseOpacityPercentSetting 的拒绝面同解";
        EXPECT_EQ(spin->maximum(), 100);

        spin->setValue(40);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        const auto stored   = reopened->intValue(GyanisScribe::Core::kPinDefaultOpacity, -1);
        EXPECT_EQ(stored, 40);
        const auto parsed = GyanisScribe::Core::parseOpacityPercentSetting(stored);
        ASSERT_TRUE(static_cast<bool>(parsed));
        EXPECT_DOUBLE_EQ(*parsed, 0.4);
    }

    /**
     * @brief 钉住装饰那两格宽度写进自己的键，且数字框范围与读端的拒绝面同解
     * @details 数字框能给出读端要拒的值，用户就会存下一个自己用不了的档位；而下一回输出只记一条日志
     *          按默认档走，那种「改了没生效」比拒在输入时更难查。
     */
    TEST_F(MainWindowFixture, DecorationWidthRowsWriteTheirOwnKeys)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);

        auto *border = qobject_cast<QSpinBox *>(controlInCurrentPage("边框宽度"));
        auto *shadow = qobject_cast<QSpinBox *>(controlInCurrentPage("投影宽度"));
        ASSERT_NE(border, nullptr) << "截图页里没有「边框宽度」这一格";
        ASSERT_NE(shadow, nullptr) << "截图页里没有「投影宽度」这一格";
        EXPECT_EQ(border->minimum(), GyanisScribe::Core::kMinimumOutputBorderPixels);
        EXPECT_EQ(border->maximum(), GyanisScribe::Core::kMaximumOutputBorderPixels);
        EXPECT_EQ(border->value(), GyanisScribe::Core::kOutputBorderPixels) << "没存过时要显示默认那一档";
        EXPECT_EQ(shadow->minimum(), GyanisScribe::Core::kMinimumOutputShadowPixels);
        EXPECT_EQ(shadow->maximum(), GyanisScribe::Core::kMaximumOutputShadowPixels);

        border->setValue(6);
        shadow->setValue(40);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_EQ(reopened->intValue(GyanisScribe::Core::kOutputBorderWidth, -1), 6) << "边框宽写到了别的键上";
        EXPECT_EQ(reopened->intValue(GyanisScribe::Core::kOutputShadowWidth, -1), 40) << "投影宽写到了别的键上";
    }

    /**
     * @brief 钉住边框颜色那一格：认得的写法落盘，认不出的留在框里并把原因挂在提示上
     * @details 填歪还写进配置，下一次输出会静默回落成中灰——用户看到的是「我填的颜色没了」；
     *          就地说明原因并把文本留着，他改一次就对。
     */
    TEST_F(MainWindowFixture, BorderColorRowStoresReadableColorsAndRejectsOthers)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);

        auto *edit = qobject_cast<QLineEdit *>(controlInCurrentPage("边框颜色"));
        ASSERT_NE(edit, nullptr) << "截图页里没有「边框颜色」这一格";

        edit->setText(QStringLiteral("#334455"));
        emit edit->editingFinished();
        EXPECT_EQ(edit->toolTip(), GyanisScribe::Base::uiText("输出图片边框的颜色，格式为 #RRGGBB；留空使用默认中灰色。")) << "认得的写法不该挂着一条报错";

        edit->setText(QStringLiteral("#1a2b"));
        emit edit->editingFinished();
        EXPECT_NE(edit->toolTip().toStdString().find("边框颜色"), std::string::npos) << "填歪了要就地点名是哪一格，实际提示：" << edit->toolTip().toStdString();

        closeWindowAndFlush();
        const auto reopened = makeStore();
        EXPECT_EQ(reopened->stringValue(GyanisScribe::Core::kOutputBorderColor, QString{}), QStringLiteral("#334455")) << "坏值把上一条好值顶掉了";
    }

    /**
     * @brief 钉住「圆角半径」这一行写进 Capture/CornerRadius，且范围与读端判据同解
     * @details 数字框能给出读端要拒的值（0 或 61），用户就会存下一个自己用不了的档位；
     *          而这一行若写的是别的键，截图那头永远读不到它。
     */
    TEST_F(MainWindowFixture, CornerRadiusRowWritesTheKeyCaptureUses)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);
        auto *spin = qobject_cast<QSpinBox *>(controlInCurrentPage("圆角半径"));
        ASSERT_NE(spin, nullptr) << "截图页里没有「圆角半径」这一格";
        EXPECT_EQ(spin->value(), GyanisScribe::Core::kCaptureCornerRadiusDefault) << "没存过时要显示默认那一档";
        EXPECT_EQ(spin->minimum(), GyanisScribe::Core::kCaptureCornerRadiusMinimum) << "下限要与 parseCaptureCornerRadius 的拒绝面同解";
        EXPECT_EQ(spin->maximum(), GyanisScribe::Core::kCaptureCornerRadiusMaximum) << "上限要与 parseCaptureCornerRadius 的拒绝面同解";

        spin->setValue(25);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        const auto stored   = reopened->intValue(GyanisScribe::Core::kCaptureCornerRadius, -1);
        EXPECT_EQ(stored, 25) << "这一行没把值写进 Capture/CornerRadius";
        const auto parsed = GyanisScribe::Core::parseCaptureCornerRadius(stored);
        ASSERT_TRUE(static_cast<bool>(parsed)) << parsed.error().message;
        EXPECT_EQ(*parsed, 25);
    }

    /**
     * @brief 钉住默认帧率这一行写进 Record/DefaultFrameRate，且范围与读端同解
     */
    TEST_F(MainWindowFixture, FrameRateRowWritesTheKeyRecordingStartUses)
    {
        makeWindow();
        m_window->open(MainWindowPage::Record);
        auto *spin = qobject_cast<QSpinBox *>(controlInCurrentPage("默认帧率"));
        ASSERT_NE(spin, nullptr);
        EXPECT_EQ(spin->value(), GyanisScribe::Core::kDefaultFrameRate);
        EXPECT_EQ(spin->minimum(), 1);
        EXPECT_EQ(spin->maximum(), GyanisScribe::Core::kMaximumFrameRate) << "上限要与读端拒收的那一格同解，否则界面能给出运行期不收的帧率";

        spin->setValue(30);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        const auto stored   = reopened->intValue(GyanisScribe::Core::kRecordDefaultFrameRate, -1);
        EXPECT_EQ(stored, 30);
        const auto parsed = GyanisScribe::Core::parseFrameRateSetting(stored);
        ASSERT_TRUE(static_cast<bool>(parsed));
        EXPECT_EQ(*parsed, 30);
    }

    /**
     * @brief 钉住画面码率这一行写进 Record/VideoBitrateKbps，且范围与读端同解
     * @details 0 这一档必须有名字：框里显示一个光秃秃的 0，用户读出来的是「没设码率」，
     *          而它其实是「按质量优先」这一档的取值。
     */
    TEST_F(MainWindowFixture, VideoBitrateRowWritesTheKeyRecordingStartUses)
    {
        makeWindow();
        m_window->open(MainWindowPage::Record);
        auto *spin = qobject_cast<QSpinBox *>(controlInCurrentPage("画面码率"));
        ASSERT_NE(spin, nullptr);
        EXPECT_EQ(spin->value(), GyanisScribe::Core::kDefaultVideoBitrateKbps);
        EXPECT_EQ(spin->minimum(), GyanisScribe::Core::kDefaultVideoBitrateKbps) << "界面给不出 0 就没法表达按质量优先";
        EXPECT_EQ(spin->maximum(), GyanisScribe::Core::kMaximumVideoBitrateKbps) << "上限要与读端拒收的那一格同解，否则界面能给出运行期不收的码率";
        // textFromValue 是 protected，读用户真看见的那一格：把码率改成 0 之后行编辑里应当是这一档的名字
        auto *bitrateEdit = spin->findChild<QLineEdit *>();
        ASSERT_NE(bitrateEdit, nullptr);
        spin->setValue(0);
        EXPECT_EQ(bitrateEdit->text(), QStringLiteral("按质量优先")) << "0 这一档在界面上没有名字，用户读出来的是「没设码率」";

        spin->setValue(4000);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        const auto stored   = reopened->intValue(GyanisScribe::Core::kRecordVideoBitrate, -1);
        EXPECT_EQ(stored, 4000);
        const auto parsed = GyanisScribe::Core::parseVideoBitrateSetting(stored);
        ASSERT_TRUE(static_cast<bool>(parsed));
        EXPECT_EQ(*parsed, 4000);
    }

    /**
     * @brief 钉住光标高亮开关写进 Record/CursorHighlight，且默认档与读端同解
     * @details 开关默认必须一致：界面上显示「关」而 RecorderConfig 初值是「开」时，
     *          用户会在没点过任何一格的情况下得到一张被圈过的画面。
     */
    TEST_F(MainWindowFixture, CursorHighlightRowWritesTheSwitchRecordingStartUses)
    {
        makeWindow();
        m_window->open(MainWindowPage::Record);
        QCheckBox *check = nullptr;
        for (auto *candidate: currentPage()->findChildren<QCheckBox *>())
        {
            if (candidate->accessibleName() == toQString("光标高亮"))
            {
                check = candidate;
                break;
            }
        }
        ASSERT_NE(check, nullptr);
        auto *title = qobject_cast<GyanisScribe::Gui::SettingsRow *>(check->parentWidget());
        ASSERT_NE(title, nullptr);
        EXPECT_EQ(title->titleLabel()->text(), toQString("光标高亮"));
        EXPECT_FALSE(check->isChecked()) << "默认要关着：圈住光标会改画面，用户没要求时不该动它";
        EXPECT_FALSE(GyanisScribe::Core::RecorderConfig{}.cursorHighlight) << "读端初值与界面默认档不同解";

        check->setChecked(true);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_TRUE(reopened->boolValue(GyanisScribe::Core::kRecordCursorHighlight, false));
    }

    /**
     * @brief 钉住「最长录多久」这一格：写进读端认的键、范围与校验同解、默认十分钟
     * @details 这一格此前根本没有（录满十分钟自己停，界面上一句都不说），所以判据先从「有这一格」起，
     *          再钉范围与认错面：摆得出去的值必须收得下，默认那一档要与结构体初值同值。
     */
    TEST_F(MainWindowFixture, MaximumDurationRowWritesTheKeyTheRecorderReads)
    {
        makeWindow();
        m_window->open(MainWindowPage::Record);

        auto *spin = qobject_cast<QSpinBox *>(controlInCurrentPage("最长录制时长"));
        ASSERT_NE(spin, nullptr) << "录屏页没有这一格：录满上限自动停这件事用户看不到也说不了";
        EXPECT_EQ(spin->value(), GyanisScribe::Core::kDefaultMaximumDurationSeconds) << "默认该是十分钟";
        EXPECT_EQ(spin->maximum(), GyanisScribe::Core::kMaximumDurationSeconds) << "上限要与校验那一处的常量同解，否则界面能给出运行期不收的值";

        spin->setValue(1800);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_EQ(reopened->intValue(GyanisScribe::Core::kRecordMaximumDuration, -1), 1800) << "没写进 Record/MaximumDurationSeconds";
    }
    /**
     * @brief 钉住「整屏截图：<屏名>」那一组只在多屏时出现，且每块屏一条
     * @details 只钉「有这一组」不够：单屏上多摆一条同义项是噪声，而两块同型号屏的标签要不带屏名，
     *          用户在「更多」里分不出点的是哪一块（用例装置里只有一块屏，所以这一条走纯函数那一格）。
     */
    TEST(MainWindowScreenList, OnlyAppearsWithMoreThanOneScreen)
    {
        EXPECT_TRUE(screenCaptureLabels({}).empty()) << "一块屏都没有时不该摆这一组";
        EXPECT_TRUE(screenCaptureLabels({QStringLiteral("DP-1")}).empty()) << "单屏上没有「另一块」可点";

        const auto labels = screenCaptureLabels({QStringLiteral("DP-1"), QStringLiteral("HDMI-1")});
        ASSERT_EQ(labels.size(), 2U) << "每块屏一条";
        EXPECT_NE(labels[0], labels[1]) << "两条标签一样，用户分不出点的是哪一块";
        EXPECT_TRUE(labels[0].contains(QStringLiteral("DP-1"))) << "标签里要带屏名";
        EXPECT_TRUE(labels[1].contains(QStringLiteral("HDMI-1")));
    }
    /**
     * @brief 钉住 GIF 档下帧率那一格的天花板，以及切回 MP4 时用户那一档的还原
     * @details 上限来自 Core::kMaximumGifFrameRate 一处真源（与 validateRecorderConfig 同解）：
     *          不联动的话设置页允许到 60，用户配到 60 选了 GIF，到开录那一刻才被拒。
     *          夹取只影响显示：把 60 写回配置就等于用户切回 MP4 时丢了原来那一档。
     */
    TEST_F(MainWindowFixture, FrameRateCeilingFollowsTheOutputFormat)
    {
        makeWindow();
        m_window->open(MainWindowPage::Record);
        auto *format = qobject_cast<QComboBox *>(controlInCurrentPage("输出格式"));
        auto *rate   = qobject_cast<QSpinBox *>(controlInCurrentPage("默认帧率"));
        ASSERT_NE(format, nullptr);
        ASSERT_NE(rate, nullptr);

        // 先把帧率调到 60：MP4 档下这一格必须让它过得去，并写进配置
        rate->setValue(GyanisScribe::Core::kMaximumFrameRate);
        EXPECT_EQ(rate->maximum(), GyanisScribe::Core::kMaximumFrameRate);

        // 选到 GIF：上限收到 24、显示值被夹住，配置里那份 60 原样留着
        const int gifIndex = format->findData(QStringLiteral("Gif"));
        ASSERT_GE(gifIndex, 0) << "输出格式下拉里没有 GIF 这一档";
        format->setCurrentIndex(gifIndex);
        EXPECT_EQ(rate->maximum(), GyanisScribe::Core::kMaximumGifFrameRate) << "选了 GIF 帧率那格的天花板没跟着收";
        EXPECT_EQ(rate->value(), GyanisScribe::Core::kMaximumGifFrameRate) << "高过上限的显示值该夹到上限";
        EXPECT_EQ(makeStore()->intValue(GyanisScribe::Core::kRecordDefaultFrameRate, 0), GyanisScribe::Core::kMaximumFrameRate)
                << "夹取只影响显示：把 60 写回配置，切回 MP4 时用户就丢了原来那一档";

        // 切回 MP4：天花板放开，用户原来那一档回来
        const int mp4Index = format->findData(QStringLiteral("Mp4"));
        ASSERT_GE(mp4Index, 0);
        format->setCurrentIndex(mp4Index);
        EXPECT_EQ(rate->maximum(), GyanisScribe::Core::kMaximumFrameRate);
        EXPECT_EQ(rate->value(), GyanisScribe::Core::kMaximumFrameRate) << "切回 MP4 没还回用户原定那一档";
    }

    /**
     * @brief 钉住倒计时那一行写进 Record/CountdownSeconds，默认档与读端缺省同解
     */
    TEST_F(MainWindowFixture, CountdownRowWritesTheSecondsRecordingStartUses)
    {
        makeWindow();
        m_window->open(MainWindowPage::Record);
        auto *spin = qobject_cast<QSpinBox *>(controlInCurrentPage("录屏倒计时"));
        ASSERT_NE(spin, nullptr);
        EXPECT_EQ(spin->value(), GyanisScribe::Core::kDefaultCountdownSeconds) << "默认档要与起录那一侧的缺省同解";
        EXPECT_EQ(spin->maximum(), GyanisScribe::Core::kMaximumCountdownSeconds);

        spin->setValue(1);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_EQ(reopened->intValue(GyanisScribe::Core::kRecordCountdownSeconds, -1), 1) << "倒计时没写进 Record/CountdownSeconds";
    }

    /**
     * @brief 钉住截图页四枚新开关各自写进它那一个键，默认档与消费端读的时候给的一致
     * @details 自动保存、音效、边框、投影四个键都只在 AppController 那几条路里现读：
     *          键写错一格不会报错，只会表现成「开关拨了没反应」——四处各验一次才分得清。
     */
    TEST_F(MainWindowFixture, CaptureOutputRowsWriteTheirOwnKeys)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);

        const auto rows = std::array{std::pair{"自动保存所有截图", GyanisScribe::Core::kCaptureAutoSave}, std::pair{"截图音效", GyanisScribe::Core::kCaptureSound},
                                     std::pair{"输出边框", GyanisScribe::Core::kOutputBorder}, std::pair{"输出投影", GyanisScribe::Core::kOutputShadow}};
        for (const auto &[name, key]: rows)
        {
            auto *check = qobject_cast<QCheckBox *>(controlInCurrentPage(name));
            ASSERT_NE(check, nullptr) << "截图页没有这一格：" << name;
            EXPECT_FALSE(check->isChecked()) << "「" << name << "」的默认档应当是关：它一开就改每一张成品";
            check->setChecked(true);
        }
        closeWindowAndFlush();

        const auto reopened = makeStore();
        for (const auto &[name, key]: rows)
        {
            EXPECT_TRUE(reopened->boolValue(key, false)) << "「" << name << "」没写进 " << key;
        }
    }

    /**
     * @brief 钉住「标注时显示截图信息」这一格读写的是标注窗现读的那个键，且默认关
     * @details 这个键只在标注窗开一轮时读一次：写错一格不会报错，只会表现成「勾了面板不出来」。
     *          默认必须关——面板会把当前窗口标题摆到屏幕上，隐私优先；读端也要从盘上装回来一次，
     *          只看写入的话，每次重开设置页都显示默认档也能全绿。
     */
    TEST_F(MainWindowFixture, CaptureInfoPanelRowWritesTheKeyAnnotationWindowReads)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);

        auto *check = qobject_cast<QCheckBox *>(controlInCurrentPage("显示截图信息面板"));
        ASSERT_NE(check, nullptr) << "截图页没有这一格";
        EXPECT_FALSE(check->isChecked()) << "默认档该是关：面板会把窗口标题摆到屏幕上";
        check->setChecked(true);
        closeWindowAndFlush();

        const auto written = makeStore();
        EXPECT_TRUE(written->boolValue(GyanisScribe::Core::kCaptureShowInfoPanel, false)) << "开关没写进 Capture/ShowInfoPanel";

        // 读端：把盘上那份重新装进一扇新窗口，勾选框该是勾上的
        m_store = makeStore();
        m_theme = std::make_unique<ThemeManager>(*m_store);
        m_theme->applyFromSettings();
        makeWindow();
        m_window->open(MainWindowPage::Capture);
        auto *restored = qobject_cast<QCheckBox *>(controlInCurrentPage("显示截图信息面板"));
        ASSERT_NE(restored, nullptr) << "重开的截图页没有这一格";
        EXPECT_TRUE(restored->isChecked()) << "盘上存着开，重开设置页却显示关";
        restored->setChecked(false);
        closeWindowAndFlush();

        const auto cleared = makeStore();
        EXPECT_FALSE(cleared->boolValue(GyanisScribe::Core::kCaptureShowInfoPanel, true)) << "关掉没写回 Capture/ShowInfoPanel";
    }

    /**
     * @brief 钉住「实时取景」默认开、并写进截图那一路要读的键
     * @details 默认必须开：关掉即整屏冻结，框选时截到的是按下热键那一刻的画面。
     *          写端写的是别的键也能全绿，所以两侧都用同一个常量名核对。
     */
    TEST_F(MainWindowFixture, LivePreviewRowDefaultsOnAndWritesTheKeyCaptureReads)
    {
        makeWindow(true, false, false, true);
        m_window->open(MainWindowPage::Capture);
        auto *check = qobject_cast<QCheckBox *>(controlInCurrentPage("实时取景"));
        ASSERT_NE(check, nullptr) << "截图页没有「实时取景」这一格";
        EXPECT_TRUE(check->isEnabled()) << "平台能排除窗口时这一格必须可点";
        EXPECT_TRUE(check->isChecked()) << "默认档该是开：点截图后画面要实时变化";

        check->setChecked(false);
        EXPECT_FALSE(makeStore()->boolValue(GyanisScribe::Core::kCaptureLivePreview, true)) << "关掉没写进截图那一路读的键";

        check->setChecked(true);
        EXPECT_TRUE(makeStore()->boolValue(GyanisScribe::Core::kCaptureLivePreview, false)) << "重新打开没写回键";
    }

    /**
     * @brief 钉住平台排不掉遮罩时这一格是灰的、且悬停能说出原因
     * @details 能点但不起作用的开关比灰掉更糟：用户勾上以后会以为实时取景生效了。
     */
    TEST_F(MainWindowFixture, LivePreviewRowIsDisabledWithoutTheCaptureExclusionCapability)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);
        auto *check = qobject_cast<QCheckBox *>(controlInCurrentPage("实时取景"));
        ASSERT_NE(check, nullptr);
        EXPECT_FALSE(check->isEnabled()) << "平台不支持排除时这一格还能点，用户会以为实时取景生效了";
        EXPECT_FALSE(check->toolTip().isEmpty()) << "灰掉时必须说明原因与替代做法";
    }

    /**
     * @brief 钉住文件名模板预览：空模板按默认档、变量按固定示例展开、非法模板说不可用
     * @details 预览是用户确认模板写对的唯一反馈；空模板若显示报错，清空输入框（回到默认档）会被当成写错。
     *          示例时刻写死，所以默认档的预演是一个定值；预览只读输入框文本，不写配置，
     *          真正落盘仍要等 editingFinished 的校验。
     */
    TEST_F(MainWindowFixture, NameTemplatePreviewFollowsInputWithoutWritingSettings)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);
        settleEvents();

        auto *edit = qobject_cast<QLineEdit *>(controlInCurrentPage("文件名模板"));
        ASSERT_NE(edit, nullptr) << "截图页没有文件名模板这一格";
        auto *preview = m_window->findChild<QLabel *>(QStringLiteral("nameTemplatePreview"));
        ASSERT_NE(preview, nullptr) << "文件名模板输入框下面没有预览标签";
        EXPECT_EQ(preview->accessibleName(), GyanisScribe::Base::uiText("文件名模板预览"));

        // 默认提示必须列全六格变量：只写时刻三格时，输入框的提示会与未知变量的报错各说一套
        const auto hint = edit->toolTip();
        for (const auto &variable: {QStringLiteral("%date%"), QStringLiteral("%time%"), QStringLiteral("%ms%"), QStringLiteral("%app%"),
                                    QStringLiteral("%title%"), QStringLiteral("%monitor%")})
        {
            EXPECT_TRUE(hint.contains(variable)) << "默认提示没列出 " << variable.toStdString() << "：" << hint.toStdString();
        }
        EXPECT_TRUE(hint.contains(QStringLiteral("留空"))) << "默认提示没说留空等于默认档：" << hint.toStdString();

        EXPECT_EQ(preview->text(), QStringLiteral("预览：GyanisScribe_20261109_140300_123.png")) << "空模板没有按默认档预演";

        edit->setText(QStringLiteral("%app%_%title%"));
        EXPECT_EQ(preview->text(), QStringLiteral("预览：示例应用_示例窗口.png")) << "输入变化后预览没跟上";

        edit->setText(QStringLiteral("%monitor%"));
        EXPECT_EQ(preview->text(), QStringLiteral("预览：屏幕_1.png")) << "屏幕名里的空格该在预览里折成下划线";

        edit->setText(QStringLiteral("shot-%nope%"));
        EXPECT_EQ(preview->text(), GyanisScribe::Base::uiText("预览：模板不可用")) << "非法模板没有说明不可用";

        // 预览只是预演，不落配置：从 textChanged 到现在这一格应当仍是空的，真正写盘要等 editingFinished 的校验
        EXPECT_TRUE(m_store->stringValue(GyanisScribe::Core::kSaveNameTemplate, QString{}).isEmpty()) << "预览把未校验的文本写进了配置";
        closeWindowAndFlush();
        const auto reopened = makeStore();
        EXPECT_TRUE(reopened->stringValue(GyanisScribe::Core::kSaveNameTemplate, QString{}).isEmpty()) << "预览把未校验的文本写进了配置";
    }

    /**
     * @brief 钉住建页时按盘上那份非默认模板装输入框与预演，而不是拿默认档凑一行
     * @details 预览若在建页时固定用默认档算，改过模板的用户每次重开设置页都会被预演骗一次；
     *          这里先写盘再建窗口，要求输入框、预演与默认提示三处同解。
     */
    TEST_F(MainWindowFixture, NameTemplatePreviewReadsStoredTemplateAtConstruction)
    {
        ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kSaveNameTemplate, QStringLiteral("%app%_%title%_%monitor%")).has_value());
        makeWindow();
        m_window->open(MainWindowPage::Capture);
        settleEvents();

        auto *edit = qobject_cast<QLineEdit *>(controlInCurrentPage("文件名模板"));
        ASSERT_NE(edit, nullptr) << "截图页没有文件名模板这一格";
        EXPECT_EQ(edit->text(), QStringLiteral("%app%_%title%_%monitor%")) << "盘上的模板没装回输入框";

        auto *preview = m_window->findChild<QLabel *>(QStringLiteral("nameTemplatePreview"));
        ASSERT_NE(preview, nullptr) << "文件名模板输入框下面没有预览标签";
        EXPECT_EQ(preview->text(), QStringLiteral("预览：示例应用_示例窗口_屏幕_1.png")) << "建页预演没按盘上那份模板算";

        // 非默认模板下默认提示仍在：留空仍是回到默认档，不是一条报错
        EXPECT_TRUE(edit->toolTip().contains(QStringLiteral("留空"))) << "非默认模板下默认提示丢了：" << edit->toolTip().toStdString();
    }

    /**
     * @brief 钉住「未保存的截图也进历史」这一格写的是截图那条路现读的键，默认档是关
     * @details 这个键只在「截图完成」那一刻被读一次：写错一格不会报错，只会表现成
     *          「开关拨了却没多留一份」，而用户以为误触 Esc 也丢不掉的那一张其实从没进过历史。
     */
    TEST_F(MainWindowFixture, UnsavedHistoryRowWritesTheKeyTheCapturePathReads)
    {
        makeWindow();
        m_window->open(MainWindowPage::General);

        auto *check = qobject_cast<QCheckBox *>(controlInCurrentPage("保留未保存的截图"));
        ASSERT_NE(check, nullptr) << "通用页没有这一格";
        EXPECT_FALSE(check->isChecked()) << "默认档该是关：一开就每张截图往数据目录里落一份像素";
        check->setChecked(true);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_TRUE(reopened->boolValue(GyanisScribe::Core::kHistoryKeepUnsaved, false)) << "开关没写进 History/KeepUnsaved";
    }

    /**
     * @brief 钉住通用页改历史保留条数后历史页当场按新策略重读
     * @details 历史页构造时拿的是策略快照；主窗口不订阅这两个键的话，改完条数后列表仍按旧上限列着。
     *          另改一个同样带历史字样的键作对照：它不该引起重读，否则每动一格都要重扫一遍清单。
     */
    TEST_F(MainWindowFixture, HistoryLimitChangeNarrowsTheHistoryList)
    {
        const auto older = m_directory / "older.png";
        const auto newer = m_directory / "newer.png";
        ASSERT_TRUE(writeShot(older));
        ASSERT_TRUE(writeShot(newer));

        const auto now = QDateTime::currentDateTime();
        ASSERT_TRUE(static_cast<bool>(m_historyStore->append(
                GyanisScribe::Core::HistoryEntry{.moment = now.addSecs(-60), .kind = GyanisScribe::Core::HistoryKind::Screenshot, .filePath = older, .size = QSize{64, 64}},
                GyanisScribe::Core::HistoryRetentionPolicy{.maximumEntries = 0, .retentionDays = 0}, now)));
        ASSERT_TRUE(static_cast<bool>(m_historyStore->append(
                GyanisScribe::Core::HistoryEntry{.moment = now, .kind = GyanisScribe::Core::HistoryKind::Screenshot, .filePath = newer, .size = QSize{64, 64}},
                GyanisScribe::Core::HistoryRetentionPolicy{.maximumEntries = 0, .retentionDays = 0}, now)));

        makeWindow();
        m_window->open(MainWindowPage::History);
        auto *history = m_window->findChild<GyanisScribe::Gui::HistoryView *>();
        ASSERT_NE(history, nullptr) << "主窗口里没有历史页";
        ASSERT_EQ(history->rowCount(), 2) << "历史页首显没列出两条记录";

        // 隐藏着又落了一条，再改一个不相关的键：历史页不该跟着重读，列表仍是两条
        const auto added = m_directory / "added.png";
        ASSERT_TRUE(writeShot(added));
        ASSERT_TRUE(static_cast<bool>(m_historyStore->append(
                GyanisScribe::Core::HistoryEntry{.moment = now.addSecs(60), .kind = GyanisScribe::Core::HistoryKind::Screenshot, .filePath = added, .size = QSize{64, 64}},
                GyanisScribe::Core::HistoryRetentionPolicy{.maximumEntries = 0, .retentionDays = 0}, now)));

        m_window->open(MainWindowPage::General);
        auto *keepUnsaved = qobject_cast<QCheckBox *>(controlInCurrentPage("保留未保存的截图"));
        ASSERT_NE(keepUnsaved, nullptr) << "通用页没有这一格";
        keepUnsaved->setChecked(true);
        m_window->open(MainWindowPage::History);
        EXPECT_EQ(history->rowCount(), 2) << "不相关的键改动也刷新了历史页，每动一格都要重扫清单";

        // 改条数：隐藏着就按新策略摆好行，翻回来应当只剩最新一条
        m_window->open(MainWindowPage::General);
        auto *limit = qobject_cast<QSpinBox *>(controlInCurrentPage("历史记录条数上限"));
        ASSERT_NE(limit, nullptr) << "通用页没有这一格";
        limit->setValue(1);
        m_window->open(MainWindowPage::History);
        EXPECT_EQ(history->rowCount(), 1) << "改完条数后历史页仍按旧策略列着：主窗口没把这两个键接到历史页";
    }

    /**
     * @brief 钉住「十六进制用大写」这一格写的是三处读数共用的那个键，默认档是开
     * @details 这一格管的是取色遮罩、遮罩放大镜与贴图取色三处复制出去的文本形状：写错一格不会报错，
     *          只会表现成「设置里关掉了、粘出去还是大写」。默认开是本仓此前的唯一写法，
     *          改掉它等于给所有老用户换形状，所以那一档必须留在「跟以前一样」。
     */
    TEST_F(MainWindowFixture, HexCasingRowWritesTheKeyTheReadoutsRead)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);

        auto *check = qobject_cast<QCheckBox *>(controlInCurrentPage("十六进制字母大小写"));
        ASSERT_NE(check, nullptr) << "截图页没有这一格";
        EXPECT_TRUE(check->isChecked()) << "默认档该是开：关掉会把所有老用户复制出去的形状换掉";
        check->setChecked(false);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_FALSE(reopened->boolValue(GyanisScribe::Core::kPickHexUppercase, true)) << "开关没写进 Pick/HexUppercase";
    }

    /**
     * @brief 钉住「放大镜视野」下拉写的是两处共用的那个键，存的还是标记而不是界面名
     * @details 这一档同时管截图遮罩与屏幕取色：两处读同一个键，改一处另一处必须跟着变。
     *          存中文标签的话下次遮罩读不出来（parse 认的是 off/narrow/medium/wide），
     *          而读不出只会表现成「我明明选了不显示」——所以标记与项数都要钉。
     */
    TEST_F(MainWindowFixture, MagnifierViewComboWritesTheTierToken)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);

        auto *combo = qobject_cast<QComboBox *>(controlInCurrentPage("放大镜视野"));
        ASSERT_NE(combo, nullptr) << "截图页没有这一格";
        ASSERT_EQ(combo->count(), static_cast<int>(GyanisScribe::Core::magnifierViews().size())) << "下拉项数与清册不同解";
        EXPECT_EQ(combo->currentIndex(), 1) << "默认档该是窄：与本仓此前的形状同值";

        combo->setCurrentIndex(0);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_EQ(reopened->stringValue(GyanisScribe::Core::kCaptureMagnifierView, QStringLiteral("?")), QStringLiteral("off")) << "存的必须是标记，不是界面上那三个字";
    }

    /**
     * @brief 钉住「尺寸单位」那一行写的是遮罩读端认的那两个标记，且默认摆的是逻辑像素
     * @details 存中文标签的话下一次遮罩读不出来（词表认的是 dip / px），而读不出只表现成「我明明选了物理像素」；
     *          默认那一格必须与读端没填时回落的那一档同值，否则设置页显示一套、遮罩算一套。
     */
    TEST_F(MainWindowFixture, SizeUnitComboWritesTheTierToken)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);

        auto *combo = qobject_cast<QComboBox *>(controlInCurrentPage("尺寸单位"));
        ASSERT_NE(combo, nullptr) << "截图页没有这一格";
        ASSERT_EQ(combo->count(), 2) << "两档：逻辑像素与物理像素";
        EXPECT_EQ(combo->currentIndex(), 0) << "默认档该是逻辑像素，与本仓此前遮罩上那组数的形状同值";

        combo->setCurrentIndex(1);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_EQ(reopened->stringValue(GyanisScribe::Core::kCaptureSizeUnit, QStringLiteral("?")), QStringLiteral("px")) << "存的必须是标记，不是界面上那几个字";
    }

    /**
     * @brief 钉住贴图页那两行写的是各自那一格，且默认显示的就是读端初值
     * @details 数字框显示一档、读端回落另一档时，用户看到「12」而实际生效的是别的数；
     *          两行若共用一个键，拨一个另一个跟着变，界面与配置就对不上了。
     */
    TEST_F(MainWindowFixture, PinSnapDistanceAndFrameResizeRowsWriteTheirOwnKeys)
    {
        makeWindow();
        m_window->open(MainWindowPage::Pin);

        auto *spin = qobject_cast<QSpinBox *>(controlInCurrentPage("吸附距离"));
        ASSERT_NE(spin, nullptr) << "贴图页没有「吸附距离」这一格";
        EXPECT_EQ(spin->value(), GyanisScribe::Core::kEdgeSnapTolerance) << "没存过时要显示的那一档，必须就是贴图读端回落的那一档";
        EXPECT_EQ(spin->minimum(), GyanisScribe::Core::kEdgeSnapDistanceMinimum) << "0 是一档有意义的设置，数字框不该把它当初值以外的东西";
        EXPECT_EQ(spin->maximum(), GyanisScribe::Core::kEdgeSnapDistanceMaximum) << "数字框的上限与校验函数不同解，界面就能填出一个读端拒掉的值";
        spin->setValue(24);

        auto *check = qobject_cast<QCheckBox *>(controlInCurrentPage("禁止拖边调整大小"));
        ASSERT_NE(check, nullptr) << "贴图页没有「不许拖边改大小」这一格";
        EXPECT_FALSE(check->isChecked()) << "默认不该把拖边改大小关掉：那是本仓此前的形状";
        check->setChecked(true);

        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_EQ(reopened->intValue(GyanisScribe::Core::kPinEdgeSnapDistance, -1), 24) << "吸附距离没写进自己那一格";
        EXPECT_TRUE(reopened->boolValue(GyanisScribe::Core::kPinDisableFrameResize, false)) << "开关没写进 Pin/DisableFrameResize";
    }

    /**
     * @brief 钉住「空白画布用透明底」写的是画布读端认的那个键，且默认不勾
     * @details 默认必须还是白底：这一档改的是成品带不带 alpha，多数人是拿画布直接存出去的，
     *          把默认换成透明等于给所有人换底。勾上之后透明区在画布上垫一层棋盘格显示，存 JPG 前会先垫白。
     */
    TEST_F(MainWindowFixture, BlankCanvasTransparentCheckWritesTheKeyTheCanvasReads)
    {
        makeWindow();
        m_window->open(MainWindowPage::Annotation);

        auto *check = qobject_cast<QCheckBox *>(controlInCurrentPage("空白画布背景"));
        ASSERT_NE(check, nullptr) << "标注页没有这一格";
        EXPECT_FALSE(check->isChecked()) << "默认该是白底，与本仓此前的形状同值";

        check->setChecked(true);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_TRUE(reopened->boolValue(GyanisScribe::Core::kAnnotationBlankCanvasTransparent, false)) << "勾了没写进 Annotation/BlankCanvasTransparent";
    }

    /**
     * @brief 钉住「不参与窗口检测的程序」那一格把原文写进读端认的那个键
     * @details 这一格没有「填坏」的面，所以判据钉的是两端对得上：写进去的正是截图那条路读的那一格，
     *          逗号与空格原样留着（解析在消费端做，界面不改写用户填的东西）。
     */
    TEST_F(MainWindowFixture, DetectionExcludesRowWritesTheKeyTheCaptureServiceReads)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);

        auto *edit = qobject_cast<QLineEdit *>(controlInCurrentPage("窗口检测排除程序"));
        ASSERT_NE(edit, nullptr) << "截图页没有这一格";
        edit->setText(QStringLiteral(" chrome.exe , cmd.exe "));
        emit edit->editingFinished();
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_EQ(reopened->stringValue(GyanisScribe::Core::kCaptureDetectionExcludes, QStringLiteral("?")), QStringLiteral(" chrome.exe , cmd.exe "))
                << "存的该是用户填的原文（解析在读端做，界面不改写它）";
    }

    /**
     * @brief 钉住截图页的回溯分组：四个控件按对象名找得到，且未存配置时摆的是默认档
     * @details 对象名是设置页之外的接线点，协调器与用例都靠它取控件；只断存在不断默认值时，
     *          把时长默认写成 30 或帧率默认写成 2 都照样绿。
     */
    TEST_F(MainWindowFixture, CapturePageExposesRewindSettingsWithDefaults)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);

        auto *enabled = m_window->findChild<QCheckBox *>(QStringLiteral("rewindEnabled"));
        auto *seconds = m_window->findChild<QSpinBox *>(QStringLiteral("rewindBufferSeconds"));
        auto *rate    = m_window->findChild<QComboBox *>(QStringLiteral("rewindFrameRate"));
        auto *exclude = m_window->findChild<QLineEdit *>(QStringLiteral("rewindExcludeProcesses"));
        ASSERT_NE(enabled, nullptr) << "截图页没有开启回溯缓冲这一格";
        ASSERT_NE(seconds, nullptr) << "截图页没有保留时长这一格";
        ASSERT_NE(rate, nullptr) << "截图页没有帧率这一格";
        ASSERT_NE(exclude, nullptr) << "截图页没有排除程序这一格";

        EXPECT_FALSE(enabled->isChecked()) << "回溯默认必须关闭";
        auto *row = qobject_cast<GyanisScribe::Gui::SettingsRow *>(enabled->parentWidget());
        ASSERT_NE(row, nullptr);
        EXPECT_EQ(row->titleLabel()->text(), GyanisScribe::Base::uiText("回溯缓冲"));
        EXPECT_EQ(row->titleLabel()->buddy(), enabled);
        EXPECT_TRUE(enabled->text().isEmpty()) << "开关不重复显示行名";
        EXPECT_EQ(row->descriptionLabel()->text(), GyanisScribe::Base::uiText("启用（仅使用内存）"));
        EXPECT_EQ(seconds->minimum(), GyanisScribe::Core::kMinimumRewindBufferSeconds);
        EXPECT_EQ(seconds->maximum(), GyanisScribe::Core::kMaximumRewindBufferSeconds);
        EXPECT_EQ(seconds->value(), GyanisScribe::Core::kDefaultRewindBufferSeconds);
        EXPECT_EQ(seconds->suffix(), GyanisScribe::Base::uiText(" 秒"));

        ASSERT_EQ(rate->count(), 3);
        EXPECT_EQ(rate->itemData(0).toInt(), GyanisScribe::Core::kMinimumRewindFrameRate);
        EXPECT_EQ(rate->itemData(1).toInt(), GyanisScribe::Core::kDefaultRewindFrameRate);
        EXPECT_EQ(rate->itemData(2).toInt(), GyanisScribe::Core::kMaximumRewindFrameRate);
        EXPECT_EQ(rate->currentData().toInt(), GyanisScribe::Core::kDefaultRewindFrameRate);

        EXPECT_TRUE(exclude->text().isEmpty());
        EXPECT_EQ(exclude->placeholderText(), GyanisScribe::Base::uiText("keepass.exe, 1password.exe"));

        auto *note = m_window->findChild<QLabel *>(QStringLiteral("rewindPrivacyNote"));
        ASSERT_NE(note, nullptr) << "回溯分组没有一行说明";
        EXPECT_EQ(note->text(), GyanisScribe::Base::uiText("仅保存在内存中，不写入磁盘、不上传；锁屏或退出程序时清空。"));
        auto *noteRow = qobject_cast<GyanisScribe::Gui::SettingsRow *>(note->parentWidget());
        ASSERT_NE(noteRow, nullptr);
        EXPECT_EQ(noteRow->titleLabel()->text(), GyanisScribe::Base::uiText("内存回溯说明"));
        EXPECT_TRUE(noteRow->descriptionLabel()->isHidden()) << "隐私说明不应在标题下再显示一遍";
        EXPECT_TRUE(noteRow->descriptionLabel()->text().isEmpty());
    }

    /**
     * @brief 钉住关闭回溯开关立刻写 false（协调器据此清空缓冲）
     * @details 开启那一向要弹隐私确认，测试里不点模态框；这里只走关闭这一向：
     *          构造时存成已开启，取消勾选后配置必须当场变 false，而不是等关窗才落盘。
     */
    TEST_F(MainWindowFixture, RewindEnableSwitchWritesOffImmediately)
    {
        ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kRewindEnabled, true).has_value());
        makeWindow();
        m_window->open(MainWindowPage::Capture);

        auto *enabled = m_window->findChild<QCheckBox *>(QStringLiteral("rewindEnabled"));
        ASSERT_NE(enabled, nullptr);
        ASSERT_TRUE(enabled->isChecked()) << "存着开启时这一格该显示已开";

        enabled->setChecked(false);
        EXPECT_FALSE(m_store->boolValue(GyanisScribe::Core::kRewindEnabled, true)) << "关闭没有立刻写回配置，协调器不会清空缓冲";

        closeWindowAndFlush();
        const auto reopened = makeStore();
        EXPECT_FALSE(reopened->boolValue(GyanisScribe::Core::kRewindEnabled, true)) << "关闭没落盘";
    }

    /**
     * @brief 钉住回溯开关的隐私确认：否与 Esc 都不写配置，只有「是」才写入 true
     * @details 静默用 setChecked 触发会卡在模态框的嵌套事件循环里，所以先起一枚短定时器，
     *          等自绘确认框真成为活动模态窗时再替用户按键。三档各走一遍：
     *          否、Esc 之后配置仍是 false，是之后才变 true。
     */
    TEST_F(MainWindowFixture, RewindEnableConfirmationOnlyWritesAfterYes)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);

        auto *enabled = m_window->findChild<QCheckBox *>(QStringLiteral("rewindEnabled"));
        ASSERT_NE(enabled, nullptr);
        ASSERT_FALSE(enabled->isChecked());
        ASSERT_FALSE(m_store->boolValue(GyanisScribe::Core::kRewindEnabled, false)) << "前置：配置本来是关的";

        const auto toggleWithAnswer = [&](const auto &answer)
        {
            int    driven = 0;
            QTimer driver;
            driver.setInterval(1);
            QObject::connect(&driver, &QTimer::timeout, &driver,
                             [&]
                             {
                                 auto *dialog = qobject_cast<GyanisScribe::Gui::MessageDialog *>(QApplication::activeModalWidget());
                                 if (dialog == nullptr)
                                 {
                                     return;
                                 }
                                 answer(*dialog);
                                 ++driven;
                                 driver.stop();
                             });
            driver.start();
            enabled->setChecked(true);
            driver.stop();
            EXPECT_EQ(driven, 1) << "隐私确认框没被驱动到：开关可能绕过了确认直接生效";
        };

        // 否：勾收回，配置一个字都不动
        toggleWithAnswer(
                [](GyanisScribe::Gui::MessageDialog &dialog)
                {
                    auto *button = dialog.findChild<QPushButton *>(QStringLiteral("messageDialogCancel"));
                    ASSERT_NE(button, nullptr);
                    button->click();
                });
        EXPECT_FALSE(enabled->isChecked()) << "点否之后勾没收回去";
        EXPECT_FALSE(m_store->boolValue(GyanisScribe::Core::kRewindEnabled, false)) << "点否之后开关被写成了 true";

        // Esc 等同拒绝：同样不许写 true
        toggleWithAnswer(
                [](GyanisScribe::Gui::MessageDialog &dialog)
                {
                    QKeyEvent escape{QEvent::KeyPress, Qt::Key_Escape, Qt::KeyboardModifiers{}};
                    QApplication::sendEvent(&dialog, &escape);
                });
        EXPECT_FALSE(enabled->isChecked()) << "Esc 之后勾没收回去";
        EXPECT_FALSE(m_store->boolValue(GyanisScribe::Core::kRewindEnabled, false)) << "Esc 之后开关被写成了 true";

        // 是：这一档才写 true，复选框保持勾上
        toggleWithAnswer(
                [](GyanisScribe::Gui::MessageDialog &dialog)
                {
                    auto *button = dialog.findChild<QPushButton *>(QStringLiteral("messageDialogConfirm"));
                    ASSERT_NE(button, nullptr);
                    button->click();
                });
        EXPECT_TRUE(enabled->isChecked()) << "点是之后勾被收回了";
        EXPECT_TRUE(m_store->boolValue(GyanisScribe::Core::kRewindEnabled, false)) << "点是之后开关没写进配置";

        closeWindowAndFlush();
        const auto reopened = makeStore();
        EXPECT_TRUE(reopened->boolValue(GyanisScribe::Core::kRewindEnabled, false)) << "确认开启没落盘";
    }

    /**
     * @brief 钉住「允许单键当全局热键」这一格真的换了录入框的松紧
     * @details 只断设置写没写是空转：这一格的价值全在「录入框认不认裸键」上。
     *          两档各来一次：默认拒、开了收，且收下的就是那颗键本身。
     */
    TEST_F(MainWindowFixture, SimpleHotkeySettingMovesTheRecorderGrip)
    {
        makeWindow();
        m_window->open(MainWindowPage::Hotkey);

        GyanisScribe::Gui::HotkeyEdit *captureEdit = nullptr;
        for (auto *candidate: m_window->findChildren<GyanisScribe::Gui::HotkeyEdit *>())
        {
            if (candidate->accessibleName() == QStringLiteral("截图"))
            {
                captureEdit = candidate;
            }
        }
        ASSERT_NE(captureEdit, nullptr) << "快捷键页没有「截图」那一格";

        const GyanisScribe::Core::HotkeyCombination bare{Qt::NoModifier, Qt::Key_R};
        EXPECT_FALSE(static_cast<bool>(captureEdit->applyCombination(bare))) << "默认那一档要拒裸键：单键会把别的程序的打字吞掉";

        auto *check = qobject_cast<QCheckBox *>(controlInCurrentPage("允许单键作为全局热键"));
        ASSERT_NE(check, nullptr) << "快捷键页没有这一格";
        EXPECT_FALSE(check->isChecked()) << "默认该是关（与对方那一格的默认同值）";
        check->setChecked(true);

        ASSERT_TRUE(static_cast<bool>(captureEdit->applyCombination(bare))) << "开了之后录入框仍拒裸键：这一格等于没接上";

        closeWindowAndFlush();
        const auto reopened = makeStore();
        EXPECT_TRUE(reopened->boolValue(GyanisScribe::Core::kAllowSimpleGlobalHotkeys, false)) << "开关没写进 Hotkey/AllowSimpleGlobalHotkeys";
        EXPECT_EQ(reopened->stringValue(GyanisScribe::Core::kHotkeyCapture, QStringLiteral("?")), QStringLiteral("R")) << "收下的该是那颗裸键本身";
    }

    /**
     * @brief 钉住录制范围这一行写的是 Record 词表里的 token，且界面默认档就是读端初值那一档
     * @details 存中文标签的话下次录屏读不出来（parseRecordScope 认的是 FullScreen/Region/Window），
     *          而「录什么」猜错比帧率猜错重得多：用户以为录的是那片选区，实际录了整个桌面。
     */
    TEST_F(MainWindowFixture, RecordScopeRowWritesTheTokenRecordingStartUses)
    {
        makeWindow();
        m_window->open(MainWindowPage::Record);
        auto *combo = qobject_cast<QComboBox *>(controlInCurrentPage("录制范围"));
        ASSERT_NE(combo, nullptr);
        EXPECT_EQ(combo->count(), static_cast<int>(GyanisScribe::Core::kRecordScopeChoices.size())) << "下拉框的行数与词表不同解";
        EXPECT_EQ(combo->currentData().toString(), QString::fromUtf8(std::string{GyanisScribe::Core::recordScopeText(GyanisScribe::Core::RecorderConfig{}.mode)}))
                << "没存过时要显示的那一档，必须就是录屏读端自己回落的那一档";

        const auto regionRow = combo->findData(QStringLiteral("Region"));
        ASSERT_NE(regionRow, -1) << "词表里没有 Region 这一档，设置页选得出却写不进配置";
        combo->setCurrentIndex(regionRow);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        const auto stored   = reopened->stringValue(GyanisScribe::Core::kRecordScope, QString{});
        EXPECT_EQ(stored, QStringLiteral("Region"));
        const auto parsed = GyanisScribe::Core::parseRecordScope(stored);
        ASSERT_TRUE(static_cast<bool>(parsed));
        EXPECT_EQ(*parsed, GyanisScribe::Core::RecordMode::Region);
    }

    /**
     * @brief 钉住「截完之后」这一行写的是词表里的 token，且界面初值就是读端回落的那一档
     * @details 存中文标签的话下次截图读不出来（parseCaptureIntent 认的是 Annotate/Copy/Save/Pin/Recognize）；
     *          而这一格猜错的分量是「每按一次热键就多出一层窗」或「以为存了其实没存」。
     */
    TEST_F(MainWindowFixture, CaptureAfterActionRowWritesTheTokenTheCaptureUses)
    {
        makeWindow();
        m_window->open(MainWindowPage::Capture);
        auto *combo = qobject_cast<QComboBox *>(controlInCurrentPage("截图完成后"));
        ASSERT_NE(combo, nullptr);
        EXPECT_EQ(combo->count(), static_cast<int>(GyanisScribe::App::kCaptureIntentChoices.size())) << "下拉框的行数与词表不同解";
        EXPECT_EQ(combo->currentData().toString(), QString::fromUtf8(std::string{GyanisScribe::App::captureIntentText(GyanisScribe::App::defaultCaptureIntent())}))
                << "没存过时要显示的那一档，必须就是控制器读不出时回落的那一档";

        const auto saveRow = combo->findData(QStringLiteral("Save"));
        ASSERT_NE(saveRow, -1) << "词表里没有 Save 这一档，设置页选得出却写不进配置";
        combo->setCurrentIndex(saveRow);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        const auto stored   = reopened->stringValue(GyanisScribe::Core::kCaptureAfterAction, QString{});
        EXPECT_EQ(stored, QStringLiteral("Save"));
        const auto parsed = GyanisScribe::App::parseCaptureIntent(stored);
        ASSERT_TRUE(static_cast<bool>(parsed));
        EXPECT_EQ(*parsed, GyanisScribe::App::CaptureIntent::SaveToFile) << "界面选的那一档与控制器实际走的那一步不是同一个";
    }

    /**
     * @brief 钉住取声那两格列不出设备时不改写配置，也保持「不取这一路」的显示
     * @details 设备可能只是临时被别的程序占着。在这里替用户把选择清掉，等于把
     *          「下次插回来就恢复原样」这条退路删了；而真正该报错的地方在开录那一刻。
     */
    TEST_F(MainWindowFixture, AudioDeviceRowKeepsTheStoredSelectionWhenListingFails)
    {
        // 这一条要「列不出设备」：机器上装没装 ffmpeg 不该决定它验的是哪条路
        const auto oldPath = qEnvironmentVariable("PATH");
        const auto restorePath = qScopeGuard([oldPath] { qputenv("PATH", oldPath.toLocal8Bit()); });
        qputenv("PATH", QStringLiteral("%1;%2;%3").arg(QCoreApplication::applicationDirPath(), QStringLiteral("C:/Windows/System32"), QStringLiteral("C:/Windows")).toLocal8Bit());
        ASSERT_TRUE(static_cast<bool>(m_store->setValue(GyanisScribe::Core::kRecordAudioMicrophone, QStringLiteral("@device_cm_{GUID}\\wave_{MIC}"))));

        makeWindow();
        m_window->open(MainWindowPage::Record);
        const auto *combo = qobject_cast<QComboBox *>(controlInCurrentPage("麦克风设备"));
        ASSERT_NE(combo, nullptr);
        EXPECT_EQ(combo->count(), 1) << "这台机器上没有真 ffmpeg 与音频设备，清单就该只有「不取这一路」这一项";
        EXPECT_EQ(combo->currentIndex(), 0) << "列不出设备时下拉框不许停在一个凭空的位置上";
        EXPECT_EQ(m_store->stringValue(GyanisScribe::Core::kRecordAudioMicrophone, QString()), QStringLiteral("@device_cm_{GUID}\\wave_{MIC}"))
                << "列不出来就把用户选的那一路清掉，是替他做了一个他没见过的原因导致的决定";
    }

    /**
     * @brief 钉住「GIF 带不了声音」时取声那两格是灰的，改回 MP4 又亮
     * @details 灰掉而不是允许选：允许选就会起一份取声的 ffmpeg，录完才发现那种容器没有音轨，
     *          那份 wav 除了占磁盘没有别的用处。判据取自 Core::outputFormatCarriesAudio，与服务端同一句。
     */
    TEST_F(MainWindowFixture, AudioRowsGreyOutForTheFormatThatCannotCarrySound)
    {
        ASSERT_TRUE(static_cast<bool>(m_store->setValue(GyanisScribe::Core::kRecordFormat, QStringLiteral("Gif"))));

        makeWindow();
        m_window->open(MainWindowPage::Record);
        auto *microphone  = qobject_cast<QComboBox *>(controlInCurrentPage("麦克风设备"));
        auto *systemSound = qobject_cast<QComboBox *>(controlInCurrentPage("系统声音设备"));
        auto *format      = qobject_cast<QComboBox *>(controlInCurrentPage("输出格式"));
        ASSERT_NE(microphone, nullptr);
        ASSERT_NE(systemSound, nullptr);
        ASSERT_NE(format, nullptr);

        EXPECT_FALSE(microphone->isEnabled()) << "存成 GIF 也允许选取声，就是允许起一份没人听的 ffmpeg";
        EXPECT_FALSE(systemSound->isEnabled());

        format->setCurrentIndex(format->findData(QStringLiteral("Mp4")));
        EXPECT_TRUE(microphone->isEnabled()) << "改回 MP4 之后这两格该恢复可选";
        EXPECT_TRUE(systemSound->isEnabled());
    }

    /**
     * @brief 钉住两枚音频开关默认开、关掉之后重开设置页仍是关
     * @details 默认开：录屏默认两路都取；开关存的是盘上那份，只看写入的话，
     *          每次重开设置页都显示默认档也能全绿，所以重开一扇窗口再读一次。
     */
    TEST_F(MainWindowFixture, AudioSwitchesDefaultOnAndRememberBeingTurnedOff)
    {
        makeWindow();
        m_window->open(MainWindowPage::Record);
        auto *microphone  = qobject_cast<QCheckBox *>(controlInCurrentPage("启用麦克风"));
        auto *systemSound = qobject_cast<QCheckBox *>(controlInCurrentPage("启用系统声音"));
        ASSERT_NE(microphone, nullptr) << "录屏页没有麦克风开关";
        ASSERT_NE(systemSound, nullptr) << "录屏页没有系统声音开关";
        EXPECT_TRUE(microphone->isChecked()) << "默认档该是开：关掉只是本轮不带这一路声音";
        EXPECT_TRUE(systemSound->isChecked()) << "默认档该是开：关掉只是本轮不带这一路声音";

        microphone->setChecked(false);
        closeWindowAndFlush();

        const auto written = makeStore();
        EXPECT_FALSE(written->boolValue(GyanisScribe::Core::kRecordAudioMicrophoneEnabled, true)) << "关掉没写进录制那一路读的键";
        EXPECT_TRUE(written->boolValue(GyanisScribe::Core::kRecordAudioSystemSoundEnabled, GyanisScribe::Core::kDefaultRecordAudioSystemSoundEnabled))
                << "没动过的那一路不该被顺手写掉";

        m_store = makeStore();
        m_theme = std::make_unique<ThemeManager>(*m_store);
        m_theme->applyFromSettings();
        makeWindow();
        m_window->open(MainWindowPage::Record);
        const auto *restoredMicrophone  = qobject_cast<QCheckBox *>(controlInCurrentPage("启用麦克风"));
        const auto *restoredSystemSound = qobject_cast<QCheckBox *>(controlInCurrentPage("启用系统声音"));
        ASSERT_NE(restoredMicrophone, nullptr) << "重开的录屏页没有麦克风开关";
        ASSERT_NE(restoredSystemSound, nullptr);
        EXPECT_FALSE(restoredMicrophone->isChecked()) << "盘上存着关，重开设置页却显示开";
        EXPECT_TRUE(restoredSystemSound->isChecked());
    }

    /**
     * @brief 钉住 GIF 带不了声音时两枚开关与两格设备一起灰，改回 MP4 又全亮
     * @details GIF 优先于开关：格式带不了声音时只剩一个能点的开关，用户会以为勾上就有声，
     *          录完才发现那种容器没有音轨。灰掉只改可用性，不动开关存的值——切回 MP4 要还回原来那档。
     */
    TEST_F(MainWindowFixture, GifGatesBothAudioSwitchesAndTheirRows)
    {
        ASSERT_TRUE(static_cast<bool>(m_store->setValue(GyanisScribe::Core::kRecordFormat, QStringLiteral("Gif"))));

        makeWindow();
        m_window->open(MainWindowPage::Record);
        auto *microphone       = qobject_cast<QComboBox *>(controlInCurrentPage("麦克风设备"));
        auto *systemSound      = qobject_cast<QComboBox *>(controlInCurrentPage("系统声音设备"));
        auto *microphoneCheck  = qobject_cast<QCheckBox *>(controlInCurrentPage("启用麦克风"));
        auto *systemSoundCheck = qobject_cast<QCheckBox *>(controlInCurrentPage("启用系统声音"));
        auto *format           = qobject_cast<QComboBox *>(controlInCurrentPage("输出格式"));
        ASSERT_NE(microphone, nullptr);
        ASSERT_NE(systemSound, nullptr);
        ASSERT_NE(microphoneCheck, nullptr) << "录屏页没有麦克风开关";
        ASSERT_NE(systemSoundCheck, nullptr) << "录屏页没有系统声音开关";
        ASSERT_NE(format, nullptr);

        EXPECT_FALSE(microphoneCheck->isEnabled()) << "GIF 带不了声音，开关与设备两格必须一起灰";
        EXPECT_FALSE(systemSoundCheck->isEnabled());
        EXPECT_FALSE(microphone->isEnabled());
        EXPECT_FALSE(systemSound->isEnabled());
        EXPECT_TRUE(microphoneCheck->isChecked()) << "灰掉只是不可点，不该顺手把开关的值改掉";
        EXPECT_TRUE(systemSoundCheck->isChecked());

        format->setCurrentIndex(format->findData(QStringLiteral("Mp4")));
        EXPECT_TRUE(microphoneCheck->isEnabled()) << "改回 MP4 之后开关该恢复可点";
        EXPECT_TRUE(systemSoundCheck->isEnabled());
        EXPECT_TRUE(microphone->isEnabled()) << "改回 MP4 之后这两格该恢复可选";
        EXPECT_TRUE(systemSound->isEnabled());
    }

    /**
     * @brief 钉住关掉一路开关只灰自己那一行，另一路照常可选
     * @details 两路各管各的：关掉麦克风却留着设备可选，选完也不会取声；
     *          反过来把另一路一起灰掉，就是替用户关了一路他没碰过的声音。
     */
    TEST_F(MainWindowFixture, TurningASwitchOffGatesOnlyItsOwnRow)
    {
        makeWindow();
        m_window->open(MainWindowPage::Record);
        auto *microphone       = qobject_cast<QComboBox *>(controlInCurrentPage("麦克风设备"));
        auto *systemSound      = qobject_cast<QComboBox *>(controlInCurrentPage("系统声音设备"));
        auto *microphoneCheck  = qobject_cast<QCheckBox *>(controlInCurrentPage("启用麦克风"));
        auto *systemSoundCheck = qobject_cast<QCheckBox *>(controlInCurrentPage("启用系统声音"));
        ASSERT_NE(microphone, nullptr);
        ASSERT_NE(systemSound, nullptr);
        ASSERT_NE(microphoneCheck, nullptr) << "录屏页没有麦克风开关";
        ASSERT_NE(systemSoundCheck, nullptr) << "录屏页没有系统声音开关";
        EXPECT_TRUE(microphone->isEnabled());
        EXPECT_TRUE(systemSound->isEnabled());

        microphoneCheck->setChecked(false);
        EXPECT_FALSE(microphone->isEnabled()) << "关掉麦克风开关却还留着设备可选，选完也不会取声";
        EXPECT_TRUE(systemSound->isEnabled()) << "关一路不该把另一路的设备也灰掉";
        EXPECT_TRUE(systemSoundCheck->isEnabled()) << "格式还能带声音时开关本身不该灰";

        microphoneCheck->setChecked(true);
        EXPECT_TRUE(microphone->isEnabled()) << "重新勾上之后这一行该恢复可选";
    }

    /**
     * @brief 钉住「配置里的录制范围读不出」时界面按初值档显示，而读端仍然拒绝开录
     * @details 两边都不许静默变形：界面不能把坏值当成用户选过的一档顺手写回去，
     *          读端更不能悄悄按整屏开始——录下来的画面与用户想要的完全不是一回事。
     */
    TEST_F(MainWindowFixture, GarbageStoredScopeShowsDefaultButStillBlocksTheStart)
    {
        ASSERT_TRUE(static_cast<bool>(m_store->setValue(GyanisScribe::Core::kRecordScope, QStringLiteral("region"))));

        makeWindow();
        m_window->open(MainWindowPage::Record);
        const auto *combo = qobject_cast<QComboBox *>(controlInCurrentPage("录制范围"));
        ASSERT_NE(combo, nullptr);
        EXPECT_EQ(combo->currentData().toString(), QStringLiteral("FullScreen")) << "读不出时按初值档显示";
        EXPECT_EQ(m_store->stringValue(GyanisScribe::Core::kRecordScope, QString{}), QStringLiteral("region")) << "回落不该顺手把文件里的坏值改掉：它要留着让人查得到";

        const auto parsed = GyanisScribe::Core::parseRecordScope(QStringLiteral("region"));
        ASSERT_FALSE(static_cast<bool>(parsed)) << "读端把坏值认成一整档，就是拿整屏去录用户要的选区";
    }

    /**
     * @brief 钉住输出格式这一行写的是词表 token，且坏值只在界面回落、不顶掉盘上那份
     * @details 存「GIF」这种给人看的写法，下次录屏读不出来（parseRecordFormat 认的是 Mp4/Gif）；
     *          两种容器走两条编码路线，格式错了整段成品作废，所以读端是拒绝开始而不是猜一档。
     */
    TEST_F(MainWindowFixture, RecordFormatRowWritesTheTokenRecordingStartUses)
    {
        ASSERT_TRUE(static_cast<bool>(m_store->setValue(GyanisScribe::Core::kRecordFormat, QStringLiteral("gif"))));

        makeWindow();
        m_window->open(MainWindowPage::Record);
        auto *combo = qobject_cast<QComboBox *>(controlInCurrentPage("输出格式"));
        ASSERT_NE(combo, nullptr);
        EXPECT_EQ(combo->count(), static_cast<int>(GyanisScribe::Core::kRecordFormatChoices.size())) << "下拉框的行数与词表不同解";
        EXPECT_EQ(combo->currentData().toString(), QString::fromUtf8(std::string{GyanisScribe::Core::recordFormatText(GyanisScribe::Core::RecorderConfig{}.format)}))
                << "读不出时按初值档显示";
        EXPECT_EQ(m_store->stringValue(GyanisScribe::Core::kRecordFormat, QString{}), QStringLiteral("gif")) << "回落不该顺手把文件里的坏值改掉：它要留着让人查得到";
        ASSERT_FALSE(static_cast<bool>(GyanisScribe::Core::parseRecordFormat(QStringLiteral("gif")))) << "读端把坏值认成一档，就是拿错的容器压已经抓完的帧";

        const auto gifRow = combo->findData(QStringLiteral("Gif"));
        ASSERT_NE(gifRow, -1) << "词表里没有 Gif 这一档，设置页选得出却写不进配置";
        combo->setCurrentIndex(gifRow);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        const auto stored   = reopened->stringValue(GyanisScribe::Core::kRecordFormat, QString{});
        EXPECT_EQ(stored, QStringLiteral("Gif"));
        const auto parsed = GyanisScribe::Core::parseRecordFormat(stored);
        ASSERT_TRUE(static_cast<bool>(parsed));
        EXPECT_EQ(*parsed, GyanisScribe::Core::OutputFormat::Gif);
    }

    /**
     * @brief 钉住标注默认线宽/字号这一行与工具栏的起点互指
     * @details 设置页写的键由工具栏在构造时读：两边对不上就是「改了设置、画出来还是老样子」。
     */
    TEST_F(MainWindowFixture, AnnotationStepRowsWriteWhatTheToolbarStartsFrom)
    {
        makeWindow();
        m_window->open(MainWindowPage::Annotation);
        auto *width = qobject_cast<QComboBox *>(controlInCurrentPage("默认线宽"));
        auto *font  = qobject_cast<QComboBox *>(controlInCurrentPage("默认字号"));
        ASSERT_NE(width, nullptr);
        ASSERT_NE(font, nullptr);

        // 序号 2 与 4 按阶梯表算出来：6 像素与 20 号，界面上选的就是这两个值
        width->setCurrentIndex(2);
        font->setCurrentIndex(4);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_EQ(reopened->intValue(GyanisScribe::Core::kAnnotationDefaultWidth, -1), 6);
        EXPECT_EQ(reopened->intValue(GyanisScribe::Core::kAnnotationDefaultFontSize, -1), 20);

        AnnotationToolbar toolbar{*reopened, *m_icons};
        EXPECT_EQ(toolbar.currentWidth(), 6);
        EXPECT_EQ(toolbar.currentFontSize(), 20);
    }

    /**
     * @brief 钉住「没存过时两处显示同一档」
     * @details 设置页与工具栏各有自己的默认档：不一致时用户在设置页看到 2，实际画出来是 4。
     */
    TEST_F(MainWindowFixture, AnnotationDefaultsAgreeWithToolbarWhenNothingIsStored)
    {
        makeWindow();
        m_window->open(MainWindowPage::Annotation);
        const auto *width = qobject_cast<QComboBox *>(controlInCurrentPage("默认线宽"));
        const auto *font  = qobject_cast<QComboBox *>(controlInCurrentPage("默认字号"));
        ASSERT_NE(width, nullptr);
        ASSERT_NE(font, nullptr);

        AnnotationToolbar toolbar{*m_store, *m_icons};
        EXPECT_EQ(width->currentData().toInt(), toolbar.currentWidth());
        EXPECT_EQ(font->currentData().toInt(), toolbar.currentFontSize());
        EXPECT_EQ(toolbar.currentWidth(), GyanisScribe::Gui::kAnnotationWidths[GyanisScribe::Gui::kDefaultAnnotationWidthStep]);
    }

    /**
     * @brief 钉住「阶梯里没有的坏值」在两个入口都回默认档
     * @details 就近取一档会让用户以为存的那档生效了；两处若一处取整、一处回默认，界面上就看不到矛盾，
     *          而画出来的是第三档。
     */
    TEST_F(MainWindowFixture, OffLadderAnnotationWidthFallsBackInBothEntries)
    {
        // 坏值直接写进夹具那份存储：同一个文件同时开两份 QSettings 时，读到的是缓存还是盘上的那份并不可靠
        ASSERT_TRUE(static_cast<bool>(m_store->setValue(GyanisScribe::Core::kAnnotationDefaultWidth, 5)));

        makeWindow();
        m_window->open(MainWindowPage::Annotation);
        const auto *width = qobject_cast<QComboBox *>(controlInCurrentPage("默认线宽"));
        ASSERT_NE(width, nullptr);
        EXPECT_EQ(width->currentData().toInt(), GyanisScribe::Gui::kAnnotationWidths[GyanisScribe::Gui::kDefaultAnnotationWidthStep]);

        AnnotationToolbar toolbar{*m_store, *m_icons};
        EXPECT_EQ(toolbar.currentWidth(), width->currentData().toInt()) << "设置页与工具栏对同一个坏值给出了两档";
        // 坏值要留在配置里让人看得见：界面回落不该顺手把文件改掉
        EXPECT_EQ(m_store->intValue(GyanisScribe::Core::kAnnotationDefaultWidth, -1), 5);
    }

    /**
     * @brief 钉住界面语言这一行写的是 Gui/Theme/Language 词表里的 token
     * @details 存中文标签的话下次启动读不出来（parseAppLanguage 认 zh/en），
     *          语言切换就成了「看着生效、重启回到原样」。
     */
    TEST_F(MainWindowFixture, LanguageRowWritesTheTokenStartupParses)
    {
        makeWindow();
        m_window->open(MainWindowPage::General);
        auto *combo = qobject_cast<QComboBox *>(controlInCurrentPage("界面语言"));
        ASSERT_NE(combo, nullptr);
        combo->setCurrentIndex(1);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        const auto stored   = reopened->stringValue(GyanisScribe::Core::kUiLanguage, QString{});
        EXPECT_EQ(stored, QStringLiteral("en"));
        const auto parsed = GyanisScribe::Gui::parseAppLanguage(stored.toStdString());
        ASSERT_TRUE(static_cast<bool>(parsed));
        EXPECT_EQ(*parsed, AppLanguage::English);
    }

    /**
     * @brief 钉住历史保留策略的两格写进策略读的那两个键，并且 0 这一档在两处都叫「不限」
     * @details 需求第「SettingsDialog」一节点名要能改历史保留策略，而 Core::policyFromSettings 那条
     *          负数提示写着「请在设置的通用页改回来」——这一页没这两格时，那句提示指向一个不存在的地方。
     *          0 的读法也要两处同解：界面上摆个「0」而读端当它是「不限」，用户会以为历史一条都留不住。
     */
    TEST_F(MainWindowFixture, HistoryRetentionRowsWriteWhatPolicyReads)
    {
        makeWindow();
        m_window->open(MainWindowPage::General);
        auto *entries = qobject_cast<QSpinBox *>(controlInCurrentPage("历史记录条数上限"));
        auto *days    = qobject_cast<QSpinBox *>(controlInCurrentPage("历史记录保留天数"));
        ASSERT_NE(entries, nullptr);
        ASSERT_NE(days, nullptr);

        EXPECT_EQ(entries->value(), GyanisScribe::Core::kDefaultMaximumEntries) << "界面默认档要与策略默认档同解";
        EXPECT_EQ(days->value(), GyanisScribe::Core::kDefaultRetentionDays);
        EXPECT_EQ(entries->specialValueText(), QStringLiteral("不限"));
        EXPECT_EQ(days->specialValueText(), QStringLiteral("不限"));
        // 「不限」只在数字框的下限那一格显示：下限不是 0 时用户填不到它，读端那条「0 表示不限」就成空话
        EXPECT_EQ(entries->minimum(), 0);
        EXPECT_EQ(days->minimum(), 0);

        entries->setValue(50);
        days->setValue(0);
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_EQ(reopened->intValue(GyanisScribe::Core::kHistoryMaximumEntries, -1), 50);
        EXPECT_EQ(reopened->intValue(GyanisScribe::Core::kHistoryRetentionDays, -1), 0);
        const auto policy = GyanisScribe::Core::policyFromSettings(*reopened);
        EXPECT_EQ(policy.maximumEntries, 50);
        EXPECT_EQ(policy.retentionDays, 0) << "0 要按「不限」读，而不是「一条都不留」";
    }

    /**
     * @brief 钉住「配置里存的负数」在界面与策略两边给出同一个读数
     * @details 策略把负数按「不限」处理并提示去通用页改；界面若把这格摆成别的读数，
     *          那句提示就永远对不上用户看到的东西。
     */
    TEST_F(MainWindowFixture, NegativeStoredLimitShowsAsUnlimitedOnBothSides)
    {
        ASSERT_TRUE(static_cast<bool>(m_store->setValue(GyanisScribe::Core::kHistoryMaximumEntries, -1)));

        makeWindow();
        m_window->open(MainWindowPage::General);
        const auto *entries = qobject_cast<QSpinBox *>(controlInCurrentPage("历史记录条数上限"));
        ASSERT_NE(entries, nullptr);
        EXPECT_EQ(entries->value(), 0);
        EXPECT_EQ(entries->text().trimmed(), QStringLiteral("不限"));

        const auto policy = GyanisScribe::Core::policyFromSettings(*m_store);
        EXPECT_EQ(policy.maximumEntries, 0) << "界面摆到「不限」而策略读成别的数";
        EXPECT_EQ(m_store->intValue(GyanisScribe::Core::kHistoryMaximumEntries, -999), -1) << "回落不该顺手把文件里的坏值改掉：它要留着让人查得到";
    }

    /**
     * @brief 钉住「导出→导入」真的把值搬回来，并且逐项发出变更通知
     * @details 需求给 Settings 那一节列了「支持配置导入导出」，而这份能力此前零调用方：接口、实现与
     *          SettingsStore 自己的用例都齐，全仓没有一处按过它。接进界面之后要证的不是它会写文件，
     *          而是「导出的那份能回到同一批键，并且订阅配置的模块真的被叫醒」——后半句只有通知判据抓得到。
     */
    TEST_F(MainWindowFixture, ExportThenImportRoundTripWakesTheSubscribers)
    {
        ASSERT_TRUE(static_cast<bool>(m_store->setValue(GyanisScribe::Core::kHistoryMaximumEntries, 77)));
        ASSERT_TRUE(static_cast<bool>(m_store->setValue(GyanisScribe::Core::kOcrLanguage, QStringLiteral("eng"))));
        makeWindow();

        QStringList                                 notified;
        QObject                                     receiver;
        std::optional<GyanisScribe::Gui::ToastKind> kind;
        QString                                     toast;
        QObject::connect(m_store.get(), &GyanisScribe::Core::ISettingsStore::valueChanged, &receiver, [&notified](const QString &key) { notified << key; });
        QObject::connect(m_window.get(), &MainWindow::messageForUser, &receiver,
                         [&toast, &kind](const QString &message, const GyanisScribe::Gui::ToastKind received)
                         {
                             toast = message;
                             kind  = received;
                         });

        const auto packed = QString::fromStdWString((m_directory / "exported.json").wstring());
        m_window->exportSettingsToFile(packed);
        ASSERT_TRUE(QFileInfo::exists(packed)) << "导出没落盘";
        EXPECT_TRUE(notified.isEmpty()) << "导出只是读配置，不该改动任何一项";

        // 先把本地这一项改掉，导入才看得出「值真的回来了」而不是「什么都没动」
        ASSERT_TRUE(static_cast<bool>(m_store->setValue(GyanisScribe::Core::kHistoryMaximumEntries, 1)));
        notified.clear();

        m_window->importSettingsFromFile(packed);
        EXPECT_EQ(m_store->intValue(GyanisScribe::Core::kHistoryMaximumEntries, -1), 77) << "导入没把值搬回来";
        EXPECT_EQ(m_store->stringValue(GyanisScribe::Core::kOcrLanguage, QString{}), QStringLiteral("eng"));
        EXPECT_TRUE(notified.contains(QStringLiteral("History/MaximumEntries"))) << "导入没发变更通知：订阅热键与主题的模块会停在旧值";
        ASSERT_TRUE(kind.has_value()) << "导入没落一条气泡提示";
        EXPECT_EQ(*kind, GyanisScribe::Gui::ToastKind::Success);
        EXPECT_TRUE(toast.contains(QStringLiteral("已导入"))) << toast.toStdString();
        EXPECT_TRUE(toast.contains(QStringLiteral("重启"))) << toast.toStdString() << "提示里要写明哪些改动还要重启";
    }

    /**
     * @brief 钉住「不是本程序导出的那份」会被拒，而且不动已有配置
     * @details 一句「已导入 0 项」与真的失败在界面上长得一样，而后果完全不同：前者会让人觉得备份已生效。
     *          拒绝必须是 Danger 一档、要点名形状问题，且已有的值一格都不许被半份导入改掉。
     */
    TEST_F(MainWindowFixture, ImportRejectsAFileThatIsNotOurExport)
    {
        const auto bogus = QString::fromStdWString((m_directory / "bogus.json").wstring());
        {
            QFile file{bogus};
            ASSERT_TRUE(file.open(QIODevice::WriteOnly));
            file.write("[]"); // 数组而不是对象：不是导出那一份的形状
            file.close();
        }

        ASSERT_TRUE(static_cast<bool>(m_store->setValue(GyanisScribe::Core::kHistoryMaximumEntries, 42)));
        makeWindow();

        QObject                                     receiver;
        std::optional<GyanisScribe::Gui::ToastKind> kind;
        QString                                     toast;
        QObject::connect(m_window.get(), &MainWindow::messageForUser, &receiver,
                         [&toast, &kind](const QString &message, const GyanisScribe::Gui::ToastKind received)
                         {
                             toast = message;
                             kind  = received;
                         });

        m_window->importSettingsFromFile(bogus);
        ASSERT_TRUE(kind.has_value()) << "坏文件走掉了却没给任何提示";
        EXPECT_EQ(*kind, GyanisScribe::Gui::ToastKind::Danger) << toast.toStdString();
        EXPECT_NE(toast.indexOf(QStringLiteral("JSON")), -1) << "拒绝要指名是形状不对：" << toast.toStdString();
        EXPECT_EQ(m_store->intValue(GyanisScribe::Core::kHistoryMaximumEntries, -1), 42) << "被拒的导入动了已有配置";
    }


    /**
     * @brief 钉住开机自启那一格与平台状态同解，且这一格不写配置
     * @details 用例只读不点：点下去会写这台机器的启动项，测试不该改宿主的系统设置。
     *          状态的真源是系统里那条启动项，所以断言取的是平台现读的读数，而不是配置里的某一格。
     */
    TEST_F(MainWindowFixture, AutostartRowMirrorsThePlatformWithoutWriting)
    {
        makeWindow();

        QCheckBox *check = nullptr;
        for (auto *candidate: m_window->findChildren<QCheckBox *>())
        {
            if (candidate->accessibleName() == GyanisScribe::Base::uiText("开机时自动启动"))
            {
                check = candidate;
                break;
            }
        }
        ASSERT_NE(check, nullptr) << "通用页该有开机自启那一格";

        const auto state = m_integration->autostartEnabled();
        if (!state)
        {
            EXPECT_FALSE(check->isEnabled()) << "本平台没有这一能力时不该给点";
            EXPECT_EQ(check->toolTip(), QString::fromStdString(state.error().message)) << "原因要摆进提示里，而不是让用户猜";
            return;
        }
        EXPECT_TRUE(check->isEnabled());
        EXPECT_EQ(check->isChecked(), *state) << "勾的初值要与系统里的启动项一致";
    }


    /**
     * @brief 钉住录制范围与截图完成后的下拉只显示文字，选择与配置数据保持完整
     * @details 项数、标签、可访问名与配置 token 都必须保留；装饰角色不能残留任何位图。
     */
    TEST_F(MainWindowFixture, ChoiceCombosShowIconFreeOptions)
    {
        makeWindow();
        // 设置页按需构建：这两格分属「截图」页与「录屏」页，先真的把两页翻开再找
        m_window->open(MainWindowPage::Capture);
        settleEvents();
        m_window->open(MainWindowPage::Record);
        settleEvents();

        for (const auto &name: {QStringLiteral("录制范围"), QStringLiteral("截图完成后")})
        {
            QComboBox *combo = nullptr;
            for (auto *candidate: m_window->findChildren<QComboBox *>())
            {
                if (candidate->accessibleName() == name)
                {
                    combo = candidate;
                    break;
                }
            }
            ASSERT_NE(combo, nullptr) << name.toStdString() << " 这一条下拉没找到";
            ASSERT_GT(combo->count(), 0) << name.toStdString() << " 下拉里一项都没有";
            EXPECT_EQ(combo->accessibleName(), name);

            for (int index = 0; index < combo->count(); ++index)
            {
                const auto decoration = combo->itemData(index, Qt::DecorationRole);
                EXPECT_TRUE(combo->itemIcon(index).isNull()) << name.toStdString() << " 的第 " << index << " 项仍带图标";
                EXPECT_TRUE(!decoration.isValid() || decoration.value<QIcon>().isNull())
                        << name.toStdString() << " 的第 " << index << " 项仍挂装饰角色";
                EXPECT_FALSE(combo->itemText(index).isEmpty()) << name.toStdString() << " 的第 " << index << " 项没有标签";
                EXPECT_FALSE(combo->itemData(index).toString().isEmpty()) << name.toStdString() << " 的第 " << index << " 项没有配置数据";
            }
        }
    }

    /**
     * @brief 钉住托盘挂的是品牌图，而不是某一枚界面图标
     * @details 离屏平台装不出真托盘，install() 会直接返回；图标的来源仍要能从控制器上核对：
     *          512 只存在于品牌八档里，界面图标阶梯止于 128。
     */
    TEST_F(MainWindowFixture, TrayIconUsesTheBrandMark)
    {
        makeWindow();
        GyanisScribe::App::TrayController tray{*m_icons, *m_theme, *m_store, *m_integration};
        const auto                        icon = tray.trayIcon();
        ASSERT_FALSE(icon.isNull()) << "托盘控制器没有图标";
        EXPECT_TRUE(icon.availableSizes().contains(QSize(512, 512))) << "托盘图标不是品牌入口";
    }

    /**
     * @brief 钉住托盘那两下按各自那一格发出对应动作
     * @details 两档共用一条通路时最容易出现的坏法是「中键跟着左键跑」（读端只认一个键），
     *          所以两档各配一个不同的动作再各按一下：两条信号、两个动作，少一条或串了位都红。
     */
    TEST_F(MainWindowFixture, TrayClickEmitsTheActionEachRoleIsSetTo)
    {
        ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kTrayLeftClick, QStringLiteral("Recognize")).has_value());
        ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kTrayMiddleClick, QStringLiteral("PickColor")).has_value());

        GyanisScribe::App::TrayController          tray{*m_icons, *m_theme, *m_store, *m_integration};
        std::vector<GyanisScribe::App::TrayAction> seen;
        QObject::connect(&tray, &GyanisScribe::App::TrayController::actionRequested, [&seen](const GyanisScribe::App::TrayAction action) { seen.push_back(action); });

        tray.trayClicked(GyanisScribe::App::TrayClickRole::Left);
        tray.trayClicked(GyanisScribe::App::TrayClickRole::Middle);

        ASSERT_EQ(seen.size(), 2U) << "两下各发一条：只发一条说明其中一档是假的";
        EXPECT_EQ(seen[0], GyanisScribe::App::TrayAction::Recognize);
        EXPECT_EQ(seen[1], GyanisScribe::App::TrayAction::PickColor) << "两档串了位：中键读成了左键那一格";
    }

    /**
     * @brief 钉住「什么都不做」与「弹出菜单」两格都不发动作，且后者在菜单没装出来时也不崩
     * @details 哨兵档发得出动作就等于把它读成了某个功能；而这一台机器上的托盘控制器没走过 install()，
     *          菜单还是空的——按到「弹出菜单」时不崩就是这一格的判据（少了那道空指针检查会当场死在这里）。
     */
    TEST_F(MainWindowFixture, TrayClickSentinelsEmitNoActionAndSurviveAnUninstalledMenu)
    {
        ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kTrayLeftClick, QStringLiteral("none")).has_value());
        ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kTrayMiddleClick, QStringLiteral("menu")).has_value());

        GyanisScribe::App::TrayController          tray{*m_icons, *m_theme, *m_store, *m_integration};
        std::vector<GyanisScribe::App::TrayAction> seen;
        QObject::connect(&tray, &GyanisScribe::App::TrayController::actionRequested, [&seen](const GyanisScribe::App::TrayAction action) { seen.push_back(action); });

        tray.trayClicked(GyanisScribe::App::TrayClickRole::Left);
        tray.trayClicked(GyanisScribe::App::TrayClickRole::Middle);
        EXPECT_TRUE(seen.empty()) << "两格哨兵都不该发一个功能出去";
    }

    /**
     * @brief 钉住配坏了的那一下照样按默认档做事，而不是报一句就不动
     * @details 「填坏了」要落回默认并给出原因；只报不做的形状最难查——用户看到的是「我配了，也报错了，可它什么都不干」。
     */
    TEST_F(MainWindowFixture, TrayClickWithABadValueStillRunsTheDefaultAction)
    {
        ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kTrayLeftClick, QStringLiteral("Screenshot")).has_value());

        GyanisScribe::App::TrayController          tray{*m_icons, *m_theme, *m_store, *m_integration};
        std::vector<GyanisScribe::App::TrayAction> seen;
        QObject::connect(&tray, &GyanisScribe::App::TrayController::actionRequested, [&seen](const GyanisScribe::App::TrayAction action) { seen.push_back(action); });

        tray.trayClicked(GyanisScribe::App::TrayClickRole::Left);
        ASSERT_EQ(seen.size(), 1U) << "填坏了也要按回落的那一档做事";
        EXPECT_EQ(seen[0], GyanisScribe::App::TrayAction::CaptureRegion) << "回落的必须是左键这一档的默认";
    }

    /**
     * @brief 钉住通用页那两行摆的是标记而不是界面名，且各写各的键
     * @details 存中文标签的话下一次托盘读不出来（词表认的是 none/menu/动作标记），
     *          而读不出只表现成「我明明选了识别文字，按下去还是截图」；两行共用一个键则拨一处改两处。
     */
    TEST_F(MainWindowFixture, TrayClickRowsOnTheGeneralPageWriteTheTokens)
    {
        makeWindow();
        m_window->open(MainWindowPage::General);

        struct Row
        {
            const char      *controlName;
            std::string_view key;
            std::string_view defaultToken;
        };
        const std::vector<Row> rows{
                Row{"左键单击", GyanisScribe::Core::kTrayLeftClick, "CaptureRegion"},
                Row{"中键单击", GyanisScribe::Core::kTrayMiddleClick, "TogglePinsVisible"},
        };

        const auto choices = GyanisScribe::App::trayClickChoices(m_capabilities);
        ASSERT_GE(choices.size(), 3U);
        for (const auto &row: rows)
        {
            auto *combo = qobject_cast<QComboBox *>(controlInCurrentPage(row.controlName));
            ASSERT_NE(combo, nullptr) << std::string{row.controlName};
            ASSERT_EQ(combo->count(), static_cast<int>(choices.size())) << "下拉项数与清单不同解";

            const auto expected = static_cast<int>(std::ranges::find(choices, row.defaultToken, &GyanisScribe::App::TrayClickChoice::token) - choices.begin());
            EXPECT_EQ(combo->currentIndex(), expected) << "配置里没填时显示的那一档，必须就是托盘读端回落的那一档";

            // 摆到清单第一格（什么都不做）：写进去的必须是标记，界面名一个字都不能进配置
            combo->setCurrentIndex(0);
        }
        closeWindowAndFlush();

        const auto reopened = makeStore();
        EXPECT_EQ(reopened->stringValue(rows[0].key, QStringLiteral("?")), QStringLiteral("none")) << "存的必须是标记，不是界面上那四个字";
        EXPECT_EQ(reopened->stringValue(rows[1].key, QStringLiteral("?")), QStringLiteral("none")) << "两行共用了一个键：拨一处改两处";
    }

    /** 固定动作直接是热键框，复合动作由容器包住；查找只看这一行的字段子树。 */
    GyanisScribe::Gui::HotkeyEdit *shortcutEditor(QWidget *field)
    {
        return qobject_cast<GyanisScribe::Gui::HotkeyEdit *>(field) != nullptr ? qobject_cast<GyanisScribe::Gui::HotkeyEdit *>(field) : (field != nullptr ? field->findChild<GyanisScribe::Gui::HotkeyEdit *>() : nullptr);
    }
    QPushButton *shortcutButton(QWidget *field)
    {
        return field != nullptr ? field->findChild<QPushButton *>() : nullptr;
    }
/**
 * @brief 快捷键页只显示一套动作行、分组与既有绑定；可另行绑定项仍享有原名称和说明
 * @details 不能靠禁用行或删按钮取绿：每行仍指向自己的配置键，默认组合仍由原表决定。
 */
TEST_F(MainWindowFixture, HotkeyRowsKeepTheirBindingsTitlesAndSections)
{
    using GyanisScribe::Gui::HotkeyEdit;
    using GyanisScribe::Gui::HotkeyEditScope;
    using GyanisScribe::Gui::SettingsRow;
    using GyanisScribe::Gui::SettingsRowPlacement;
    using GyanisScribe::Gui::SettingsSection;
    makeWindow();
    m_window->open(MainWindowPage::Hotkey);
    settleEvents();
    auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(page, nullptr);
    const auto sections = page->sections();
    ASSERT_EQ(sections.size(), 2);
    EXPECT_EQ(sections[0]->title(), GyanisScribe::Base::uiText("全局快捷键"));
    EXPECT_EQ(sections[1]->title(), GyanisScribe::Base::uiText("应用内快捷键"));
    EXPECT_TRUE(sections[0]->titleLabel()->isVisible());
    EXPECT_TRUE(sections[1]->titleLabel()->isVisible());
    constexpr std::array<GyanisScribe::Core::HotkeyAction, 12> managed{
            GyanisScribe::Core::HotkeyAction::Capture, GyanisScribe::Core::HotkeyAction::Record,
            GyanisScribe::Core::HotkeyAction::Ocr, GyanisScribe::Core::HotkeyAction::Pick,
            GyanisScribe::Core::HotkeyAction::CaptureLong, GyanisScribe::Core::HotkeyAction::SceneClear,
            GyanisScribe::Core::HotkeyAction::QuickSave, GyanisScribe::Core::HotkeyAction::TogglePins,
            GyanisScribe::Core::HotkeyAction::NextPinGroup, GyanisScribe::Core::HotkeyAction::Rewind,
            GyanisScribe::Core::HotkeyAction::Steps, GyanisScribe::Core::HotkeyAction::PickElement};
    const auto &fixed = GyanisScribe::App::bindableActions();
    const auto &inApp = GyanisScribe::Gui::appShortcutEntries();
    ASSERT_EQ(sections[0]->rows().size(), static_cast<qsizetype>(managed.size() + fixed.size() + 1));
    ASSERT_EQ(sections[1]->rows(true).size(), static_cast<qsizetype>(inApp.size()));
    std::set<std::string> boundKeys;
    std::set<QString> boundTitles;
    constexpr std::array<std::string_view, 12> managedKeys{
            GyanisScribe::Core::kHotkeyCapture, GyanisScribe::Core::kHotkeyRecord, GyanisScribe::Core::kHotkeyOcr,
            GyanisScribe::Core::kHotkeyPick, GyanisScribe::Core::kHotkeyCaptureLong, GyanisScribe::Core::kHotkeySceneClear,
            GyanisScribe::Core::kHotkeyQuickSave, GyanisScribe::Core::kHotkeyTogglePins, GyanisScribe::Core::kHotkeyNextPinGroup,
            GyanisScribe::Core::kHotkeyRewind, GyanisScribe::Core::kHotkeySteps, GyanisScribe::Core::kHotkeyPickElement};
    constexpr std::array<std::string_view, 12> managedDefaults{
            "Ctrl+Alt+A", "Ctrl+Alt+R", "Ctrl+Alt+O", "Ctrl+Alt+P", "Ctrl+Alt+L", "Ctrl+Alt+X",
            "Ctrl+Alt+S", "Ctrl+Alt+H", "Ctrl+Alt+G", "Ctrl+Alt+Z", "Ctrl+Alt+T", "Ctrl+Alt+E"};
    for (const auto &action: managed)
    {
        const auto index = &action - managed.data();
        const auto key = std::string{managedKeys[static_cast<std::size_t>(index)]};
        const auto title = GyanisScribe::App::hotkeyActionLabel(action);
        const auto defaultValue = QString::fromLatin1(managedDefaults[static_cast<std::size_t>(index)].data(), static_cast<qsizetype>(managedDefaults[static_cast<std::size_t>(index)].size()));
        EXPECT_EQ(defaultValue, GyanisScribe::Core::HotkeyManager::defaultCombinationTextForSettingsKey(key));
        auto *row = sections[0]->rows()[index];
        ASSERT_NE(row, nullptr);
        EXPECT_EQ(row->titleLabel()->text(), title);
        EXPECT_TRUE(row->descriptionLabel()->isHidden()) << title.toStdString();
        auto *edit = shortcutEditor(row->field());
        ASSERT_NE(edit, nullptr) << title.toStdString();
        EXPECT_EQ(edit->boundKey(), std::string_view{key});
        ASSERT_NE(edit->findChild<QLabel *>(QStringLiteral("hotkeyDisplay")), nullptr);
        EXPECT_EQ(edit->findChild<QLabel *>(QStringLiteral("hotkeyDisplay"))->text(), defaultValue) << title.toStdString();
        EXPECT_EQ(edit->accessibleName(), title);
        EXPECT_FALSE(edit->accessibleName().contains(QStringLiteral("的全局快捷键")));
        EXPECT_EQ(shortcutButton(row->field()), nullptr) << "固定动作只保留热键输入框，原界面没有清除按钮";
        EXPECT_TRUE(boundKeys.insert(std::string{key}).second);
        EXPECT_TRUE(boundTitles.insert(title).second);
    }
    for (qsizetype index = 0; index < static_cast<qsizetype>(fixed.size()); ++index)
    {
        const auto &entry = fixed[static_cast<std::size_t>(index)];
        const auto label = GyanisScribe::App::bindableActionLabel(entry.action);
        auto *row = sections[0]->rows()[static_cast<qsizetype>(managed.size()) + index];
        ASSERT_NE(row, nullptr);
        EXPECT_EQ(row->titleLabel()->text(), label);
        EXPECT_TRUE(row->descriptionLabel()->isHidden()) << label.toStdString();
        auto *edit = shortcutEditor(row->field());
        ASSERT_NE(edit, nullptr);
        EXPECT_EQ(edit->boundKey(), GyanisScribe::App::customHotkeyKey(entry.token).toStdString());
        EXPECT_EQ(edit->findChild<QLabel *>(QStringLiteral("hotkeyDisplay"))->text(), QString{});
        EXPECT_EQ(edit->accessibleName(), label);
        const QString displayName = label;
        EXPECT_TRUE(boundTitles.insert(displayName).second);
        EXPECT_TRUE(boundKeys.insert(std::string{edit->boundKey()}).second);
    }
    auto *row = sections[0]->rows().back();
    EXPECT_EQ(row->titleLabel()->text(), GyanisScribe::Base::uiText("允许单键作为全局热键"));
    EXPECT_FALSE(row->descriptionLabel()->isHidden());
    EXPECT_EQ(row->titleLabel()->buddy(), row->field());
    auto *simple = qobject_cast<QCheckBox *>(row->field());
    ASSERT_NE(simple, nullptr);
    EXPECT_TRUE(simple->text().isEmpty());
    EXPECT_EQ(simple->accessibleName(), row->titleLabel()->text());
    std::set<std::string> families;
    for (const auto &entry: inApp)
    {
        const auto family = GyanisScribe::Gui::appShortcutFamilyName(entry.token);
        ASSERT_FALSE(family.empty());
        families.insert(std::string{family});
    }
    ASSERT_EQ(families.size(), 3U);
    for (const auto &entry: inApp)
    {
        const auto label = GyanisScribe::Base::uiText(entry.label);
        const auto key = GyanisScribe::Gui::appShortcutKey(entry.token).toStdString();
        const auto family = GyanisScribe::Gui::appShortcutFamilyName(entry.token);
        const auto defaultKey = QString::fromUtf8(entry.defaultKey.data(), static_cast<int>(entry.defaultKey.size()));
        QWidget *target = nullptr;
        for (SettingsRow *candidate: sections[1]->rows(true))
        {
            auto *candidateEdit = shortcutEditor(candidate->field());
            if (candidateEdit != nullptr && candidateEdit->boundKey() == key)
            {
                EXPECT_EQ(target, nullptr) << "同一动作不能出现两行";
                target = candidate;
                break;
            }
        }
        ASSERT_NE(target, nullptr) << std::string{entry.token};
        auto *editRow = qobject_cast<SettingsRow *>(target);
        ASSERT_NE(editRow, nullptr);
        EXPECT_EQ(editRow->titleLabel()->text(), label);
        EXPECT_TRUE(editRow->descriptionLabel()->isHidden());
        auto *edit = shortcutEditor(editRow->field());
        ASSERT_NE(edit, nullptr);
        EXPECT_EQ(edit->accessibleName(), label);
        const auto display = edit->findChild<QLabel *>(QStringLiteral("hotkeyDisplay"));
        ASSERT_NE(display, nullptr);
        EXPECT_EQ(display->text(), defaultKey);
        auto *subsection = qobject_cast<SettingsSection *>(editRow->parentWidget());
        ASSERT_NE(subsection, nullptr);
        EXPECT_EQ(subsection->title(), GyanisScribe::Base::uiText(family));
        EXPECT_EQ(subsection->titleLabel()->accessibleName(), GyanisScribe::Base::uiText("应用内快捷键的分组标题"));
        EXPECT_NE(subsection, sections[1]) << "动作族必须另有子节标题，不能平铺在总组里";
        EXPECT_TRUE(boundKeys.insert(key).second);
    }
    EXPECT_EQ(sections[1]->rows(false).size(), 0);
    EXPECT_TRUE(boundTitles.size() > managed.size());
}
/**
 * @brief 默认宽与最小宽下动作行的输入框、按钮右缘对齐且依靠折行让出文本空间
 * @details 只比较同行位置并允许标题折到下面，禁止把按钮压窄或让它越出行内宽度。
 */
TEST_F(MainWindowFixture, ShortcutRowsAlignFieldsAndReflowInsideTheCompactWidth)
{
    using GyanisScribe::Gui::HotkeyEdit;
    using GyanisScribe::Gui::SettingsRow;
    makeWindow();
    m_window->open(MainWindowPage::Hotkey);
    settleEvents();
    auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(page, nullptr);
    const auto rows = page->sections()[0]->rows();
    const auto inApp = page->sections()[1]->rows(true);
    ASSERT_GT(rows.size(), 0);
    ASSERT_GT(inApp.size(), 0);
    auto inspectRows = [this, page](const QList<SettingsRow *> &which) {
        auto *scroll = page->scrollArea();
        EXPECT_EQ(scroll->horizontalScrollBar()->maximum(), 0);
        EXPECT_LE(page->contentWidget()->width(), scroll->viewport()->width());
        int right = -1;
        int rowsInspected = 0;
        for (SettingsRow *row: which)
        {
            if (!row->isVisible() || qobject_cast<QCheckBox *>(row->field()) != nullptr)
            {
                continue;
            }
            ++rowsInspected;
            auto *field = row->field();
            auto *edit = shortcutEditor(field);
            auto *button = shortcutButton(field);
            auto *title = row->titleLabel();
            ASSERT_NE(edit, nullptr);
            ASSERT_NE(title, nullptr);
            EXPECT_EQ(button != nullptr, edit->boundKey().starts_with("Hotkey/Custom/") || edit->boundKey().starts_with("Ui/Shortcut/")) << edit->boundKey();
            const QRect editRect{edit->mapTo(row, QPoint{0, 0}), edit->size()};
            const QRect buttonRect = button != nullptr ? QRect{button->mapTo(row, QPoint{0, 0}), button->size()} : QRect{};
            const QRect titleRect{title->mapTo(row, QPoint{0, 0}), title->size()};
            const QRect fieldRect{field->mapTo(row, QPoint{0, 0}), field->size()};
            const QRect rowRect{QPoint{0, 0}, row->size()};
            const QByteArray context = title->text().toUtf8();
            EXPECT_TRUE(rowRect.contains(titleRect)) << context.toStdString();
            EXPECT_TRUE(rowRect.contains(editRect)) << context.toStdString();
            EXPECT_FALSE(titleRect.intersects(editRect)) << context.toStdString();
            EXPECT_GE(editRect.left(), fieldRect.left()) << context.toStdString();
            EXPECT_LE(editRect.right(), fieldRect.right()) << context.toStdString();
            EXPECT_GE(editRect.width(), GyanisScribe::Gui::kFieldMaximumWidth) << context.toStdString();
            if (button != nullptr)
            {
                EXPECT_TRUE(rowRect.contains(buttonRect)) << context.toStdString();
                EXPECT_FALSE(titleRect.intersects(buttonRect)) << context.toStdString();
                EXPECT_FALSE(editRect.intersects(buttonRect)) << context.toStdString();
                EXPECT_LE(buttonRect.right(), fieldRect.right()) << context.toStdString();
                EXPECT_GE(buttonRect.width(), GyanisScribe::Gui::kFieldButtonWidth) << context.toStdString();
                EXPECT_GE(buttonRect.height(), editRect.height() - 12) << context.toStdString();
            }
            EXPECT_GT(title->fontMetrics().horizontalAdvance(title->text()), 0);
            EXPECT_TRUE(row->descriptionLabel()->isHidden());
            if (right < 0)
            {
                right = fieldRect.right();
            }
            EXPECT_EQ(fieldRect.right(), right) << context.toStdString();
            rowsInspected += 0;
        }
        EXPECT_GT(rowsInspected, 0);
    };
    inspectRows(rows);
    inspectRows(inApp);
    m_window->resize(860, 560);
    settleEvents();
    ASSERT_EQ(m_window->width(), 860);
    inspectRows(rows);
    inspectRows(inApp);
    auto *longRow = rows[0];
    const auto originalText = longRow->titleLabel()->text();
    longRow->titleLabel()->setText(GyanisScribe::Base::uiText("允许单键作为全局热键时的截图操作与说明保留完整并且不会挤压右侧控件"));
    settleEvents();
    auto *foldedEdit = shortcutEditor(longRow->field());
    ASSERT_NE(foldedEdit, nullptr);
    EXPECT_GT(foldedEdit->mapTo(longRow, QPoint{0, 0}).y(), longRow->titleLabel()->mapTo(longRow, QPoint{0, 0}).y());
    EXPECT_GE(longRow->titleLabel()->geometry().bottom(), longRow->descriptionLabel()->mapTo(longRow, QPoint{0, 0}).y() - 1);
    EXPECT_FALSE(longRow->titleLabel()->geometry().intersects(foldedEdit->geometry()));
    longRow->titleLabel()->setText(originalText);
    settleEvents();
}
/**
 * @brief 能力关闭时保留全局行和灰态，允许应用内动作仍能改并实际从空白绑定恢复默认
 */
TEST_F(MainWindowFixture, DisabledGlobalShortcutsKeepReadableRowsAndLocalActionsStillReset)
{
    using GyanisScribe::Gui::HotkeyEdit;
    using GyanisScribe::Gui::SettingsRow;
    using GyanisScribe::Core::HotkeyCombination;
    using GyanisScribe::Gui::HotkeyEditScope;
    makeWindow(false);
    m_window->open(MainWindowPage::Hotkey);
    settleEvents();
    auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(page, nullptr);
    EXPECT_TRUE(page->introLabel()->text().contains(GyanisScribe::Base::uiText("当前平台不提供全局快捷键注册接口")));
    EXPECT_GT(page->introLabel()->height(), 0);
    EXPECT_EQ(page->scrollArea()->horizontalScrollBar()->maximum(), 0);
    auto *global = page->sections()[0];
    auto *local = page->sections()[1];
    auto *simple = qobject_cast<QCheckBox *>(global->rows().back()->field());
    ASSERT_NE(simple, nullptr);
    EXPECT_FALSE(simple->isEnabled());
    for (SettingsRow *row: global->rows())
    {
        if (row->field() == simple)
        {
            continue;
        }
        auto *edit = shortcutEditor(row->field());
        ASSERT_NE(edit, nullptr);
        EXPECT_FALSE(edit->isEnabled()) << edit->accessibleName().toStdString();
        if (auto *button = shortcutButton(row->field()); button != nullptr)
        {
            EXPECT_FALSE(button->isEnabled()) << edit->accessibleName().toStdString();
        }
    }
    GyanisScribe::Gui::HotkeyEdit *pen = nullptr;
    for (SettingsRow *row: local->rows(true))
    {
        auto *edit = shortcutEditor(row->field());
        ASSERT_NE(edit, nullptr);
        EXPECT_TRUE(edit->isEnabled()) << edit->accessibleName().toStdString();
        auto *button = shortcutButton(row->field());
        ASSERT_NE(button, nullptr);
        EXPECT_TRUE(button->isEnabled()) << edit->accessibleName().toStdString();
        if (edit->boundKey() == "Ui/Shortcut/Annotation/Pen")
        {
            pen = edit;
        }
    }
    ASSERT_NE(pen, nullptr);
    const auto key = QString::fromStdString(std::string{pen->boundKey()});
    const auto *penEntry = GyanisScribe::Gui::appShortcutEntry("Annotation/Pen");
    ASSERT_NE(penEntry, nullptr);
    const auto defaultText = QString::fromUtf8(penEntry->defaultKey.data(), static_cast<int>(penEntry->defaultKey.size()));
    ASSERT_EQ(GyanisScribe::Gui::appShortcutText(*m_store, *penEntry), defaultText);
    QSignalSpy changed{m_store.get(), &GyanisScribe::Core::ISettingsStore::valueChanged};
    ASSERT_TRUE(changed.isValid());
    ASSERT_TRUE(pen->applyCombination(HotkeyCombination{Qt::NoModifier, Qt::Key_K}).has_value());
    auto *display = pen->findChild<QLabel *>(QStringLiteral("hotkeyDisplay"));
    ASSERT_NE(display, nullptr);
    EXPECT_EQ(display->text(), QStringLiteral("K"));
    EXPECT_EQ(GyanisScribe::Gui::appShortcutText(*m_store, *GyanisScribe::Gui::appShortcutEntry("Annotation/Pen")), QStringLiteral("K"));
    EXPECT_EQ(m_store->stringValue(key.toStdString(), QString{}), QStringLiteral("K"));
    auto *reset = shortcutButton(pen->parentWidget());
    ASSERT_NE(reset, nullptr);
    QTest::mouseClick(reset, Qt::LeftButton);
    settleEvents();
    EXPECT_EQ(display->text(), defaultText);
    EXPECT_EQ(GyanisScribe::Gui::appShortcutText(*m_store, *penEntry), defaultText);
    EXPECT_FALSE(m_store->allKeys().contains(key))<< "恢复默认要删掉自定义项而不是留下空串";
    EXPECT_GE(changed.count(), 2) << "改键与恢复默认都要通知现有消费者";
    EXPECT_EQ(changed.last().at(0).toString(), key);
    ASSERT_TRUE(m_theme->setTheme(GyanisScribe::Gui::ThemeKind::Dark).has_value());
    settleEvents();
    EXPECT_TRUE(pen->isEnabled());
    EXPECT_FALSE(simple->isEnabled());
    EXPECT_EQ(display->text(), defaultText);
    ASSERT_TRUE(m_theme->setTheme(GyanisScribe::Gui::ThemeKind::Light).has_value());
    settleEvents();
    EXPECT_EQ(pen->findChild<QLabel *>(QStringLiteral("hotkeyDisplay"))->text(), defaultText);
}
/**
 * @brief 真实按钮清空可选全局绑定会发配置信号、更新展示并可重新绑定；其余行与配置保持不动
 */
TEST_F(MainWindowFixture, ClearingOptionalGlobalBindingUpdatesSignalsAndRegistryInput)
{
    using GyanisScribe::Gui::HotkeyEdit;
    using GyanisScribe::Core::HotkeyCombination;
    makeWindow();
    m_window->open(MainWindowPage::Hotkey);
    settleEvents();
    auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(page, nullptr);
    auto *scoped = page->sections()[0];
    QSignalSpy changed{m_store.get(), &GyanisScribe::Core::ISettingsStore::valueChanged};
    ASSERT_TRUE(changed.isValid());
    int checked = 0;
    for (auto *row: scoped->rows())
    {
        auto *edit = shortcutEditor(row->field());
        if (edit == nullptr || !edit->boundKey().starts_with("Hotkey/Custom/"))
        {
            continue;
        }
        ++checked;
        const auto key = QString::fromStdString(std::string{edit->boundKey()});
        ASSERT_TRUE(edit->applyCombination(HotkeyCombination{Qt::ControlModifier | Qt::AltModifier, Qt::Key_F2}).has_value());
        auto *display = edit->findChild<QLabel *>(QStringLiteral("hotkeyDisplay"));
        ASSERT_NE(display, nullptr);
        auto *button = shortcutButton(row->field());
        ASSERT_NE(button, nullptr);
        EXPECT_EQ(button->text(), GyanisScribe::Base::uiText("取消绑定"));
        EXPECT_EQ(button->accessibleName(), GyanisScribe::Base::uiText("取消 %1 的绑定").arg(edit->accessibleName()));
        ASSERT_TRUE(changed.isValid());
        changed.clear();
        QTest::mouseClick(button, Qt::LeftButton);
        settleEvents();
        EXPECT_EQ(changed.count(), 1) << key.toStdString();
        EXPECT_EQ(changed.last().at(0).toString(), key);
        EXPECT_TRUE(display->text().isEmpty()) << key.toStdString();
        EXPECT_FALSE(m_store->allKeys().contains(key)) << key.toStdString();
        const auto token = QString{key}.mid(QStringLiteral("Hotkey/Custom/").size());
        const auto collected = GyanisScribe::App::collectCustomBindings(*m_store);
        EXPECT_EQ(std::ranges::find(collected, token, &GyanisScribe::Core::CustomHotkeyBinding::token), collected.end()) << key.toStdString();
        EXPECT_TRUE(edit->isEnabled());
    }
    EXPECT_GE(checked, 1);
    if (checked > 0)
    {
        EXPECT_TRUE(GyanisScribe::App::collectCustomBindings(*m_store).empty());
    }
}
/**
 * @brief 召回可选全局键也会更新配置解析，其他页的空展示不被误认为缺少已选动作
 */
TEST_F(MainWindowFixture, ShortcutRowsKeepAdvancedLongTitleReadable)
{
    using GyanisScribe::Gui::HotkeyEdit;
    makeWindow();
    m_window->open(MainWindowPage::Hotkey);
    settleEvents();
    auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(page, nullptr);
    auto *scroll = page->scrollArea();
    auto *last = page->sections()[1]->rows(true).back();
    auto *edit = shortcutEditor(last->field());
    ASSERT_NE(edit, nullptr);
    ASSERT_TRUE(m_window->width() >= 1180);
    const QPoint top = edit->mapTo(scroll->viewport(), QPoint{0, 0});
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
    settleEvents();
    const QRect visibleRect{edit->mapTo(scroll->viewport(), QPoint{0, 0}), edit->size()};
    EXPECT_LT(edit->mapTo(scroll->viewport(), QPoint{0, 0}).y(), top.y());
    EXPECT_TRUE(scroll->viewport()->rect().intersects(visibleRect)) << "最后一行无法滚到视口内";
    EXPECT_GT(page->titleLabel()->mapTo(page, QPoint{0, 0}).y(), 0);
    const int headerY = page->titleLabel()->mapTo(page, QPoint{0, 0}).y();
    const auto *title = page->titleLabel();
    ASSERT_TRUE(m_theme->setTheme(GyanisScribe::Gui::ThemeKind::Dark).has_value());
    settleEvents();
    EXPECT_EQ(currentPage(), page);
    EXPECT_EQ(page->titleLabel(), title);
    EXPECT_EQ(title->mapTo(page, QPoint{0, 0}).y(), headerY);
    EXPECT_GT(scroll->verticalScrollBar()->value(), 0);
    EXPECT_TRUE(scroll->viewport()->rect().intersects(QRect{edit->mapTo(scroll->viewport(), QPoint{0, 0}), edit->size()}));
    ASSERT_TRUE(m_theme->setTheme(GyanisScribe::Gui::ThemeKind::Light).has_value());
    settleEvents();
}

/**
 * @brief 200% 行文字仍给热键与按钮独立位置；滚动后固定页头不动，换主题不重建动作行
 */
TEST_F(MainWindowFixture, ShortcutRowsKeepFullTextAtLargeTypeAndStillScrollToTheEnd)
{
    using GyanisScribe::Gui::HotkeyEdit;
    using GyanisScribe::Gui::SettingsRow;
    makeWindow();
    m_window->open(MainWindowPage::Hotkey);
    settleEvents();
    auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(page, nullptr);
    auto *scroll = page->scrollArea();
    auto *heading = page->titleLabel();
    const int headerY = heading->mapTo(page, QPoint{0, 0}).y();
    auto *firstRow = page->sections()[0]->rows().first();
    auto *firstEdit = shortcutEditor(firstRow->field());
    ASSERT_NE(firstEdit, nullptr);
    auto *lastRow = page->sections()[1]->rows(true).back();
    auto *lastField = lastRow->field();
    auto *lastEdit = shortcutEditor(lastField);
    ASSERT_NE(lastEdit, nullptr);
    for (SettingsRow *row: page->sections()[0]->rows() + page->sections()[1]->rows(true))
    {
        auto *title = row->titleLabel();
        const auto pointSize = title->font().pointSize();
        ASSERT_GT(pointSize, 0);
        QFont big = title->font();
        big.setPointSize(pointSize * 2);
        title->setFont(big);
        auto *desc = row->descriptionLabel();
        if (!desc->isHidden())
        {
            QFont hintFont = desc->font();
            hintFont.setPointSize(hintFont.pointSize() * 2);
            desc->setFont(hintFont);
        }
    }
    for (int turn = 0; turn < 3; ++turn)
    {
        settleEvents();
    }
    for (SettingsRow *row: page->sections()[0]->rows() + page->sections()[1]->rows(true))
    {
        auto *title = row->titleLabel();
        auto *field = row->field();
        if (qobject_cast<QCheckBox *>(field) != nullptr)
        {
            continue;
        }
        auto *edit = shortcutEditor(field);
        ASSERT_NE(edit, nullptr);
        const QRect textRect{title->mapTo(row, QPoint{0, 0}), title->size()};
        const QRect fieldRect{field->mapTo(row, QPoint{0, 0}), field->size()};
        const QRect rowRect{QPoint{0, 0}, row->size()};
        const QByteArray context = title->text().toUtf8();
        EXPECT_TRUE(rowRect.contains(textRect)) << context.toStdString();
        EXPECT_TRUE(rowRect.contains(fieldRect)) << context.toStdString() << " row=" << rowRect.x() << "," << rowRect.y() << " " << rowRect.width() << "x" << rowRect.height() << " field=" << fieldRect.x() << "," << fieldRect.y() << " " << fieldRect.width() << "x" << fieldRect.height() << " font=" << title->font().pointSizeF();
        EXPECT_FALSE(textRect.intersects(fieldRect)) << context.toStdString();
        EXPECT_GE(title->height(), title->fontMetrics().lineSpacing()) << context.toStdString();
        auto *button = shortcutButton(field);
        if (button != nullptr)
        {
            const QRect buttonRect{button->mapTo(row, QPoint{0, 0}), button->size()};
            EXPECT_TRUE(rowRect.contains(buttonRect)) << context.toStdString();
        }
    }
    EXPECT_EQ(scroll->horizontalScrollBar()->maximum(), 0);
    ASSERT_GT(scroll->verticalScrollBar()->maximum(), 0);
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
    settleEvents();
    const QRect lastRect{lastEdit->mapTo(scroll->viewport(), QPoint{0, 0}), lastEdit->size()};
    EXPECT_TRUE(scroll->viewport()->rect().intersects(lastRect)) << "最后一行没滚到可见范围";
    EXPECT_EQ(heading->mapTo(page, QPoint{0, 0}).y(), headerY);
    ASSERT_TRUE(m_theme->setTheme(GyanisScribe::Gui::ThemeKind::Dark).has_value());
    settleEvents();
    EXPECT_EQ(currentPage(), page);
    EXPECT_EQ(page->titleLabel(), heading);
    EXPECT_EQ(heading->mapTo(page, QPoint{0, 0}).y(), headerY);
    EXPECT_EQ(firstRow->field(), firstEdit);
    EXPECT_EQ(page->sections()[1]->rows(true).back()->field(), lastField);
    EXPECT_EQ(shortcutEditor(lastField), lastEdit);
    EXPECT_GT(firstRow->titleLabel()->font().pointSize(), 0);
    ASSERT_TRUE(m_theme->setTheme(GyanisScribe::Gui::ThemeKind::Light).has_value());
    settleEvents();
}

/**
 * @brief 通用与截图页在最小窗口、200% 行文字下折行增高，字段仍留在行内且能滚到底
 * @details 字号直接改在真实行标题与说明上，布局必须自行重排而不重建控件；
 *          最小窗口给出最窄正文，任何标题或说明都不能被裁掉最后几行。
 */
TEST_F(MainWindowFixture, GeneralAndCaptureRowsKeepFullTextAtLargeTypeAndStillScroll)
{
    using GyanisScribe::Gui::SettingsRow;
    makeWindow();
    m_window->resize(m_window->minimumWidth(), m_window->minimumHeight());
    for (const auto pageId: {MainWindowPage::General, MainWindowPage::Capture})
    {
        m_window->open(pageId);
        settleEvents();
        auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
        ASSERT_NE(page, nullptr);
        auto *scroll = page->scrollArea();
        auto *heading = page->titleLabel();
        auto *intro = page->introLabel();
        ASSERT_NE(scroll, nullptr);
        ASSERT_NE(heading, nullptr);
        ASSERT_NE(intro, nullptr);
        const int headerY = heading->mapTo(page, QPoint(0, 0)).y();
        QList<SettingsRow *> rows;
        for (auto *section: page->sections())
        {
            rows.append(section->rows(true));
        }
        ASSERT_GT(rows.size(), 5) << static_cast<int>(pageId);
        const auto enlarge = [](QFont font)
        {
            const qreal pointSize = font.pointSizeF();
            if (pointSize > 0)
            {
                font.setPointSizeF(pointSize * 2.0);
            }
            return font;
        };
        ASSERT_FALSE(intro->text().isEmpty());
        intro->setFont(enlarge(intro->font()));
        for (SettingsRow *row: rows)
        {
            auto *title = row->titleLabel();
            auto *description = row->descriptionLabel();
            ASSERT_NE(title, nullptr);
            ASSERT_NE(description, nullptr);
            title->setFont(enlarge(title->font()));
            if (!description->isHidden())
            {
                description->setFont(enlarge(description->font()));
            }
        }
        for (int turn = 0; turn < 3; ++turn)
        {
            settleEvents();
        }
        int wrappedLabels = 0;
        EXPECT_TRUE(intro->wordWrap());
        EXPECT_GE(intro->height(), intro->heightForWidth(intro->width())) << static_cast<int>(pageId) << " 页说明放大后末行被裁掉";
        if (intro->height() >= intro->fontMetrics().lineSpacing() * 2)
        {
            ++wrappedLabels;
        }
        for (SettingsRow *row: rows)
        {
            auto *title = row->titleLabel();
            auto *description = row->descriptionLabel();
            auto *field = row->field();
            ASSERT_NE(field, nullptr);
            const QRect rowRect{QPoint(0, 0), row->size()};
            const QRect titleRect{title->mapTo(row, QPoint(0, 0)), title->size()};
            const QRect descriptionRect{description->mapTo(row, QPoint(0, 0)), description->size()};
            const QRect fieldRect{field->mapTo(row, QPoint(0, 0)), field->size()};
            const QByteArray context = title->text().toUtf8();
            EXPECT_GT(title->font().pointSizeF(), static_cast<qreal>(GyanisScribe::Gui::kTextRolePointSizeBody) * 1.9)
                    << context.toStdString();
            EXPECT_TRUE(rowRect.contains(titleRect)) << context.toStdString();
            EXPECT_TRUE(rowRect.contains(fieldRect)) << context.toStdString();
            EXPECT_GE(title->height(), title->heightForWidth(title->width())) << context.toStdString();
            if (title->height() >= title->fontMetrics().lineSpacing() * 2)
            {
                ++wrappedLabels;
            }
            EXPECT_FALSE(titleRect.intersects(fieldRect)) << context.toStdString();
            if (!description->isHidden() && !description->text().isEmpty())
            {
                EXPECT_TRUE(rowRect.contains(descriptionRect)) << context.toStdString();
                EXPECT_GE(description->height(), description->heightForWidth(description->width())) << context.toStdString();
                EXPECT_GE(descriptionRect.top(), titleRect.bottom() + 1) << context.toStdString();
                EXPECT_FALSE(descriptionRect.intersects(fieldRect)) << context.toStdString();
                if (description->height() >= description->fontMetrics().lineSpacing() * 2)
                {
                    ++wrappedLabels;
                }
            }
        }
        EXPECT_GT(wrappedLabels, 0) << static_cast<int>(pageId) << " 在 200% 字号下没有行名或说明折行，放大前提没成立";
        EXPECT_EQ(scroll->horizontalScrollBar()->maximum(), 0) << static_cast<int>(pageId);
        ASSERT_GT(scroll->verticalScrollBar()->maximum(), 0) << static_cast<int>(pageId);
        scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
        settleEvents();
        auto *lastField = rows.back()->field();
        const QRect lastRect{lastField->mapTo(scroll->viewport(), QPoint(0, 0)), lastField->size()};
        EXPECT_TRUE(scroll->viewport()->rect().contains(lastRect)) << static_cast<int>(pageId) << " 最后一行放大后滚不到完整可见范围";
        EXPECT_EQ(heading->mapTo(page, QPoint(0, 0)).y(), headerY) << static_cast<int>(pageId);
        EXPECT_EQ(rows.back()->field(), lastField) << static_cast<int>(pageId);
    }
}

/**
 * @brief 恢复默认后再次录入是另一颗有效界面键，不复用旧缓存也不误写固定组合
 */
TEST_F(MainWindowFixture, ShortcutRowsResetThenAcceptANewCombination)
{
    using GyanisScribe::Gui::HotkeyEdit;
    using GyanisScribe::Core::HotkeyCombination;
    using GyanisScribe::Gui::SettingsRow;
    using GyanisScribe::Gui::SettingsRowPlacement;
    makeWindow();
    m_window->open(MainWindowPage::Hotkey);
    settleEvents();
    auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(page, nullptr);
    SettingsRow *penRow = nullptr;
    for (SettingsRow *row: page->sections()[1]->rows(true))
    {
        auto *edit = shortcutEditor(row->field());
        if (edit != nullptr && edit->boundKey() == "Ui/Shortcut/Annotation/Pen")
        {
            penRow = row;
        }
    }
    ASSERT_NE(penRow, nullptr);
    auto *pen = shortcutEditor(penRow->field());
    ASSERT_NE(pen, nullptr);
    const auto *entry = GyanisScribe::Gui::appShortcutEntry("Annotation/Pen");
    ASSERT_NE(entry, nullptr);
    auto *display = pen->findChild<QLabel *>(QStringLiteral("hotkeyDisplay"));
    ASSERT_NE(display, nullptr);
    auto *reset = shortcutButton(penRow->field());
    ASSERT_NE(reset, nullptr);
    const QString key = GyanisScribe::Gui::appShortcutKey(entry->token);
    EXPECT_EQ(reset->accessibleName(), GyanisScribe::Base::uiText("将「%1」的快捷键恢复为默认值").arg(GyanisScribe::Base::uiText(entry->label)));
    QSignalSpy changed{m_store.get(), &GyanisScribe::Core::ISettingsStore::valueChanged};
    ASSERT_TRUE(changed.isValid());
    for (const auto &[combination, text]: std::array<std::pair<HotkeyCombination, QString>, 3>{{
            {HotkeyCombination{Qt::ControlModifier, Qt::Key_K}, QStringLiteral("Ctrl+K")},
            {HotkeyCombination{Qt::NoModifier, Qt::Key_Z}, QStringLiteral("Z")},
            {HotkeyCombination{Qt::ShiftModifier, Qt::Key_Q}, QStringLiteral("Shift+Q")}}})
    {
        ASSERT_TRUE(pen->applyCombination(combination).has_value());
        ASSERT_EQ(display->text(), text);
        EXPECT_EQ(m_store->stringValue(key.toStdString(), QString{}), text);
        EXPECT_EQ(GyanisScribe::Gui::appShortcutText(*m_store, *entry), text);
        EXPECT_EQ(changed.last().at(0).toString(), key);
        QTest::mouseClick(reset, Qt::LeftButton);
        settleEvents();
        const auto defaultText = QString::fromUtf8(entry->defaultKey.data(), static_cast<int>(entry->defaultKey.size()));
        EXPECT_EQ(display->text(), defaultText);
        EXPECT_EQ(GyanisScribe::Gui::appShortcutText(*m_store, *entry), defaultText);
        EXPECT_FALSE(m_store->allKeys().contains(key)) << "恢复默认要删掉自定义键而不是留下空串";
        EXPECT_TRUE(GyanisScribe::Gui::appShortcutValue(*m_store, *entry) == HotkeyCombination::parse(entry->defaultKey).value());
    }
}
/**
 * @brief 可另行绑定的全局动作取消后重新录入会进入收集结果，不以删掉行或空串冒充成功
 */
TEST_F(MainWindowFixture, OptionalGlobalHotkeyCanBeClearedAndBoundAgain)
{
    using GyanisScribe::Gui::HotkeyEdit;
    using GyanisScribe::Core::HotkeyCombination;
    using GyanisScribe::Gui::SettingsRow;
    makeWindow();
    m_window->open(MainWindowPage::Hotkey);
    settleEvents();
    auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(page, nullptr);
    SettingsRow *target = nullptr;
    for (SettingsRow *row: page->sections()[0]->rows())
    {
        auto *edit = shortcutEditor(row->field());
        if (edit != nullptr && edit->boundKey() == "Hotkey/Custom/CaptureFullScreen")
        {
            target = row;
        }
    }
    ASSERT_NE(target, nullptr);
    auto *edit = shortcutEditor(target->field());
    auto *button = shortcutButton(target->field());
    auto *display = edit->findChild<QLabel *>(QStringLiteral("hotkeyDisplay"));
    ASSERT_NE(edit, nullptr);
    ASSERT_NE(button, nullptr);
    ASSERT_NE(display, nullptr);
    const QString key = QString::fromStdString(std::string{edit->boundKey()});
    QSignalSpy changed{m_store.get(), &GyanisScribe::Core::ISettingsStore::valueChanged};
    ASSERT_TRUE(changed.isValid());
    for (const auto &[combination, text]: std::array<std::pair<HotkeyCombination, QString>, 2>{{
            {HotkeyCombination{Qt::ControlModifier | Qt::AltModifier, Qt::Key_F2}, QStringLiteral("Ctrl+Alt+F2")},
            {HotkeyCombination{Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_F3}, QStringLiteral("Ctrl+Shift+F3")}}})
    {
        ASSERT_TRUE(edit->applyCombination(combination).has_value());
        ASSERT_EQ(display->text(), text);
        const auto token = QString{key}.mid(QStringLiteral("Hotkey/Custom/").size());
        const auto collected = GyanisScribe::App::collectCustomBindings(*m_store);
        const auto found = std::ranges::find(collected, token, &GyanisScribe::Core::CustomHotkeyBinding::token);
        ASSERT_NE(found, collected.end());
        EXPECT_EQ(found->combination, text);
        changed.clear();
        QTest::mouseClick(button, Qt::LeftButton);
        settleEvents();
        EXPECT_EQ(changed.count(), 1);
        EXPECT_EQ(changed.last().at(0).toString(), key);
        EXPECT_TRUE(display->text().isEmpty());
        EXPECT_FALSE(m_store->allKeys().contains(key)) << "取消绑定要移除该键而不是留下空串";
        EXPECT_TRUE(GyanisScribe::App::collectCustomBindings(*m_store).empty());
    }
}

} // namespace

/**
 * @brief 钉住「换主题时，设置页的导航行与按钮图标会重取一次」
 * @details 描边色对不对的像素判据在 TestIconProvider 里，这一条钉的是接线：
 *          设置窗是常驻窗口，图标是建窗时按当时的描边色拍的快照，不重取就停在旧色上
 *          （深色档等于看不见）。断言取「图标对象被重新赋过」与「名字留在控件上」两件事。
 */
TEST_F(MainWindowFixture, IconsReResolveWhenTheThemeChangesLive)
{
    ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kThemeMode, QStringLiteral("Light")).has_value());
    makeWindow();

    auto *list = nav();
    ASSERT_NE(list, nullptr);
    ASSERT_GE(list->count(), 2);

    QPushButton *exportButton = nullptr;
    for (auto *button: m_window->findChildren<QPushButton *>())
    {
        if (button->accessibleName() == GyanisScribe::Base::uiText("导出配置"))
        {
            exportButton = button;
            break;
        }
    }
    ASSERT_NE(exportButton, nullptr) << "设置页找不到导出按钮，这条判据就没对象了";
    ASSERT_FALSE(exportButton->icon().isNull());

    QListWidgetItem *firstPage = nullptr;
    for (int row = 0; row < list->count(); ++row)
    {
        if (list->item(row)->flags().testFlag(Qt::ItemIsSelectable))
        {
            firstPage = list->item(row);
            break;
        }
    }
    ASSERT_NE(firstPage, nullptr);
    const auto picture = [](const QIcon &icon) { return icon.pixmap(QSize{20, 20}).toImage(); };
    const QImage lightNavPicture = picture(firstPage->icon());
    const auto buttonKeyBefore = exportButton->icon().cacheKey();

    ASSERT_TRUE(m_theme->setTheme(GyanisScribe::Gui::ThemeKind::Dark).has_value());

    EXPECT_NE(picture(firstPage->icon()), lightNavPicture) << "换主题后导航行的图标没重取：描边色停在旧档";
    EXPECT_NE(exportButton->icon().cacheKey(), buttonKeyBefore) << "换主题后按钮图标没重取：走的是 setIcon 而不是 applyIcon，名字没记在控件上";
}

/**
 * @brief 钉住「托盘可用时那条动作条整条不出现」
 * @details 动作条与托盘菜单同源，托盘在场的机器上它就是第二份入口。无托盘的机器仍要留它，
 *          所以判据分两档：隐藏后 isHidden 为真，放开后主操作按钮仍找得到。
 */
TEST_F(MainWindowFixture, TrayMenuHidesTheActionBarButNoTrayKeepsIt)
{
    makeWindow();
    m_window->setTrayMenuAvailable(true);
    auto *bar = m_window->findChild<QWidget *>(QStringLiteral("actionBar"));
    ASSERT_NE(bar, nullptr);
    EXPECT_TRUE(bar->isHidden()) << "托盘可用时动作条还露在上面";

    m_window->setTrayMenuAvailable(false);
    EXPECT_FALSE(bar->isHidden()) << "无托盘的机器把动作条一起藏了，截图入口一个都不剩";
}

/**
 * @brief 钉住设置页所有数字框都走同一个自绘微调控件
 * @details 混着原生 QSpinBox 时右侧加减按钮会出现两种样式；这一条把「换了一半」钉死。
 */
TEST_F(MainWindowFixture, EveryNumericFieldUsesTheCustomStepper)
{
    makeWindow();
    // 设置页按需构建：把所有页翻一遍，才能把每一格数字框都点进清单
    for (const auto &choice: pageChoices())
    {
        m_window->open(choice.page);
        settleEvents();
    }
    const auto  spins = m_window->findChildren<QSpinBox *>();
    QStringList inventory;
    for (auto *spin: spins)
    {
        inventory << QStringLiteral("%1/%2").arg(QString::fromLatin1(spin->metaObject()->className()), spin->accessibleName());
        EXPECT_NE(dynamic_cast<GyanisScribe::Gui::SpinBox *>(spin), nullptr) << "设置页还留着一个原生 QSpinBox：" << spin->metaObject()->className();
    }
    EXPECT_EQ(spins.size(), 14) << "设置页数字框数量变了，先确认新加的那一格有没有用 SpinBox：" << inventory.join(QStringLiteral(", ")).toStdString();
}

/**
 * @brief 钉住设置页所有复选框都走弹簧自绘的 CheckBox
 * @details 混着原生 QCheckBox 时勾选会一半弹、一半瞬跳；这一条把「换了一半」钉死。
 */
TEST_F(MainWindowFixture, EveryCheckBoxUsesTheElasticIndicator)
{
    makeWindow();
    // 设置页按需构建：先把所有页翻一遍，才能把每一格复选框都点进清单
    for (const auto &choice: pageChoices())
    {
        m_window->open(choice.page);
        settleEvents();
    }
    const auto checks = m_window->findChildren<QCheckBox *>();
    ASSERT_FALSE(checks.isEmpty()) << "设置页一个复选框都没有，这条判据就没对象了";
    for (auto *check: checks)
    {
        EXPECT_NE(dynamic_cast<GyanisScribe::Gui::CheckBox *>(check), nullptr) << "设置页还留着一个原生 QCheckBox：" << check->metaObject()->className();
    }
}

/**
 * @brief 钉住复选框不把行名原样再写一遍
 * @details 行标题已经写了这一项的短名，字段只保留勾选指示器，不再复读整条标签。
 *          原可访问名（没有时取原动作句）继续作为别名，既留给读屏，也留给按名称查找。
 */
TEST_F(MainWindowFixture, SettingsCheckBoxCopiesAreNotTheRowLabels)
{
    makeWindow();
    const auto pages = {MainWindowPage::General, MainWindowPage::Capture, MainWindowPage::Annotation, MainWindowPage::Pin,
                        MainWindowPage::Record,  MainWindowPage::Ocr,     MainWindowPage::Hotkey,     MainWindowPage::Theme};
    int checkedRows = 0;
    for (const auto pageId: pages)
    {
        m_window->open(pageId);
        settleEvents();
        auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
        ASSERT_NE(page, nullptr);
        for (auto *section: page->sections())
        {
            for (auto *row: section->rows(true))
            {
                auto *check = qobject_cast<QCheckBox *>(row->field());
                if (check == nullptr)
                {
                    continue;
                }
                auto *label = row->titleLabel();
                ASSERT_FALSE(label->text().isEmpty());
                EXPECT_TRUE(check->text().isEmpty()) << label->text().toStdString() << " 的复选框把行名又写了一遍";
                EXPECT_EQ(label->buddy(), check) << label->text().toStdString();
                EXPECT_FALSE(check->accessibleName().isEmpty()) << label->text().toStdString();
                EXPECT_TRUE(row->searchNames().contains(check->accessibleName())) << label->text().toStdString();
                ++checkedRows;
            }
        }
    }
    EXPECT_GT(checkedRows, 10) << "没有遍历到真实设置行里的复选框";
}
/**
 * @brief 钉住设置窗压缩后的版面读数
 * @details 980 宽的旧最小宽来自顶部动作条；隐藏之后窗可以收到 860 以下。
 *          页边距与表单行距也按新档钉住，避免「只藏了动作条、页面还是松的」。
 */
TEST_F(MainWindowFixture, CompactSettingsLayoutHasANarrowerFloor)
{
    makeWindow();
    m_window->setTrayMenuAvailable(true);
    m_window->open(MainWindowPage::General);
    QCoreApplication::processEvents();

    EXPECT_LE(m_window->minimumSizeHint().width(), 860) << "主窗最小宽没有跟着动作条一起收";

    auto *scroll = currentPage() != nullptr ? currentPage()->findChild<QScrollArea *>(QStringLiteral("settingsScroll")) : nullptr;
    ASSERT_NE(scroll, nullptr);
    auto *card = scroll->widget();
    ASSERT_NE(card, nullptr);
    auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(page, nullptr);
    EXPECT_EQ(page->contentWidget()->mapTo(page, QPoint{0, 0}).x(), GyanisScribe::Gui::kSettingsBodyInsetWide);
    auto *box = qobject_cast<QVBoxLayout *>(page->contentWidget()->layout());
    ASSERT_NE(box, nullptr);
    EXPECT_EQ(box->contentsMargins().left(), 0);
    EXPECT_EQ(browser()->navigation()->width(), GyanisScribe::Gui::kSettingsNavWidthWide);
    m_window->resize(1000, 760);
    settleEvents();
    EXPECT_EQ(m_window->width(), 1000);
    EXPECT_EQ(browser()->navigation()->width(), GyanisScribe::Gui::kSettingsNavWidthCompact);
    EXPECT_EQ(page->contentWidget()->mapTo(page, QPoint{0, 0}).x(), GyanisScribe::Gui::kSettingsBodyInsetCompact);
    m_window->resize(1180, 760);
    settleEvents();
    EXPECT_EQ(m_window->width(), 1180);
    EXPECT_EQ(browser()->navigation()->width(), GyanisScribe::Gui::kSettingsNavWidthWide);
    EXPECT_EQ(page->contentWidget()->mapTo(page, QPoint{0, 0}).x(), GyanisScribe::Gui::kSettingsBodyInsetWide);
}

/**
 * @brief 钉住只有一两行的页不会把卡片拉满视口
 * @details 滚动区会把自己的子件拉到视口高，主题页只有一张单选卡、文字识别页只有两张，
 *          卡片被拉满就是几百像素的空白底，看着像内容没加载出来。判据分开两头：
 *          稀疏页的卡片必须矮于视口，快捷键页四十来行仍旧撑满并可滚动。
 */
TEST_F(MainWindowFixture, SparsePagesDoNotStretchTheirCardToTheViewport)
{
    makeWindow();
    m_window->setTrayMenuAvailable(true);

    struct Case
    {
        MainWindowPage page;
        bool           sparse;
        const char    *label;
    };
    const Case cases[] = {{MainWindowPage::Theme, true, "主题"}, {MainWindowPage::Ocr, true, "文字识别"}, {MainWindowPage::Hotkey, false, "快捷键"}};

    for (const auto &one: cases)
    {
        m_window->open(one.page);
        settleEvents();
        auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
        ASSERT_NE(page, nullptr) << one.label;
        auto *scroll = page->scrollArea();
        ASSERT_NE(scroll, nullptr) << one.label << " 没有滚动区";
        auto *body = scroll->widget();
        ASSERT_NE(body, nullptr) << one.label << " 没有正文列";
        EXPECT_EQ(body, page->contentWidget());
        EXPECT_EQ(body->parentWidget(), scroll->viewport());
        EXPECT_EQ(body->objectName(), QStringLiteral("settingsPageContent"));
        // 取视口内真实可见的空白；滚出视口的正文末端不参与抓帧。
        const QImage view = m_window->grab().toImage();
        const QColor canvas = GyanisScribe::Gui::activePalette().windowBackground;
        if (one.sparse)
        {
            const QPoint blank = scroll->viewport()->mapTo(m_window.get(), QPoint(scroll->viewport()->width() - 20, scroll->viewport()->height() - 12));
            const QColor blankPixel = view.pixelColor(blank * view.devicePixelRatio());
            EXPECT_NEAR(blankPixel.red(), canvas.red(), 2) << one.label;
            EXPECT_NEAR(blankPixel.green(), canvas.green(), 2) << one.label;
            EXPECT_NEAR(blankPixel.blue(), canvas.blue(), 2) << one.label << " 正文下方空白处不应是独立卡片底色";
        }
        const QRect viewportRect = scroll->viewport()->rect();
        const int headerY = page->titleLabel()->mapTo(page, QPoint{0, 0}).y();
        if (one.sparse)
        {
            EXPECT_EQ(scroll->verticalScrollBar()->maximum(), 0) << one.label << " 的短内容不应需要滚动";
            const auto sections = page->sections();
            ASSERT_FALSE(sections.isEmpty()) << one.label;
            const QPoint firstTitle = sections.front()->titleLabel()->mapTo(scroll->viewport(), QPoint{0, 0});
            EXPECT_GE(firstTitle.y(), 0);
            EXPECT_LT(firstTitle.y(), viewportRect.height() / 4) << one.label << " 的短内容应靠上排列，不应居中或散开";
        }
        else
        {
            EXPECT_GT(scroll->verticalScrollBar()->maximum(), 0) << one.label << " 的长内容不能滚动";
            EXPECT_GE(body->height(), viewportRect.height()) << one.label << " 的长内容被裁矮";
            EXPECT_LT(page->titleLabel()->mapTo(page, QPoint{0, 0}).y(), body->mapTo(page, QPoint{0, 0}).y()) << one.label << " 页头应在滚动正文之外";
            const QPoint bodyTopBefore = body->mapTo(page, QPoint{0, 0});
            scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
            settleEvents();
            EXPECT_EQ(page->titleLabel()->mapTo(page, QPoint{0, 0}).y(), headerY) << one.label << " 滚动时页头跟着移动";
            EXPECT_EQ(body->mapTo(page, QPoint{0, 0}).x(), bodyTopBefore.x());
            EXPECT_LT(body->mapTo(page, QPoint{0, 0}).y(), bodyTopBefore.y()) << one.label << " 正文没有实际滚动";
            const auto allSections = page->sections();
            ASSERT_FALSE(allSections.isEmpty()) << one.label;
            auto *lastRow = allSections.back()->rows(true).last();
            const QRect visible{lastRow->mapTo(scroll->viewport(), QPoint{0, 0}), lastRow->size()};
            EXPECT_TRUE(viewportRect.contains(visible.bottomLeft())) << one.label << " 滚动到底仍到不了最后一行";
        }
    }
}

/**
 * @brief 钉住设置窗不会被缩到内容宽以下
 * @details 横向滚动条是关着的：窗口一旦窄于表单内容，右侧字段会被直接裁掉且没有任何提示。
 *          这条先把窗口压到 320×240，确认几何被最小尺寸钳住；再逐页量每个字段的右缘，
 *          要求它落在视口内，而不是靠「看起来差不多」。
 */
TEST_F(MainWindowFixture, SettingsWindowRefusesToShrinkBelowItsContent)
{
    makeWindow();
    m_window->setTrayMenuAvailable(true);
    m_window->open(MainWindowPage::General);
    QCoreApplication::processEvents();

    EXPECT_GE(m_window->minimumWidth(), GyanisScribe::Gui::kSettingsWindowMinimumWidth) << "窗口最小宽没守住设置页的下限";
    EXPECT_GE(m_window->minimumHeight(), GyanisScribe::Gui::kSettingsWindowMinimumHeight) << "窗口最小高没守住设置页的下限";

    m_window->resize(320, 240);
    QCoreApplication::processEvents();
    EXPECT_EQ(m_window->width(), m_window->minimumWidth()) << "窗口被缩到了内容宽以下";
    EXPECT_EQ(m_window->height(), m_window->minimumHeight()) << "窗口被缩到了内容高以下";

    const auto pages = {MainWindowPage::General, MainWindowPage::Capture, MainWindowPage::Annotation, MainWindowPage::Pin,
                        MainWindowPage::Record,  MainWindowPage::Ocr,     MainWindowPage::Hotkey,     MainWindowPage::Theme};
    for (const auto page: pages)
    {
        m_window->open(page);
        QCoreApplication::processEvents();
        auto *scroll = currentPage() != nullptr ? currentPage()->findChild<QScrollArea *>(QStringLiteral("settingsScroll")) : nullptr;
        ASSERT_NE(scroll, nullptr) << "这一页没有滚动区";
        auto *card = scroll->widget();
        ASSERT_NE(card, nullptr) << "这一页没有卡片";
        const QWidget *viewport = scroll->viewport();
        for (auto *form: card->findChildren<QFormLayout *>())
        {
            for (int row = 0; row < form->rowCount(); ++row)
            {
                const auto *field = form->itemAt(row, QFormLayout::FieldRole);
                if (field == nullptr || field->widget() == nullptr)
                {
                    continue;
                }
                const int right = field->widget()->mapTo(viewport, QPoint{field->widget()->width(), 0}).x();
                EXPECT_LE(right, viewport->width()) << "第 " << row << " 行字段右缘 " << right << " 超出视口 " << viewport->width();
            }
        }
    }
}

/**
 * @brief 钉住历史页工具条在最小窗宽下不越出卡片
 * @details 搜索框、类别下拉与五枚按钮原挤在一条上，本页最小宽要 715，设置窗收到 871 也放不下；
 *          滚动区的横向条又是关着的，最右的「清空列表」被窗口右缘直接切掉。判据逐件量右缘而不是量总宽：
 *          只比总宽会漏掉「被推出去」的那一枚，那正是裁字的地方。
 */
TEST_F(MainWindowFixture, HistoryToolbarFitsTheCardAtTheMinimumWidth)
{
    makeWindow();
    m_window->setTrayMenuAvailable(true);
    m_window->open(MainWindowPage::History);
    m_window->resize(m_window->minimumWidth(), m_window->height());
    QCoreApplication::processEvents();

    auto *scroll = currentPage() != nullptr ? currentPage()->findChild<QScrollArea *>(QStringLiteral("settingsScroll")) : nullptr;
    ASSERT_NE(scroll, nullptr) << "历史页没有滚动区";
    auto *card = scroll->widget();
    ASSERT_NE(card, nullptr) << "历史页没有卡片";

    // 工具条不做横向滚动：任何一件控件越过卡片右缘，都是被窗口右缘切掉
    int widest = 0;
    for (auto *widget: card->findChildren<QWidget *>())
    {
        if (qobject_cast<QPushButton *>(widget) == nullptr && qobject_cast<QComboBox *>(widget) == nullptr)
        {
            continue;
        }
        const int right = widget->mapTo(card, QPoint{widget->width(), 0}).x();
        EXPECT_LE(right, card->width()) << widget->accessibleName().toStdString() << " 的右缘 " << right << " 越过卡片 " << card->width();
        widest = std::max(widest, right);
    }
    EXPECT_GT(widest, 0) << "没在历史页工具条上量到控件";
}
/**
 * @brief 钉住三处路径行的输入框左缘与表单字段列同线
 * @details 路径行是「QLineEdit + 浏览…」的横向组合，过去漏了 setContentsMargins(0,0,0,0)，
 *          输入框被布局默认边距向内推了约 9px。判据逐页量：路径输入框左缘 = 同行参照字段左缘。
 */
TEST_F(MainWindowFixture, PathEditorsShareTheFormFieldLeftEdge)
{
    makeWindow();
    struct Case
    {
        MainWindowPage page;
        const char    *pathAccessibleName;
        const char    *referenceAccessibleName;
    };
    const std::array cases{
            Case{MainWindowPage::Capture, "截图输出目录", "截图完成后"},
            Case{MainWindowPage::Record, "录屏输出目录", "录制范围"},
            Case{MainWindowPage::Ocr, "模型目录", "识别语言"},
    };

    for (const auto &one: cases)
    {
        m_window->open(one.page);
        QCoreApplication::processEvents();
        auto *scroll = currentPage() != nullptr ? currentPage()->findChild<QScrollArea *>(QStringLiteral("settingsScroll")) : nullptr;
        ASSERT_NE(scroll, nullptr);
        auto *card = scroll->widget();
        ASSERT_NE(card, nullptr);

        QLineEdit *path      = nullptr;
        QWidget   *reference = nullptr;
        for (auto *edit: card->findChildren<QLineEdit *>())
        {
            if (edit->accessibleName() == GyanisScribe::Base::uiText(one.pathAccessibleName))
            {
                path = edit;
                break;
            }
        }
        for (auto *widget: card->findChildren<QWidget *>())
        {
            if (widget->accessibleName() == GyanisScribe::Base::uiText(one.referenceAccessibleName) && !qobject_cast<QLineEdit *>(widget))
            {
                reference = widget;
                break;
            }
        }
        ASSERT_NE(path, nullptr) << one.pathAccessibleName;
        ASSERT_NE(reference, nullptr) << one.referenceAccessibleName;
        auto *pathRow = qobject_cast<GyanisScribe::Gui::SettingsRow *>(path->parentWidget()->parentWidget());
        auto *referenceRow = qobject_cast<GyanisScribe::Gui::SettingsRow *>(reference->parentWidget());
        // Some short fields are wrapped in a layout-only composite; walk to the row by actual ancestry.
        for (auto *widget = path->parentWidget(); pathRow == nullptr && widget != nullptr && widget != card; widget = widget->parentWidget())
        {
            pathRow = qobject_cast<GyanisScribe::Gui::SettingsRow *>(widget);
        }
        for (auto *widget = reference->parentWidget(); referenceRow == nullptr && widget != nullptr && widget != card; widget = widget->parentWidget())
        {
            referenceRow = qobject_cast<GyanisScribe::Gui::SettingsRow *>(widget);
        }
        ASSERT_NE(pathRow, nullptr) << one.pathAccessibleName;
        ASSERT_NE(referenceRow, nullptr) << one.referenceAccessibleName;
        EXPECT_EQ(path->mapTo(pathRow, QPoint(0, 0)).x(), 16) << one.pathAccessibleName << " 整行字段没有和内缩网格对齐";
        EXPECT_GE(path->width(), GyanisScribe::Gui::kFieldMaximumWidth) << one.pathAccessibleName << " 的路径框在整行里仍被收窄";
        const QRect pathRect{path->mapTo(card, QPoint(0, 0)), path->size()};
        const QRect referenceRect{reference->mapTo(card, QPoint(0, 0)), reference->size()};
        EXPECT_LE(pathRect.x() + pathRect.width(), referenceRow->mapTo(card, QPoint(referenceRow->width(), 0)).x()) << one.pathAccessibleName << " 越出正文右内缩";
        EXPECT_GE(referenceRect.x(), 16);
        // 字段窄到装不下整条路径，末尾又不给省略号：完整路径只在提示里，提示还得跟着改写刷新
        const QString probe = QStringLiteral("C:/audit/probe-path");
        path->setText(probe);
        EXPECT_NE(path->toolTip().indexOf(probe), -1) << one.pathAccessibleName << " 的提示里没有完整路径";
        path->setText(probe + QStringLiteral("x"));
        EXPECT_NE(path->toolTip().indexOf(path->text()), -1) << one.pathAccessibleName << " 的提示没跟着路径改写刷新";
    }
}

/**
 * @brief 清空「截图与标注成品目录」后，输入框留空并以占位符提示默认目录，配置里那一项被删掉
 * @details 清空是「用默认目录」的唯一写法：写一个空串进去，读取端每次都要把一条空文本
 *          当坏值记一遍警告；默认目录若写回输入框，下一次失焦又会被当成用户输入存回配置。
 *          默认目录那一侧也不能按引用抓调用点的临时 path：临时对象销毁后会读到碰巧还对的字节。
 */
TEST_F(MainWindowFixture, ClearingPathRowShowsTheDefaultDirectory)
{
    const auto screenshotKey = toQString(GyanisScribe::Core::kPathScreenshot);
    const auto customPath    = QStringLiteral("D:/临时成品目录");
    const auto defaultText   = GyanisScribe::Base::Paths::toDisplayText(GyanisScribe::Base::Paths::defaultScreenshotDirectory());
    ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kPathScreenshot, customPath).has_value());

    makeWindow();
    m_window->open(MainWindowPage::Capture);

    auto *edit = qobject_cast<QLineEdit *>(controlInCurrentPage("截图输出目录"));
    ASSERT_NE(edit, nullptr) << "截图页里没有截图目录这一格";
    ASSERT_EQ(edit->text(), customPath) << "存过的目录没有显示出来，后面「清空后回到默认」就分不清是清空生效还是本来就没显示";

    edit->clear();
    emit edit->editingFinished();

    EXPECT_TRUE(edit->text().isEmpty()) << "清空后把默认目录写回了输入框：下次失焦又会把它当用户输入存回配置";
    EXPECT_EQ(edit->placeholderText(), defaultText) << "清空后没有以占位符提示默认目录：默认值可能读自已经销毁的临时 path";
    // 先落盘再读键表：INI 后端会把待删除的键留到冲刷之后才从 allKeys 里消失
    ASSERT_TRUE(m_store->sync().has_value());
    EXPECT_EQ(m_store->stringValue(GyanisScribe::Core::kPathScreenshot, QStringLiteral("missing")), QStringLiteral("missing")) << "删键之后仍能读出原来的目录，清空没有真正落地";
    EXPECT_FALSE(m_store->allKeys().contains(screenshotKey)) << "清空写成了空串而不是删键：读取端会把这条空文本当坏值记警告；现存键："
                                                             << m_store->allKeys().join(QStringLiteral("、")).toStdString();
    // 清空后再次失焦（用户点了别处）不能把默认目录写进配置
    emit edit->editingFinished();
    ASSERT_TRUE(m_store->sync().has_value());
    EXPECT_FALSE(m_store->allKeys().contains(screenshotKey)) << "清空后的下一次失焦把默认目录固定写进了配置";
}

/**
 * @brief 钉住多屏时顶层「整屏截图」变成带屏名的子菜单
 * @details 平铺菜单里它就在截图族那一格，逐屏入口不能跟着消失；子菜单第一项是
 *          「光标所在屏幕」，后面逐块屏点名，触发后走 screenCaptureRequested。
 */
TEST_F(MainWindowFixture, MultiScreenFullCaptureIsASubmenuInTheTrayMenu)
{
    makeWindow();
    GyanisScribe::App::TrayController tray{*m_icons, *m_theme, *m_store, *m_integration};
    QMenu                             menu;
    tray.buildMenu(menu, {QStringLiteral("DISPLAY1"), QStringLiteral("DISPLAY2")});
    EXPECT_EQ(menu.font().pointSize(), GyanisScribe::Gui::kMenuTextPointSize) << "菜单字号没有在构建处落地";
    const auto topActions = menu.actions();
    EXPECT_EQ(std::ranges::find(topActions, GyanisScribe::Base::uiText("更多"), &QAction::text), topActions.end()) << "「更多」子菜单已经取消，动作该平铺";
    // 平铺后顶层是全部动作加四道族间分隔线：截屏与拾取那一族七条在最前
    EXPECT_GT(topActions.size(), 15) << "顶层条目数太少，又有动作被藏回子菜单了";

    const auto fullScreen = std::ranges::find(topActions, GyanisScribe::Base::uiText("整屏截图"), &QAction::text);
    ASSERT_NE(fullScreen, topActions.end());
    ASSERT_NE((*fullScreen)->menu(), nullptr) << "多屏时整屏截图还是扁平项，逐屏入口没地方落";

    const auto  subActions = (*fullScreen)->menu()->actions();
    QStringList labels;
    for (auto *action: subActions)
    {
        labels << action->text();
    }
    EXPECT_TRUE(labels.contains(GyanisScribe::Base::uiText("光标所在屏幕")));
    EXPECT_TRUE(labels.contains(GyanisScribe::Base::uiText("整屏截图：%1").arg(QStringLiteral("DISPLAY1"))));
    EXPECT_TRUE(labels.contains(GyanisScribe::Base::uiText("整屏截图：%1").arg(QStringLiteral("DISPLAY2"))));

    QString picked;
    QObject::connect(&tray, &GyanisScribe::App::TrayController::screenCaptureRequested, [&picked](const QString &name) { picked = name; });
    const auto second = std::ranges::find(subActions, GyanisScribe::Base::uiText("整屏截图：%1").arg(QStringLiteral("DISPLAY2")), &QAction::text);
    ASSERT_NE(second, subActions.end());
    (*second)->trigger();
    EXPECT_EQ(picked, QStringLiteral("DISPLAY2"));
}

/**
 * @brief 钉住主窗口动作条与托盘菜单同源：能力过滤后的每一条动作都有落点，且不许多出窗口自己的那三条
 * @details 表是唯一出处，所以预期按同一份表算；控件按文字找而不是按下标——findChildren 的顺序
 *          不保证等于创建顺序（工具栏那几条用例已经为此踩过一次）。
 */
TEST_F(MainWindowFixture, ActionBarLandsEveryVisibleTrayEntrySomewhere)
{
    using GyanisScribe::App::TrayAction;
    using GyanisScribe::App::TrayMenuPlacement;
    using GyanisScribe::App::visibleTrayMenuEntries;

    makeWindow(true);
    m_window->setTrayMenuAvailable(false); // 这条判据测的是无托盘时的兜底形态

    auto *bar = m_window->findChild<QWidget *>(QStringLiteral("actionBar"));
    ASSERT_NE(bar, nullptr) << "动作条没建出来：没有托盘的机器上就一条常设入口都没有";
    auto *more = bar->findChild<QToolButton *>();
    ASSERT_NE(more, nullptr) << "「更多」按钮不见了：次要动作没有落点";
    ASSERT_NE(more->menu(), nullptr) << "「更多」没挂菜单：条目会被静默丢掉";

    const auto buttons     = bar->findChildren<QPushButton *>();
    const auto menuActions = more->menu()->actions();

    int        primaryCount   = 0;
    int        secondaryCount = 0;
    QString    firstPrimaryLabel;
    TrayAction firstPrimaryAction = TrayAction::Quit;

    for (const auto &entry: visibleTrayMenuEntries(m_capabilities))
    {
        const auto action = entry.action;
        if (!action)
        {
            continue; // 表里的分隔线在动作条上没有对应物
        }
        if (*action == TrayAction::OpenSettings || *action == TrayAction::OpenAbout || *action == TrayAction::Quit)
        {
            // 这三条说的就是这扇窗口本身：再摆一次等于给用户两个入口去开同一个东西
            EXPECT_EQ(std::ranges::find(buttons, entry.label, &QPushButton::text), buttons.end()) << "「" << entry.label.toStdString() << "」是窗口自己的事，不该出现在动作条上";
            continue;
        }
        if (entry.placement == TrayMenuPlacement::More)
        {
            ++secondaryCount;
            EXPECT_NE(std::ranges::find(menuActions, entry.label, &QAction::text), menuActions.end()) << "次要动作「" << entry.label.toStdString() << "」在「更多」里找不到落点";
            continue;
        }
        ++primaryCount;
        const auto found = std::ranges::find(buttons, entry.label, &QPushButton::text);
        ASSERT_NE(found, buttons.end()) << "主操作「" << entry.label.toStdString() << "」没摆成按钮";
        if (firstPrimaryLabel.isEmpty())
        {
            firstPrimaryLabel  = entry.label;
            firstPrimaryAction = *action;
        }
    }

    // 总数也要同解：多出来的按钮或菜单项意味着表和条散开了
    EXPECT_EQ(primaryCount, 3) << "顶层只留截图、贴图、录屏三个动作";
    EXPECT_EQ(static_cast<int>(buttons.size()), primaryCount) << "动作条上的按钮数与表里顶层条目数不一致";
    // 分隔线是表里空条目的落点，不算条目；数它们会把「行为对不对」和「有几条线」混成一件事
    const auto labeled = std::count_if(menuActions.begin(), menuActions.end(), [](const QAction *action) { return !action->isSeparator(); });
    EXPECT_EQ(static_cast<int>(labeled), secondaryCount) << "「更多」里的条目数与表里其余条目数不一致";
    EXPECT_GE(static_cast<int>(menuActions.size()), secondaryCount) << "分隔线把条目盖掉了";
    ASSERT_FALSE(firstPrimaryLabel.isEmpty()) << "表里一条顶层主操作都没有，这条用例就什么都没判";

    // 按下去要出来的就是它那一个动作：接错一格就是「点了截图却开始录屏」
    int        emissions = 0;
    TrayAction emitted   = TrayAction::Quit;
    QObject::connect(m_window.get(), &MainWindow::actionRequested,
                     [&emissions, &emitted](const TrayAction action)
                     {
                         ++emissions;
                         emitted = action;
                     });
    auto *clicked = *std::ranges::find(buttons, firstPrimaryLabel, &QPushButton::text);
    clicked->click();
    EXPECT_EQ(emissions, 1) << "按钮点了却没发信号，或发了不止一次";
    EXPECT_TRUE(emitted == firstPrimaryAction) << "按「" << firstPrimaryLabel.toStdString() << "」发出来的不是它自己的动作";
}

/**
 * @brief 钉住 uiElements 能力位开着时「拾取界面元素」落在动作条的「更多」里，触发发同名动作
 * @details 收进更多只改位置不改可达性：能力位被漏判时这一格会红，而热键页那一条仍绿。
 */
TEST_F(MainWindowFixture, ActionBarOffersElementPickWhenTheCapabilityIsOn)
{
    using GyanisScribe::App::TrayAction;

    makeWindow(true, true);
    m_window->setTrayMenuAvailable(false);

    auto *bar = m_window->findChild<QWidget *>(QStringLiteral("actionBar"));
    ASSERT_NE(bar, nullptr);
    auto *more = bar->findChild<QToolButton *>();
    ASSERT_NE(more, nullptr);
    ASSERT_NE(more->menu(), nullptr);
    const auto label   = GyanisScribe::Base::uiText("拾取界面元素");
    const auto actions = more->menu()->actions();
    const auto found   = std::ranges::find(actions, label, &QAction::text);
    ASSERT_NE(found, actions.end()) << "能力位开着，动作条的「更多」里却没有「拾取界面元素」";

    int        emissions = 0;
    TrayAction emitted   = TrayAction::Quit;
    QObject::connect(m_window.get(), &MainWindow::actionRequested,
                     [&emissions, &emitted](const TrayAction action)
                     {
                         ++emissions;
                         emitted = action;
                     });
    (*found)->trigger();
    EXPECT_EQ(emissions, 1) << "菜单项触发了却没发信号，或发了不止一次";
    EXPECT_TRUE(emitted == TrayAction::PickElement) << "菜单项发出来的不是元素拾取";
}

/**
 * @brief 钉住热键页的登记入口跟着平台能力位走：没有登记口的平台上不许装作改了会生效
 * @details 两格都判：能力位为真时每一行都能编辑（少了这一格，把 setEnabled 摘掉也不会红），
 *          为假时所有行都灰掉但仍在——行消失了用户就看不见自己配过什么。
 *          行数由「固定十二个动作 + 可绑词表每一项」算出，自定义那一排也归同一道能力位管：
 *          填了不生效的组合比不填更坑人，两排必须一起灰。界面按键那一栏不吃这道能力位，
 *          因此按配置键前缀只数全局那一排，混在一起判就看不出哪一批被灰掉了。
 */
TEST_F(MainWindowFixture, HotkeyEntriesFollowTheGlobalHotkeyCapability)
{
    const int expectedRows = 12 + static_cast<int>(GyanisScribe::App::bindableActions().size());

    const auto globalRows = [this]
    {
        std::vector<GyanisScribe::Gui::HotkeyEdit *> rows;
        for (auto *edit: m_window->findChildren<GyanisScribe::Gui::HotkeyEdit *>())
        {
            if (edit->boundKey().starts_with("Hotkey/"))
            {
                rows.push_back(edit);
            }
        }
        return rows;
    };

    makeWindow(true);
    m_window->open(MainWindowPage::Hotkey);
    auto rows = globalRows();
    ASSERT_EQ(rows.size(), expectedRows) << "热键页该有固定十二行，再给每个可绑功能一行";
    EXPECT_TRUE(introInCurrentPage().contains(QStringLiteral("上方 12 项为固定动作"))) << "说明里的固定动作数没跟着行表走：" << introInCurrentPage().toStdString();
    for (auto *edit: rows)
    {
        EXPECT_TRUE(edit->isEnabled()) << "有登记口的平台上这些行要能改";
    }
    const auto pickElementRow =
            std::ranges::find_if(rows, [](const GyanisScribe::Gui::HotkeyEdit *edit) { return edit->accessibleName() == GyanisScribe::Base::uiText("拾取界面元素"); });
    ASSERT_NE(pickElementRow, rows.end()) << "热键页没有「拾取界面元素」那一行";
    EXPECT_EQ((*pickElementRow)->boundKey(), GyanisScribe::Core::kHotkeyPickElement) << "这一行没绑到 Hotkey/PickElement 上";

    makeWindow(false);
    m_window->open(MainWindowPage::Hotkey);
    rows = globalRows();
    ASSERT_EQ(rows.size(), expectedRows) << "没有登记口也不能把行藏掉：用户配过的组合键要还在眼前";
    for (auto *edit: rows)
    {
        EXPECT_FALSE(edit->isEnabled()) << "这台机器上改完不会生效，入口就该是灰的";
    }
}

/**
 * @brief 钉住「界面里的按键」那一栏：清册每档一行、不受平台能力位管、而且收裸键
 * @details 三个口径合成一条判：行数与清册同解（少一行就是加了清册那一档却忘了改页面）；
 *          没有全局登记口的机器上照样能改（这一批只在程序自己的窗口里认）；
 *          同一颗裸键交给全局那一排必须被拒——两档松紧不同这件事要有出口，
 *          否则设置页会收下一条既登记不上、又会吞掉别的程序按键的组合。
 *          applyCombination 是直接调用，不吃 setEnabled：这里判的是校验而不是入口灰不灰。
 */
TEST_F(MainWindowFixture, InWindowShortcutRowsIgnoreTheHotkeyCapabilityAndAcceptBareKeys)
{
    const auto collect = [this]
    {
        std::tuple<std::vector<GyanisScribe::Gui::HotkeyEdit *>, GyanisScribe::Gui::HotkeyEdit *> found{{}, nullptr};
        for (auto *edit: m_window->findChildren<GyanisScribe::Gui::HotkeyEdit *>())
        {
            if (edit->boundKey().starts_with("Hotkey/"))
            {
                if (std::get<1>(found) == nullptr)
                {
                    std::get<1>(found) = edit;
                }
            } else
            {
                std::get<0>(found).push_back(edit);
            }
        }
        return found;
    };

    makeWindow(false);
    m_window->open(MainWindowPage::Hotkey);
    const auto [inWindow, globalRow] = collect();
    ASSERT_EQ(inWindow.size(), GyanisScribe::Gui::appShortcutEntries().size()) << "清册里每一档都该在这一页上有一行";
    ASSERT_NE(globalRow, nullptr) << "这一页上没有全局那一排，对照的那半条判据就没接线";

    for (auto *edit: inWindow)
    {
        EXPECT_TRUE(edit->isEnabled()) << std::string{edit->boundKey()} << " 被平台能力位灰掉了：界面按键在自己的窗口里认，与登记口无关";
        EXPECT_TRUE(static_cast<bool>(edit->applyCombination(GyanisScribe::Core::HotkeyCombination{Qt::NoModifier, Qt::Key_K}))) << std::string{edit->boundKey()} << " 该收下裸键";
    }

    EXPECT_FALSE(globalRow->applyCombination(GyanisScribe::Core::HotkeyCombination{Qt::NoModifier, Qt::Key_K}).has_value()) << "全局那一档收了裸键，登记阶段才会报「组合不合格」";
}

/**
 * @brief 钉住每一页设置都裹在滚动区里：页比窗口高时底下那一截要够得着
 * @details 这条不能按「控件找不找得到」判——findChildren 本来就是递归的，没裹滚动区照样找得到，
 *          判据就跟着假绿。判的是形状：页容器里那一层必须是 QScrollArea，它得裹着内容、
 *          并且让内容跟着宽度走（不裹等于「看不见也改不到」，而且一声不吭）。
 *          对象名也钉住：样式表按这个名字把这层与它的视口设成透明，改了名字卡片四周会多出一圈底色。
 */
TEST_F(MainWindowFixture, EverySettingsPageIsWrappedInAScrollArea)
{
    makeWindow();
    for (const auto &choice: pageChoices())
    {
        m_window->open(choice.page);
    }
    auto *pages = stack();
    ASSERT_NE(pages, nullptr);
    ASSERT_EQ(pages->count(), static_cast<int>(pageChoices().size()) + 1);
    for (int index = 1; index < pages->count(); ++index)
    {
        auto *settings = qobject_cast<GyanisScribe::Gui::SettingsPage *>(pages->widget(index));
        ASSERT_NE(settings, nullptr);
        auto *scroll = settings->scrollArea();
        ASSERT_NE(scroll, nullptr) << "第 " << index << " 页没裹在滚动区里";
        EXPECT_EQ(scroll->objectName(), QStringLiteral("settingsScroll"));
        EXPECT_TRUE(scroll->widgetResizable());
        EXPECT_NE(scroll->widget(), nullptr);
        EXPECT_NE(qobject_cast<GyanisScribe::Gui::ScrollBar *>(scroll->verticalScrollBar()), nullptr);
        EXPECT_NE(qobject_cast<GyanisScribe::Gui::ScrollBar *>(scroll->horizontalScrollBar()), nullptr);
    }
}

/**
 * @brief 钉住界面按键按族分了小标题：二十五行平铺在一起，读的人分不清哪颗键归哪个窗
 * @details 标题数由清册算出，不是数一遍界面：加一族却忘了给名字（族名返回空串）时，
 *          前一条判据会红在「标识没有对应的界面名」上，这一条则红在标题数对不上——两处都要有出口。
 */
TEST_F(MainWindowFixture, InWindowShortcutRowsAreGroupedUnderFamilyHeadings)
{
    makeWindow();
    m_window->open(MainWindowPage::Hotkey);

    std::set<QString> families;
    for (const auto &entry: GyanisScribe::Gui::appShortcutEntries())
    {
        const auto *name = GyanisScribe::Gui::appShortcutFamilyName(entry.token).data();
        ASSERT_NE(nullptr, name);
        families.insert(GyanisScribe::Base::uiText(name));
    }
    ASSERT_EQ(families.size(), 3U) << "清册里的族数变了，这一页的小标题与这条判据都要跟着改";

    int headings = 0;
    for (auto *label: m_window->findChildren<QLabel *>())
    {
        if (label->accessibleName() == GyanisScribe::Base::uiText("应用内快捷键的分组标题"))
        {
            ++headings;
            EXPECT_TRUE(families.contains(label->text())) << "多出一个没在清册里的分组标题：" << label->text().toStdString();
        }
    }
    EXPECT_EQ(headings, static_cast<int>(families.size())) << "少一个小标题：那一族的按键就混在别人那一堆里";
}

/**
 * @brief 钉住「分组轮换顺序」这一格写的是切组现读的那个键，填歪的那一次不写、原因进提示
 * @details 存的是 QStringList 而不是整串原文：顺序、空白与重复都在解析那一步定下来。
 *          坏值当场拒掉、上一条好值留着——存下去等下一次启动再读它，那时用户已经离开这一格，说不清是谁改坏的。
 */
TEST_F(MainWindowFixture, GroupRotationRowStoresCleanTokensAndKeepsBadOnes)
{
    makeWindow();
    m_window->open(MainWindowPage::General);

    auto *edit = qobject_cast<QLineEdit *>(controlInCurrentPage("分组轮换顺序"));
    ASSERT_NE(edit, nullptr) << "通用页没有这一格";
    EXPECT_TRUE(edit->text().isEmpty()) << "没存过时要显示空，空就是「按组号升序」";

    edit->setText(QStringLiteral("3, 1, 2"));
    emit edit->editingFinished();
    EXPECT_EQ(edit->toolTip(), GyanisScribe::Base::uiText("切换分组时按此顺序轮换；未列出的分组排在末尾。")) << "认得的名单不该挂着一条报错";

    edit->setText(QStringLiteral("2, 2"));
    emit edit->editingFinished();
    EXPECT_NE(edit->toolTip().toStdString().find("两次"), std::string::npos) << "填歪了要就地点名坏在哪一格，实际提示：" << edit->toolTip().toStdString();

    closeWindowAndFlush();
    const QStringList expected{QStringLiteral("3"), QStringLiteral("1"), QStringLiteral("2")};
    EXPECT_EQ(makeStore()->stringListValue(GyanisScribe::Core::kPinGroupRotationOrder, {}), expected) << "名单没照顺序存，或被填歪的那一次顶掉了，或写去了别的键";
}

/**
 * @brief 钉住「截图后运行命令」这一格写的是截图那一路读的键，存的是原文（去掉前后空格）
 * @details 这一格刻意不在写入时校验：程序在不在场、`%file%` 有没有成品可换，都得到真的起跑那一刻才知道，
 *          而拆不开或起不来都会把中文原因报出来。因此判据是「落到哪个键、落的是哪串」，不是「坏值被拒」。
 */
TEST_F(MainWindowFixture, ExecCommandRowStoresRawLineOnCaptureKey)
{
    makeWindow();
    m_window->open(MainWindowPage::Capture);

    auto *edit = qobject_cast<QLineEdit *>(controlInCurrentPage("截图后执行的命令"));
    ASSERT_NE(edit, nullptr) << "截图页没有这一格";
    EXPECT_TRUE(edit->text().isEmpty()) << "没填过时要显示空，空就是「截完不跑外部命令」";

    const QString trimmedExpected = QStringLiteral("上传工具 --path \"%file%\"");
    edit->setText(QStringLiteral("  %1  ").arg(trimmedExpected));
    emit edit->editingFinished();

    closeWindowAndFlush();
    EXPECT_EQ(makeStore()->stringValue(GyanisScribe::Core::kCaptureExecCommand, QString{}), trimmedExpected) << "命令没照原文存进截图那一路读的键，或被写去了别处";
}

/**
 * @brief 清空那一格之后，下一次截图不该还跑旧命令
 * @details 留空就是「不跑」这一档的唯一写法；存着旧串的话，用户清掉了却还在起跑，那是一条关不掉的副作用
 */
TEST_F(MainWindowFixture, ExecCommandRowClearsWhenEmptied)
{
    makeWindow();
    m_window->open(MainWindowPage::Capture);

    auto *edit = qobject_cast<QLineEdit *>(controlInCurrentPage("截图后执行的命令"));
    ASSERT_NE(edit, nullptr);
    edit->setText(QStringLiteral("旧命令.exe"));
    emit edit->editingFinished();
    edit->clear();
    emit edit->editingFinished();

    closeWindowAndFlush();
    // 空文本在读取那一层就按「没填」算（SettingsStore 的口径），所以判据是「带着默认值读要读出那个默认值」：
    // 旧命令还留在配置里时，读出来的是「旧命令.exe」而不是这一格给的「没填」
    EXPECT_EQ(makeStore()->stringValue(GyanisScribe::Core::kCaptureExecCommand, QStringLiteral("没填")), QStringLiteral("没填")) << "清空没落进配置，下一次截图还会跑旧命令";
}

/**
 * @brief 钉住「自定义色板」这一格：填对的存成规范写法，填错的当场点名且不顶掉上一份好值
 * @details 工具栏摆的就是这一格，存歪着切过去会少几格颜色——那比「存不进」更难查。
 *
 * 清空那一档单独一条用例钉，因为它存的是「空名单」而不是空串，两回事。
 */
TEST_F(MainWindowFixture, PaletteRowStoresCleanTokensAndKeepsBadOnes)
{
    makeWindow();
    m_window->open(MainWindowPage::Annotation);

    auto *edit = qobject_cast<QLineEdit *>(controlInCurrentPage("自定义色板"));
    ASSERT_NE(edit, nullptr) << "标注页没有这一格";
    EXPECT_TRUE(edit->text().isEmpty()) << "没存过时要显示空，空就是内置那八格";

    edit->setText(QStringLiteral("  #ff0000 , #0078ff  "));
    emit edit->editingFinished();

    // 填歪的那一次：要点名是哪一格坏了，并且不把刚存好的那份顶掉
    edit->setText(QStringLiteral("crimson"));
    emit edit->editingFinished();
    EXPECT_NE(edit->toolTip().toStdString().find("crimson"), std::string::npos) << "填歪了要点名是哪一格：" << edit->toolTip().toStdString();

    closeWindowAndFlush();
    const QStringList written{QStringLiteral("#FF0000"), QStringLiteral("#0078FF")};
    EXPECT_EQ(makeStore()->stringListValue(GyanisScribe::Core::kAnnotationPalette, {}), written) << "没写成规范的 #RRGGBB，或坏值把好名单顶掉了";
}

/**
 * @brief 钉住清空这一格存的是「空名单」，下一次读要回落到内置那八格
 */
TEST_F(MainWindowFixture, EmptyingThePaletteRowStoresAnEmptyList)
{
    makeWindow();
    m_window->open(MainWindowPage::Annotation);
    auto *edit = qobject_cast<QLineEdit *>(controlInCurrentPage("自定义色板"));
    ASSERT_NE(edit, nullptr);

    edit->setText(QStringLiteral("#FF0000"));
    emit edit->editingFinished();
    edit->clear();
    emit edit->editingFinished();

    closeWindowAndFlush();
    // 空名单读出来是「空列表」，与「没存过这一项」（回落成哨兵值）是两回事：这一档要的就是前者
    EXPECT_TRUE(makeStore()->stringListValue(GyanisScribe::Core::kAnnotationPalette, QStringList{QStringLiteral("没存过")}).isEmpty())
            << "清空没落进配置：下一次打开标注窗还是那一格旧色板";
}

/**
 * @brief 钉住导出的写的就是当前这一排，导入的是整份替换
 * @details 「分享色板」要能真的把一份配色发给同事：写出去的是「一行一格」，读回来整份换掉，
 *
 * 手写的逗号与空行也认（那份文件是给人改的）。
 */
TEST_F(MainWindowFixture, PaletteFileRoundTripsThroughTheTwoMethods)
{
    makeWindow();
    // 色板那一格与那两个按钮都在标注页：不先切页就找不到控件
    m_window->open(MainWindowPage::Annotation);
    std::optional<GyanisScribe::Gui::ToastKind> kind;
    QStringList                                 messages;
    QObject                                     receiver;
    QObject::connect(m_window.get(), &MainWindow::messageForUser, &receiver,
                     [&messages, &kind](const QString &message, const GyanisScribe::Gui::ToastKind sent)
                     {
                         messages << message;
                         kind = sent;
                     });

    // 先在窗上把这一排定成三格，导出的就该是这三格
    auto *edit = qobject_cast<QLineEdit *>(controlInCurrentPage("自定义色板"));
    ASSERT_NE(edit, nullptr);
    edit->setText(QStringLiteral("#FF0000, #00FF00, #0000FF"));
    emit edit->editingFinished();

    const auto exportedPath = QString::fromStdWString((m_directory / "palette.txt").wstring());
    m_window->exportPaletteToFile(exportedPath);
    ASSERT_TRUE(QFileInfo::exists(exportedPath)) << "导出色板没落盘";
    QFile written{exportedPath};
    ASSERT_TRUE(written.open(QIODevice::ReadOnly));
    const auto text = QString::fromUtf8(written.readAll());
    EXPECT_TRUE(text.contains(QStringLiteral("#FF0000")) && text.contains(QStringLiteral("#00FF00")) && text.contains(QStringLiteral("#0000FF")))
            << "写出去的那份少了格子：" << text.toStdString();

    // 换一份三格不同的进来：整份替换，不是往后面追加
    const auto incomingPath = QString::fromStdWString((m_directory / "incoming.txt").wstring());
    QFile      incoming{incomingPath};
    ASSERT_TRUE(incoming.open(QIODevice::WriteOnly | QIODevice::Truncate));
    incoming.write("#010203, #040506\n\n#070809\n");
    incoming.close();

    m_window->importPaletteFromFile(incomingPath);
    ASSERT_TRUE(kind.has_value());
    EXPECT_EQ(*kind, GyanisScribe::Gui::ToastKind::Success) << messages.join(QStringLiteral(" / ")).toStdString();

    closeWindowAndFlush();
    const QStringList replaced{QStringLiteral("#010203"), QStringLiteral("#040506"), QStringLiteral("#070809")};
    EXPECT_EQ(makeStore()->stringListValue(GyanisScribe::Core::kAnnotationPalette, {}), replaced) << "导入没整份替换，或手写的逗号与空行没被认下来";
}

/**
 * @brief 钉住导入失败那一路保住旧色板，并把原因说一句
 * @details 拿一份不存在的文件或坏写法去覆盖，后果是「我的色板没了」：那种事要当场拒绝并说清坏在哪一格。
 */
TEST_F(MainWindowFixture, FailedPaletteImportKeepsTheOldRow)
{
    makeWindow();
    m_window->open(MainWindowPage::Annotation);
    std::optional<GyanisScribe::Gui::ToastKind> kinds;
    QStringList                                 messages;
    QObject                                     receiver;
    QObject::connect(m_window.get(), &MainWindow::messageForUser, &receiver,
                     [&messages, &kinds](const QString &message, const GyanisScribe::Gui::ToastKind sent)
                     {
                         messages << message;
                         kinds = sent;
                     });

    const auto stored = QStringList{QStringLiteral("#FF0000"), QStringLiteral("#00FF00")};
    auto      *edit   = qobject_cast<QLineEdit *>(controlInCurrentPage("自定义色板"));
    ASSERT_NE(edit, nullptr);
    edit->setText(stored.join(QStringLiteral(", ")));
    emit edit->editingFinished();

    m_window->importPaletteFromFile(QString::fromStdWString((m_directory / "missing.txt").wstring()));
    EXPECT_FALSE(messages.isEmpty()) << "读不到文件也要说一句，不然就成了「点了没反应」";
    ASSERT_TRUE(kinds.has_value());
    EXPECT_EQ(*kinds, GyanisScribe::Gui::ToastKind::Danger);

    const auto brokenPath = QString::fromStdWString((m_directory / "broken.txt").wstring());
    QFile      broken{brokenPath};
    ASSERT_TRUE(broken.open(QIODevice::WriteOnly | QIODevice::Truncate));
    broken.write("crimson\n");
    broken.close();
    m_window->importPaletteFromFile(brokenPath);

    closeWindowAndFlush();
    EXPECT_EQ(makeStore()->stringListValue(GyanisScribe::Core::kAnnotationPalette, {}), stored) << "坏文件把旧色板顶掉了";
    EXPECT_GE(messages.size(), 2) << "两次失败都该各有一句原因";
}


/**
 * @brief 钉住「给某个功能绑全局热键」那一行写的是 Hotkey/Custom/<标识> 这一族键
 * @details 一格一签而不是整串存一个列表：列表要在界面上找「哪一行是第几项」，删一项还会让后面全体挪位。
 */
TEST_F(MainWindowFixture, CustomHotkeyRowWritesItsOwnKey)
{
    makeWindow();
    m_window->open(MainWindowPage::Hotkey);

    GyanisScribe::Gui::HotkeyEdit *edit = nullptr;
    for (auto *candidate: m_window->findChildren<GyanisScribe::Gui::HotkeyEdit *>())
    {
        if (candidate->accessibleName() == QStringLiteral("整屏截图"))
        {
            edit = candidate;
        }
    }
    ASSERT_NE(edit, nullptr) << "快捷键页没有「整屏截图」这一行可绑的编辑框";

    ASSERT_TRUE(static_cast<bool>(edit->applyCombination(GyanisScribe::Core::HotkeyCombination{Qt::ControlModifier | Qt::AltModifier, Qt::Key_F2})));

    closeWindowAndFlush();
    EXPECT_EQ(makeStore()->stringValue(std::string{"Hotkey/Custom/CaptureFullScreen"}, QStringLiteral("没填")), QStringLiteral("Ctrl+Alt+F2"))
            << "这一行写的不是它自己那个键，收集那一步就找不到它";
}

/**
 * @brief 钉住「取消绑定」把那一项从配置里删掉，而不是留一个读起来算坏值的空串
 * @details 空文本每次读都会被记成「这一格填坏了」；删键才是「没填」那一档，下一次收集直接跳过。
 */
TEST_F(MainWindowFixture, UnbindRemovesTheCustomHotkeyEntry)
{
    makeWindow();
    m_window->open(MainWindowPage::Hotkey);

    GyanisScribe::Gui::HotkeyEdit *edit = nullptr;
    for (auto *candidate: m_window->findChildren<GyanisScribe::Gui::HotkeyEdit *>())
    {
        if (candidate->accessibleName() == QStringLiteral("整屏截图"))
        {
            edit = candidate;
        }
    }
    ASSERT_NE(edit, nullptr);
    ASSERT_TRUE(static_cast<bool>(edit->applyCombination(GyanisScribe::Core::HotkeyCombination{Qt::ControlModifier | Qt::AltModifier, Qt::Key_F2})));

    QPushButton *clear = nullptr;
    for (auto *candidate: m_window->findChildren<QPushButton *>())
    {
        if (candidate->accessibleName() == QStringLiteral("取消 整屏截图 的绑定"))
        {
            clear = candidate;
        }
    }
    ASSERT_NE(clear, nullptr) << "每一行都要有自己的取消按钮，且名字带功能名才分得清按的是哪一行";
    clear->click();

    closeWindowAndFlush();
    EXPECT_EQ(makeStore()->stringValue(std::string{"Hotkey/Custom/CaptureFullScreen"}, QStringLiteral("没填")), QStringLiteral("没填")) << "取消绑定没把这一项删干净";
}

/**
 * @brief 钉住「关掉主窗口只是缩回托盘」
 * @details 常驻工具关掉设置窗只藏窗：对象留在进程里，托盘菜单能把同一扇窗再摆出来；
 *          退出只走托盘菜单那一条路。这里钉窗口这一端：close() 之后不可见，open() 能重新显示。
 */
TEST_F(MainWindowFixture, ClosingTheWindowHidesItForLaterReopen)
{
    makeWindow();
    m_window->open(MainWindowPage::General);
    ASSERT_TRUE(m_window->isVisible()) << "用例前提不成立：主窗口没显示出来";

    EXPECT_TRUE(m_window->close()) << "关窗事件被拒了，窗口还留在屏上";
    EXPECT_FALSE(m_window->isVisible()) << "关掉主窗口之后它还留在屏上";

    m_window->open(MainWindowPage::General);
    EXPECT_TRUE(m_window->isVisible()) << "从托盘再打开时同一扇窗没有重新显示";
}

/**
 * @brief 钉住品牌图与导航尺寸的接线
 * @details 窗口图标、关于页 64px 品牌图、导航 16px 是三处会被后续重构悄悄改掉的接线。
 *          窗口图标只查 32 档的话，任何一枚界面图标都能过；品牌图集是唯一带 512 原生档的那一套。
 */
TEST_F(MainWindowFixture, BrandIconAndNavMetricsAreWired)
{
    makeWindow();
    ASSERT_FALSE(m_window->windowIcon().isNull());
    EXPECT_TRUE(m_window->windowIcon().availableSizes().contains(QSize(512, 512))) << "窗口图标没走品牌入口：界面图标阶梯止于 128";

    ASSERT_NE(nav(), nullptr);
    EXPECT_NE(dynamic_cast<GyanisScribe::Gui::ListWidget *>(nav()), nullptr) << "导航没用自绘连续曲率的列表类";
    EXPECT_EQ(nav()->iconSize(), QSize(16, 16));

    m_window->open(MainWindowPage::About);
    auto *logo = dynamic_cast<QLabel *>(controlInCurrentPage("智录图标"));
    ASSERT_NE(logo, nullptr);
    const auto pixmap = logo->pixmap();
    ASSERT_FALSE(pixmap.isNull());
    EXPECT_DOUBLE_EQ(pixmap.width() / pixmap.devicePixelRatio(), 64.0);

    const auto image         = pixmap.toImage().convertToFormat(QImage::Format_ARGB32);
    bool       hasBrandGreen = false;
    for (int y = 0; y < image.height() && !hasBrandGreen; ++y)
    {
        const auto *line = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x)
        {
            if (qAlpha(line[x]) != 0 && std::abs(qRed(line[x]) - 0x5B) <= 2 && std::abs(qGreen(line[x]) - 0xE3) <= 2 && std::abs(qBlue(line[x]) - 0x7A) <= 2)
            {
                hasBrandGreen = true;
                break;
            }
        }
    }
    EXPECT_TRUE(hasBrandGreen) << "关于页挂的不是品牌图：图里没有 #5BE37A 录点";
}

/**
 * @brief 钉住深色主题下品牌砖与卡片之间还有一层底板
 * @details 品牌砖固定 #151515，而深色卡片也是 #151515；没有底板时砖形整片消失，只剩白框与绿点。
 *          量的是真实画出来的像素：底板取窗口底那一档，砖与底板、底板与卡片都要分得出来。
 */
TEST_F(MainWindowFixture, AboutBrandTileKeepsItsLayerOnTheDarkCard)
{
    ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kThemeMode, QStringLiteral("Dark")).has_value());
    m_theme->applyFromSettings();
    makeWindow();
    m_window->open(MainWindowPage::About);
    QCoreApplication::processEvents();

    auto *page = stack()->currentWidget();
    ASSERT_NE(page, nullptr);
    auto *logo = dynamic_cast<QLabel *>(controlInCurrentPage("智录图标"));
    ASSERT_NE(logo, nullptr) << "关于页没有品牌图，判据的前提没构造出来";
    ASSERT_EQ(logo->size(), QSize(80, 80)) << "品牌图没有底板，砖与卡片之间的那一层不存在";

    const auto image  = page->grab().toImage();
    const auto scale  = image.devicePixelRatio();
    const auto origin = logo->mapTo(page, QPoint(0, 0));
    const auto sample = [&image, scale, origin](const QPoint local)
    { return image.pixelColor(static_cast<int>(std::lround((origin.x() + local.x()) * scale)), static_cast<int>(std::lround((origin.y() + local.y()) * scale))); };
    const auto channelGap = [](const QColor &left, const QColor &right)
    { return std::max({std::abs(left.red() - right.red()), std::abs(left.green() - right.green()), std::abs(left.blue() - right.blue())}); };

    const auto plate = sample(QPoint{4, 40});
    const auto tile  = sample(QPoint{20, 40});
    const auto card  = image.pixelColor(static_cast<int>(page->width() * scale / 2.0), static_cast<int>((page->height() - 10) * scale));

    EXPECT_GE(channelGap(plate, card), 8) << "深色卡片与品牌底板分不出来，砖形仍然会消失";
    EXPECT_GE(channelGap(tile, plate), 8) << "品牌砖与底板之间没有一层可分的边界";
}

/**
 * @brief 钉住深色主题下设置卡片圆角外不再露近黑缺口
 * @details 卡片圆角切掉的那一小块由窗口底补上；窗口底若仍比卡片暗一档，
 *          四个角就是一圈近黑缺口。抽样点取卡片左上角内 1px，正好落在圆角之外。
 */
TEST_F(MainWindowFixture, DarkPageCardCornersShowTheWindowTone)
{
    ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kThemeMode, QStringLiteral("Dark")).has_value());
    m_theme->applyFromSettings();
    makeWindow();
    m_window->open(MainWindowPage::General);
    QCoreApplication::processEvents();

    auto *page = stack()->currentWidget();
    ASSERT_NE(page, nullptr);

    const auto image  = m_window->grab().toImage();
    const auto scale  = image.devicePixelRatio();
    const auto corner = page->mapTo(m_window.get(), QPoint{1, 1});
    const auto pixel  = image.pixelColor(static_cast<int>(std::lround(corner.x() * scale)), static_cast<int>(std::lround(corner.y() * scale)));
    const auto expected = GyanisScribe::Gui::kDarkPalette.windowBackground;
    const auto gap = [](const QColor &left, const QColor &right)
    { return std::max({std::abs(left.red() - right.red()), std::abs(left.green() - right.green()), std::abs(left.blue() - right.blue())}); };

    EXPECT_LE(gap(pixel, expected), 2) << "卡片圆角外侧 " << pixel.name().toStdString() << " 与窗口底 " << expected.name().toStdString() << " 不同：黑缺口又露出来了";
}

/**
 * @brief 钉住设置页三个可选项在换肤与换页后仍只显示文字
 * @details 主题、录制范围与截图完成后共用行式布局，不靠装饰图标区分选项；
 *          换到深色档后也不能重新挂图或丢失标签与配置数据。
 */
TEST_F(MainWindowFixture, ThemeChoicesStayIconFreeAcrossThemeChanges)
{
    // 先钉在浅色档：这一台机器的系统配色可能是深色，起点不定就分不清「换肤后重取」与「本来就这色」
    ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kThemeMode, QStringLiteral("Light")).has_value());
    makeWindow(true);

    const auto comboByAccessibleName = [this](const QString &name)
    {
        for (auto *candidate: m_window->findChildren<QComboBox *>())
        {
            if (candidate->accessibleName() == name)
            {
                return candidate;
            }
        }
        return static_cast<QComboBox *>(nullptr);
    };
    const auto expectIcons = [](const QComboBox *combo, const char *what)
    {
        for (int index = 0; index < combo->count(); ++index)
        {
            const auto decoration = combo->itemData(index, Qt::DecorationRole);
            EXPECT_TRUE(combo->itemIcon(index).isNull()) << what << " 第 " << index << " 项仍带图标";
            EXPECT_TRUE(!decoration.isValid() || decoration.value<QIcon>().isNull())
                    << what << " 第 " << index << " 项仍挂装饰角色";
            EXPECT_FALSE(combo->itemText(index).isEmpty()) << what << " 第 " << index << " 项没有标签";
        }
    };

    m_window->open(MainWindowPage::Record);
    QComboBox *recordCombo = comboByAccessibleName(GyanisScribe::Base::uiText("录制范围"));
    ASSERT_NE(recordCombo, nullptr) << "录制页没有录制范围下拉";
    m_window->open(MainWindowPage::Capture);
    QComboBox *captureCombo = comboByAccessibleName(GyanisScribe::Base::uiText("截图完成后"));
    ASSERT_NE(captureCombo, nullptr) << "截图页没有截图完成后下拉";
    m_window->open(MainWindowPage::Theme);
    QComboBox *themeCombo = comboByAccessibleName(GyanisScribe::Base::uiText("主题"));
    ASSERT_NE(themeCombo, nullptr) << "主题页没有配色方案下拉，判据的前提没构造出来";
    // 四项与 kThemeChoices 同序：档数变了先改这张判据，别让它悄悄只查前几项
    ASSERT_EQ(themeCombo->count(), 4) << "主题档位不是四档";
    expectIcons(themeCombo, "主题");
    expectIcons(recordCombo, "录制范围");
    expectIcons(captureCombo, "截图完成后");
    EXPECT_EQ(recordCombo->accessibleName(), GyanisScribe::Base::uiText("录制范围"));
    EXPECT_EQ(captureCombo->accessibleName(), GyanisScribe::Base::uiText("截图完成后"));
    EXPECT_EQ(themeCombo->accessibleName(), GyanisScribe::Base::uiText("主题"));
    for (const auto *combo: {recordCombo, captureCombo})
    {
        for (int index = 0; index < combo->count(); ++index)
        {
            EXPECT_FALSE(combo->itemData(index).toString().isEmpty()) << "下拉项没有配置数据";
        }
    }
    const auto themeTexts = [themeCombo]
    {
        QStringList texts;
        for (int index = 0; index < themeCombo->count(); ++index)
        {
            texts.append(themeCombo->itemText(index));
        }
        return texts;
    }();

    ASSERT_TRUE(m_theme->setTheme(GyanisScribe::Gui::ThemeKind::Dark).has_value());
    expectIcons(themeCombo, "换肤后的主题");
    expectIcons(recordCombo, "换肤后的录制范围");
    expectIcons(captureCombo, "换肤后的截图完成后");
    EXPECT_EQ(themeTexts.size(), 4);
    for (int index = 0; index < themeCombo->count(); ++index)
    {
        EXPECT_EQ(themeCombo->itemText(index), themeTexts.at(index)) << "换肤后主题下拉的标签发生变化";
    }
}

/**
 * @brief 钉住「更多」菜单里由图标供给器挂上的动作图标也会随主题重取
 * @details QAction 的图标同样是取色那一刻的快照；动作条只建一次，漏了 QAction 这一路时
 *          深色主题下菜单项图标会停在浅色描边上。
 */
TEST_F(MainWindowFixture, MoreMenuActionIconsReResolveWhenTheThemeChangesLive)
{
    ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kThemeMode, QStringLiteral("Light")).has_value());
    m_theme->applyFromSettings();
    makeWindow(true);
    m_window->setTrayMenuAvailable(false);
    QCoreApplication::processEvents();

    auto *bar = m_window->findChild<QWidget *>(QStringLiteral("actionBar"));
    ASSERT_NE(bar, nullptr) << "动作条没建出来";
    auto *more = bar->findChild<QToolButton *>();
    ASSERT_NE(more, nullptr) << "「更多」按钮不见了";
    ASSERT_NE(more->menu(), nullptr) << "「更多」没挂菜单";

    QAction *iconAction = nullptr;
    for (auto *action: more->menu()->actions())
    {
        if (!action->isSeparator() && !action->icon().isNull())
        {
            iconAction = action;
            break;
        }
    }
    ASSERT_NE(iconAction, nullptr) << "「更多」菜单里没有带图标的动作，判据的前提没构造出来";
    const auto lightKey = iconAction->icon().cacheKey();

    ASSERT_TRUE(m_theme->setTheme(GyanisScribe::Gui::ThemeKind::Dark).has_value());
    EXPECT_NE(iconAction->icon().cacheKey(), lightKey) << "换主题后「更多」菜单的动作图标没重取";
}

/**
 * @brief 钉住能力位为假时「清场截图」在托盘表与动作条上都不出现
 * @details 两处同源于 visibleTrayMenuEntries；只收起一处，另一边仍是一条按了只会报错的入口。
 *          托盘这一头判的是菜单表，不是真托盘图标：离屏与没有托盘的机器上表仍是唯一真源。
 */
TEST_F(MainWindowFixture, SceneClearEntryIsHiddenWithoutThePlatformCapability)
{
    using GyanisScribe::App::TrayAction;
    using GyanisScribe::App::visibleTrayMenuEntries;

    makeWindow(true, false, false);
    m_window->setTrayMenuAvailable(false);

    const auto entries = visibleTrayMenuEntries(m_capabilities);
    EXPECT_EQ(std::ranges::find_if(entries, [](const auto &entry) { return entry.action == TrayAction::SceneClearCapture; }), entries.end())
            << "平台做不出清场，托盘菜单表却摆着这一项";

    auto *bar = m_window->findChild<QWidget *>(QStringLiteral("actionBar"));
    ASSERT_NE(bar, nullptr) << "动作条没建出来";
    auto *more = bar->findChild<QToolButton *>();
    ASSERT_NE(more, nullptr);
    ASSERT_NE(more->menu(), nullptr);
    const auto label = GyanisScribe::Base::uiText("清场截图");
    const auto moreActions = more->menu()->actions();
    EXPECT_EQ(std::ranges::find(moreActions, label, &QAction::text), moreActions.end()) << "平台做不出清场，动作条的「更多」里却摆着「清场截图」";
    for (auto *button: bar->findChildren<QPushButton *>())
    {
        EXPECT_NE(button->text(), label) << "平台做不出清场，动作条却摆着「清场截图」";
    }
}

/**
 * @brief 钉住能力位为真时「清场截图」落在托盘表与动作条的「更多」里，触发发的是清场动作
 * @details 入口只加在菜单里，没有托盘的机器就一条常设入口都没有；菜单项发错动作则等于
 *          「点了清场却去截别的」，所以触发那一格要接到同一个枚举上。
 */
TEST_F(MainWindowFixture, SceneClearEntryLandsInTrayTableAndActionBarWithTheCapability)
{
    using GyanisScribe::App::TrayAction;
    using GyanisScribe::App::visibleTrayMenuEntries;

    makeWindow(true, false, true);
    m_window->setTrayMenuAvailable(false);

    const auto entries = visibleTrayMenuEntries(m_capabilities);
    const auto trayRow = std::ranges::find_if(entries, [](const auto &entry) { return entry.action == TrayAction::SceneClearCapture; });
    ASSERT_NE(trayRow, entries.end()) << "平台做得出清场，托盘菜单表却没有这一项";
    EXPECT_EQ(trayRow->label, GyanisScribe::Base::uiText("清场截图"));
    EXPECT_EQ(trayRow->hotkeyKey, GyanisScribe::Core::kHotkeySceneClear) << "这一行没挂到 Hotkey/SceneClear 上";

    auto *bar = m_window->findChild<QWidget *>(QStringLiteral("actionBar"));
    ASSERT_NE(bar, nullptr) << "动作条没建出来";
    auto *more = bar->findChild<QToolButton *>();
    ASSERT_NE(more, nullptr);
    ASSERT_NE(more->menu(), nullptr);
    const auto label   = GyanisScribe::Base::uiText("清场截图");
    const auto actions = more->menu()->actions();
    const auto found   = std::ranges::find(actions, label, &QAction::text);
    ASSERT_NE(found, actions.end()) << "能力位开着，动作条的「更多」里却没有「清场截图」";

    int        emissions = 0;
    TrayAction emitted   = TrayAction::Quit;
    QObject::connect(m_window.get(), &MainWindow::actionRequested,
                     [&emissions, &emitted](const TrayAction action)
                     {
                         ++emissions;
                         emitted = action;
                     });
    (*found)->trigger();
    EXPECT_EQ(emissions, 1) << "菜单项触发了却没发信号，或发了不止一次";
    EXPECT_TRUE(emitted == TrayAction::SceneClearCapture) << "菜单项发出来的不是清场动作";
}

/**
 * @brief 钉住默认阅读尺寸与最小尺寸，隐藏的入口不把正文列宽外推到最小尺寸之外
 */
TEST_F(MainWindowFixture, WindowOpensAtTheReadingSizeAndKeepsItsSmallFloor)
{
    makeWindow();
    m_window->open(MainWindowPage::General);
    settleEvents();
    EXPECT_EQ(m_window->size(), QSize(1180, 760));
    EXPECT_EQ(m_window->minimumSize(), QSize(860, 560));
    m_window->resize(320, 240);
    settleEvents();
    EXPECT_EQ(m_window->minimumSize(), QSize(860, 560)) << "动作条不可见时，列宽不应把窗口撑大";
    auto *bar = m_window->findChild<QWidget *>(QStringLiteral("actionBar"));
    ASSERT_NE(bar, nullptr);
    bar->setVisible(true);
    settleEvents();
    EXPECT_GE(m_window->minimumWidth(), 860) << "可见动作条的最小宽不能小于阅读下限";
    EXPECT_GE(m_window->minimumWidth(), bar->sizeHint().width() + 24) << "可见动作条应完整落在窗口内";
    bar->setVisible(false);
    settleEvents();
    EXPECT_EQ(m_window->minimumWidth(), 860) << "隐藏动作条后最小宽没有回到既有下限";
}

/**
 * @brief 钉住 Ctrl+, 只在主窗口上下文工作，找搜索不丢页、不丢未落盘的草稿
 * @details 在真实的窗口快捷键路径上触发，不能用直接调用焦点函数代替。
 */
TEST_F(MainWindowFixture, CtrlCommaFocusesSearchWithoutDiscardingDraftEdits)
{
    makeWindow();
    m_window->open(MainWindowPage::Capture);
    settleEvents();
    auto *page = currentPage();
    auto *search = browser()->searchEdit();
    auto *draft = qobject_cast<QLineEdit *>(controlInCurrentPage("文件名模板"));
    ASSERT_NE(search, nullptr);
    ASSERT_NE(draft, nullptr);
    search->setText(GyanisScribe::Base::uiText("截图"));
    settleEvents();
    ASSERT_EQ(browser()->currentPage(), page);
    draft->setText(QStringLiteral("%app%_未保存"));
    draft->setFocus(Qt::OtherFocusReason);
    settleEvents();
    ASSERT_TRUE(draft->hasFocus());
    ASSERT_TRUE(search->selectedText().isEmpty());
    const auto registered = m_window->findChildren<QShortcut *>();
    ASSERT_EQ(registered.size(), 1);
    EXPECT_EQ(registered.front()->key(), QKeySequence{Qt::CTRL | Qt::Key_Comma});
    EXPECT_EQ(registered.front()->context(), Qt::WindowShortcut) << "窗内快捷键不能注册成全局热键";
    QTest::keyClick(m_window.get(), Qt::Key_Comma, Qt::ControlModifier);
    settleEvents();
    EXPECT_TRUE(search->hasFocus()) << "Ctrl+, 没把焦点送进主窗口的搜索框";
    EXPECT_EQ(search->selectedText(), GyanisScribe::Base::uiText("截图")) << "搜索框已有内容时没有全选";
    EXPECT_EQ(browser()->currentPage(), page);
    EXPECT_EQ(draft->text(), QStringLiteral("%app%_未保存"));
    // 失焦提交是输入框既有契约；找搜索只换焦点，已提交的仍是当前草稿而非旧值。
    EXPECT_EQ(m_store->stringValue(GyanisScribe::Core::kSaveNameTemplate, QString{}), QStringLiteral("%app%_未保存"));
}

/**
 * @brief 钉住主题切换只重取样式与图标，不重建当前页，也不冲掉未提交的编辑
 */
TEST_F(MainWindowFixture, ThemeChangeKeepsThePageAndPendingFieldEdits)
{
    ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kThemeMode, QStringLiteral("Light")).has_value());
    makeWindow();
    m_window->open(MainWindowPage::Capture);
    settleEvents();
    auto *page = currentPage();
    auto *title = qobject_cast<GyanisScribe::Gui::SettingsPage *>(page)->titleLabel();
    auto *edit = qobject_cast<QLineEdit *>(controlInCurrentPage("文件名模板"));
    auto *preview = m_window->findChild<QLabel *>(QStringLiteral("nameTemplatePreview"));
    ASSERT_NE(edit, nullptr);
    ASSERT_NE(preview, nullptr);
    edit->setText(QStringLiteral("%app%_draft"));
    settleEvents();
    const int headerY = title->mapTo(page, QPoint{0, 0}).y();
    ASSERT_TRUE(m_theme->setTheme(GyanisScribe::Gui::ThemeKind::Dark).has_value());
    settleEvents();
    EXPECT_EQ(currentPage(), page) << "只换主题却把当前设置页重建了";
    EXPECT_EQ(qobject_cast<GyanisScribe::Gui::SettingsPage *>(page)->titleLabel(), title);
    EXPECT_EQ(title->mapTo(page, QPoint{0, 0}).y(), headerY) << "换主题不应移动固定页头";
    EXPECT_EQ(controlInCurrentPage("文件名模板"), edit) << "未保存的编辑被新控件替换了";
    EXPECT_EQ(edit->text(), QStringLiteral("%app%_draft"));
    EXPECT_TRUE(preview->text().contains(QStringLiteral("draft")));
    EXPECT_TRUE(m_store->stringValue(GyanisScribe::Core::kSaveNameTemplate, QString{}).isEmpty());
    ASSERT_TRUE(m_theme->setTheme(GyanisScribe::Gui::ThemeKind::Light).has_value());
    settleEvents();
    EXPECT_EQ(currentPage(), page);
    EXPECT_EQ(edit->text(), QStringLiteral("%app%_draft"));
}

/**
 * @brief 钉住从程序入口打开被当前筛选隐藏的记忆页会清掉目录筛选并进入一次
 */
TEST_F(MainWindowFixture, OpeningAFilteredOutMemoryPageClearsSearchAndNotifiesOnce)
{
    makeWindow();
    m_window->open(MainWindowPage::General);
    settleEvents();
    QSignalSpy memoryShown{m_window.get(), &MainWindow::memoryPageShown};
    QSignalSpy changed{browser(), &GyanisScribe::Gui::SettingsBrowser::currentPageChanged};
    ASSERT_TRUE(memoryShown.isValid());
    ASSERT_TRUE(changed.isValid());

    browser()->searchEdit()->setText(GyanisScribe::Base::uiText("配色方案"));
    settleEvents();
    ASSERT_EQ(browser()->currentPageId(), QVariant::fromValue(static_cast<int>(MainWindowPage::Theme)));
    ASSERT_EQ(memoryShown.count(), 0);
    ASSERT_EQ(changed.count(), 1);
    m_window->open(MainWindowPage::Memory);
    settleEvents();
    EXPECT_TRUE(browser()->searchEdit()->text().isEmpty());
    EXPECT_EQ(browser()->currentPageId(), QVariant::fromValue(static_cast<int>(MainWindowPage::Memory)));
    EXPECT_EQ(memoryShown.count(), 1);
    EXPECT_EQ(changed.count(), 2);

    browser()->searchEdit()->setText(QStringLiteral("zzzz-no-such-setting"));
    settleEvents();
    ASSERT_EQ(browser()->currentPageId(), QVariant::fromValue(static_cast<int>(MainWindowPage::Memory)));
    EXPECT_TRUE(browser()->navigation()->visiblePageIds().isEmpty());
    m_window->open(MainWindowPage::Memory);
    settleEvents();
    EXPECT_TRUE(browser()->searchEdit()->text().isEmpty());
    EXPECT_EQ(browser()->currentPageId(), QVariant::fromValue(static_cast<int>(MainWindowPage::Memory)));
    EXPECT_EQ(memoryShown.count(), 2);
    EXPECT_EQ(changed.count(), 2);
}

/**
 * @brief 钉住进入记忆库的通知只来自真实切页，页内操作、主题和尺寸变化都不重报
 */
TEST_F(MainWindowFixture, MemoryEntryNotificationsFollowOnlyRealPageChanges)
{
    makeWindow();
    m_window->open(MainWindowPage::General);
    settleEvents();
    QSignalSpy memoryShown{m_window.get(), &MainWindow::memoryPageShown};
    QSignalSpy changed{browser(), &GyanisScribe::Gui::SettingsBrowser::currentPageChanged};
    ASSERT_TRUE(memoryShown.isValid());
    ASSERT_TRUE(changed.isValid());
    EXPECT_EQ(memoryShown.count(), 0);

    m_window->open(MainWindowPage::Memory);
    settleEvents();
    EXPECT_EQ(memoryShown.count(), 1);
    EXPECT_EQ(changed.count(), 1);
    auto *internal = m_window->findChild<QLineEdit *>(QStringLiteral("memorySearch"));
    ASSERT_NE(internal, nullptr);
    internal->setText(QStringLiteral("内部筛选词"));
    QTest::qWait(GyanisScribe::Gui::kMemorySearchDebounceMs + 50);
    settleEvents();
    EXPECT_EQ(memoryShown.count(), 1) << "页内搜索被误算成进入记忆库";
    EXPECT_EQ(changed.count(), 1);
    ASSERT_TRUE(m_theme->setTheme(GyanisScribe::Gui::ThemeKind::Dark).has_value());
    settleEvents();
    m_window->resize(860, 560);
    settleEvents();
    EXPECT_EQ(memoryShown.count(), 1) << "主题或窗口缩放不应重报进入记忆库";
    EXPECT_EQ(changed.count(), 1);

    browser()->searchEdit()->setText(GyanisScribe::Base::uiText("配色方案"));
    settleEvents();
    EXPECT_EQ(browser()->currentPageId(), QVariant::fromValue(static_cast<int>(MainWindowPage::Theme)));
    EXPECT_EQ(memoryShown.count(), 1);
    EXPECT_EQ(changed.count(), 2);
    browser()->searchEdit()->clear();
    settleEvents();
    EXPECT_EQ(changed.count(), 2) << "清空筛选保住已命中的页，不应再通知进入";
    EXPECT_EQ(memoryShown.count(), 1);
    ASSERT_NE(clickNav(MainWindowPage::Memory), nullptr);
    EXPECT_EQ(memoryShown.count(), 2);
    EXPECT_EQ(changed.count(), 3);
    EXPECT_EQ(internal->text(), QStringLiteral("内部筛选词")) << "目录筛选或切页清掉了记忆库自己的筛选";
}

/**
 * @brief 钉住 860×560 下七个标准页都无需横滚、行内文字和字段不交叠也不越界
 * @details 逐个实际布局测，而不是只看滚动条的默认值；折叠后的行仍须有完整的标题、说明与可操作字段。
 */
TEST_F(MainWindowFixture, StandardPagesStayCompleteInsideTheCompactWindow)
{
    makeWindow();
    m_window->resize(860, 560);
    settleEvents();
    ASSERT_EQ(m_window->size(), QSize(860, 560));
    const auto pages = {MainWindowPage::General, MainWindowPage::Capture, MainWindowPage::Annotation, MainWindowPage::Pin,
                        MainWindowPage::Record, MainWindowPage::Ocr, MainWindowPage::Theme};
    for (const auto one: pages)
    {
        m_window->open(one);
        settleEvents();
        const auto *page = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
        ASSERT_NE(page, nullptr);
        auto *scroll = page->scrollArea();
        const QWidget *viewport = scroll->viewport();
        EXPECT_EQ(scroll->horizontalScrollBar()->maximum(), 0) << page->titleLabel()->text().toStdString();
        EXPECT_LE(page->contentWidget()->width(), viewport->width());
        int rowsChecked = 0;
        for (auto *section: page->sections())
        {
            auto *heading = section->titleLabel();
            const QRect headingRect{heading->mapTo(section, QPoint{0, 0}), heading->size()};
            EXPECT_TRUE(QRect(QPoint{0, 0}, section->size()).contains(headingRect)) << "分组标题超出版心";
            for (auto *row: section->rows(true))
            {
                if (!row->isVisible())
                {
                    continue;
                }
                ++rowsChecked;
                auto *title = row->titleLabel();
                auto *description = row->descriptionLabel();
                auto *field = row->field();
                ASSERT_NE(title, nullptr);
                ASSERT_NE(field, nullptr);
                const QRect titleRect{title->mapTo(row, QPoint{0, 0}), title->size()};
                const QRect fieldRect{field->mapTo(row, QPoint{0, 0}), field->size()};
                const QRect rowRect{QPoint{0, 0}, row->size()};
                const QRect contentRect{row->mapTo(page->contentWidget(), QPoint{0, 0}), row->size()};
                const QByteArray context = (page->titleLabel()->text() + QStringLiteral(" / ") + title->text()).toUtf8();
                EXPECT_TRUE(rowRect.contains(titleRect)) << context.toStdString();
                EXPECT_TRUE(rowRect.contains(fieldRect)) << context.toStdString();
                EXPECT_TRUE(QRect(QPoint{0, 0}, page->contentWidget()->size()).contains(contentRect)) << context.toStdString();
                EXPECT_FALSE(titleRect.intersects(fieldRect)) << context.toStdString() << " 标题和字段重叠";
                if (!description->isHidden() && description->isVisible() && !description->text().isEmpty())
                {
                    const QRect descriptionRect{description->mapTo(row, QPoint{0, 0}), description->size()};
                    EXPECT_TRUE(rowRect.contains(descriptionRect)) << context.toStdString();
                    EXPECT_FALSE(descriptionRect.intersects(titleRect)) << context.toStdString() << " 说明和标题重叠";
                    EXPECT_FALSE(descriptionRect.intersects(fieldRect)) << context.toStdString() << " 说明和字段重叠";
                }
                for (auto *button: field->findChildren<QAbstractButton *>())
                {
                    if (!button->isVisible() || button->width() <= 0)
                    {
                        continue;
                    }
                    const QRect buttonRect{button->mapTo(row, QPoint{0, 0}), button->size()};
                    EXPECT_TRUE(rowRect.contains(buttonRect)) << context.toStdString() << " / " << button->accessibleName().toStdString();
                }
            }
        }
        EXPECT_GT(rowsChecked, 0) << page->titleLabel()->text().toStdString();
    }
}

    /// 本用例临时替换应用版本；退出时恢复，避免影响同可执行体内的其他检查。
    struct ApplicationVersionGuard final
    {
        explicit ApplicationVersionGuard(const QString &version) : m_previous(QCoreApplication::applicationVersion())
        {
            QCoreApplication::setApplicationVersion(version);
        }

        ~ApplicationVersionGuard()
        {
            QCoreApplication::setApplicationVersion(m_previous);
        }

        ApplicationVersionGuard(const ApplicationVersionGuard &) = delete;
        ApplicationVersionGuard &operator=(const ApplicationVersionGuard &) = delete;

    private:
        QString m_previous;
    };

    /**
     * @brief 钉住历史、记忆库与关于共用外壳而不重建各自内容，并且目录只搜设置名称
     * @details 三个页面都没有可按文字筛选的标准行：页名命中要完整显示原视图，内部动作名与别名
     *          不得变成目录命中。目录筛选、主题切换、尺寸变化之后，原视图实例与内部筛选都不应被改写。
     */
    TEST_F(MainWindowFixture, SpecialPagesKeepTheirContentWhileTheSharedShellFilters)
    {
        makeWindow();
        m_window->resize(m_window->minimumWidth(), m_window->minimumHeight());
        settleEvents();
        auto *settingsSearch = browser()->searchEdit();
        ASSERT_NE(settingsSearch, nullptr);
        const auto resetSearch = [this]
        {
            auto *empty = stack()->findChild<QWidget *>(QStringLiteral("settingsEmptyState"));
            EXPECT_NE(empty, nullptr);
            if (empty == nullptr)
            {
                return;
            }
            auto *reset = empty->findChild<QPushButton *>();
            EXPECT_NE(reset, nullptr);
            if (reset != nullptr)
            {
                QTest::mouseClick(reset, Qt::LeftButton);
                settleEvents();
            }
        };

        m_window->open(MainWindowPage::History);
        settleEvents();
        auto *historyPage = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
        ASSERT_NE(historyPage, nullptr);
        auto *historyView = historyPage->findChild<GyanisScribe::Gui::HistoryView *>();
        ASSERT_NE(historyView, nullptr);
        ASSERT_EQ(m_window->findChildren<GyanisScribe::Gui::HistoryView *>().size(), 1);
        auto *historySearch = historyView->findChild<QLineEdit *>();
        ASSERT_NE(historySearch, nullptr);
        historySearch->setText(QStringLiteral("历史页内部筛选"));
        EXPECT_EQ(historyPage->findChildren<GyanisScribe::Gui::SettingsRow *>().size(), 0);
        EXPECT_FALSE(historyPage->titleLabel()->text().isEmpty());
        EXPECT_FALSE(historyPage->introLabel()->text().isEmpty());
        settingsSearch->setText(QStringLiteral("清空列表"));
        settleEvents();
        EXPECT_EQ(stack()->currentWidget()->objectName(), QStringLiteral("settingsEmptyState"));
        EXPECT_EQ(browser()->currentPage(), historyPage);
        EXPECT_FALSE(historyPage->isVisible());
        EXPECT_EQ(historySearch->text(), QStringLiteral("历史页内部筛选"));
        resetSearch();
        EXPECT_EQ(currentPage(), historyPage);
        EXPECT_TRUE(historyPage->isVisible());
        EXPECT_EQ(historyView->findChild<QLineEdit *>(), historySearch);
        EXPECT_EQ(historySearch->text(), QStringLiteral("历史页内部筛选"));
        settingsSearch->setText(QStringLiteral("历史"));
        settleEvents();
        EXPECT_EQ(currentPage(), historyPage);
        EXPECT_TRUE(historyPage->isVisible());
        settingsSearch->clear();
        settleEvents();

        m_window->open(MainWindowPage::Memory);
        settleEvents();
        auto *memoryPage = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
        ASSERT_NE(memoryPage, nullptr);
        auto *memoryView = memoryPage->findChild<GyanisScribe::Gui::MemoryView *>();
        ASSERT_NE(memoryView, nullptr);
        ASSERT_EQ(m_window->findChildren<GyanisScribe::Gui::MemoryView *>().size(), 1);
        auto *memorySearch = m_window->findChild<QLineEdit *>(QStringLiteral("memorySearch"));
        ASSERT_NE(memorySearch, nullptr);
        EXPECT_NE(memorySearch, settingsSearch);
        memorySearch->setText(QStringLiteral("记忆页内部筛选"));
        EXPECT_EQ(memoryPage->findChildren<GyanisScribe::Gui::SettingsRow *>().size(), 0);
        EXPECT_FALSE(memoryPage->introLabel()->text().isEmpty());
        settingsSearch->setText(QStringLiteral("合并重复图"));
        settleEvents();
        EXPECT_EQ(stack()->currentWidget()->objectName(), QStringLiteral("settingsEmptyState"));
        EXPECT_EQ(browser()->currentPage(), memoryPage);
        EXPECT_EQ(memorySearch->text(), QStringLiteral("记忆页内部筛选"));
        resetSearch();
        EXPECT_EQ(currentPage(), memoryPage);
        EXPECT_EQ(memoryPage->findChild<GyanisScribe::Gui::MemoryView *>(), memoryView);
        EXPECT_EQ(memorySearch->text(), QStringLiteral("记忆页内部筛选"));
        EXPECT_TRUE(m_theme->setTheme(GyanisScribe::Gui::ThemeKind::Dark).has_value());
        settleEvents();
        EXPECT_EQ(currentPage(), memoryPage);
        EXPECT_EQ(memoryPage->findChild<GyanisScribe::Gui::MemoryView *>(), memoryView);
        m_window->resize(GyanisScribe::Gui::kSettingsWindowDefaultWidth, GyanisScribe::Gui::kSettingsWindowDefaultHeight);
        settleEvents();
        EXPECT_EQ(memoryPage->findChild<GyanisScribe::Gui::MemoryView *>(), memoryView);
        EXPECT_EQ(memorySearch->text(), QStringLiteral("记忆页内部筛选"));

        m_window->open(MainWindowPage::About);
        settleEvents();
        auto *aboutPage = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
        ASSERT_NE(aboutPage, nullptr);
        ASSERT_EQ(aboutPage->findChildren<GyanisScribe::Gui::SettingsPage *>().size(), 0);
        ASSERT_EQ(aboutPage->findChildren<QScrollArea *>(QStringLiteral("settingsScroll")).size(), 1);
        EXPECT_EQ(aboutPage->findChildren<GyanisScribe::Gui::SettingsRow *>().size(), 0);
        m_window->open(MainWindowPage::History);
        ASSERT_EQ(historyPage->findChildren<QScrollArea *>(QStringLiteral("settingsScroll")).size(), 1);
        m_window->open(MainWindowPage::Memory);
        ASSERT_EQ(memoryPage->findChildren<QScrollArea *>(QStringLiteral("settingsScroll")).size(), 1);
        QPushButton *check = nullptr;
        for (auto *button: aboutPage->findChildren<QPushButton *>())
        {
            if (button->accessibleName() == GyanisScribe::Base::uiText("检查更新"))
            {
                check = button;
            }
        }
        ASSERT_NE(check, nullptr) << "关于页没有留下检查更新入口";
        m_window->open(MainWindowPage::About);
        settleEvents();
        EXPECT_EQ(currentPage(), aboutPage);
        EXPECT_TRUE(aboutPage->isVisible());
        settingsSearch->setText(QStringLiteral("检查更新"));
        settleEvents();
        EXPECT_EQ(stack()->currentWidget()->objectName(), QStringLiteral("settingsEmptyState"));
        resetSearch();
        EXPECT_EQ(currentPage(), aboutPage);
        EXPECT_TRUE(aboutPage->isVisible());
        EXPECT_NE(aboutPage->findChild<QPushButton *>(), nullptr);
        EXPECT_EQ(check->accessibleName(), GyanisScribe::Base::uiText("检查更新"));
        EXPECT_EQ(aboutPage->findChildren<GyanisScribe::Gui::SettingsPage *>().size(), 0);
    }

    /**
     * @brief 钉住关于页的检查中状态与无更新、有新版本、网络失败三个离线结果
     * @details 只在真实点击后发一次请求，处理中按钮禁用且切页、缩放、重复触发都不再请求；
     *          每个结果都恢复按钮并保留共享页壳。状态链接经系统入口发出，但本用例只捕获地址。
     */
    TEST_F(MainWindowFixture, AboutChecksUpdatesThroughPendingAndEveryOutcome)
    {
        ApplicationVersionGuard restoreVersion{QStringLiteral("1.2.3")};
        auto ownedNetwork = std::make_unique<OfflineUpdateNetwork>();
        auto *offline = ownedNetwork.get();
        m_updateNetwork = std::move(ownedNetwork);
        const QString runningVersion = QApplication::applicationVersion();
        ASSERT_EQ(runningVersion, QStringLiteral("1.2.3"));
        const QStringList keysBefore = m_store->allKeys();
        AboutUrlCapture capture;
        AboutUrlGuard urlGuard{&capture};

        makeWindow();
        m_window->open(MainWindowPage::About);
        settleEvents();
        auto *about = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
        ASSERT_NE(about, nullptr);
        GyanisScribe::Gui::Button *check = nullptr;
        QLabel *status = nullptr;
        for (auto *button: about->findChildren<QPushButton *>())
        {
            if (button->accessibleName() == GyanisScribe::Base::uiText("检查更新"))
            {
                check = static_cast<GyanisScribe::Gui::Button *>(button); // 控制类没有 Q_OBJECT，但其按钮都从工厂里带轮廓创建
            }
        }
        for (auto *label: about->findChildren<QLabel *>())
        {
            if (label->objectName() == QStringLiteral("pageHint") && label->accessibleName() == GyanisScribe::Base::uiText("检查更新"))
            {
                status = label;
            }
        }
        ASSERT_NE(check, nullptr) << "关于页没有检查更新按钮";
        ASSERT_NE(status, nullptr) << "关于页没有检查更新状态行";
        EXPECT_TRUE(check->isEnabled());
        EXPECT_TRUE(check->outlineVisible());
        EXPECT_TRUE(status->wordWrap());
        EXPECT_FALSE(status->openExternalLinks());
        EXPECT_TRUE(status->textInteractionFlags().testFlag(Qt::LinksAccessibleByMouse));
        EXPECT_TRUE(offline->replies().empty()) << "只构造或打开关于页不应联网";
        EXPECT_EQ(m_store->allKeys(), keysBefore) << "只构造或打开关于页不应写配置";

        const QString currentRelease = QStringLiteral("v1.2.3");
        const QString currentLink = QStringLiteral("https://example.invalid/releases/v1.2.3");
        offline->queueReply(QByteArray{R"({"tag_name":"v1.2.3","html_url":"https://example.invalid/releases/v1.2.3"})"});
        QTest::mouseClick(check, Qt::LeftButton);
        settleEvents();
        ASSERT_EQ(offline->replies().size(), std::size_t{1});
        OfflineUpdateReply *pending = offline->replies().back();
        ASSERT_NE(pending, nullptr);
        EXPECT_FALSE(check->isEnabled());
        EXPECT_EQ(status->text(), GyanisScribe::Base::uiText("正在检查…"));

        m_window->open(MainWindowPage::General);
        settleEvents();
        m_window->resize(m_window->minimumWidth(), m_window->minimumHeight());
        settleEvents();
        m_window->open(MainWindowPage::About);
        settleEvents();
        check->click();
        settleEvents();
        EXPECT_EQ(offline->replies().size(), std::size_t{1}) << "检查中不得并发请求或重新启用按钮";
        EXPECT_FALSE(check->isEnabled());
        EXPECT_EQ(currentPage(), about);
        pending->finish();
        settleEvents();
        EXPECT_TRUE(check->isEnabled());
        const GyanisScribe::App::UpdateVerdict latest = GyanisScribe::App::verdictFor(
                runningVersion, GyanisScribe::App::UpdateRelease{currentRelease, currentLink});
        EXPECT_EQ(status->text(), updateStatusHtml(latest));
        EXPECT_FALSE(status->text().contains(QStringLiteral("<a ")));

        const QString newerRelease = QStringLiteral("v9.8.7");
        const QString newerLink = QStringLiteral("https://example.invalid/releases/v9.8.7/download");
        offline->queueReply(QByteArray{R"({"tag_name":"v9.8.7","html_url":"https://example.invalid/releases/v9.8.7/download"})"});
        QTest::mouseClick(check, Qt::LeftButton);
        settleEvents();
        ASSERT_EQ(offline->replies().size(), std::size_t{2});
        EXPECT_FALSE(check->isEnabled());
        offline->replies().back()->finish();
        settleEvents();
        EXPECT_TRUE(check->isEnabled());
        const GyanisScribe::App::UpdateVerdict newer = GyanisScribe::App::verdictFor(
                runningVersion, GyanisScribe::App::UpdateRelease{newerRelease, newerLink});
        ASSERT_TRUE(newer.hasNewer);
        EXPECT_EQ(status->text(), updateStatusHtml(newer));
        EXPECT_NE(status->text().indexOf(QStringLiteral("<a href=")), -1);
        const auto clickStatus = [this, about, status, &capture](const QUrl &expectedLink)
        {
            about->scrollArea()->ensureWidgetVisible(status, 0, 0);
            settleEvents();
            const qsizetype before = capture.urls().size();
            const int rowHeight = status->fontMetrics().height();
            for (int y = rowHeight / 2; y < status->height() && capture.urls().size() == before; y += rowHeight)
            {
                for (int x = 2; x < status->width() && capture.urls().size() == before; x += 8)
                {
                    QTest::mouseClick(status, Qt::LeftButton, Qt::NoModifier, QPoint{x, y});
                    settleEvents();
                }
            }
            return capture.urls().size() == before + 1 && capture.urls().back() == expectedLink;
        };
        ASSERT_TRUE(clickStatus(QUrl{newerLink})) << "有新版本的链接没有交给系统入口";
        EXPECT_TRUE(capture.urls().contains(QUrl{newerLink}));

        offline->queueReply({}, QNetworkReply::HostNotFoundError, 0);
        QTest::mouseClick(check, Qt::LeftButton);
        settleEvents();
        ASSERT_EQ(offline->replies().size(), std::size_t{3});
        EXPECT_FALSE(check->isEnabled());
        offline->replies().back()->finish();
        settleEvents();
        EXPECT_TRUE(check->isEnabled());
        const GyanisScribe::App::UpdateVerdict failure = GyanisScribe::App::failureVerdictFor(QNetworkReply::HostNotFoundError, 0);
        EXPECT_EQ(status->text(), updateStatusHtml(failure));
        EXPECT_FALSE(failure.link.isEmpty());
        ASSERT_TRUE(clickStatus(QUrl{failure.link})) << "失败说明提供的发布页没有真正可点";
        EXPECT_TRUE(capture.urls().contains(QUrl{failure.link}));
        EXPECT_TRUE(offline->replies().back()->isFinished());
        EXPECT_EQ(offline->unexpectedRequests(), 0) << "离线更新用例发出了没有预排回应的请求";
        EXPECT_EQ(m_store->allKeys(), keysBefore) << "检查更新过程不应写配置";
        EXPECT_EQ(currentPage(), about);
        EXPECT_EQ(about->findChildren<GyanisScribe::Gui::SettingsRow *>().size(), 0);
    }

    /**
     * @brief 钉住紧凑窗宽下关于页的正文和动作都在壳内，状态可读且可滚到
     * @details 正文是富文本且会折行；检查按钮保持独立行，不把窗口最小宽撑大，也不横向裁掉状态链接。
     */
    TEST_F(MainWindowFixture, AboutContentAndActionsFitTheCompactShell)
    {
        makeWindow();
        m_window->setTrayMenuAvailable(true);
        m_window->open(MainWindowPage::About);
        settleEvents();
        m_window->resize(m_window->minimumWidth(), m_window->minimumHeight());
        settleEvents();
        auto *about = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
        ASSERT_NE(about, nullptr);
        auto *scroll = about->scrollArea();
        ASSERT_NE(scroll, nullptr);
        EXPECT_EQ(scroll->horizontalScrollBar()->maximum(), 0);
        auto *content = about->contentWidget();
        ASSERT_NE(content, nullptr);
        int buttons = 0;
        for (auto *button: content->findChildren<QAbstractButton *>())
        {
            if (button->isVisible())
            {
                ++buttons;
                const int right = button->mapTo(content, QPoint{button->width(), 0}).x();
                EXPECT_LE(right, content->width()) << button->accessibleName().toStdString();
            }
        }
        EXPECT_EQ(buttons, 1);
        QLabel *status = nullptr;
        int labels = 0;
        for (auto *label: content->findChildren<QLabel *>())
        {
            if (!label->isVisible())
            {
                continue;
            }
            ++labels;
            EXPECT_LE(label->mapTo(content, QPoint{label->width(), 0}).x(), content->width());
            if (label->objectName() == QStringLiteral("pageHint"))
            {
                status = label;
            }
        }
        ASSERT_NE(status, nullptr);
        ASSERT_GE(labels, 2);
        scroll->ensureWidgetVisible(status, 0, 0);
        settleEvents();
        const QRect visible{status->mapTo(scroll->viewport(), QPoint{0, 0}), status->size()};
        EXPECT_TRUE(QRect(QPoint{0, 0}, scroll->viewport()->size()).contains(visible)) << "状态行在最小宽下滚不到";
    }


namespace
{
    struct AboutUpdateControls
    {
        GyanisScribe::Gui::Button *check   = nullptr;
        GyanisScribe::Gui::Button *install = nullptr;
        QLabel                    *status  = nullptr;
    };

    [[nodiscard]] AboutUpdateControls aboutUpdateControls(GyanisScribe::Gui::SettingsPage *about)
    {
        AboutUpdateControls controls;
        for (auto *button: about->findChildren<QPushButton *>())
        {
            if (button->objectName() == QStringLiteral("updateInstallButton"))
            {
                controls.install = static_cast<GyanisScribe::Gui::Button *>(button); // 控制类没有 Q_OBJECT，但其按钮都从工厂里带轮廓创建
            }
            else if (button->accessibleName() == GyanisScribe::Base::uiText("检查更新"))
            {
                controls.check = static_cast<GyanisScribe::Gui::Button *>(button);
            }
        }
        for (auto *label: about->findChildren<QLabel *>())
        {
            if (label->objectName() == QStringLiteral("pageHint") && label->accessibleName() == GyanisScribe::Base::uiText("检查更新"))
            {
                controls.status = label;
            }
        }
        return controls;
    }

    [[nodiscard]] QByteArray releaseJsonWithInstaller(const QString &tag, const QString &pageUrl, const QString &assetName, const QString &assetUrl, const qint64 size, const QString &sha256)
    {
        return QStringLiteral(R"({"tag_name":"%1","html_url":"%2","assets":[{"name":"%3","browser_download_url":"%4","size":%5,"digest":"sha256:%6"}]})")
                .arg(tag, pageUrl, assetName, assetUrl, QString::number(size), sha256)
                .toUtf8();
    }

    [[nodiscard]] QString sha256HexOf(const QByteArray &payload)
    {
        return QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
    }

    // 测试写到真实缓存目录，所以只清理本用例那一个名字的成品与半成品，不动目录里别的东西
    void removeCachedInstaller(const QString &name)
    {
        std::error_code ignored;
        const std::filesystem::path directory = GyanisScribe::Base::Paths::cacheDirectory() / "Updates";
        std::filesystem::remove(directory / name.toStdWString(), ignored);
        std::filesystem::remove(directory / (name + QStringLiteral(".part")).toStdWString(), ignored);
    }

    constexpr auto kAboutInstallerName = "GyanisScribe-9.8.7-win64.exe";
    constexpr auto kAboutReleasePage   = "https://example.invalid/releases/v9.8.7/download";
    constexpr auto kAboutAssetUrl      = "https://example.invalid/download/GyanisScribe-9.8.7-win64.exe";
} // namespace

/**
 * @brief 钉住关于页从「发现带校验信息的安装包」到「下载、校验、启动安装」的完整闭环
 * @details 检查回应带合格 assets 才露出安装按钮；点击开始下载后按钮变取消，替身 finish 才交出字节；
 *          落盘文件的内容、路径、无 .part 与启动器收到的路径都要对得上，就绪检查真的被问过。
 */
TEST_F(MainWindowFixture, AboutOffersInPlaceUpdateThenDownloadsVerifiesAndLaunchesInstaller)
{
    ApplicationVersionGuard restoreVersion{QStringLiteral("1.2.3")};
    auto ownedNetwork = std::make_unique<OfflineUpdateNetwork>();
    auto *offline = ownedNetwork.get();
    m_updateNetwork = std::move(ownedNetwork);
    const QString runningVersion = QApplication::applicationVersion();
    const QString installerName = QString::fromLatin1(kAboutInstallerName);
    const QByteArray payload{"MZ GyanisScribe test installer payload"};
    const std::filesystem::path expectedPath = GyanisScribe::Base::Paths::cacheDirectory() / "Updates" / installerName.toStdWString();
    const QString expectedDisplay = QString::fromStdWString(expectedPath.wstring());
    removeCachedInstaller(installerName);
    const auto cleanup = qScopeGuard([&installerName] { removeCachedInstaller(installerName); });

    makeWindow();
    m_window->open(MainWindowPage::About);
    settleEvents();
    auto *about = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(about, nullptr);
    const AboutUpdateControls controls = aboutUpdateControls(about);
    ASSERT_NE(controls.check, nullptr);
    ASSERT_NE(controls.install, nullptr);
    ASSERT_NE(controls.status, nullptr);
    EXPECT_EQ(controls.install->accessibleName(), GyanisScribe::Base::uiText("下载并安装更新"));
    EXPECT_TRUE(controls.install->outlineVisible());
    EXPECT_FALSE(controls.install->isVisible()) << "没检查出新版本前不该露安装按钮";

    offline->queueReply(releaseJsonWithInstaller(QStringLiteral("v9.8.7"), QString::fromLatin1(kAboutReleasePage), installerName, QString::fromLatin1(kAboutAssetUrl), payload.size(), sha256HexOf(payload)));
    QTest::mouseClick(controls.check, Qt::LeftButton);
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{1});
    EXPECT_FALSE(controls.install->isVisible()) << "检查还没回来就不该露安装按钮";
    offline->replies().back()->finish();
    settleEvents();
    EXPECT_TRUE(controls.check->isEnabled());

    const GyanisScribe::App::UpdateAsset asset{installerName, QString::fromLatin1(kAboutAssetUrl), static_cast<qint64>(payload.size()), sha256HexOf(payload)};
    const GyanisScribe::App::UpdateVerdict offered = GyanisScribe::App::verdictFor(
            runningVersion, GyanisScribe::App::UpdateRelease{QStringLiteral("v9.8.7"), QString::fromLatin1(kAboutReleasePage), asset});
    ASSERT_TRUE(offered.hasNewer);
    ASSERT_TRUE(offered.installer.has_value());
    EXPECT_TRUE(controls.install->isVisible());
    EXPECT_TRUE(controls.install->isEnabled());
    EXPECT_EQ(controls.install->text(), GyanisScribe::Base::uiText("下载并安装"));
    EXPECT_EQ(controls.status->text(), updateStatusHtml(offered));
    EXPECT_NE(controls.status->text().indexOf(QStringLiteral("可以直接在软件里下载并安装")), -1) << controls.status->text().toStdString();

    int readinessQueries = 0;
    QStringList launched;
    m_window->setUpdateReadinessCheck([&readinessQueries]
    {
        ++readinessQueries;
        return QString{};
    });
    m_window->setUpdateInstallLauncherForTesting([&launched](const QString &path)
    {
        launched.append(path);
        return true;
    });
    const auto clearCallbacks = qScopeGuard([this]
    {
        m_window->setUpdateReadinessCheck({});
        m_window->setUpdateInstallLauncherForTesting({});
    });

    offline->queueReply(payload);
    controls.install->click();
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{2}) << "点下载并安装应发出一次安装包请求";
    OfflineUpdateReply *download = offline->replies().back();
    ASSERT_NE(download, nullptr);
    EXPECT_FALSE(download->isFinished());
    EXPECT_EQ(controls.install->text(), GyanisScribe::Base::uiText("取消下载"));
    EXPECT_NE(controls.status->text().indexOf(QStringLiteral("正在下载更新… 0%（")), -1) << controls.status->text().toStdString();
    EXPECT_TRUE(launched.isEmpty());
    EXPECT_EQ(readinessQueries, 0) << "下载还没完成不该问就绪";
    EXPECT_FALSE(std::filesystem::exists(expectedPath));

    download->finish();
    settleEvents();
    EXPECT_EQ(launched, QStringList{expectedDisplay});
    EXPECT_EQ(readinessQueries, 1);
    EXPECT_EQ(controls.status->text(), GyanisScribe::Base::uiText("正在启动安装程序…智录会关闭，安装完成后自动重新打开。"));
    ASSERT_TRUE(std::filesystem::exists(expectedPath));
    {
        QFile file{expectedDisplay};
        ASSERT_TRUE(file.open(QIODevice::ReadOnly));
        EXPECT_EQ(file.readAll(), payload);
    }
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path{expectedPath.wstring() + L".part"}));
    EXPECT_EQ(offline->replies().size(), std::size_t{2}) << "校验通过后不该再发请求";
    EXPECT_EQ(offline->unexpectedRequests(), 0);
    EXPECT_EQ(currentPage(), about);
}

/**
 * @brief 钉住就绪检查拦下安装时保留已校验的包、按钮变「安装更新」，原因清掉后再点只重试启动不重新下载
 * @details 忙的时候不能拉起安装程序也不能丢掉已下载的成品；再次点击必须重新问就绪，通过后直接启动。
 */
TEST_F(MainWindowFixture, AboutHoldsVerifiedInstallerUntilReadinessAllows)
{
    ApplicationVersionGuard restoreVersion{QStringLiteral("1.2.3")};
    auto ownedNetwork = std::make_unique<OfflineUpdateNetwork>();
    auto *offline = ownedNetwork.get();
    m_updateNetwork = std::move(ownedNetwork);
    const QString installerName = QString::fromLatin1(kAboutInstallerName);
    const QByteArray payload{"MZ GyanisScribe test installer payload"};
    const std::filesystem::path expectedPath = GyanisScribe::Base::Paths::cacheDirectory() / "Updates" / installerName.toStdWString();
    const QString expectedDisplay = QString::fromStdWString(expectedPath.wstring());
    removeCachedInstaller(installerName);
    const auto cleanup = qScopeGuard([&installerName] { removeCachedInstaller(installerName); });

    makeWindow();
    m_window->open(MainWindowPage::About);
    settleEvents();
    auto *about = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(about, nullptr);
    const AboutUpdateControls controls = aboutUpdateControls(about);
    ASSERT_NE(controls.check, nullptr);
    ASSERT_NE(controls.install, nullptr);
    ASSERT_NE(controls.status, nullptr);

    QString reason = QStringLiteral("正在录屏，请先结束当前录制");
    int readinessQueries = 0;
    QStringList launched;
    m_window->setUpdateReadinessCheck([&reason, &readinessQueries]
    {
        ++readinessQueries;
        return reason;
    });
    m_window->setUpdateInstallLauncherForTesting([&launched](const QString &path)
    {
        launched.append(path);
        return true;
    });
    const auto clearCallbacks = qScopeGuard([this]
    {
        m_window->setUpdateReadinessCheck({});
        m_window->setUpdateInstallLauncherForTesting({});
    });

    offline->queueReply(releaseJsonWithInstaller(QStringLiteral("v9.8.7"), QString::fromLatin1(kAboutReleasePage), installerName, QString::fromLatin1(kAboutAssetUrl), payload.size(), sha256HexOf(payload)));
    QTest::mouseClick(controls.check, Qt::LeftButton);
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{1});
    offline->replies().back()->finish();
    settleEvents();
    ASSERT_TRUE(controls.install->isVisible());
    offline->queueReply(payload);
    controls.install->click();
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{2});
    offline->replies().back()->finish();
    settleEvents();

    EXPECT_TRUE(launched.isEmpty()) << "就绪检查没通过不该拉起安装程序";
    EXPECT_EQ(readinessQueries, 1);
    EXPECT_EQ(controls.status->text(), QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("更新已下载并通过校验，但现在还不能安装：{}"), reason.toStdString()).c_str()));
    EXPECT_EQ(controls.install->text(), GyanisScribe::Base::uiText("安装更新"));
    EXPECT_TRUE(std::filesystem::exists(expectedPath)) << "被就绪检查拦下时已校验的包要留着";
    EXPECT_EQ(offline->replies().size(), std::size_t{2}) << "拦下后不该自动重下";

    reason.clear();
    controls.install->click();
    settleEvents();
    EXPECT_EQ(readinessQueries, 2) << "再次点安装要重新问就绪";
    EXPECT_EQ(launched, QStringList{expectedDisplay});
    EXPECT_EQ(controls.status->text(), GyanisScribe::Base::uiText("正在启动安装程序…智录会关闭，安装完成后自动重新打开。"));
    EXPECT_EQ(offline->replies().size(), std::size_t{2}) << "已有校验通过的路径时应直接重试启动，不重新下载";
    EXPECT_EQ(offline->unexpectedRequests(), 0);
}

/**
 * @brief 钉住启动器返回失败时给出中文说明与路径、按钮变「重试安装」，再点只重新启动不重新下载
 * @details 未注入就绪检查时默认视为就绪；第一次启动失败后成品仍在，第二次启动成功才报正在启动。
 */
TEST_F(MainWindowFixture, AboutOffersRetryWhenInstallerFailsToStart)
{
    ApplicationVersionGuard restoreVersion{QStringLiteral("1.2.3")};
    auto ownedNetwork = std::make_unique<OfflineUpdateNetwork>();
    auto *offline = ownedNetwork.get();
    m_updateNetwork = std::move(ownedNetwork);
    const QString installerName = QString::fromLatin1(kAboutInstallerName);
    const QByteArray payload{"MZ GyanisScribe test installer payload"};
    const std::filesystem::path expectedPath = GyanisScribe::Base::Paths::cacheDirectory() / "Updates" / installerName.toStdWString();
    const QString expectedDisplay = QString::fromStdWString(expectedPath.wstring());
    removeCachedInstaller(installerName);
    const auto cleanup = qScopeGuard([&installerName] { removeCachedInstaller(installerName); });

    makeWindow();
    m_window->open(MainWindowPage::About);
    settleEvents();
    auto *about = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(about, nullptr);
    const AboutUpdateControls controls = aboutUpdateControls(about);
    ASSERT_NE(controls.check, nullptr);
    ASSERT_NE(controls.install, nullptr);
    ASSERT_NE(controls.status, nullptr);

    QStringList launched;
    m_window->setUpdateInstallLauncherForTesting([&launched](const QString &path)
    {
        launched.append(path);
        return launched.size() > 1;
    });
    const auto clearCallbacks = qScopeGuard([this]
    {
        m_window->setUpdateReadinessCheck({});
        m_window->setUpdateInstallLauncherForTesting({});
    });

    offline->queueReply(releaseJsonWithInstaller(QStringLiteral("v9.8.7"), QString::fromLatin1(kAboutReleasePage), installerName, QString::fromLatin1(kAboutAssetUrl), payload.size(), sha256HexOf(payload)));
    QTest::mouseClick(controls.check, Qt::LeftButton);
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{1});
    offline->replies().back()->finish();
    settleEvents();
    ASSERT_TRUE(controls.install->isVisible());
    offline->queueReply(payload);
    controls.install->click();
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{2});
    offline->replies().back()->finish();
    settleEvents();

    EXPECT_EQ(launched, QStringList{expectedDisplay});
    EXPECT_EQ(controls.status->text(), QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("安装程序没能启动（可能取消了管理员授权）。请重试，或手动运行：{}"), expectedDisplay.toStdString()).c_str()));
    EXPECT_EQ(controls.install->text(), GyanisScribe::Base::uiText("重试安装"));
    EXPECT_TRUE(std::filesystem::exists(expectedPath));

    controls.install->click();
    settleEvents();
    EXPECT_EQ(launched, QStringList({expectedDisplay, expectedDisplay}));
    EXPECT_EQ(controls.status->text(), GyanisScribe::Base::uiText("正在启动安装程序…智录会关闭，安装完成后自动重新打开。"));
    EXPECT_EQ(offline->replies().size(), std::size_t{2}) << "重试安装不该重新下载";
    EXPECT_EQ(offline->unexpectedRequests(), 0);
}

/**
 * @brief 钉住下载内容与清单哈希不符时阻止启动、报中文校验失败并删掉 .part，按钮变「重试下载」且能再次发起下载
 * @details 哈希必须真的算了才会失败：同样字节的合格摘要对照留在上面成功用例里；服务端内容没变时重试仍会失败。
 */
TEST_F(MainWindowFixture, AboutRejectsTamperedDownloadAndRetriesDownload)
{
    ApplicationVersionGuard restoreVersion{QStringLiteral("1.2.3")};
    auto ownedNetwork = std::make_unique<OfflineUpdateNetwork>();
    auto *offline = ownedNetwork.get();
    m_updateNetwork = std::move(ownedNetwork);
    const QString installerName = QString::fromLatin1(kAboutInstallerName);
    const QByteArray payload{"MZ GyanisScribe test installer payload"};
    const QString tamperedDigest = sha256HexOf(QByteArray{"different bytes"});
    const std::filesystem::path expectedPath = GyanisScribe::Base::Paths::cacheDirectory() / "Updates" / installerName.toStdWString();
    removeCachedInstaller(installerName);
    const auto cleanup = qScopeGuard([&installerName] { removeCachedInstaller(installerName); });

    makeWindow();
    m_window->open(MainWindowPage::About);
    settleEvents();
    auto *about = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(about, nullptr);
    const AboutUpdateControls controls = aboutUpdateControls(about);
    ASSERT_NE(controls.check, nullptr);
    ASSERT_NE(controls.install, nullptr);
    ASSERT_NE(controls.status, nullptr);

    QStringList launched;
    m_window->setUpdateInstallLauncherForTesting([&launched](const QString &path)
    {
        launched.append(path);
        return true;
    });
    const auto clearCallbacks = qScopeGuard([this]
    {
        m_window->setUpdateReadinessCheck({});
        m_window->setUpdateInstallLauncherForTesting({});
    });

    offline->queueReply(releaseJsonWithInstaller(QStringLiteral("v9.8.7"), QString::fromLatin1(kAboutReleasePage), installerName, QString::fromLatin1(kAboutAssetUrl), payload.size(), tamperedDigest));
    QTest::mouseClick(controls.check, Qt::LeftButton);
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{1});
    offline->replies().back()->finish();
    settleEvents();
    ASSERT_TRUE(controls.install->isVisible());
    offline->queueReply(payload);
    controls.install->click();
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{2});
    ASSERT_FALSE(offline->replies().back()->isFinished());
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path{expectedPath.wstring() + L".part"}));
    offline->replies().back()->finish();
    settleEvents();

    EXPECT_TRUE(launched.isEmpty()) << "哈希不符的包不能交给启动器";
    EXPECT_EQ(controls.status->text(), GyanisScribe::Base::uiText("更新包校验失败（SHA-256 不一致）：请重试下载"));
    EXPECT_EQ(controls.install->text(), GyanisScribe::Base::uiText("重试下载"));
    EXPECT_FALSE(std::filesystem::exists(expectedPath));
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path{expectedPath.wstring() + L".part"})) << "校验失败要删掉半成品";

    offline->queueReply(payload);
    controls.install->click();
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{3}) << "失败后再次点击应重新发起下载";
    EXPECT_EQ(controls.install->text(), GyanisScribe::Base::uiText("取消下载"));
    EXPECT_NE(controls.status->text().indexOf(QStringLiteral("正在下载更新… 0%（")), -1) << controls.status->text().toStdString();
    offline->replies().back()->finish();
    settleEvents();
    EXPECT_TRUE(launched.isEmpty());
    EXPECT_EQ(controls.install->text(), GyanisScribe::Base::uiText("重试下载"));
    EXPECT_EQ(offline->unexpectedRequests(), 0);
}

/**
 * @brief 钉住下载中点同一按钮是取消：回应被中止、.part 删掉、文案与状态复位，再点能重新下载并完成安装
 * @details 取消不是失败也不该拉起安装程序；重启后的下载才把校验通过的路径交给启动器。
 */
TEST_F(MainWindowFixture, AboutCancelsDownloadAndCanStartAgain)
{
    ApplicationVersionGuard restoreVersion{QStringLiteral("1.2.3")};
    auto ownedNetwork = std::make_unique<OfflineUpdateNetwork>();
    auto *offline = ownedNetwork.get();
    m_updateNetwork = std::move(ownedNetwork);
    const QString installerName = QString::fromLatin1(kAboutInstallerName);
    const QByteArray payload{"MZ GyanisScribe test installer payload"};
    const std::filesystem::path expectedPath = GyanisScribe::Base::Paths::cacheDirectory() / "Updates" / installerName.toStdWString();
    const QString expectedDisplay = QString::fromStdWString(expectedPath.wstring());
    removeCachedInstaller(installerName);
    const auto cleanup = qScopeGuard([&installerName] { removeCachedInstaller(installerName); });

    makeWindow();
    m_window->open(MainWindowPage::About);
    settleEvents();
    auto *about = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(about, nullptr);
    const AboutUpdateControls controls = aboutUpdateControls(about);
    ASSERT_NE(controls.check, nullptr);
    ASSERT_NE(controls.install, nullptr);
    ASSERT_NE(controls.status, nullptr);

    QStringList launched;
    m_window->setUpdateInstallLauncherForTesting([&launched](const QString &path)
    {
        launched.append(path);
        return true;
    });
    const auto clearCallbacks = qScopeGuard([this]
    {
        m_window->setUpdateReadinessCheck({});
        m_window->setUpdateInstallLauncherForTesting({});
    });

    offline->queueReply(releaseJsonWithInstaller(QStringLiteral("v9.8.7"), QString::fromLatin1(kAboutReleasePage), installerName, QString::fromLatin1(kAboutAssetUrl), payload.size(), sha256HexOf(payload)));
    QTest::mouseClick(controls.check, Qt::LeftButton);
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{1});
    offline->replies().back()->finish();
    settleEvents();
    ASSERT_TRUE(controls.install->isVisible());
    offline->queueReply(payload);
    controls.install->click();
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{2});
    OfflineUpdateReply *cancelled = offline->replies().back();
    ASSERT_FALSE(cancelled->isFinished());
    EXPECT_EQ(controls.install->text(), GyanisScribe::Base::uiText("取消下载"));
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path{expectedPath.wstring() + L".part"}));

    controls.install->click();
    settleEvents();
    EXPECT_TRUE(cancelled->isFinished());
    EXPECT_EQ(controls.status->text(), GyanisScribe::Base::uiText("已取消下载更新。"));
    EXPECT_EQ(controls.install->text(), GyanisScribe::Base::uiText("下载并安装"));
    EXPECT_TRUE(launched.isEmpty());
    EXPECT_FALSE(std::filesystem::exists(expectedPath));
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path{expectedPath.wstring() + L".part"})) << "取消要删掉半成品";

    offline->queueReply(payload);
    controls.install->click();
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{3}) << "取消后再次点击应重新下载";
    ASSERT_FALSE(offline->replies().back()->isFinished());
    offline->replies().back()->finish();
    settleEvents();
    EXPECT_EQ(launched, QStringList{expectedDisplay});
    EXPECT_EQ(controls.status->text(), GyanisScribe::Base::uiText("正在启动安装程序…智录会关闭，安装完成后自动重新打开。"));
    EXPECT_EQ(offline->unexpectedRequests(), 0);
}

/**
 * @brief 钉住主窗关掉（只是隐藏）后不再替用户完成安装并退出：下载中藏窗要取消下载，回到可重下的状态
 * @details 关窗走默认 QWidget 隐藏、进程留在托盘：若下载完成槽照样拉起安装器，用户关掉的设置窗会突然变成安装并退出。
 *          这里在下载中调 hide()，再尝试把旧回复 finish 掉，launcher 不许被调，半成品要被清掉，重开主窗还能从头下。
 */
TEST_F(MainWindowFixture, AboutHideCancelsRunningUpdateDownload)
{
    ApplicationVersionGuard restoreVersion{QStringLiteral("1.2.3")};
    auto ownedNetwork = std::make_unique<OfflineUpdateNetwork>();
    auto *offline = ownedNetwork.get();
    m_updateNetwork = std::move(ownedNetwork);
    const QString installerName = QString::fromLatin1(kAboutInstallerName);
    const QByteArray payload{"MZ GyanisScribe test installer payload"};
    const std::filesystem::path expectedPath = GyanisScribe::Base::Paths::cacheDirectory() / "Updates" / installerName.toStdWString();
    const QString expectedDisplay = QString::fromStdWString(expectedPath.wstring());
    removeCachedInstaller(installerName);
    const auto cleanup = qScopeGuard([&installerName] { removeCachedInstaller(installerName); });

    makeWindow();
    m_window->open(MainWindowPage::About);
    settleEvents();
    auto *about = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(about, nullptr);
    const AboutUpdateControls controls = aboutUpdateControls(about);
    ASSERT_NE(controls.check, nullptr);
    ASSERT_NE(controls.install, nullptr);
    ASSERT_NE(controls.status, nullptr);

    QStringList launched;
    m_window->setUpdateInstallLauncherForTesting([&launched](const QString &path)
    {
        launched.append(path);
        return true;
    });
    const auto clearCallbacks = qScopeGuard([this]
    {
        m_window->setUpdateReadinessCheck({});
        m_window->setUpdateInstallLauncherForTesting({});
    });

    offline->queueReply(releaseJsonWithInstaller(QStringLiteral("v9.8.7"), QString::fromLatin1(kAboutReleasePage), installerName, QString::fromLatin1(kAboutAssetUrl), payload.size(), sha256HexOf(payload)));
    QTest::mouseClick(controls.check, Qt::LeftButton);
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{1});
    offline->replies().back()->finish();
    settleEvents();
    ASSERT_TRUE(controls.install->isVisible());
    offline->queueReply(payload);
    controls.install->click();
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{2});
    QPointer<OfflineUpdateReply> abandoned = offline->replies().back();
    ASSERT_FALSE(abandoned.isNull());
    ASSERT_FALSE(abandoned->isFinished());
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path{expectedPath.wstring() + L".part"}));

    // 关掉设置窗 == 隐藏（进程还在托盘里），下载必须在此时收手
    m_window->hide();
    settleEvents();
    EXPECT_FALSE(m_window->isVisible());
    EXPECT_TRUE(abandoned.isNull() || abandoned->isFinished()) << "藏窗后旧下载还挂着";
    EXPECT_EQ(controls.status->text(), GyanisScribe::Base::uiText("已取消下载更新。"));
    EXPECT_EQ(controls.install->text(), GyanisScribe::Base::uiText("下载并安装"));
    EXPECT_TRUE(launched.isEmpty()) << "窗口已隐藏，不许自动拉起安装器";
    EXPECT_FALSE(std::filesystem::exists(expectedPath));
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path{expectedPath.wstring() + L".part"})) << "藏窗取消要删掉半成品";
    // 旧回应随取消失效：被销毁，或结束信号这时才到，都不能触发安装
    if (!abandoned.isNull())
    {
        abandoned->finish();
    }
    settleEvents();
    EXPECT_TRUE(launched.isEmpty());
    EXPECT_FALSE(std::filesystem::exists(expectedPath));

    // 从托盘重新打开：页还在，按钮回到可下载态，能从头再来一轮并正常启动
    m_window->open(MainWindowPage::About);
    settleEvents();
    ASSERT_TRUE(m_window->isVisible());
    EXPECT_EQ(controls.install->text(), GyanisScribe::Base::uiText("下载并安装"));
    offline->queueReply(payload);
    controls.install->click();
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{3}) << "重新打开后应能重新下载";
    ASSERT_FALSE(offline->replies().back()->isFinished());
    offline->replies().back()->finish();
    settleEvents();
    EXPECT_EQ(launched, QStringList{expectedDisplay});
    EXPECT_EQ(offline->unexpectedRequests(), 0);
}

/**
 * @brief 钉住检查结果没有合格安装包时安装按钮保持隐藏，并保留旧的发布页链接文案
 * @details 先让一轮带合格安装包的检查露出按钮，再点检查：进行中就隐藏，回来后没有安装包也继续隐藏。
 */
TEST_F(MainWindowFixture, AboutHidesInstallActionWhenCheckFindsNoVerifiedInstaller)
{
    ApplicationVersionGuard restoreVersion{QStringLiteral("1.2.3")};
    auto ownedNetwork = std::make_unique<OfflineUpdateNetwork>();
    auto *offline = ownedNetwork.get();
    m_updateNetwork = std::move(ownedNetwork);
    const QString runningVersion = QApplication::applicationVersion();
    const QString installerName = QString::fromLatin1(kAboutInstallerName);
    const QByteArray payload{"MZ GyanisScribe test installer payload"};
    makeWindow();
    m_window->open(MainWindowPage::About);
    settleEvents();
    auto *about = qobject_cast<GyanisScribe::Gui::SettingsPage *>(currentPage());
    ASSERT_NE(about, nullptr);
    const AboutUpdateControls controls = aboutUpdateControls(about);
    ASSERT_NE(controls.check, nullptr);
    ASSERT_NE(controls.install, nullptr);
    ASSERT_NE(controls.status, nullptr);

    offline->queueReply(releaseJsonWithInstaller(QStringLiteral("v9.8.7"), QString::fromLatin1(kAboutReleasePage), installerName, QString::fromLatin1(kAboutAssetUrl), payload.size(), sha256HexOf(payload)));
    QTest::mouseClick(controls.check, Qt::LeftButton);
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{1});
    offline->replies().back()->finish();
    settleEvents();
    ASSERT_TRUE(controls.install->isVisible());

    const QString currentRelease = QStringLiteral("v1.2.3");
    const QString currentLink = QStringLiteral("https://example.invalid/releases/v1.2.3");
    offline->queueReply(QByteArray{R"({"tag_name":"v1.2.3","html_url":"https://example.invalid/releases/v1.2.3"})"});
    QTest::mouseClick(controls.check, Qt::LeftButton);
    settleEvents();
    ASSERT_EQ(offline->replies().size(), std::size_t{2});
    EXPECT_FALSE(controls.install->isVisible()) << "重新检查时上一轮的安装入口要收掉";
    EXPECT_FALSE(controls.check->isEnabled());
    offline->replies().back()->finish();
    settleEvents();
    EXPECT_TRUE(controls.check->isEnabled());
    EXPECT_FALSE(controls.install->isVisible());
    const GyanisScribe::App::UpdateVerdict latest = GyanisScribe::App::verdictFor(
            runningVersion, GyanisScribe::App::UpdateRelease{currentRelease, currentLink});
    EXPECT_EQ(controls.status->text(), updateStatusHtml(latest));
    EXPECT_EQ(controls.status->text(), GyanisScribe::Base::uiText("已是最新（1.2.3）"));
    EXPECT_EQ(offline->unexpectedRequests(), 0);
}

    /**
     * @brief 钉住回溯设置写失败时界面回到配置真实值、有可见 Danger 与 tooltip，协调器读到的仍是真实配置
     * @details 只断言写盘失败不够：假成功最容易落在「界面勾着/数字变了，配置与协调器却停在旧值」上。
     *          所以四条线一起看：控件回滚、提示挂到控件 tooltip 并冒出一条 Danger 气泡、配置未变、协调器读数未变。
     */
    TEST_F(MainWindowFixture, RewindSettingsRollBackAndReportWhenStoreRejectsWrites)
    {
        auto failing = std::make_unique<FailingSettingsStore>(m_directory / "settings.ini");
        FailingSettingsStore *store = failing.get();
        m_theme.reset();
        m_store = std::move(failing);
        m_theme = std::make_unique<ThemeManager>(*m_store);
        m_theme->applyFromSettings();
        ASSERT_TRUE(store->setValue(GyanisScribe::Core::kRewindEnabled, true).has_value());
        ASSERT_TRUE(store->setValue(GyanisScribe::Core::kRewindBufferSeconds, 15).has_value());
        // 帧率下拉只摆最低/默认/最高三档（2/5/10），存一个下拉里选得到的非默认值
        ASSERT_TRUE(store->setValue(GyanisScribe::Core::kRewindFrameRate, 2).has_value());
        ASSERT_TRUE(store->setValue(GyanisScribe::Core::kRewindExcludeProcesses, QStringLiteral("keepass.exe")).has_value());
        store->failWrites = true;

        makeWindow();
        m_window->open(MainWindowPage::Capture);
        settleEvents();

        auto *enabled = m_window->findChild<QCheckBox *>(QStringLiteral("rewindEnabled"));
        auto *seconds = m_window->findChild<QSpinBox *>(QStringLiteral("rewindBufferSeconds"));
        auto *rate    = m_window->findChild<QComboBox *>(QStringLiteral("rewindFrameRate"));
        auto *exclude = m_window->findChild<QLineEdit *>(QStringLiteral("rewindExcludeProcesses"));
        ASSERT_NE(enabled, nullptr);
        ASSERT_NE(seconds, nullptr);
        ASSERT_NE(rate, nullptr);
        ASSERT_NE(exclude, nullptr);
        ASSERT_TRUE(enabled->isChecked());
        ASSERT_EQ(seconds->value(), 15);
        ASSERT_EQ(rate->currentData().toInt(), 2);
        ASSERT_EQ(exclude->text(), QStringLiteral("keepass.exe"));

        QStringList                            messages;
        QList<GyanisScribe::Gui::ToastKind>    kinds;
        QObject                                receiver;
        QObject::connect(m_window.get(), &MainWindow::messageForUser, &receiver,
                         [&](const QString &message, const GyanisScribe::Gui::ToastKind kind)
                         {
                             messages.append(message);
                             kinds.append(kind);
                         });

        NoSessionPlatform   platform;
        UnusedCaptureSource source;
        GyanisScribe::App::RewindCoordinator coordinator{GyanisScribe::App::RewindCoordinator::Dependencies{source, platform, *m_store, nullptr}};
        coordinator.reloadFromSettings();
        const GyanisScribe::Core::RewindConfig realConfig = coordinator.configForTesting();
        ASSERT_TRUE(realConfig.enabled);
        ASSERT_EQ(realConfig.bufferSeconds, 15);
        ASSERT_EQ(realConfig.frameRate, 2);
        ASSERT_EQ(realConfig.excludedProcesses, QStringList{QStringLiteral("keepass.exe")});

        const auto expectLastDanger = [&]()
        {
            ASSERT_FALSE(kinds.isEmpty());
            EXPECT_EQ(kinds.last(), GyanisScribe::Gui::ToastKind::Danger);
            EXPECT_EQ(messages.last(), store->message);
            EXPECT_FALSE(messages.last().isEmpty());
        };
        const auto expectCoordinatorOnRealConfig = [&]()
        {
            EXPECT_EQ(coordinator.configForTesting().enabled, realConfig.enabled);
            EXPECT_EQ(coordinator.configForTesting().bufferSeconds, realConfig.bufferSeconds);
            EXPECT_EQ(coordinator.configForTesting().frameRate, realConfig.frameRate);
            EXPECT_EQ(coordinator.configForTesting().excludedProcesses, realConfig.excludedProcesses);
        };

        // 关开关：写 false 失败，勾必须弹回 true，配置仍是 true，协调器仍按真实配置看
        enabled->setChecked(false);
        EXPECT_TRUE(enabled->isChecked()) << "写失败后勾还停在 false：界面显示已关闭而协调器仍按开启状态走";
        EXPECT_EQ(enabled->toolTip(), store->message) << "写失败原因没有挂在控件提示上";
        expectLastDanger();
        EXPECT_TRUE(store->boolValue(GyanisScribe::Core::kRewindEnabled, false));
        expectCoordinatorOnRealConfig();

        // 缓冲时长：写失败回到 15，不是默认 10，也不是用户刚填的 20
        kinds.clear();
        messages.clear();
        seconds->setValue(20);
        EXPECT_EQ(seconds->value(), 15) << "写失败后数字框没有回到配置里的真实值 15";
        EXPECT_EQ(seconds->toolTip(), store->message);
        expectLastDanger();
        EXPECT_EQ(store->intValue(GyanisScribe::Core::kRewindBufferSeconds, 0), 15);
        expectCoordinatorOnRealConfig();

        // 帧率：写失败回到 2，不是默认 5，也不是用户刚选的 10
        kinds.clear();
        messages.clear();
        ASSERT_GE(rate->findData(10), 0);
        rate->setCurrentIndex(rate->findData(10));
        EXPECT_EQ(rate->currentData().toInt(), 2) << "写失败后帧率下拉没有回到配置里的真实值 2";
        EXPECT_EQ(rate->toolTip(), store->message);
        expectLastDanger();
        EXPECT_EQ(store->intValue(GyanisScribe::Core::kRewindFrameRate, 0), 2);
        expectCoordinatorOnRealConfig();

        // 排除名单：合法的新名单写失败，原文回到配置里的 keepass.exe
        kinds.clear();
        messages.clear();
        exclude->setText(QStringLiteral("notepad.exe"));
        emit exclude->editingFinished();
        EXPECT_EQ(exclude->text(), QStringLiteral("keepass.exe")) << "写失败后排除名单没有回到配置里的原文";
        EXPECT_EQ(exclude->toolTip(), store->message);
        expectLastDanger();
        EXPECT_EQ(store->stringValue(GyanisScribe::Core::kRewindExcludeProcesses, QString{}), QStringLiteral("keepass.exe"));
        expectCoordinatorOnRealConfig();
        EXPECT_GE(store->rejected, 4) << "四次改动都应真正走到写盘并被拒，不能让控件改值本身被信号屏蔽掉";
    }

    /**
     * @brief 钉住开启回溯的确认之后写盘失败同样把勾弹回未勾选，并给出 Danger 与 tooltip
     * @details 开启这一向多一步隐私确认，最容易漏掉的是「确认通过就当成功」；这里让确认框点「是」后写盘失败，
     *          断言回到真实配置 false。
     */
    TEST_F(MainWindowFixture, RewindEnableFailureAfterConfirmationRollsBackToOff)
    {
        auto failing = std::make_unique<FailingSettingsStore>(m_directory / "settings.ini");
        FailingSettingsStore *store = failing.get();
        m_theme.reset();
        m_store = std::move(failing);
        m_theme = std::make_unique<ThemeManager>(*m_store);
        m_theme->applyFromSettings();
        store->failWrites = true;

        makeWindow();
        m_window->open(MainWindowPage::Capture);
        settleEvents();

        auto *enabled = m_window->findChild<QCheckBox *>(QStringLiteral("rewindEnabled"));
        ASSERT_NE(enabled, nullptr);
        ASSERT_FALSE(enabled->isChecked());
        QStringList                         messages;
        QList<GyanisScribe::Gui::ToastKind> kinds;
        QObject                             receiver;
        QObject::connect(m_window.get(), &MainWindow::messageForUser, &receiver,
                         [&](const QString &message, const GyanisScribe::Gui::ToastKind kind)
                         {
                             messages.append(message);
                             kinds.append(kind);
                         });

        int    driven = 0;
        QTimer driver;
        driver.setInterval(1);
        QObject::connect(&driver, &QTimer::timeout, &driver,
                         [&]
                         {
                             auto *dialog = qobject_cast<GyanisScribe::Gui::MessageDialog *>(QApplication::activeModalWidget());
                             if (dialog == nullptr)
                             {
                                 return;
                             }
                             auto *button = dialog->findChild<QPushButton *>(QStringLiteral("messageDialogConfirm"));
                             if (button == nullptr)
                             {
                                 return;
                             }
                             button->click();
                             ++driven;
                             driver.stop();
                         });
        driver.start();
        enabled->setChecked(true);
        driver.stop();
        ASSERT_EQ(driven, 1) << "隐私确认框没被驱动到：开关可能绕过了确认直接生效";

        EXPECT_FALSE(enabled->isChecked()) << "确认后写盘失败仍勾着：界面说已开启，配置与协调器其实还是关的";
        EXPECT_EQ(enabled->toolTip(), store->message);
        ASSERT_FALSE(kinds.isEmpty());
        EXPECT_EQ(kinds.last(), GyanisScribe::Gui::ToastKind::Danger);
        EXPECT_EQ(messages.last(), store->message);
        EXPECT_FALSE(store->boolValue(GyanisScribe::Core::kRewindEnabled, false));
        EXPECT_GE(store->rejected, 1);
    }

    /**
     * @brief 钉住色板导出：注入写失败时只有 Danger、不写成功日志/成功气泡、目标文件不出现；注入恢复后才 Success
     * @details write/close 的返回值原先被丢掉，半写或设备报错也照样弹「已导出」。
     */
    TEST_F(MainWindowFixture, PaletteExportReportsFailureAndOnlySucceedsAfterFullWrite)
    {
        makeWindow();
        m_window.reset();
        auto window = std::make_unique<PaletteExportWindow>(*m_store, *m_theme, *m_icons, *m_historyStore, *m_memoryIndex, m_capabilities, *m_integration, nullptr, m_updateNetwork.get());
        window->setAttribute(Qt::WA_DontShowOnScreen);
        auto *paletteWindow = window.get();
        m_window = std::move(window);
        paletteWindow->open(MainWindowPage::Annotation);
        settleEvents();

        QStringList                         messages;
        QList<GyanisScribe::Gui::ToastKind> kinds;
        QObject                             receiver;
        QObject::connect(m_window.get(), &MainWindow::messageForUser, &receiver,
                         [&](const QString &message, const GyanisScribe::Gui::ToastKind kind)
                         {
                             messages.append(message);
                             kinds.append(kind);
                         });
        const QString path = QString::fromStdWString((m_directory / "palette.txt").wstring());
        paletteWindow->fail = true;
        paletteWindow->exportPaletteToFile(path);
        EXPECT_EQ(paletteWindow->attempts, 1);
        ASSERT_EQ(kinds.size(), 1);
        EXPECT_EQ(kinds.last(), GyanisScribe::Gui::ToastKind::Danger);
        EXPECT_EQ(messages.last(), GyanisScribe::Base::uiText("无法写入色板文件：目标路径不可写。请选择可写目录后重试。"));
        EXPECT_FALSE(QFileInfo::exists(path)) << "写失败却生成了目标文件";
        EXPECT_TRUE(paletteWindow->written.isEmpty());

        paletteWindow->fail = false;
        paletteWindow->exportPaletteToFile(path);
        EXPECT_EQ(paletteWindow->attempts, 2);
        ASSERT_EQ(kinds.size(), 2);
        EXPECT_EQ(kinds.last(), GyanisScribe::Gui::ToastKind::Success);
        EXPECT_FALSE(paletteWindow->written.isEmpty());
        EXPECT_TRUE(QFileInfo::exists(path));
    }

    /**
     * @brief 钉住默认写盘路径在目标打不开时也只给 Danger、不弹 Success
     * @details 拿目录当目标文件：QFile 打不开写句柄，这是不依赖权限位也能稳定复现的真实失败。
     */
    TEST_F(MainWindowFixture, PaletteExportThroughDefaultWriterReportsFailureOnUnwritableTarget)
    {
        makeWindow();
        m_window->open(MainWindowPage::Annotation);
        settleEvents();
        QStringList                         messages;
        QList<GyanisScribe::Gui::ToastKind> kinds;
        QObject                             receiver;
        QObject::connect(m_window.get(), &MainWindow::messageForUser, &receiver,
                         [&](const QString &message, const GyanisScribe::Gui::ToastKind kind)
                         {
                             messages.append(message);
                             kinds.append(kind);
                         });
        const QString directoryPath = QString::fromStdWString(m_directory.wstring());
        m_window->exportPaletteToFile(directoryPath);
        ASSERT_EQ(kinds.size(), 1);
        EXPECT_EQ(kinds.last(), GyanisScribe::Gui::ToastKind::Danger);
        EXPECT_EQ(messages.last(), GyanisScribe::Base::uiText("无法写入色板文件：目标路径不可写。请选择可写目录后重试。"));
        EXPECT_TRUE(QFileInfo(directoryPath).isDir()) << "判据前提：目标确实是打不开写的目录";
    }

    /**
     * @brief 钉住设置页按需搭：建窗后只有第一页，打开别的页才建且每页只建一次，导航行先摆全
     * @details 启动时同步搭满 11 页会把录屏设备探测等构造代价全压到首帧前；这里按「页面指针不变、堆叠页数只在首次打开时加一」判懒加载。
     */
    TEST_F(MainWindowFixture, SettingsPagesAreBuiltOnDemandAndStaySingleInstance)
    {
        makeWindow();
        auto *pages = stack();
        ASSERT_NE(pages, nullptr);
        ASSERT_NE(nav(), nullptr);
        const auto table = pageChoices();
        ASSERT_EQ(table.size(), 11U);
        EXPECT_EQ(nav()->visiblePageIds().size(), 11);
        EXPECT_EQ(pages->count(), 2) << "建窗只该先把占位空态与第一页放进堆叠";
        EXPECT_EQ(m_window->findChildren<GyanisScribe::Gui::SettingsPage *>().size(), 1);
        ASSERT_NE(browser()->currentPage(), nullptr);
        QWidget *general = browser()->currentPage();
        ASSERT_EQ(pages->currentWidget(), general);

        for (std::size_t index = 1; index < table.size(); ++index)
        {
            m_window->open(table[index].page);
            settleEvents();
            GyanisScribe::Gui::SettingsPage *page = browser()->currentPage();
            ASSERT_NE(page, nullptr) << "打开第 " << index << " 页后没有当前页";
            EXPECT_EQ(pages->currentWidget(), page);
            EXPECT_EQ(nav()->currentPageId(), QVariant::fromValue(static_cast<int>(table[index].page)));
            EXPECT_EQ(pages->count(), static_cast<int>(index) + 2) << "打开第 " << index << " 页后堆叠页数应只多一页";
            QWidget *again = nullptr;
            m_window->open(table[index].page);
            settleEvents();
            again = browser()->currentPage();
            EXPECT_EQ(again, page) << "同一页再次打开时被重建了，页面状态会丢";
            EXPECT_EQ(pages->count(), static_cast<int>(index) + 2);
        }
        EXPECT_EQ(pages->count(), static_cast<int>(table.size()) + 1);
        EXPECT_EQ(m_window->findChildren<GyanisScribe::Gui::SettingsPage *>().size(), static_cast<int>(table.size()));
        m_window->open(MainWindowPage::General);
        settleEvents();
        EXPECT_EQ(browser()->currentPage(), general) << "切回常规页时换了控件";
    }

    /**
     * @brief 钉住搜索能命中尚未打开过的页并在清空后恢复；无匹配时停在空态且不改当前页
     * @details 懒加载后搜索必须先确保页面已搭，再用真实控件做匹配；只按标题猜会漏掉分区内的条目。
     */
    TEST_F(MainWindowFixture, SettingsSearchFindsLazyPagesAndKeepsCurrentOnNoMatch)
    {
        makeWindow();
        ASSERT_EQ(stack()->count(), 2);
        browser()->searchEdit()->setText(GyanisScribe::Base::uiText("配色方案"));
        settleEvents();
        EXPECT_EQ(browser()->currentPageId(), QVariant::fromValue(static_cast<int>(MainWindowPage::Theme)));
        EXPECT_NE(browser()->currentPage(), nullptr);
        EXPECT_EQ(stack()->count(), 12) << "搜索需要真实页面做匹配，未打开的页应被补齐";
        const auto themeId = browser()->currentPageId();
        browser()->searchEdit()->setText(QStringLiteral("zzzz-no-such-setting"));
        settleEvents();
        EXPECT_EQ(browser()->currentPageId(), themeId) << "无匹配时不应把当前页改到别处";
        EXPECT_EQ(stack()->currentWidget()->objectName(), QStringLiteral("settingsEmptyState"));
        browser()->searchEdit()->clear();
        settleEvents();
        EXPECT_EQ(stack()->currentWidget(), browser()->currentPage());
        EXPECT_EQ(browser()->currentPageId(), themeId);
    }

    /**
     * @brief 钉住记忆页延迟构建前收到的控制器状态在页面搭好时一次补齐
     * @details 开关、识别可用性、数据库错误、排除名单与导入进度都可能在用户第一次点开记忆页之前就到；
     *          晚搭的页若不回放这些状态，横幅空白、进度框消失，用户以为功能坏了。
     */
    TEST_F(MainWindowFixture, MemoryPageReplaysControllerStateArrivingBeforeItIsBuilt)
    {
        makeWindow();
        ASSERT_EQ(m_window->findChild<GyanisScribe::Gui::MemoryView *>(), nullptr);
        m_window->setMemoryEnabled(true);
        m_window->setMemoryOcrAvailability(false, QStringLiteral("探针原因"));
        m_window->setMemoryDatabaseError(QStringLiteral("库坏了"));
        m_window->setMemoryExcludedProcesses(QStringList{QStringLiteral("a.exe"), QStringLiteral("b.exe")});
        GyanisScribe::Core::MemoryImportProgress progress;
        progress.scanned  = 10;
        progress.inserted = 8;
        progress.skipped  = 2;
        progress.failed   = 1;
        m_window->setMemoryImportProgress(progress);
        m_window->refreshMemory();

        m_window->open(MainWindowPage::Memory);
        settleEvents();
        auto *view = m_window->findChild<GyanisScribe::Gui::MemoryView *>();
        ASSERT_NE(view, nullptr);
        auto *banner = view->findChild<QLabel *>(QStringLiteral("memoryBanner"));
        ASSERT_NE(banner, nullptr);
        EXPECT_TRUE(banner->text().contains(QStringLiteral("库坏了"))) << banner->text().toStdString();
        EXPECT_TRUE(banner->text().contains(QStringLiteral("探针原因"))) << "识别不可用原因没补到横幅上";
        EXPECT_TRUE(banner->text().contains(GyanisScribe::Base::uiText("文字识别暂不可用：")));
        auto *stats = view->findChild<QLabel *>(QStringLiteral("memoryStats"));
        ASSERT_NE(stats, nullptr);
        EXPECT_TRUE(stats->text().contains(QStringLiteral("排除应用 2 个"))) << stats->text().toStdString();
        auto *dialog = view->findChild<GyanisScribe::Gui::ImportProgressDialog *>();
        ASSERT_NE(dialog, nullptr);
        EXPECT_FALSE(dialog->isHidden()) << "到达构建前进度框应该重新显示";
        auto *text = dialog->findChild<QLabel *>(QStringLiteral("importProgressText"));
        ASSERT_NE(text, nullptr);
        EXPECT_TRUE(text->text().contains(QStringLiteral("已扫描 10 张"))) << text->text().toStdString();
        EXPECT_TRUE(text->text().contains(QStringLiteral("入库 8 张")));

        m_window->hideMemoryImportProgress();
        EXPECT_TRUE(dialog->isHidden());
        m_window->setMemoryDatabaseError(QString{});
        EXPECT_FALSE(banner->text().contains(QStringLiteral("库坏了"))) << "清掉数据库错误后横幅还挂着旧错误";
    }

    /**
     * @brief 钉住设备枚举器再次回报清单时先清回占位项再重列，不叠旧设备，也不误改已存的选择
     * @details updated 原先直接 addItem，第二次回报会把第一次的设备再摆一遍；清空时若信号没屏蔽还会把占位项的空值写回配置。
     */
    TEST_F(MainWindowFixture, AudioDeviceEnumeratorUpdateReplacesListAndKeepsStoredSelection)
    {
        // 枚举器 refresh() 走 PATH 找 ffmpeg：锁在「找不到」的状态，这份用例验的才是重列与选中回填本身
        const auto oldPath = qEnvironmentVariable("PATH");
        const auto restorePath = qScopeGuard([oldPath] { qputenv("PATH", oldPath.toLocal8Bit()); });
        qputenv("PATH", QStringLiteral("%1;%2;%3").arg(QCoreApplication::applicationDirPath(), QStringLiteral("C:/Windows/System32"), QStringLiteral("C:/Windows")).toLocal8Bit());
        ASSERT_TRUE(m_store->setValue(GyanisScribe::Core::kRecordAudioMicrophone, QStringLiteral("@device_b")).has_value());
        makeWindow();
        m_window->open(MainWindowPage::Record);
        settleEvents();
        auto *combo = qobject_cast<QComboBox *>(controlInCurrentPage("麦克风设备"));
        ASSERT_NE(combo, nullptr);
        auto *enumerator = m_window->findChild<GyanisScribe::Plugins::FfmpegAudioDeviceEnumerator *>();
        ASSERT_NE(enumerator, nullptr) << "枚举器应挂在主窗口下，用例才拿得到同一份来源";
        ASSERT_EQ(combo->count(), 1);
        EXPECT_EQ(combo->itemText(0), GyanisScribe::Base::uiText("不录制"));
        EXPECT_TRUE(combo->itemData(0).toString().isEmpty());

        using GyanisScribe::Plugins::AudioInputDevice;
        emit enumerator->updated(QVector<AudioInputDevice>{{QStringLiteral("麦克风 A"), QStringLiteral("@device_a")}, {QStringLiteral("扬声器 B"), QStringLiteral("@device_b")}});
        EXPECT_EQ(combo->count(), 3);
        EXPECT_EQ(combo->itemText(0), GyanisScribe::Base::uiText("不录制"));
        EXPECT_TRUE(combo->itemData(0).toString().isEmpty());
        EXPECT_EQ(combo->itemData(1).toString(), QStringLiteral("@device_a"));
        EXPECT_EQ(combo->itemData(2).toString(), QStringLiteral("@device_b"));
        EXPECT_EQ(combo->currentData().toString(), QStringLiteral("@device_b")) << "重列后没回到已存的设备";
        EXPECT_EQ(m_store->stringValue(GyanisScribe::Core::kRecordAudioMicrophone, QString{}), QStringLiteral("@device_b"))
                << "重列清单本身不应改写配置";

        emit enumerator->updated(QVector<AudioInputDevice>{{QStringLiteral("耳麦 C"), QStringLiteral("@device_c")}});
        EXPECT_EQ(combo->count(), 2) << "第二次回报必须替换上一份清单，而不是接着往后加";
        EXPECT_EQ(combo->itemData(0).toString(), QString{});
        EXPECT_EQ(combo->itemData(1).toString(), QStringLiteral("@device_c"));
        EXPECT_EQ(combo->currentIndex(), 0) << "上次选的设备不在新清单里时只能退回占位项";
        EXPECT_EQ(m_store->stringValue(GyanisScribe::Core::kRecordAudioMicrophone, QString{}), QStringLiteral("@device_b"))
                << "列不出旧设备时配置原样保留，不该被占位项的空值覆盖";
        EXPECT_EQ(combo->findText(QStringLiteral("麦克风 A")), -1);
    }

    /**
     * @brief 钉住通用/主题/录屏/截图/识别页的设置写失败时控件回到真实值并冒 Danger，而不是停在未保存的新值上
     * @details 复用回溯设置那组的判据：控件回滚、tooltip 写明原因、冒一条 Danger、配置未变。
     *          这几格同属 makeSettingCheck/下拉工厂一族，曾经只写日志让界面挂着假值。
     */
    TEST_F(MainWindowFixture, SharedSettingsFactoriesRollBackAndReportWhenStoreRejectsWrites)
    {
        auto failing = std::make_unique<FailingSettingsStore>(m_directory / "settings.ini");
        FailingSettingsStore *store = failing.get();
        m_theme.reset();
        m_store = std::move(failing);
        m_theme = std::make_unique<ThemeManager>(*m_store);
        m_theme->applyFromSettings();
        ASSERT_TRUE(store->setValue(GyanisScribe::Core::kUiLanguage, QStringLiteral("zh")).has_value());
        ASSERT_TRUE(store->setValue(GyanisScribe::Core::kOcrLanguage, QStringLiteral("zh-Hans")).has_value());
        ASSERT_TRUE(store->setValue(GyanisScribe::Core::kRecordDefaultFrameRate, 15).has_value());
        ASSERT_TRUE(store->setValue(GyanisScribe::Core::kPickHexUppercase, true).has_value());
        const auto realTheme = m_theme->requestedKind();
        store->failWrites = true;

        makeWindow();
        QStringList messages;
        QList<GyanisScribe::Gui::ToastKind> kinds;
        QObject receiver;
        QObject::connect(m_window.get(), &MainWindow::messageForUser, &receiver,
                         [&](const QString &message, const GyanisScribe::Gui::ToastKind kind)
                         {
                             messages.append(message);
                             kinds.append(kind);
                         });
        const auto expectLastDanger = [&]()
        {
            ASSERT_FALSE(kinds.isEmpty());
            EXPECT_EQ(kinds.last(), GyanisScribe::Gui::ToastKind::Danger);
            EXPECT_EQ(messages.last(), store->message);
        };
        const auto clearMessages = [&]()
        {
            messages.clear();
            kinds.clear();
        };

        m_window->open(MainWindowPage::General);
        settleEvents();
        auto *language = qobject_cast<QComboBox *>(controlInCurrentPage("界面语言"));
        ASSERT_NE(language, nullptr);
        ASSERT_GE(language->count(), 2);
        clearMessages();
        language->setCurrentIndex(language->currentIndex() == 0 ? 1 : 0);
        EXPECT_EQ(language->currentIndex(), 0) << "界面语言写失败后没有回到配置里的 zh";
        EXPECT_EQ(language->toolTip(), store->message);
        expectLastDanger();
        EXPECT_EQ(store->stringValue(GyanisScribe::Core::kUiLanguage, QString{}), QStringLiteral("zh"));

        auto *tray = qobject_cast<QComboBox *>(controlInCurrentPage("左键单击"));
        ASSERT_NE(tray, nullptr);
        ASSERT_GE(tray->count(), 2);
        const int trayIndex = tray->currentIndex();
        clearMessages();
        tray->setCurrentIndex(trayIndex == 0 ? 1 : 0);
        EXPECT_EQ(tray->currentIndex(), trayIndex) << "托盘点击写失败后没有回到配置里的那一档";
        EXPECT_EQ(tray->toolTip(), store->message);
        expectLastDanger();

        m_window->open(MainWindowPage::Theme);
        settleEvents();
        QComboBox *theme = nullptr;
        for (auto *combo: currentPage()->findChildren<QComboBox *>())
        {
            if (combo->accessibleName() == QStringLiteral("主题"))
            {
                theme = combo;
                break;
            }
        }
        ASSERT_NE(theme, nullptr);
        ASSERT_GE(theme->count(), 2);
        const int themeIndex = theme->currentIndex();
        clearMessages();
        theme->setCurrentIndex(themeIndex == 0 ? 1 : 0);
        EXPECT_EQ(theme->currentIndex(), themeIndex) << "主题写失败后下拉没有回到真实主题";
        EXPECT_EQ(m_theme->requestedKind(), realTheme);
        EXPECT_EQ(theme->toolTip(), store->message);
        expectLastDanger();

        m_window->open(MainWindowPage::Record);
        settleEvents();
        auto *frameRate = qobject_cast<QSpinBox *>(controlInCurrentPage("默认帧率"));
        ASSERT_NE(frameRate, nullptr);
        ASSERT_EQ(frameRate->value(), 15);
        clearMessages();
        frameRate->setValue(frameRate->value() == 30 ? 20 : 30);
        EXPECT_EQ(frameRate->value(), 15) << "帧率写失败后没有回到配置里的 15";
        EXPECT_EQ(frameRate->toolTip(), store->message);
        expectLastDanger();
        EXPECT_EQ(store->intValue(GyanisScribe::Core::kRecordDefaultFrameRate, 0), 15);

        m_window->open(MainWindowPage::Ocr);
        settleEvents();
        auto *ocr = qobject_cast<QComboBox *>(controlInCurrentPage("识别语言"));
        ASSERT_NE(ocr, nullptr);
        ASSERT_GE(ocr->count(), 2);
        const int ocrIndex = ocr->currentIndex();
        clearMessages();
        ocr->setCurrentIndex(ocrIndex == 0 ? 1 : 0);
        EXPECT_EQ(ocr->currentIndex(), ocrIndex) << "识别语言写失败后没有回到配置里的 zh-Hans";
        EXPECT_EQ(ocr->toolTip(), store->message);
        expectLastDanger();
        EXPECT_EQ(store->stringValue(GyanisScribe::Core::kOcrLanguage, QString{}), QStringLiteral("zh-Hans"));

        m_window->open(MainWindowPage::Capture);
        settleEvents();
        auto *format = qobject_cast<QComboBox *>(controlInCurrentPage("颜色复制格式"));
        ASSERT_NE(format, nullptr);
        ASSERT_GE(format->count(), 2);
        const int formatIndex = format->currentIndex();
        clearMessages();
        format->setCurrentIndex(formatIndex == 0 ? 1 : 0);
        EXPECT_EQ(format->currentIndex(), formatIndex) << "颜色格式写失败后没有回到 Hex";
        EXPECT_EQ(format->toolTip(), store->message);
        expectLastDanger();
        auto *casing = qobject_cast<QCheckBox *>(controlInCurrentPage("十六进制字母大小写"));
        ASSERT_NE(casing, nullptr);
        ASSERT_TRUE(casing->isChecked());
        clearMessages();
        casing->setChecked(false);
        EXPECT_TRUE(casing->isChecked()) << "大小写写失败后勾还停在 false";
        EXPECT_EQ(casing->toolTip(), store->message);
        expectLastDanger();
        EXPECT_TRUE(store->boolValue(GyanisScribe::Core::kPickHexUppercase, false));
    }

#include "TestMainWindow.moc"
