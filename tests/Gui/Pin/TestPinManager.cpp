// 贴图分组的直测：哪张在哪一组、切组时谁显谁隐、活动组怎么落账。
// 判据只走公开读数（isConcealed、activeGroup、groupsInUse 与写下的布局文本），不读私有成员。

#include "Core/Pin/IPinWindow.h"
#include "Gui/Pin/PinWindow.h"

#include "Base/Paths.h"
#include "Base/Text.h"
#include "Core/Settings/ISettingsStore.h"
#include "PinTestAssets.h"
#include "Core/Pin/PinLayout.h"
#include "Gui/Pin/PinManager.h"

#include "Platform/IPlatformIntegration.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Settings/SettingsStore.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QColor>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEnterEvent>
#include <QEvent>
#include <QGuiApplication>
#include <QImage>
#include <QAction>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QScreen>
#include <QWheelEvent>
#include <QMimeData>
#include <QPoint>
#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif
#include <QVariant>

#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace GyanisScribe
{
    namespace
    {
        std::unique_ptr<QApplication> application;

        constexpr int kImageWidth  = 32;
        constexpr int kImageHeight = 24;


        /// 本进程当前的工作集（字节）；报不出来时返回 0，调用方据此跳过（非 Windows 只能这样）
        std::size_t currentWorkingSetBytes()
        {
#ifdef Q_OS_WIN
            PROCESS_MEMORY_COUNTERS counters{};
            if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
            {
                return static_cast<std::size_t>(counters.WorkingSetSize);
            }
#endif
            return 0;
        }

        /**
         * @brief 造一条拖入事件，落点构造按 Qt 版本选
         * @param pos 窗口内落点
         * @param data 拖放载荷，只在事件存活期间使用
         * @return 拖入事件
         * @details Qt 6.12 构建里 QPoint 构造会报弃用警告（/WX 下是 C4996），而 6.11 还没有 QPointF 构造，
         *          所以按版本分岔；两种构造给出同一个落点。
         */
        QDragEnterEvent makeDragEnterEvent(const QPoint &pos, const QMimeData *data)
        {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
            return QDragEnterEvent{QPointF{pos}, Qt::CopyAction, data, Qt::LeftButton, Qt::NoModifier};
#else
            return QDragEnterEvent{pos, Qt::CopyAction, data, Qt::LeftButton, Qt::NoModifier};
#endif
        }

        /// 小图一张：分组判据不看内容，只看谁在桌上
        QImage makeImage()
        {
            QImage image{kImageWidth, kImageHeight, QImage::Format_ARGB32};
            image.fill(QColor{90, 140, 210});
            return image;
        }

        class PinManagerFixture : public ::testing::Test
        {
        protected:
            static void SetUpTestSuite()
            {
                // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝
                static int   argumentCount  = 1;
                static char  argumentZero[] = "TestPinManager";
                static char *arguments[]    = {argumentZero, nullptr};
                application                 = std::make_unique<QApplication>(argumentCount, arguments);
            }

            static void TearDownTestSuite()
            {
                application.reset();
            }

            void SetUp() override
            {
                // 每条用例一份 ini：ctest 并行时同名的键会互相盖掉
                const auto caseName = std::string_view(::testing::UnitTest::GetInstance()->current_test_info()->name());
                m_iniFile           = std::filesystem::temp_directory_path() / std::format("GyanisScribe-PinManager-{}.ini", caseName);
                std::error_code ignored;
                std::filesystem::remove(m_iniFile, ignored);

                m_settings    = std::make_unique<Core::SettingsStore>(m_iniFile);
                m_integration = Platform::createPlatformIntegration();
            }

            void TearDown() override
            {
                m_pins.reset();
                m_integration.reset();
                m_settings.reset();
                std::error_code ignored;
                std::filesystem::remove(m_iniFile, ignored);
            }

            [[nodiscard]] Gui::PinManager &makeManager()
            {
                m_pins = std::make_unique<Gui::PinManager>(*m_settings, *m_integration);
                return *m_pins;
            }

            [[nodiscard]] Core::ISettingsStore &settings() const
            {
                return *m_settings;
            }

            [[nodiscard]] Platform::IPlatformIntegration &integration() const
            {
                return *m_integration;
            }

        private:
            std::filesystem::path                           m_iniFile;     ///< 本用例专用的设置文件
            std::unique_ptr<Core::SettingsStore>            m_settings;    ///< 布局的读写处
            std::unique_ptr<Platform::IPlatformIntegration> m_integration; ///< 贴图窗要的平台能力
            std::unique_ptr<Gui::PinManager>                m_pins;        ///< 被测管理器
        };

        /// 这张贴图此刻在桌上吗：显隐只有 setConcealed 一个出口，判据就直接读它
        [[nodiscard]] bool isOnDesk(const Core::IPinWindow *pin)
        {
            return pin != nullptr && !pin->isConcealed();
        }
        /// 按文案找菜单项：用文案定位比记序号稳
        [[nodiscard]] QAction *findAction(QMenu &menu, const QString &text)
        {
            for (auto *action: menu.actions())
            {
                if (action->text() == text)
                {
                    return action;
                }
            }
            return nullptr;
        }
        /// 把 std::string_view 键名转成配置接口用的 QString
        [[nodiscard]] QString keyText(const std::string_view key)
        {
            return QString::fromUtf8(key.data(), static_cast<qsizetype>(key.size()));
        }

        /// 一张单色小图：缓存保存/恢复测试只认颜色，尺寸只要够小图读得回
        [[nodiscard]] QImage makeSolidImage(const QColor &color)
        {
            QImage image{8, 8, QImage::Format_ARGB32};
            image.fill(color);
            return image;
        }

        /// 读一个文件的原始字节：判断旧缓存有没有被改过一个字节
        [[nodiscard]] std::string readFileBytes(const std::filesystem::path &path)
        {
            std::ifstream file(path, std::ios::binary);
            if (!file)
            {
                return {};
            }
            return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        }

        /// 缓存目录里没清干净的保存临时名/备份名（只认本功能点名的两种中缀，别的文件不算）
        [[nodiscard]] std::vector<std::string> pinCacheLeftovers()
        {
            std::vector<std::string> leftovers;
            std::error_code          ignored;
            const auto               directory = Base::Paths::cacheDirectory() / "Pins";
            for (const auto &entry: std::filesystem::directory_iterator(directory, std::filesystem::directory_options::skip_permission_denied, ignored))
            {
                const QString name = QString::fromStdString(entry.path().filename().string());
                if (name.contains(QStringLiteral(".staging.")) || name.contains(QStringLiteral(".backup.")))
                {
                    leftovers.push_back(name.toStdString());
                }
            }
            return leftovers;
        }

        /// 包一层真实配置，只让点名的那一项 setValue 失败：钉住配置写到一半报错时文件与已写项都要退回去
        class FailingKeySettings final : public Core::ISettingsStore
        {
        public:
            explicit FailingKeySettings(Core::ISettingsStore &inner) : m_inner(inner)
            {
            }

            [[nodiscard]] QString stringValue(const std::string_view key, const QString &defaultValue) const override
            {
                return m_inner.stringValue(key, defaultValue);
            }

            [[nodiscard]] int intValue(const std::string_view key, const int defaultValue) const override
            {
                return m_inner.intValue(key, defaultValue);
            }

            [[nodiscard]] bool boolValue(const std::string_view key, const bool defaultValue) const override
            {
                return m_inner.boolValue(key, defaultValue);
            }

            [[nodiscard]] QStringList stringListValue(const std::string_view key, const QStringList &defaultValue) const override
            {
                return m_inner.stringListValue(key, defaultValue);
            }

            [[nodiscard]] Base::Expected<void> setValue(const std::string_view key, const QVariant &value) override
            {
                if (!failKey.isEmpty() && keyText(key) == failKey)
                {
                    return std::unexpected(Base::Error{Base::ErrorCode::FileWriteFailed, "替身：故意让这一项配置写失败"});
                }
                return m_inner.setValue(key, value);
            }

            [[nodiscard]] Base::Expected<void> sync() override
            {
                return m_inner.sync();
            }

            [[nodiscard]] QStringList allKeys() const override
            {
                return m_inner.allKeys();
            }

            [[nodiscard]] Base::Expected<void> exportToFile(const std::filesystem::path &filePath) const override
            {
                return m_inner.exportToFile(filePath);
            }

            [[nodiscard]] Base::Expected<int> importFromFile(const std::filesystem::path &filePath) override
            {
                return m_inner.importFromFile(filePath);
            }

            QString failKey; ///< 点名的失败键；空表示整层直通

        private:
            Core::ISettingsStore &m_inner; ///< 真实配置：失败项之外的读写都走它
        };
    } // namespace

    /**
     * @brief 钉住分组的核心语义：移到别的组＝从这一组收起来，切过去才看得见
     * @details 若「移过去」不收起，那张图会继续挡在当前组的画面上，用户以为菜单没生效；
     *          若「切组」不重算显隐，两组混在一起，「分组」就只是个没有效果的标签。
     */
    TEST_F(PinManagerFixture, MovingAndSwitchingTradesWhichPinsAreOnTheDesk)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(60, 60));
        pins.addPin(makeImage(), QPoint(120, 120));

        EXPECT_EQ(pins.activeGroup(), 1) << "新贴图都落在第一组，活动组却不是它";
        EXPECT_TRUE(isOnDesk(pins.pinAt(0)) && isOnDesk(pins.pinAt(1)) && isOnDesk(pins.pinAt(2))) << "三张都该在桌上";

        const auto moved = pins.movePinToGroup(2, 2);
        ASSERT_TRUE(moved.has_value()) << moved.error().message;
        EXPECT_TRUE(isOnDesk(pins.pinAt(0)));
        EXPECT_TRUE(isOnDesk(pins.pinAt(1)));
        EXPECT_FALSE(isOnDesk(pins.pinAt(2))) << "移出当前组的贴图没有收起来：它还会挡着这一组的画面";
        EXPECT_EQ(pins.groupsInUse(), (QVector<int>{1, 2})) << "分组清单不对，切换就会走错";

        const auto switched = pins.switchToNextGroup();
        ASSERT_TRUE(switched.has_value()) << switched.error().message;
        EXPECT_EQ(*switched, 2) << "只有两组时下一组就是第二组";
        EXPECT_FALSE(isOnDesk(pins.pinAt(0))) << "切组后上一组的贴图还在桌上";
        EXPECT_FALSE(isOnDesk(pins.pinAt(1)));
        EXPECT_TRUE(isOnDesk(pins.pinAt(2))) << "切到第二组后那张该露脸";

        const auto wrapped = pins.switchToNextGroup();
        ASSERT_TRUE(wrapped.has_value()) << wrapped.error().message;
        EXPECT_EQ(*wrapped, 1) << "两组之间该来回切，而不是在第二组上停住";
        EXPECT_TRUE(isOnDesk(pins.pinAt(0)));
        EXPECT_FALSE(isOnDesk(pins.pinAt(2)));
    }

    /**
     * @brief 钉住只有一组时的拒绝面：要说清怎么多出一组，而不是按下去毫无动静
     */
    TEST_F(PinManagerFixture, SingleGroupSwitchTellsHowToMakeAnother)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(0, 0));

        const auto switched = pins.switchToNextGroup();
        ASSERT_FALSE(switched.has_value());
        EXPECT_EQ(switched.error().code, Base::ErrorCode::InvalidArgument);
        EXPECT_NE(switched.error().message.find("新建分组"), std::string::npos) << "拒绝文案要给出多出一组的做法，实际：" << switched.error().message;

        EXPECT_EQ(pins.activeGroup(), 1) << "切不动时活动组被改掉了";
        EXPECT_TRUE(isOnDesk(pins.pinAt(0))) << "切不动的那一下把贴图收起来了";
    }

    /**
     * @brief 钉住全局收起与分组互不干扰：收起再放下，别组的贴图不会跟着露脸
     * @details 两条判据各盯一侧：全局收起着切组，切过去那一组也不许露脸（用户说的是「桌上什么都别留」）；
     *          摆回时只放当前组的，别组的不许跟着出来（那等于把用户分好的摊子搅乱）。
     */
    TEST_F(PinManagerFixture, GlobalConcealNeverRevealsOtherGroups)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(0, 0));
        pins.addPin(makeImage(), QPoint(50, 50));
        ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value());

        EXPECT_EQ(pins.setAllPinsConcealed(true), 1) << "当前组里只有一张，该收起一张";
        EXPECT_FALSE(isOnDesk(pins.pinAt(0)));
        EXPECT_FALSE(isOnDesk(pins.pinAt(1)));

        const auto switched = pins.switchToNextGroup();
        ASSERT_TRUE(switched.has_value()) << switched.error().message;
        EXPECT_FALSE(isOnDesk(pins.pinAt(1))) << "全局收起着，切过去的那张却露了脸";

        EXPECT_EQ(pins.setAllPinsConcealed(false), 1) << "摆回该只影响当前组的那一张";
        EXPECT_TRUE(isOnDesk(pins.pinAt(1)));
        EXPECT_FALSE(isOnDesk(pins.pinAt(0))) << "摆回把别组的贴图也放了出来";
    }

    /**
     * @brief 钉住「哪张在哪组」与「现在看哪一组」都进配置：换一个管理器实例也回得来
     * @details 不记分组，重启后所有贴图挤回第一组；不记活动组，则停在第一组，
     *          别的组的贴图看上去像丢了。
     */
    TEST_F(PinManagerFixture, GroupAndActiveGroupSurviveARestart)
    {
        {
            auto &pins = makeManager();
            pins.addPin(makeImage(), QPoint(20, 20));
            pins.addPin(makeImage(), QPoint(200, 40));
            ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value());
            const auto switched = pins.switchToNextGroup();
            ASSERT_TRUE(switched.has_value()) << switched.error().message;
            ASSERT_EQ(pins.activeGroup(), 2);
            ASSERT_TRUE(pins.saveLayout().has_value()) << "布局没写下去";
        }

        // 布局文本是「哪张在哪组」的唯一凭据：从配置里现读现解一遍
        const auto text   = settings().stringValue(Core::kPinLayout, QString());
        const auto states = Core::parseLayout(text.toStdString());
        ASSERT_TRUE(states.has_value()) << "写下的布局读不回来：" << states.error().message;
        ASSERT_EQ(states->size(), 2);
        EXPECT_EQ((*states)[0].group, 1);
        EXPECT_EQ((*states)[1].group, 2) << "第二张的组号没写进布局";

        auto      &reopened = makeManager();
        const auto restored = reopened.restoreLayout();
        ASSERT_TRUE(restored.has_value()) << restored.error().message;
        ASSERT_EQ(*restored, 2);
        EXPECT_EQ(reopened.activeGroup(), 2) << "活动组没记：重启后停在第一组，第二组那张就不见了";
        EXPECT_TRUE(isOnDesk(reopened.pinAt(1))) << "第二组的那张在重启后没露脸";
        EXPECT_FALSE(isOnDesk(reopened.pinAt(0))) << "第一组的那张不该同时在桌上";
    }

    /**
     * @brief 钉住置顶、穿透与「收起全部」都跟着布局过夜
     * @details 这几个开关是用户按自己的桌面摆出来的：只记几何不记它们，重启后摆回来的是「另一个桌面」。
     *          穿透那一格按平台能力门控：没这能力的机器上恢复时会记一条日志并按不穿透继续，不能拿它判红。
     */
    TEST_F(PinManagerFixture, TopmostThroughAndConcealSurviveARestart)
    {
        const bool throughSupported = integration().capabilities().clickThrough;

        {
            auto &pins = makeManager();
            pins.addPin(makeImage(), QPoint(10, 10));
            pins.addPin(makeImage(), QPoint(60, 60));

            auto *first = pins.pinAt(0);
            ASSERT_NE(first, nullptr);
            first->setAlwaysOnTop(false);
            if (throughSupported)
            {
                ASSERT_TRUE(first->setMouseThrough(true).has_value()) << "前提没造出来：这台机器支持穿透";
            }
            ASSERT_EQ(pins.setAllPinsConcealed(true), 2) << "两张都该被收起";
            ASSERT_TRUE(pins.saveLayout().has_value()) << "布局没写下去";
        }

        auto      &reopened = makeManager();
        const auto restored = reopened.restoreLayout();
        ASSERT_TRUE(restored.has_value()) << restored.error().message;
        ASSERT_EQ(*restored, 2);

        EXPECT_FALSE(reopened.pinAt(0)->isAlwaysOnTop()) << "不置顶那一档没跟着布局回来";
        EXPECT_TRUE(reopened.pinAt(1)->isAlwaysOnTop()) << "默认置顶的那张被带成了不置顶";
        EXPECT_TRUE(reopened.pinAt(0)->isConcealed()) << "退出时收着的一桌，回来该还是收着（托盘那句「摆回全部贴图」是出口）";
        EXPECT_TRUE(reopened.pinAt(1)->isConcealed()) << "同一桌的两张该是同一档显隐";
        if (throughSupported)
        {
            EXPECT_TRUE(reopened.pinAt(0)->isMouseThrough()) << "穿透那一档没跟着布局回来";
            EXPECT_FALSE(reopened.pinAt(1)->isMouseThrough()) << "没设穿透的那张被带成了穿透";
        }
    }

    /**
     * @brief 钉住动图贴图过夜回来还是动图：来源文件跟着布局走，重启后重新接上
     * @details 只记像素是不够的——缓存里落下的那一张 PNG 只是一个瞬间，重启后要能接着播，
     *          靠的是布局里那条来源路径。
     */
    TEST_F(PinManagerFixture, AnimatedPinStaysAnimatedAfterARestart)
    {
        const auto gifPath = PinTestAssets::writeTwoFrameGif(std::filesystem::temp_directory_path() / "GyanisScribe-PinManager-two-frames.gif");
        ASSERT_FALSE(gifPath.isEmpty()) << "素材没落到临时文件上";

        {
            auto &pins = makeManager();
            pins.addPin(makeImage(), QPoint(30, 30), gifPath);
            ASSERT_TRUE(pins.saveLayout().has_value()) << "布局没写下去";
        }

        auto      &reopened = makeManager();
        const auto restored = reopened.restoreLayout();
        ASSERT_TRUE(restored.has_value()) << restored.error().message;
        ASSERT_EQ(reopened.count(), 1);

        auto *pin = dynamic_cast<Gui::PinWindow *>(reopened.pinAt(0));
        ASSERT_NE(pin, nullptr) << "管理器里的贴图不是 PinWindow，这一条判据接不上";
        EXPECT_TRUE(pin->isAnimated()) << "动图过夜回来变成了静图：布局里那条来源路径没用上";
        EXPECT_EQ(pin->state().sourceFile, gifPath) << "恢复之后来源路径又丢了";
    }

    /**
     * @brief 钉住贴边收起态过夜：换了管理器恢复后仍贴着左边、只剩一条，悬停再露出来
     * @details 收起后窗口左上角落在屏外，位置那一格本身指不回那块屏；恢复时必须按边与条宽反推露出矩形，
     *          再用露出矩形的中心找屏。位置按主屏可用区摆，离屏几何下也有确定读数。
     */
    TEST_F(PinManagerFixture, DockStateSurvivesRestartAndHoverReveals)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        const auto available = screen->availableGeometry();

        int revealedWidth = 0;
        {
            auto &pins = makeManager();
            pins.addPin(makeImage(), QPoint(available.left() + 5, available.top() + 150));
            auto *window = dynamic_cast<Gui::PinWindow *>(pins.pinAt(0));
            ASSERT_NE(window, nullptr) << "管理器里的贴图不是 PinWindow，这一条判据接不上";
            revealedWidth = window->width();

            window->setEdgeDocked(true);
            ASSERT_EQ(window->edgeDock(), Core::ScreenEdge::Left) << "前提没造出来：菜单那一档该贴到近处的左边";
            ASSERT_EQ(window->geometry().right() - available.left() + 1, Core::kEdgeStripWidth) << "前提没造出来：收起后该只剩一条";
            ASSERT_TRUE(pins.saveLayout().has_value()) << "布局没写下去";
        }

        // 布局文本是贴边态的唯一凭据：先从这里读一眼，免得把「写丢了」误判成「恢复丢了」
        const auto states = Core::parseLayout(settings().stringValue(Core::kPinLayout, QString()).toStdString());
        ASSERT_TRUE(states.has_value()) << "写下的布局读不回来：" << states.error().message;
        ASSERT_EQ(states->size(), 1);
        EXPECT_EQ(states->front().edgeDock, Core::ScreenEdge::Left) << "贴的是哪条边没写进布局";
        EXPECT_TRUE(states->front().dockCollapsed) << "收起那一档没写进布局";

        auto      &reopened = makeManager();
        const auto restored = reopened.restoreLayout();
        ASSERT_TRUE(restored.has_value()) << restored.error().message;
        ASSERT_EQ(*restored, 1);
        auto *window = dynamic_cast<Gui::PinWindow *>(reopened.pinAt(0));
        ASSERT_NE(window, nullptr) << "管理器里的贴图不是 PinWindow，这一条判据接不上";

        EXPECT_EQ(window->edgeDock(), Core::ScreenEdge::Left) << "贴边那一档没跟着布局回来：重启后这张会摆在屏中间";
        EXPECT_EQ(window->width(), revealedWidth) << "恢复时把窗口尺寸改了，收起条带就找不到原来的位置";
        EXPECT_EQ(window->geometry().right() - available.left() + 1, Core::kEdgeStripWidth) << "恢复后没有收成那一条：整张图还压在桌面上";

        // 悬停露回来：收起态下指针一进来就该展开，不然那条窄边点都点不到内容
        QEnterEvent enter{QPointF{1.0, 1.0}, QPointF{1.0, 1.0}, QPointF{1.0, 1.0}};
        QApplication::sendEvent(window, &enter);
        window->advanceGeometryAnimationForTesting(1000);
        EXPECT_EQ(window->geometry().left(), available.left()) << "悬停没有露回来：恢复出来的贴图永远收在屏外";
        EXPECT_EQ(window->geometry().right() - available.left() + 1, revealedWidth) << "展开后露出的宽度与收起前不一致";
    }

    /**
     * @brief 钉住保存的坐标落在屏外时恢复会把自由轴夹回可用区
     * @details 屏幕换过之后，上一次留下的纵坐标可能远在当前屏下方：只按边反推露出矩形的话，
     *          收成一条的窗口会整张停在屏外，留在屏上的那一条也就接不到指针。
     */
    TEST_F(PinManagerFixture, OffscreenDockRestoreClampsTheFreeAxisBackOntoTheScreen)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        const auto available     = screen->availableGeometry();
        const int  offscreenY    = available.bottom() + 500;
        int        revealedWidth = 0;

        {
            auto &pins = makeManager();
            pins.addPin(makeImage(), QPoint(available.left() + 5, available.top() + 150));
            auto *window = dynamic_cast<Gui::PinWindow *>(pins.pinAt(0));
            ASSERT_NE(window, nullptr) << "管理器里的贴图不是 PinWindow，这一条判据接不上";
            revealedWidth = window->width();

            window->setEdgeDocked(true);
            ASSERT_EQ(window->edgeDock(), Core::ScreenEdge::Left) << "前提没造出来：菜单那一档该贴到近处的左边";

            // 只挪纵坐标：x 仍是收起那条的位置，模拟「保存下来的坐标属于一块已经不在的屏」
            window->move(window->x(), offscreenY);
            ASSERT_EQ(window->state().position.y(), offscreenY) << "前提没造出来：保存的纵坐标没落到屏外";
            ASSERT_TRUE(pins.saveLayout().has_value()) << "布局没写下去";
        }

        auto      &reopened = makeManager();
        const auto restored = reopened.restoreLayout();
        ASSERT_TRUE(restored.has_value()) << restored.error().message;
        ASSERT_EQ(*restored, 1);

        auto *window = dynamic_cast<Gui::PinWindow *>(reopened.pinAt(0));
        ASSERT_NE(window, nullptr) << "管理器里的贴图不是 PinWindow，这一条判据接不上";
        EXPECT_EQ(window->edgeDock(), Core::ScreenEdge::Left) << "贴边那一档没跟着布局回来";
        EXPECT_EQ(window->width(), revealedWidth) << "恢复时把窗口尺寸改了";
        EXPECT_NE(window->geometry().top(), offscreenY) << "恢复还停在保存时的屏外坐标";
        EXPECT_TRUE(window->geometry().intersects(available)) << "恢复后的贴图整张落在可用区外：悬停也接不到";
        EXPECT_GE(window->geometry().top(), available.top());
        EXPECT_LE(window->geometry().bottom(), available.bottom()) << "自由轴没有夹回可用区";
    }

    /**
     * @brief 钉住右侧收起态过夜：恢复后仍贴右缘、只剩留在屏上的那一条，且不起弹簧
     */
    TEST_F(PinManagerFixture, CollapsedRightDockRestoresOntoTheScreenEdge)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        const auto available = screen->availableGeometry();

        int revealedWidth  = 0;
        int revealedHeight = 0;
        int savedTop       = 0;
        {
            auto &pins = makeManager();
            pins.addPin(makeImage(), QPoint(available.right() - kImageWidth - 5, available.top() + 120));
            auto *window = dynamic_cast<Gui::PinWindow *>(pins.pinAt(0));
            ASSERT_NE(window, nullptr) << "管理器里的贴图不是 PinWindow，这一条判据接不上";
            revealedWidth  = window->width();
            revealedHeight = window->height();

            window->setEdgeDocked(true);
            ASSERT_EQ(window->edgeDock(), Core::ScreenEdge::Right) << "前提没造出来：这一张该贴到近处的右边";
            ASSERT_EQ(available.right() - window->geometry().left() + 1, Core::kEdgeStripWidth) << "前提没造出来：收起后该只剩一条";
            savedTop = window->geometry().top();
            ASSERT_TRUE(pins.saveLayout().has_value()) << "布局没写下去";
        }

        auto      &reopened = makeManager();
        const auto restored = reopened.restoreLayout();
        ASSERT_TRUE(restored.has_value()) << restored.error().message;
        ASSERT_EQ(*restored, 1);

        auto *window = dynamic_cast<Gui::PinWindow *>(reopened.pinAt(0));
        ASSERT_NE(window, nullptr) << "管理器里的贴图不是 PinWindow，这一条判据接不上";
        EXPECT_EQ(window->edgeDock(), Core::ScreenEdge::Right) << "贴边那一档没跟着布局回来";
        EXPECT_EQ(window->size(), QSize(revealedWidth, revealedHeight)) << "恢复时把窗口尺寸改了";
        EXPECT_EQ(available.right() - window->geometry().left() + 1, Core::kEdgeStripWidth) << "恢复后没有收成那一条";
        EXPECT_EQ(window->geometry().top(), savedTop) << "自由轴（上下）该留在保存的位置";
        EXPECT_FALSE(window->isGeometryAnimationRunning()) << "恢复是瞬时落位，不该起几何弹簧";
    }

    /**
     * @brief 钉住底部收起态过夜：恢复后仍贴下缘、只剩留在屏上的那一条，且不起弹簧
     */
    TEST_F(PinManagerFixture, CollapsedBottomDockRestoresOntoTheScreenEdge)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        const auto available = screen->availableGeometry();

        int revealedWidth  = 0;
        int revealedHeight = 0;
        int savedLeft      = 0;
        {
            auto &pins = makeManager();
            pins.addPin(makeImage(), QPoint(available.left() + 120, available.bottom() - kImageHeight - 5));
            auto *window = dynamic_cast<Gui::PinWindow *>(pins.pinAt(0));
            ASSERT_NE(window, nullptr) << "管理器里的贴图不是 PinWindow，这一条判据接不上";
            revealedWidth  = window->width();
            revealedHeight = window->height();

            window->setEdgeDocked(true);
            ASSERT_EQ(window->edgeDock(), Core::ScreenEdge::Bottom) << "前提没造出来：这一张该贴到近处的下边";
            ASSERT_EQ(available.bottom() - window->geometry().top() + 1, Core::kEdgeStripWidth) << "前提没造出来：收起后该只剩一条";
            savedLeft = window->geometry().left();
            ASSERT_TRUE(pins.saveLayout().has_value()) << "布局没写下去";
        }

        auto      &reopened = makeManager();
        const auto restored = reopened.restoreLayout();
        ASSERT_TRUE(restored.has_value()) << restored.error().message;
        ASSERT_EQ(*restored, 1);

        auto *window = dynamic_cast<Gui::PinWindow *>(reopened.pinAt(0));
        ASSERT_NE(window, nullptr) << "管理器里的贴图不是 PinWindow，这一条判据接不上";
        EXPECT_EQ(window->edgeDock(), Core::ScreenEdge::Bottom) << "贴边那一档没跟着布局回来";
        EXPECT_EQ(window->size(), QSize(revealedWidth, revealedHeight)) << "恢复时把窗口尺寸改了";
        EXPECT_EQ(available.bottom() - window->geometry().top() + 1, Core::kEdgeStripWidth) << "恢复后没有收成那一条";
        EXPECT_EQ(window->geometry().left(), savedLeft) << "自由轴（左右）该留在保存的位置";
        EXPECT_FALSE(window->isGeometryAnimationRunning()) << "恢复是瞬时落位，不该起几何弹簧";
    }

    /**
     * @brief 钉住露着那一档的贴边恢复：贴齐左缘、整张展开，位置不再退回收起的条带
     * @details 收起档是 false 时反推那一步不该发生：露出矩形的左上角就是保存的位置，
     *          按收起反推会把一张本来露着的贴图推到屏外。
     */
    TEST_F(PinManagerFixture, ExpandedDockRestoreRevealsTheWholePin)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        const auto available = screen->availableGeometry();

        int revealedWidth  = 0;
        int revealedHeight = 0;
        int savedTop       = 0;
        {
            auto &pins = makeManager();
            pins.addPin(makeImage(), QPoint(available.left() + 5, available.top() + 150));
            auto *window = dynamic_cast<Gui::PinWindow *>(pins.pinAt(0));
            ASSERT_NE(window, nullptr) << "管理器里的贴图不是 PinWindow，这一条判据接不上";

            window->setEdgeDocked(true);
            ASSERT_EQ(window->edgeDock(), Core::ScreenEdge::Left) << "前提没造出来：菜单那一档该贴到近处的左边";
            QEnterEvent enter{QPointF{1.0, 1.0}, QPointF{1.0, 1.0}, QPointF{1.0, 1.0}};
            QApplication::sendEvent(window, &enter);
            window->advanceGeometryAnimationForTesting(1000);
            ASSERT_FALSE(window->isGeometryAnimationRunning()) << "前提没造出来：展开弹簧没走完";
            ASSERT_FALSE(window->state().dockCollapsed) << "前提没造出来：悬停没有把收起档翻过来";
            ASSERT_EQ(window->geometry().left(), available.left()) << "前提没造出来：没有整张露在屏上";

            revealedWidth  = window->width();
            revealedHeight = window->height();
            savedTop       = window->geometry().top();
            ASSERT_TRUE(pins.saveLayout().has_value()) << "布局没写下去";
        }

        auto      &reopened = makeManager();
        const auto restored = reopened.restoreLayout();
        ASSERT_TRUE(restored.has_value()) << restored.error().message;
        ASSERT_EQ(*restored, 1);

        auto *window = dynamic_cast<Gui::PinWindow *>(reopened.pinAt(0));
        ASSERT_NE(window, nullptr) << "管理器里的贴图不是 PinWindow，这一条判据接不上";
        EXPECT_EQ(window->edgeDock(), Core::ScreenEdge::Left) << "贴边那一档没跟着布局回来";
        EXPECT_EQ(window->geometry().left(), available.left()) << "露出的那一档没贴齐左缘";
        EXPECT_EQ(window->size(), QSize(revealedWidth, revealedHeight)) << "恢复时把窗口尺寸改了";
        EXPECT_EQ(window->geometry().top(), savedTop) << "自由轴（上下）该留在保存的位置";
        EXPECT_FALSE(window->isGeometryAnimationRunning()) << "恢复是瞬时落位，不该起几何弹簧";
    }

    /**
     * @brief 钉住活动组指向一个不存在的分组时回落到第一组
     * @details 那个组号是上一次会话留下的（那一组的图被删了、布局被清过）：不回落的后果是
     *          桌上一张都看不见，而用户手上没有任何线索说明为什么。
     */
    TEST_F(PinManagerFixture, ActiveGroupWithoutPinsFallsBackToTheFirstGroup)
    {
        {
            auto &pins = makeManager();
            pins.addPin(makeImage(), QPoint(30, 30));
            ASSERT_TRUE(pins.saveLayout().has_value());
        }
        // 手工把活动组改成一个没有贴图的组号：模拟「上一次会话留下的那个组已经空了」
        ASSERT_TRUE(settings().setValue(Core::kPinActiveGroup, 7).has_value());
        ASSERT_TRUE(settings().sync().has_value());

        auto      &reopened = makeManager();
        const auto restored = reopened.restoreLayout();
        ASSERT_TRUE(restored.has_value()) << restored.error().message;
        EXPECT_EQ(reopened.activeGroup(), 1) << "活动组停在一个不存在的组上，桌上会一张都看不见";
        EXPECT_TRUE(isOnDesk(reopened.pinAt(0))) << "回落之后那张该露脸";
    }

    /**
     * @brief 钉住标注里的「另贴一张」在管理器这一层的落点：相对源贴图右下偏一格转发出去
     * @details 新贴图摆在哪是管理器算的账：完全叠在原件上时，用户看到的是「贴了没反应」。
     */
    TEST_F(PinManagerFixture, PinAnotherFromAnnotationForwardsWithAnOffset)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(100, 100));
        auto *window = dynamic_cast<Gui::PinWindow *>(pins.pinAt(0));
        ASSERT_NE(window, nullptr) << "管理器里的贴图不是 PinWindow，这一条判据接不上";

        std::optional<QPoint> at;
        QObject::connect(&pins, &Gui::PinManager::pinAnotherRequested, [&at](const QImage &, const QPoint &globalTopLeft) { at = globalTopLeft; });

        window->startAnnotation();
        QKeyEvent press{QEvent::KeyPress, Qt::Key_D, Qt::ControlModifier};
        QApplication::sendEvent(window, &press);

        ASSERT_TRUE(at.has_value()) << "「另贴一张」没从管理器转发出去";
        EXPECT_EQ(*at, window->globalRect().topLeft() + QPoint(24, 24)) << "新贴图该落在源贴图右下偏一格的位置";
    }

    /**
     * @brief 钉住拖到贴图上的内容从管理器转发出去：载荷原样、落点是全局坐标
     * @details 与「另贴一张」同一条形状：窗口、管理器都只报事实，渲染与建帖是界面层的事。
     */
    TEST_F(PinManagerFixture, DropOnAPinIsForwardedWithThePayloadAndPoint)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(50, 60));
        auto *window = dynamic_cast<Gui::PinWindow *>(pins.pinAt(0));
        ASSERT_NE(window, nullptr) << "管理器里的贴图不是 PinWindow，这一条判据接不上";
        window->move(50, 60);

        QMimeData mime;
        mime.setText(QStringLiteral("dropped text"));

        const QMimeData      *seen = nullptr;
        std::optional<QPoint> at;
        QObject::connect(&pins, &Gui::PinManager::pinDropRequested,
                         [&](const QMimeData *data, const QPoint &globalTopLeft)
                         {
                             seen = data;
                             at   = globalTopLeft;
                         });

        // 先收下 DragEnter：QApplication::notify 只把 Drop 投给收下过 DragEnter 的窗口
        QDragEnterEvent enter = makeDragEnterEvent(QPoint{4, 6}, &mime);
        QApplication::sendEvent(window, &enter);
        ASSERT_TRUE(enter.isAccepted()) << "拖动进入没收下，后面的落下无从谈起";

        QDropEvent drop{QPointF{4.0, 6.0}, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(window, &drop);

        EXPECT_EQ(seen, &mime) << "拖放载荷没转发给界面层，没人能替它渲染";
        ASSERT_TRUE(at.has_value());
        EXPECT_EQ(*at, QPoint(54, 66)) << "落点没换算回全局坐标";
    }

    /**
     * @brief 钉住 Ctrl+点选：切进/切出选中集，张数读数推给每一张
     */
    TEST_F(PinManagerFixture, ControllerClickTogglesTheSelectionAndPublishesTheCount)
    {
        auto &pins  = makeManager();
        auto &first = static_cast<Gui::PinWindow &>(pins.addPin(makeImage(), QPoint(10, 10)));
        auto &other = static_cast<Gui::PinWindow &>(pins.addPin(makeImage(), QPoint(80, 80)));

        const auto controlClick = [](QWidget &target)
        {
            QMouseEvent press{QEvent::MouseButtonPress, QPointF{5.0, 5.0}, QPointF{5.0, 5.0}, Qt::LeftButton, Qt::LeftButton, Qt::ControlModifier};
            QApplication::sendEvent(&target, &press);
        };

        EXPECT_EQ(pins.selectedPinCount(), 0);
        controlClick(first);
        EXPECT_TRUE(first.isSelected()) << "Ctrl+点一下没把它切进选中集";
        EXPECT_EQ(pins.selectedPinCount(), 1);
        EXPECT_EQ(first.selectionCount(), 1) << "张数读数没推给自己";

        controlClick(other);
        EXPECT_EQ(pins.selectedPinCount(), 2);
        EXPECT_EQ(first.selectionCount(), 2) << "张数读数没推给先前选中的那一张";

        controlClick(first);
        EXPECT_FALSE(first.isSelected()) << "再点一次该切出去";
        EXPECT_TRUE(other.isSelected());
        EXPECT_EQ(pins.selectedPinCount(), 1);
    }

    /**
     * @brief 钉住整组拖动：拖着选中集里的任意一张，其余几张按同一位移跟着挪
     */
    TEST_F(PinManagerFixture, DraggingASelectedPinCarriesTheWholeSelection)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(80, 80));
        auto *first = pins.pinAt(0);
        auto *other = pins.pinAt(1);
        ASSERT_NE(first, nullptr);
        ASSERT_NE(other, nullptr);

        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*first));
        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*other));
        ASSERT_EQ(pins.selectedPinCount(), 2);

        const QPoint otherBefore = other->globalRect().topLeft();
        const QPoint firstBefore = first->globalRect().topLeft();

        // 从窗口正中起手：角与边中点上摆着缩放手柄，按在那里会变成「改大小」而不是「挪位置」
        auto       *target = static_cast<Gui::PinWindow *>(first);
        QMouseEvent press{QEvent::MouseButtonPress, QPointF{16.0, 16.0}, QPointF{16.0, 16.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(target, &press);
        QMouseEvent move{QEvent::MouseMove, QPointF{36.0, 26.0}, QPointF{36.0, 26.0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(target, &move);
        QMouseEvent release{QEvent::MouseButtonRelease, QPointF{36.0, 26.0}, QPointF{36.0, 26.0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(target, &release);

        const QPoint moved = first->globalRect().topLeft() - firstBefore;
        ASSERT_NE(moved, QPoint(0, 0)) << "这一拖本身没挪动，后面的对照没有基准";
        EXPECT_EQ(other->globalRect().topLeft(), otherBefore + moved) << "选中集里的另一张没按同一位移跟着挪";
    }

    /**
     * @brief 钉住整组缩放：在一张上滚一格，选中集里其余的按同一倍率跟着缩
     */
    TEST_F(PinManagerFixture, WheelScaleFollowsTheSelection)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(80, 80));
        auto *first = pins.pinAt(0);
        auto *other = pins.pinAt(1);
        ASSERT_NE(first, nullptr);
        ASSERT_NE(other, nullptr);

        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*first));
        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*other));

        QWheelEvent wheel{QPointF{5.0, 5.0}, QPointF{5.0, 5.0}, QPoint{0, 0}, QPoint{0, 120}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false};
        QApplication::sendEvent(static_cast<Gui::PinWindow *>(first), &wheel);

        EXPECT_GT(first->scale(), 1.0) << "在这一张上滚一格它自己没缩";
        EXPECT_NEAR(other->scale(), first->scale(), 0.0001) << "选中集里的另一张没按同一倍率跟着缩";
    }

    /**
     * @brief 钉住菜单里的状态开关对整组生效：多选时点「保持置顶」，整组一起翻
     */
    TEST_F(PinManagerFixture, BatchMenuAppliesToTheWholeSelection)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(80, 80));
        auto *first = pins.pinAt(0);
        auto *other = pins.pinAt(1);
        ASSERT_NE(first, nullptr);
        ASSERT_NE(other, nullptr);

        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*first));
        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*other));
        ASSERT_TRUE(first->isAlwaysOnTop());

        auto *menu      = static_cast<Gui::PinWindow *>(first)->buildContextMenu();
        auto *pinAction = findAction(*menu, QString::fromUtf8("保持置顶"));
        ASSERT_NE(pinAction, nullptr) << "菜单里没有「保持置顶」这一项";
        pinAction->trigger();
        delete menu;

        EXPECT_FALSE(first->isAlwaysOnTop()) << "发起的那一张没跟着翻";
        EXPECT_FALSE(other->isAlwaysOnTop()) << "选中集里的另一张没跟着翻";
    }

    /**
     * @brief 钉住整组关闭：多选时按关闭＝整组一起关
     */
    TEST_F(PinManagerFixture, BatchCloseClosesTheWholeSelection)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(80, 80));
        auto *first = pins.pinAt(0);
        auto *other = pins.pinAt(1);
        ASSERT_NE(first, nullptr);
        ASSERT_NE(other, nullptr);

        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*first));
        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*other));

        auto *menu      = static_cast<Gui::PinWindow *>(first)->buildContextMenu();
        auto *closeItem = findAction(*menu, QString::fromUtf8("关闭"));
        ASSERT_NE(closeItem, nullptr);
        // 菜单是那一张的子对象：整组关闭把宿主也析构了，菜单跟着一起没——这里不再自己 delete
        closeItem->trigger();

        EXPECT_EQ(pins.count(), 0) << "多选里按关闭只关掉了这一张";
    }

    /**
     * @brief 钉住 Esc 的两段含义：多选里先清选择，再按一次才关这一张
     */
    TEST_F(PinManagerFixture, EscapeClearsTheSelectionBeforeClosing)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(80, 80));
        auto *first = pins.pinAt(0);
        auto *other = pins.pinAt(1);
        ASSERT_NE(first, nullptr);
        ASSERT_NE(other, nullptr);

        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*first));
        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*other));

        const auto escape = [](QWidget &target)
        {
            QKeyEvent event{QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier};
            QApplication::sendEvent(&target, &event);
        };

        escape(*static_cast<Gui::PinWindow *>(first));
        EXPECT_EQ(pins.selectedPinCount(), 0) << "第一次 Esc 没清选择";
        EXPECT_EQ(pins.count(), 2) << "第一次 Esc 把贴图也关了：关闭是一组一起的动作，得再按一次";

        escape(*static_cast<Gui::PinWindow *>(first));
        EXPECT_EQ(pins.count(), 1) << "第二次 Esc 该关掉这一张";
    }

    /**
     * @brief 钉住两处会清选择的时机：切组与整桌收起——留着的选中集会指向看不见的那几张
     */
    TEST_F(PinManagerFixture, SwitchingGroupsOrConcealingAllClearsTheSelection)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(80, 80));

        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*pins.pinAt(0)));
        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*pins.pinAt(1)));
        ASSERT_EQ(pins.selectedPinCount(), 2);

        // 建第二组再切过去：选中集该清空
        ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value());
        ASSERT_TRUE(pins.switchToNextGroup().has_value());
        EXPECT_EQ(pins.selectedPinCount(), 0) << "切组之后选中集还留着：那几张已经不在屏上了";

        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*pins.pinAt(0)));
        ASSERT_EQ(pins.selectedPinCount(), 1);
        static_cast<void>(pins.setAllPinsConcealed(true));
        EXPECT_EQ(pins.selectedPinCount(), 0) << "整桌收起之后选中集还留着";
    }

    TEST_F(PinManagerFixture, MovingSelectedPinAwayClearsItsSelectionBeforeBatchClose)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(80, 80));
        auto *kept = static_cast<Gui::PinWindow *>(pins.pinAt(0));
        auto *moved = static_cast<Gui::PinWindow *>(pins.pinAt(1));
        ASSERT_NE(kept, nullptr);
        ASSERT_NE(moved, nullptr);
        pins.togglePinSelection(*kept);
        pins.togglePinSelection(*moved);
        ASSERT_EQ(pins.selectedPinCount(), 2);

        ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value());
        EXPECT_TRUE(moved->isConcealed());
        EXPECT_FALSE(kept->isConcealed());
        EXPECT_FALSE(moved->isSelected()) << "移走的贴图不该还在选中集里";
        EXPECT_TRUE(kept->isSelected());
        EXPECT_EQ(kept->selectionCount(), 1);
        EXPECT_EQ(pins.selectedPinCount(), 1);

        auto *menu = kept->buildContextMenu();
        auto *closeItem = findAction(*menu, QString::fromUtf8("关闭"));
        ASSERT_NE(closeItem, nullptr);
        closeItem->trigger();
        EXPECT_EQ(pins.count(), 1) << "只该关闭仍在屏上的这张，隐藏组里那张要留住";
        EXPECT_EQ(pins.pinAt(0), moved) << "不该把隐藏组里的贴图一并关掉";
    }

    /**
     * @brief 钉住 Solo 的本义：开着时只有主角在屏上，关掉其余几张原样回来
     */
    TEST_F(PinManagerFixture, SoloHidesTheOthersAndTheToggleBringsThemBack)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(80, 80));
        pins.addPin(makeImage(), QPoint(150, 150));
        auto *first = pins.pinAt(0);
        ASSERT_NE(first, nullptr);

        pins.setPinSolo(static_cast<Gui::PinWindow &>(*first), true);
        EXPECT_TRUE(pins.pinIsSolo(static_cast<const Gui::PinWindow &>(*first)));
        EXPECT_TRUE(static_cast<Gui::PinWindow *>(pins.pinAt(0))->isSolo()) << "主角态没推给窗口（菜单项的勾选态照它走）";
        EXPECT_FALSE(static_cast<Gui::PinWindow *>(pins.pinAt(1))->isSolo()) << "非主角被推成了主角";
        EXPECT_TRUE(isOnDesk(pins.pinAt(0))) << "主角自己该留在屏上";
        EXPECT_FALSE(isOnDesk(pins.pinAt(1))) << "其余的没收起来，Solo 没生效";
        EXPECT_FALSE(isOnDesk(pins.pinAt(2)));

        pins.setPinSolo(static_cast<Gui::PinWindow &>(*first), false);
        EXPECT_FALSE(pins.pinIsSolo(static_cast<const Gui::PinWindow &>(*first)));
        EXPECT_TRUE(isOnDesk(pins.pinAt(0)) && isOnDesk(pins.pinAt(1)) && isOnDesk(pins.pinAt(2))) << "关掉 Solo 之后其余几张没回来";
    }

    /**
     * @brief 钉住主角被关掉时 Solo 自动落掉：其余几张该回来
     */
    TEST_F(PinManagerFixture, SoloEndsWhenItsPinIsClosed)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(80, 80));
        auto *solo = pins.pinAt(0);
        ASSERT_NE(solo, nullptr);
        pins.setPinSolo(static_cast<Gui::PinWindow &>(*solo), true);
        ASSERT_FALSE(isOnDesk(pins.pinAt(1)));

        static_cast<Gui::PinWindow *>(solo)->close();
        emit static_cast<Gui::PinWindow *>(solo)->closedByUser();

        EXPECT_FALSE(pins.pinIsSolo(static_cast<const Gui::PinWindow &>(*pins.pinAt(0)))) << "主角没了 Solo 还挂着";
        EXPECT_TRUE(isOnDesk(pins.pinAt(0))) << "主角被关掉之后其余几张没回来";
    }

    /**
     * @brief 钉住新贴一张时 Solo 自动落掉：新贴的自己该看得见
     */
    TEST_F(PinManagerFixture, SoloEndsWhenANewPinArrives)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(80, 80));
        pins.setPinSolo(static_cast<Gui::PinWindow &>(*pins.pinAt(0)), true);
        pins.addPin(makeImage(), QPoint(150, 150));

        EXPECT_TRUE(isOnDesk(pins.pinAt(2))) << "新贴的一张被 Solo 挡在屏外";
        EXPECT_TRUE(isOnDesk(pins.pinAt(1))) << "新贴一张之后其余几张没回来";
    }

    /**
     * @brief 钉住切组时 Solo 自动落掉：换的是一桌人
     */
    TEST_F(PinManagerFixture, SoloEndsOnGroupSwitch)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(80, 80));
        pins.setPinSolo(static_cast<Gui::PinWindow &>(*pins.pinAt(0)), true);
        ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value());
        ASSERT_TRUE(pins.switchToNextGroup().has_value());
        EXPECT_FALSE(pins.pinIsSolo(static_cast<const Gui::PinWindow &>(*pins.pinAt(0)))) << "切组之后 Solo 还挂着";
    }

    /**
     * @brief 钉住 Solo 与选中集互不打架：开 Solo 会把选中集清掉（其余几张已经不在屏上）
     */
    TEST_F(PinManagerFixture, SoloClearsTheSelection)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(80, 80));
        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*pins.pinAt(0)));
        pins.togglePinSelection(static_cast<Gui::PinWindow &>(*pins.pinAt(1)));
        ASSERT_EQ(pins.selectedPinCount(), 2);

        pins.setPinSolo(static_cast<Gui::PinWindow &>(*pins.pinAt(0)), true);
        EXPECT_EQ(pins.selectedPinCount(), 0) << "开 Solo 之后选中集还留着：那几张已经不在屏上了";
    }

    /**
     * @brief 钉住整组关闭会结束 Solo、摘掉选中，并把剩下的贴图摆回桌面
     * @details closeGroup 先把成员移出在册表再关窗，forget 看不到这些窗口，Solo 的主角指针就留成了悬空的；
     *          显隐判据仍按「有主角」算，剩下那一组会被一起收起，看上去像整桌贴图都被关了。
     *          选中集里被关掉的那张也要从张数读数里摘掉，否则剩下那张还记着旧的张数。
     */
    TEST_F(PinManagerFixture, ClosingGroupEndsSoloAndBringsTheOthersBack)
    {
        auto &pins = makeManager();
        auto &solo = static_cast<Gui::PinWindow &>(pins.addPin(makeImage(), QPoint(10, 10)));
        pins.addPin(makeImage(), QPoint(80, 80));
        ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value()) << "把第二张移到别组没成功";

        pins.setPinSolo(solo, true);
        pins.togglePinSelection(solo);
        ASSERT_EQ(pins.selectedPinCount(), 1) << "前提不对：选中集里该正好是会被关掉的那张";

        ASSERT_EQ(pins.closeGroup(1), 1) << "第一组只有这一张，该关掉一张";
        ASSERT_EQ(pins.count(), 1) << "关完只剩第二组那一张";

        EXPECT_TRUE(isOnDesk(pins.pinAt(0))) << "Solo 主角被整组关掉后，其余贴图还被 Solo 挡着";
        EXPECT_FALSE(pins.pinIsSolo(*static_cast<Gui::PinWindow *>(pins.pinAt(0)))) << "剩下的那张被当成了 Solo 主角";
        EXPECT_EQ(pins.selectedPinCount(), 0) << "关掉的那张还留在选中集的账上";
        EXPECT_EQ(static_cast<Gui::PinWindow *>(pins.pinAt(0))->selectionCount(), 0) << "剩下那张手里的选中张数没跟着改：它还以为自己在一组里";
    }

    /**
     * @brief 钉住取消鼠标穿透不会把收着的贴图摆回桌面
     * @details 改窗口标志要重新映射才生效，但只有原本就在桌上的窗口才该重新 show；
     *          托盘那一键遍历所有穿透中的贴图，顺手把别组或收起态的窗口摆出来，
     *          用户看到的就是「取消一个开关，桌上多出一张图」。
     */
    TEST_F(PinManagerFixture, ClearingMouseThroughKeepsConcealedPinsHidden)
    {
        if (!integration().capabilities().clickThrough)
        {
            GTEST_SKIP() << "这台机器没有鼠标穿透能力，这一条判据造不出前提";
        }

        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        auto &hidden = static_cast<Gui::PinWindow &>(pins.addPin(makeImage(), QPoint(80, 80)));
        ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value()) << "把第二张移到别组没成功";
        ASSERT_FALSE(isOnDesk(&hidden)) << "前提不对：别组的那张该是收着的";

        ASSERT_TRUE(hidden.setMouseThrough(true).has_value()) << "这台机器不支持穿透，前提造不出来";
        EXPECT_FALSE(isOnDesk(&hidden)) << "开穿透的那一刻把收着的贴图摆回了桌面";

        EXPECT_EQ(pins.clearMouseThrough(), 1) << "在穿透里的那一张该被取消";
        EXPECT_FALSE(hidden.isMouseThrough()) << "穿透没取消掉";
        EXPECT_FALSE(isOnDesk(&hidden)) << "取消穿透把别组的贴图摆回了桌面";
    }

    /**
     * @brief 钉住替换内容只换像素：逻辑尺寸跟着新图走，倍率与摆的中心都不动
     * @details 按 `Ctrl+V` 要的是「这张图换了」，不是「这张贴图挪了位、又回到 1:1」——
     *          尺寸、倍率、中心三样里只有尺寸该动。
     */
    TEST_F(PinManagerFixture, ReplacingContentSwapsTheImageAndKeepsWhereItSits)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(40, 40));
        auto *pin = pins.pinAt(0);
        ASSERT_NE(pin, nullptr);
        pin->setScale(2.0);
        const auto  centerBefore = pin->globalRect().center();
        const QSize replacementSize{7, 3};
        ASSERT_GT(pin->state().logicalSize.width(), replacementSize.width()) << "前提不对：原图得比替换那张宽，不然判不出换没换";

        QImage replacement{replacementSize, QImage::Format_ARGB32};
        replacement.fill(QColor{10, 200, 30});
        const auto replaced = pins.replacePinContent(0, replacement);
        ASSERT_TRUE(replaced.has_value()) << replaced.error().message;

        EXPECT_EQ(pin->state().logicalSize, QSizeF{replacementSize}) << "逻辑尺寸该跟着新图走";
        EXPECT_NEAR(pin->state().scale, 2.0, 1e-9) << "换内容不该动缩放倍率";
        // 尺寸变了而中心不动：applyGeometry 就是按中心重算矩形的，取整会带来一像素以内的差
        EXPECT_NEAR(pin->globalRect().center().x(), centerBefore.x(), 1.0) << "换内容不该把贴图挪走";
        EXPECT_NEAR(pin->globalRect().center().y(), centerBefore.y(), 1.0) << "换内容不该把贴图挪走";
    }

    /**
     * @brief 钉住替换的两道拒绝：动图不换（下一帧会盖回来），不在册的索引直接拒
     * @details 两道都回中文原因与出路，且原来那份像素一律不动——「替换失败」不该把贴图刷白。
     */
    TEST_F(PinManagerFixture, ReplacingContentRefusesAnimatedPinsAndUnknownIndexes)
    {
        // 素材文件名按用例名给：ctest 把每条用例当独立进程起，共用一个路径会互相盖掉
        const auto gifPath = PinTestAssets::writeTwoFrameGif(std::filesystem::temp_directory_path() / "GyanisScribe-PinManager-replace-refuses-animated.gif");
        ASSERT_FALSE(gifPath.isEmpty()) << "素材没落到临时文件上";

        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(30, 30), gifPath);
        auto *pin = dynamic_cast<Gui::PinWindow *>(pins.pinAt(0));
        ASSERT_NE(pin, nullptr) << "管理器里的贴图不是 PinWindow，动图这一判据接不上";
        ASSERT_TRUE(pin->isAnimated()) << "前提不对：这一张没被当成动图接上";

        QImage replacement{7, 3, QImage::Format_ARGB32};
        replacement.fill(QColor{10, 200, 30});

        const auto refused = pins.replacePinContent(0, replacement);
        ASSERT_FALSE(refused.has_value()) << "动图被换掉了：下一帧一到就把它盖回去";
        EXPECT_EQ(refused.error().code, Base::ErrorCode::InvalidArgument);
        EXPECT_NE(refused.error().message.find("动图"), std::string::npos) << "拒绝文案要点名动图，实际：" << refused.error().message;
        EXPECT_NE(refused.error().message.find("静态图"), std::string::npos) << "拒绝文案要给出出路（先存成静态图），实际：" << refused.error().message;
        const QSizeF originalSize{kImageWidth, kImageHeight};
        EXPECT_EQ(pin->state().logicalSize, originalSize) << "被拒的那一次不该留下半份替换";

        const auto missing = pins.replacePinContent(pins.count(), replacement);
        ASSERT_FALSE(missing.has_value()) << "不在册的索引被放过了";
        EXPECT_EQ(missing.error().code, Base::ErrorCode::InvalidArgument);
    }

    /**
     * @brief 钉住 `Ctrl+A` 那一路只选在桌上的那几张
     * @details 收着的与在别组的那几张不在屏上，整组动作落在它们身上没人看得见，等于凭空改状态。
     */
    TEST_F(PinManagerFixture, SelectAllVisiblePinsPicksOnlyTheOnesOnTheDesk)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(60, 60));
        pins.addPin(makeImage(), QPoint(120, 120));
        ASSERT_TRUE(pins.movePinToGroup(2, 2).has_value()) << "把第三张移到别组没成功";
        ASSERT_TRUE(isOnDesk(pins.pinAt(0)) && isOnDesk(pins.pinAt(1))) << "前两张该还在桌上";
        ASSERT_FALSE(isOnDesk(pins.pinAt(2))) << "移走的那张该从桌上收起";

        pins.selectAllVisiblePins();
        EXPECT_EQ(pins.selectedPinCount(), 2) << "全选只该挑在桌上的那两张";

        auto *first     = dynamic_cast<Gui::PinWindow *>(pins.pinAt(0));
        auto *concealed = dynamic_cast<Gui::PinWindow *>(pins.pinAt(2));
        ASSERT_NE(first, nullptr);
        ASSERT_NE(concealed, nullptr);
        EXPECT_TRUE(first->isSelected()) << "在桌上的那张没被选进集";
        EXPECT_FALSE(concealed->isSelected()) << "收着的那张被选进了集：整组动作会落到看不见的图上";

        pins.clearPinSelection();
        EXPECT_EQ(pins.selectedPinCount(), 0) << "全选之后清不干净，后面的整组操作就没有出口";
    }

    /**
     * @brief 钉住关闭留下可恢复的一份、销毁不留，以及取完要报「没有了」
     * @details 两条路都会把窗口从在册表摘掉，区别只在那份像素抄没抄——用户按的就是这一格差别。
     */
    TEST_F(PinManagerFixture, ClosedPinsAreRecoverableAndDestroyedOnesAreNot)
    {
        auto &pins = makeManager();
        // 两张给成不同颜色：只数张数认不出「抄走的是哪一份」——把两档反过来照样数得对
        QImage closedImage{QSize{8, 8}, QImage::Format_ARGB32};
        closedImage.fill(QColor{200, 30, 30});
        QImage destroyedImage{QSize{8, 8}, QImage::Format_ARGB32};
        destroyedImage.fill(QColor{30, 30, 200});
        pins.addPin(closedImage, QPoint(10, 10));
        pins.addPin(destroyedImage, QPoint(60, 60));
        auto *first  = dynamic_cast<Gui::PinWindow *>(pins.pinAt(0));
        auto *second = dynamic_cast<Gui::PinWindow *>(pins.pinAt(1));
        ASSERT_NE(first, nullptr);
        ASSERT_NE(second, nullptr);

        emit first->closedByUser();
        emit second->destroyRequested();

        EXPECT_EQ(pins.count(), 0) << "两条路都得把这一张从在册表里摘掉";
        EXPECT_EQ(pins.closedPinCount(), 1) << "关闭的那张该留下一份可按回来的，销毁的那张不该留";

        const auto taken = pins.takeClosedPin();
        ASSERT_TRUE(taken.has_value()) << "关掉的那张该按得回来";
        const QColor closedCorner = taken->image.pixelColor(0, 0);
        EXPECT_EQ(closedCorner, QColor(200, 30, 30)) << "留下的必须是被关闭那一张的像素：抄错人等于两张都回不来";
        EXPECT_FALSE(taken->image.isNull()) << "抄下来的那份不能是空图：空图按出来是一张看不见的贴图";
        EXPECT_EQ(pins.closedPinCount(), 0);
        EXPECT_FALSE(pins.takeClosedPin().has_value()) << "取完就该说没有了，别让调用方去猜册子空没空";
    }

    /**
     * @brief 钉住可恢复那份册子只留最新五条
     * @details 上限之内的像素是「手滑关错了」的代价，超出就变成一份没人认领的内存：这条判据钉的是它真的会挤掉。
     */
    TEST_F(PinManagerFixture, ClosedPinHistoryKeepsOnlyTheNewestFive)
    {
        auto &pins = makeManager();
        for (auto index = 0; index < 7; ++index)
        {
            pins.addPin(makeImage(), QPoint(10 * index, 10 * index));
        }
        ASSERT_EQ(pins.count(), 7);

        while (pins.count() > 0)
        {
            auto *pin = dynamic_cast<Gui::PinWindow *>(pins.pinAt(0));
            ASSERT_NE(pin, nullptr);
            emit pin->closedByUser();
        }

        EXPECT_EQ(pins.closedPinCount(), static_cast<int>(Gui::kClosedPinHistorySize)) << "关掉七张只该留得回五张";
    }

    /**
     * @brief 钉住整组「批量保存」逐张落盘：选中两张写两份，没选的那张不参与
     * @details 同一次里几张的模板名会撞在同一个时间戳上，让位去重那一档正是这种时候才走；
     *          判据取目录里的文件数，不只看报出去的那个计数——两者不同解就算实现坏了。
     */
    TEST_F(PinManagerFixture, SavingSelectionWritesOneFilePerSelectedPin)
    {
        const auto target = std::filesystem::temp_directory_path() / std::format("GyanisScribe-PinManager-{}", ::testing::UnitTest::GetInstance()->current_test_info()->name());
        std::error_code ignored;
        std::filesystem::remove_all(target, ignored);
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kPathScreenshot, QVariant(Base::Paths::toDisplayText(target))).has_value());
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kSaveImageFormat, QVariant(QStringLiteral("Png"))).has_value());
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kSaveNameTemplate, QVariant(QStringLiteral("pin_%date%"))).has_value());

        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(60, 10));
        pins.addPin(makeImage(), QPoint(110, 10));
        auto *first  = dynamic_cast<Gui::PinWindow *>(pins.pinAt(0));
        auto *second = dynamic_cast<Gui::PinWindow *>(pins.pinAt(1));
        ASSERT_NE(first, nullptr);
        ASSERT_NE(second, nullptr);
        pins.togglePinSelection(*first);
        pins.togglePinSelection(*second);

        const auto report = pins.saveSelectedPins(*first);
        EXPECT_EQ(report.saved, 2) << "选中两张就该写成两份文件，没选的那张不该跟着存";
        EXPECT_EQ(report.failed, 0) << "这一档不该有失败，原因：" << report.reason.toStdString();

        int files = 0;
        for (const auto &entry: std::filesystem::directory_iterator(target, ignored))
        {
            EXPECT_EQ(entry.path().extension().string(), ".png") << "后缀没跟着设置里那一档格式：" << entry.path().filename().string();
            ++files;
        }
        EXPECT_EQ(files, 2) << "目录里的文件数与报出去的张数不同解";

        std::filesystem::remove_all(target, ignored);
    }

    /**
     * @brief 钉住批量保存把失败原因带出来：目录那一格被一个普通文件占着
     * @details 整组通常撞同一个坑，「一张都没写成」这一档必须给一句还能做的事（换一个目录），
     *          只报个数等于让人对着一个不动的目录猜。
     */
    TEST_F(PinManagerFixture, SavingSelectionReportsTheReasonWhenTheDirectoryIsUnusable)
    {
        const auto blocked = std::filesystem::temp_directory_path() / std::format("GyanisScribe-PinManager-{}", ::testing::UnitTest::GetInstance()->current_test_info()->name());
        std::error_code ignored;
        std::filesystem::remove(blocked, ignored);
        {
            std::ofstream occupant{blocked};
            occupant << "占位的不是一个目录";
        }
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kPathScreenshot, QVariant(Base::Paths::toDisplayText(blocked))).has_value());
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kSaveImageFormat, QVariant(QStringLiteral("Png"))).has_value());

        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        auto *first = dynamic_cast<Gui::PinWindow *>(pins.pinAt(0));
        ASSERT_NE(first, nullptr);

        const auto report = pins.saveSelectedPins(*first);
        EXPECT_EQ(report.saved, 0) << "目录写不出来却报了写成的张数";
        EXPECT_EQ(report.failed, 1) << "没写成那一张也要入账，不然提示会说「全存好了」";
        EXPECT_FALSE(report.reason.isEmpty()) << "失败要带原因：换目录是这里唯一还能做的事";

        std::filesystem::remove(blocked, ignored);
    }

    /**
     * @brief 钉住分组名字过了记录一圈还在，而且首尾空白被剪掉
     * @details 名字表住在配置里那一格，是「哪组叫什么」的唯一凭据；重启读不回来就等于一整桌的标签丢了。
     */
    TEST_F(PinManagerFixture, GroupNamesSurviveARestart)
    {
        {
            auto &pins = makeManager();
            pins.addPin(makeImage(), QPoint(20, 20));
            pins.addPin(makeImage(), QPoint(200, 40));
            ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value());
            ASSERT_TRUE(pins.renameGroup(2, QStringLiteral("  参照对比  ")).has_value()) << "改名被拒";
            EXPECT_EQ(pins.groupName(2), QStringLiteral("参照对比")) << "首尾空白没剪：菜单里带空格的名字像没对齐";
            ASSERT_TRUE(pins.saveLayout().has_value()) << "布局没写下去";
        }

        const auto stored = Core::loadGroupNames(settings());
        ASSERT_TRUE(stored.has_value()) << stored.error().message;
        EXPECT_EQ(stored->value(2), QStringLiteral("参照对比")) << "名字没落进配置";

        auto      &reopened = makeManager();
        const auto restored = reopened.restoreLayout();
        ASSERT_TRUE(restored.has_value()) << restored.error().message;
        EXPECT_EQ(reopened.groupName(2), QStringLiteral("参照对比")) << "名字没过夜：重启后一整桌又变回「分组 N」";
    }

    /**
     * @brief 钉住取消命名回到「分组 N」那一档：表里不留空值
     */
    TEST_F(PinManagerFixture, ClearingAGroupNameRemovesTheEntry)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(20, 20));
        pins.addPin(makeImage(), QPoint(200, 40));
        ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value());
        ASSERT_TRUE(pins.renameGroup(2, QStringLiteral("参照对比")).has_value());

        ASSERT_TRUE(pins.renameGroup(2, QStringLiteral("   ")).has_value());
        EXPECT_TRUE(pins.groupName(2).isEmpty()) << "留了一串空白的名字，菜单里就会多出一个看不见的尾巴";
    }

    /**
     * @brief 钉住删一组把成员并回第一组，名字跟着清
     * @details 删的是「这一组」这个标签，不是上面摆着的图：图要回到落点并重新摆在桌上。
     */
    TEST_F(PinManagerFixture, DeletingAGroupMovesItsMembersBackToTheFirstGroup)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(20, 20));
        pins.addPin(makeImage(), QPoint(200, 40));
        pins.addPin(makeImage(), QPoint(400, 40));
        ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value());
        ASSERT_TRUE(pins.movePinToGroup(2, 2).has_value());
        ASSERT_TRUE(pins.renameGroup(2, QStringLiteral("参照对比")).has_value());
        ASSERT_EQ(pins.groupsInUse(), (QVector<int>{1, 2})) << "前提不对：没形成两组";

        const auto deleted = pins.deleteGroup(2);
        ASSERT_TRUE(deleted.has_value()) << deleted.error().message;
        EXPECT_EQ(*deleted, 2) << "并回去的张数不对：少了就是有人被扔在看不见的一组";
        EXPECT_EQ(pins.groupsInUse().size(), 1) << "组还没了：切组会在一个空壳上停一站";
        EXPECT_TRUE(pins.groupName(2).isEmpty()) << "组没了名字还挂着";
        for (auto index = 0; index < pins.count(); ++index)
        {
            EXPECT_TRUE(isOnDesk(pins.pinAt(index))) << "并回第一组之后这几张该重新摆在桌上";
        }
    }

    /**
     * @brief 钉住第一组删不掉，且拒绝的理由说清它是落点
     * @details 这一档的拒绝面比成功面更要紧：删掉落点之后，别组再删就无处可并。
     */
    TEST_F(PinManagerFixture, DeletingTheFirstGroupIsRefusedWithTheLandingPlaceReason)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(20, 20));

        const auto refused = pins.deleteGroup(Core::kFirstPinGroup);
        ASSERT_FALSE(refused.has_value()) << "第一组被删掉了，后面删别组就没有并回去的地方";
        EXPECT_EQ(refused.error().code, GyanisScribe::Base::ErrorCode::InvalidArgument);
        EXPECT_NE(refused.error().message.find("接收"), std::string::npos) << "拒绝要说明为什么删不掉，实际：" << refused.error().message;
        EXPECT_EQ(pins.count(), 1) << "拒删归拒删，那张图不该跟着没";
    }

    /**
     * @brief 钉住一组的最后一张关掉之后，它的名字也跟着没
     * @details 不留空壳组是切组那一条的规矩：名字若活得比组长，下次切组就停在一个看不见的站上。
     */
    TEST_F(PinManagerFixture, GroupNameGoesAwayWithItsLastPin)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(20, 20));
        pins.addPin(makeImage(), QPoint(200, 40));
        ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value());
        ASSERT_TRUE(pins.renameGroup(2, QStringLiteral("待办")).has_value());
        ASSERT_EQ(pins.groupName(2), QStringLiteral("待办"));

        auto *second = dynamic_cast<Gui::PinWindow *>(pins.pinAt(1));
        ASSERT_NE(second, nullptr);
        emit second->closedByUser();

        EXPECT_TRUE(pins.groupName(2).isEmpty()) << "组里最后一张关掉了，名字还挂在册子上";
        ASSERT_TRUE(pins.saveLayout().has_value()) << "布局没写下去";
        const auto stored = Core::loadGroupNames(settings());
        ASSERT_TRUE(stored.has_value()) << stored.error().message;
        EXPECT_TRUE(stored->isEmpty()) << "内存里清了名字而记录里还留着：下次启动那个空壳组又带着名字回来";
    }

    /**
     * @brief 钉住切组走的是设置里那一圈，而不是组号升序
     * @details 三组各摆一张，顺序填「9, 1, 3, 2」：9 早已不在册要跳过，剩下的照名单排成 1,3,2。
     *          从第一组按下去该到第三组——升序的话这里是第二组，两条判据分得开；走完一圈回第一组。
     */
    TEST_F(PinManagerFixture, GroupRotationOrderDrivesWhichGroupComesNext)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(60, 60));
        pins.addPin(makeImage(), QPoint(120, 120));
        ASSERT_TRUE(pins.movePinToGroup(1, 3).has_value());
        ASSERT_TRUE(pins.movePinToGroup(2, 2).has_value());
        ASSERT_EQ(pins.groupsInUse(), (QVector<int>{1, 2, 3})) << "三组各一张的前提没摆出来";

        ASSERT_TRUE(settings()
                            .setValue(GyanisScribe::Core::kPinGroupRotationOrder, QStringList{QStringLiteral("9"), QStringLiteral("1"), QStringLiteral("3"), QStringLiteral("2")})
                            .has_value());

        const auto first = pins.switchToNextGroup();
        ASSERT_TRUE(first.has_value()) << first.error().message;
        EXPECT_EQ(*first, 3) << "按 1,3,2 这一圈，第一组的下一组是第三组，不是升序里的第二组";

        const auto second = pins.switchToNextGroup();
        ASSERT_TRUE(second.has_value()) << second.error().message;
        EXPECT_EQ(*second, 2) << "第三组之后该是第二组";

        const auto third = pins.switchToNextGroup();
        ASSERT_TRUE(third.has_value()) << third.error().message;
        EXPECT_EQ(*third, 1) << "走完一圈该回第一组";
    }

    /**
     * @brief 钉住名单填歪时切组照旧能用，退回升序
     * @details 一格填歪不该把键盘上的切组整个卡死：报一句原因，按组号升序继续走。
     *          「2, 2」是重复组号那一类坏值——它看上去能用，但那一组在一圈里出现两次。
     */
    TEST_F(PinManagerFixture, BrokenRotationOrderFallsBackToAscending)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(10, 10));
        pins.addPin(makeImage(), QPoint(60, 60));
        pins.addPin(makeImage(), QPoint(120, 120));
        ASSERT_TRUE(pins.movePinToGroup(1, 3).has_value());
        ASSERT_TRUE(pins.movePinToGroup(2, 2).has_value());

        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kPinGroupRotationOrder, QStringList{QStringLiteral("2"), QStringLiteral("2")}).has_value());

        const auto switched = pins.switchToNextGroup();
        ASSERT_TRUE(switched.has_value()) << "名单坏了切组就该退回升序，而不是拒掉这一次：" << switched.error().message;
        EXPECT_EQ(*switched, 2) << "升序里第一组的下一组是第二组";
    }


    /**
     * @brief 钉住「刷新这一张」要重抓的那块矩形就是图本身占的那块
     * @details 判据取窗口自己的 globalRect：刷新抓的是「图此刻盖住的屏幕」，
     *          拿窗口的外接框去抓，斜着的一张会把邻居窗口的像素也框进来。
     */
    TEST_F(PinManagerFixture, RefreshTargetIsTheRectTheImageCovers)
    {
        auto &pins  = makeManager();
        auto &first = pins.addPin(makeImage(), QPoint(120, 80));

        const auto target = pins.pinRefreshTarget(0);
        ASSERT_TRUE(target.has_value()) << target.error().message;
        EXPECT_EQ(*target, static_cast<const Gui::PinWindow &>(first).imageGlobalRect())
            << "静图、没旋转时，重抓的矩形就该是这张图占的那块（不含默认阴影留边）";
    }

    /**
     * @brief 钉住不许刷新的那两档与不在册的索引，各自把出路说清
     * @details 缩略图那块方块的面积不是这张图的面积；动图换上去的静态像素会被下一帧盖掉——
     *          两档都该拒绝并报出原因，而不是抓一块错的画面糊上去。
     */
    TEST_F(PinManagerFixture, RefreshTargetRefusesThumbnailsAnimatedPinsAndUnknownIndexes)
    {
        auto &pins  = makeManager();
        auto &first = pins.addPin(makeImage(), QPoint(20, 20));

        const auto gifPath = PinTestAssets::writeTwoFrameGif(std::filesystem::temp_directory_path() / "GyanisScribe-PinManager-refresh-refuses-animated.gif");
        ASSERT_FALSE(gifPath.isEmpty()) << "素材没落到临时文件上";
        auto &animated = pins.addPin(makeImage(), QPoint(200, 20), gifPath);
        ASSERT_TRUE(static_cast<Gui::PinWindow *>(&animated)->isAnimated()) << "前提不对：这一张没被当成动图接上";

        const auto refusedAnimated = pins.pinRefreshTarget(1);
        ASSERT_FALSE(refusedAnimated.has_value());
        EXPECT_NE(refusedAnimated.error().message.find("动图"), std::string::npos) << refusedAnimated.error().message;

        static_cast<Gui::PinWindow *>(&first)->setThumbnailMode(true);
        const auto refusedThumbnail = pins.pinRefreshTarget(0);
        ASSERT_FALSE(refusedThumbnail.has_value());
        EXPECT_NE(refusedThumbnail.error().message.find("缩略图"), std::string::npos) << refusedThumbnail.error().message;

        const auto missing = pins.pinRefreshTarget(7);
        ASSERT_FALSE(missing.has_value());
        EXPECT_NE(missing.error().message.find("未找到"), std::string::npos) << missing.error().message;
    }

    /**
     * @brief 钉住「有人按了刷新」报的是那一张的在册序号
     * @details 管理器只把像素交回界面层，认人靠的就是这个序号：报错一张刷成另一张，
     *          用户看到的是「我按的这张没动，别的那张跳了」。
     */
    TEST_F(PinManagerFixture, RefreshRequestCarriesTheIndexOfThePinThatAsked)
    {
        auto &pins = makeManager();
        pins.addPin(makeImage(), QPoint(20, 20));
        auto &second = pins.addPin(makeImage(), QPoint(200, 20));

        std::vector<int> seen;
        QObject::connect(&pins, &Gui::PinManager::pinRefreshRequested, [&seen](const int index) { seen.push_back(index); });

        QKeyEvent press{QEvent::KeyPress, Qt::Key_F5, Qt::NoModifier};
        QApplication::sendEvent(static_cast<Gui::PinWindow *>(&second), &press);

        ASSERT_EQ(seen.size(), 1u);
        EXPECT_EQ(seen.front(), 1) << "按在第二张上，报出的却是别的序号";
    }

    /**
     * @brief 钉住「抓屏那一刻把这一张藏起来」的两半：抓的时候它不在桌上，抓完一定摆回
     * @details 贴图是置顶窗：不藏就会抓到贴图的自己，第二次刷新起画面冻在第一帧。
     *          摆回要覆盖抓取失败那一路——只藏不回等于把用户的一张图刷没了。
     */
    TEST_F(PinManagerFixture, GrabWithPinHiddenHidesItDuringTheGrabAndAlwaysBringsItBack)
    {
        auto &pins   = makeManager();
        auto &first  = pins.addPin(makeImage(), QPoint(60, 60));
        auto *window = static_cast<Gui::PinWindow *>(&first);
        window->setAttribute(Qt::WA_DontShowOnScreen);
        window->show();
        ASSERT_TRUE(window->isVisible()) << "前提不对：这张该在桌上";

        std::vector<bool> visibleDuringGrab;
        const auto        grab = [&visibleDuringGrab, window]() -> Base::Expected<Base::CapturedImage>
        {
            visibleDuringGrab.push_back(window->isVisible());
            return Base::CapturedImage{};
        };
        const auto ok = pins.grabWithPinHidden(0, grab);
        ASSERT_TRUE(ok.has_value());
        ASSERT_EQ(visibleDuringGrab.size(), 1u);
        EXPECT_FALSE(visibleDuringGrab.front()) << "抓的时候没把这一张藏起来：抓回来的会是贴图的自己";
        EXPECT_TRUE(window->isVisible()) << "抓完没摆回：那张图从此不在桌上";

        // 抓取失败那一路同样要摆回
        visibleDuringGrab.clear();
        const auto failingGrab = [&visibleDuringGrab, window]() -> Base::Expected<Base::CapturedImage>
        {
            visibleDuringGrab.push_back(window->isVisible());
            return std::unexpected(Base::Error{Base::ErrorCode::ScreenUnavailable, GyanisScribe::Base::uiTextUtf8("抓不到这块屏幕")});
        };
        const auto failed = pins.grabWithPinHidden(0, failingGrab);
        ASSERT_FALSE(failed.has_value());
        EXPECT_FALSE(visibleDuringGrab.front()) << "失败那一路也得先藏起来";
        EXPECT_TRUE(window->isVisible()) << "抓取失败就把这一张留在桌上不见了";
    }


    /**
     * @brief 钉住「换内容之后的显示尺寸 = 像素 ÷ 那份像素自带的 dpr」
     * @details 抓屏那一路交回的是物理像素（图像的 dpr 被清成 1），贴图刷新那一路要把这块屏的 dpr 带回去，
     *          否则换一次内容就把图放大 dpr 倍。这一格折算是 replaceContent 唯一的尺寸来源，先把它钉住：
     *          丢 dpr 的那一版在这里当场红（80×40 当成 80×40 逻辑像素摆出来）。
     */
    TEST_F(PinManagerFixture, ReplacingContentDerivesTheDisplayedSizeFromTheImageDpr)
    {
        // 宏里的花括号会被逗号拆开，两份期望尺寸先落名字
        const QSize startSize{32, 24};
        const QSize refreshedSize{40, 20};

        auto &pins = makeManager();
        auto &pin  = pins.addPin(makeImage(), QPoint(40, 40));
        ASSERT_EQ(static_cast<const Gui::PinWindow &>(pin).imageGlobalRect().size(), startSize)
            << "前提不对：起点该是按原图折出来的那块（不含默认阴影留边）";

        QImage physical{QSize{80, 40}, QImage::Format_ARGB32};
        physical.fill(QColor{20, 80, 160});
        physical.setDevicePixelRatio(2.0);
        ASSERT_TRUE(pins.replacePinContent(0, physical).has_value()) << "换内容被拒";

        EXPECT_EQ(static_cast<const Gui::PinWindow &>(pin).imageGlobalRect().size(), refreshedSize)
            << "显示尺寸没按 dpr 折算：这张图被摆成了物理像素那么大";
    }

    /**
     * @brief 钉住色卡身份从「贴出来」与「换内容」这两条路进来、并在换成别的内容时被摘干净
     * @details 界面层把颜色认出来之后是走 addPin / replacePinContent 进来的：漏掉一处，
     *          贴出来的色卡就改不了色，或换走之后那张照片上还挂着「改这一张的颜色…」。
     */
    TEST_F(PinManagerFixture, ColorCardIdentityFollowsTheContentOnBothRoutes)
    {
        auto        &pins = makeManager();
        const QColor orange{255, 136, 0};

        pins.addPin(makeImage(), QPoint(100, 100), {}, orange);
        auto *card = pins.pinAt(0);
        ASSERT_NE(card, nullptr);
        ASSERT_TRUE(card->colorCardColor().has_value()) << "贴出来时交下去的原色没进窗口";
        EXPECT_EQ(*card->colorCardColor(), orange);

        pins.addPin(makeImage(), QPoint(400, 100));
        auto *photo = pins.pinAt(1);
        ASSERT_NE(photo, nullptr);
        EXPECT_FALSE(photo->colorCardColor().has_value()) << "普通贴图凭空多出一个原色";

        // 换成另一个颜色写法：身份与记下的色一起换
        const QColor teal{0x12, 0x34, 0x56};
        ASSERT_TRUE(static_cast<bool>(pins.replacePinContent(1, makeImage(), teal))) << "替换被拒了";
        ASSERT_TRUE(photo->colorCardColor().has_value()) << "换成颜色写法之后没记下新色";
        EXPECT_EQ(*photo->colorCardColor(), teal);

        // 换成一张照片（没有颜色交进来）：这一档要摘掉，否则那张照片上还挂着改色这一项
        ASSERT_TRUE(static_cast<bool>(pins.replacePinContent(0, makeImage()))) << "替换被拒了";
        EXPECT_FALSE(card->colorCardColor().has_value()) << "换成照片之后还认得出原色，菜单里那一项会点坏这张图";
    }

    /**
     * @brief 贴 20 张 4K 图：每张都上桌、逻辑尺寸与图一致，进程工作集确实按 20 张的像素量上涨
     * @details 贴图是这类工具的常驻大头，一张 4K 图的像素就是 33MB 这个量级。先记一次工作集基线，
     *          再贴 20 张 3840×2160、底色各不相同的图（真的建 20 扇贴图窗），最后核对管理器的账与工作集涨幅。
     *          工作集门槛取 20 张像素量的一半：只要像素被真的持有（不共享同一份、不被提前丢弃），
     *          读数远高于它；门槛留出系统记账抖动，又足以让「贴了等于没贴」或「共用一份缓冲」判红。
     */
    TEST_F(PinManagerFixture, ReportsTheWorkingSetAfterTwentyUltraHdPins)
    {
        constexpr int kWide  = 3840;
        constexpr int kHigh  = 2160;
        constexpr int kCount = 20;
        constexpr std::size_t kImageBytes = static_cast<std::size_t>(kWide) * static_cast<std::size_t>(kHigh) * 4;

        const auto baseline = currentWorkingSetBytes();
        if (baseline == 0)
        {
            GTEST_SKIP() << "这台机器报不出工作集，这一格只能跳过";
        }

        auto &pins = makeManager();
        for (int index = 0; index < kCount; ++index)
        {
            QImage image{kWide, kHigh, QImage::Format_ARGB32};
            // 底色各不相同：内容完全一样时 Qt 可能在内部共享同一份像素，量出来就不是「20 张」的成本
            image.fill(QColor{index * 11 % 256, index * 29 % 256, index * 47 % 256});
            pins.addPin(image, QPoint(20 + index * 6, 20 + index * 6));
        }

        ASSERT_EQ(pins.count(), kCount) << "贴了 20 张，登记册里的张数不对";
        EXPECT_EQ(pins.visiblePinCount(), kCount) << "新贴的 20 张应当都在桌上";
        for (int index = 0; index < kCount; ++index)
        {
            const auto *pin = pins.pinAt(index);
            ASSERT_NE(pin, nullptr) << "第 " << index << " 张贴图不在登记册里";
            EXPECT_EQ(pin->state().logicalSize, (QSizeF{kWide, kHigh})) << "第 " << index << " 张的逻辑尺寸没跟着原图";
            EXPECT_GT(pin->globalRect().width(), 0) << "第 " << index << " 张在桌上没有宽度";
            EXPECT_GT(pin->globalRect().height(), 0) << "第 " << index << " 张在桌上没有高度";
        }

        const auto loaded = currentWorkingSetBytes();
        const auto growth = loaded > baseline ? loaded - baseline : 0;
        std::printf("[读数] 贴 %d 张 %d×%d 的图后进程工作集：基线 %.0f MiB → %.0f MiB（涨 %.0f MiB，每张约 %.1f MiB）%s", kCount, kWide, kHigh,
                    static_cast<double>(baseline) / (1024.0 * 1024.0), static_cast<double>(loaded) / (1024.0 * 1024.0), static_cast<double>(growth) / (1024.0 * 1024.0),
                    static_cast<double>(growth) / (1024.0 * 1024.0) / kCount, "\n");
        EXPECT_GE(growth, static_cast<std::size_t>(kCount) * kImageBytes / 2)
                << "贴了 20 张 4K 图，工作集只涨了 " << growth << " 字节（不到像素量的一半）：贴图像素没有各自留在内存里";
    }

    /**
     * @brief 钉住缓存保存的原子性：第 k 张贴图写不出来时，旧 PNG、旧配置与重启恢复出来的旧像素都不变
     * @details 旧实现先把缓存目录清空再逐张写，第 k 张失败会让整桌旧缓存消失、恢复时一张都读不回。
     *          这里注入第二张（下标 1）写失败，核对正式缓存逐字节未动、四项配置未动、没有半截临时文件留下，
     *          再用真实配置重建管理器恢复，读到的仍是旧像素与旧分组/收起状态。
     */
    TEST_F(PinManagerFixture, FailedCacheWriteKeepsOldPngsAndConfigAndRestoresOldPixels)
    {
        const QColor oldRed{210, 40, 40};
        const QColor oldGreen{40, 190, 70};
        const QColor newBlue{40, 70, 220};
        const QColor newYellow{230, 200, 40};
        {
            auto &pins = makeManager();
            pins.addPin(makeSolidImage(oldRed), QPoint(20, 20));
            pins.addPin(makeSolidImage(oldGreen), QPoint(200, 40));
            ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value());
            ASSERT_TRUE(pins.renameGroup(2, QStringLiteral("参照对比")).has_value());
            ASSERT_TRUE(pins.switchToNextGroup().has_value());
            ASSERT_EQ(pins.activeGroup(), 2);
            ASSERT_EQ(pins.setAllPinsConcealed(true), 1) << "活动组里原本露着的只有一张，收起只改这一张";
            ASSERT_TRUE(pins.saveLayout().has_value()) << "旧布局没能先落盘";
        }
        const auto cacheDir = Base::Paths::cacheDirectory() / "Pins";
        const auto oldPng0  = readFileBytes(cacheDir / "pin-0.png");
        const auto oldPng1  = readFileBytes(cacheDir / "pin-1.png");
        ASSERT_FALSE(oldPng0.empty()) << "旧布局的 pin-0.png 没写出来";
        ASSERT_FALSE(oldPng1.empty()) << "旧布局的 pin-1.png 没写出来";
        const QString oldLayout = settings().stringValue(Core::kPinLayout, QString());
        const int     oldActiveGroup = settings().intValue(Core::kPinActiveGroup, Core::kFirstPinGroup);
        const QString oldGroupNames = settings().stringValue(Core::kPinGroupNames, QString());
        const bool    oldConcealed = settings().boolValue(Core::kPinAllConcealed, false);
        ASSERT_EQ(oldActiveGroup, 2);
        ASSERT_TRUE(oldConcealed);

        {
            auto &pins = makeManager();
            ASSERT_EQ(pins.restoreLayout(), 2);
            ASSERT_TRUE(pins.replacePinContent(0, makeSolidImage(newBlue)).has_value());
            ASSERT_TRUE(pins.replacePinContent(1, makeSolidImage(newYellow)).has_value());
            ASSERT_TRUE(pins.switchToNextGroup().has_value());
            ASSERT_EQ(pins.activeGroup(), 1);
            pins.setAllPinsConcealed(false);
            pins.failNextPinSaveAtForTesting(1);
            const auto saved = pins.saveLayout();
            ASSERT_FALSE(saved.has_value()) << "注入了第二张写失败，保存不该成功";
            EXPECT_EQ(saved.error().code, Base::ErrorCode::FileWriteFailed);
        }

        EXPECT_EQ(readFileBytes(cacheDir / "pin-0.png"), oldPng0) << "第 k 张失败时第一张旧缓存被改了：整桌旧贴图已经丢了";
        EXPECT_EQ(readFileBytes(cacheDir / "pin-1.png"), oldPng1) << "第 k 张失败时旧缓存被覆盖了";
        EXPECT_EQ(settings().stringValue(Core::kPinLayout, QString()), oldLayout) << "失败时布局配置被写动了";
        EXPECT_EQ(settings().intValue(Core::kPinActiveGroup, Core::kFirstPinGroup), oldActiveGroup) << "失败时活动组被写动了";
        EXPECT_EQ(settings().stringValue(Core::kPinGroupNames, QString()), oldGroupNames) << "失败时组名表被写动了";
        EXPECT_EQ(settings().boolValue(Core::kPinAllConcealed, false), oldConcealed) << "失败时收起状态被写动了";
        EXPECT_TRUE(pinCacheLeftovers().empty()) << "失败后还留着临时文件：" << ::testing::PrintToString(pinCacheLeftovers());

        {
            auto &pins = makeManager();
            ASSERT_EQ(pins.restoreLayout(), 2) << "重建后旧布局没能恢复：缓存被失败的那次保存弄丢了";
            ASSERT_NE(pins.pinAt(0), nullptr);
            ASSERT_NE(pins.pinAt(1), nullptr);
            EXPECT_EQ(static_cast<const Gui::PinWindow &>(*pins.pinAt(0)).image().pixelColor(1, 1), oldRed) << "第一张恢复出来的不是旧像素";
            EXPECT_EQ(static_cast<const Gui::PinWindow &>(*pins.pinAt(1)).image().pixelColor(1, 1), oldGreen) << "第二张恢复出来的不是旧像素";
            EXPECT_EQ(pins.activeGroup(), 2);
            EXPECT_FALSE(isOnDesk(pins.pinAt(0))) << "全局收起状态没恢复，旧贴图该是收着的";
            EXPECT_EQ(pins.groupName(2), QStringLiteral("参照对比"));
        }
    }

    /**
     * @brief 钉住文件切换后配置写失败的整批回退：已写进去的前几项配置与已换上正式名的新 PNG 都要退回旧值
     * @details 只回退 PNG 不回退配置，重启后布局仍指向新几何；只回退配置不回退文件，重启后会读出半新半旧的像素。
     *          这里点名 kPinActiveGroup 失败（它排在 kPinLayout 之后），同时核对后两项从未被写动。
     */
    TEST_F(PinManagerFixture, ConfigWriteFailureRollsBackCacheFilesAndEarlierConfigWrites)
    {
        const QColor oldRed{210, 40, 40};
        const QColor oldGreen{40, 190, 70};
        const QColor newBlue{40, 70, 220};
        const QColor newYellow{230, 200, 40};
        {
            auto &pins = makeManager();
            pins.addPin(makeSolidImage(oldRed), QPoint(20, 20));
            pins.addPin(makeSolidImage(oldGreen), QPoint(200, 40));
            ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value());
            ASSERT_TRUE(pins.renameGroup(2, QStringLiteral("参照对比")).has_value());
            ASSERT_TRUE(pins.switchToNextGroup().has_value());
            ASSERT_EQ(pins.setAllPinsConcealed(true), 1) << "活动组里原本露着的只有一张，收起只改这一张";
            ASSERT_TRUE(pins.saveLayout().has_value());
        }
        const auto cacheDir = Base::Paths::cacheDirectory() / "Pins";
        const auto oldPng0  = readFileBytes(cacheDir / "pin-0.png");
        const auto oldPng1  = readFileBytes(cacheDir / "pin-1.png");
        ASSERT_FALSE(oldPng0.empty());
        ASSERT_FALSE(oldPng1.empty());
        const QString oldLayout = settings().stringValue(Core::kPinLayout, QString());
        const QString oldGroupNames = settings().stringValue(Core::kPinGroupNames, QString());
        ASSERT_EQ(settings().intValue(Core::kPinActiveGroup, Core::kFirstPinGroup), 2);
        ASSERT_TRUE(settings().boolValue(Core::kPinAllConcealed, false));

        {
            FailingKeySettings failing{settings()};
            failing.failKey = keyText(Core::kPinActiveGroup);
            Gui::PinManager pins{failing, integration()};
            ASSERT_EQ(pins.restoreLayout(), 2);
            ASSERT_TRUE(pins.replacePinContent(0, makeSolidImage(newBlue)).has_value());
            ASSERT_TRUE(pins.replacePinContent(1, makeSolidImage(newYellow)).has_value());
            ASSERT_TRUE(pins.switchToNextGroup().has_value());
            ASSERT_EQ(pins.activeGroup(), 1);
            pins.setAllPinsConcealed(false);
            const auto saved = pins.saveLayout();
            ASSERT_FALSE(saved.has_value()) << "活动组写不进去，保存不该报成功";
            EXPECT_EQ(saved.error().code, Base::ErrorCode::FileWriteFailed);
            // 失败已经吃过，后面析构与核对都按真实配置走
            failing.failKey.clear();
        }

        EXPECT_EQ(settings().stringValue(Core::kPinLayout, QString()), oldLayout) << "先写进去的布局项没退回旧值";
        EXPECT_EQ(settings().intValue(Core::kPinActiveGroup, Core::kFirstPinGroup), 2) << "活动组没保持旧值";
        EXPECT_EQ(settings().stringValue(Core::kPinGroupNames, QString()), oldGroupNames) << "组名表被改动了";
        EXPECT_TRUE(settings().boolValue(Core::kPinAllConcealed, false)) << "收起状态被改动了";
        EXPECT_EQ(readFileBytes(cacheDir / "pin-0.png"), oldPng0) << "配置失败后第一张旧缓存没退回来";
        EXPECT_EQ(readFileBytes(cacheDir / "pin-1.png"), oldPng1) << "配置失败后第二张旧缓存没退回来";
        EXPECT_TRUE(pinCacheLeftovers().empty()) << "配置失败后还留着临时文件：" << ::testing::PrintToString(pinCacheLeftovers());

        {
            auto &pins = makeManager();
            ASSERT_EQ(pins.restoreLayout(), 2);
            EXPECT_EQ(static_cast<const Gui::PinWindow &>(*pins.pinAt(0)).image().pixelColor(1, 1), oldRed);
            EXPECT_EQ(static_cast<const Gui::PinWindow &>(*pins.pinAt(1)).image().pixelColor(1, 1), oldGreen);
            EXPECT_EQ(pins.activeGroup(), 2);
            EXPECT_FALSE(isOnDesk(pins.pinAt(0)));
            EXPECT_EQ(pins.groupName(2), QStringLiteral("参照对比"));
        }
    }

    /**
     * @brief 钉住成功路径：新 PNG 换掉同序号的旧缓存、张数变少后的旧缓存被清掉，且不留临时名/备份名
     * @details 只写不替换会让重启后读出上一桌的像素；张数从三张减到两张时 pin-2.png 不清会一直占盘。
     */
    TEST_F(PinManagerFixture, SuccessfulSaveReplacesPinnedCacheAndDropsStaleEntries)
    {
        const QColor firstA{210, 40, 40};
        const QColor firstB{40, 190, 70};
        const QColor firstC{40, 70, 220};
        {
            auto &pins = makeManager();
            pins.addPin(makeSolidImage(firstA), QPoint(20, 20));
            pins.addPin(makeSolidImage(firstB), QPoint(200, 40));
            pins.addPin(makeSolidImage(firstC), QPoint(380, 60));
            ASSERT_TRUE(pins.saveLayout().has_value());
        }
        const auto cacheDir = Base::Paths::cacheDirectory() / "Pins";
        const auto oldPng0  = readFileBytes(cacheDir / "pin-0.png");
        const auto oldPng1  = readFileBytes(cacheDir / "pin-1.png");
        ASSERT_FALSE(oldPng0.empty());
        ASSERT_FALSE(oldPng1.empty());
        ASSERT_TRUE(std::filesystem::exists(cacheDir / "pin-2.png"));

        const QColor secondA{230, 200, 40};
        const QColor secondB{40, 200, 210};
        {
            auto &pins = makeManager();
            pins.addPin(makeSolidImage(secondA), QPoint(20, 20));
            pins.addPin(makeSolidImage(secondB), QPoint(200, 40));
            ASSERT_TRUE(pins.saveLayout().has_value()) << "成功路径的保存不该失败";
        }

        EXPECT_NE(readFileBytes(cacheDir / "pin-0.png"), oldPng0) << "同序号旧缓存没被新图替换";
        EXPECT_NE(readFileBytes(cacheDir / "pin-1.png"), oldPng1) << "同序号旧缓存没被新图替换";
        EXPECT_FALSE(std::filesystem::exists(cacheDir / "pin-2.png")) << "张数从三张减到两张后，旧缓存 pin-2.png 还在";
        EXPECT_TRUE(pinCacheLeftovers().empty()) << "成功后还留着临时文件：" << ::testing::PrintToString(pinCacheLeftovers());

        {
            auto &pins = makeManager();
            ASSERT_EQ(pins.restoreLayout(), 2);
            EXPECT_EQ(static_cast<const Gui::PinWindow &>(*pins.pinAt(0)).image().pixelColor(1, 1), secondA) << "重启后第一张读到的不是新缓存";
            EXPECT_EQ(static_cast<const Gui::PinWindow &>(*pins.pinAt(1)).image().pixelColor(1, 1), secondB) << "重启后第二张读到的不是新缓存";
        }
    }

    /**
     * @brief 钉住「收起全部」与「关闭全部」都不会挡住新贴的图，而整桌收起仍能过夜
     * @details 新增贴图清掉内存里的全局收起后必须真的露脸；closeAll 也要把这一档落掉，
     *          否则新贴的图一出来就被挡在屏外，用户以为贴图丢了。持久化的整桌收起不能因此丢。
     */
    TEST_F(PinManagerFixture, NewPinRevealsItselfAfterConcealAllAndAfterCloseAll)
    {
        auto &pins = makeManager();
        pins.addPin(makeSolidImage(QColor{210, 40, 40}), QPoint(20, 20));
        pins.addPin(makeSolidImage(QColor{40, 190, 70}), QPoint(200, 40));
        ASSERT_EQ(pins.setAllPinsConcealed(true), 2);
        EXPECT_FALSE(isOnDesk(pins.pinAt(0)));
        EXPECT_FALSE(isOnDesk(pins.pinAt(1)));

        pins.addPin(makeSolidImage(QColor{40, 70, 220}), QPoint(380, 60));
        ASSERT_EQ(pins.count(), 3);
        EXPECT_TRUE(isOnDesk(pins.pinAt(2))) << "整桌收起时新贴的图被挡在屏外：用户以为贴图丢了";
        EXPECT_TRUE(isOnDesk(pins.pinAt(0))) << "同一组里已收起的贴图该随新图一起摆回来";

        ASSERT_EQ(pins.setAllPinsConcealed(true), 3);
        ASSERT_TRUE(pins.saveLayout().has_value()) << "布局没写下去";
        {
            Gui::PinManager reopened{settings(), integration()};
            ASSERT_EQ(reopened.restoreLayout(), 3);
            EXPECT_FALSE(isOnDesk(reopened.pinAt(0))) << "持久化的整桌收起没过夜";
            EXPECT_FALSE(isOnDesk(reopened.pinAt(1)));
            EXPECT_FALSE(isOnDesk(reopened.pinAt(2)));
        }

        pins.closeAll();
        EXPECT_EQ(pins.count(), 0);
        pins.addPin(makeSolidImage(QColor{230, 200, 40}), QPoint(20, 20));
        ASSERT_EQ(pins.count(), 1);
        EXPECT_TRUE(isOnDesk(pins.pinAt(0))) << "关闭全部之后新贴的图被残留的收起状态挡住";
        EXPECT_FALSE(pins.hasActiveInlineMode());
    }

    /**
     * @brief 钉住分组保存失败时名字、成员分组与显隐都原样退回，而且用户看得到原因
     * @details 直接调用与贴图右键菜单这两条入口都要么落账要么回滚，不能内存改了磁盘没改。
     */
    TEST_F(PinManagerFixture, FailedGroupSaveRollsBackNameMembershipAndVisibility)
    {
        FailingKeySettings failing{settings()};
        Gui::PinManager    pins{failing, integration()};
        pins.addPin(makeSolidImage(QColor{210, 40, 40}), QPoint(20, 20));
        pins.addPin(makeSolidImage(QColor{40, 190, 70}), QPoint(200, 40));
        ASSERT_TRUE(pins.movePinToGroup(1, 2).has_value());
        const auto switched = pins.switchToNextGroup();
        ASSERT_TRUE(switched.has_value()) << switched.error().message;
        ASSERT_EQ(pins.activeGroup(), 2);
        ASSERT_TRUE(pins.renameGroup(2, QStringLiteral("参照对比")).has_value());
        const auto &member = static_cast<const Gui::PinWindow &>(*pins.pinAt(1));
        ASSERT_EQ(member.group(), 2);
        const bool visibleBefore = isOnDesk(pins.pinAt(1));
        const bool hiddenBefore  = isOnDesk(pins.pinAt(0));
        ASSERT_TRUE(visibleBefore);
        ASSERT_FALSE(hiddenBefore);

        QStringList messages;
        QObject::connect(&pins, &Gui::PinManager::pinMessageForUser, [&messages](const QString &message)
                         {
                             messages.append(message);
                         });
        failing.failKey = keyText(Core::kPinGroupNames);

        const auto renamed = pins.renameGroup(2, QStringLiteral("新名"));
        EXPECT_FALSE(renamed.has_value()) << "替身让配置写失败，改名却报了成功";
        EXPECT_EQ(pins.groupName(2), QStringLiteral("参照对比")) << "改名写盘失败后内存仍留着新名字";
        EXPECT_EQ(static_cast<const Gui::PinWindow &>(*pins.pinAt(1)).group(), 2);
        EXPECT_EQ(isOnDesk(pins.pinAt(1)), visibleBefore);
        EXPECT_EQ(isOnDesk(pins.pinAt(0)), hiddenBefore);

        const auto cleared = pins.renameGroup(2, QStringLiteral("   "));
        EXPECT_FALSE(cleared.has_value());
        EXPECT_EQ(pins.groupName(2), QStringLiteral("参照对比")) << "清空名字写盘失败后旧名字没退回来";

        const auto deleted = pins.deleteGroup(2);
        EXPECT_FALSE(deleted.has_value()) << "替身让配置写失败，删组却报了成功";
        EXPECT_EQ(pins.groupName(2), QStringLiteral("参照对比")) << "删组写盘失败后名字丢了";
        EXPECT_TRUE(pins.groupsInUse().contains(2)) << "删组写盘失败后这一组从册上消失了";
        EXPECT_EQ(static_cast<const Gui::PinWindow &>(*pins.pinAt(1)).group(), 2) << "删组写盘失败后成员没放回原组";
        EXPECT_EQ(isOnDesk(pins.pinAt(1)), visibleBefore) << "删组写盘失败后显隐变了";
        EXPECT_EQ(isOnDesk(pins.pinAt(0)), hiddenBefore);
        const auto onDisk = Core::loadGroupNames(settings());
        ASSERT_TRUE(onDisk.has_value()) << onDisk.error().message;
        EXPECT_EQ(onDisk->value(2), QStringLiteral("参照对比"));

        auto *withMenus = static_cast<Gui::PinWindow *>(pins.pinAt(1));
        emit withMenus->renameGroupRequested(2, QStringLiteral("另一名"));
        emit withMenus->deleteGroupRequested(2);
        ASSERT_EQ(messages.size(), 2) << "右键菜单改名/删组失败没有把原因交给界面";
        EXPECT_FALSE(messages.at(0).isEmpty());
        EXPECT_FALSE(messages.at(1).isEmpty());
        EXPECT_EQ(pins.groupName(2), QStringLiteral("参照对比"));
        EXPECT_EQ(static_cast<const Gui::PinWindow &>(*pins.pinAt(1)).group(), 2);
        EXPECT_EQ(isOnDesk(pins.pinAt(1)), visibleBefore);
        EXPECT_EQ(isOnDesk(pins.pinAt(0)), hiddenBefore);
        failing.failKey.clear();
    }

    /**
     * @brief 钉住贴图内的取色/裁剪/标注都算桌面忙碌，直到结束或窗口被收起为止
     * @details 这些模式接管鼠标与快捷键；门禁漏掉它们，全局热键就能在拖裁剪框时再起一层遮罩。
     */
    TEST_F(PinManagerFixture, InlineModesCountAsDesktopBusyUntilHiddenOrFinished)
    {
        auto &pins = makeManager();
        pins.addPin(makeSolidImage(QColor{90, 140, 210}), QPoint(20, 20));
        auto &pin = static_cast<Gui::PinWindow &>(*pins.pinAt(0));
        EXPECT_FALSE(pins.hasActiveInlineMode()) << "空闲的贴图不该占住桌面门禁";

        pin.setColorPickMode(true);
        EXPECT_TRUE(pins.hasActiveInlineMode()) << "贴图取色接管了鼠标，却不算桌面忙碌";
        pin.setColorPickMode(false);
        EXPECT_FALSE(pins.hasActiveInlineMode());

        pin.startCropping();
        ASSERT_TRUE(pin.isCropping());
        EXPECT_TRUE(pins.hasActiveInlineMode()) << "裁剪期被漏掉：全局热键可在拖框时另起一层";
        pin.show();
        QCoreApplication::processEvents();
        pin.hide();
        EXPECT_FALSE(pin.isCropping()) << "隐藏后裁剪态没被收尾";
        EXPECT_FALSE(pins.hasActiveInlineMode()) << "收起的贴图还占着桌面门禁";

        pin.show();
        QCoreApplication::processEvents();
        pin.startAnnotation();
        ASSERT_TRUE(pin.isAnnotating());
        EXPECT_TRUE(pins.hasActiveInlineMode()) << "标注期没纳入桌面忙碌门禁";
        pin.finishAnnotation();
        EXPECT_FALSE(pin.isAnnotating());
        EXPECT_FALSE(pins.hasActiveInlineMode());
    }
} // namespace GyanisScribe
