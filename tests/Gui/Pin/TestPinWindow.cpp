// 贴图窗的交互直测：键盘与双击改的是同一批状态量，判据取公开读数（缩放/角度/透明度），
// 不读私有成员——将来把几何搬到别处，这几条仍然判的是用户看得见的那一件事。
// 单测几何数学的部分住在 TestPinTransform.cpp，重启恢复住在 TestPinLayout.cpp，这里只补窗口本身那一格。

#include "Gui/Pin/PinWindow.h"

#include "Gui/Annotation/AnnotationView.h"
#include "Gui/Annotation/AnnotationToolbar.h"

#include "PinTestAssets.h"

#include "Base/Paths.h"
#include "Base/Types.h"
#include "Platform/IPlatformIntegration.h"
#include "Platform/PlatformCapabilities.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/Controls/AppShortcuts.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/Motion.h"

#include <gtest/gtest.h>

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEnterEvent>
#include <QEvent>
#include <QEventLoop>
#include <QFileInfo>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QMovie>
#include <QScreen>
#include <QSlider>
#include <QStandardPaths>
#include <QMouseEvent>
#include <QTimer>
#include <QToolButton>
#include <QTextEdit>
#include <algorithm>
#include <QPoint>
#include <QSize>
#include <QWheelEvent>

#include <array>
#include <filesystem>
#include <cmath>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <vector>

// 整份用例 nest 进工程命名空间：匿名命名空间在外面时 `Base::Expected` 这类写法认不到名字
namespace GyanisScribe
{
    namespace
    {
        std::unique_ptr<QApplication> application;

        constexpr int    kImageEdge        = 40;
        constexpr double kScaleTolerance   = 0.001;
        constexpr double kDegreesTolerance = 0.01;
        constexpr double kOpacityTolerance = 0.001;

        /// 造一张不透明的小图：贴图窗只按 devicePixelRatio 折逻辑尺寸，颜色不参与这几条判据
        QImage makeImage()
        {
            QImage image{QSize{kImageEdge, kImageEdge}, QImage::Format_ARGB32};
            image.fill(QColor{200, 60, 60});
            image.setDevicePixelRatio(1.0);
            return image;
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

        /// 投一条按键事件：判据不依赖「窗口恰好是当前焦点」
        void pressKey(QWidget &target, const Qt::Key key, const Qt::KeyboardModifiers modifiers = Qt::NoModifier)
        {
            QKeyEvent event{QEvent::KeyPress, key, modifiers};
            QApplication::sendEvent(&target, &event);
        }

        /// 投一条左键双击：位置给两份（窗口内与全局），buttons 给 NoButton——与 Qt 自己发双击的形状一致
        void doubleClickLeft(QWidget &target)
        {
            QMouseEvent event{QEvent::MouseButtonDblClick, QPointF{5.0, 5.0}, QPointF{5.0, 5.0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
            QApplication::sendEvent(&target, &event);
        }

        /// 投一条窗口失活/焦点离开：FocusOut 带 ActiveWindowFocusReason，其余用普通状态变化事件
        void sendWindowState(QWidget &target, const QEvent::Type type)
        {
            if (type == QEvent::FocusOut)
            {
                QFocusEvent event{QEvent::FocusOut, Qt::ActiveWindowFocusReason};
                QApplication::sendEvent(&target, &event);
            } else
            {
                QEvent event{type};
                QApplication::sendEvent(&target, &event);
            }
        }

        /// 在右边缘带子上按下并往外拖 20 格（丢掉松开事件之前的那一刻），返回拖完时窗口的几何快照
        [[nodiscard]] QRect dragRightEdgeOutward(Gui::PinWindow &window)
        {
            const auto    before      = window.size();
            const QPointF pressLocal{static_cast<double>(before.width()) - 2.0, static_cast<double>(before.height()) / 2.0 + 8.0};
            const QPoint  pressGlobal = window.pos() + pressLocal.toPoint();
            QMouseEvent   press{QEvent::MouseButtonPress, pressLocal, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
            QApplication::sendEvent(&window, &press);

            const QPointF draggedLocal{pressLocal.x() + 20.0, pressLocal.y()};
            const QPoint  draggedGlobal{window.pos() + draggedLocal.toPoint()};
            QMouseEvent   drag{QEvent::MouseMove, draggedLocal, draggedGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
            QApplication::sendEvent(&window, &drag);
            return QRect{window.pos(), window.size()};
        }

        /// 浮点判等：状态量都是 double，容差吃掉最后的位噪声
        [[nodiscard]] bool nearEqual(const double actual, const double expected, const double tolerance)
        {
            return std::abs(actual - expected) <= tolerance;
        }

        class PinWindowFixture : public ::testing::Test
        {
        protected:
            static void SetUpTestSuite()
            {
                // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝
                static int   argumentCount  = 1;
                static char  argumentZero[] = "TestPinWindow";
                static char *arguments[]    = {argumentZero, nullptr};
                application                 = std::make_unique<QApplication>(argumentCount, arguments);
            }

            static void TearDownTestSuite()
            {
                application.reset();
            }

            void SetUp() override
            {
                // 每条用例一份 ini：并行跑时两个进程写同一个文件会互相盖掉设置
                const auto caseName = ::testing::UnitTest::GetInstance()->current_test_info()->name();
                m_iniPath           = std::filesystem::temp_directory_path() / std::format("GyanisScribe-PinWindow-{}.ini", caseName);
                std::error_code ignored;
                std::filesystem::remove(m_iniPath, ignored);

                m_settings    = std::make_unique<Core::SettingsStore>(m_iniPath);
                m_integration = Platform::createPlatformIntegration();
            }

            void TearDown() override
            {
                // 动画开关是进程级状态：每条用例用完都还原，别让下一组用例继承这一条的设定
                GyanisScribe::Gui::setAnimationsEnabledForTesting(std::nullopt);
                m_window.reset();
                m_integration.reset();
                m_settings.reset();
                std::error_code ignored;
                std::filesystem::remove(m_iniPath, ignored);
            }

            /// 开一张贴图：不 show，事件由 sendEvent 直投，判据只看状态量
            [[nodiscard]] Gui::PinWindow &makeWindow()
            {
                return makeWindow(makeImage());
            }

            /// 用指定图片开一张完全按产品默认值构造的贴图（含默认窗口阴影）
            [[nodiscard]] Gui::PinWindow &makeWindowWithDefaultShadow(const QImage &image)
            {
                m_window = std::make_unique<Gui::PinWindow>(image, *m_settings, *m_integration);
                return *m_window;
            }

            /// 用指定图片开一张贴图：需要判「取到的是哪一半」这类位置判据时用它
            /// @note 产品默认带窗口阴影；这套用例大多判内容/拖动坐标，先关掉阴影保持紧贴内容的几何，
            ///       默认值本身由 NewPinsDefaultToShadow 单独钉住
            [[nodiscard]] Gui::PinWindow &makeWindow(const QImage &image)
            {
                auto &window = makeWindowWithDefaultShadow(image);
                window.setShadowEnabled(false);
                return window;
            }

            [[nodiscard]] Core::ISettingsStore &settings() const
            {
                return *m_settings;
            }

        private:
            std::filesystem::path                           m_iniPath;     ///< 本用例专用的设置文件
            std::unique_ptr<Core::SettingsStore>            m_settings;    ///< 贴图窗要的保存目录来源
            std::unique_ptr<Platform::IPlatformIntegration> m_integration; ///< 平台能力查询（本组用例只读能力表）
            std::unique_ptr<Gui::PinWindow>                 m_window;      ///< 被测窗口
        };

    } // namespace

    /**
     * @brief 钉住 `R` 与 `Shift+R` 各转一挡，且带 Ctrl 的同一个字母不算
     * @details 一挡取 90°：滚轮那 5° 是细调，键盘要的是「把这转正」；反向留给 Shift，
     *          再加一档键位就与「Ctrl+滚轮旋转」那一条抢字面。
     */
    TEST_F(PinWindowFixture, RotateKeysTurnOneQuarterTurnEachWay)
    {
        auto &window = makeWindow();
        ASSERT_TRUE(nearEqual(window.rotationDegrees(), 0.0, kDegreesTolerance));

        pressKey(window, Qt::Key_R);
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 90.0, kDegreesTolerance)) << window.rotationDegrees();

        pressKey(window, Qt::Key_R);
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 180.0, kDegreesTolerance)) << "连按两次该累计到半圈";

        pressKey(window, Qt::Key_R, Qt::ShiftModifier);
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 90.0, kDegreesTolerance)) << "Shift+R 没往回转";

        // 带 Ctrl 的 R 不归贴图窗管：状态不该动
        pressKey(window, Qt::Key_R, Qt::ControlModifier);
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 90.0, kDegreesTolerance)) << "Ctrl+R 把角度改走了";
    }

    /**
     * @brief 钉住旋转后窗口的外接框包得住图，且中心不动（界面审查 UI-40）
     * @details 图是 40×20：转 90° 后轴对齐外接框应是 20×40；45° 时两边都是
     *          (40+20)/√2≈42.4。外接框不跟着换，四个角就会被窗口裁掉；中心不守，
     *          转一下整张图会从原处游走。
     */
    TEST_F(PinWindowFixture, RotationEnvelopeGrowsToHoldTheImageAndKeepsTheCenter)
    {
        QImage wide{QSize{40, 20}, QImage::Format_ARGB32};
        wide.fill(QColor{60, 120, 200});
        wide.setDevicePixelRatio(1.0);
        auto &window = makeWindow(wide);
        ASSERT_EQ(window.size(), QSize(40, 20)) << "前提不对：起始窗口该是图片尺寸";

        const QPoint center = window.geometry().center();
        pressKey(window, Qt::Key_R);
        EXPECT_EQ(window.size(), QSize(20, 40)) << "转了 90° 外接框没跟着换边";
        EXPECT_LE((window.geometry().center() - center).manhattanLength(), 1) << "旋转把中心挪走了";

        window.setRotationDegrees(45.0);
        // 42.4 取整到轴对齐矩形会往外多包一两像素，容差 2 只放过这类取整
        EXPECT_NEAR(window.width(), 42, 2) << "45° 外接框宽应是 (40+20)/√2";
        EXPECT_NEAR(window.height(), 42, 2) << "45° 外接框高应是 (40+20)/√2";
        EXPECT_LE((window.geometry().center() - center).manhattanLength(), 1) << "细调旋转把中心挪走了";
    }

    /**
     * @brief 钉住角度折进 [0,360)：从 0 逆时针一挡要落到 270 而不是 -90
     * @details 角度这一格会被序列化进恢复布局，负值写进去下次读回来就是「形状对不上」。
     */
    TEST_F(PinWindowFixture, NegativeTurnFoldsIntoTheDocumentedRange)
    {
        auto &window = makeWindow();

        pressKey(window, Qt::Key_R, Qt::ShiftModifier);
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 270.0, kDegreesTolerance)) << window.rotationDegrees();
    }

    /**
     * @brief 钉住 `0` 回到 1:1 与 0°，而透明度不受影响
     * @details 透明度是用户刻意调出来的一档，跟着尺寸一起抹掉就是替他做了没要过的事。
     */
    TEST_F(PinWindowFixture, ZeroKeyRestoresScaleAndAngleButNotOpacity)
    {
        auto &window = makeWindow();
        window.setScale(2.0);
        window.setRotationDegrees(45.0);
        window.setOpacityLevel(0.5);

        pressKey(window, Qt::Key_0);
        EXPECT_TRUE(nearEqual(window.scale(), 1.0, kScaleTolerance)) << "按 0 没回到 1:1";
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 0.0, kDegreesTolerance)) << "按 0 没把角度转正";
        EXPECT_TRUE(nearEqual(window.opacityLevel(), 0.5, kOpacityTolerance)) << "复位把用户调过的透明度一起抹了";
    }

    /**
     * @brief 钉住左键双击关掉贴图并通知管理器
     * @details 双击是「看完了」的顺手动作；关掉一张不该把整个程序带走。
     */
    TEST_F(PinWindowFixture, DoubleClickClosesThePin)
    {
        auto &window = makeWindow();
        auto  closed = false;
        QObject::connect(&window, &Gui::PinWindow::closedByUser, [&closed] { closed = true; });
        EXPECT_FALSE(window.testAttribute(Qt::WA_QuitOnClose)) << "贴图关掉不该触发「最后窗口关闭即退出」";

        doubleClickLeft(window);
        EXPECT_TRUE(closed) << "双击没通知管理器摘掉这一张";
        EXPECT_FALSE(window.isVisible()) << "双击之后贴图还留在桌上";
    }

    /**
     * @brief 钉住右键双击不改任何状态
     * @details 右键是菜单的地盘：双击弹菜单之外还顺手把图放大，用户关不掉菜单就发现图变了。
     */
    TEST_F(PinWindowFixture, RightButtonDoubleClickChangesNothing)
    {
        auto &window = makeWindow();
        window.setScale(2.0);

        QMouseEvent event{QEvent::MouseButtonDblClick, QPointF{5.0, 5.0}, QPointF{5.0, 5.0}, Qt::RightButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &event);

        EXPECT_TRUE(nearEqual(window.scale(), 2.0, kScaleTolerance)) << "右键双击把缩放改掉了";
    }

    /**
     * @brief 钉住 Esc 仍然关闭本张贴图并通知管理器
     * @details 加了两个新键位之后，这条旧行为必须原样在：它同时是「管理器把自己那一份摘掉」的信号源。
     */
    TEST_F(PinWindowFixture, EscapeStillClosesAndNotifies)
    {
        auto &window = makeWindow();

        int closedSignals = 0;
        QObject::connect(&window, &Gui::PinWindow::closedByUser, &window, [&closedSignals] { ++closedSignals; });

        EXPECT_FALSE(window.testAttribute(Qt::WA_QuitOnClose)) << "关一张贴图被当成了「退出程序」的触发点";
        pressKey(window, Qt::Key_Escape);
        EXPECT_EQ(closedSignals, 1) << "Esc 没通知管理器，那一张贴图会一直留在册上";
        EXPECT_FALSE(window.isVisibleTo(&window)) << "Esc 之后窗口还在";
    }

    /**
     * @brief 钉住没绑定的字母不改任何状态
     * @details 拒绝面：键盘处理只认自己那三个键位，别的都要原样交回 Qt，
     *          否则输入法与系统快捷键会打到贴图窗身上。
     */
    TEST_F(PinWindowFixture, UnboundKeysLeaveThePinUntouched)
    {
        auto &window = makeWindow();
        window.setScale(2.0);
        window.setRotationDegrees(30.0);

        pressKey(window, Qt::Key_K);
        pressKey(window, Qt::Key_1);
        pressKey(window, Qt::Key_0, Qt::ShiftModifier);

        EXPECT_TRUE(nearEqual(window.scale(), 2.0, kScaleTolerance)) << "没绑的键改动了缩放";
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 30.0, kDegreesTolerance)) << "没绑的键改动了角度";
    }


    /**
     * @brief 钉住方向键把贴图逐像素挪走：裸按一格、按住 Shift 十格，带 Ctrl 的不认
     * @details 遮罩与标注窗早就是这个口径，贴图这一头以前只能拿鼠标拖，贴着别的窗对边线时
     *          差的那几格摸不出来。带 Ctrl 的方向键留给别的用途（行内文字框按词移光标那一类），
     *          这一档刻意不绑。
     */
    TEST_F(PinWindowFixture, ArrowKeysNudgeThePinByOneAndTenPixels)
    {
        auto &window = makeWindow();
        window.move(QPoint{300, 200});

        pressKey(window, Qt::Key_Left);
        const QPoint oneLeft{299, 200};
        EXPECT_EQ(window.pos(), oneLeft) << "裸按方向键该挪一个逻辑像素";
        pressKey(window, Qt::Key_Down);
        const QPoint oneDown{299, 201};
        EXPECT_EQ(window.pos(), oneDown) << "向下那一格同样是一像素";
        pressKey(window, Qt::Key_Right, Qt::ShiftModifier);
        const QPoint tenRight{309, 201};
        EXPECT_EQ(window.pos(), tenRight) << "按住 Shift 该走十格（与标注窗那档粗调同值）";
        pressKey(window, Qt::Key_Up, Qt::ControlModifier);
        EXPECT_EQ(window.pos(), tenRight) << "带 Ctrl 的方向键没绑，贴图不该动";
    }

    /**
     * @brief 钉住 `Ctrl+V` 只报「这一张要换内容」，而裸按 `V` 仍是上下翻转
     * @details 窗口不碰剪贴板：内容转换归界面层、「动图不换」那道拒绝归管理器，
     *          所以这里判的是上报次数——一次按键只该有一次，且不能顺手把翻转也带上。
     */
    TEST_F(PinWindowFixture, ControlVAsksToReplaceContentWhileBareVFlips)
    {
        auto      &window   = makeWindow();
        int        requests = 0;
        const auto hook     = QObject::connect(&window, &Gui::PinWindow::clipboardReplaceRequested, [&requests] { ++requests; });
        ASSERT_TRUE(hook) << "信号没接上，后面的计数就毫无意义";

        pressKey(window, Qt::Key_V, Qt::ControlModifier);
        EXPECT_EQ(requests, 1) << "Ctrl+V 该报一次「要换内容」";

        const auto mirroredBefore = window.mirroredVertically();
        pressKey(window, Qt::Key_V);
        EXPECT_EQ(requests, 1) << "裸按 V 不该被当成替换";
        EXPECT_NE(window.mirroredVertically(), mirroredBefore) << "裸按 V 走的还是上下翻转那一条";
    }

    /**
     * @brief 钉住右键「平滑缩放」默认勾着，点一下换档，且勾选态与读数同解
     */
    TEST_F(PinWindowFixture, SmoothScaleMenuItemIsCheckedByDefaultAndToggles)
    {
        auto &window = makeWindow();
        EXPECT_TRUE(window.smoothScaleEnabled()) << "平滑缩放默认该开着（与 Qt 的绘图缺省档一致）";

        auto    *menu   = window.buildContextMenu();
        QAction *action = nullptr;
        for (auto *candidate: menu->actions())
        {
            if (candidate->text() == QString::fromUtf8("平滑缩放"))
            {
                action = candidate;
                break;
            }
        }
        ASSERT_NE(action, nullptr) << "右键菜单里没有「平滑缩放」这一项";
        EXPECT_TRUE(action->isChecked()) << "菜单勾选态与该档的当前读数不同解";
        action->trigger();
        EXPECT_FALSE(window.smoothScaleEnabled()) << "点一下该把它关掉";
        delete menu;
    }

    /**
     * @brief 钉住关掉平滑缩放后，放大画出来的确实不是同一份像素
     * @details 判据用两次取图的对照而不是某个采样点：插值与最近邻在放大后的图上必然给出不同的铺法。
     *          若绘制那一步没读这一档，两张图会一模一样——那正是这条用例要打的缺陷形状。
     */
    TEST_F(PinWindowFixture, SmoothScaleOffPaintsDifferentPixelsThanOn)
    {
        QImage image{QSize{4, 4}, QImage::Format_ARGB32};
        image.setDevicePixelRatio(1.0);
        for (auto y = 0; y < 4; ++y)
        {
            for (auto x = 0; x < 4; ++x)
            {
                image.setPixelColor(x, y, QColor{x * 80, y * 80, 40});
            }
        }

        auto &window = makeWindow(image);
        window.setScale(3.0);
        const auto smoothed = window.grab().toImage();
        window.setSmoothScaleEnabled(false);
        const auto nearest = window.grab().toImage();

        ASSERT_EQ(smoothed.size(), nearest.size()) << "换档不该改这张贴图的大小";
        const bool identical = smoothed == nearest;
        EXPECT_FALSE(identical) << "关掉平滑缩放后画出来的与开着的一模一样：这一档没进到绘制里";
    }

    /**
     * @brief 钉住动画每一步都复用同一份缩放位图：只有源图、目标像素尺寸、平滑档或窗口倍比变了才重建
     * @details 贴边收展只挪窗口几何、不动内容尺寸，整段动画应当零重建；改缩放才让目标像素尺寸换档。
     *          缓存键与交给 scaled 的是同一个目标像素尺寸表达式。窗口倍比为 1 时逻辑尺寸与目标像素尺寸
     *          逐格相同，用例造不出「逻辑尺寸不变而像素尺寸变」的输入，这一档由那一处共用表达式保证。
     *          指针若绕过缓存直接画原图，这份计数停在 0，第一条断言就会红。
     */
    TEST_F(PinWindowFixture, ScaledPixmapIsReusedDuringAnimation)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        const auto available = screen->availableGeometry();

        // 几何弹簧要跑起来才判得到「动画期间零重建」：写死这一档，不吃外面残留的设置
        GyanisScribe::Gui::setAnimationsEnabledForTesting(true);

        auto &window = makeWindow();
        window.setScale(2.0);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QCoreApplication::processEvents();
        window.grab();
        ASSERT_EQ(window.scaledCacheBuildCountForTesting(), 1) << "首帧没有建出缩放位图：绘制没有走这条缓存";

        // 贴边收起后悬停展开：几何在弹簧里走，内容尺寸整段不变
        window.move(available.left() + 5, available.top() + 120);
        window.setEdgeDocked(true);
        ASSERT_EQ(window.edgeDock(), Core::ScreenEdge::Left) << "前提没造出来：这张没有贴到左边";
        window.grab();
        ASSERT_EQ(window.scaledCacheBuildCountForTesting(), 1) << "收起只挪位置，不该重建缩放位图";

        QEnterEvent enter{QPointF{1.0, 1.0}, QPointF{1.0, 1.0}, QPointF{1.0, 1.0}};
        QApplication::sendEvent(&window, &enter);
        ASSERT_TRUE(window.isGeometryAnimationRunning()) << "前提没造出来：悬停展开没有起几何弹簧";
        for (int step = 0; step < 5; ++step)
        {
            window.advanceGeometryAnimationForTesting(20);
            window.grab();
        }
        EXPECT_EQ(window.scaledCacheBuildCountForTesting(), 1) << "动画推进时重建了缩放位图：每一帧都在把整张图重新采样一遍";
        EXPECT_TRUE(window.isGeometryAnimationRunning()) << "动画在五步内就走完了，这一条判不到「动画期间」";

        window.advanceGeometryAnimationForTesting(1000);
        window.setScale(3.0);
        window.grab();
        EXPECT_EQ(window.scaledCacheBuildCountForTesting(), 2) << "改缩放后内容尺寸换了档，缩放位图必须重建";
    }

    /**
     * @brief 钉住 `Ctrl+A` 只报「把桌上看得见的贴图一起选上」的意图，裸按 A 不抢
     * @details 谁在屏上是管理器的账（收着的、别组的都不算），窗口这一层只报意图，
     *          判据因此落在「报了几次」而不是「选中了几张」。
     */
    TEST_F(PinWindowFixture, ControlAAsksToSelectAllVisiblePins)
    {
        auto      &window   = makeWindow();
        int        requests = 0;
        const auto hook     = QObject::connect(&window, &Gui::PinWindow::selectAllRequested, [&requests] { ++requests; });
        ASSERT_TRUE(hook) << "信号没接上，后面的计数毫无意义";

        pressKey(window, Qt::Key_A, Qt::ControlModifier);
        EXPECT_EQ(requests, 1) << "Ctrl+A 该报一次全选";
        pressKey(window, Qt::Key_A);
        EXPECT_EQ(requests, 1) << "裸按 A 不该被当成全选";
    }

    /**
     * @brief 钉住按住 `Shift` 拖动贴图会吸到参照矩形的边线上，不按住时不吸
     * @details 走真的按下-拖动那一路，钉的是「吸附确实接在拖动上」而不只是那个纯函数；
     *          参照在起笔时取一次快照，所以这里给的候选窗口移动过程中不会变。
     */
    TEST_F(PinWindowFixture, ShiftDragSnapsThePinOntoACandidateEdge)
    {
        auto        &window = makeWindow();
        const QPoint freeTarget{140, 120};
        const QRect  dragged{freeTarget, window.size()};
        // 候选放在「拖动后那条右边线再往外三格」上，且远在屏外那一头：只有 x 轴够得着，y 轴一律不动
        const QRect candidate{dragged.right() + 3, 900, 1, 1};
        window.setSnapCandidateProvider([candidate] { return std::vector<QRect>{candidate}; });

        const auto dragTo = [&window, &freeTarget](const Qt::KeyboardModifiers modifiers)
        {
            window.move(QPoint{100, 100});
            QMouseEvent press{QEvent::MouseButtonPress, QPointF{20.0, 20.0}, QPoint{120, 120}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
            QApplication::sendEvent(&window, &press);
            QMouseEvent drag{QEvent::MouseMove, QPointF{60.0, 40.0}, QPoint{160, 140}, Qt::LeftButton, Qt::LeftButton, modifiers};
            QApplication::sendEvent(&window, &drag);
        };

        dragTo(Qt::NoModifier);
        EXPECT_EQ(window.pos(), freeTarget) << "不按住 Shift 的拖动不该被参照抢走";

        dragTo(Qt::ShiftModifier);
        const QPoint snapped = freeTarget + QPoint{3, 0};
        EXPECT_EQ(window.pos(), snapped) << "按住 Shift 拖动该把右边线吸到参照上（差三格那一档）";
    }

    /**
     * @brief 钉住缩略图模式：缩成小方块、缩放与旋转原样留着、退出回原样
     * @details 缩略图只是「先让开地方」：它不进恢复布局，也不改用户调好的缩放与旋转。
     */
    TEST_F(PinWindowFixture, ThumbnailModeShrinksTheWindowAndRestoresIt)
    {
        auto &window = makeWindow();
        window.setScale(3.0);
        window.setRotationDegrees(30.0);
        const auto originalSize = window.size();
        ASSERT_GT(originalSize.width(), 100) << "前提不对：原尺寸得明显大于小方块，不然判不出「缩了」";

        window.setThumbnailMode(true);
        EXPECT_TRUE(window.isThumbnailMode());
        EXPECT_NEAR(window.width(), 48, 1) << "缩略图该是那枚固定的小方块";
        EXPECT_NEAR(window.height(), 48, 1);
        EXPECT_TRUE(nearEqual(window.scale(), 3.0, kScaleTolerance)) << "缩略图不该动缩放";
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 30.0, kDegreesTolerance)) << "缩略图不该动旋转";

        window.setThumbnailMode(false);
        EXPECT_FALSE(window.isThumbnailMode());
        EXPECT_EQ(window.size(), originalSize) << "退出缩略图要回到原来的大小";
    }

    /**
     * @brief 钉住裸按 T 切换缩略图，带修饰键的不认
     */
    TEST_F(PinWindowFixture, ThumbnailKeyTogglesAndIgnoresModifiers)
    {
        auto &window = makeWindow();

        pressKey(window, Qt::Key_T);
        EXPECT_TRUE(window.isThumbnailMode()) << "裸按 T 该缩到小图";
        pressKey(window, Qt::Key_T);
        EXPECT_FALSE(window.isThumbnailMode()) << "再按一次该还原";

        pressKey(window, Qt::Key_T, Qt::ControlModifier);
        EXPECT_FALSE(window.isThumbnailMode()) << "带修饰键的 T 不归贴图窗管";
    }

    /**
     * @brief 钉住布局记录里带着分组号，越界的组号夹回第一组
     * @details 分组号不进记录的话，重启后所有贴图挤回第一组，用户摆好的「哪几张算一摊」就没了。
     */
    TEST_F(PinWindowFixture, StateCarriesItsGroup)
    {
        auto &window = makeWindow();
        window.setGroup(3);
        EXPECT_EQ(window.state().group, 3) << "分组号没进布局记录";

        window.setGroup(0);
        EXPECT_EQ(window.state().group, 1) << "0 或负数组号要被夹到第一组，否则布局里会出现一个不存在的组";
    }

    /**
     * @brief 钉住右键菜单的「移动到分组」：列全推来的分组、当前组带勾不可点、末项按最大组号新建
     * @details 菜单项的动作都握在 lambda 里，不把菜单借出来核对，这层接线就只能靠人读代码：
     *          新建那一项算错组号（比如按「现有组数 +1」数）会把两张贴图并进同一组，
     *          用户以为新建了，却始终有一张看不见。
     */
    TEST_F(PinWindowFixture, GroupSubmenuListsChoicesAndRequestsTheChosenGroup)
    {
        auto &window = makeWindow();
        window.setGroup(2);
        window.setGroupChoices({1, 2, 4});

        std::vector<int> requested;
        QObject::connect(&window, &Gui::PinWindow::moveToGroupRequested, &window, [&requested](const int group) { requested.push_back(group); });

        const std::unique_ptr<QMenu> menu{window.buildContextMenu()};
        QMenu                       *groupMenu = nullptr;
        for (QAction *action: menu->actions())
        {
            if (action->menu() != nullptr && action->text() == QString::fromUtf8("移动到分组"))
            {
                groupMenu = action->menu();
            }
        }
        ASSERT_NE(groupMenu, nullptr) << "右键菜单里没有「移动到分组」这一项";

        const auto entries = groupMenu->actions();
        // 三项现有分组 + 分隔线 + 新建分组 + 分隔线 + 重命名与删组（改名与删组是后加的整组入口）
        ASSERT_EQ(entries.size(), 8) << "分组子菜单的条目数与推过来的分组清单不同解";
        EXPECT_EQ(entries[0]->text(), QString::fromUtf8("分组 1"));
        EXPECT_EQ(entries[1]->text(), QString::fromUtf8("分组 2"));
        EXPECT_EQ(entries[2]->text(), QString::fromUtf8("分组 4"));
        EXPECT_TRUE(entries[1]->isChecked()) << "当前所在的那一组没有带勾";
        EXPECT_FALSE(entries[1]->isEnabled()) << "当前这一组还点得动：按下去什么都不会发生";
        EXPECT_FALSE(entries[0]->isChecked()) << "别的分组也带上了勾，看不出自己在哪一组";

        entries[0]->trigger();
        ASSERT_EQ(requested.size(), 1);
        EXPECT_EQ(requested.front(), 1) << "点「分组 1」要的是 1 号组";

        // 「新建分组」不再长在末尾（后面还有改名与删组两项），按文案定位
        QAction *create = nullptr;
        for (auto *action: entries)
        {
            if (action->text() == QString::fromUtf8("新建分组"))
            {
                create = action;
            }
        }
        ASSERT_NE(create, nullptr) << "分组子菜单里少了「新建分组」";
        create->trigger();
        ASSERT_EQ(requested.size(), 2);
        EXPECT_EQ(requested.back(), 5) << "新建分组该按现有最大组号 +1，而不是按现有组数重数";
    }

    /**
     * @brief 钉住分组标签带出名字，而删组那一项在第一组上灰着
     * @details 名字是管理器推下来的账，窗口只照它写标签：没起过名字的组必须还是「分组 N」，
     *          不然老桌面的菜单会凭空多出「分组 2：」这种尾巴。第一组是并回来的落点，删它要说得出为什么点不动。
     */
    TEST_F(PinWindowFixture, GroupSubmenuShowsNamesAndRefusesToDeleteTheFirstGroup)
    {
        auto &window = makeWindow();
        window.setGroup(2);
        window.setGroupChoices({1, 2});
        window.setGroupNames(QMap<int, QString>{{2, QStringLiteral("参照对比")}});

        const std::unique_ptr<QMenu> menu{window.buildContextMenu()};
        QMenu                       *groupMenu = nullptr;
        for (QAction *action: menu->actions())
        {
            if (action->menu() != nullptr && action->text() == QString::fromUtf8("移动到分组"))
            {
                groupMenu = action->menu();
            }
        }
        ASSERT_NE(groupMenu, nullptr);

        const auto entries = groupMenu->actions();
        EXPECT_EQ(entries[0]->text(), QString::fromUtf8("分组 1")) << "没起过名字的组被加上了一个空名字尾巴";
        EXPECT_EQ(entries[1]->text(), QString::fromUtf8("分组 2：参照对比")) << "起了名字的组没带出名字";

        QAction *rename = nullptr;
        QAction *remove = nullptr;
        for (auto *action: entries)
        {
            if (action->text() == QString::fromUtf8("重命名分组…"))
            {
                rename = action;
            }
            if (action->text() == QString::fromUtf8("删除分组"))
            {
                remove = action;
            }
        }
        ASSERT_NE(rename, nullptr) << "分组子菜单里少了「重命名分组…」";
        ASSERT_NE(remove, nullptr) << "分组子菜单里少了「删除分组」";
        EXPECT_TRUE(remove->isEnabled()) << "站在第二组上，删组这一项该是点得动的";

        // 换到第一组：那一项要灰着并说明为什么
        window.setGroup(1);
        const std::unique_ptr<QMenu> firstGroupMenu{window.buildContextMenu()};
        QMenu                       *innerMenu = nullptr;
        for (QAction *action: firstGroupMenu->actions())
        {
            if (action->menu() != nullptr && action->text() == QString::fromUtf8("移动到分组"))
            {
                innerMenu = action->menu();
            }
        }
        ASSERT_NE(innerMenu, nullptr);
        QAction *firstDelete = nullptr;
        for (auto *action: innerMenu->actions())
        {
            if (action->text() == QString::fromUtf8("删除分组"))
            {
                firstDelete = action;
            }
        }
        ASSERT_NE(firstDelete, nullptr);
        EXPECT_FALSE(firstDelete->isEnabled()) << "第一组是并回来的落点，这一项必须点不动";
        EXPECT_FALSE(firstDelete->toolTip().isEmpty()) << "灰着而不说原因，用户只会反复点它";
    }

    /**
     * @brief 钉住贴图取色的读数按「十六进制用大写」那一格走，而 RGB 那一形不受它影响
     * @details 这一条把配置与文本两头接上：字母档只该动 HEX。读数与复制出去走的是同一条排版，
     *          所以它红了就是「设置里关掉了、粘出去还是大写」那种拆家。
     *          写法仍现读 Pick/Format：关掉字母档不该顺手把写法也换成 HEX。
     */
    TEST_F(PinWindowFixture, ColorReadoutFollowsTheHexCasingSetting)
    {
        QImage red{kImageEdge, kImageEdge, QImage::Format_ARGB32};
        red.fill(QColor{255, 0, 0});
        auto &window = makeWindow(red);

        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kPickFormat, QVariant(QStringLiteral("Hex"))).has_value()) << "写入失败";
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kPickHexUppercase, false).has_value()) << "写入失败";
        window.setColorPickMode(true);

        QMouseEvent hover{QEvent::MouseMove, QPointF{1.0, 1.0}, QPointF{1.0, 1.0}, Qt::NoButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &hover);
        const auto readout = window.hoveredColorText();
        ASSERT_TRUE(readout.has_value()) << "取色模式下没有读数";
        EXPECT_EQ(*readout, QStringLiteral("#ff0000")) << "字母档关掉了还出大写";

        // 换成 RGB 写法：字母档不参与那一形，串里也不该多出大小写折算
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kPickFormat, QVariant(QStringLiteral("Rgb"))).has_value()) << "写入失败";
        QApplication::sendEvent(&window, &hover);
        EXPECT_EQ(window.hoveredColorText().value_or(QString{}), QStringLiteral("rgb(255, 0, 0)")) << "字母档动了不该动的写法";
    }

    /**
     * @brief 钉住取色模式：菜单进模式、悬停出读数、点一下交出一个像素的颜色、Esc 先退出模式
     * @details 取色判据要能分辨「取到的是哪一格」：用左右两半不同色的图，并在 2 倍缩放下点两处，
     *          换算错一格（比如把窗口坐标当成像素坐标）就会取到隔壁那一半的颜色。
     */
    TEST_F(PinWindowFixture, ColorPickReportsThePixelUnderTheCursor)
    {
        // 左右两半不同色的图：取到哪一半立刻判得出来
        QImage twoTone{kImageEdge * 2, kImageEdge, QImage::Format_ARGB32};
        twoTone.fill(QColor{255, 0, 0});
        for (int y = 0; y < twoTone.height(); ++y)
        {
            for (int x = kImageEdge; x < twoTone.width(); ++x)
            {
                twoTone.setPixelColor(x, y, QColor{0, 0, 255});
            }
        }

        auto &window = makeWindow(twoTone);
        window.setScale(2.0);

        std::vector<QColor> picked;
        QObject::connect(&window, &Gui::PinWindow::colorPicked, &window, [&picked](const QColor &color) { picked.push_back(color); });

        // 菜单与它的动作同生共死：菜单一析构，动作就跟着没了（动作归菜单持有），
        // 所以这里把菜单留在手上，只借用里面那一条
        const auto pickActionIn = [](QMenu &menu) -> QAction *
        {
            for (QAction *action: menu.actions())
            {
                if (action->text() == QString::fromUtf8("取色"))
                {
                    return action;
                }
            }
            return nullptr;
        };

        // 悬停：读数跟着光标走，文本按设置里那一档写法
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kPickFormat, QVariant(QStringLiteral("Rgb"))).has_value());
        auto  menu       = std::unique_ptr<QMenu>{window.buildContextMenu()};
        auto *pickAction = pickActionIn(*menu);
        ASSERT_NE(pickAction, nullptr) << "右键菜单里没有「取色」这一项";
        pickAction->trigger();
        ASSERT_TRUE(window.isColorPickMode()) << "点了菜单项没进取色模式";

        // 图片 80×40、2 倍缩放 → 画布矩形正好铺满窗口；像素 (10,20) 的中心落在窗口 (21,41)
        QMouseEvent hover{QEvent::MouseMove, QPointF{21.0, 41.0}, QPointF{21.0, 41.0}, Qt::NoButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &hover);
        const auto readout = window.hoveredColorText();
        ASSERT_TRUE(readout.has_value()) << "光标在图上却没有读数";
        EXPECT_EQ(*readout, QStringLiteral("rgb(255, 0, 0)")) << "读数取到的不是光标下那一格（或没按设置里的写法排）";

        // 点一下：把这一格交出去，并自己退出模式（与屏幕取色「点一下拿一个色」同一口径）
        QMouseEvent press{QEvent::MouseButtonPress, QPointF{21.0, 41.0}, QPointF{21.0, 41.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        ASSERT_EQ(picked.size(), 1);
        EXPECT_EQ(picked.front(), QColor(255, 0, 0)) << "点左半取到的不是红";
        EXPECT_FALSE(window.isColorPickMode()) << "取完一个色该退出模式";

        // 再进一次，点右半：缩放换算错了这里会取到红
        menu       = std::unique_ptr<QMenu>{window.buildContextMenu()};
        pickAction = pickActionIn(*menu);
        ASSERT_NE(pickAction, nullptr);
        pickAction->trigger();
        ASSERT_TRUE(window.isColorPickMode());
        QMouseEvent secondPress{QEvent::MouseButtonPress, QPointF{141.0, 41.0}, QPointF{141.0, 41.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &secondPress);
        ASSERT_EQ(picked.size(), 2);
        EXPECT_EQ(picked.back(), QColor(0, 0, 255)) << "点右半取到的不是蓝：窗口坐标没按缩放折回像素格";

        // Esc 先退出取色，而不是把贴图关掉
        menu       = std::unique_ptr<QMenu>{window.buildContextMenu()};
        pickAction = pickActionIn(*menu);
        ASSERT_NE(pickAction, nullptr);
        pickAction->trigger();
        ASSERT_TRUE(window.isColorPickMode());
        int closedSignals = 0;
        QObject::connect(&window, &Gui::PinWindow::closedByUser, &window, [&closedSignals] { ++closedSignals; });
        pressKey(window, Qt::Key_Escape);
        EXPECT_FALSE(window.isColorPickMode()) << "取色模式里 Esc 没退出取色";
        EXPECT_EQ(closedSignals, 0) << "取色模式里按 Esc 把贴图关掉了：这一下多半只是想不取了";
    }

    /**
     * @brief 钉住取色之后紧跟着的那次双击不关贴图，而之后真双击照旧关
     * @details 双击在 Qt 里是「按下、松开、双击、松开」四段；第一下按下已经取走颜色并退出取色，
     *          第三段落到关闭分支就把这张图顺手关掉了。判据既看这一串只取一个色、窗口没关，
     *          也看抑制只生效一次——下一次双击要照常关闭。
     */
    TEST_F(PinWindowFixture, ColorPickDoubleClickDoesNotCloseThePin)
    {
        auto &window = makeWindow();
        window.show();
        QCoreApplication::processEvents();
        ASSERT_TRUE(window.isVisible()) << "前提不对：这张该在桌上";

        auto   picked = 0;
        auto   closed = 0;
        QColor pickedColor;
        QObject::connect(&window, &Gui::PinWindow::colorPicked, &window,
                         [&picked, &pickedColor](const QColor &color)
                         {
                             ++picked;
                             pickedColor = color;
                         });
        QObject::connect(&window, &Gui::PinWindow::closedByUser, &window, [&closed] { ++closed; });

        window.setColorPickMode(true);
        const QPointF at{5.0, 5.0};
        QMouseEvent   press{QEvent::MouseButtonPress, at, at, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        QMouseEvent firstRelease{QEvent::MouseButtonRelease, at, at, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &firstRelease);
        QMouseEvent doubleClick{QEvent::MouseButtonDblClick, at, at, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &doubleClick);
        QMouseEvent secondRelease{QEvent::MouseButtonRelease, at, at, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &secondRelease);

        ASSERT_EQ(picked, 1) << "双击序列只该取走一个像素";
        EXPECT_EQ(pickedColor, QColor(200, 60, 60)) << "取到的是这张图之外的颜色";
        EXPECT_FALSE(window.isColorPickMode()) << "取完一个色该退出取色";
        EXPECT_EQ(closed, 0) << "取色后的双击把贴图关掉了：取色这一下不该带出一次关闭";
        EXPECT_TRUE(window.isVisible()) << "取色后的双击把贴图从桌上收走了";

        doubleClickLeft(window);
        EXPECT_EQ(closed, 1) << "取色之后的抑制只该生效一次，下一次双击要照常关闭";
    }

    /**
     * @brief 钉住取色的双击抑制只活到下一次普通按下
     * @details 取完色若只按一下、并不组成双击，抑制标志不能一直挂着——否则隔一段时间之后的真双击
     *          会被它吃掉，贴图双击关不掉。这里先取一次色（只有按下与松开），再投一整串双击。
     */
    TEST_F(PinWindowFixture, ColorPickSuppressionEndsAtTheNextPress)
    {
        auto &window = makeWindow();
        auto  picked = 0;
        auto  closed = 0;
        QObject::connect(&window, &Gui::PinWindow::colorPicked, &window, [&picked] { ++picked; });
        QObject::connect(&window, &Gui::PinWindow::closedByUser, &window, [&closed] { ++closed; });

        window.setColorPickMode(true);
        const QPointF at{5.0, 5.0};
        QMouseEvent   press{QEvent::MouseButtonPress, at, at, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        QMouseEvent firstRelease{QEvent::MouseButtonRelease, at, at, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &firstRelease);
        ASSERT_EQ(picked, 1) << "前提不对：这一下该取走一个像素";
        ASSERT_FALSE(window.isColorPickMode()) << "前提不对：取完一个色该退出模式";

        // 单独的一次普通按下（不属于任何双击）：抑制到此为止
        QMouseEvent laterPress{QEvent::MouseButtonPress, QPointF{20.0, 20.0}, QPointF{20.0, 20.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &laterPress);
        QMouseEvent laterRelease{QEvent::MouseButtonRelease, QPointF{20.0, 20.0}, QPointF{20.0, 20.0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &laterRelease);

        doubleClickLeft(window);
        EXPECT_EQ(closed, 1) << "隔了一次普通按下之后，取色的抑制还把真双击吃掉了";
    }

    /**
     * @brief 钉住穿透那一项的提示按真行为写：双击关闭这一张，`0` 才是回到原始比例
     * @details 提示若还写着「双击恢复原始比例」，用户双击之后贴图没了，只会以为丢了一张图。
     *          判据取整条文案并显式排除旧口诀：只查两个子串时，「双击关闭」与残留的
     *          「双击恢复原始比例」可以同时出现在一句自相矛盾的话里。
     */
    TEST_F(PinWindowFixture, MouseThroughTooltipSaysDoubleClickCloses)
    {
        auto                        &window = makeWindow();
        const std::unique_ptr<QMenu> menu{window.buildContextMenu()};

        QAction *through = nullptr;
        for (auto *action: menu->actions())
        {
            if (action->text() == QString::fromUtf8("鼠标穿透"))
            {
                through = action;
            }
        }
        ASSERT_NE(through, nullptr) << "右键菜单里没有「鼠标穿透」这一项";

        const auto hint     = through->toolTip();
        const auto expected = QString::fromUtf8("滚轮缩放，Ctrl+滚轮旋转，Shift+滚轮调整透明度，R 每次旋转一档直至回正（Shift+R 反向），双击关闭该贴图；`0` 恢复原始比例，Esc 关闭。");
        EXPECT_EQ(hint, expected) << "提示与真行为对不上，实际：" << hint.toStdString();
        EXPECT_FALSE(hint.contains(QStringLiteral("双击恢复原始比例"))) << "提示还写着旧口诀：双击会关闭该贴图，不是回到原始比例";
        EXPECT_FALSE(hint.contains(QStringLiteral("0 或双击"))) << "提示仍把 `0` 与双击并列成同一档";
    }

    /**
     * @brief 钉住取色模式下点在图像之外的双击不关贴图
     * @details 取色只在点中图像内容时退出模式；点进阴影带子里那一下什么都没取，模式还开着，
     *          紧跟着的双击若照常关闭，用户只是点偏了一次就丢了一张图。
     */
    TEST_F(PinWindowFixture, ColorPickDoubleClickOutsideTheImageKeepsThePin)
    {
        auto &window = makeWindow();
        window.setShadowEnabled(true);
        ASSERT_GT(window.width(), kImageEdge) << "前提不对：开着阴影时窗口该比图大一圈，边上才有图外的落点";

        auto closed = 0;
        auto picked = 0;
        QObject::connect(&window, &Gui::PinWindow::closedByUser, &window, [&closed] { ++closed; });
        QObject::connect(&window, &Gui::PinWindow::colorPicked, &window, [&picked] { ++picked; });

        window.setColorPickMode(true);
        const QPointF outside{1.0, 1.0};
        QMouseEvent   press{QEvent::MouseButtonPress, outside, outside, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        EXPECT_EQ(picked, 0) << "点在图像之外也取到了一个像素";
        EXPECT_TRUE(window.isColorPickMode()) << "没点中图像就退出了取色模式";

        doubleClickLeft(window);
        EXPECT_EQ(closed, 0) << "取色模式下点在图外的双击把贴图关掉了";
        EXPECT_TRUE(window.isColorPickMode()) << "双击把取色模式一起关掉了：用户只是点偏了一次";
    }

    /**
     * @brief 钉住右键菜单的「保存」真按设置里的目录与命名模板写下一个文件
     * @details 这一条同时是「在文件夹中查看」那一半的守护：两条菜单项共用同一处起名与写盘，
     *          保存坏了它们一起坏。文件落在用例自己的临时目录里，不碰用户真实的图片目录。
     */
    TEST_F(PinWindowFixture, SaveMenuItemWritesIntoTheConfiguredDirectory)
    {
        const auto      target = std::filesystem::temp_directory_path() / std::format("GyanisScribe-PinSave-{}", ::testing::UnitTest::GetInstance()->current_test_info()->name());
        std::error_code ignored;
        std::filesystem::remove_all(target, ignored);
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kPathScreenshot, QVariant(Base::Paths::toDisplayText(target))).has_value());
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kSaveImageFormat, QVariant(QStringLiteral("Png"))).has_value());
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kSaveNameTemplate, QVariant(QStringLiteral("pin_%date%"))).has_value());

        auto                        &window = makeWindow();
        const std::unique_ptr<QMenu> menu{window.buildContextMenu()};
        QAction                     *saveAction = nullptr;
        for (QAction *action: menu->actions())
        {
            if (action->text() == QString::fromUtf8("保存"))
            {
                saveAction = action;
            }
        }
        ASSERT_NE(saveAction, nullptr) << "右键菜单里没有「保存」这一项";
        saveAction->trigger();

        // 文件名按模板起（pin_ 打头、.png 收尾），目录就是设置里那一格
        int files = 0;
        for (const auto &entry: std::filesystem::directory_iterator(target, ignored))
        {
            const auto name = entry.path().filename().string();
            EXPECT_EQ(name.rfind("pin_", 0), 0u) << "文件名没按模板起：" << name;
            EXPECT_EQ(entry.path().extension().string(), ".png") << "后缀没跟着设置里那一档格式：" << name;
            ++files;
        }
        EXPECT_EQ(files, 1) << "保存过后目录里的文件数不对：" << files;

        std::filesystem::remove_all(target, ignored);
    }

    /**
     * @brief 钉住拖着放到屏边会贴上去：松手先露着，指针离开收成一条，悬停再露出来
     * @details 三条判据各打一处：贴边那一步（释放时吸边）、收起来那一步（离开时只剩一条）、
     *          露出来那一步（进入时回到贴齐的位置）。没有这三步，「贴边」只是在边上停着的一张图。
     */
    TEST_F(PinWindowFixture, DroppingAtTheScreenEdgeDocksAndHoverReveals)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        GyanisScribe::Gui::setAnimationsEnabledForTesting(true);
        const auto available = screen->availableGeometry();

        auto &window = makeWindow();
        window.move(available.left() + 5, available.top() + 200);
        ASSERT_EQ(window.edgeDock(), Core::ScreenEdge::None);

        // 拖一下再松手（只点一下不触发吸边，这一条顺带钉住）。
        // 落点取窗口正中：八个手柄的占位框贴着四边，按在边上会成为「拖手柄改大小」而不是「拖窗口」
        const QPointF grip = QRectF(QPointF(0, 0), QSizeF(window.size())).center();
        QMouseEvent   press{QEvent::MouseButtonPress, grip, grip, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        QMouseEvent drag{QEvent::MouseMove, grip + QPointF{7.0, 7.0}, grip + QPointF{7.0, 7.0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drag);
        QMouseEvent release{QEvent::MouseButtonRelease, grip + QPointF{7.0, 7.0}, grip + QPointF{7.0, 7.0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &release);
        EXPECT_TRUE(window.isGeometryAnimationRunning()) << "松手吸附没有起几何弹簧，贴边是瞬移过去的";
        // 吸附与收展都走几何弹簧：事件之间没有真实时间，按总时长一次性推完再读落点
        window.advanceGeometryAnimationForTesting(1000);

        EXPECT_EQ(window.edgeDock(), Core::ScreenEdge::Left) << "拖到左边附近松手没贴上去";
        EXPECT_EQ(window.x(), available.left()) << "贴上之后没有贴齐那条边";
        const auto revealedWidth = window.width();

        // 指针离开：收成一条
        QEvent leave{QEvent::Leave};
        QApplication::sendEvent(&window, &leave);
        window.advanceGeometryAnimationForTesting(1000);
        EXPECT_EQ(window.geometry().right(), Core::kEdgeStripWidth - 1) << "指针走了没收起来，或者收得太多（整张藏进了屏外）";
        EXPECT_EQ(window.width(), revealedWidth) << "收起只挪位置，不改尺寸";

        // 悬停：露回来
        QEnterEvent enter{QPointF{1.0, 1.0}, QPointF{1.0, 1.0}, QPointF{1.0, 1.0}};
        QApplication::sendEvent(&window, &enter);
        window.advanceGeometryAnimationForTesting(1000);
        EXPECT_EQ(window.x(), available.left()) << "悬停没有露回来：收起的贴图就再也点不到了";
    }

    /**
     * @brief 钉住菜单那一项：点一下就地贴边收起，再点一下摆回屏上；拖离屏边也会自动脱开
     */
    TEST_F(PinWindowFixture, EdgeDockMenuTogglesAndDraggingAwayClearsIt)
    {
        if (QGuiApplication::primaryScreen() == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        const auto available = QGuiApplication::primaryScreen()->availableGeometry();

        auto &window = makeWindow();
        window.move(available.left() + 5, available.top() + 150);

        const auto dockActionOf = [](QWidget &target)
        {
            // 菜单与它的动作同生共死：借用之后要让菜单活到用完（动作归菜单持有）
            return std::unique_ptr<QMenu>{static_cast<Gui::PinWindow &>(target).buildContextMenu()};
        };
        const auto triggerDock = [](QMenu &menu)
        {
            for (QAction *action: menu.actions())
            {
                if (action->text() == QString::fromUtf8("贴边隐藏"))
                {
                    action->trigger();
                    return true;
                }
            }
            return false;
        };

        auto menu = dockActionOf(window);
        ASSERT_TRUE(triggerDock(*menu)) << "右键菜单里没有「贴边隐藏」这一项";
        EXPECT_EQ(window.edgeDock(), Core::ScreenEdge::Left) << "菜单点了之后没贴边";
        EXPECT_EQ(window.geometry().right(), Core::kEdgeStripWidth - 1) << "菜单点的这一档该当场收起来";

        menu = dockActionOf(window);
        ASSERT_TRUE(triggerDock(*menu));
        EXPECT_EQ(window.edgeDock(), Core::ScreenEdge::None) << "再点一次该取消贴边";
        EXPECT_EQ(window.x(), available.left()) << "取消贴边后没整张摆回屏上";

        // 贴上去再拖走：拖离屏边要自动脱开。收起状态下能按到的只有露在屏上的那一条，
        // 所以先悬停把它展开，再按窗口正中（避开手柄）
        menu = dockActionOf(window);
        ASSERT_TRUE(triggerDock(*menu));
        ASSERT_EQ(window.edgeDock(), Core::ScreenEdge::Left);
        QEnterEvent hover{QPointF{1.0, 1.0}, QPointF{1.0, 1.0}, QPointF{1.0, 1.0}};
        QApplication::sendEvent(&window, &hover);
        // 悬停展开走几何弹簧：把时间轴一次推完再读落点
        window.advanceGeometryAnimationForTesting(1000);
        ASSERT_EQ(window.x(), available.left()) << "悬停没展开，拖走的判据就落不到实处";

        const QPointF grip = QRectF(QPointF(0, 0), QSizeF(window.size())).center();
        QMouseEvent   enterPress{QEvent::MouseButtonPress, grip, grip, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &enterPress);
        QMouseEvent dragAway{QEvent::MouseMove, grip + QPointF{420.0, 330.0}, grip + QPointF{420.0, 330.0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &dragAway);
        QMouseEvent dragRelease{QEvent::MouseButtonRelease, grip + QPointF{420.0, 330.0}, grip + QPointF{420.0, 330.0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &dragRelease);
        EXPECT_EQ(window.edgeDock(), Core::ScreenEdge::None) << "拖到屏中间松手还贴着边";
        EXPECT_GT(window.x(), available.left()) << "松手之后没停在拖到的位置";
    }

    /**
     * @brief 钉住按布局恢复一个「没贴边」的档会把贴边字段清干净
     * @details 恢复入口也可能带着 None 被调用（布局里没贴边那一档）：只清边不清收起档的话，
     *          悬停仍会把一张没贴边的贴图往旧屏边挪。清档不该顺手搬窗口。
     */
    TEST_F(PinWindowFixture, RestoreDockStateNoneClearsTheDock)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        GyanisScribe::Gui::setAnimationsEnabledForTesting(true);
        const auto available = screen->availableGeometry();

        auto &window = makeWindow();
        window.move(available.left() + 5, available.top() + 150);
        window.setEdgeDocked(true);
        ASSERT_EQ(window.edgeDock(), Core::ScreenEdge::Left) << "前提没造出来：这一张没有贴到左边";
        ASSERT_TRUE(window.state().dockCollapsed) << "前提没造出来：菜单贴边该当场收起";
        const auto dockedGeometry = window.geometry();

        window.restoreDockState(Core::ScreenEdge::None, false);
        EXPECT_EQ(window.edgeDock(), Core::ScreenEdge::None) << "恢复 None 之后还挂着贴边档";
        EXPECT_FALSE(window.state().dockCollapsed) << "恢复 None 之后收起档还留着";
        EXPECT_EQ(window.geometry(), dockedGeometry) << "清贴边档不该顺手把窗口搬走";

        QEnterEvent enter{QPointF{1.0, 1.0}, QPointF{1.0, 1.0}, QPointF{1.0, 1.0}};
        QApplication::sendEvent(&window, &enter);
        EXPECT_FALSE(window.isGeometryAnimationRunning()) << "贴边档已清，悬停仍起了收展弹簧";
        EXPECT_EQ(window.geometry(), dockedGeometry) << "贴边档已清，悬停仍把窗口挪回旧屏边";
    }

    /**
     * @brief 钉住动图真的在播：贴上去之后手里那张图跟着帧换，不是停在首帧
     * @details 判据走剪贴板：它读的就是窗口手里那张图（绘制、复制与保存共用同一份），
     *          换帧没接上时第二次复制拿到的还是第一帧的颜色。素材是一段手写的两帧 GIF。
     */
    TEST_F(PinWindowFixture, AnimatedSourceKeepsPlayingFrames)
    {
        const auto gifPath = PinTestAssets::writeTwoFrameGif(std::filesystem::temp_directory_path() / "GyanisScribe-PinAnim-two-frames.gif");
        ASSERT_FALSE(gifPath.isEmpty()) << "素材没落到临时文件上";

        auto &window = makeWindow();
        EXPECT_FALSE(window.isAnimated()) << "刚开的贴图不该是动图";

        window.setAnimatedSource(gifPath);
        ASSERT_TRUE(window.isAnimated()) << "两帧的 GIF 没被当成动图接上";
        EXPECT_EQ(window.state().sourceFile, gifPath) << "动图来源没进布局记录，重启后就接不上了";

        auto *movie = window.findChild<QMovie *>();
        ASSERT_NE(movie, nullptr) << "动图播放器没挂在这张窗口上";
        ASSERT_GE(movie->frameCount(), 2) << "素材没被读出两帧，判据无从谈起";

        EXPECT_EQ(window.image().pixelColor(0, 0), QColor(255, 0, 0)) << "首帧该是红色";

        ASSERT_TRUE(movie->jumpToNextFrame()) << "跳不到下一帧";
        EXPECT_EQ(window.image().pixelColor(0, 0), QColor(0, 0, 255)) << "换帧没接上：手里那张图还是第一帧";

        // 静图文件接不上动画这一档
        const auto staticPath = std::filesystem::temp_directory_path() / "GyanisScribe-PinAnim-still.png";
        ASSERT_TRUE(makeImage().save(QString::fromStdString(staticPath.string())));
        auto &other = makeWindow();
        other.setAnimatedSource(QString::fromStdString(staticPath.string()));
        EXPECT_FALSE(other.isAnimated()) << "单帧图也被当成动图了";
        EXPECT_TRUE(other.state().sourceFile.isEmpty()) << "静图不该在布局里记一个动图来源";
    }

    namespace
    {
        /// 在贴图窗的右键菜单里找一枚动作：找不到返回空
        [[nodiscard]] QAction *findMenuAction(QMenu &menu, const QString &text)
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

        /// 往标注视图上投一次拖拽（按下—行进—抬起）：坐标是控件坐标，1:1 的贴图上与画布坐标相等
        void dragOnView(QWidget &view, const QPoint &from, const QPoint &mid, const QPoint &to)
        {
            for (const auto &[type, position]: {std::pair{QEvent::MouseButtonPress, from}, std::pair{QEvent::MouseMove, mid}, std::pair{QEvent::MouseButtonRelease, to}})
            {
                QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
                QApplication::sendEvent(&view, &event);
            }
        }

        /// 等一轮事件循环，给顶层浮窗拿到键盘焦点留时间
        void waitForUi(const int milliseconds)
        {
            QEventLoop loop;
            QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
            loop.exec();
        }
    } // namespace

    /**
     * @brief 钉住右键菜单里的「标注」：静图可点，点了就把标注视图铺到贴图上
     * @details 判据分两层：菜单里真的有这一项（发现性），点了之后整窗被标注视图盖住（接线）。
     */
    TEST_F(PinWindowFixture, MenuOffersDirectAnnotationAndItOpensTheView)
    {
        auto &window = makeWindow();

        QMenu *menu     = window.buildContextMenu();
        auto  *annotate = findMenuAction(*menu, QString::fromUtf8("标注"));
        ASSERT_NE(annotate, nullptr) << "右键菜单里没有「标注」这一项";
        EXPECT_TRUE(annotate->isEnabled()) << "静图的「标注」该是可点的";
        annotate->trigger();
        delete menu;

        EXPECT_TRUE(window.isAnnotating()) << "点了「标注」没进标注模式";
        auto *view = window.findChild<Gui::AnnotationView *>();
        ASSERT_NE(view, nullptr) << "标注视图没挂到贴图窗上";
        EXPECT_EQ(view->geometry(), window.rect()) << "标注视图该铺满整窗";
    }

    /**
     * @brief 钉住贴图直接标注不摆「隐私打码」：那一处没有审核与批量落笔的宿主
     * @details 两处共用同一把工具栏；如果把这枚按钮原样留在贴图的标注栏上，
     *          用户点到的是一枚永远没反应的控件。收起只动这一枚，复制等既有动作照旧在场。
     */
    TEST_F(PinWindowFixture, DirectAnnotationHidesThePrivacyActionWithoutAHost)
    {
        auto &window = makeWindow();
        window.startAnnotation();
        ASSERT_TRUE(window.isAnnotating());

        QToolButton *privacyButton = nullptr;
        QToolButton *copyButton    = nullptr;
        for (auto *candidate: window.findChildren<QToolButton *>())
        {
            if (candidate->accessibleName() == QString::fromUtf8("隐私打码"))
            {
                privacyButton = candidate;
            } else if (candidate->accessibleName() == QString::fromUtf8("复制到剪贴板"))
            {
                copyButton = candidate;
            }
        }
        ASSERT_NE(privacyButton, nullptr) << "贴图的标注工具栏上找不到隐私打码按钮";
        EXPECT_TRUE(privacyButton->isHidden()) << "贴图直接标注没有隐私审核的宿主，这枚按钮留着就是死控件";
        EXPECT_FALSE(privacyButton->isEnabled()) << "收起的隐私打码仍然可点";

        ASSERT_NE(copyButton, nullptr) << "贴图的标注工具栏上找不到复制按钮";
        EXPECT_FALSE(copyButton->isHidden()) << "收起隐私打码顺手把别的动作也收起来了";
    }

    /**
     * @brief 钉住贴图直接标注不摆「美化分享」：那一处没有美化对话框的宿主
     * @details 两处共用同一把工具栏；如果把这枚按钮原样留在贴图的标注栏上，
     *          用户点到的是一枚永远没反应的控件。收起只动这一枚，保存等既有动作照旧在场。
     */
    TEST_F(PinWindowFixture, DirectAnnotationHidesTheShareActionWithoutAHost)
    {
        auto &window = makeWindow();
        window.startAnnotation();
        ASSERT_TRUE(window.isAnnotating());

        QToolButton *shareButton = nullptr;
        QToolButton *saveButton  = nullptr;
        for (auto *candidate: window.findChildren<QToolButton *>())
        {
            if (candidate->accessibleName() == QString::fromUtf8("美化分享"))
            {
                shareButton = candidate;
            } else if (candidate->accessibleName() == QString::fromUtf8("保存为文件"))
            {
                saveButton = candidate;
            }
        }
        ASSERT_NE(shareButton, nullptr) << "贴图的标注工具栏上找不到美化分享按钮";
        EXPECT_TRUE(shareButton->isHidden()) << "贴图直接标注没有美化对话框的宿主，这枚按钮留着就是死控件";
        EXPECT_FALSE(shareButton->isEnabled()) << "收起的美化分享仍然可点";

        ASSERT_NE(saveButton, nullptr) << "贴图的标注工具栏上找不到保存按钮";
        EXPECT_FALSE(saveButton->isHidden()) << "收起美化分享顺手把别的动作也收起来了";

        QToolButton *bugButton = nullptr;
        for (auto *candidate: window.findChildren<QToolButton *>())
        {
            if (candidate->objectName() == QStringLiteral("bugReportButton"))
            {
                bugButton = candidate;
                break;
            }
        }
        ASSERT_NE(bugButton, nullptr) << "贴图的标注工具栏上找不到 Bug 报告按钮";
        EXPECT_TRUE(bugButton->isHidden()) << "贴图直接标注没有报告宿主，这枚按钮留着就是死控件";
        EXPECT_FALSE(bugButton->isEnabled());
    }

    /**
     * @brief 钉住直接标注的核心语义：画到收工才烘，Esc 是「收工保留」而不是「丢弃并关闭」
     * @details 贴图本来就存在，标注只是给它添一笔；Esc 若走关闭那一路，用户丢的是整张贴图。
     *          判据取「收工前后贴图手里那张图」：没收工不带笔迹，收工之后笔迹在、内里仍是底图。
     */
    TEST_F(PinWindowFixture, AnnotationPaintsAndBakesOnEscapeWithoutClosingThePin)
    {
        auto &window = makeWindow();
        auto  closed = false;
        QObject::connect(&window, &Gui::PinWindow::closedByUser, [&closed] { closed = true; });

        window.startAnnotation();
        auto *view = window.findChild<Gui::AnnotationView *>();
        ASSERT_NE(view, nullptr) << "标注视图没挂上";
        ASSERT_TRUE(window.isAnnotating());
        // 默认是选择/指针档；这一条要画一笔，先按 R 切到矩形
        pressKey(window, Qt::Key_R);

        dragOnView(*view, QPoint{5, 5}, QPoint{17, 17}, QPoint{30, 30});

        // 还没收工：贴图手里那份图不该带上笔迹（画布上的图形还归引擎的撤销栈管）
        EXPECT_EQ(window.image().pixelColor(5, 20), QColor(200, 60, 60)) << "没收工就把笔迹烘进了贴图";

        pressKey(window, Qt::Key_Escape);
        EXPECT_FALSE(window.isAnnotating()) << "Esc 没退出标注模式";
        EXPECT_FALSE(closed) << "标注里的 Esc 把贴图关掉了：那一击该是「收工」而不是「丢弃」";

        // 读数直接取贴图手里的那张图：经系统剪贴板读回会把这条判据搭在桌面上别的进程身上
        const auto baked = window.image();
        EXPECT_NE(baked.pixelColor(5, 20), QColor(200, 60, 60)) << "收工没把笔迹烘进贴图";
        EXPECT_EQ(baked.pixelColor(17, 17), QColor(200, 60, 60)) << "空心矩形的内里不该有笔迹";

        // 收工之后的 Esc 才回到贴图自己的含义：关掉这张
        pressKey(window, Qt::Key_Escape);
        EXPECT_TRUE(closed) << "收工后 Esc 该照旧关闭贴图";
    }

    /**
     * @brief 钉住进入标注先把贴图转正、收工转回原角度
     * @details 标注视图是轴对齐的，斜着的画布铺不平；成品记的是图片自己的像素，
     *          转回去之后批注自然跟着图一起转。两段各判一次，漏任一段都会让用户看到一张歪回去的图。
     */
    TEST_F(PinWindowFixture, AnnotationRestoresRotationAfterFinishing)
    {
        auto &window = makeWindow();
        window.setRotationDegrees(90.0);
        ASSERT_TRUE(nearEqual(window.rotationDegrees(), 90.0, kDegreesTolerance));

        window.startAnnotation();
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 0.0, kDegreesTolerance)) << "进标注没把画布转正";

        window.finishAnnotation();
        EXPECT_FALSE(window.isAnnotating());
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 90.0, kDegreesTolerance)) << "收工没把旋转转回去";
    }

    /**
     * @brief 钉住标注模式吞键：贴图自己的 T/R/0 不许在标注中生效，收工之后照旧
     * @details 按 T 把正在标的图缩成小方块、按 R 把画布转走，都是「键盘漏到了另一套语义」的形状。
     */
    TEST_F(PinWindowFixture, AnnotationKeysDoNotLeakToThePin)
    {
        auto &window = makeWindow();
        window.startAnnotation();

        pressKey(window, Qt::Key_T);
        EXPECT_FALSE(window.isThumbnailMode()) << "按 T 把正在标的贴图缩成了小方块";
        pressKey(window, Qt::Key_R);
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 0.0, kDegreesTolerance)) << "按 R 动的是贴图角度，标注中该归工具键";
        pressKey(window, Qt::Key_0);
        EXPECT_TRUE(nearEqual(window.scale(), 1.0, kScaleTolerance)) << "按 0 在标注中不该动缩放";

        window.finishAnnotation();
        pressKey(window, Qt::Key_T);
        EXPECT_TRUE(window.isThumbnailMode()) << "收工之后 T 该还是缩略图开关";
    }

    /**
     * @brief 钉住标注中滚轮不缩不转：收工之后恢复
     * @details 滚轮缩一下会把标注视图铺着的坐标面改掉，画上去的点就与像素对不上。
     */
    TEST_F(PinWindowFixture, WheelAndDragAreInertWhileAnnotating)
    {
        auto &window = makeWindow();
        window.startAnnotation();

        QWheelEvent zoomIn{QPointF{20.0, 20.0}, QPointF{20.0, 20.0}, QPoint{}, QPoint{0, 120}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false};
        QApplication::sendEvent(&window, &zoomIn);
        EXPECT_TRUE(nearEqual(window.scale(), 1.0, kScaleTolerance)) << "标注中滚轮把贴图缩了";

        // 拖窗也不该动：鼠标归标注视图，窗口这一层要按住不动
        const auto  before = window.pos();
        QMouseEvent press{QEvent::MouseButtonPress, QPointF{20.0, 20.0}, QPointF{20.0, 20.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        EXPECT_EQ(window.pos(), before) << "标注中按下把贴图挪走了";

        window.finishAnnotation();
        QApplication::sendEvent(&window, &zoomIn);
        EXPECT_FALSE(nearEqual(window.scale(), 1.0, kScaleTolerance)) << "收工之后滚轮缩放该恢复";
    }

    /**
     * @brief 钉住动图不进直接标注：菜单灰掉并写明出路，绕过菜单直接开也不进
     * @details 标注画在一帧上，下一帧就把它盖掉了；收下这一轮改动等于收下一场注定丢掉的编辑。
     */
    TEST_F(PinWindowFixture, AnimatedPinsDoNotOfferDirectAnnotation)
    {
        const auto gifPath = PinTestAssets::writeTwoFrameGif(std::filesystem::temp_directory_path() / "GyanisScribe-PinAnnotate-anim.gif");
        ASSERT_FALSE(gifPath.isEmpty()) << "素材没落到临时文件上";

        auto &window = makeWindow();
        window.setAnimatedSource(gifPath);
        ASSERT_TRUE(window.isAnimated());

        QMenu *menu     = window.buildContextMenu();
        auto  *annotate = findMenuAction(*menu, QString::fromUtf8("标注"));
        ASSERT_NE(annotate, nullptr);
        EXPECT_FALSE(annotate->isEnabled()) << "动图的「标注」该灰掉：标注会被下一帧盖掉";
        EXPECT_FALSE(annotate->toolTip().isEmpty()) << "灰掉也要写明出路，不把「点了没反应」留给人猜";
        delete menu;

        window.startAnnotation();
        EXPECT_FALSE(window.isAnnotating()) << "绕过菜单直接开也进了标注：动图进标注是注定的数据丢失";
    }

    /**
     * @brief 钉住标注里的「贴到屏幕上」＝把成品另贴一张：发信号、收工、不动这一张
     */
    TEST_F(PinWindowFixture, AnnotationPinAnotherRequestsANewPin)
    {
        auto                 &window = makeWindow();
        std::optional<QImage> another;
        QObject::connect(&window, &Gui::PinWindow::pinAnotherRequested, [&another](const QImage &image) { another = image; });

        window.startAnnotation();
        pressKey(window, Qt::Key_D, Qt::ControlModifier);

        ASSERT_TRUE(another.has_value()) << "Ctrl+D 没发出「另贴一张」的请求";
        EXPECT_FALSE(window.isAnnotating()) << "「另贴一张」之后该收工";
        EXPECT_EQ(another->size(), makeImage().size()) << "交出去的该是这张贴图的成品尺寸";
    }

    /**
     * @brief 钉住标注中的字母工具键：切到画笔再画，图形按新工具落笔
     * @details 画一条斜线：画笔下 (16,14) 在中途、(24,8) 离笔迹远；若工具没切（还是矩形），
     *          外接框的上边会把 (24,8) 也画上——两处探针一起判「换的是画笔还是矩形」。
     */
    TEST_F(PinWindowFixture, AnnotationToolKeySwitchesTheDrawingTool)
    {
        auto &window = makeWindow();
        window.startAnnotation();
        auto *view = window.findChild<Gui::AnnotationView *>();
        ASSERT_NE(view, nullptr);

        pressKey(window, Qt::Key_P);
        dragOnView(*view, QPoint{8, 8}, QPoint{16, 14}, QPoint{24, 20});
        window.finishAnnotation();

        const auto baked = window.image();
        EXPECT_NE(baked.pixelColor(16, 14), QColor(200, 60, 60)) << "画笔的笔迹没落上";
        EXPECT_EQ(baked.pixelColor(24, 8), QColor(200, 60, 60)) << "(24,8) 被画上了：工具没切成画笔，落的是矩形";
    }

    /**
     * @brief 钉住拖放落下：窗口把载荷与换算回全局的落点一起交出去
     * @details 落点是新贴图的位置，用窗口内坐标交出去就会错到屏角上；
     *          窗口挪到一个已知位置，两处坐标手算得出。
     *          必须先投一次被收下的 DragEnter：QApplication::notify 只把 Drop 投给
     *          收下过 DragEnter 的那个窗口（QDragManager 的 currentTarget），
     *          裸投 Drop 会在分发层被静静丢掉，判据到不了 dropEvent。
     */
    TEST_F(PinWindowFixture, DropRequestedCarriesThePayloadAndTheGlobalPoint)
    {
        auto &window = makeWindow();
        EXPECT_TRUE(window.acceptDrops()) << "贴图窗没开拖放";
        window.move(300, 200);

        QMimeData mime;
        mime.setText(QStringLiteral("hello"));

        QDragEnterEvent enter = makeDragEnterEvent(QPoint{10, 12}, &mime);
        QApplication::sendEvent(&window, &enter);
        ASSERT_TRUE(enter.isAccepted()) << "拖动进入没收下，后面的落下无从谈起";

        const QMimeData      *seen = nullptr;
        std::optional<QPoint> at;
        QObject::connect(&window, &Gui::PinWindow::dropRequested,
                         [&](const QMimeData *data, const QPoint &globalTopLeft)
                         {
                             seen = data;
                             at   = globalTopLeft;
                         });

        QDropEvent drop{QPointF{10.0, 12.0}, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drop);

        ASSERT_NE(seen, nullptr) << "落下没发出「有东西被拖进来」";
        EXPECT_EQ(seen, &mime) << "交出去的不是拖放里那一份载荷";
        ASSERT_TRUE(at.has_value());
        EXPECT_EQ(*at, QPoint(310, 212)) << "落点没换算回全局坐标，新贴图会错到别处";
    }

    /**
     * @brief 钉住拖动的收与不收：带内容的收、空载荷不收、标注中一律不收
     * @details 标注中收下拖放会把载荷落在正画着的这张画布上——那一阵子这张图不是「贴图」而是画布。
     *          落下那一半要先把一次正常的拖动收下（currentTarget 指向本窗口）再进标注模式，
     *          否则裸投的 Drop 在分发层就被丢掉了，判据验不到 dropEvent 里的守卫。
     */
    TEST_F(PinWindowFixture, DragEnterAcceptsPinnablePayloadsAndRefusesWhileAnnotating)
    {
        auto &window = makeWindow();

        QMimeData       empty;
        QDragEnterEvent refused = makeDragEnterEvent(QPoint{5, 5}, &empty);
        QApplication::sendEvent(&window, &refused);
        EXPECT_FALSE(refused.isAccepted()) << "空载荷也收下了";

        QMimeData text;
        text.setText(QStringLiteral("x"));
        QDragEnterEvent accepted = makeDragEnterEvent(QPoint{5, 5}, &text);
        QApplication::sendEvent(&window, &accepted);
        EXPECT_TRUE(accepted.isAccepted()) << "带文本的拖动没收下";

        auto dropped = false;
        QObject::connect(&window, &Gui::PinWindow::dropRequested, [&dropped](const QMimeData *, const QPoint &) { dropped = true; });

        window.startAnnotation();
        QDragEnterEvent during = makeDragEnterEvent(QPoint{5, 5}, &text);
        QApplication::sendEvent(&window, &during);
        EXPECT_FALSE(during.isAccepted()) << "标注中把拖动也收下了";

        QDropEvent drop{QPointF{5.0, 5.0}, Qt::CopyAction, &text, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drop);
        EXPECT_FALSE(dropped) << "标注中把载荷也放下了";
    }

    /**
     * @brief 钉住右键菜单的「复制为文件」：剪贴板里交出去的是一条本地文件路径（粘进资源管理器是一份 .png）
     * @details 与「复制」是两条出口：那一条交像素（粘进文档是一张图），这一条交文件。
     *          判据取剪贴板里那条 URL 指着的文件真在、且像素对得上。
     */
    TEST_F(PinWindowFixture, CopyAsFilePutsALocalFileOnTheClipboard)
    {
        auto  &window   = makeWindow();
        QMenu *menu     = window.buildContextMenu();
        auto  *copyFile = findMenuAction(*menu, QString::fromUtf8("复制为文件"));
        ASSERT_NE(copyFile, nullptr) << "右键菜单里没有「复制为文件」这一项";
        copyFile->trigger();
        delete menu;

        const QMimeData *mime = QApplication::clipboard()->mimeData();
        ASSERT_NE(mime, nullptr) << "剪贴板里什么都没有";
        ASSERT_TRUE(mime->hasUrls()) << "交出去的不是文件 URL，粘进资源管理器只会得到像素";
        ASSERT_EQ(mime->urls().size(), 1);
        const auto filePath = mime->urls().front().toLocalFile();
        EXPECT_TRUE(QFileInfo::exists(filePath)) << "剪贴板里指的那份文件不在";
        const QImage readBack{filePath};
        ASSERT_FALSE(readBack.isNull()) << "指过去的那份文件读不成图";
        EXPECT_EQ(readBack.size(), window.image().size()) << "交出去的文件不是这张贴图";
    }

    /**
     * @brief 左半不透明、右半透明的图：背景色这一档的判据全靠「透明处露出来的是什么」
     */
    QImage makeHalfTransparentImage()
    {
        QImage image{QSize{40, 20}, QImage::Format_ARGB32};
        image.fill(Qt::transparent);
        for (int y = 0; y < 20; ++y)
        {
            for (int x = 0; x < 20; ++x)
            {
                image.setPixelColor(x, y, QColor(200, 60, 60));
            }
        }
        image.setDevicePixelRatio(1.0);
        return image;
    }

    /**
     * @brief 钉住背景色（白板）：垫上之后透明像素处露出来的是它，不透明处与关掉之后都不受影响
     * @details 渲染到一张透明画布上：没垫背景时右半边读出来是透明的，垫了白之后是不透明白——
     *          这一条同时钉住「垫在图的后面」与「只改看、不改像素」（贴图手里那份图始终是原样）。
     */
    TEST_F(PinWindowFixture, BackgroundColorFillsBehindTransparentPixels)
    {
        auto &window = makeWindow(makeHalfTransparentImage());

        const auto painted = [&window]
        {
            QImage canvas{window.size(), QImage::Format_ARGB32};
            canvas.fill(Qt::transparent);
            window.render(&canvas);
            return canvas;
        };

        // 窗口为阴影留边逐像素合成，但默认档会在内容里垫主题窗口底色：不垫背景色时，透明像素处露出来的是它
        EXPECT_EQ(painted().pixelColor(30, 10), window.palette().color(QPalette::Window)) << "不垫背景时透明处该露主题底色，后面的对照没有基准";
        EXPECT_EQ(painted().pixelColor(10, 10), QColor(200, 60, 60)) << "不透明处该是图自己的色";

        window.setBackgroundColor(QColor(255, 255, 255));
        EXPECT_EQ(painted().pixelColor(30, 10), QColor(255, 255, 255)) << "垫了白，透明处没露出来";
        EXPECT_EQ(painted().pixelColor(10, 10), QColor(200, 60, 60)) << "垫背景把不透明处也盖了";

        window.setBackgroundColor(QColor{});
        EXPECT_EQ(painted().pixelColor(30, 10), window.palette().color(QPalette::Window)) << "撤掉背景之后没回到主题底色";

        // 贴图手里那份像素从头到尾没被动过：白板只改「看」
        EXPECT_EQ(window.image().pixelColor(30, 10).alpha(), 0) << "白板改了贴图手里的像素";
    }

    /**
     * @brief 钉住背景色的菜单：四项预设加自定义，勾选态就是当前那一档
     */
    TEST_F(PinWindowFixture, BackgroundMenuOffersPresetsAndMarksTheCurrentOne)
    {
        auto &window = makeWindow();

        const auto backgroundMenuOf = [&window]
        {
            auto *menu = window.buildContextMenu();
            for (auto *action: menu->actions())
            {
                if (action->menu() != nullptr && action->text() == QString::fromUtf8("背景色"))
                {
                    return std::make_pair(menu, action->menu());
                }
            }
            delete menu;
            return std::make_pair(static_cast<QMenu *>(nullptr), static_cast<QMenu *>(nullptr));
        };

        const auto pick = [](QMenu &submenu, const QString &label)
        {
            for (auto *action: submenu.actions())
            {
                if (action->text() == label)
                {
                    action->trigger();
                    return true;
                }
            }
            return false;
        };

        {
            auto [menu, submenu] = backgroundMenuOf();
            ASSERT_NE(submenu, nullptr) << "右键菜单里没有「背景色」这一项";
            // 只查在不在：不去点「自定义…」——那一项会弹模态取色框，用例点下去就挂在那儿等人关
            const auto labels = [submenu]
            {
                QStringList found;
                for (auto *action: submenu->actions())
                {
                    found << action->text();
                }
                return found;
            }();
            for (const auto &label: {"跟随主题", "白色", "黑色", "灰色", "自定义…"})
            {
                EXPECT_TRUE(labels.contains(QString::fromUtf8(label))) << "背景色里少一项：" << label;
            }
            ASSERT_TRUE(pick(*submenu, QString::fromUtf8("灰色")));
            delete menu;
        }
        EXPECT_EQ(window.backgroundColor(), QColor(128, 128, 128)) << "点了「灰色」没落到背景色上";

        // 重开菜单：勾选态跟着当前这一档走
        auto [menu, submenu] = backgroundMenuOf();
        ASSERT_NE(submenu, nullptr);
        for (auto *action: submenu->actions())
        {
            if (action->text() == QString::fromUtf8("灰色"))
            {
                EXPECT_TRUE(action->isCheckable()) << "背景色各项该是勾选项";
                EXPECT_TRUE(action->isChecked()) << "当前是灰色，菜单里没勾上";
            } else if (action->text() == QString::fromUtf8("白色"))
            {
                EXPECT_FALSE(action->isChecked()) << "不是当前档的那一项也勾上了";
            }
        }
        ASSERT_TRUE(pick(*submenu, QString::fromUtf8("跟随主题")));
        delete menu;
        EXPECT_FALSE(window.backgroundColor().isValid()) << "「跟随主题」没把背景撤掉";
    }

    /**
     * @brief 钉住「仅显示该贴图」的菜单项：勾选项、点一下把开关意图发出去（谁在屏上由管理器算）
     */
    TEST_F(PinWindowFixture, SoloMenuEntryRequestsTheToggle)
    {
        auto &window = makeWindow();

        std::optional<bool> requested;
        QObject::connect(&window, &Gui::PinWindow::soloRequested, [&requested](bool solo) { requested = solo; });

        QMenu *menu  = window.buildContextMenu();
        auto  *entry = findMenuAction(*menu, QString::fromUtf8("仅显示该贴图"));
        ASSERT_NE(entry, nullptr) << "右键菜单里没有「仅显示该贴图」这一项";
        EXPECT_TRUE(entry->isCheckable()) << "该是勾选项";
        EXPECT_FALSE(entry->isChecked()) << "起点该是没开";
        entry->trigger();
        delete menu;

        ASSERT_TRUE(requested.has_value()) << "点了没把开关意图发出去";
        EXPECT_TRUE(*requested) << "起点没开时点一下该是「开」";

        // 管理器把主角态推下来之后，勾选态与发出的值都跟着走
        window.setSoloState(true);
        QMenu *again = window.buildContextMenu();
        auto  *item  = findMenuAction(*again, QString::fromUtf8("仅显示该贴图"));
        ASSERT_NE(item, nullptr);
        EXPECT_TRUE(item->isChecked()) << "主角态推下来之后勾选态没跟上";
        requested.reset();
        item->trigger();
        delete again;
        ASSERT_TRUE(requested.has_value());
        EXPECT_FALSE(*requested) << "已经是主角时点一下该是「关」";
    }

    /**
     * @brief 钉住选中态那一圈：边缘常驻 1px 主色细边，选中后加粗一档
     */
    TEST_F(PinWindowFixture, SelectedPinPaintsAnAccentBorder)
    {
        auto &window = makeWindow();

        const auto pixelAt = [&window](int x)
        {
            QImage canvas{window.size(), QImage::Format_ARGB32};
            canvas.fill(Qt::transparent);
            window.render(&canvas);
            // 左中抓点会盖住 y=height/2，避开它取上四分之一处
            return canvas.pixelColor(x, window.height() / 4);
        };

        EXPECT_EQ(pixelAt(0), Gui::kAccentColor) << "没选中时内容边缘也该有常驻细边";
        EXPECT_EQ(pixelAt(2), QColor(200, 60, 60)) << "常驻细边不该盖到内容里面";
        window.setSelected(true);
        EXPECT_EQ(pixelAt(1), Gui::kAccentColor) << "选中之后边缘没有加粗";
        window.setSelected(false);
        EXPECT_EQ(pixelAt(1), QColor(200, 60, 60)) << "取消选中之后加粗那一圈还留着";
    }

    /**
     * @brief 钉住进入/离开会请求重绘（界面审查 UI-40 实机取证）
     * @details 边框是 paint 里按 underMouse() 现算的：进出只改状态不请求重绘，屏上就还是旧帧。
     *          实机用真鼠标进出八秒（光标坐标在框内 68 帧），边框一次没出现；
     *          判据盯 update() 投递的 UpdateRequest，而不是 grab()——grab 会强制重绘，
     *          恰好把这一处漏掉的重绘盖住。
     */
    TEST_F(PinWindowFixture, EnterAndLeaveRequestARepaint)
    {
        auto &window = makeWindow();
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QCoreApplication::processEvents();

        int updateRequests = 0;
        struct Counter : QObject
        {
            int *count;
            explicit Counter(int *target) : count(target)
            {
            }
            bool eventFilter(QObject *, QEvent *event) override
            {
                if (event->type() == QEvent::UpdateRequest)
                {
                    ++*count;
                }
                return false;
            }
        } counter{&updateRequests};
        window.installEventFilter(&counter);
        QCoreApplication::processEvents();
        updateRequests = 0;

        QEnterEvent enter{QPointF{1.0, 1.0}, QPointF{1.0, 1.0}, QPointF{1.0, 1.0}};
        QApplication::sendEvent(&window, &enter);
        QCoreApplication::processEvents();
        EXPECT_GT(updateRequests, 0) << "进入只改了状态没请求重绘：悬停边框要等下一次别的重绘才看得见";

        updateRequests = 0;
        QEvent leave{QEvent::Leave};
        QApplication::sendEvent(&window, &leave);
        QCoreApplication::processEvents();
        EXPECT_GT(updateRequests, 0) << "离开没请求重绘：边框会留在屏上";
    }

    /**
     * @brief 钉住悬停加手柄、离开收手柄，常驻细边始终不动
     * @details 细边不再随悬停出现/消失；悬停只多出手柄。判据取角上那一个像素：
     *          默认是细边色，进入后是手柄白，离开后回到细边色。
     */
    TEST_F(PinWindowFixture, HoverAddsHandlesWithoutDroppingThePermanentEdge)
    {
        auto &window = makeWindow();

        const auto pixelAt = [&window](int x, int y)
        {
            QImage canvas{window.size(), QImage::Format_ARGB32};
            canvas.fill(Qt::transparent);
            window.render(&canvas);
            return canvas.pixelColor(x, y);
        };

        EXPECT_EQ(pixelAt(0, window.height() / 2), Gui::kAccentColor) << "常驻细边不在";
        EXPECT_EQ(pixelAt(0, 0), Gui::kAccentColor) << "没悬停时角上不该有手柄，后面的对照没有基准";

        for (int round = 0; round < 10; ++round)
        {
            QEnterEvent enter{QPointF{1.0, 1.0}, QPointF{1.0, 1.0}, QPointF{1.0, 1.0}};
            QApplication::sendEvent(&window, &enter);
            EXPECT_EQ(pixelAt(0, 0), QColor(255, 255, 255)) << "第 " << round << " 轮进入后角上没出手柄";

            QEvent leave{QEvent::Leave};
            QApplication::sendEvent(&window, &leave);
            EXPECT_EQ(pixelAt(0, 0), Gui::kAccentColor) << "第 " << round << " 轮离开后手柄还留着";
            EXPECT_EQ(pixelAt(0, window.height() / 2), Gui::kAccentColor) << "第 " << round << " 轮悬停把常驻细边弄丢了";
        }
    }

    /**
     * @brief 2×2 的四格图：左上红、右上绿、左下蓝、右下黄——翻转与滤镜在屏上都能一眼读数
     */
    QImage makeQuadImage()
    {
        QImage image{QSize{40, 40}, QImage::Format_ARGB32};
        image.fill(QColor(255, 0, 0));
        for (int y = 0; y < 20; ++y)
        {
            for (int x = 20; x < 40; ++x)
            {
                image.setPixelColor(x, y, QColor(0, 255, 0));
            }
        }
        for (int y = 20; y < 40; ++y)
        {
            for (int x = 0; x < 20; ++x)
            {
                image.setPixelColor(x, y, QColor(0, 0, 255));
            }
            for (int x = 20; x < 40; ++x)
            {
                image.setPixelColor(x, y, QColor(255, 255, 0));
            }
        }
        image.setDevicePixelRatio(1.0);
        return image;
    }

    /**
     * @brief 钉住 `H` / `V` 翻转：屏上那一份左右/上下镜像，再按一次翻回来
     * @details 判据取「渲染出来的像素」——渲染用的是 render() 而不是 grab()：
     *          grab() 在 125% 缩放的屏上会按屏的倍比出图，探点坐标就与窗口逻辑坐标对不上了。
     */
    TEST_F(PinWindowFixture, FlipKeysMirrorThePaintedImage)
    {
        auto &window = makeWindow(makeQuadImage());

        const auto painted = [&window]
        {
            QImage canvas{window.size(), QImage::Format_ARGB32};
            canvas.fill(Qt::transparent);
            window.render(&canvas);
            return canvas;
        };

        const QImage before = painted();
        EXPECT_EQ(before.size(), QSize(40, 40)) << "窗口尺寸不是图片尺寸，下面的探点没有基准";
        EXPECT_EQ(before.pixelColor(10, 10), QColor(255, 0, 0)) << "左上该是红";
        EXPECT_EQ(before.pixelColor(30, 10), QColor(0, 255, 0)) << "右上该是绿";

        pressKey(window, Qt::Key_H);
        EXPECT_TRUE(window.mirroredHorizontally());
        const QImage flippedH = painted();
        EXPECT_EQ(flippedH.pixelColor(10, 10), QColor(0, 255, 0)) << "左右翻转后左上该是原来右上的绿";
        EXPECT_EQ(flippedH.pixelColor(30, 10), QColor(255, 0, 0)) << "左右翻转后右上该是原来左上的红";

        pressKey(window, Qt::Key_H);
        EXPECT_FALSE(window.mirroredHorizontally()) << "再按一次该翻回来";
        EXPECT_EQ(painted().pixelColor(10, 10), QColor(255, 0, 0));

        pressKey(window, Qt::Key_V);
        EXPECT_TRUE(window.mirroredVertically());
        const QImage flippedV = painted();
        EXPECT_EQ(flippedV.pixelColor(10, 10), QColor(0, 0, 255)) << "上下翻转后左上该是原来左下的蓝";
        EXPECT_EQ(flippedV.pixelColor(10, 30), QColor(255, 0, 0)) << "上下翻转后左下该是原来左上的红";
    }

    /**
     * @brief 钉住 `G` 灰度与 `I` 反色：屏上那一份按 luma 折灰、按 255-c 反相，两样可叠
     * @details 手算锚点：纯红的 luma = (255×11)/32 = 87；叠上反色成 168（先灰度、后反色）。
     */
    TEST_F(PinWindowFixture, GrayAndInvertKeysChangeThePaintedPixels)
    {
        auto &window = makeWindow(makeQuadImage());

        const auto painted = [&window]
        {
            QImage canvas{window.size(), QImage::Format_ARGB32};
            canvas.fill(Qt::transparent);
            window.render(&canvas);
            return canvas;
        };

        pressKey(window, Qt::Key_G);
        EXPECT_TRUE(window.grayscale());
        EXPECT_EQ(painted().pixelColor(10, 10), QColor(87, 87, 87, 255)) << "纯红的灰度不是手算的 87";

        pressKey(window, Qt::Key_I);
        EXPECT_TRUE(window.inverted());
        EXPECT_EQ(painted().pixelColor(10, 10), QColor(168, 168, 168, 255)) << "灰度叠反色的次序或取值不对";

        pressKey(window, Qt::Key_G);
        pressKey(window, Qt::Key_I);
        EXPECT_FALSE(window.grayscale());
        EXPECT_FALSE(window.inverted());
        EXPECT_EQ(painted().pixelColor(10, 10), QColor(255, 0, 0)) << "两档关掉之后屏上不是原色";

        // 贴图手里那份像素从头到尾没被视图滤镜动过：复制/保存拿到的仍是原图
        EXPECT_EQ(window.image().pixelColor(10, 10), QColor(255, 0, 0)) << "视图滤镜改了贴图手里的像素";
    }

    /**
     * @brief 钉住四档视图变换的菜单项：勾选态就是当前读数，点一下翻转状态
     */
    TEST_F(PinWindowFixture, ViewTransformMenuItemsShowAndToggleState)
    {
        auto &window = makeWindow();

        {
            auto menu = std::unique_ptr<QMenu>{window.buildContextMenu()};
            for (const auto &label: {"左右翻转", "上下翻转", "灰度显示", "反色"})
            {
                auto *action = findMenuAction(*menu, QString::fromUtf8(label));
                ASSERT_NE(action, nullptr) << "右键菜单里没有「" << label << "」这一项";
                EXPECT_TRUE(action->isCheckable()) << label << " 该是勾选项";
                EXPECT_FALSE(action->isChecked()) << label << " 起点该是没开";
            }
            findMenuAction(*menu, QString::fromUtf8("灰度显示"))->trigger();
            findMenuAction(*menu, QString::fromUtf8("上下翻转"))->trigger();
        }
        EXPECT_TRUE(window.grayscale()) << "菜单点了灰度没生效";
        EXPECT_TRUE(window.mirroredVertically()) << "菜单点了上下翻转没生效";

        auto menu = std::unique_ptr<QMenu>{window.buildContextMenu()};
        EXPECT_TRUE(findMenuAction(*menu, QString::fromUtf8("灰度显示"))->isChecked()) << "重开菜单勾选态没跟上";
        EXPECT_TRUE(findMenuAction(*menu, QString::fromUtf8("上下翻转"))->isChecked());
        EXPECT_FALSE(findMenuAction(*menu, QString::fromUtf8("左右翻转"))->isChecked());
    }

    /**
     * @brief 钉住进标注时翻转先摆正、退出后原样恢复（与旋转同一条规矩）
     * @details 标注视图是轴对齐且不镜像的：翻着的画布铺不平，所以进去先归位；
     *          退出收工之后用户看到的那一份还得是他翻好的样子。
     */
    TEST_F(PinWindowFixture, EnteringAnnotationClearsMirrorsAndRestoresThem)
    {
        auto &window = makeWindow();
        window.setMirroredHorizontally(true);
        window.setMirroredVertically(true);

        window.startAnnotation();
        EXPECT_TRUE(window.isAnnotating());
        EXPECT_FALSE(window.mirroredHorizontally()) << "进标注没摆正：标注画布不镜像";
        EXPECT_FALSE(window.mirroredVertically()) << "进标注没摆正：标注画布不镜像";

        pressKey(window, Qt::Key_Escape);
        EXPECT_FALSE(window.isAnnotating());
        EXPECT_TRUE(window.mirroredHorizontally()) << "退出标注没把左右翻转恢复";
        EXPECT_TRUE(window.mirroredVertically()) << "退出标注没把上下翻转恢复";
    }

    /**
     * @brief 钉住裁剪：拖一个框、回车 → 只留框里那一块，窗口跟着缩到新尺寸
     * @details 四格图 40×40，(10,10) 拖到 (20,30) 该裁出 20×20——拿两个角去问点命中会多算一列
     *          （框拖到 20..30 会裁出 21 像素宽），这条判据顺带把那一处钉死。
     */
    TEST_F(PinWindowFixture, CropDragThenEnterKeepsOnlyTheBox)
    {
        auto &window = makeWindow(makeQuadImage());
        window.startCropping();
        ASSERT_TRUE(window.isCropping());

        for (const auto &[type, position]:
             {std::pair{QEvent::MouseButtonPress, QPoint{10, 10}}, std::pair{QEvent::MouseMove, QPoint{20, 20}}, std::pair{QEvent::MouseButtonRelease, QPoint{30, 30}}})
        {
            QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
            QApplication::sendEvent(&window, &event);
        }
        pressKey(window, Qt::Key_Return);

        EXPECT_FALSE(window.isCropping());
        const auto cropped = window.image();
        EXPECT_EQ(cropped.size(), QSize(20, 20)) << "裁出来的不是框里那一块（右/下边界多半多算了一格）";
        EXPECT_EQ(cropped.pixelColor(1, 1), QColor(255, 0, 0)) << "框左上角该是原来的红";
        EXPECT_EQ(cropped.pixelColor(18, 1), QColor(0, 255, 0)) << "框右上角该是原来的绿";
        EXPECT_EQ(cropped.pixelColor(1, 18), QColor(0, 0, 255)) << "框左下角该是原来的蓝";
        EXPECT_EQ(cropped.pixelColor(18, 18), QColor(255, 255, 0)) << "框右下角该是原来的黄";
        EXPECT_EQ(window.size(), QSize(20, 20)) << "窗口没跟着裁后的尺寸缩";
    }

    /**
     * @brief 钉住裁剪的取消与摆正：旋转与翻转在裁剪期间清掉、Esc 原样退出并恢复
     */
    TEST_F(PinWindowFixture, CropEscapeLeavesTheImageAndRestoresTheViewTransform)
    {
        auto &window = makeWindow(makeQuadImage());
        window.setRotationDegrees(90.0);
        window.setMirroredHorizontally(true);

        window.startCropping();
        ASSERT_TRUE(window.isCropping());
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 0.0, kDegreesTolerance)) << "进裁剪没摆正：裁剪框是轴对齐的";
        EXPECT_FALSE(window.mirroredHorizontally()) << "进裁剪没摆正：裁剪框是轴对齐的";

        for (const auto &[type, position]:
             {std::pair{QEvent::MouseButtonPress, QPoint{10, 10}}, std::pair{QEvent::MouseMove, QPoint{20, 20}}, std::pair{QEvent::MouseButtonRelease, QPoint{30, 30}}})
        {
            QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
            QApplication::sendEvent(&window, &event);
        }
        pressKey(window, Qt::Key_Escape);

        EXPECT_FALSE(window.isCropping());
        EXPECT_EQ(window.image().size(), QSize(40, 40)) << "Esc 退出把图裁了";
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 90.0, kDegreesTolerance)) << "退出裁剪没恢复旋转";
        EXPECT_TRUE(window.mirroredHorizontally()) << "退出裁剪没恢复翻转";
    }

    /**
     * @brief 钉住没拖出像样的框就回车：图原样不动（手抖点一下不该把图裁成 1×1）
     * @details 两种形状各判一次：没拖（框退化成一个点）与只拖了 1 像素（够折出 1×1 的框，
     *          由最小边长的守卫拦下）。少了后一种，那道守卫就没有用例罩着。
     */
    TEST_F(PinWindowFixture, CropCommitWithoutAMeaningfulBoxLeavesTheImageAlone)
    {
        auto &window = makeWindow(makeQuadImage());
        window.startCropping();
        ASSERT_TRUE(window.isCropping());

        pressKey(window, Qt::Key_Return);
        EXPECT_FALSE(window.isCropping());
        EXPECT_EQ(window.image().size(), QSize(40, 40)) << "没拖出框也把图裁了";

        window.startCropping();
        ASSERT_TRUE(window.isCropping());
        for (const auto &[type, position]: {std::pair{QEvent::MouseButtonPress, QPoint{10, 10}}, std::pair{QEvent::MouseButtonRelease, QPoint{11, 11}}})
        {
            QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
            QApplication::sendEvent(&window, &event);
        }
        pressKey(window, Qt::Key_Return);
        EXPECT_EQ(window.image().size(), QSize(40, 40)) << "1×1 的框也裁了：最小边长那道守卫没起作用";
    }

    /**
     * @brief 钉住动图不能裁剪：菜单项灰掉并写明出路，绕过菜单直接开也不进（与「标注」同一条口径）
     */
    TEST_F(PinWindowFixture, AnimatedPinsDoNotOfferCropping)
    {
        const auto gifPath = PinTestAssets::writeTwoFrameGif(std::filesystem::temp_directory_path() / "GyanisScribe-PinCrop-anim.gif");
        ASSERT_FALSE(gifPath.isEmpty()) << "素材没落到临时文件上";

        auto &window = makeWindow();
        window.setAnimatedSource(gifPath);
        ASSERT_TRUE(window.isAnimated());

        QMenu *menu = window.buildContextMenu();
        auto  *crop = findMenuAction(*menu, QString::fromUtf8("裁剪"));
        ASSERT_NE(crop, nullptr) << "右键菜单里没有「裁剪」这一项";
        EXPECT_FALSE(crop->isEnabled()) << "动图的「裁剪」该灰掉：裁完会被下一帧盖回原尺寸";
        EXPECT_FALSE(crop->toolTip().isEmpty()) << "灰掉也要写明出路，不把「点了没反应」留给人猜";
        delete menu;

        window.startCropping();
        EXPECT_FALSE(window.isCropping()) << "绕过菜单直接开也进了裁剪";
    }

    /**
     * @brief 钉住「自定义尺寸」：按宽或按高设精确尺寸、保持长宽比、越界夹在缩放区间里
     * @details 只查菜单项在不在、不点它：点了会弹输入对话框（模态），用例会挂在那儿——
     *          与背景色那条「不点自定义…」同一套纪律。40×40 的方图：120 宽 → 3.0 倍、窗口 120×120。
     */
    TEST_F(PinWindowFixture, CustomSizeSetsAnExactWidthAndKeepsTheRatio)
    {
        auto  &window = makeWindow();
        QMenu *menu   = window.buildContextMenu();
        auto  *exact  = findMenuAction(*menu, QString::fromUtf8("自定义尺寸…"));
        ASSERT_NE(exact, nullptr) << "右键菜单里没有「自定义尺寸…」这一项";
        delete menu;

        window.setExactSize(QSize{120, 0});
        EXPECT_TRUE(nearEqual(window.scale(), 3.0, kScaleTolerance)) << "按宽设的精确值没落到缩放上";
        EXPECT_EQ(window.size(), QSize(120, 120)) << "窗口没跟着缩放到指定的显示尺寸";

        window.setExactSize(QSize{0, 80});
        EXPECT_TRUE(nearEqual(window.scale(), 2.0, kScaleTolerance)) << "宽没给时该按高算";

        const auto before = window.scale();
        window.setExactSize(QSize{-5, -5});
        EXPECT_TRUE(nearEqual(window.scale(), before, kScaleTolerance)) << "两维都没给时不该动";

        window.setExactSize(QSize{100000, 0});
        EXPECT_TRUE(nearEqual(window.scale(), 20.0, kScaleTolerance)) << "超界的精确值该夹在缩放上限上（夹不住就是第二套坐标口径）";
    }

    /**
     * @brief 新贴图默认带窗口阴影：首次几何就按 kShadowMargin 留边，关掉/再开都能回到正确尺寸
     */
    TEST_F(PinWindowFixture, NewPinsDefaultToShadow)
    {
        auto &window = makeWindowWithDefaultShadow(makeImage());

        EXPECT_TRUE(window.shadowEnabled()) << "新贴图默认没开窗口阴影，会和桌面融在一起";
        EXPECT_EQ(window.size(), QSize(kImageEdge + 2 * Core::kShadowMargin, kImageEdge + 2 * Core::kShadowMargin))
            << "默认阴影没有给窗口留出每边的投影带";

        window.setShadowEnabled(false);
        EXPECT_EQ(window.size(), QSize(kImageEdge, kImageEdge)) << "关掉阴影后没有回到内容大小";

        window.setShadowEnabled(true);
        EXPECT_TRUE(window.shadowEnabled());
        EXPECT_EQ(window.size(), QSize(kImageEdge + 2 * Core::kShadowMargin, kImageEdge + 2 * Core::kShadowMargin));
    }

    /**
     * @brief 钉住新默认外观：阴影留边必须透出桌面，内容四周是一圈 1px 主色细边
     * @details 之前窗口不透明，阴影留边露的是窗口底色，贴到浅色桌面上就是一圈白边。
     *          判据同时看窗口属性与渲染像素：留边外缘 alpha 为 0，内容左缘是主色。
     */
    TEST_F(PinWindowFixture, DefaultPinPaintsAThinAccentEdgeOverATransparentShadow)
    {
        auto &window = makeWindowWithDefaultShadow(makeQuadImage());
        EXPECT_TRUE(window.testAttribute(Qt::WA_TranslucentBackground)) << "窗口不透明时阴影留边会变成白边";

        ASSERT_EQ(window.size(), QSize(40 + 2 * Core::kShadowMargin, 40 + 2 * Core::kShadowMargin));
        QImage canvas{window.size(), QImage::Format_ARGB32};
        canvas.fill(Qt::transparent);
        window.render(&canvas);

        const int margin = Core::kShadowMargin;
        EXPECT_EQ(canvas.pixelColor(margin, margin + 20), Gui::kAccentColor) << "内容四周没有常驻的 1px 主色细边";
        EXPECT_EQ(canvas.pixelColor(0, margin + 20).alpha(), 0) << "阴影带外侧仍是兜底窗口底色";
    }

    /**
     * @brief 钉住窗口阴影：窗口比内容每边大一圈、内容居中不动、投影贴着内容一圈圈淡出去
     * @details 判据取渲染出来的像素（render 而不是 grab，见翻转那条的说明）。40×40 的四色块：
     *          留边 8 之后窗口 56×56，色块探点整体偏移 8；(6,28) 是贴内容最深的一圈、
     *          (2,28) 是更外更淡的一圈——两处的深浅差就是「有投影」这个事实。
     */
    TEST_F(PinWindowFixture, ShadowPadsTheWindowAndPaintsAGradedHalo)
    {
        auto &window = makeWindow(makeQuadImage());

        window.setShadowEnabled(true);
        EXPECT_TRUE(window.shadowEnabled());
        EXPECT_EQ(window.size(), QSize(40 + 2 * Core::kShadowMargin, 40 + 2 * Core::kShadowMargin)) << "窗口没比内容每边大一圈";

        QImage canvas{window.size(), QImage::Format_ARGB32};
        canvas.fill(Qt::transparent);
        window.render(&canvas);

        // 内容在窗口里居中：留边出现之后四个色块的相对位置与颜色都不变
        EXPECT_EQ(canvas.pixelColor(Core::kShadowMargin + 10, Core::kShadowMargin + 10), QColor(255, 0, 0)) << "留边把内容挤偏了";
        EXPECT_EQ(canvas.pixelColor(Core::kShadowMargin + 30, Core::kShadowMargin + 10), QColor(0, 255, 0));

        // 带子里有投影：贴内容那一圈比更外的一圈 alpha 高（窗口透明后，阴影看的是不透明度）
        const auto near = canvas.pixelColor(Core::kShadowMargin - 2, Core::kShadowMargin + 20).alpha();
        const auto far  = canvas.pixelColor(2, Core::kShadowMargin + 20).alpha();
        EXPECT_GT(near, far) << "带子里没有「贴内容深、往外淡」的投影";

        window.setShadowEnabled(false);
        EXPECT_EQ(window.size(), QSize(40, 40)) << "关掉之后窗口没回到内容大小";
    }

    /**
     * @brief 钉住「窗口阴影」菜单项：勾选态就是当前读数，点一下即开即关
     */
    TEST_F(PinWindowFixture, ShadowMenuToggleFlipsTheState)
    {
        auto  &window = makeWindow();
        QMenu *menu   = window.buildContextMenu();
        auto  *shadow = findMenuAction(*menu, QString::fromUtf8("窗口阴影"));
        ASSERT_NE(shadow, nullptr) << "右键菜单里没有「窗口阴影」这一项";
        EXPECT_FALSE(shadow->isChecked()) << "用例窗口先关了阴影，菜单初始应未勾选";
        shadow->trigger();
        EXPECT_TRUE(window.shadowEnabled()) << "点了菜单没开";
        EXPECT_TRUE(shadow->isChecked());

        shadow->trigger();
        EXPECT_FALSE(window.shadowEnabled()) << "再点一次没关";
        EXPECT_FALSE(shadow->isChecked());
        delete menu;
    }

    /**
     * @brief 钉住右键「销毁该贴图」报销的是销毁，不是关闭
     * @details 两条路只差在管理器要不要把那份像素抄进可恢复的册子，所以判据落在信号上：
     *          同时报关闭就等于销毁过了还能按回来，那一档的区分当场作废。
     */
    TEST_F(PinWindowFixture, DestroyMenuItemReportsDestructionNotClosure)
    {
        auto &window       = makeWindow();
        int   closures     = 0;
        int   destructions = 0;
        ASSERT_TRUE(QObject::connect(&window, &Gui::PinWindow::closedByUser, [&closures] { ++closures; }));
        ASSERT_TRUE(QObject::connect(&window, &Gui::PinWindow::destroyRequested, [&destructions] { ++destructions; }));

        auto *menu   = window.buildContextMenu();
        auto *action = findMenuAction(*menu, QString::fromUtf8("销毁该贴图"));
        ASSERT_NE(action, nullptr) << "右键菜单里没有「销毁该贴图」这一项";
        action->trigger();
        delete menu;

        EXPECT_EQ(destructions, 1) << "点一下该报一次销毁";
        EXPECT_EQ(closures, 0) << "销毁不该同时被当成关闭：那样它又会进那份可恢复的册子";
    }

    /**
     * @brief 钉住按住贴图四边那一条带子拖就能改大小：落在手柄小方块之外也算
     * @details 那八枚手柄只有 10 格，对着 40 格的小图基本按不中；判据取「拖完确实大了」而不是
     *          「起笔认成了哪一档」，因为读者要的是这一条边能不能拖得动。
     */
    TEST_F(PinWindowFixture, EdgeBandDragScalesThePin)
    {
        auto &window = makeWindow();
        window.move(QPoint{100, 100});
        const auto before = window.size();

        // 右边带里、八枚手柄之外的那一格：右边那枚手柄只盖住纵向中线 ±5，这一格往下错开八格
        const QPointF pressLocal{static_cast<double>(before.width()) - 2.0, static_cast<double>(before.height()) / 2.0 + 8.0};
        const QPoint  pressGlobal{window.pos() + pressLocal.toPoint()};
        QMouseEvent   press{QEvent::MouseButtonPress, pressLocal, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);

        const QPointF draggedLocal{pressLocal.x() + 20.0, pressLocal.y()};
        const QPoint  draggedGlobal{window.pos() + draggedLocal.toPoint()};
        QMouseEvent   drag{QEvent::MouseMove, draggedLocal, draggedGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drag);
        QMouseEvent release{QEvent::MouseButtonRelease, draggedLocal, draggedGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &release);

        EXPECT_GT(window.width(), before.width()) << "按住右边往外拖该把这一张放大，而不是把它整张挪走";
    }

    /**
     * @brief 钉住悬停在四边带子上给出对应的改大小光标：边给双向箭头、角给对角箭头
     * @details 落点都挑在手柄小方块之外，测的是边带这一档；三个方向各一条，是因为把八档映成
     *          一种形状（例如一律给 SizeHor）也照样「有光标变化」，只断一条认不出来。
     */
    TEST_F(PinWindowFixture, EdgeBandHoverSetsTheResizeCursorForThatEdge)
    {
        auto &window = makeWindow();
        window.move(QPoint{100, 100});

        const auto hoverAt = [&window](const QPointF &local)
        {
            const QPoint global{window.pos() + local.toPoint()};
            QMouseEvent  hover{QEvent::MouseMove, local, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
            QApplication::sendEvent(&window, &hover);
        };

        hoverAt(QPointF{38.0, 32.0});
        EXPECT_EQ(window.cursor().shape(), Qt::SizeHorCursor) << "右边带上的光标该说要左右改大小";

        hoverAt(QPointF{30.0, 2.0});
        EXPECT_EQ(window.cursor().shape(), Qt::SizeVerCursor) << "上边带上的光标该说要上下改大小";

        hoverAt(QPointF{2.0, 34.0});
        EXPECT_EQ(window.cursor().shape(), Qt::SizeBDiagCursor) << "左下角上的光标该说斜着改大小";
    }

    /**
     * @brief 钉住贴图中央的悬停不换成改大小光标
     * @details 上面那条只断「边上变了」，把带子放到无限大照样过；这一条从反面对着同一处，
     *          中间那一块还得是「拖着走」的落点。
     */
    TEST_F(PinWindowFixture, InteriorHoverKeepsTheArrowCursor)
    {
        auto &window = makeWindow();
        window.move(QPoint{100, 100});

        const QPointF center{20.0, 20.0};
        const QPoint  centerGlobal{window.pos() + center.toPoint()};
        QMouseEvent   hover{QEvent::MouseMove, center, centerGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &hover);

        EXPECT_EQ(window.cursor().shape(), Qt::ArrowCursor) << "贴图中间的光标不该被改大小抢走";
    }

    /**
     * @brief 钉住拖边改大小时对面那条边钉在原地：拖右边长出去的是左边在退
     * @details 尺寸重算原本按「中心不动」来摆，边上拖就会整张漂；这一条把「对面那条线不动」钉住。
     *          两条断言配着用：只看左边没动，什么都不做的实现也能过。
     */
    TEST_F(PinWindowFixture, EdgeDragAnchorsTheOppositeEdge)
    {
        auto &window = makeWindow();
        window.move(QPoint{100, 100});
        const auto before = QRect(window.pos(), window.size());

        const QPointF pressLocal{38.0, 32.0};
        const QPoint  pressGlobal{window.pos() + pressLocal.toPoint()};
        QMouseEvent   press{QEvent::MouseButtonPress, pressLocal, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);

        const QPointF draggedLocal{58.0, 32.0};
        const QPoint  draggedGlobal{window.pos() + draggedLocal.toPoint()};
        QMouseEvent   drag{QEvent::MouseMove, draggedLocal, draggedGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drag);

        const auto after = QRect(window.pos(), window.size());
        EXPECT_EQ(after.left(), before.left()) << "拖的是右边：左边那条线该钉在原地，不该跟着往外退";
        EXPECT_GT(after.width(), before.width()) << "这一拖得真的把尺寸改大了，否则上面那条「没动」不带信息";
    }

    /**
     * @brief 钉住右键「批量保存」属于多选集：单张时不给这一项，多选里点一下报的是整组意图
     * @details 单张本来就有「保存」，再摆一项就是重复；多选里窗口不知道兄弟是谁，
     *          所以判据落在信号上而不是「存了几份文件」——后者由管理器的用例看。
     */
    TEST_F(PinWindowFixture, BatchSaveMenuItemBelongsToTheMultiSelection)
    {
        // 按前缀找：张数长在文案里，单张那一档要是漏出来会写成「批量保存（0 张）」这类，exact 匹配反而认不出
        const auto findBatch = [](QMenu &menu) -> QAction *
        {
            for (auto *action: menu.actions())
            {
                if (action->text().startsWith(QString::fromUtf8("批量保存")))
                {
                    return action;
                }
            }
            return nullptr;
        };

        auto                  &window = makeWindow();
        std::unique_ptr<QMenu> singleMenu{window.buildContextMenu()};
        EXPECT_EQ(findBatch(*singleMenu), nullptr) << "没进多选集就不该有整组那一项（单张有「保存」就够）";

        int fires = 0;
        ASSERT_TRUE(QObject::connect(&window, &Gui::PinWindow::batchSaveRequested, [&fires] { ++fires; }));
        window.setSelected(true);
        window.setSelectionCount(2);
        const std::unique_ptr<QMenu> groupMenu{window.buildContextMenu()};
        auto                        *action = findBatch(*groupMenu);
        ASSERT_NE(action, nullptr) << "多选里右键菜单少了「批量保存」这一项";
        EXPECT_EQ(action->text(), QString::fromUtf8("批量保存（2 张）")) << "那一项要把整组的张数写在名字上";
        action->trigger();

        EXPECT_EQ(fires, 1) << "点一下该报一次整组保存的意图，存几张归管理器算";
    }

    /**
     * @brief 钉住拖缩略图的边是给那枚方块定大小，不碰用户调好的缩放
     * @details 旧口径是「缩略图不吃边带」（方块只有 48 格，怕四边一带就没处挪它）；这一档把方块本身做成可定大小的，
     *          于是边上拖改的是方块边长。两条断言配着用：方块长大了还不够——若实现顺手去改 m_scale，
     *          退出缩略图时用户那张图的倍率就被偷偷换掉了。
     */
    TEST_F(PinWindowFixture, ThumbnailEdgeDragSizesTheSquareAndLeavesTheZoomAlone)
    {
        auto &window = makeWindow();
        window.setScale(3.0);
        window.setThumbnailMode(true);
        window.move(QPoint{100, 100});
        const auto before      = QRect(window.pos(), window.size());
        const auto scaleBefore = window.scale();

        // 右边带里、那枚手柄之外的一格：48 格的方块，右边手柄只盖住纵向中线 ±5
        const QPointF pressLocal{44.0, 36.0};
        const QPoint  pressGlobal{window.pos() + pressLocal.toPoint()};
        QMouseEvent   press{QEvent::MouseButtonPress, pressLocal, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);

        const QPointF draggedLocal{64.0, 36.0};
        const QPoint  draggedGlobal{window.pos() + draggedLocal.toPoint()};
        QMouseEvent   drag{QEvent::MouseMove, draggedLocal, draggedGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drag);

        EXPECT_GT(window.width(), before.width()) << "拖缩略图的边该把方块放大，而不是整块挪走";
        EXPECT_TRUE(window.isThumbnailMode()) << "定大小不该把方块弹回原样";
        EXPECT_NEAR(window.scale(), scaleBefore, kScaleTolerance) << "方块的大小与那张图的倍率是两件事：这一拖不该动缩放";

        window.setThumbnailMode(false);
        EXPECT_NEAR(window.scale(), scaleBefore, kScaleTolerance) << "退出缩略图后回到的是用户自己调好的那 3 倍";
    }

    /**
     * @brief 钉住缩略图方块中间那一片还是平移的落点
     * @details 边上给的是定大小，中间没人抢：那枚方块的本职是「先让开地方」，挪不动它这一档就没用了。
     */
    TEST_F(PinWindowFixture, ThumbnailInteriorDragStillPans)
    {
        auto &window = makeWindow();
        window.setThumbnailMode(true);
        window.move(QPoint{100, 100});

        const QPointF pressLocal{24.0, 24.0};
        const QPoint  pressGlobal{window.pos() + pressLocal.toPoint()};
        QMouseEvent   press{QEvent::MouseButtonPress, pressLocal, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);

        const QPointF draggedLocal{44.0, 44.0};
        const QPoint  draggedGlobal{window.pos() + draggedLocal.toPoint()};
        QMouseEvent   drag{QEvent::MouseMove, draggedLocal, draggedGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drag);

        const QPoint panned(120, 120);
        EXPECT_EQ(window.pos(), panned) << "方块中间那一按一拖该是整块挪走";
        EXPECT_EQ(window.width(), 48) << "从中间拖不该顺手改了方块的大小";
    }

    /**
     * @brief 钉住缩略图边长的取值范围：越界夹住而不是照收
     * @details 上限防的是「让地方的方块盖住半屏」，下限防的是小得认不出上面是什么；
     *          两个方向都夹不住的话，一次误拖就把这一档变成另一种东西。
     */
    TEST_F(PinWindowFixture, ThumbnailEdgeClampsToItsRange)
    {
        auto &window = makeWindow();
        window.setThumbnailMode(true);

        window.setThumbnailEdge(1000.0);
        EXPECT_NEAR(window.thumbnailEdge(), 240.0, kScaleTolerance) << "上限没夹住：一枚盖住半屏的『缩略图』不叫让地方";

        window.setThumbnailEdge(5.0);
        EXPECT_NEAR(window.thumbnailEdge(), 24.0, kScaleTolerance) << "下限没夹住：小到这步就只剩一个点，谁也点不着它";

        window.setThumbnailEdge(96.0);
        EXPECT_EQ(window.width(), 96) << "合法值该当场落到窗口尺寸上";
    }

    /**
     * @brief 钉住方块的大小留着用：退出再缩起来还是那一档
     * @details 用户给它定的大小是「这一张摆多大地方」的选择，跟着这张贴图走；
     *          每次缩回去都从 48 重新开始的话，每一次都得重拖一遍。
     */
    TEST_F(PinWindowFixture, ThumbnailEdgeSurvivesToggling)
    {
        auto &window = makeWindow();
        window.setThumbnailEdge(120.0);
        EXPECT_EQ(window.width(), 40) << "没缩起来的时候这一格不该改窗口大小";

        window.setThumbnailMode(true);
        EXPECT_EQ(window.width(), 120) << "缩起来用的是用户定过的那档边长";

        window.setThumbnailMode(false);
        window.setThumbnailMode(true);
        EXPECT_EQ(window.width(), 120) << "弹回原样再缩起来，方块的大小不该掉回默认的 48";
    }

    /**
     * @brief 钉住两档棋盘只垫在图透明的地方，不透明的地方还是图本身
     * @details 探针用一张左半实色红、右半全透明的 40×40：棋盘该出现在右半，而且两色各要出现一次
     *          （画成一整块实心是最省事的坏法，光看「有东西垫着」认不出来），左半该仍是那张图的红——
     *          一条判据同时钉住「画在图之前」与「没盖住图」。默认档按「不是棋盘的两色之一」判，
     *          不写死成全透明：窗口背景由 Qt 填什么，不是这一档的承诺。
     */
    TEST_F(PinWindowFixture, TransparentBackdropCheckersPaintOnlyWhereTheImageIsTransparent)
    {
        QImage image{QSize{40, 40}, QImage::Format_ARGB32};
        image.fill(Qt::transparent);
        for (int y = 0; y < 40; ++y)
        {
            for (int x = 0; x < 20; ++x)
            {
                image.setPixelColor(x, y, QColor(255, 0, 0));
            }
        }
        auto &window = makeWindow(image);

        const auto painted = [&window]
        {
            QImage canvas{window.size(), QImage::Format_ARGB32};
            canvas.fill(Qt::transparent);
            window.render(&canvas);
            return canvas;
        };

        const QColor darkFirst{56, 56, 56};
        const QColor darkSecond{88, 88, 88};

        // 默认档：透明那半边没垫棋盘色
        const QColor before = painted().pixelColor(24, 4);
        EXPECT_TRUE(before != darkFirst && before != darkSecond) << "没开棋盘档时透明区就被画上了棋盘色";

        window.setTransparentBackdrop(Core::TransparentBackdrop::DarkChecker);
        const QImage dark = painted();
        EXPECT_EQ(dark.pixelColor(10, 10), QColor(255, 0, 0)) << "棋盘盖住了图上本来不透明的那一块";
        // 贴片 16 见方、一格 8 像素：(24,4) 与 (32,4) 落在贴片里两个不同的格上
        const QColor atFirstCell  = dark.pixelColor(24, 4);
        const QColor atSecondCell = dark.pixelColor(32, 4);
        EXPECT_TRUE(atFirstCell == darkFirst || atFirstCell == darkSecond) << "深色档画的不是棋盘那两色之一";
        EXPECT_NE(atFirstCell, atSecondCell) << "相邻两格同色：画成了一整块实心，不是棋盘";

        const QColor lightFirst{255, 255, 255};
        const QColor lightSecond{204, 204, 204};
        window.setTransparentBackdrop(Core::TransparentBackdrop::LightChecker);
        const QImage light         = painted();
        const QColor atLightFirst  = light.pixelColor(24, 4);
        const QColor atLightSecond = light.pixelColor(32, 4);
        EXPECT_TRUE(atLightFirst == lightFirst || atLightFirst == lightSecond) << "亮色档画的不是亮色棋盘那两色之一";
        EXPECT_NE(atLightFirst, atLightSecond) << "亮色档也只画了一整块实心";
        EXPECT_NE(atLightFirst, atFirstCell) << "深浅两档撞成同一色，那一档等于白给";
    }

    /**
     * @brief 钉住「桌面透出」这一档画的是透明内容像素，默认档仍垫主题底色
     * @details 窗口为阴影统一改成了逐像素合成；这一档现在只决定内容里没图、没白板/棋盘的地方
     *          透出桌面还是垫主题底色。无头环境验不了桌面像素，只验渲染结果的 alpha。
     */
    TEST_F(PinWindowFixture, SeeThroughModeDrivesTransparentPixelComposition)
    {
        auto &window = makeWindow(makeHalfTransparentImage());
        EXPECT_EQ(window.transparentBackdrop(), Core::TransparentBackdrop::ThemeBase) << "起点该是「跟随窗口底色」";
        EXPECT_TRUE(window.testAttribute(Qt::WA_TranslucentBackground)) << "阴影要求窗口始终逐像素合成";

        const auto pixelAt = [&window](int x, int y)
        {
            QImage canvas{window.size(), QImage::Format_ARGB32};
            canvas.fill(Qt::transparent);
            window.render(&canvas);
            return canvas.pixelColor(x, y);
        };

        EXPECT_EQ(pixelAt(30, 10), window.palette().color(QPalette::Window)) << "默认档透明像素该垫主题底色";

        window.setTransparentBackdrop(Core::TransparentBackdrop::SeeThrough);
        EXPECT_EQ(pixelAt(30, 10).alpha(), 0) << "切到桌面透出，透明像素还是不透明";

        window.setTransparentBackdrop(Core::TransparentBackdrop::ThemeBase);
        EXPECT_EQ(pixelAt(30, 10), window.palette().color(QPalette::Window)) << "退回默认档之后没有垫回主题底色";
    }

    /**
     * @brief 钉住右键「透明区」四档各一条、按下的那条就是当前档，点一条就换档
     * @details 一枚菜单项说不清现在垫的是什么，按下态就是读数；四档少一条就意味着某一档在界面上到不了。
     */
    TEST_F(PinWindowFixture, TransparentBackdropSubmenuChecksAndSwitches)
    {
        auto &window = makeWindow();

        const std::unique_ptr<QMenu> menu{window.buildContextMenu()};
        QMenu                       *backdropMenu = nullptr;
        for (QAction *action: menu->actions())
        {
            if (action->menu() != nullptr && action->text() == QString::fromUtf8("透明区"))
            {
                backdropMenu = action->menu();
            }
        }
        ASSERT_NE(backdropMenu, nullptr) << "右键里没有「透明区」这一格";

        const auto entries = backdropMenu->actions();
        ASSERT_EQ(entries.size(), 4) << "透明区该有四档，多一档少一档都不算对上";
        int checkedCount{};
        for (QAction *action: entries)
        {
            if (action->isChecked())
            {
                ++checkedCount;
            }
            EXPECT_FALSE(action->toolTip().isEmpty()) << "有一档没写它是干什么的";
        }
        EXPECT_EQ(checkedCount, 1) << "起点该恰好一条按下";

        for (QAction *action: entries)
        {
            if (action->text() == QString::fromUtf8("深色棋盘"))
            {
                action->trigger();
                break;
            }
        }
        EXPECT_EQ(window.transparentBackdrop(), Core::TransparentBackdrop::DarkChecker) << "点「深色棋盘」没换档";

        const std::unique_ptr<QMenu> reopened{window.buildContextMenu()};
        QMenu                       *again = nullptr;
        for (QAction *action: reopened->actions())
        {
            if (action->menu() != nullptr && action->text() == QString::fromUtf8("透明区"))
            {
                again = action->menu();
            }
        }
        ASSERT_NE(again, nullptr);
        int reopenedChecked{};
        for (QAction *action: again->actions())
        {
            if (action->isChecked())
            {
                ++reopenedChecked;
            }
        }
        EXPECT_EQ(reopenedChecked, 1) << "换档之后菜单上的按下态没跟着走";
    }


    /**
     * @brief 钉住 `F5` 每一下都要一次重抓请求，按住不放（自动重复）时连着报
     * @details 长按持续刷新靠的就是键盘自动重复：每重复一下＝一次真重抓，松手定在最后那一帧。
     *          判据自己造 repeat 标志的那几条事件，不赌这台机器的按键重复设置。
     */
    TEST_F(PinWindowFixture, F5AsksForOneRefreshAndKeepsAskingWhileHeld)
    {
        auto &window = makeWindow();
        auto  asks   = 0;
        QObject::connect(&window, &Gui::PinWindow::refreshRequested, [&asks] { ++asks; });

        pressKey(window, Qt::Key_F5);
        EXPECT_EQ(asks, 1) << "按一下没要到重抓";

        for (auto attempt = 0; attempt < 2; ++attempt)
        {
            QKeyEvent repeated{QEvent::KeyPress, Qt::Key_F5, Qt::NoModifier, QString{}, true};
            QApplication::sendEvent(&window, &repeated);
        }
        EXPECT_EQ(asks, 3) << "自动重复那几下没当成刷新：长按就刷不出实时画面";

        pressKey(window, Qt::Key_F5, Qt::ControlModifier);
        EXPECT_EQ(asks, 3) << "带修饰键的 F5 不该抢这一条";
    }

    /**
     * @brief 钉住旋转时「图本身那块矩形」不跟着外接框一起变大
     * @details 刷新抓的是图此刻盖住的屏幕。拿旋转后的外接框去抓，斜着的一张会把左右邻居的像素
     *          一起框进这张图里；中心不动那条规矩则由窗口自己保证。
     */
    TEST_F(PinWindowFixture, ImageGlobalRectStaysTheImageAreaWhenRotated)
    {
        QImage image{QSize{60, 30}, QImage::Format_ARGB32};
        image.fill(QColor{10, 200, 30});
        image.setDevicePixelRatio(1.0);
        const QSize imageArea{60, 30}; // 宏里的花括号会被逗号拆开，期望值先落一个名字
        auto       &window = makeWindow(image);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();

        const QRect unrotated = window.imageGlobalRect();
        EXPECT_EQ(unrotated.size(), imageArea) << "没旋转时重抓的矩形就是图本身那块";
        EXPECT_EQ(unrotated, window.globalRect()) << "没旋转时两个矩形该重合：投影留边与外接框都不该算进来";

        window.setRotationDegrees(90.0);
        const QRect turned = window.imageGlobalRect();
        EXPECT_EQ(turned.size(), imageArea) << "转 90 度后还照外接框抓：那块里一半是别人的屏幕";
        EXPECT_EQ(turned.center(), window.globalRect().center()) << "旋转后图本身那块还该以窗口为中心";

        window.setRotationDegrees(30.0);
        const QRect tilted = window.imageGlobalRect();
        EXPECT_EQ(tilted.size(), imageArea);
        // QRect 没有 area()：面积按宽高现乘，判据是「斜着时窗口的外接框确实比图本身大一块」
        EXPECT_GT(window.globalRect().width() * window.globalRect().height(), tilted.width() * tilted.height()) << "斜着时外接框比图本身大，两者混用就说明取错了那块";
    }

    /**
     * @brief 钉住「暂时藏起来抓屏」只碰可见性，不碰「收起」那本账
     * @details 收着的那一张（整桌收起、或在别的组）不该因为刷一次就被摆回桌面——
     *          那是程序替用户改了他刻意选的状态；反过来，摆在桌上的那张抓完必须摆回来。
     */
    TEST_F(PinWindowFixture, TemporarilyHiddenLeavesConcealedPinsConcealed)
    {
        auto &window = makeWindow();
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        ASSERT_TRUE(window.isVisible()) << "前提不对：这张该在桌上";

        window.setTemporarilyHidden(true);
        EXPECT_FALSE(window.isVisible()) << "抓屏那一刻没把它拿走：抓回来的会是贴图的自己";
        window.setTemporarilyHidden(false);
        EXPECT_TRUE(window.isVisible()) << "摆回那一步没做事：一次刷新就把一张图从桌上弄丢了";

        window.setConcealed(true);
        ASSERT_FALSE(window.isVisible()) << "前提不对：收起那一档该让它从桌上消失";
        window.setTemporarilyHidden(true);
        window.setTemporarilyHidden(false);
        EXPECT_FALSE(window.isVisible()) << "刷新把用户刻意收起的贴图摆回了桌面";
    }

    /**
     * @brief 钉住改置顶标志不会把收着的贴图摆回桌面
     * @details 改窗口标志要重新映射才生效，但只有原本在桌上的窗口才该重新 show；
     *          收起的那一张（整桌收起或在别的组）只该换标志，显隐等下一次重算。
     */
    TEST_F(PinWindowFixture, AlwaysOnTopKeepsConcealedPinsConcealed)
    {
        auto &window = makeWindow();
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        ASSERT_TRUE(window.isVisible()) << "前提不对：这张该在桌上";

        window.setConcealed(true);
        ASSERT_FALSE(window.isVisible()) << "前提不对：收起那一档该让它从桌上消失";

        window.setAlwaysOnTop(false);
        EXPECT_FALSE(window.isAlwaysOnTop()) << "置顶开关没落进状态";
        EXPECT_FALSE(window.isVisible()) << "改置顶标志把收着的贴图摆回了桌面";

        window.setAlwaysOnTop(true);
        EXPECT_TRUE(window.isAlwaysOnTop()) << "再改回置顶时状态没落进去";
        EXPECT_FALSE(window.isVisible()) << "再改回置顶又把收着的贴图摆了出来";
    }

    /**
     * @brief 钉住「在设置页换过一颗键」之后贴图窗跟着换，旧那颗当场让位
     * @details 默认那颗由「H/V/G/I/T/R 各管哪一档」那几条判据钉着，这一条钉的是分派读的是
     *          Gui/Controls/AppShortcuts.h 那份清册而不是写死的字母：灰度换成 K 之后按 G 不动、按 K 翻得动。
     *          两处缺一个就是「设置改了没反应」或「按屏幕上写的键没反应」。
     */
    TEST_F(PinWindowFixture, ReboundPinKeysMoveToTheNewLetter)
    {
        ASSERT_TRUE(settings().setValue(GyanisScribe::Gui::appShortcutKey("Pin/Gray").toStdString(), QStringLiteral("K")).has_value()) << "写入失败";
        auto &window = makeWindow();

        pressKey(window, Qt::Key_G);
        EXPECT_FALSE(window.grayscale()) << "换走之后 G 还管灰度，同一件事就有了两个入口";

        pressKey(window, Qt::Key_K);
        EXPECT_TRUE(window.grayscale()) << "K 没接住灰度这一档";
    }

    /**
     * @brief 钉住「转正」换字母后，Shift 那个反向挡跟着搬，而带 Ctrl 的那一下仍不归这一档
     * @details 反向不是另一颗键，而是同一颗键多按一个 Shift：换走正向挡时反向挡必须一起搬过去，
     *          否则用户只改成了一半。「带 Ctrl 不认」这条在默认字母上已有判据，这里换到新字母上再钉一次。
     */
    TEST_F(PinWindowFixture, ReboundRotateKeyCarriesItsReverse)
    {
        ASSERT_TRUE(settings().setValue(GyanisScribe::Gui::appShortcutKey("Pin/Rotate").toStdString(), QStringLiteral("J")).has_value()) << "写入失败";
        auto &window = makeWindow();

        pressKey(window, Qt::Key_R);
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 0.0, kDegreesTolerance)) << "旧那颗 R 还在转角";

        pressKey(window, Qt::Key_J);
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 90.0, kDegreesTolerance)) << "J 没接住转正这一挡";

        pressKey(window, Qt::Key_J, Qt::ShiftModifier);
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 0.0, kDegreesTolerance)) << "反向挡没跟着搬：Shift 那一下仍归旧字母";

        pressKey(window, Qt::Key_J, Qt::ControlModifier);
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 0.0, kDegreesTolerance)) << "带 Ctrl 的那一下该交回系统，不该转角";
    }

    /**
     * @brief 钉住「吸附距离」那一格接到按住 `Shift` 的参照对齐上
     * @details 参照摆在「再往外三格」：默认 12 格吸得上，拨成 2 格就该吸不到，拨到 24 格时摆在二十格外也够得着。
     *          这条钉的是设置接到拖动那一路；容差本身的语义归 TestPinTransform 的纯函数判据。
     */
    TEST_F(PinWindowFixture, EdgeSnapDistanceSettingMovesTheAlignmentGrip)
    {
        auto        &window = makeWindow();
        const QPoint freeTarget{140, 120};
        const QRect  dragged{freeTarget, window.size()};

        const auto dragTo = [&window](const QRect &candidate)
        {
            window.setSnapCandidateProvider([candidate] { return std::vector<QRect>{candidate}; });
            window.move(QPoint{100, 100});
            QMouseEvent press{QEvent::MouseButtonPress, QPointF{20.0, 20.0}, QPoint{120, 120}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
            QApplication::sendEvent(&window, &press);
            QMouseEvent drag{QEvent::MouseMove, QPointF{60.0, 40.0}, QPoint{160, 140}, Qt::LeftButton, Qt::LeftButton, Qt::ShiftModifier};
            QApplication::sendEvent(&window, &drag);
        };

        dragTo(QRect{dragged.right() + 3, 900, 1, 1});
        ASSERT_EQ(window.pos(), freeTarget + QPoint(3, 0)) << "默认那一档该吸到参照上";

        ASSERT_TRUE(static_cast<bool>(settings().setValue(Core::kPinEdgeSnapDistance, 2))) << "写入失败";
        dragTo(QRect{dragged.right() + 3, 900, 1, 1});
        EXPECT_EQ(window.pos(), freeTarget) << "吸附距离那一格没接到拖动这条路上：容差收到两格时差三格不该吸";

        ASSERT_TRUE(static_cast<bool>(settings().setValue(Core::kPinEdgeSnapDistance, 24))) << "写入失败";
        dragTo(QRect{dragged.right() + 20, 900, 1, 1});
        EXPECT_EQ(window.pos(), freeTarget + QPoint(20, 0)) << "把距离调到二十四格，同一落点该吸得更远";
    }

    /**
     * @brief 钉住「不许拖边改大小」关掉的是改尺寸的落点，同一落点转成整张平移
     * @details 手柄与边带的命中、悬停光标与按下分派都在 `resizeHandleAt` 一处收口：只改按下那一头，
     *          光标会说「能改大小」而点下去只是拖着走，那种半接上的形状最难查。
     *          平移与位置这条一路照常，滚轮缩放与右键那几档不受这一格影响。
     */
    TEST_F(PinWindowFixture, FrameResizeSwitchTurnsTheEdgeGripIntoPanning)
    {
        auto &window = makeWindow();
        window.move(300, 300);

        const auto dragFromRightEdge = [&window](const qreal span)
        {
            const QPointF onEdge{static_cast<qreal>(window.width() - 1), static_cast<qreal>(window.height() / 2)};
            const QPoint  global{window.pos() + onEdge.toPoint()};
            QMouseEvent   press{QEvent::MouseButtonPress, onEdge, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
            QApplication::sendEvent(&window, &press);
            const QPointF moved = onEdge + QPointF{span, 0.0};
            QMouseEvent   drag{QEvent::MouseMove, moved, global + QPoint{static_cast<int>(span), 0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
            QApplication::sendEvent(&window, &drag);
            QMouseEvent release{QEvent::MouseButtonRelease, moved, global + QPoint{static_cast<int>(span), 0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
            QApplication::sendEvent(&window, &release);
        };

        const auto startSize = window.size();
        dragFromRightEdge(24.0);
        EXPECT_GT(window.width(), startSize.width()) << "默认档下按在右边拖一把该把这张改宽";

        ASSERT_TRUE(static_cast<bool>(settings().setValue(Core::kPinDisableFrameResize, true))) << "写入失败";
        const auto keptSize    = window.size();
        const auto keptPattern = window.pos();
        dragFromRightEdge(24.0);
        EXPECT_EQ(window.size(), keptSize) << "关掉之后同一落点不该再改尺寸";
        EXPECT_NE(window.pos(), keptPattern) << "同一落点该转成整张平移，而不是什么都不做";
    }

    /**
     * @brief 钉住拖边改大小的整趟手势用同一个参照中心
     * @details 缩放倍率按「指针到中心的距离」算，而按锚边重排之后中心已经跟着挪了；
     *          若每一帧都读当下的中心，指针只多走一格宽度就会回跳一截——手势像在原地打摆子。
     *          判据取连续两次移动：第二次多走 1px，宽度不许小于第一次之后。
     */
    TEST_F(PinWindowFixture, FrameResizeFollowsThePointerWithoutJumping)
    {
        auto &window = makeWindow();
        window.move(300, 300);

        const QPointF edge{static_cast<qreal>(window.width() - 1), static_cast<qreal>(window.height() / 2)};
        const QPoint  global{window.pos() + edge.toPoint()};
        QMouseEvent   press{QEvent::MouseButtonPress, edge, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);

        QMouseEvent first{QEvent::MouseMove, edge + QPointF{100, 0}, global + QPoint{100, 0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &first);
        const int afterFirst = window.width();
        ASSERT_GT(afterFirst, kImageEdge) << "前提不对：往外拖一百格该先把这张拉宽";

        QMouseEvent second{QEvent::MouseMove, edge + QPointF{101, 0}, global + QPoint{101, 0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &second);
        EXPECT_GE(window.width(), afterFirst) << "指针多走 1px，宽度却回跳：拖边用的是移动后的中心";

        QMouseEvent release{QEvent::MouseButtonRelease, edge + QPointF{101, 0}, global + QPoint{101, 0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &release);
    }

    /**
     * @brief 钉住按左边手柄改大小时参照中心不随窗口原点移动
     * @details 抓左边时右边界钉住，窗口原点跟着手势往左走；同一个屏幕点在下一帧换算出来的窗口内坐标
     *          已经不同。参照中心若还记在窗口内坐标里，指针明明在远离中心，量出来的距离反而变小，
     *          宽度会来回跳。判据用一颗固定在全屏坐标上的指针逐格往左，每帧按
     *          「全屏指针 − 窗口原点」重算窗口内坐标，宽度只许一路变大。
     */
    TEST_F(PinWindowFixture, LeftEdgeResizeFollowsAFixedGlobalPointer)
    {
        auto &window = makeWindow();
        window.move(300, 300);

        const QPoint  origin = window.pos();
        const QPointF edge{0.0, static_cast<qreal>(window.height() / 2.0)};
        QPoint        cursor = origin + edge.toPoint();
        QMouseEvent   press{QEvent::MouseButtonPress, edge, QPointF(cursor), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);

        int previousWidth = window.width();
        for (int step = 1; step <= 8; ++step)
        {
            cursor.setX(origin.x() - step * 12);
            const QPointF local = QPointF(cursor) - QPointF(window.pos());
            QMouseEvent   move{QEvent::MouseMove, local, QPointF(cursor), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
            QApplication::sendEvent(&window, &move);
            EXPECT_GT(window.width(), previousWidth) << "指针往左多走 12px，宽度没有跟着变大：拖边量的是移动后的中心，实际宽度 " << window.width() << "，上一帧 " << previousWidth;
            previousWidth = window.width();
        }

        const QPointF local = QPointF(cursor) - QPointF(window.pos());
        QMouseEvent   release{QEvent::MouseButtonRelease, local, QPointF(cursor), Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &release);
    }

    /**
     * @brief 钉住色卡身份、右键那一项与改色这一步
     * @details 三处各钉一次：不是色卡就不该出现「修改颜色…」（点下去会把这张照片换成色卡）；
     *          是色卡时这一项要在菜单里；改完手上那张图的像素、记下的原色与布局记录三者一起走——
     *          只改一处时，用户会在菜单里看到旧色、或存盘再打开发现这一项没了。
     *          取色器是模态的，用例驱动不了，所以「换成什么」这一步单独留在公开出口上。
     */
    TEST_F(PinWindowFixture, ColorCardIdentitySurvivesTheEditRoute)
    {
        auto &window = makeWindow();

        // 菜单是右键那一刻现搭的（不进构造），所以这里直接搭一份来数：动作归菜单持有，借用完随它一起销毁
        const QString cardItemText = QString::fromUtf8("修改颜色…");
        const auto    hasCardItem  = [&window, &cardItemText]
        {
            const std::unique_ptr<QMenu> menu{window.buildContextMenu()};
            for (const auto *action: menu->actions())
            {
                if (action->text() == cardItemText)
                {
                    return true;
                }
            }
            return false;
        };

        EXPECT_FALSE(window.colorCardColor().has_value()) << "普通贴图不该被认成色卡";
        EXPECT_FALSE(hasCardItem()) << "不是色卡也摆出改色这一项：点下去会把这张图换成色卡";

        const QColor orange{255, 136, 0};
        window.setColorCard(orange);
        ASSERT_TRUE(window.colorCardColor().has_value()) << "记下的原色读不回来";
        EXPECT_EQ(*window.colorCardColor(), orange);
        EXPECT_TRUE(hasCardItem()) << "是色卡却没有改色这一项";

        const QColor teal{0x12, 0x34, 0x56};
        window.applyColorCardChange(teal);
        ASSERT_TRUE(window.colorCardColor().has_value()) << "改完把色卡身份弄丢了（取色器选完就该还是色卡）";
        EXPECT_EQ(*window.colorCardColor(), teal) << "改完没换掉记下的原色";
        EXPECT_EQ(window.image().pixelColor(1, 1), teal) << "色块那一半没跟着重画";
        EXPECT_EQ(window.state().colorCardHex, teal.name(QColor::HexArgb)) << "布局记录里还是旧色，重启后这一项会回到改之前";

        window.setColorCard(std::nullopt);
        EXPECT_FALSE(window.colorCardColor().has_value()) << "摘掉色卡身份之后还认得出原色";
        EXPECT_FALSE(hasCardItem()) << "摘掉之后那一项还在";
    }

    /**
     * @brief 钉住减少动效档：悬停进出贴边贴图时几何直接落到贴着边的那一档
     * @details 系统关掉「显示动画」时，收展要与动效引入之前逐像素一致——先起一个弹簧再把值
     *          瞬间推到目标也会留下一个空转的定时器。判据除了「没在跑」，还按贴左边缘的
     *          dockedRect 现算收起与展开两个落点，几何停在半途时会被抓出来。
     */
    TEST_F(PinWindowFixture, ReducedMotionKeepsDockGeometryImmediate)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        const auto available = screen->availableGeometry();

        GyanisScribe::Gui::setAnimationsEnabledForTesting(false);
        auto &window = makeWindow();
        window.move(available.left() + 100, available.top() + 120);
        window.show();
        window.setEdgeDocked(true);
        ASSERT_EQ(window.edgeDock(), Core::ScreenEdge::Left) << "没有贴到左边，下面的几何判据落不到实处";
        EXPECT_FALSE(window.isGeometryAnimationRunning()) << "减少动效档不该启动几何弹簧";
        EXPECT_EQ(window.geometry().right(), available.left() + Core::kEdgeStripWidth - 1) << "菜单贴边后没有当场收成那条边";

        QEvent enter{QEvent::Enter};
        QApplication::sendEvent(&window, &enter);
        EXPECT_FALSE(window.isGeometryAnimationRunning()) << "减少动效档的悬停展开不该启动弹簧";
        EXPECT_EQ(window.x(), available.left()) << "悬停后没有整张摆回贴上那条边";

        QEvent leave{QEvent::Leave};
        QApplication::sendEvent(&window, &leave);
        EXPECT_FALSE(window.isGeometryAnimationRunning()) << "减少动效档的悬停收起不该启动弹簧";
        EXPECT_EQ(window.geometry().right(), available.left() + Core::kEdgeStripWidth - 1) << "指针离开后没有当场收回那条边";
    }

    /**
     * @brief 钉住三件事的次序：菜单贴边瞬时落位、悬停展开与收起起弹簧、左键按下即停
     * @details 拖动与改大小必须逐帧跟手：弹簧还在跑时按下，后续每一帧都会与动画抢几何。
     *          「按下就停」放在起拖之前，拖到哪里就停在哪里，不会再被拉回上一个目标。
     */
    TEST_F(PinWindowFixture, HoverExpandStartsAndMousePressStopsTheGeometrySpring)
    {
        GyanisScribe::Gui::setAnimationsEnabledForTesting(true);
        auto &window = makeWindow();
        window.show();
        window.setEdgeDocked(true);
        EXPECT_FALSE(window.isGeometryAnimationRunning()) << "菜单贴边是瞬时落位，不该先弹一下";

        QEvent enter{QEvent::Enter};
        QApplication::sendEvent(&window, &enter);
        EXPECT_TRUE(window.isGeometryAnimationRunning()) << "悬停展开没有启动弹簧";

        // 悬停展开是逐帧推进的：先步进一小段，离开时才有一段展开的几何可收回去
        window.advanceGeometryAnimationForTesting(48);
        ASSERT_TRUE(window.isGeometryAnimationRunning()) << "步进之后展开动画应当仍在跑";

        QEvent leave{QEvent::Leave};
        QApplication::sendEvent(&window, &leave);
        EXPECT_TRUE(window.isGeometryAnimationRunning()) << "悬停收起没有启动弹簧";

        QMouseEvent press{QEvent::MouseButtonPress, QPointF{5, 5}, QPointF{5, 5}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        EXPECT_FALSE(window.isGeometryAnimationRunning()) << "按下拖动时动画还在抢几何";

        GyanisScribe::Gui::setAnimationsEnabledForTesting(std::nullopt);
    }

    /**
     * @brief 钉住展开途中点一下（按下即停、没拖动）会把几何落回当前的展开档
     * @details 按下为了跟手会停掉几何弹簧；这一下没有拖动时必须把停在中途的窗口摆到
     *          逻辑状态对应的位置，否则贴图会永远停在「露了一半」。
     */
    TEST_F(PinWindowFixture, ClickDuringRevealSettlesToTheLogicalDockState)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        const auto available = screen->availableGeometry();

        GyanisScribe::Gui::setAnimationsEnabledForTesting(true);
        auto &window = makeWindow();
        window.move(available.left() + 100, available.top() + 120);
        window.show();
        window.setEdgeDocked(true);
        ASSERT_EQ(window.edgeDock(), Core::ScreenEdge::Left);
        EXPECT_EQ(window.geometry().right(), available.left() + Core::kEdgeStripWidth - 1);

        QEvent enter{QEvent::Enter};
        QApplication::sendEvent(&window, &enter);
        ASSERT_TRUE(window.isGeometryAnimationRunning()) << "悬停展开没有启动弹簧，前提没造出来";
        window.advanceGeometryAnimationForTesting(48);
        ASSERT_TRUE(window.isGeometryAnimationRunning());
        EXPECT_NE(window.x(), available.left()) << "步进 48ms 就展开到终点了，这一条测不到中途停下的情形";

        const QPointF grip = QRectF(QPointF(0, 0), QSizeF(window.size())).center();
        QMouseEvent   press{QEvent::MouseButtonPress, grip, grip, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        EXPECT_FALSE(window.isGeometryAnimationRunning()) << "按下没有停掉展开弹簧";

        QMouseEvent release{QEvent::MouseButtonRelease, grip, grip, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &release);
        EXPECT_FALSE(window.isGeometryAnimationRunning()) << "没拖动却把展开动画又起了一段";
        EXPECT_EQ(window.x(), available.left()) << "点一下之后停在展开中途，贴图没有落回当前逻辑档";
    }

    /**
     * @brief 钉住动画途中藏起来会先落回逻辑档，再露面时不会停在半途
     * @details 收起/展开的弹簧不随窗口隐藏停下；隐藏时若只停弹簧不落位，下一次显示
     *          就是一张露了半截的贴图，而且没有任何事件会再把它推回终值。
     */
    TEST_F(PinWindowFixture, HidingMidAnimationSettlesToTheLogicalDockState)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        const auto available = screen->availableGeometry();

        GyanisScribe::Gui::setAnimationsEnabledForTesting(true);
        auto &window = makeWindow();
        window.move(available.left() + 100, available.top() + 120);
        window.show();
        window.setEdgeDocked(true);
        ASSERT_EQ(window.edgeDock(), Core::ScreenEdge::Left);

        QEvent enter{QEvent::Enter};
        QApplication::sendEvent(&window, &enter);
        ASSERT_TRUE(window.isGeometryAnimationRunning()) << "悬停展开没有启动弹簧，前提没造出来";
        window.advanceGeometryAnimationForTesting(48);
        ASSERT_TRUE(window.isGeometryAnimationRunning());
        EXPECT_NE(window.x(), available.left()) << "步进 48ms 就展开到终点了，这一条测不到中途藏起";

        window.hide();
        EXPECT_FALSE(window.isGeometryAnimationRunning()) << "藏起来之后弹簧还在跑";
        EXPECT_EQ(window.x(), available.left()) << "藏起来之前没有落回展开档，下次露面就是半截";

        window.show();
        QCoreApplication::processEvents();
        EXPECT_EQ(window.x(), available.left()) << "再露面时停在展开中途";
    }

    /**
     * @brief 钉住裁剪拖到一半窗口失活：框作废、裁剪模式保留，回车不能把旧框当有效裁剪提交
     * @details 按住拖到一半切走收不到松开事件。旧实现里 m_cropAnchor/m_cropCurrent 留在原处，
     *          失活后的无按键移动还会继续改框，回车就把这个残留框当成用户确认的裁剪。
     *          这里要求：失活后无按键移动不再改框，回车只退出裁剪、像素原样，旋转与翻转照常恢复。
     */
    TEST_F(PinWindowFixture, DeactivationDropsAnUnfinishedCropBoxBeforeEnterCommits)
    {
        auto &window = makeWindow(makeQuadImage());
        window.setRotationDegrees(90.0);
        window.startCropping();
        ASSERT_TRUE(window.isCropping());

        QMouseEvent press{QEvent::MouseButtonPress, QPointF{10.0, 10.0}, QPointF{10.0, 10.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        QMouseEvent drag{QEvent::MouseMove, QPointF{20.0, 20.0}, QPointF{20.0, 20.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drag);

        sendWindowState(window, QEvent::WindowDeactivate);
        // 失活后的悬停移动（无按键）不能把作废的框重新画到新落点上
        QMouseEvent stray{QEvent::MouseMove, QPointF{35.0, 35.0}, QPointF{35.0, 35.0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &stray);
        EXPECT_TRUE(window.isCropping()) << "失活取消了整个裁剪模式，而不是只作废没画完的框";
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 0.0, kDegreesTolerance)) << "失活提前把裁剪前的旋转摆回来了";

        pressKey(window, Qt::Key_Return);
        EXPECT_FALSE(window.isCropping());
        EXPECT_EQ(window.image().size(), QSize(40, 40)) << "回车提交了失活前残留的裁剪框";
        EXPECT_EQ(window.image().pixelColor(1, 1), QColor(255, 0, 0)) << "旧框生效把原图左上角换掉了";
        EXPECT_EQ(window.image().pixelColor(38, 38), QColor(255, 255, 0)) << "旧框生效把原图右下角换掉了";
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 90.0, kDegreesTolerance)) << "退出裁剪没恢复进裁剪前的旋转";
    }

    /**
     * @brief 钉住裁剪框的焦点离开路径：FocusOut 同样作废未完成的框，失焦后拖动不再改框
     * @details 与 WindowDeactivate 对照：失焦不一定伴随窗口失活（同窗内切焦点等）。两条路都要堵住，
     *          而且都不能动已经裁好的图与裁剪模式本身。
     */
    TEST_F(PinWindowFixture, FocusOutDropsAnUnfinishedCropBoxBeforeEnterCommits)
    {
        auto &window = makeWindow(makeQuadImage());
        window.startCropping();
        ASSERT_TRUE(window.isCropping());

        QMouseEvent press{QEvent::MouseButtonPress, QPointF{10.0, 10.0}, QPointF{10.0, 10.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        QMouseEvent drag{QEvent::MouseMove, QPointF{20.0, 20.0}, QPointF{20.0, 20.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drag);

        sendWindowState(window, QEvent::FocusOut);
        QMouseEvent stray{QEvent::MouseMove, QPointF{30.0, 30.0}, QPointF{30.0, 30.0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &stray);
        EXPECT_TRUE(window.isCropping()) << "失焦取消了整个裁剪模式";
        EXPECT_EQ(window.image().size(), QSize(40, 40)) << "失焦提前裁了图";

        pressKey(window, Qt::Key_Enter);
        EXPECT_FALSE(window.isCropping());
        EXPECT_EQ(window.image().size(), QSize(40, 40)) << "小键盘回车提交了失焦前残留的裁剪框";
        EXPECT_EQ(window.image().pixelColor(1, 1), QColor(255, 0, 0)) << "失焦前残留的框生效把原图左上角换掉了";
        EXPECT_EQ(window.image().pixelColor(38, 38), QColor(255, 255, 0)) << "失焦前残留的框生效把原图右下角换掉了";
    }

    /**
     * @brief 钉住缩放把手丢 release 后不继续改大小：失活时定格，之后无按键移动不再缩放
     * @details 失活后若还把 m_draggedHandle 留着，鼠标只是从窗口上飘过就会继续改缩放，
     *          贴图会越飘越大。这里要求失活那一刻已落下的缩放保留，之后的无按键移动不再动几何。
     */
    TEST_F(PinWindowFixture, DeactivationStopsAnUnreleasedResizeHandle)
    {
        auto &window = makeWindow();
        window.move(QPoint{100, 100});
        const auto sized = dragRightEdgeOutward(window);
        ASSERT_GT(sized.width(), 40) << "起拖就没生效，后面的判据落不到实处";

        sendWindowState(window, QEvent::WindowDeactivate);
        const QRect afterDeactivation{window.pos(), window.size()};
        const QPointF strayLocal{static_cast<double>(afterDeactivation.width()) + 15.0, static_cast<double>(afterDeactivation.height()) / 2.0 + 8.0};
        QMouseEvent  stray{QEvent::MouseMove, strayLocal, QPointF{window.pos() + strayLocal.toPoint()}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &stray);

        EXPECT_EQ(window.pos(), afterDeactivation.topLeft()) << "失活后无按键移动把窗口挪了";
        EXPECT_EQ(window.size(), afterDeactivation.size()) << "失活后无按键移动还在改缩放";
        EXPECT_EQ(window.width(), sized.width()) << "失活不该回滚已经落下的缩放";
    }

    /**
     * @brief 钉住缩放把手在焦点离开时同样停止：FocusOut 取消未松开的缩放拖拽
     * @details 与 WindowDeactivate 对照，走同一条取消路径；之后无按键移动不得继续改大小。
     */
    TEST_F(PinWindowFixture, FocusOutStopsAnUnreleasedResizeHandle)
    {
        auto &window = makeWindow();
        window.move(QPoint{100, 100});
        const auto sized = dragRightEdgeOutward(window);
        ASSERT_GT(sized.width(), 40) << "起拖就没生效，后面的判据落不到实处";

        sendWindowState(window, QEvent::FocusOut);
        const QSize afterFocusOut = window.size();
        const QPointF strayLocal{static_cast<double>(afterFocusOut.width()) + 15.0, static_cast<double>(afterFocusOut.height()) / 2.0 + 8.0};
        QMouseEvent  stray{QEvent::MouseMove, strayLocal, QPointF{window.pos() + strayLocal.toPoint()}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &stray);

        EXPECT_EQ(window.size(), afterFocusOut) << "失焦后无按键移动还在改缩放";
        EXPECT_EQ(window.width(), sized.width()) << "失焦不该回滚已经落下的缩放";
    }

    /**
     * @brief 钉住无按键移动本身也会结束缩放拖拽：即使没有失活事件，丢了 release 也不残留
     * @details 鼠标丢了松开事件但窗口没失活（例如抓屏/系统吞掉抬起）时，第一帧无按键移动就该收手：
     *          这一帧与之后的几何都不得再变，且不失活也能恢复成普通悬停。
     */
    TEST_F(PinWindowFixture, NoButtonMoveAloneStopsAnUnreleasedResizeHandle)
    {
        auto &window = makeWindow();
        window.move(QPoint{100, 100});
        const auto sized = dragRightEdgeOutward(window);
        ASSERT_GT(sized.width(), 40) << "起拖就没生效，后面的判据落不到实处";

        const QRect beforeStray{window.pos(), window.size()};
        const QPointF strayLocal{static_cast<double>(beforeStray.width()) + 15.0, static_cast<double>(beforeStray.height()) / 2.0 + 8.0};
        QMouseEvent  stray{QEvent::MouseMove, strayLocal, QPointF{window.pos() + strayLocal.toPoint()}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &stray);

        EXPECT_EQ(window.size(), beforeStray.size()) << "无按键移动仍在改缩放";
        EXPECT_EQ(window.pos(), beforeStray.topLeft()) << "无按键移动把窗口挪了";
        EXPECT_EQ(window.width(), sized.width());
    }

    /**
     * @brief 钉住整窗拖动丢 release 后不继续挪窗：失活取消，之后的无按键移动只更新悬停
     * @details 整窗拖动原本就查左键；这条钉的是失活后 m_dragMoved/m_dragCandidates 被清掉，
     *          已经落下的位置保留，下一次无按键移动不发射随动信号、不挪窗口。
     */
    TEST_F(PinWindowFixture, DeactivationStopsAnUnreleasedWindowDrag)
    {
        auto &window = makeWindow();
        window.move(QPoint{100, 100});

        QMouseEvent press{QEvent::MouseButtonPress, QPointF{20.0, 20.0}, QPointF{120.0, 120.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        QMouseEvent drag{QEvent::MouseMove, QPointF{40.0, 30.0}, QPointF{140.0, 130.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drag);
        ASSERT_EQ(window.pos(), QPoint(120, 110)) << "整窗拖动没生效，后面的判据落不到实处";

        sendWindowState(window, QEvent::WindowDeactivate);
        const QPoint settled = window.pos();
        QMouseEvent  stray{QEvent::MouseMove, QPointF{80.0, 50.0}, QPointF{200.0, 180.0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &stray);

        EXPECT_EQ(window.pos(), settled) << "失活后无按键移动把窗口挪了";
    }

    /**
     * @brief 钉住失活后还能重新开始一次正常的裁剪：取消只作废没画完的框，不锁死裁剪模式
     * @details 旧框作废后重新按下、拖框、回车应当照常裁出框里的像素，而不是被上一次残留状态搅乱。
     */
    TEST_F(PinWindowFixture, CroppingWorksAgainAfterADeactivatedUnfinishedBox)
    {
        auto &window = makeWindow(makeQuadImage());
        window.startCropping();
        ASSERT_TRUE(window.isCropping());

        QMouseEvent press{QEvent::MouseButtonPress, QPointF{10.0, 10.0}, QPointF{10.0, 10.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        QMouseEvent drag{QEvent::MouseMove, QPointF{20.0, 20.0}, QPointF{20.0, 20.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drag);
        sendWindowState(window, QEvent::WindowDeactivate);
        ASSERT_TRUE(window.isCropping());

        QMouseEvent freshPress{QEvent::MouseButtonPress, QPointF{10.0, 10.0}, QPointF{10.0, 10.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &freshPress);
        QMouseEvent freshDrag{QEvent::MouseMove, QPointF{30.0, 30.0}, QPointF{30.0, 30.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &freshDrag);
        pressKey(window, Qt::Key_Return);

        EXPECT_FALSE(window.isCropping());
        const auto cropped = window.image();
        EXPECT_EQ(cropped.size(), QSize(20, 20)) << "失活后重新画的框没按新框裁";
        EXPECT_EQ(cropped.pixelColor(1, 1), QColor(255, 0, 0));
        EXPECT_EQ(cropped.pixelColor(18, 18), QColor(255, 255, 0));
    }

    /**
     * @brief 钉住保存/复制为文件失败时说给用户听，且原图不被写坏
     * @details 五条出口共用同一句提示：菜单保存、在文件夹中查看、标注里 Ctrl+S、
     *          标注工具栏的保存按钮、复制为文件。格式那一格存坏时写盘前就失败，
     *          不写猜出来的文件；复制为文件写不下去时不改剪贴板、不动像素。
     */
    TEST_F(PinWindowFixture, SaveAndFileCopyFailuresReachTheUserWithoutTouchingThePin)
    {
        const auto target = std::filesystem::temp_directory_path() / std::format("GyanisScribe-PinSaveFail-{}", ::testing::UnitTest::GetInstance()->current_test_info()->name());
        std::error_code ignored;
        std::filesystem::remove_all(target, ignored);
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kPathScreenshot, QVariant(Base::Paths::toDisplayText(target))).has_value());
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kSaveImageFormat, QVariant(QStringLiteral("NoSuchFormat"))).has_value());

        auto &window = makeWindow();
        const QImage before = window.image();
        QStringList messages;
        QObject::connect(&window, &Gui::PinWindow::saveFailed, [&messages](const QString &message) { messages.append(message); });

        {
            const std::unique_ptr<QMenu> menu{window.buildContextMenu()};
            QAction *saveAction = findMenuAction(*menu, QString::fromUtf8("保存"));
            ASSERT_NE(saveAction, nullptr);
            saveAction->trigger();
        }
        ASSERT_EQ(messages.size(), 1) << "菜单保存失败没把原因交给用户";
        EXPECT_FALSE(messages.constLast().trimmed().isEmpty());

        {
            const std::unique_ptr<QMenu> menu{window.buildContextMenu()};
            QAction *revealAction = findMenuAction(*menu, QString::fromUtf8("在文件夹中查看"));
            ASSERT_NE(revealAction, nullptr);
            revealAction->trigger();
        }
        ASSERT_EQ(messages.size(), 2) << "保存失败时「在文件夹中查看」静默返回";
        EXPECT_FALSE(messages.constLast().trimmed().isEmpty());
        EXPECT_FALSE(std::filesystem::exists(target)) << "格式存坏时不该写出猜出来的文件";

        window.startAnnotation();
        ASSERT_TRUE(window.isAnnotating());
        pressKey(window, Qt::Key_S, Qt::ControlModifier);
        ASSERT_EQ(messages.size(), 3) << "标注里 Ctrl+S 保存失败只说给了日志";
        EXPECT_FALSE(messages.constLast().trimmed().isEmpty());
        EXPECT_FALSE(window.isAnnotating()) << "保存失败后仍停在标注态";

        window.startAnnotation();
        ASSERT_TRUE(window.isAnnotating());
        QToolButton *saveButton = nullptr;
        for (auto *candidate: window.findChildren<QToolButton *>())
        {
            if (candidate->accessibleName() == QString::fromUtf8("保存为文件"))
            {
                saveButton = candidate;
            }
        }
        ASSERT_NE(saveButton, nullptr);
        ASSERT_TRUE(saveButton->isEnabled());
        saveButton->click();
        ASSERT_EQ(messages.size(), 4) << "标注工具栏保存失败只说给了日志";
        EXPECT_FALSE(messages.constLast().trimmed().isEmpty());
        EXPECT_EQ(window.image(), before) << "保存失败把贴图像素改了";

        QStandardPaths::setTestModeEnabled(true);
        const auto clipboardDir = Base::Paths::cacheDirectory() / "Clipboard";
        struct CacheGuard
        {
            std::filesystem::path directory;
            ~CacheGuard()
            {
                std::error_code error;
                std::filesystem::remove(directory, error);
                QStandardPaths::setTestModeEnabled(false);
            }
        } guard{clipboardDir};
        std::filesystem::remove(clipboardDir, ignored);
        std::filesystem::create_directories(clipboardDir.parent_path(), ignored);
        {
            std::ofstream blocker{clipboardDir};
            ASSERT_TRUE(static_cast<bool>(blocker)) << "造不出占位的同名文件";
        }
        window.copyAsFileToClipboard();
        ASSERT_EQ(messages.size(), 5) << "复制为文件失败只说给了日志";
        EXPECT_FALSE(messages.constLast().trimmed().isEmpty());
        EXPECT_EQ(window.image(), before);
        std::filesystem::remove_all(target, ignored);
    }

    /**
     * @brief 钉住裁剪态独占输入：滚轮、标注、拖放、右键菜单都不抢这一轮裁剪
     * @details 裁剪框按摆正后的坐标面画；中途滚轮缩放或旋转会让框与像素错位，
     *          右键菜单是嵌套事件循环，开在裁剪里能让刷新/关闭绕过裁剪态。
     *          换底图前先收掉旧图上的裁剪会话，恢复进裁剪前的摆正形态。
     */
    TEST_F(PinWindowFixture, FreshCropOwnsInputUntilFinishedOrReplaced)
    {
        auto &window = makeWindow(makeQuadImage());
        window.setRotationDegrees(90.0);
        window.startCropping();
        ASSERT_TRUE(window.isCropping());

        QWheelEvent zoom{QPointF{20.0, 20.0}, QPointF{20.0, 20.0}, QPoint{}, QPoint{0, 120}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false};
        QApplication::sendEvent(&window, &zoom);
        EXPECT_TRUE(nearEqual(window.scale(), 1.0, kScaleTolerance)) << "裁剪中滚轮把贴图缩了";
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 0.0, kDegreesTolerance));

        window.startAnnotation();
        EXPECT_FALSE(window.isAnnotating()) << "裁剪中还能叠进标注";

        QMimeData text;
        text.setText(QStringLiteral("x"));
        QDragEnterEvent enter = makeDragEnterEvent(QPoint{5, 5}, &text);
        QApplication::sendEvent(&window, &enter);
        EXPECT_FALSE(enter.isAccepted()) << "裁剪中把拖动收下了";

#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
        QDragMoveEvent move{QPointF{7.0, 7.0}, Qt::CopyAction, &text, Qt::LeftButton, Qt::NoModifier};
#else
        QDragMoveEvent move{QPoint{7, 7}, Qt::CopyAction, &text, Qt::LeftButton, Qt::NoModifier};
#endif
        QApplication::sendEvent(&window, &move);
        EXPECT_FALSE(move.isAccepted()) << "裁剪中拖动经过时放行了";

        auto dropped = 0;
        QObject::connect(&window, &Gui::PinWindow::dropRequested, [&dropped](const QMimeData *, const QPoint &) { ++dropped; });
        QDropEvent drop{QPointF{5.0, 5.0}, Qt::CopyAction, &text, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drop);
        EXPECT_EQ(dropped, 0) << "裁剪中把载荷放下了";

        auto popupSeen = false;
        QTimer::singleShot(0,
                           [&popupSeen]
                           {
                               auto *popup = QApplication::activePopupWidget();
                               popupSeen   = popup != nullptr;
                               if (popup != nullptr)
                               {
                                   popup->close();
                               }
                           });
        QContextMenuEvent context{QContextMenuEvent::Mouse, QPoint{20, 20}, QPoint{120, 120}};
        QApplication::sendEvent(&window, &context);
        QCoreApplication::processEvents();
        EXPECT_FALSE(popupSeen) << "裁剪中右键弹出了菜单";
        EXPECT_TRUE(window.isCropping());

        window.replaceContent(makeImage());
        EXPECT_FALSE(window.isCropping()) << "换了底图还停在旧图的裁剪态";
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 90.0, kDegreesTolerance)) << "换底图收裁剪没恢复旋转";
        EXPECT_EQ(window.image().pixelColor(20, 20), QColor(200, 60, 60));
    }

    /**
     * @brief 钉住藏起来时裁剪与取色都收掉并恢复形态：再露面不是半截模式
     * @details 藏起来后收不到后续鼠标键，残留的裁剪/取色会把下一轮点击当成上一轮的延续。
     */
    TEST_F(PinWindowFixture, HidingAPinDropsInlineModesAndRestoresTheViewTransform)
    {
        if (QGuiApplication::primaryScreen() == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举";
        }
        auto &window = makeWindow(makeQuadImage());
        window.setRotationDegrees(90.0);
        window.show();
        QCoreApplication::processEvents();
        window.startCropping();
        ASSERT_TRUE(window.isCropping());
        window.hide();
        EXPECT_FALSE(window.isCropping()) << "藏起来还停在裁剪态";
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 90.0, kDegreesTolerance)) << "藏起来没收掉裁剪的摆正";

        window.show();
        QCoreApplication::processEvents();
        window.setColorPickMode(true);
        ASSERT_TRUE(window.isColorPickMode());
        window.hide();
        EXPECT_FALSE(window.isColorPickMode()) << "藏起来还停在取色态";
    }

    /**
     * @brief 钉住直接标注时工具栏子控件获焦后快捷键仍走标注路由，且滑条、按钮保有自己的按键
     * @details 贴图的工具栏是独立顶层浮窗，焦点落在滑动条或按钮上后事件不会冒到 PinWindow；
     *          与 AnnotationWindow 共用筛选规则后，方向/翻页键归滑条，空格按下归按钮，其余工具键与撤销/保存/退出归标注。
     */
    TEST_F(PinWindowFixture, AnnotationToolbarShortcutsReachThePinAndKeepControlKeys)
    {
        auto &window = makeWindow();
        bool  closed  = false;
        QObject::connect(&window, &Gui::PinWindow::closedByUser, [&closed] { closed = true; });
        window.show();
        QCoreApplication::processEvents();
        window.startAnnotation();
        QCoreApplication::processEvents();
        ASSERT_TRUE(window.isAnnotating());
        auto *toolbar = window.findChild<Gui::AnnotationToolbar *>();
        auto *view    = window.findChild<Gui::AnnotationView *>();
        ASSERT_NE(toolbar, nullptr);
        ASSERT_NE(view, nullptr);
        pressKey(window, Qt::Key_R);
        ASSERT_TRUE(toolbar->toolButtonAt(1)->isChecked());
        auto *slider = toolbar->findChild<QSlider *>();
        ASSERT_NE(slider, nullptr);
        ASSERT_TRUE(toolbar->isVisible()) << "标注工具栏没露面";
        ASSERT_TRUE(slider->isVisible()) << "线宽滑条没露面";
        QToolButton *undoButton = nullptr;
        QToolButton *redoButton = nullptr;
        for (auto *candidate: toolbar->findChildren<QToolButton *>())
        {
            if (candidate->accessibleName() == QString::fromUtf8("撤销（Ctrl+Z）"))
            {
                undoButton = candidate;
            } else if (candidate->accessibleName() == QString::fromUtf8("重做（Ctrl+Y）"))
            {
                redoButton = candidate;
            }
        }
        ASSERT_NE(undoButton, nullptr);
        ASSERT_NE(redoButton, nullptr);

        window.raise();
        window.activateWindow();
        toolbar->raise();
        toolbar->activateWindow();
        QCoreApplication::processEvents();
        slider->setFocus(Qt::OtherFocusReason);
        waitForUi(120);
        QCoreApplication::processEvents();
        ASSERT_TRUE(slider->hasFocus()) << "线宽滑条没拿到键盘焦点，这条回归没有测到工具栏子控件路径"
                << " windowActive=" << window.isActiveWindow() << " toolbarActive=" << toolbar->isActiveWindow()
                << " activeWindow=" << (QApplication::activeWindow() != nullptr ? QApplication::activeWindow()->metaObject()->className() : "none")
                << " focusWidget=" << (QApplication::focusWidget() != nullptr ? QApplication::focusWidget()->metaObject()->className() : "none");

        slider->setValue(1);
        ASSERT_EQ(slider->value(), 1);
        const int widthAtOne = toolbar->currentWidth();
        pressKey(*slider, Qt::Key_Right);
        EXPECT_EQ(slider->value(), 2) << "线宽滑条上的方向键被截走";
        EXPECT_NE(toolbar->currentWidth(), widthAtOne);
        const int widthAtTwo = toolbar->currentWidth();
        const int pageBefore = slider->value();
        const int pageExpected = std::max(slider->minimum(), pageBefore - slider->pageStep());
        pressKey(*slider, Qt::Key_PageDown);
        EXPECT_EQ(slider->value(), pageExpected) << "线宽滑条上的 Page 键被截走";
        if (pageExpected != pageBefore)
        {
            EXPECT_NE(toolbar->currentWidth(), widthAtTwo) << "Page 改了档位却没用上新线宽";
        }
        const int pageDownWidth = toolbar->currentWidth();
        const int pageUpExpected = std::min(slider->maximum(), pageExpected + slider->pageStep());
        pressKey(*slider, Qt::Key_PageUp);
        EXPECT_EQ(slider->value(), pageUpExpected) << "线宽滑条上的 PageUp 被截走";
        EXPECT_NE(toolbar->currentWidth(), pageDownWidth) << "PageUp 改了档位却没用上新线宽";
        EXPECT_FALSE(undoButton->isEnabled());

        pressKey(*slider, Qt::Key_R);
        ASSERT_TRUE(toolbar->toolButtonAt(1)->isChecked()) << "焦点在滑条上时 R 没切到矩形";
        dragOnView(*view, QPoint{5, 5}, QPoint{17, 17}, QPoint{30, 30});
        ASSERT_TRUE(undoButton->isEnabled());
        pressKey(*slider, Qt::Key_Z, Qt::ControlModifier);
        EXPECT_FALSE(undoButton->isEnabled()) << "焦点在滑条上时 Ctrl+Z 没撤销";
        EXPECT_TRUE(redoButton->isEnabled());
        pressKey(*slider, Qt::Key_Y, Qt::ControlModifier);
        EXPECT_TRUE(undoButton->isEnabled()) << "焦点在滑条上时 Ctrl+Y 没重做";
        EXPECT_FALSE(redoButton->isEnabled());

        pressKey(*slider, Qt::Key_T);
        ASSERT_TRUE(toolbar->toolButtonAt(7)->isChecked()) << "焦点在滑条上时 T 没切到文字";
        auto *textButton = toolbar->toolButtonAt(7);
        ASSERT_NE(textButton, nullptr);
        pressKey(*textButton, Qt::Key_R);
        ASSERT_TRUE(toolbar->toolButtonAt(1)->isChecked()) << "焦点在文字按钮上时 R 没切回矩形";
        toolbar->activateWindow();
        textButton->setFocus(Qt::OtherFocusReason);
        waitForUi(120);
        QCoreApplication::processEvents();
        ASSERT_TRUE(textButton->hasFocus()) << "工具按钮没拿到键盘焦点";
        pressKey(*textButton, Qt::Key_Space);
        EXPECT_TRUE(textButton->isDown()) << "按钮的空格没有把按钮压下去";
        QKeyEvent spaceRelease{QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier};
        QApplication::sendEvent(textButton, &spaceRelease);
        EXPECT_TRUE(toolbar->toolButtonAt(7)->isChecked()) << "按钮的空格松开后没有按成工具切换";
        pressKey(*textButton, Qt::Key_Escape);
        EXPECT_FALSE(window.isAnnotating()) << "焦点在工具按钮上时 Esc 没收工";
        EXPECT_FALSE(closed) << "直接标注的 Esc 不该关闭贴图";

        const auto target = std::filesystem::temp_directory_path() / std::format("GyanisScribe-PinAnnotateShortcut-{}", ::testing::UnitTest::GetInstance()->current_test_info()->name());
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kPathScreenshot, QVariant(Base::Paths::toDisplayText(target))).has_value());
        ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kSaveImageFormat, QVariant(QStringLiteral("NoSuchFormat"))).has_value());
        QStringList messages;
        QObject::connect(&window, &Gui::PinWindow::saveFailed, [&messages](const QString &message) { messages.append(message); });
        window.startAnnotation();
        QCoreApplication::processEvents();
        ASSERT_TRUE(window.isAnnotating());
        pressKey(window, Qt::Key_R);
        window.raise();
        window.activateWindow();
        toolbar->raise();
        toolbar->activateWindow();
        QCoreApplication::processEvents();
        slider->setFocus(Qt::OtherFocusReason);
        waitForUi(120);
        QCoreApplication::processEvents();
        ASSERT_TRUE(slider->hasFocus()) << "第二轮滑条没拿到键盘焦点";
        pressKey(*slider, Qt::Key_S, Qt::ControlModifier);
        ASSERT_EQ(messages.size(), 1) << "焦点在滑条上时 Ctrl+S 保存失败没说给用户听（或保存失败也写盘了）";
        EXPECT_FALSE(messages.constLast().trimmed().isEmpty());
        EXPECT_FALSE(window.isAnnotating()) << "焦点在滑条上时 Ctrl+S 没收工";
    }

    /**
     * @brief 钉住工具栏筛选不截弹层与文本编辑：弹层导航、输入框键入/撤销仍归它们自己
     * @details 弹层打开时 Ctrl+Z 不能撤销画布；行内 QTextEdit 里的字母不能切工具，Ctrl+Z 只能撤销文字。
     */
    TEST_F(PinWindowFixture, AnnotationToolbarLeavesPopupsAndTextEditingAlone)
    {
        auto &window = makeWindow();
        window.show();
        QCoreApplication::processEvents();
        window.startAnnotation();
        QCoreApplication::processEvents();
        auto *toolbar = window.findChild<Gui::AnnotationToolbar *>();
        auto *view    = window.findChild<Gui::AnnotationView *>();
        ASSERT_NE(toolbar, nullptr);
        ASSERT_NE(view, nullptr);
        auto *slider = toolbar->findChild<QSlider *>();
        ASSERT_NE(slider, nullptr);
        QToolButton *undoButton = nullptr;
        for (auto *candidate: toolbar->findChildren<QToolButton *>())
        {
            if (candidate->accessibleName() == QString::fromUtf8("撤销（Ctrl+Z）"))
            {
                undoButton = candidate;
            }
        }
        ASSERT_NE(undoButton, nullptr);
        pressKey(window, Qt::Key_R);
        dragOnView(*view, QPoint{5, 5}, QPoint{10, 10}, QPoint{15, 15});
        ASSERT_TRUE(undoButton->isEnabled());
        window.raise();
        window.activateWindow();
        toolbar->raise();
        toolbar->activateWindow();
        QCoreApplication::processEvents();
        slider->setFocus(Qt::OtherFocusReason);
        waitForUi(120);
        QCoreApplication::processEvents();
        ASSERT_TRUE(slider->hasFocus()) << "线宽滑条没拿到键盘焦点";

        QMenu popup;
        popup.addAction(QString::fromUtf8("一项"));
        popup.popup(QPoint{120, 120});
        QCoreApplication::processEvents();
        ASSERT_EQ(QApplication::activePopupWidget(), &popup) << "没有成为当前弹层，这条回归没测到弹层路径";
        pressKey(*slider, Qt::Key_Z, Qt::ControlModifier);
        EXPECT_TRUE(undoButton->isEnabled()) << "弹层开着时 Ctrl+Z 被工具栏过滤器截去撤销画布了";
        popup.close();
        QCoreApplication::processEvents();
        ASSERT_EQ(QApplication::activePopupWidget(), nullptr);
        pressKey(*slider, Qt::Key_Z, Qt::ControlModifier);
        EXPECT_FALSE(undoButton->isEnabled()) << "弹层关掉后同一个滑条上的 Ctrl+Z 仍没转回标注路由";
        pressKey(*slider, Qt::Key_Y, Qt::ControlModifier);
        EXPECT_TRUE(undoButton->isEnabled());

        pressKey(*slider, Qt::Key_T);
        ASSERT_TRUE(toolbar->toolButtonAt(7)->isChecked());
        const QPointF pressPoint{35.0, 35.0};
        QMouseEvent  press{QEvent::MouseButtonPress, pressPoint, pressPoint, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &press);
        auto *editor = window.findChild<QTextEdit *>(QStringLiteral("annotationTextEditor"));
        ASSERT_NE(editor, nullptr) << "文字工具下按画布没有打开行内输入框";
        editor->setFocus();
        QCoreApplication::processEvents();
        QKeyEvent typedH{QEvent::KeyPress, Qt::Key_H, Qt::NoModifier, QStringLiteral("h")};
        QApplication::sendEvent(editor, &typedH);
        QCoreApplication::processEvents();
        EXPECT_EQ(editor->toPlainText(), QStringLiteral("h")) << "行内输入框没收到字母输入";
        const bool undoBeforeEditor = undoButton->isEnabled();
        pressKey(*editor, Qt::Key_Z, Qt::ControlModifier);
        QCoreApplication::processEvents();
        EXPECT_TRUE(editor->toPlainText().isEmpty()) << "输入框里的 Ctrl+Z 没撤销文字";
        EXPECT_EQ(undoButton->isEnabled(), undoBeforeEditor) << "输入框里的 Ctrl+Z 撤销了画布里的矩形";
        QKeyEvent typedR{QEvent::KeyPress, Qt::Key_R, Qt::NoModifier, QStringLiteral("r")};
        QApplication::sendEvent(editor, &typedR);
        QCoreApplication::processEvents();
        EXPECT_EQ(editor->toPlainText(), QStringLiteral("r")) << "输入框里的 R 没被当成文字";
        EXPECT_TRUE(toolbar->toolButtonAt(7)->isChecked()) << "输入框里输入 r 把工具切成了矩形";
    }

    /**
     * @brief 钉住直接标注失焦时取消 Select 空白左键的挪窗手势，之后丢键移动不得继续发 windowMoveRequested
     * @details Select 档下整张可见时压空白开始 m_windowMovePending，指针一动便 emit windowMoveRequested；
     *          PinWindow 未接这个信号，不先清 view 的手势就会在失焦后无按键移动时继续挪窗。
     */
    TEST_F(PinWindowFixture, FocusOutStopsAnUnreleasedAnnotationWindowMove)
    {
        auto &window = makeWindow();
        window.show();
        QCoreApplication::processEvents();
        window.startAnnotation();
        QCoreApplication::processEvents();
        auto *view = window.findChild<Gui::AnnotationView *>();
        ASSERT_NE(view, nullptr);
        int moveRequests = 0;
        QObject::connect(view, &Gui::AnnotationView::windowMoveRequested, [&moveRequests](const QPoint &) { ++moveRequests; });

        QMouseEvent press{QEvent::MouseButtonPress, QPointF{20.0, 20.0}, QPointF{20.0, 20.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &press);
        QMouseEvent drag{QEvent::MouseMove, QPointF{45.0, 35.0}, QPointF{45.0, 35.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &drag);
        ASSERT_GT(moveRequests, 0) << "Select 空白左拖没起挪窗手势，这条回归没有测到路径";

        sendWindowState(window, QEvent::FocusOut);
        const QRect settled = window.geometry();
        const int before = moveRequests;
        QMouseEvent stray{QEvent::MouseMove, QPointF{90.0, 70.0}, QPointF{90.0, 70.0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &stray);
        QCoreApplication::processEvents();
        EXPECT_EQ(window.geometry(), settled) << "失焦后丢键移动把直接标注窗口挪了";
        EXPECT_EQ(moveRequests, before) << "失焦后 view 还在发 windowMoveRequested";
    }

    /**
     * @brief 钉住直接标注中进行到一半的矩形笔迹在 WindowDeactivate/FocusOut 时收口，之后无按键移动与迟到 release 不得续画或补交
     * @details cancelInterruptedDrags 对在途笔迹按当前点 endStroke 提交；若只清 Pin 自己的状态，
     *          旧代码会留在 m_stroking，失活后指针移动继续改这张图形，并把失活前未完成的笔拖长。
     */
    TEST_F(PinWindowFixture, DeactivationSettlesAHalfDrawnAnnotationStroke)
    {
        auto &window = makeWindow();
        window.show();
        QCoreApplication::processEvents();
        window.startAnnotation();
        QCoreApplication::processEvents();
        auto *view = window.findChild<Gui::AnnotationView *>();
        ASSERT_NE(view, nullptr);
        pressKey(window, Qt::Key_R);
        QCoreApplication::processEvents();

        QMouseEvent press{QEvent::MouseButtonPress, QPointF{5.0, 5.0}, QPointF{5.0, 5.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &press);
        QMouseEvent drag{QEvent::MouseMove, QPointF{18.0, 18.0}, QPointF{18.0, 18.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &drag);
        sendWindowState(window, QEvent::FocusOut);
        const QImage settled = view->grab().toImage();
        QMouseEvent stray{QEvent::MouseMove, QPointF{34.0, 30.0}, QPointF{34.0, 30.0}, Qt::NoButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(view, &stray);
        QMouseEvent lateRelease{QEvent::MouseButtonRelease, QPointF{34.0, 30.0}, QPointF{34.0, 30.0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(view, &lateRelease);
        QCoreApplication::processEvents();
        EXPECT_TRUE(view->grab().toImage() == settled) << "失焦后丢失松开事件的矩形仍在随指针延长或补交";

        // 正常结束收工不崩；半截笔迹已入栈，Esc 退出后贴图仍可继续使用
        pressKey(window, Qt::Key_Escape);
        EXPECT_FALSE(window.isAnnotating());
    }

    /**
     * @brief 钉住贴边贴图在拖缩放手柄时指针离开不会当场收起：窗口几何不被拉走，松手后才按悬停状态收
     * @details 收起会让窗口从指针底下跑掉并改掉正在改的尺寸。拖拽期间 leave 只记下欠的一次收起；
     *          release 之后若指针未回来才真正收起，不能永久卡在展开态。
     */
    TEST_F(PinWindowFixture, LeavingDuringResizeDoesNotCollapseButSettlesAfterRelease)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        const auto available = screen->availableGeometry();
        Gui::setAnimationsEnabledForTesting(false);
        auto &window = makeWindow();
        window.move(available.left() + 100, available.top() + 120);
        window.show();
        window.setEdgeDocked(true);
        ASSERT_EQ(window.edgeDock(), Core::ScreenEdge::Left);
        ASSERT_TRUE(window.state().dockCollapsed);
        QEvent enter{QEvent::Enter};
        QApplication::sendEvent(&window, &enter);
        ASSERT_EQ(window.x(), available.left()) << "贴边展开的几何前提没造出来";

        const auto sized = dragRightEdgeOutward(window);
        ASSERT_GT(sized.width(), 40) << "缩放把手没起拖，后续判据落不到实处";
        QEvent leave{QEvent::Leave};
        QApplication::sendEvent(&window, &leave);
        EXPECT_EQ(window.geometry(), sized) << "指针离开时正拖缩放手柄，窗口被收起拉走";
        EXPECT_FALSE(window.state().dockCollapsed);

        const QPointF releaseLocal{static_cast<double>(window.width()) + 20.0, static_cast<double>(window.height()) / 2.0};
        QMouseEvent release{QEvent::MouseButtonRelease, releaseLocal, QPointF{window.pos() + releaseLocal.toPoint()}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &release);
        EXPECT_TRUE(window.state().dockCollapsed) << "松手后欠的那次收起没有补上，贴边一直占着桌面";
        EXPECT_EQ(window.geometry().right(), available.left() + Core::kEdgeStripWidth - 1);
    }

    /**
     * @brief 钉住贴边贴图裁剪拖框时指针离开不会收起；裁剪提交后若指针未回来才收起
     * @details 起框就离开是最常见的路径（指针正挪到要裁的位置），收起会让窗口从指针底下跑掉；
     *          等 Return 结束裁剪再按「指针已离开」的事实收起。
     */
    TEST_F(PinWindowFixture, LeavingDuringCropDoesNotCollapseButSettlesAfterCommit)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        const auto available = screen->availableGeometry();
        Gui::setAnimationsEnabledForTesting(false);
        auto &window = makeWindow(makeQuadImage());
        window.move(available.left() + 100, available.top() + 120);
        window.show();
        window.setEdgeDocked(true);
        QEvent enter{QEvent::Enter};
        QApplication::sendEvent(&window, &enter);
        ASSERT_EQ(window.x(), available.left());
        window.startCropping();
        ASSERT_TRUE(window.isCropping());
        const QRect beforeBox = window.geometry();

        QMouseEvent press{QEvent::MouseButtonPress, QPointF{5.0, 5.0}, QPointF{5.0, 5.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        QEvent leave{QEvent::Leave};
        QApplication::sendEvent(&window, &leave);
        EXPECT_EQ(window.geometry(), beforeBox) << "裁剪中指针离开把窗口收走了，框还在指针底下";
        EXPECT_FALSE(window.state().dockCollapsed);
        EXPECT_TRUE(window.isCropping());

        QMouseEvent drag{QEvent::MouseMove, QPointF{30.0, 30.0}, QPointF{30.0, 30.0}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drag);
        QMouseEvent release{QEvent::MouseButtonRelease, QPointF{30.0, 30.0}, QPointF{30.0, 30.0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &release);
        EXPECT_FALSE(window.state().dockCollapsed) << "裁剪还没提交就收起了";

        pressKey(window, Qt::Key_Return);
        EXPECT_FALSE(window.isCropping());
        EXPECT_EQ(window.image().size(), QSize(25, 25)) << "框没按预期裁出来";
        EXPECT_TRUE(window.state().dockCollapsed) << "裁剪提交后欠的那次收起没补上";
        EXPECT_EQ(window.geometry().right(), available.left() + Core::kEdgeStripWidth - 1);
    }

    /**
     * @brief 钉住贴边贴图整窗拖动中指针离开不会收起；松手落在屏内后离开事件才收起
     * @details m_dragMoved 以前整趟拖动后不复位，非裁剪态指针离开窗口会被残留值卡成「欠着」，
     *          永不收起。收尾必须复位该手势标志，正常点击/松手后的悬停进出一依旧折叠。
     */
    TEST_F(PinWindowFixture, LeavingDuringWindowDragDoesNotCollapseAndNormalHoverStillDoes)
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        if (screen == nullptr)
        {
            GTEST_SKIP() << "这个环境没有屏幕可枚举，贴边的几何无从谈起";
        }
        const auto available = screen->availableGeometry();
        Gui::setAnimationsEnabledForTesting(false);
        auto &window = makeWindow();
        window.move(available.left() + 100, available.top() + 120);
        window.show();
        window.setEdgeDocked(true);
        QEvent enter{QEvent::Enter};
        QApplication::sendEvent(&window, &enter);
        ASSERT_EQ(window.x(), available.left());

        QMouseEvent press{QEvent::MouseButtonPress, QPointF{20.0, 20.0}, QPointF{window.pos() + QPoint{20, 20}}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &press);
        QMouseEvent drag{QEvent::MouseMove, QPointF{60.0, 50.0}, QPointF{window.pos() + QPoint{60, 50}}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &drag);
        const QRect dragged = window.geometry();
        QEvent leave{QEvent::Leave};
        QApplication::sendEvent(&window, &leave);
        EXPECT_EQ(window.geometry(), dragged) << "整窗拖动中指针离开，窗口被收起拉走";
        EXPECT_FALSE(window.state().dockCollapsed);

        QMouseEvent release{QEvent::MouseButtonRelease, QPointF{60.0, 50.0}, QPointF{window.pos() + QPoint{60, 50}}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&window, &release);
        // 拖完若仍在贴边档，松手后回到展开态；这里把它拖离屏边（通常如此）后重设贴边，验正常悬停仍会收
        window.setEdgeDocked(true);
        QEvent enterAgain{QEvent::Enter};
        QApplication::sendEvent(&window, &enterAgain);
        ASSERT_FALSE(window.state().dockCollapsed);
        QEvent leaveAgain{QEvent::Leave};
        QApplication::sendEvent(&window, &leaveAgain);
        EXPECT_TRUE(window.state().dockCollapsed) << "正常点一下/拖完以后，指针离开不再收起：m_dragMoved 没复位";
        EXPECT_EQ(window.geometry().right(), available.left() + Core::kEdgeStripWidth - 1);
    }

    /**
     * @brief 钉住贴图直接标注的画布滚轮调线宽：步进、夹住、滑块与提示同步，且不缩放/旋转贴图；收工后失效
     * @details 贴图画面本身就是画布区域：按 R 切矩形后裸纵向滚轮向上走一档（4→6），到顶停住，
     *          到底停住；带 Ctrl 的滚轮不归线宽管；手动拖滑块后滚轮从新档位接着走；
     *          收工之后同一视图上的滚轮不能再改线宽。
     */
    TEST_F(PinWindowFixture, WheelOverCanvasStepsWidthWithoutScalingThePin)
    {
        auto &window = makeWindow();
        window.startAnnotation();
        ASSERT_TRUE(window.isAnnotating());
        auto *view    = window.findChild<Gui::AnnotationView *>();
        auto *toolbar = window.findChild<Gui::AnnotationToolbar *>();
        ASSERT_NE(view, nullptr);
        ASSERT_NE(toolbar, nullptr);
        auto *slider = toolbar->findChild<QSlider *>();
        ASSERT_NE(slider, nullptr);
        pressKey(window, Qt::Key_R);
        ASSERT_TRUE(toolbar->toolButtonAt(1)->isChecked()) << "按 R 没切到矩形";
        ASSERT_EQ(toolbar->currentWidth(), 4);

        const auto wheel = [view](const int angleY, const Qt::KeyboardModifiers modifiers)
        {
            const QPointF local{20.0, 20.0};
            QWheelEvent event{local, QPointF{view->mapToGlobal(local.toPoint())}, QPoint{}, QPoint{0, angleY}, Qt::NoButton, modifiers, Qt::NoScrollPhase, false};
            QApplication::sendEvent(view, &event);
        };

        wheel(120, Qt::NoModifier);
        EXPECT_EQ(toolbar->currentWidth(), 6) << "画布内裸滚轮向上一格没有从 4 走到 6";
        EXPECT_EQ(slider->value(), 2) << "滚轮改了线宽，滑块没同步";
        EXPECT_EQ(slider->toolTip(), QString::fromUtf8("线宽（当前 6 像素；在画布上滚动滚轮可调节）")) << "提示没实时反馈当前粗细";
        EXPECT_TRUE(nearEqual(window.scale(), 1.0, kScaleTolerance)) << "调线宽时把贴图缩了";
        EXPECT_TRUE(nearEqual(window.rotationDegrees(), 0.0, kDegreesTolerance)) << "调线宽时把贴图转了";

        wheel(120, Qt::NoModifier);
        EXPECT_EQ(toolbar->currentWidth(), 8);
        wheel(120, Qt::NoModifier);
        EXPECT_EQ(toolbar->currentWidth(), 8) << "顶档再往上该停住";
        wheel(-120 * 10, Qt::NoModifier);
        EXPECT_EQ(toolbar->currentWidth(), 2) << "向下滚到底没夹在 2";
        EXPECT_EQ(slider->value(), 0);
        wheel(-120, Qt::NoModifier);
        EXPECT_EQ(toolbar->currentWidth(), 2) << "底档再往下该停住";

        // 带 Ctrl 的滚轮不归线宽管
        const int widthBeforeCtrl = toolbar->currentWidth();
        wheel(120, Qt::ControlModifier);
        EXPECT_EQ(toolbar->currentWidth(), widthBeforeCtrl) << "Ctrl+滚轮不该改线宽";

        // 手动拖滑块后，滚轮从滑块的新档位接着走
        slider->setValue(1);
        ASSERT_EQ(toolbar->currentWidth(), 4);
        wheel(120, Qt::NoModifier);
        EXPECT_EQ(toolbar->currentWidth(), 6) << "拖过滑块后滚轮没从新档位接着走";
        EXPECT_EQ(slider->value(), 2);

        // 不吃线宽的工具（选择）上滚轮不改线宽
        pressKey(window, Qt::Key_V);
        ASSERT_TRUE(toolbar->toolButtonAt(0)->isChecked()) << "按 V 没切到选择";
        const int widthAtSelect = toolbar->currentWidth();
        wheel(120, Qt::NoModifier);
        EXPECT_EQ(toolbar->currentWidth(), widthAtSelect) << "选择工具不吃线宽，滚轮却改了线宽";

        // 收工之后标注编辑态结束，同一视图上的滚轮不再改线宽
        window.finishAnnotation();
        ASSERT_FALSE(window.isAnnotating());
        wheel(120, Qt::NoModifier);
        EXPECT_EQ(toolbar->currentWidth(), widthAtSelect) << "收工后画布滚轮还改了线宽";
    }

    /**
     * @brief 钉住贴图直接标注重开一轮后画布滚轮调线宽恢复生效
     * @details 收工后重新进入标注，工具键与滚轮都照常走桥，线宽接着上一轮记忆的档位步进。
     */
    TEST_F(PinWindowFixture, WheelOverCanvasStepsWidthAgainOnTheNextAnnotationRound)
    {
        auto &window = makeWindow();
        window.startAnnotation();
        auto *view    = window.findChild<Gui::AnnotationView *>();
        auto *toolbar = window.findChild<Gui::AnnotationToolbar *>();
        ASSERT_NE(view, nullptr);
        ASSERT_NE(toolbar, nullptr);
        pressKey(window, Qt::Key_R);
        ASSERT_TRUE(toolbar->toolButtonAt(1)->isChecked());
        const auto wheel = [view](const int angleY)
        {
            const QPointF local{20.0, 20.0};
            QWheelEvent event{local, QPointF{view->mapToGlobal(local.toPoint())}, QPoint{}, QPoint{0, angleY}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false};
            QApplication::sendEvent(view, &event);
        };

        wheel(120);
        ASSERT_EQ(toolbar->currentWidth(), 6) << "用例前提：第一轮滚轮没改线宽";
        window.finishAnnotation();
        ASSERT_FALSE(window.isAnnotating());
        wheel(120);
        EXPECT_EQ(toolbar->currentWidth(), 6);

        window.startAnnotation();
        ASSERT_TRUE(window.isAnnotating());
        pressKey(window, Qt::Key_R);
        ASSERT_TRUE(toolbar->toolButtonAt(1)->isChecked());
        wheel(120);
        EXPECT_EQ(toolbar->currentWidth(), 8) << "重开一轮后画布滚轮没恢复调线宽";
    }
} // namespace GyanisScribe
