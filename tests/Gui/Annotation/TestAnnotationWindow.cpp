#include "Gui/Annotation/AnnotationView.h"

#include "Core/Capture/SourceInfo.h"
#include "Core/Capture/CaptureRegion.h"
#include "Core/Capture/ScreenUtils.h"
#include "Core/Image/ImageFit.h"
#include "Core/Settings/SettingsKeys.h"
#include "Gui/Annotation/AnnotationToolbarGeometry.h"
#include "Gui/Annotation/AnnotationWindow.h"
#include "Gui/Annotation/StageBorderWindow.h"
#include "Gui/Annotation/StageFrameRenderer.h"

#include "Base/Text.h"
#include "Core/Annotation/AnnotationEngine.h"
#include "Gui/Annotation/AnnotationToolbar.h"
#include "Core/Annotation/IAnnotationEngine.h"
#include "Core/Annotation/AnnotationPalette.h"
#include "Core/Annotation/PenParameters.h"

#include "Core/Settings/SettingsStore.h"
#include "Gui/Controls/AppShortcuts.h"
#include "Gui/Resources/IconProvider.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/ThemeKind.h"
#include "Gui/Theme/ThemeManager.h"

#include <gtest/gtest.h>

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QGuiApplication>
#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPointer>
#include <QPainter>
#include <QPalette>
#include <QRegularExpression>
#include <QScreen>
#include <QSlider>
#include <QSignalSpy>
#include <QTest>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QToolButton>
#include <QWindow>
#include <QWheelEvent>
#include <QPoint>
#include <QProcess>
#include <QRect>
#include <QSize>
#include <QWidget>

#include <cstdio>

#ifdef Q_OS_WIN
#include "Gui/Annotation/StageGpuPresenter.h"
#include "Platform/Windows/GpuStageWindow.h"
#include "Platform/Windows/LayeredBorderWindow.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>
#include <filesystem>
#include <format>
#include <memory>
#include <numbers>
#include <optional>
#include <tuple>
#include <utility>

using GyanisScribe::Base::CapturedImage;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Core::CaptureSourceInfo;
using GyanisScribe::Core::displayRectFor;
using GyanisScribe::Core::PenParameters;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Core::ToolKind;
using GyanisScribe::Gui::AnnotationToolbar;
using GyanisScribe::Gui::AnnotationWindow;
using GyanisScribe::Gui::IconProvider;
using GyanisScribe::Gui::ShortcutAction;
using GyanisScribe::Gui::shortcutActionFor;
using GyanisScribe::Gui::toCanvasPoint;
using GyanisScribe::Gui::toolShortcutFor;
using GyanisScribe::Gui::toWidgetPoint;

namespace
{
    std::unique_ptr<QApplication> application;

    /// 把一条按键事件投给目标控件：判据不依赖「窗口恰好是当前焦点」
    void pressKeyOn(QWidget &target, const Qt::Key key, const Qt::KeyboardModifiers modifiers = Qt::NoModifier)
    {
        QKeyEvent event{QEvent::KeyPress, key, modifiers};
        QApplication::sendEvent(&target, &event);
    }

    /// 在视图上投一趟按下、移动、抬起：三个全局点在按下前一次算好，窗口随拖动挪了也不会把终点带偏
    void dragOnView(QWidget &view, const QPoint &pressPoint, const QPoint &movePoint)
    {
        const QPointF pressGlobal = view.mapToGlobal(pressPoint);
        const QPointF moveGlobal  = view.mapToGlobal(movePoint);
        QMouseEvent   press{QEvent::MouseButtonPress, QPointF{pressPoint}, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&view, &press);
        QMouseEvent move{QEvent::MouseMove, QPointF{movePoint}, moveGlobal, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&view, &move);
        QMouseEvent release{QEvent::MouseButtonRelease, QPointF{movePoint}, moveGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&view, &release);
    }

    /// 造一帧 n 倍比的画布：物理 400x200、逻辑按 size 给，标注坐标全程用逻辑值
    CapturedImage makeCanvas(const QSize &logicalSize, qreal devicePixelRatio = 2.0)
    {
        CapturedImage captured;
        captured.image = QImage{QSize{static_cast<int>(logicalSize.width() * devicePixelRatio), static_cast<int>(logicalSize.height() * devicePixelRatio)}, QImage::Format_ARGB32};
        captured.image.fill(QColor{180, 180, 180});
        captured.logicalSize      = logicalSize;
        captured.devicePixelRatio = devicePixelRatio;
        captured.screenName       = QStringLiteral("TestScreen");
        return captured;
    }

    /**
     * @brief 数视图上的绘制事件
     * @details 只断言 updatesEnabled() 不够：它说的是开关，还要确认拖动期间真的一个绘制事件都没来。
     *          跟着视图一起销毁并在析构里摘掉过滤器，断言中途返回也不会留下悬空指针。
     */
    class PaintWatcher final : public QObject
    {
    public:
        explicit PaintWatcher(QWidget *view) : QObject(view), m_view(view)
        {
            m_view->installEventFilter(this);
        }

        ~PaintWatcher() override
        {
            m_view->removeEventFilter(this);
        }

        PaintWatcher(const PaintWatcher &)            = delete;
        PaintWatcher &operator=(const PaintWatcher &) = delete;

        int count = 0;

    protected:
        bool eventFilter(QObject *watched, QEvent *event) override
        {
            if (event->type() == QEvent::Paint)
            {
                ++count;
            }
            return QObject::eventFilter(watched, event);
        }

    private:
        QWidget *m_view; ///< 被观察的视图，不拥有
    };

    /// 图里第一枚红像素：判标注图形的屏幕落点，颜色取工具栏默认那档红
    [[nodiscard]] QPoint firstRedPixel(const QImage &image)
    {
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                const auto color = image.pixelColor(x, y);
                if (color.red() > 180 && color.green() < 100 && color.blue() < 100)
                {
                    return QPoint{x, y};
                }
            }
        }
        return QPoint{-1, -1};
    }

    /// 取信息面板上某一项的文本：标签按对象名认，面板没建或找不到那一项时返回空串
    QString panelLabelText(const QWidget &panel, const char *objectName)
    {
        const auto *label = panel.findChild<QLabel *>(QString::fromLatin1(objectName));
        return label != nullptr ? label->text() : QString{};
    }

    /**
     * @brief 数视图的绘制事件与最大脏区
     * @details 选框拖动/缩放现在整视图重绘；最大脏区小于整屏就说明还有局部漏区。
     */
    class PaintRegionWatcher final : public QObject
    {
    public:
        explicit PaintRegionWatcher(QWidget *view) : QObject(view), m_view(view)
        {
            m_view->installEventFilter(this);
        }

        ~PaintRegionWatcher() override
        {
            m_view->removeEventFilter(this);
        }

        PaintRegionWatcher(const PaintRegionWatcher &)            = delete;
        PaintRegionWatcher &operator=(const PaintRegionWatcher &) = delete;

        [[nodiscard]] int count() const noexcept
        {
            return m_count;
        }

        [[nodiscard]] int maxArea() const noexcept
        {
            return m_maxArea;
        }

    protected:
        bool eventFilter(QObject *watched, QEvent *event) override
        {
            if (watched == m_view && event->type() == QEvent::Paint)
            {
                ++m_count;
                const auto *paint = static_cast<QPaintEvent *>(event);
                // 按区域里各矩形的实际面积求和：两条细边界带的包围盒是整个选区，不能拿包围盒量脏区
                int area = 0;
                for (const auto &piece: paint->region())
                {
                    area += piece.width() * piece.height();
                }
                m_maxArea = std::max(m_maxArea, area);
            }
            return QObject::eventFilter(watched, event);
        }

    private:
        QWidget *m_view;           ///< 被观察的视图，不拥有
        int      m_count    = 0;   ///< 绘制事件数
        int      m_maxArea  = 0;   ///< 单帧最大脏区面积
    };

    /**
     * @brief 数顶层窗口的挪位与改尺寸
     * @details 全屏静止层里窗口铺满屏幕、一步不挪：拖动选框期间出现任何一次 Move/Resize 都算破了。
     *          跟窗口一起销毁并摘掉过滤器，断言中途返回也不会留下悬空指针。
     */
    class WindowMoveWatcher final : public QObject
    {
    public:
        explicit WindowMoveWatcher(QWidget *window) : QObject(window), m_window(window)
        {
            m_window->installEventFilter(this);
        }

        ~WindowMoveWatcher() override
        {
            m_window->removeEventFilter(this);
        }

        WindowMoveWatcher(const WindowMoveWatcher &)            = delete;
        WindowMoveWatcher &operator=(const WindowMoveWatcher &) = delete;

        [[nodiscard]] int count() const noexcept
        {
            return m_count;
        }

    protected:
        bool eventFilter(QObject *watched, QEvent *event) override
        {
            if (watched == m_window && (event->type() == QEvent::Move || event->type() == QEvent::Resize))
            {
                ++m_count;
            }
            return QObject::eventFilter(watched, event);
        }

    private:
        QWidget *m_window;       ///< 被观察的顶层窗口，不拥有
        int      m_count = 0;    ///< 挪位与改尺寸合计次数
    };

    class AnnotationWindowFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝，
            // 而 QCoreApplication::applicationDirPath() 这类调用是在装置函数返回之后才读它们。
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestAnnotationWindow";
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
            m_iniPath           = std::filesystem::temp_directory_path() / std::format("GyanisScribe-AnnotationWindow-{}.ini", caseName);
            std::error_code ignored;
            std::filesystem::remove(m_iniPath, ignored);

            m_engine = std::make_unique<GyanisScribe::Core::AnnotationEngine>();
            m_engine->loadCanvas(makeCanvas({200, 100}));
            // 这两步都要验成功：SetUp 里悄悄失败会让后面的用例在「工具不是矩形」的状态上跑，红了也看不出原因
            ASSERT_TRUE(m_engine->setActiveTool(ToolKind::Rectangle).has_value());
            ASSERT_TRUE(m_engine->setPenParameters(PenParameters{.color = QColor{255, 0, 0}, .lineWidth = 2, .fontSize = 16, .fillStyle = 0}).has_value());
        }

        void TearDown() override
        {
            m_engine.reset();
        }

        [[nodiscard]] GyanisScribe::Core::IAnnotationEngine &engine() const
        {
            return *m_engine;
        }

        /// 本次用例的设置存储：信息面板开关这类要在开窗之前落到 ini 上
        [[nodiscard]] SettingsStore &settings()
        {
            if (m_settings == nullptr)
            {
                m_settings = std::make_unique<SettingsStore>(m_iniPath);
            }
            return *m_settings;
        }

        /// 开一扇真的标注窗：工具栏要的设置与图标就近给，窗口与引擎同生共死
        [[nodiscard]] std::unique_ptr<AnnotationWindow> makeWindow()
        {
            if (m_icons == nullptr)
            {
                m_icons = std::make_unique<IconProvider>();
            }
            if (m_settings == nullptr)
            {
                m_settings = std::make_unique<SettingsStore>(m_iniPath);
            }
            return std::make_unique<AnnotationWindow>(engine(), *m_settings, std::make_unique<AnnotationToolbar>(*m_settings, *m_icons));
        }

        /// 造一帧带整屏冻屏的抓屏产物：画布是选区那一块，冻屏是整屏原图
        [[nodiscard]] static CapturedImage makeFrozenCanvas(const QSize &frozenLogicalSize, const QRect &selection, const QColor &frozenFill = QColor(180, 180, 180))
        {
            CapturedImage captured = makeCanvas(selection.size(), 1.0);
            GyanisScribe::Base::FrozenScreen frozen;
            frozen.image = QImage{frozenLogicalSize, QImage::Format_ARGB32};
            frozen.image.fill(frozenFill);
            frozen.logicalSize       = frozenLogicalSize;
            frozen.logicalRegion     = QRect{QPoint{0, 0}, frozenLogicalSize};
            frozen.screenName        = captured.screenName;
            frozen.devicePixelRatio  = 1.0;
            captured.frozenScreen    = frozen;
            return captured;
        }

        /// 既有全屏层断言都按 Qt 阶段路径写：这批用例统一跳过 GPU 单表面，GPU 路径由专用用例覆盖
        static void useQtStageOnly(AnnotationWindow &window)
        {
            if (auto *view = window.findChild<GyanisScribe::Gui::AnnotationView *>(); view != nullptr)
            {
                view->setGpuStageFailureForTesting(true);
            }
        }

        /// 开一轮全屏静止选框层：标注窗铺满捕获屏，选框留在给定位置
        [[nodiscard]] std::unique_ptr<AnnotationWindow> makeFrozenWindow(const QSize &frozenLogicalSize = QSize{1920, 1080},
                                                                         const QRect &selection = QRect{100, 100, 200, 100},
                                                                         const QRect &screenGeometry = QRect{0, 0, 1920, 1080})
        {
            auto window = makeWindow();
            useQtStageOnly(*window);
            window->startAnnotation(makeFrozenCanvas(frozenLogicalSize, selection), screenGeometry, screenGeometry, selection);
            settleStagePaints(*window);
            return window;
        }

        /// 开一轮冻屏整块都是同一颜色的全屏选框层：用例据此探针查选区内外
        [[nodiscard]] std::unique_ptr<AnnotationWindow> makeFrozenWindowWithColor(const QColor &frozenFill)
        {
            auto window = makeWindow();
            useQtStageOnly(*window);
            window->startAnnotation(makeFrozenCanvas(QSize{1920, 1080}, QRect{100, 100, 200, 100}, frozenFill), QRect{0, 0, 1920, 1080},
                                    QRect{0, 0, 1920, 1080}, QRect{100, 100, 200, 100});
            settleStagePaints(*window);
            return window;
        }

        /// 开窗后有几拍收尾重绘会延迟到达：静默若干轮再返回，后面的脏区判据才只量拖动本身
        static void settleStagePaints(AnnotationWindow &window)
        {
            auto *view = window.findChild<GyanisScribe::Gui::AnnotationView *>();
            if (view == nullptr)
            {
                return;
            }
            PaintWatcher watcher{view};
            int         quiet = 0;
            for (int round = 0; round < 50 && quiet < 5; ++round)
            {
                const int before = watcher.count;
                QApplication::processEvents(QEventLoop::AllEvents, 20);
                quiet = watcher.count == before ? quiet + 1 : 0;
            }
        }

        /// 开一轮全屏层并在画布给定点画一条矩形：标注跟着冻屏一起上屏，供屏幕锚定判据用
        [[nodiscard]] std::unique_ptr<AnnotationWindow> makeFrozenWindowWithShapeAtCanvas(const QPoint &canvasPoint, const QSize &shapeSize = QSize{60, 40})
        {
            auto window = makeFrozenWindow();
            EXPECT_TRUE(engine().setActiveTool(ToolKind::Rectangle).has_value());
            EXPECT_TRUE(engine().setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 2, .fontSize = 16, .fillStyle = 0}).has_value());
            engine().beginStroke(canvasPoint);
            engine().moveStroke(canvasPoint + QPoint{shapeSize.width(), shapeSize.height()});
            EXPECT_TRUE(engine().endStroke().has_value());
            engine().clearSelection();
            EXPECT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
            settleStagePaints(*window);
            return window;
        }

        /// 图形在屏上最靠左上那枚红像素：缩放选框时它不许动
        [[nodiscard]] static QPoint shapeScreenTopLeft(AnnotationWindow &window)
        {
            auto *view = window.findChild<GyanisScribe::Gui::AnnotationView *>();
            return view != nullptr ? firstRedPixel(view->grab().toImage()) : QPoint{-1, -1};
        }

        /// 画一条并选中，返回选中项的包围盒
        [[nodiscard]] std::optional<QRect> drawAndSelect(const QPoint &from, const QPoint &to)
        {
            engine().beginStroke(from);
            engine().moveStroke(to);
            const auto settled = engine().endStroke();
            EXPECT_TRUE(settled.has_value()) << settled.error().message;
            if (!settled)
            {
                return {};
            }
            EXPECT_TRUE(engine().select(*settled).has_value());
            return engine().selectionBounds();
        }

    private:
        std::unique_ptr<GyanisScribe::Core::AnnotationEngine> m_engine;   ///< 被测引擎，提供选中项包围盒
        std::filesystem::path                                 m_iniPath;  ///< 本次用例专用的设置文件
        std::unique_ptr<IconProvider>                         m_icons;    ///< 工具栏要的图标供给器
        std::unique_ptr<SettingsStore>                        m_settings; ///< 工具栏要的设置store
    };

} // namespace

/**
 * @brief 钉住两套坐标互指同一个点
 * @details 显示区本身的判据已上收到 tests/Core/Image/TestImageFit.cpp，这里只测点位往返。
 * @details 只补一套换算就是静默错位：正向、反向各算一遍并断它们落在同一个点上；
 *          同时钉住「画布外夹到边缘」而不是报错——拖出边缘的意思是画到边界。
 */
TEST(ViewGeometry, CanvasAndWidgetMappingsPointAtTheSamePlace)
{
    const QSize canvas{200, 100};
    const QRect display = displayRectFor({400, 400}, canvas);

    for (const auto &point: {QPoint{0, 0}, QPoint{199, 99}, QPoint{64, 37}, QPoint{120, 80}})
    {
        const auto widgetPoint = toWidgetPoint(point, display, canvas);
        const auto back        = toCanvasPoint(widgetPoint, display, canvas);
        EXPECT_EQ(back, point) << point.x() << "," << point.y();
    }

    // 画布外的两个方向都要夹住，不能给出负数或越界坐标
    EXPECT_EQ(toCanvasPoint({display.left() - 50, display.top() - 20}, display, canvas), QPoint(0, 0));
    EXPECT_EQ(toCanvasPoint({display.right() + 50, display.bottom() + 20}, display, canvas), QPoint(199, 99));

    // 显示区为空时换算给 (0,0) 而不是崩掉：没有画布就没有坐标可言
    EXPECT_EQ(toCanvasPoint({10, 10}, QRect{}, canvas), QPoint(0, 0));
}

/**
 * @brief 钉住快捷键表的每一项
 * @details 按键含义改了用户肌肉记忆就改了，所以逐条钉；不在表内的组合必须回 None，
 *          否则输入文字时按个 s 就会去存文件。
 */
TEST(ViewShortcuts, ShortcutTableMapsExactlyTheDocumentedKeys)
{
    EXPECT_EQ(shortcutActionFor(Qt::Key_Escape, Qt::NoModifier), ShortcutAction::Close);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Return, Qt::NoModifier), ShortcutAction::Copy);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Enter, Qt::NoModifier), ShortcutAction::Copy);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Z, Qt::ControlModifier), ShortcutAction::Undo);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier), ShortcutAction::Redo);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Y, Qt::ControlModifier), ShortcutAction::Redo);
    EXPECT_EQ(shortcutActionFor(Qt::Key_S, Qt::ControlModifier), ShortcutAction::Save);
    EXPECT_EQ(shortcutActionFor(Qt::Key_D, Qt::ControlModifier), ShortcutAction::Pin);
    EXPECT_EQ(shortcutActionFor(Qt::Key_O, Qt::ControlModifier), ShortcutAction::Ocr);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Delete, Qt::NoModifier), ShortcutAction::DeleteSelection);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Backspace, Qt::NoModifier), ShortcutAction::DeleteSelection);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Left, Qt::NoModifier), ShortcutAction::NudgeSelection);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Down, Qt::ShiftModifier), ShortcutAction::NudgeSelection);
    EXPECT_EQ(shortcutActionFor(Qt::Key_F5, Qt::NoModifier), ShortcutAction::Refresh);

    // 这些组合不归窗口管：文字输入里按 s/z、没有 Ctrl 的 Esc 之外的键都要交回 Qt
    EXPECT_EQ(shortcutActionFor(Qt::Key_S, Qt::NoModifier), ShortcutAction::None);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Z, Qt::NoModifier), ShortcutAction::None);
    EXPECT_EQ(shortcutActionFor(Qt::Key_A, Qt::ControlModifier), ShortcutAction::None);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Escape, Qt::ControlModifier), ShortcutAction::None);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Delete, Qt::ControlModifier), ShortcutAction::None);
    // 带 Ctrl 的方向键留给 Qt 自己用（换焦点那一类），截走就少一条既有行为
    EXPECT_EQ(shortcutActionFor(Qt::Key_Right, Qt::ControlModifier), ShortcutAction::None);
    EXPECT_EQ(shortcutActionFor(Qt::Key_F5, Qt::ControlModifier), ShortcutAction::None);
}

/**
 * @brief 钉住图形操作与层叠那几枚键，以及它们的拒面
 * @details Ctrl+C/V 管图形副本（没选中时复制整图的回退由窗口分派时判，不进这张表）；
 *          Ctrl+Shift+↑/↓ 改一层、Home/End 到两端。Ctrl+↑/↓ 不带 Shift 仍交回 Qt——
 *          行内文字框用它按词移光标，截走就少一条既有行为。
 */
TEST(ViewShortcuts, ShapeAndLayerShortcutsMapExactlyTheDocumentedKeys)
{
    EXPECT_EQ(shortcutActionFor(Qt::Key_C, Qt::ControlModifier), ShortcutAction::CopyShape);
    EXPECT_EQ(shortcutActionFor(Qt::Key_V, Qt::ControlModifier), ShortcutAction::PasteShape);
    EXPECT_EQ(shortcutActionFor(Qt::Key_P, Qt::ControlModifier), ShortcutAction::Print);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Up, Qt::ControlModifier | Qt::ShiftModifier), ShortcutAction::RaiseSelection);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Down, Qt::ControlModifier | Qt::ShiftModifier), ShortcutAction::LowerSelection);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Home, Qt::ControlModifier | Qt::ShiftModifier), ShortcutAction::SendToBack);
    EXPECT_EQ(shortcutActionFor(Qt::Key_End, Qt::ControlModifier | Qt::ShiftModifier), ShortcutAction::BringToFront);

    EXPECT_EQ(shortcutActionFor(Qt::Key_C, Qt::ControlModifier | Qt::ShiftModifier), ShortcutAction::None);
    EXPECT_EQ(shortcutActionFor(Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier), ShortcutAction::None);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Home, Qt::ControlModifier), ShortcutAction::None) << "Ctrl+Home 不带 Shift 不该改层序";
    EXPECT_EQ(shortcutActionFor(Qt::Key_End, Qt::ControlModifier), ShortcutAction::None);
    EXPECT_EQ(shortcutActionFor(Qt::Key_Up, Qt::ControlModifier), ShortcutAction::None) << "Ctrl+↑ 留给行内文字框按词移光标";
    EXPECT_EQ(shortcutActionFor(Qt::Key_Down, Qt::ControlModifier), ShortcutAction::None);
    EXPECT_EQ(shortcutActionFor(Qt::Key_C, Qt::NoModifier), ShortcutAction::None) << "裸 c 不归这张表：它没绑任何动作";
    EXPECT_EQ(shortcutActionFor(Qt::Key_P, Qt::NoModifier), ShortcutAction::None) << "裸 P 是画笔工具的字母键，打印只认 Ctrl+P";
}

/**
 * @brief 钉住字母键位与清册同解，且只认按下就相等的那一颗
 * @details 键位住在 Gui/Controls/AppShortcuts.h 那份清册里（默认那颗就是登记表的字母），界面提示与按键分派读的是同一处：
 *          十三档逐个钉住，再钉两位拒绝面——没绑工具的字母不许换工具，带修饰键的组合也不许
 *          （Ctrl+Z 里的 z 若当成字母键位，撤销就变成换工具）。
 */
TEST(ViewShortcuts, ToolShortcutTableMapsEveryRegisteredTool)
{
    // 一份独占的空配置：这条判的是「没人改过键」那一档，所以清册要现读默认的十三颗
    const auto      iniPath = std::filesystem::temp_directory_path() / std::format("GyanisScribe-ToolKeys-{}.ini", ::testing::UnitTest::GetInstance()->current_test_info()->name());
    std::error_code ignored;
    std::filesystem::remove(iniPath, ignored);
    const SettingsStore settings{iniPath};

    EXPECT_EQ(toolShortcutFor(Qt::Key_R, Qt::NoModifier, settings), ToolKind::Rectangle);
    EXPECT_EQ(toolShortcutFor(Qt::Key_E, Qt::NoModifier, settings), ToolKind::Ellipse);
    EXPECT_EQ(toolShortcutFor(Qt::Key_A, Qt::NoModifier, settings), ToolKind::Arrow);
    EXPECT_EQ(toolShortcutFor(Qt::Key_P, Qt::NoModifier, settings), ToolKind::Pen);
    EXPECT_EQ(toolShortcutFor(Qt::Key_H, Qt::NoModifier, settings), ToolKind::Highlight);
    EXPECT_EQ(toolShortcutFor(Qt::Key_M, Qt::NoModifier, settings), ToolKind::Mosaic);
    EXPECT_EQ(toolShortcutFor(Qt::Key_T, Qt::NoModifier, settings), ToolKind::Text);
    EXPECT_EQ(toolShortcutFor(Qt::Key_N, Qt::NoModifier, settings), ToolKind::Number);
    EXPECT_EQ(toolShortcutFor(Qt::Key_L, Qt::NoModifier, settings), ToolKind::Line);
    EXPECT_EQ(toolShortcutFor(Qt::Key_B, Qt::NoModifier, settings), ToolKind::Blur);
    EXPECT_EQ(toolShortcutFor(Qt::Key_X, Qt::NoModifier, settings), ToolKind::Eraser);
    EXPECT_EQ(toolShortcutFor(Qt::Key_G, Qt::NoModifier, settings), ToolKind::Polyline);
    EXPECT_EQ(toolShortcutFor(Qt::Key_F, Qt::NoModifier, settings), ToolKind::Magnifier);

    EXPECT_FALSE(toolShortcutFor(Qt::Key_S, Qt::NoModifier, settings).has_value()) << "s 没绑任何工具，不该把当前工具换掉";
    EXPECT_FALSE(toolShortcutFor(Qt::Key_Z, Qt::NoModifier, settings).has_value()) << "z 只归 Ctrl+Z 那一档用";
    EXPECT_FALSE(toolShortcutFor(Qt::Key_T, Qt::ControlModifier, settings).has_value()) << "带修饰键的字母要交回原组合，不能当成换工具";
    EXPECT_FALSE(toolShortcutFor(Qt::Key_Escape, Qt::NoModifier, settings).has_value()) << "非字母键不该落进这张表";
}

/**
 * @brief 钉住「用户在设置页换过一颗键」之后分派当场跟着换
 * @details 这条钉的是「键位只住在清册一处」：画笔换成 K 之后 K 换画笔、P 不再换画笔，
 *          两处只要有一处还读默认值，按钮提示与按下的结果就分家。
 *          顺带钉两位边界：换成带修饰键的组合也算（那一颗组合从此归这一档），
 *          填歪的那一串落回默认那颗而不是替用户猜一颗键。
 */
TEST(ViewShortcuts, ReboundToolKeyFollowsTheRegistry)
{
    const auto      iniPath = std::filesystem::temp_directory_path() / std::format("GyanisScribe-ToolKeys-{}.ini", ::testing::UnitTest::GetInstance()->current_test_info()->name());
    std::error_code ignored;
    std::filesystem::remove(iniPath, ignored);
    SettingsStore settings{iniPath};

    ASSERT_TRUE(settings.setValue(GyanisScribe::Gui::appShortcutKey("Annotation/Pen").toStdString(), QStringLiteral("K")).has_value()) << "写入失败";
    EXPECT_EQ(toolShortcutFor(Qt::Key_K, Qt::NoModifier, settings), ToolKind::Pen);
    EXPECT_FALSE(toolShortcutFor(Qt::Key_P, Qt::NoModifier, settings).has_value()) << "换走之后，旧那颗键不该还认这一档";

    ASSERT_TRUE(settings.setValue(GyanisScribe::Gui::appShortcutKey("Annotation/Text").toStdString(), QStringLiteral("Ctrl+K")).has_value()) << "写入失败";
    EXPECT_EQ(toolShortcutFor(Qt::Key_K, Qt::ControlModifier, settings), ToolKind::Text) << "换成组合键也算：整颗组合相等就命中";
    EXPECT_FALSE(toolShortcutFor(Qt::Key_T, Qt::NoModifier, settings).has_value()) << "文字换走之后 T 不再切工具";

    ASSERT_TRUE(settings.setValue(GyanisScribe::Gui::appShortcutKey("Annotation/Arrow").toStdString(), QStringLiteral("Ctrl+")).has_value()) << "写入失败";
    EXPECT_EQ(toolShortcutFor(Qt::Key_A, Qt::NoModifier, settings), ToolKind::Arrow) << "填歪的那一档要落回默认键";
}

/**
 * @brief 钉住按字母换工具时，引擎与按钮态一起跟上
 * @details 引擎是真源：只改按钮不改引擎，按 T 之后画出来的还是矩形；只改引擎不改按钮，
 *          屏幕上亮着的是另一档。两处必须同一批到位。
 */
TEST_F(AnnotationWindowFixture, LetterKeySwitchesToolInEngineAndToolbarTogether)
{
    auto window = makeWindow();

    // 登记表里文字排第 8 枚（下标 7）：选择、矩形、椭圆、箭头、画笔、高亮、马赛克、文字
    pressKeyOn(*window, Qt::Key_T);
    EXPECT_EQ(engine().activeTool(), ToolKind::Text) << "按 T 没换成文字工具";
    EXPECT_TRUE(window->toolbar().toolButtonAt(7)->isChecked()) << "引擎换了工具，按钮还亮在原来那一档";
    EXPECT_FALSE(window->toolbar().toolButtonAt(0)->isChecked()) << "两枚工具按钮同时亮着，用户看不出自己在用哪一档";

    // Ctrl+Z 走的还是撤销那一条：没有可撤的一步也不该顺手把当前工具改掉
    pressKeyOn(*window, Qt::Key_Z, Qt::ControlModifier);
    EXPECT_EQ(engine().activeTool(), ToolKind::Text) << "Ctrl+Z 把当前工具改走了";
}

/**
 * @brief 钉住按字母换工具时，落笔用的是那一档自己记着的颜色
 * @details 工具栏按钮那条路会经 toolChanged 把整套参数写回引擎；键盘换工具不点按钮，
 *          少了这一步就成了「按钮亮着箭头、画出来还是矩形那支红」。判据落在两处：
 *          工具栏色块显示的色，和真正画下去的像素。
 */
TEST_F(AnnotationWindowFixture, KeyboardToolSwitchAdoptsThatToolsRememberedColor)
{
    auto window = makeWindow();

    const auto toolButton = [&window](const QString &label) -> QToolButton *
    {
        for (auto *candidate: window->toolbar().findChildren<QToolButton *>())
        {
            if (candidate->accessibleName() == label)
            {
                return candidate;
            }
        }
        return nullptr;
    };
    const auto pickColor = [&window](const QString &label)
    {
        auto *menu = window->toolbar().findChild<QMenu *>(QStringLiteral("annotationColorMenu"));
        ASSERT_NE(menu, nullptr) << "工具栏上没有颜色菜单";
        QMetaObject::invokeMethod(menu, "aboutToShow", Qt::DirectConnection);
        for (auto *swatch: menu->findChildren<QToolButton *>())
        {
            if (swatch->accessibleName() == label)
            {
                swatch->click();
                return;
            }
        }
        ADD_FAILURE() << "颜色菜单里没有「" << label.toStdString() << "」这一格";
    };

    // 箭头记蓝、矩形记红：各点一次按钮挑色，这两格就各自记下了
    auto *arrowButton = toolButton(QString::fromUtf8("箭头"));
    ASSERT_NE(arrowButton, nullptr) << "工具栏上找不到箭头按钮";
    arrowButton->click();
    pickColor(QString::fromUtf8("颜色 5"));
    auto *rectangleButton = toolButton(QString::fromUtf8("矩形"));
    ASSERT_NE(rectangleButton, nullptr) << "工具栏上找不到矩形按钮";
    rectangleButton->click();
    pickColor(QString::fromUtf8("颜色 1"));
    ASSERT_EQ(window->toolbar().currentColor(), GyanisScribe::Core::kAnnotationPaletteColors[0]);

    // 键盘切回箭头：工具栏该拿回箭头那格蓝
    pressKeyOn(*window, Qt::Key_A);
    ASSERT_EQ(engine().activeTool(), ToolKind::Arrow) << "按 A 没换成箭头工具";
    EXPECT_EQ(window->toolbar().currentColor(), GyanisScribe::Core::kAnnotationPaletteColors[4])
            << "键盘换工具只换了工具，没沿用箭头那格色";

    // 真画一条：杆身中点在物理 (200,160)，逻辑 (20,80)-(180,80)，画布倍比 2
    engine().beginStroke(QPoint(20, 80));
    engine().moveStroke(QPoint(180, 80));
    ASSERT_TRUE(engine().endStroke().has_value());
    EXPECT_EQ(engine().exportImage().pixelColor(200, 160), GyanisScribe::Core::kAnnotationPaletteColors[4])
            << "键盘换工具后箭头仍按矩形那格红落笔：默认画笔参数没跟着下发";
}

/**
 * @brief 钉住工具按钮的提示里带着那枚字母
 * @details 键位只在登记表写一处，界面提示必须跟着它走：漏了提示等于功能存在但没人找得到。
 *          无障碍名要保持工具本名——读屏报「矩形 (R)」会把键位念成名字的一部分。
 */
TEST_F(AnnotationWindowFixture, ToolButtonTooltipsCarryTheirShortcutLetter)
{
    auto window = makeWindow();

    EXPECT_EQ(window->toolbar().toolButtonAt(0)->toolTip(), QString::fromUtf8("选择 (V)"));
    EXPECT_EQ(window->toolbar().toolButtonAt(1)->toolTip(), QString::fromUtf8("矩形 (R)"));
    EXPECT_EQ(window->toolbar().toolButtonAt(7)->toolTip(), QString::fromUtf8("文字 (T)"));
    EXPECT_EQ(window->toolbar().toolButtonAt(0)->accessibleName(), QString::fromUtf8("选择"));
}

/**
 * @brief 钉住选中项的包围盒随选中走
 * @details 界面画选框只问引擎要矩形，所以这条是「界面拿得到正确位置」的判据：
 *          左上角落在起笔处，右下角按线宽余量覆盖到收笔处。
 */
TEST_F(AnnotationWindowFixture, SelectionBoundsFollowTheSelectedShape)
{
    engine().beginStroke({10, 10});
    engine().moveStroke({60, 40});
    const auto settled = engine().endStroke();
    ASSERT_TRUE(settled.has_value()) << settled.error().message;
    // 引擎收笔时不会自己选中（返回值与「当前选中」是两件事），选中由界面决定
    ASSERT_TRUE(engine().selectionBounds() == std::nullopt) << "没选中的时候也要返回矩形，界面就会画出个凭空的选框";
    ASSERT_TRUE(engine().select(*settled).has_value());

    const auto bounds = engine().selectionBounds();
    ASSERT_TRUE(bounds.has_value());
    EXPECT_EQ(bounds->topLeft(), QPoint(10, 10));
    EXPECT_GE(bounds->bottomRight().x(), 60);
    EXPECT_GE(bounds->bottomRight().y(), 40);
    EXPECT_LE(bounds->width(), 60 + 8) << "外扩过头说明包围盒算法与线宽脱了钩";
}

/**
 * @brief 钉住画笔在途时只刷新笔迹扫过的那一块
 * @details 在途图形不进 contentBounds，从前每个 mouseMove 都是整窗 update()：
 *          4K 画布上拖一条线，每一帧都要重铺整张底图。这条用例看脏区本身——
 *          整窗重绘时这里会读到 200x100 的整块，优化回去就再也看不出来。
 */
TEST_F(AnnotationWindowFixture, InFlightStrokeRepaintsOnlyTheStripItCovers)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);
    // 没显示过的控件不会走 paintEvent：update() 只会积着，读不到脏区。开一扇真窗口（离屏也行）
    view.show();
    QApplication::processEvents();
    const auto send = [&view](const QEvent::Type type, const QPoint position)
    {
        QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&view, &event);
    };

    send(QEvent::MouseButtonPress, QPoint{10, 10});
    send(QEvent::MouseMove, QPoint{60, 50});
    QApplication::processEvents();

    const auto first = view.lastPaintRegionForTesting().boundingRect();
    ASSERT_FALSE(first.isEmpty()) << "拖动途中一帧都没画，生成出来的图形会停在起笔那一点上";
    EXPECT_TRUE(first.contains(QRect{10, 10, 50, 40})) << "笔迹扫过的那一块没被刷到，拖动途中会看到残缺的框";
    EXPECT_LT(first.width() * first.height(), view.width() * view.height() / 2) << "还是在整窗重绘：这个数明显小于视图面积才算真的窄了";

    // 往回拖：旧位置那一块也要跟着刷，否则上一次画出来的框会留在画布上
    send(QEvent::MouseMove, QPoint{20, 80});
    QApplication::processEvents();

    const auto second = view.lastPaintRegionForTesting().boundingRect();
    EXPECT_TRUE(second.contains(QRect{10, 10, 50, 40})) << "旧笔迹所在的那一块没并进脏区，往回拖会留下残影";
    EXPECT_LT(second.width() * second.height(), view.width() * view.height() / 2) << "往回拖时又退回整窗重绘了";

    send(QEvent::MouseButtonRelease, QPoint{20, 80});
    QApplication::processEvents();
}

/**
 * @brief 钉住视图的鼠标三拍确实走完了画一条图形
 * @details 合成事件按视图坐标发：这条同时验坐标换算、起笔/行进/收笔的顺序、
 *          以及「刚画完的那条被选中」——三段里任何一段接错，用户看到的就是画不出或拖不动。
 */
TEST_F(AnnotationWindowFixture, ViewDragsOutARectangleAndSelectsIt)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);
    // 画布逻辑 200x100 放进 200x100 的视图：按 1:1 摆，控件坐标就是逻辑坐标
    const auto press   = QPoint{10, 10};
    const auto release = QPoint{60, 50};

    for (const auto &[type, position]: {std::pair{QEvent::MouseButtonPress, press}, std::pair{QEvent::MouseMove, QPoint{35, 30}}, std::pair{QEvent::MouseButtonRelease, release}})
    {
        QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&view, &event);
    }

    EXPECT_FALSE(engine().selectionBounds().has_value()) << "画完就自动选中了：新图形一落笔就带上虚线框与手柄";
    EXPECT_TRUE(engine().canUndo()) << "这一笔没进撤销栈";

    // 图形得真落在画布上：手动选中那一条，包围盒该覆盖起笔到收笔
    const auto hit = engine().selectionAt(QPoint{10, 10});
    ASSERT_TRUE(hit.has_value()) << "画出来的矩形点不中，坐标换算或三拍顺序至少有一段没接对";
    ASSERT_TRUE(engine().select(*hit).has_value());
    const auto bounds = engine().selectionBounds();
    ASSERT_TRUE(bounds.has_value());
    // 控件 (10,10) 与 (60,50) 就是画布上的同一点
    EXPECT_EQ(bounds->topLeft(), QPoint(10, 10));
    EXPECT_GE(bounds->bottomRight().y(), 50);
}

/**
 * @brief 钉住没选中与取消选中时包围盒为空
 * @details 空包围盒要真返回空：界面把 nullopt 当成 0x0 矩形画，就会在左上角多出一个假选框
 */

/**
 * @brief 画到一半按字母换工具，松手不能把旧工具的半途笔迹用新工具落成图形
 * @details 键盘换档经过工具栏桥进引擎；引擎撤掉旧工具的在途图形，视图也必须撤掉自己的
 *          起笔状态。否则后续移动与抬起仍会把旧起点喂给新工具的原点，凭空多出一条图形。
 */
TEST_F(AnnotationWindowFixture, ToolSwitchDuringStrokeDoesNotLetTheNextToolCommitAGhost)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas(QSize{200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{100, 100, 200, 100});
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    const auto send = [view](const QEvent::Type type, const QPoint &position, const Qt::MouseButtons buttons)
    {
        QMouseEvent event{type, QPointF{position}, view->mapToGlobal(position), Qt::LeftButton, buttons, Qt::NoModifier};
        QApplication::sendEvent(view, &event);
    };

    send(QEvent::MouseButtonPress, QPoint{20, 20}, Qt::LeftButton);
    send(QEvent::MouseMove, QPoint{60, 40}, Qt::LeftButton);
    ASSERT_TRUE(engine().pendingStrokeBounds().has_value()) << "用例前提：旧工具正在画一条矩形";

    pressKeyOn(*window, Qt::Key_E);
    ASSERT_EQ(engine().activeTool(), ToolKind::Ellipse);
    EXPECT_FALSE(engine().pendingStrokeBounds().has_value()) << "换工具后旧工具的在途矩形还留着";
    EXPECT_FALSE(engine().canUndo()) << "换工具不该把未落定的矩形提交进撤销栈";

    send(QEvent::MouseMove, QPoint{120, 80}, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, QPoint{120, 80}, Qt::NoButton);
    QApplication::processEvents();
    EXPECT_FALSE(engine().pendingStrokeBounds().has_value()) << "松手后仍有新工具的在途图形";
    EXPECT_FALSE(engine().contentBounds().has_value()) << "换工具后凭空落成了一条从未用新工具画过的图形";
    EXPECT_FALSE(engine().canUndo()) << "幽灵图形进了撤销栈";
}

TEST_F(AnnotationWindowFixture, SelectionBoundsIsEmptyWithoutSelection)
{
    EXPECT_FALSE(engine().selectionBounds().has_value());

    engine().beginStroke({5, 5});
    engine().moveStroke({45, 35});
    ASSERT_TRUE(engine().endStroke().has_value());
    EXPECT_FALSE(engine().selectionBounds().has_value());
}

/**
 * @brief 钉住「分派表认得方向键」之后确实接到了引擎：一格 1 像素，Shift 那档 10 像素
 * @details 只测映射证不了接线：窗口没把这一格交给引擎时，键表照样全绿而界面上按了没反应。
 *          这条用一扇真的窗口投事件，再回头问引擎要选中项的包围盒。
 */
TEST_F(AnnotationWindowFixture, ArrowKeysNudgeTheSelectedShape)
{
    auto       window = makeWindow();
    const auto before = drawAndSelect({10, 10}, {60, 40});
    ASSERT_TRUE(before.has_value());

    pressKeyOn(*window, Qt::Key_Right);
    const auto oneStep = engine().selectionBounds();
    ASSERT_TRUE(oneStep.has_value());
    EXPECT_EQ(oneStep->topLeft(), before->topLeft() + QPoint(1, 0)) << "一次方向键没挪一格";

    pressKeyOn(*window, Qt::Key_Down, Qt::ShiftModifier);
    const auto coarse = engine().selectionBounds();
    ASSERT_TRUE(coarse.has_value());
    EXPECT_EQ(coarse->topLeft(), oneStep->topLeft() + QPoint(0, 10)) << "Shift 那一档该走大步，仍是一格都不许少";

    // 带 Ctrl 的方向键不归微调管：交回 Qt 之后这里的包围盒必须一动不动
    pressKeyOn(*window, Qt::Key_Left, Qt::ControlModifier);
    EXPECT_EQ(engine().selectionBounds(), coarse) << "Ctrl+方向键被截去做了微调";
}

/**
 * @brief 拒绝面：没有选中项时方向键不产出位移，也不往撤销栈里塞空动作
 * @details 引擎这条路径本来就要拒绝（文案写明「请先点中要移动的那一条」），
 *          但栈里多出一条空动作会让下一次 Ctrl+Z 撤掉一个看不见的东西。
 */
TEST_F(AnnotationWindowFixture, ArrowKeysWithoutASelectionMoveNothing)
{
    auto window = makeWindow();

    pressKeyOn(*window, Qt::Key_Right);
    pressKeyOn(*window, Qt::Key_Down, Qt::ShiftModifier);

    EXPECT_FALSE(engine().selectionBounds().has_value()) << "没选中项却被挪出了一个包围盒";
    EXPECT_FALSE(engine().canUndo()) << "这两次按键各往撤销栈塞了一条空动作";
}

/**
 * @brief 钉住「双击一条已放下的文字」真的原地打开来改
 * @details 走的是真事件：双击 → 输入框带着原文出现 → 改内容 → Ctrl+回车提交。
 *          判据落在引擎那一份内容上，而不是输入框的显示——界面把框填对了但没提交，
 *          用户看到的仍然是旧文字。
 */
TEST_F(AnnotationWindowFixture, DoubleClickReEditsPlacedText)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);
    // 画布逻辑 200×100 放进 200×100 的视图：1:1 摆，控件坐标就是逻辑坐标
    ASSERT_TRUE(engine().setActiveTool(GyanisScribe::Core::ToolKind::Text).has_value());
    engine().beginStroke(QPoint(20, 20));
    ASSERT_TRUE(engine().setPendingText(QStringLiteral("AB")).has_value());
    const auto placed = engine().endStroke();
    ASSERT_TRUE(placed.has_value()) << placed.error().message;
    ASSERT_TRUE(engine().select(*placed).has_value());

    const auto bounds = engine().selectionBounds();
    ASSERT_TRUE(bounds.has_value());
    const QPoint widgetCenter{bounds->center().x() + 1, bounds->center().y() + 1};

    QMouseEvent doubleClick{QEvent::MouseButtonDblClick, QPointF{widgetCenter}, QPointF{widgetCenter}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(&view, &doubleClick);

    auto *editor = view.findChild<QTextEdit *>();
    ASSERT_NE(editor, nullptr) << "双击一条文字没有打开输入框";
    EXPECT_EQ(editor->toPlainText(), QStringLiteral("AB")) << "输入框没带着原文打开，用户得重打一遍";

    editor->setPlainText(QStringLiteral("CD"));
    pressKeyOn(*editor, Qt::Key_Return, Qt::ControlModifier);

    EXPECT_EQ(engine().textOfSelection().value_or(QString{}), QStringLiteral("CD")) << "Ctrl+回车提交没把内容写回那条图形";
    ASSERT_TRUE(engine().undo().has_value());
    EXPECT_EQ(engine().textOfSelection().value_or(QString{}), QStringLiteral("AB")) << "改文字没进撤销栈，Ctrl+Z 回不到改之前";
}

/**
 * @brief 钉住多行输入的分工：回车在框里换行、Ctrl+回车才提交，且提交前引擎里一个字都没动
 * @details 单行时代回车即提交（QLineEdit 的 editingFinished）；多行之后这个分工反过来。
 *          两次判据一次钉住两边——回车后框里多了一行而图形上还是原文（回车若还当提交，
 *          半截内容当场就落定了），Ctrl+回车才把两行一起写回去。
 */
TEST_F(AnnotationWindowFixture, EnterInsertsALineAndControlEnterCommits)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);
    ASSERT_TRUE(engine().setActiveTool(GyanisScribe::Core::ToolKind::Text).has_value());
    engine().beginStroke(QPoint(20, 20));
    ASSERT_TRUE(engine().setPendingText(QStringLiteral("AB")).has_value());
    const auto placed = engine().endStroke();
    ASSERT_TRUE(placed.has_value()) << placed.error().message;
    ASSERT_TRUE(engine().select(*placed).has_value());

    const auto bounds = engine().selectionBounds();
    ASSERT_TRUE(bounds.has_value());
    const QPoint widgetCenter{bounds->center().x() + 1, bounds->center().y() + 1};

    QMouseEvent doubleClick{QEvent::MouseButtonDblClick, QPointF{widgetCenter}, QPointF{widgetCenter}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(&view, &doubleClick);

    auto *editor = view.findChild<QTextEdit *>();
    ASSERT_NE(editor, nullptr) << "双击一条文字没有打开输入框";
    EXPECT_FALSE(editor->textCursor().hasSelection()) << "重编打开时全选了：多行之下按个回车就把原文整段替掉";

    pressKeyOn(*editor, Qt::Key_Return);
    EXPECT_EQ(editor->toPlainText(), QStringLiteral("AB\n")) << "回车没在框里换行";
    EXPECT_EQ(engine().textOfSelection().value_or(QString{}), QStringLiteral("AB")) << "回车把半截内容提交了：多行编辑里它只负责换行";

    editor->moveCursor(QTextCursor::End);
    editor->insertPlainText(QStringLiteral("CD"));

    pressKeyOn(*editor, Qt::Key_Return, Qt::ControlModifier);
    EXPECT_EQ(engine().textOfSelection().value_or(QString{}), QStringLiteral("AB\nCD")) << "Ctrl+回车没把两行都写回那条图形";
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(view.findChild<QTextEdit *>(), nullptr) << "提交之后输入框还挂在视图上";
}

/**
 * @brief 钉住提交时对空行的取舍：尾巴上的空行削掉、中间的空行是内容要留着
 * @details 尾随空行多半是「敲完回车就提交」带出来的，留着会在图形里多出一行空白
 *          （底板与选中框都跟着多一格）；而不挨着末尾的空行是用户分出来的段，
 *          删掉就是把排版改了。
 */
TEST_F(AnnotationWindowFixture, TrailingBlankLinesAreTrimmedButInnerOnesKept)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);
    ASSERT_TRUE(engine().setActiveTool(GyanisScribe::Core::ToolKind::Text).has_value());
    engine().beginStroke(QPoint(20, 20));
    ASSERT_TRUE(engine().setPendingText(QStringLiteral("AB")).has_value());
    const auto placed = engine().endStroke();
    ASSERT_TRUE(placed.has_value()) << placed.error().message;
    ASSERT_TRUE(engine().select(*placed).has_value());

    const auto openEditor = [&view, this]
    {
        // 上一轮收场是 deleteLater：先把欠下的销毁跑掉，免得 findChild 捡到还没死的那一只——
        // 那样后面敲的字全进了僵尸，引擎那几条断言就成了恒真的假绿
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        const auto bounds = engine().selectionBounds();
        if (!bounds.has_value())
        {
            return static_cast<QTextEdit *>(nullptr);
        }
        const QPoint widgetCenter{bounds->center().x() + 1, bounds->center().y() + 1};
        QMouseEvent  doubleClick{QEvent::MouseButtonDblClick, QPointF{widgetCenter}, QPointF{widgetCenter}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(&view, &doubleClick);
        EXPECT_EQ(view.findChildren<QTextEdit *>().size(), 1) << "视图里同时活着的输入框不止一只，下面的判据可能打在僵尸身上";
        return view.findChild<QTextEdit *>();
    };

    auto *editor = openEditor();
    ASSERT_NE(editor, nullptr) << "双击一条文字没有打开输入框";
    editor->setPlainText(QStringLiteral("A\n\nB"));
    pressKeyOn(*editor, Qt::Key_Return, Qt::ControlModifier);
    EXPECT_EQ(engine().textOfSelection().value_or(QString{}), QStringLiteral("A\n\nB")) << "中间的空行被削掉了，用户分的段没了";

    editor = openEditor();
    ASSERT_NE(editor, nullptr) << "第二次双击没有重开输入框";
    editor->setPlainText(QStringLiteral("A\n\nB\n\n"));
    pressKeyOn(*editor, Qt::Key_Return, Qt::ControlModifier);
    EXPECT_EQ(engine().textOfSelection().value_or(QString{}), QStringLiteral("A\n\nB")) << "尾巴上的空行落了地，图形里多出一行空白";
}

/**
 * @brief 钉住新画一条时的 Esc：输入框收起、画布上不留半个图形、撤销栈里不落东西
 * @details 文字是点一下落的，起笔之后由输入框决定这条算不算数；取消路径上引擎会收一次
 *          空笔（空文本会被判退化而丢弃），这一条就是那个「丢弃」的回归判据。
 */
TEST_F(AnnotationWindowFixture, EscCancelsTheEditorWithoutLeavingAShape)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);
    ASSERT_TRUE(engine().setActiveTool(GyanisScribe::Core::ToolKind::Text).has_value());

    // 画布逻辑 200×100 铺满 200×100 的视图：控件 (20, 20) 落在空白处的画布 (20, 20)
    QMouseEvent press{QEvent::MouseButtonPress, QPointF{20, 20}, QPointF{20, 20}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(&view, &press);

    auto *editor = view.findChild<QTextEdit *>();
    ASSERT_NE(editor, nullptr) << "文字工具下点一下画布没有打开输入框";
    editor->setPlainText(QStringLiteral("AB"));
    pressKeyOn(*editor, Qt::Key_Escape);

    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(view.findChild<QTextEdit *>(), nullptr) << "Esc 之后输入框还挂在视图上";
    EXPECT_FALSE(engine().canUndo()) << "取消掉的那条进了撤销栈（或半截内容落了地）";
}
/**
 * @brief 钉住改号键只在序号工具在用的时候认
 * @details 别的工具在用的时候 `+` 该交回 Qt：它是键盘上的普通字符，不该偷偷改某个工具的档。
 */
TEST_F(AnnotationWindowFixture, NumberKeysAdjustTheNextNumberOnlyForThatTool)
{
    auto window = makeWindow();

    // 换到矩形：`+` 不该动序号
    pressKeyOn(*window, Qt::Key_R);
    const auto before = engine().nextNumber();
    pressKeyOn(*window, Qt::Key_Plus);
    EXPECT_EQ(engine().nextNumber(), before) << "别的工具在用的时候 `+` 改了序号";

    pressKeyOn(*window, Qt::Key_N);
    pressKeyOn(*window, Qt::Key_Plus);
    EXPECT_EQ(engine().nextNumber(), before + 1) << "序号工具在用，`+` 没把下一个号加一";
    pressKeyOn(*window, Qt::Key_Minus);
    EXPECT_EQ(engine().nextNumber(), before) << "`-` 没把号退回来";

    pressKeyOn(*window, Qt::Key_Plus);
    pressKeyOn(*window, Qt::Key_0);
    EXPECT_EQ(engine().nextNumber(), 1) << "`0` 该回到自动口径：一条序号都没有时下一个号是 1";
}

/**
 * @brief 钉住双向箭头开关从工具栏一路走到引擎：点一下按钮，选中的单头箭头当场变双向，撤销回单头
 * @details 窗口把工具栏的五项参数汇成画笔包再下发，这条验的正是「双向」那一项在这条链上：
 *          漏了它按钮会按下去，选中的那条却不动。取样区手算：窗口建起时下发的是工具栏初值
 *          （线宽 4），画布 200x100、倍比 2，起点端上侧的物理 (54..64, 126..128) 一带
 *          在单头箭头下必然是底色（杆身只到 y=124），双向后起点端三角盖到这里。
 */
TEST_F(AnnotationWindowFixture, DoubleArrowToggleFromToolbarReachesTheEngine)
{
    auto window = makeWindow();

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Arrow).has_value());
    engine().beginStroke(QPoint(20, 60));
    engine().moveStroke(QPoint(180, 60));
    const auto arrow = engine().endStroke();
    ASSERT_TRUE(arrow.has_value()) << arrow.error().message;
    ASSERT_TRUE(engine().select(*arrow).has_value());

    const auto countInkAtStartHead = [this]
    {
        const QImage drawn = engine().exportImage();
        int          ink   = 0;
        for (int x = 54; x < 64; ++x)
        {
            for (int y = 126; y < 128; ++y)
            {
                if (drawn.pixelColor(x, y) != QColor(180, 180, 180))
                {
                    ++ink;
                }
            }
        }
        return ink;
    };
    EXPECT_EQ(countInkAtStartHead(), 0) << "单头箭头在起点端的翼区不该有墨";

    QToolButton *doubleButton = nullptr;
    for (auto *candidate: window->toolbar().findChildren<QToolButton *>())
    {
        if (candidate->accessibleName() == QString::fromUtf8("双向箭头"))
        {
            doubleButton = candidate;
            break;
        }
    }
    ASSERT_NE(doubleButton, nullptr) << "工具栏上找不到双向箭头按钮";
    doubleButton->click();

    EXPECT_GT(countInkAtStartHead(), 0) << "按钮点下去了，选中的那条没有跟着变双向：窗口到引擎这条链没接上";
    ASSERT_TRUE(engine().undo().has_value());
    EXPECT_EQ(countInkAtStartHead(), 0) << "撤销没把双向退回单头，改开关没进撤销栈";
}

/**
 * @brief 钉住切工具从窗口一路不改选中图形：工具栏换色只是下一笔用什么
 * @details 箭头与矩形各记一格色，切到箭头时工具栏会沿用箭头那格；旧实现把它发成
 *          colorChanged，桥按用户改样式把选中的矩形刷成新色并压一步撤销。
 *          判据落在像素与撤销步两处：撤销一次该把矩形整条收走，而不是先退颜色。
 */
TEST_F(AnnotationWindowFixture, SwitchingToolFromToolbarKeepsTheSelectedShapeStyle)
{
    auto window = makeWindow();

    const auto toolButton = [&window](const QString &label) -> QToolButton *
    {
        for (auto *candidate: window->toolbar().findChildren<QToolButton *>())
        {
            if (candidate->accessibleName() == label)
            {
                return candidate;
            }
        }
        return nullptr;
    };
    const auto pickColor = [&window](const QString &label)
    {
        auto *menu = window->toolbar().findChild<QMenu *>(QStringLiteral("annotationColorMenu"));
        EXPECT_NE(menu, nullptr) << "工具栏上没有颜色菜单";
        if (menu == nullptr)
        {
            return;
        }
        QMetaObject::invokeMethod(menu, "aboutToShow", Qt::DirectConnection);
        for (auto *swatch: menu->findChildren<QToolButton *>())
        {
            if (swatch->accessibleName() == label)
            {
                swatch->click();
                return;
            }
        }
        ADD_FAILURE() << "颜色菜单里没有「" << label.toStdString() << "」这一格";
    };

    // 箭头记蓝、矩形记红：此刻没有选中项，换色只改默认值
    auto *arrowButton = toolButton(QString::fromUtf8("箭头"));
    ASSERT_NE(arrowButton, nullptr) << "工具栏上找不到箭头按钮";
    arrowButton->click();
    pickColor(QString::fromUtf8("颜色 5"));
    auto *rectangleButton = toolButton(QString::fromUtf8("矩形"));
    ASSERT_NE(rectangleButton, nullptr) << "工具栏上找不到矩形按钮";
    rectangleButton->click();
    pickColor(QString::fromUtf8("颜色 1"));

    engine().beginStroke(QPoint(20, 20));
    engine().moveStroke(QPoint(80, 60));
    const auto box = engine().endStroke();
    ASSERT_TRUE(box.has_value()) << box.error().message;
    ASSERT_TRUE(engine().select(*box).has_value());
    // 画布倍比 2：逻辑 (20,40) 落在物理 (40,80)，与既有像素用例同一个探点
    ASSERT_EQ(engine().exportImage().pixelColor(40, 80), QColor(232, 62, 62)) << "红矩形没画上，后面的对照没有基准";

    // 切到箭头：工具栏沿用箭头那格蓝，但这不是用户对选中矩形的改色
    arrowButton->click();
    EXPECT_EQ(engine().activeTool(), ToolKind::Arrow) << "工具没切过去，这条判据的前提没成立";
    EXPECT_EQ(engine().exportImage().pixelColor(40, 80), QColor(232, 62, 62)) << "切工具把选中矩形刷成了新工具的颜色";

    // 切过来的工具得真按箭头那格参数落笔：按钮显示的是蓝，画出来也得是蓝。
    // 画在矩形下方：逻辑 (20,80)-(180,80)，杆身中点在物理 (200,160)，不与矩形重叠
    engine().beginStroke(QPoint(20, 80));
    engine().moveStroke(QPoint(180, 80));
    const auto arrow = engine().endStroke();
    ASSERT_TRUE(arrow.has_value()) << arrow.error().message;
    EXPECT_EQ(engine().exportImage().pixelColor(200, 160), GyanisScribe::Core::kAnnotationPaletteColors[4])
            << "切工具只换了按钮显示，箭头仍按矩形那格红落笔：桥没把工具栏参数写回默认值";

    // 先撤掉刚画的箭头，再撤一步把矩形整条收走：撤销栈里该只有两次插入，没有改样式那一步
    ASSERT_TRUE(engine().undo().has_value());
    EXPECT_EQ(engine().exportImage().pixelColor(200, 160), QColor(180, 180, 180)) << "这一撤没把刚画的箭头收走";
    ASSERT_TRUE(engine().undo().has_value());
    EXPECT_EQ(engine().exportImage().pixelColor(40, 80), QColor(180, 180, 180)) << "切工具多压了一步改样式，这一撤退的是颜色";
}

/**
 * @brief 钉住高亮加宽按钮从窗口接到引擎：按一下（中→宽）选中的那条跟着加宽
 * @details 画布 400×200、逻辑 200×100：高亮画在逻辑 y=70（物理 140），线宽 8。
 *          窄档（2×）带宽 16 物理格，探点 (320,110) 在带外；宽档（8×）带宽 64，探点进带内。
 *          探点在灰色底上与墨色的差别用「不等于底色」数格子——与双向箭头那条同一套判据。
 */
TEST_F(AnnotationWindowFixture, HighlightWidthCycleFromToolbarReachesTheEngine)
{
    auto window = makeWindow();

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Highlight).has_value());
    ASSERT_TRUE(
            engine().setPenParameters(PenParameters{.color = QColor(255, 255, 0), .lineWidth = 8, .fontSize = 16, .fillStyle = 0, .highlightAlpha = 110, .highlightWidthFactor = 2})
                    .has_value());
    engine().beginStroke(QPoint(20, 70));
    engine().moveStroke(QPoint(180, 70));
    const auto highlight = engine().endStroke();
    ASSERT_TRUE(highlight.has_value()) << highlight.error().message;
    ASSERT_TRUE(engine().select(*highlight).has_value());

    const auto countInkAtProbe = [this]
    {
        const QImage drawn = engine().exportImage();
        int          ink   = 0;
        for (int x = 316; x < 325; ++x)
        {
            for (int y = 106; y < 115; ++y)
            {
                if (drawn.pixelColor(x, y) != QColor(180, 180, 180))
                {
                    ++ink;
                }
            }
        }
        return ink;
    };
    EXPECT_EQ(countInkAtProbe(), 0) << "窄档在探点处不该有墨，后面的对照就没有基准";

    QToolButton *widthButton = nullptr;
    for (auto *candidate: window->toolbar().findChildren<QToolButton *>())
    {
        if (candidate->accessibleName().startsWith(QString::fromUtf8("高亮加宽")))
        {
            widthButton = candidate;
            break;
        }
    }
    ASSERT_NE(widthButton, nullptr) << "工具栏上找不到高亮加宽按钮";
    // 工具栏的默认档是「中」（4×）：点一下到「宽」（8×），探点进带内。
    // 注意别按「窄 → 中 → 宽」来点——从「中」出发两下会绕回「窄」，探点又出带，读数会假装链路没接上
    widthButton->click();

    EXPECT_GT(countInkAtProbe(), 0) << "按钮点下去了，选中的那条没有跟着加宽：窗口到引擎这条链没接上";
}

/**
 * @brief 钉住椭圆形状开关从窗口接到引擎：点开之后新画的高亮两头才有圆帽
 * @details 工具栏默认线宽 4、加宽 4 倍：笔宽 16、圆帽半径 8。端点外 6 逻辑像素处
 *          （物理 252 那一列）圆帽下该有墨、平头下没有；再往外的 268 列圆帽也不该到。
 *          两笔一前一后画在同一条底图上，长出帽沿的那一笔只能是开关按下去的功劳。
 */
TEST_F(AnnotationWindowFixture, EllipticalToggleFromToolbarReachesTheEngine)
{
    auto window = makeWindow();

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Highlight).has_value());
    engine().beginStroke(QPoint(60, 50));
    engine().moveStroke(QPoint(120, 50));
    ASSERT_TRUE(engine().endStroke().has_value());
    EXPECT_EQ(engine().exportImage().pixelColor(252, 100), QColor(180, 180, 180)) << "平头档在探点处就有墨，后面的对照没有基准";

    QToolButton *ellipticalButton = nullptr;
    for (auto *candidate: window->toolbar().findChildren<QToolButton *>())
    {
        if (candidate->accessibleName().startsWith(QString::fromUtf8("椭圆形状")))
        {
            ellipticalButton = candidate;
            break;
        }
    }
    ASSERT_NE(ellipticalButton, nullptr) << "工具栏上找不到椭圆形状按钮";
    ellipticalButton->click();

    engine().beginStroke(QPoint(60, 70));
    engine().moveStroke(QPoint(120, 70));
    ASSERT_TRUE(engine().endStroke().has_value());

    const auto drawn = engine().exportImage();
    EXPECT_NE(drawn.pixelColor(252, 140), QColor(180, 180, 180)) << "开关点下去了，新画的笔迹两头没有圆帽：窗口到引擎这条链没接上";
    EXPECT_EQ(drawn.pixelColor(268, 140), QColor(180, 180, 180)) << "帽沿伸过了自己的半径：圆帽画成了拉长的方块";
}

/**
 * @brief 钉住描边色按钮从窗口接到引擎：点成「白」档之后新画的文字描边才是白的
 * @details 工具栏默认字色是调色板第一格红 (232,62,62)，亮度 147 → 自动档的反差色是黑；
 *          所以判别取「白档」：桥接不上时新字会拿到自动档的黑描边，亮格一个都不会有。
 */
TEST_F(AnnotationWindowFixture, TextStrokeColorFromToolbarReachesTheEngine)
{
    auto window = makeWindow();

    const auto brightIn = [this](const QRect &box)
    {
        const QImage drawn  = engine().exportImage();
        int          bright = 0;
        for (int y = box.top(); y <= box.bottom(); ++y)
        {
            for (int x = box.left(); x <= box.right(); ++x)
            {
                const auto pixel = drawn.pixelColor(x, y);
                if (pixel.red() > 200 && pixel.green() > 200 && pixel.blue() > 200)
                {
                    ++bright;
                }
            }
        }
        return bright;
    };

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Text).has_value());
    engine().beginStroke(QPoint(20, 60));
    ASSERT_TRUE(engine().setPendingText(QStringLiteral("H")).has_value());
    ASSERT_TRUE(engine().endStroke().has_value());
    EXPECT_EQ(brightIn(QRect(20, 10, 280, 180)), 0) << "不打描边时窗口里出了亮格，后面的对照没有基准";

    QToolButton *outlineButton     = nullptr;
    QToolButton *strokeColorButton = nullptr;
    for (auto *candidate: window->toolbar().findChildren<QToolButton *>())
    {
        if (candidate->accessibleName() == QString::fromUtf8("描边"))
        {
            outlineButton = candidate;
        }
        if (candidate->accessibleName() == QString::fromUtf8("描边色"))
        {
            strokeColorButton = candidate;
        }
    }
    ASSERT_NE(outlineButton, nullptr) << "工具栏上找不到描边按钮";
    ASSERT_NE(strokeColorButton, nullptr) << "工具栏上找不到描边色按钮";
    outlineButton->click();
    strokeColorButton->click(); // 自动 → 白

    engine().beginStroke(QPoint(160, 60));
    ASSERT_TRUE(engine().setPendingText(QStringLiteral("H")).has_value());
    ASSERT_TRUE(engine().endStroke().has_value());
    EXPECT_GT(brightIn(QRect(300, 10, 100, 180)), 0) << "按钮点下去了，新画的文字描边不是白的：窗口到引擎这条链没接上";
}

/**
 * @brief 钉住计数组从窗口接到引擎：点过按钮之后落的牌从第 2 组的 1 重新起数
 * @details 先用第 1 组落一条（下一个号变 2），再点「计数组」：引擎的组号与下一个号
 *          同时该换到第 2 组那一套——两处都钉住，桥断在哪一半都跑不掉。
 */
TEST_F(AnnotationWindowFixture, NumberGroupFromToolbarReachesTheEngine)
{
    auto window = makeWindow();

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Number).has_value());
    engine().beginStroke(QPoint(30, 30));
    ASSERT_TRUE(engine().endStroke().has_value());
    EXPECT_EQ(engine().nextNumber(), 2) << "第 1 组落了一条，下一个号该是 2";

    QToolButton *groupButton = nullptr;
    for (auto *candidate: window->toolbar().findChildren<QToolButton *>())
    {
        if (candidate->accessibleName() == QString::fromUtf8("计数组"))
        {
            groupButton = candidate;
            break;
        }
    }
    ASSERT_NE(groupButton, nullptr) << "工具栏上找不到计数组按钮";
    groupButton->click();

    EXPECT_EQ(engine().numberGroup(), 2) << "按钮点下去了，引擎的计数组没跟着切：窗口到引擎这条链没接上";
    EXPECT_EQ(engine().nextNumber(), 1) << "切到第 2 组之后下一个号该回到 1";
}

/**
 * @brief 钉住开窗摆放：窗口落在刚截下来的那块桌面上，尺寸取画布与屏幕的较小者
 * @details 原位摆放让用户框的和看到的重合；摆放本身由布局纯函数算，这里钉的是窗口真的
 *          按它摆了，而不是还按画布尺寸直接开窗。
 */
TEST_F(AnnotationWindowFixture, StartAnnotationPlacesAWindowAtTheCaptureRegion)
{
    auto window   = makeWindow();
    auto captured = makeCanvas({200, 100});
    window->startAnnotation(captured, QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{800, 400, 200, 100});
    ASSERT_TRUE(window->isVisible());

    EXPECT_EQ(window->geometry(), QRect(800, 400, 200, 100)) << "窗口没有压在截下来的那块区域上";
}

/**
 * @brief 钉住整屏开窗：整屏区域铺满屏幕，不按帧上那点逻辑区域缩
 * @details 整屏截图与最大化窗口的帧尺寸一样，只有入口知道这一轮是整屏；开窗要用传进来的
 *          整屏区域，不能被帧上的逻辑区域带偏。
 */
TEST_F(AnnotationWindowFixture, FullScreenStartFillsTheScreen)
{
    auto window   = makeWindow();
    auto captured = makeCanvas({1920, 1080}, 1.0);
    window->startAnnotation(captured, QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 1920, 1080});
    ASSERT_TRUE(window->isVisible());

    EXPECT_EQ(window->geometry(), QRect(0, 0, 1920, 1080)) << "整屏截图没有铺满屏幕";
}

/**
 * @brief 钉住没有区域的空白画布：居中在可用区里，不按某个角落开窗
 * @details 空白画布不来自桌面上的任何一块，没有原位可对齐；居中按可用区算才不会压到任务栏。
 */
TEST_F(AnnotationWindowFixture, BlankStartCentersInAvailable)
{
    auto window   = makeWindow();
    auto captured = makeCanvas({200, 100});
    window->startAnnotation(captured, QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{});
    ASSERT_TRUE(window->isVisible());

    EXPECT_EQ(window->geometry(), QRect(860, 470, 200, 100)) << "空白画布没有居中在可用区";
}

/**
 * @brief 钉住长图开窗：纵向只到屏高，横向跟着区域左边走
 * @details 长图比屏高得多，整块摆进去会伸出屏幕；窗口取屏高，画布多出来的部分靠平移看。
 */
TEST_F(AnnotationWindowFixture, LongStartStopsAtScreenHeight)
{
    auto window   = makeWindow();
    auto captured = makeCanvas({600, 5000}, 1.0);
    window->startAnnotation(captured, QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{100, 100, 600, 5000});
    ASSERT_TRUE(window->isVisible());

    EXPECT_EQ(window->geometry(), QRect(100, 0, 600, 1080)) << "长图窗口没有停在屏高上";
}

/**
 * @brief 钉住刷新截图的窗口两半：F5 只发无参请求，refreshCapture 换底图保标注
 * @details 抓哪块屏、哪块区域由协调器自己记：窗口不再报屏名与区域，只报「要刷新」。
 *          换帧那一半仍要保住画好的标注，宿主抓回来经 refreshCapture 换上去。
 */
TEST_F(AnnotationWindowFixture, RefreshShortcutRequestsWithoutArguments)
{
    auto window = makeWindow();

    auto captured          = makeCanvas({200, 100});
    captured.screenName    = QStringLiteral("FakeScreen-9");
    captured.logicalRegion = QRect(40, 50, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(40, 50, 200, 100));

    QSignalSpy spy{window.get(), &AnnotationWindow::refreshRequested};

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Rectangle).has_value());
    engine().beginStroke(QPoint(20, 20));
    engine().moveStroke(QPoint(80, 60));
    ASSERT_TRUE(engine().endStroke().has_value());

    pressKeyOn(*window, Qt::Key_F5);
    EXPECT_EQ(spy.count(), 1) << "F5 没发出刷新请求";

    // 宿主把新帧送回来：底图换了、画的那条还在（物理探测：逻辑坐标乘 2）
    auto fresh = makeCanvas({200, 100});
    fresh.image.fill(QColor(0, 0, 255));
    fresh.screenName    = captured.screenName;
    fresh.logicalRegion = captured.logicalRegion;
    window->refreshCapture(fresh);

    const auto drawn = engine().exportImage();
    EXPECT_EQ(drawn.pixelColor(300, 160), QColor(0, 0, 255)) << "新底图没换上";
    // 字色取的是工具栏调色板第一格（桥构造时就把整套参数压给了引擎），不是引擎自带的纯红
    EXPECT_EQ(drawn.pixelColor(40, 80), QColor(232, 62, 62)) << "刷新把画好的标注抹掉了：该走 refreshCanvas 而不是 loadCanvas";
}

/**
 * @brief 钉住线型按钮从窗口接到引擎：点一下（实线→虚线），选中的那条断口就出来了
 * @details 画布逻辑 200×100 放进 400×200 的视图：一条逻辑 (20,50)-(180,50) 的横线；
 *          判据量与引擎级那条同一套——同一段里「有墨的列数」，改档之后变小。
 */
TEST_F(AnnotationWindowFixture, LineStyleCycleFromToolbarReachesTheEngine)
{
    auto window = makeWindow();

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Line).has_value());
    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0}).has_value());
    engine().beginStroke(QPoint(20, 50));
    engine().moveStroke(QPoint(180, 50));
    const auto line = engine().endStroke();
    ASSERT_TRUE(line.has_value()) << line.error().message;
    ASSERT_TRUE(engine().select(*line).has_value());

    const auto inkedColumns = [this]
    {
        const QImage drawn = engine().exportImage();
        int          ink   = 0;
        for (int x = 40; x <= 360; ++x)
        {
            for (int dy = -8; dy <= 8; ++dy)
            {
                if (drawn.pixelColor(x, 100 + dy) != QColor(180, 180, 180))
                {
                    ++ink;
                    break;
                }
            }
        }
        return ink;
    };

    const int solid = inkedColumns();
    ASSERT_GT(solid, 250) << "实线没铺满，后面的对照没有基准";

    QToolButton *styleButton = nullptr;
    for (auto *candidate: window->toolbar().findChildren<QToolButton *>())
    {
        if (candidate->accessibleName() == QString::fromUtf8("线型"))
        {
            styleButton = candidate;
            break;
        }
    }
    ASSERT_NE(styleButton, nullptr) << "工具栏上找不到线型按钮";
    styleButton->click(); // 实线 → 虚线

    EXPECT_LT(inkedColumns(), solid) << "按钮点下去了，选中的那条线还是满的：窗口到引擎这条链没接上";
}

/**
 * @brief 钉住箭头款式与大小两枚按钮从窗口接到引擎：点一下，选中的那条跟着变
 * @details 画布逻辑 200×100 放进 400×200 的视图（2 倍），箭头尖在逻辑 (140, 50) → 物理 (280, 100)。
 *          探点全按工具栏自己的读数算几何——按按钮时桥会把工具栏整套参数（含线宽）下发给选中项，
 *          所以起点线宽就取工具栏那一档，点击前后只差款式/大小这一个变量。
 *          款式探点取三角的重心（离尖 2/3 纵深处）：实心有芯、空心透白、开口是伸到尖上的杆（有墨）。
 *          大小探点取「中档头够不着、大档头够得着」的一列（两档纵深的中间）：只有杆 vs 切到头的芯。
 */
TEST_F(AnnotationWindowFixture, ArrowHeadButtonsFromToolbarReachTheEngine)
{
    auto window = makeWindow();

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Arrow).has_value());
    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = window->toolbar().currentWidth(), .fontSize = 16, .fillStyle = 0}).has_value());
    engine().beginStroke(QPoint(20, 50));
    engine().moveStroke(QPoint(140, 50));
    const auto arrow = engine().endStroke();
    ASSERT_TRUE(arrow.has_value()) << arrow.error().message;
    ASSERT_TRUE(engine().select(*arrow).has_value());

    // 张角 60°（两翼各与杆成 30°）、头长 = 大小档 × 线宽：都按工具栏读数现算，物理像素 = 逻辑 × 2
    constexpr double kHalfAngle  = 30.0 * std::numbers::pi / 180.0;
    const qreal      scale       = window->toolbar().currentArrowHeadScale();
    const qreal      headLength  = scale * static_cast<qreal>(window->toolbar().currentWidth()) * 2.0;
    const qreal      headDepth   = headLength * std::cos(kHalfAngle);
    const int        tipX        = 280;
    const int        interiorX   = tipX - static_cast<int>(std::lround(headDepth * 2.0 / 3.0));
    const int        outsideMidX = tipX - static_cast<int>(std::lround(headDepth * (1.0 + GyanisScribe::Core::kArrowHeadScales.back() / scale) / 2.0));

    const auto innerInk = [this, interiorX]
    {
        const QImage drawn = engine().exportImage();
        int          ink   = 0;
        for (int x = interiorX - 1; x <= interiorX + 1; ++x)
        {
            for (int y = 99; y <= 101; ++y)
            {
                if (drawn.pixelColor(x, y) != QColor(180, 180, 180))
                {
                    ++ink;
                }
            }
        }
        return ink;
    };
    ASSERT_GT(innerInk(), 0) << "实心档在头的重心处没有芯，后面的对照没有基准（探点几何与线宽档对不上了）";

    const auto buttonLabelled = [&window](const QString &prefix) -> QToolButton *
    {
        for (auto *candidate: window->toolbar().findChildren<QToolButton *>())
        {
            if (candidate->accessibleName().startsWith(prefix))
            {
                return candidate;
            }
        }
        return nullptr;
    };

    auto *styleButton = buttonLabelled(QString::fromUtf8("箭头样式"));
    ASSERT_NE(styleButton, nullptr) << "工具栏上找不到箭头样式按钮";
    styleButton->click(); // 实心 → 空心
    EXPECT_EQ(innerInk(), 0) << "点成空心之后头里还有芯：款式按钮到引擎这条链没接上";
    styleButton->click(); // 空心 → 开口
    EXPECT_GT(innerInk(), 0) << "再点到开口，重心处又没有墨：开口档的杆没伸到尖上（或按钮没接上）";
    styleButton->click(); // 开口 → 实心：把款式转回实心，下面的大小对照才只差一个变量
    ASSERT_GT(innerInk(), 0) << "三档转回来不是实心";

    const auto inkRowsInColumn = [this](const int x)
    {
        const QImage drawn = engine().exportImage();
        int          rows  = 0;
        for (int y = 60; y <= 140; ++y)
        {
            if (drawn.pixelColor(x, y) != QColor(180, 180, 180))
            {
                ++rows;
            }
        }
        return rows;
    };
    const int shaftRows = inkRowsInColumn(outsideMidX);
    ASSERT_GT(shaftRows, 0) << "中档在那一列连杆都没切到，后面的对照没有基准";

    auto *scaleButton = buttonLabelled(QString::fromUtf8("箭头大小"));
    ASSERT_NE(scaleButton, nullptr) << "工具栏上找不到箭头大小按钮";
    scaleButton->click(); // 中 → 大
    EXPECT_GT(inkRowsInColumn(outsideMidX), shaftRows * 2) << "点成大档之后那一列还是只有杆：大小按钮到引擎这条链没接上";
}

/**
 * @brief 钉住从视图拖缩放手柄：一趟手势把选中项拉大，抬笔后一次撤销退回
 * @details 手柄判定要压过普通命中：按点就落在右边线上，不先问手柄的话这一按会被当成「拖图形」。
 *          视图 200x100、画布逻辑 200x100：按 1:1 摆，控件坐标就是逻辑坐标。
 *          画的矩形是 QRect(10,10,51,41)，转成外接框后右中手柄在逻辑 (61,30.5)、控件 (61,30)。
 */
TEST_F(AnnotationWindowFixture, ViewHandleDragResizesTheSelectedShape)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);

    engine().beginStroke({10, 10});
    engine().moveStroke({60, 50});
    const auto settled = engine().endStroke();
    ASSERT_TRUE(settled.has_value()) << settled.error().message;
    ASSERT_TRUE(engine().select(*settled).has_value());

    for (const auto &[type, position]:
         {std::pair{QEvent::MouseButtonPress, QPoint{61, 30}}, std::pair{QEvent::MouseMove, QPoint{81, 30}}, std::pair{QEvent::MouseButtonRelease, QPoint{81, 30}}})
    {
        QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&view, &event);
    }

    const auto grown = engine().selectionBounds();
    ASSERT_TRUE(grown.has_value());
    EXPECT_NEAR(grown->right(), 80, 2.5) << "手柄没把右边拖到逻辑 81 一带";
    // 图形的左边界原位还在（物理坐标：逻辑 10 乘 2，正落在描边中线上）：这趟是缩放，不是整条挪走
    EXPECT_EQ(engine().exportImage().pixelColor(20, 60), QColor(255, 0, 0)) << "左边界不在了：这不像缩放";

    ASSERT_TRUE(engine().undo().has_value());
    const auto back = engine().selectionBounds();
    ASSERT_TRUE(back.has_value());
    EXPECT_NEAR(back->right(), 60, 1.5) << "一次撤销没回到拖手柄之前";
}

/**
 * @brief 钉住修饰键从鼠标事件一路走到几何：按住 Shift 拖角手柄＝等比例缩放
 * @details 画的是 51×51 的正方形，右下角拖到逻辑 (81,70)：两轴比值 71/51 与 60/51，
 *          等比例档取大的那一轴定倍率，另一轴跟乘到 71。不带这一档时高会停在 60——
 *          断言「高追上了宽」才能证明 Shift 真进了几何，而不是把普通缩放当成了等比例。
 */
TEST_F(AnnotationWindowFixture, ViewKeepsTheAspectRatioWhenShiftIsHeld)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);

    engine().beginStroke({10, 10});
    engine().moveStroke({60, 60});
    const auto settled = engine().endStroke();
    ASSERT_TRUE(settled.has_value()) << settled.error().message;
    ASSERT_TRUE(engine().select(*settled).has_value());

    // 右下角手柄在逻辑 (61,61)：视图 200x100、画布逻辑 200x100，按 1:1 摆，控件坐标就是逻辑坐标
    for (const auto &[type, position]:
         {std::pair{QEvent::MouseButtonPress, QPoint{61, 61}}, std::pair{QEvent::MouseMove, QPoint{81, 70}}, std::pair{QEvent::MouseButtonRelease, QPoint{81, 70}}})
    {
        QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, Qt::LeftButton, Qt::ShiftModifier};
        QApplication::sendEvent(&view, &event);
    }

    const auto grown = engine().selectionBounds();
    ASSERT_TRUE(grown.has_value());
    EXPECT_NEAR(grown->width(), 71.0, 2.5) << "宽没按变化大的那一轴倍率走";
    EXPECT_NEAR(grown->height(), grown->width(), 2.0) << "Shift 拖完长宽比没保住（修饰键没走到几何）";
    EXPECT_NEAR(grown->left(), 10.0, 2.5) << "等比例缩放该锚住左与上两条边";
    EXPECT_NEAR(grown->top(), 10.0, 2.5);
}

/**
 * @brief 钉住 Ctrl/Shift 点选多选与「多选后拖任意一条挪整组」
 * @details 点选走合成事件：先裸点选中 A，再 Ctrl 点 B 并进选中集；
 *          多选状态下按住任意一条拖动，整组一起挪，一步撤销整组回位。
 */
TEST_F(AnnotationWindowFixture, ViewMultiSelectsWithModifiersAndDragsTheWholeGroup)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);

    // 两条矩形：A 逻辑 (10,10)-(40,40)，B 逻辑 (100,10)-(130,40)
    engine().beginStroke({10, 10});
    engine().moveStroke({40, 40});
    ASSERT_TRUE(engine().endStroke().has_value());
    engine().beginStroke({100, 10});
    engine().moveStroke({130, 40});
    ASSERT_TRUE(engine().endStroke().has_value());

    const auto click = [&view](const QPoint &widgetPoint, const Qt::KeyboardModifiers modifiers)
    {
        for (const auto type: {QEvent::MouseButtonPress, QEvent::MouseButtonRelease})
        {
            QMouseEvent event{type, QPointF{widgetPoint}, QPointF{widgetPoint}, Qt::LeftButton, Qt::LeftButton, modifiers};
            QApplication::sendEvent(&view, &event);
        }
    };

    click(QPoint{25, 25}, Qt::NoModifier); // A 中心：1:1 视口下控件坐标就是逻辑坐标
    EXPECT_EQ(engine().selections().size(), 1U) << "裸点没有单选上那一条";
    click(QPoint{115, 25}, Qt::ControlModifier); // B 中心
    EXPECT_EQ(engine().selections().size(), 2U) << "Ctrl 点选没把第二条并进选中集";
    click(QPoint{115, 25}, Qt::ShiftModifier);
    EXPECT_EQ(engine().selections().size(), 2U) << "Shift 加选已选中的一条造出了重复项";

    // 拖 A（已在选中集里）：整组一起挪逻辑 (10,10)
    for (const auto &[type, position]:
         {std::pair{QEvent::MouseButtonPress, QPoint{25, 25}}, std::pair{QEvent::MouseMove, QPoint{35, 35}}, std::pair{QEvent::MouseButtonRelease, QPoint{35, 35}}})
    {
        QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&view, &event);
    }
    EXPECT_EQ(engine().selections().size(), 2U) << "拖动把多选塌缩成了单选";

    const auto moved = engine().selectionBounds();
    ASSERT_TRUE(moved.has_value());
    EXPECT_EQ(moved->topLeft(), QPoint(20, 20)) << "整组没跟着一起挪";
    EXPECT_EQ(moved->bottomRight(), QPoint(140, 50)) << "只挪了被按住的那一条";

    ASSERT_TRUE(engine().undo().has_value());
    const auto back = engine().selectionBounds();
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(back->topLeft(), QPoint(10, 10)) << "一次撤销没把整组挪回去";
}

/**
 * @brief 钉住点空白：先清掉选中再起笔，选框不会留在「刚才那条」上
 */
TEST_F(AnnotationWindowFixture, ViewClickingBlankClearsTheSelection)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);

    const auto settled = drawAndSelect({10, 10}, {60, 40});
    ASSERT_TRUE(settled.has_value());
    ASSERT_EQ(engine().selections().size(), 1U);

    for (const auto &[type, position]: {std::pair{QEvent::MouseButtonPress, QPoint{190, 90}}, std::pair{QEvent::MouseButtonRelease, QPoint{190, 90}}})
    {
        QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&view, &event);
    }

    EXPECT_TRUE(engine().selections().empty()) << "点空白没清掉选中，选框会留在刚才那条上";
    // 点一下没拖动：矩形退化不收，撤销栈里不该多出条目——撤一次该轮到原来那条的插入
    ASSERT_TRUE(engine().undo().has_value());
    EXPECT_FALSE(engine().selectionAt(QPoint(10, 25)).has_value()) << "撤销栈里多出了空动作，这一撤没撤到原来那条";
}

/**
 * @brief 钉住从视图抓旋转手柄：拖到正右方，图形绕中心转 90°
 * @details 旋转柄按上边中点再往上一个固定偏移摆；起点在正上方（-90° 方向）、
 *          终点在正右方，增量正好 +90°。判据取手柄框转角与像素两处。
 */
TEST_F(AnnotationWindowFixture, ViewRotateHandleTurnsTheSelectedShape)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);

    // 逻辑 (40,40)-(120,60) 的矩形；1:1 视口下控件坐标就是逻辑坐标
    engine().beginStroke({40, 40});
    engine().moveStroke({120, 60});
    const auto settled = engine().endStroke();
    ASSERT_TRUE(settled.has_value()) << settled.error().message;
    ASSERT_TRUE(engine().select(*settled).has_value());

    // 上边中点逻辑 (80.5,40)（QRect 含右边界，框心落在 80.5），旋转柄再往上 24 控件像素，
    // 手柄心算出来是 (81,16)；按下点取 (80,16)，差一格仍在抓取半径内。
    // 起点在正上方、终点取正右方：增量正好 +90°
    for (const auto &[type, position]:
         {std::pair{QEvent::MouseButtonPress, QPoint{80, 16}}, std::pair{QEvent::MouseMove, QPoint{115, 50}}, std::pair{QEvent::MouseButtonRelease, QPoint{115, 50}}})
    {
        QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&view, &event);
    }

    const auto frame = engine().selectionFrame();
    ASSERT_TRUE(frame.has_value());
    EXPECT_NEAR((*frame)[0].x(), 91.0, 1.5) << "转 90° 后左上角该转到 (91,10) 一带";
    EXPECT_NEAR((*frame)[0].y(), 10.0, 1.5);
    // 物理坐标：转前上边线在逻辑 y=40（物理 80）；转完该处是内里，上边线立到逻辑 x=91（物理 182）
    const auto turned = engine().exportImage();
    EXPECT_EQ(turned.pixelColor(160, 80), QColor(180, 180, 180)) << "转完之后原上边线那里该是底色";
    EXPECT_EQ(turned.pixelColor(182, 100), QColor(255, 0, 0)) << "原来的上边线转到右侧：物理 x=182 一带该有墨";

    ASSERT_TRUE(engine().undo().has_value());
    EXPECT_EQ(engine().exportImage().pixelColor(160, 80), QColor(255, 0, 0)) << "撤销没把旋转退回去";
}

/**
 * @brief 钉住 Ctrl+C/Ctrl+V 的窗口分派：有选中复制图形，没选中退回复制整图
 */
TEST_F(AnnotationWindowFixture, CopyPasteShortcutsCopyTheShapeAndFallBackToImageCopy)
{
    auto window      = makeWindow();
    auto imageCopies = 0;
    QObject::connect(window.get(), &AnnotationWindow::copyRequested, [&imageCopies](const QImage &) { ++imageCopies; });

    // 没选中：Ctrl+C 走老习惯（复制整张成品），不收进图形剪贴板
    pressKeyOn(*window, Qt::Key_C, Qt::ControlModifier);
    EXPECT_EQ(imageCopies, 1) << "没选中时 Ctrl+C 没退回复制整图";
    EXPECT_TRUE(engine().selections().empty());

    // 画一条并选中：Ctrl+C 复制图形、Ctrl+V 粘出带偏移的副本，界面不收场
    ASSERT_TRUE(drawAndSelect({10, 10}, {60, 40}).has_value());
    pressKeyOn(*window, Qt::Key_C, Qt::ControlModifier);
    pressKeyOn(*window, Qt::Key_V, Qt::ControlModifier);
    EXPECT_EQ(imageCopies, 1) << "有选中时 Ctrl+C 把整张图也交出去了";
    ASSERT_EQ(engine().selections().size(), 1U) << "粘出来的副本该成为新的选中集";
    const auto bounds = engine().selectionBounds();
    ASSERT_TRUE(bounds.has_value());
    EXPECT_EQ(bounds->topLeft(), QPoint(18, 18)) << "副本没带一格偏移";
}

/**
 * @brief 钉住 Ctrl+P 打印分派：交出去的是烘好的成品，而且窗口不收场
 * @details 打印与别的出口不同这一点要钉住：对话框取消、打完还想接着改，现场都得留着。
 *          不钉的话下一轮「统一收口」会顺手把它并进收场那一组。
 */
TEST_F(AnnotationWindowFixture, PrintShortcutEmitsTheBakedExportAndKeepsTheWindow)
{
    auto window = makeWindow();
    // 走一遍真开局：窗口与工具栏都要先在屏上，后面的「没收场」断言才有意义
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    ASSERT_TRUE(window->isVisible());

    auto   printCalls = 0;
    QImage printed;
    QObject::connect(window.get(), &AnnotationWindow::printRequested,
                     [&](const QImage &image)
                     {
                         ++printCalls;
                         printed = image;
                     });

    ASSERT_TRUE(drawAndSelect({10, 10}, {60, 40}).has_value());
    pressKeyOn(*window, Qt::Key_P, Qt::ControlModifier);

    EXPECT_EQ(printCalls, 1) << "Ctrl+P 没走到打印那一路";
    ASSERT_FALSE(printed.isNull());
    EXPECT_EQ(printed.size(), QSize(400, 200)) << "打印交出去的不是画布的物理尺寸";
    // 交出去的是烘好图形的成品：矩形上边框那一段在物理图上不会是底色的灰
    EXPECT_NE(printed.pixelColor(60, 20), QColor(180, 180, 180)) << "打印的是底图，不是画上图形的成品";
    EXPECT_TRUE(window->isVisible()) << "打印把窗口收了：取消对话框之后编辑现场就没了";
    EXPECT_TRUE(window->toolbar().isVisible()) << "打印把工具栏也收了";
}

/**
 * @brief 钉住视图按下与抬起之间是一趟拖动，两趟各占一步撤销
 * @details 引擎按手势号分界，视图得在按下与抬起时各标一次；漏标的话两趟拖动共用
 *          同一个手势号，位移命令按目标列表并成一步，用户按一次 Ctrl+Z 会退回两趟之前。
 */
TEST_F(AnnotationWindowFixture, TwoSeparateViewDragsUndoIndependently)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);
    // 画布逻辑 200x100 铺满 200x100 的视图：控件坐标就是逻辑坐标
    engine().beginStroke({10, 10});
    engine().moveStroke({60, 40});
    const auto settled = engine().endStroke();
    ASSERT_TRUE(settled.has_value()) << settled.error().message;
    ASSERT_TRUE(engine().select(*settled).has_value());

    const auto drag = [&view](const QPoint &from, const QPoint &to)
    {
        for (const auto &[type, position]: {std::pair{QEvent::MouseButtonPress, from}, std::pair{QEvent::MouseMove, to}, std::pair{QEvent::MouseButtonRelease, to}})
        {
            QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
            QApplication::sendEvent(&view, &event);
        }
    };

    // 两趟各挪逻辑 (10,10)
    drag(QPoint{30, 30}, QPoint{40, 40});
    drag(QPoint{50, 40}, QPoint{60, 50});

    const auto moved = engine().selectionBounds();
    ASSERT_TRUE(moved.has_value());
    EXPECT_EQ(moved->topLeft(), QPoint(30, 30)) << "两趟拖动没各挪一格";

    ASSERT_TRUE(engine().undo().has_value());
    const auto afterOneUndo = engine().selectionBounds();
    ASSERT_TRUE(afterOneUndo.has_value()) << "撤销拖动不该把选中项一起作废";
    EXPECT_EQ(afterOneUndo->topLeft(), QPoint(20, 20)) << "一次撤销把两趟独立拖动都退了：视图没在按下/抬起时标手势边界";
}

/**
 * @brief 钉住松手之后的方向键微调另算一步撤销
 * @details 视图在抬起时补一次手势边界，松手之后的 moveSelectionBy()（方向键微调）才会另起一步；
 *          漏掉它时微调与刚结束的拖动同号，位移命令并成一步，一次撤销把拖动与微调都退回去。
 */
TEST_F(AnnotationWindowFixture, DragThenNudgeUndoIndependently)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);
    // 画布逻辑 200x100 铺满 200x100 的视图：控件坐标就是逻辑坐标
    engine().beginStroke({10, 10});
    engine().moveStroke({60, 40});
    const auto settled = engine().endStroke();
    ASSERT_TRUE(settled.has_value()) << settled.error().message;
    ASSERT_TRUE(engine().select(*settled).has_value());

    // 拖一趟：控件 (35,25) 按下、(45,35) 松手，逻辑位移 (10,10)
    for (const auto &[type, position]: {std::pair{QEvent::MouseButtonPress, QPoint{35, 25}}, std::pair{QEvent::MouseMove, QPoint{45, 35}},
                                       std::pair{QEvent::MouseButtonRelease, QPoint{45, 35}}})
    {
        QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(&view, &event);
    }
    const auto dragged = engine().selectionBounds();
    ASSERT_TRUE(dragged.has_value());
    EXPECT_EQ(dragged->topLeft(), QPoint(20, 20)) << "这一趟拖动没把图形挪到逻辑 (20,20)";

    // 松手之后按方向键：直接走引擎的位移出口，逻辑再向右挪 5
    ASSERT_TRUE(engine().moveSelectionBy(QPoint(5, 0)).has_value());
    const auto nudged = engine().selectionBounds();
    ASSERT_TRUE(nudged.has_value());
    EXPECT_EQ(nudged->topLeft(), QPoint(25, 20)) << "微调没落到图形上";

    ASSERT_TRUE(engine().undo().has_value());
    const auto afterOneUndo = engine().selectionBounds();
    ASSERT_TRUE(afterOneUndo.has_value()) << "撤销微调不该把选中项一起作废";
    EXPECT_EQ(afterOneUndo->topLeft(), QPoint(20, 20)) << "一次撤销把拖动与微调都退了：松手时没标手势边界";
}

/**
 * @brief 钉住工具栏最右那枚 X：一点就把窗口与工具栏一起收起，与 Esc 同一条路
 * @details 工具栏是独立顶层窗，只藏窗口会把它留在桌面上；这条判据两个 visible 都断。
 */
TEST_F(AnnotationWindowFixture, ToolbarCloseButtonHidesBothWindows)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    ASSERT_TRUE(window->isVisible());
    ASSERT_TRUE(window->toolbar().isVisible());

    QToolButton *closeButton = nullptr;
    for (auto *candidate: window->toolbar().findChildren<QToolButton *>())
    {
        if (candidate->accessibleName() == QString::fromUtf8("关闭标注"))
        {
            closeButton = candidate;
        }
    }
    ASSERT_NE(closeButton, nullptr) << "工具栏上找不到关闭按钮";
    closeButton->click();

    EXPECT_FALSE(window->isVisible()) << "点了 X 标注窗还留在屏上";
    EXPECT_FALSE(window->toolbar().isVisible()) << "点了 X 工具栏还浮在桌面上";
}

/**
 * @brief 钉住关闭信号：Esc 收起这一轮标注时，宿主能收到「标注窗已关」
 * @details 回溯流程靠这一声恢复抓帧；少发一次，回溯缓冲就永远停在 CaptureFlow。
 *          判据只认一次按下的结果，窗口与工具栏的可见态一起断。
 */
TEST_F(AnnotationWindowFixture, EscapeEmitsClosedOnce)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    ASSERT_TRUE(window->isVisible());
    ASSERT_TRUE(window->toolbar().isVisible());

    QSignalSpy closedSpy(window.get(), &AnnotationWindow::closed);
    ASSERT_TRUE(closedSpy.isValid());

    pressKeyOn(*window, Qt::Key_Escape);

    EXPECT_FALSE(window->isVisible()) << "按了 Esc 标注窗还留在屏上";
    EXPECT_FALSE(window->toolbar().isVisible()) << "按了 Esc 工具栏还浮在桌面上";
    EXPECT_EQ(closedSpy.count(), 1) << "一次关闭发了 " << closedSpy.count() << " 次 closed()";
}

/**
 * @brief 钉住四个交付出口也报「标注窗已关」，且与 Esc 不会重复报
 * @details 回车复制、Ctrl+S、Ctrl+D、Ctrl+O 在 deliver 里收窗口交成品，与 Esc/X 是同一个终点；
 *          少发这一声，回溯缓冲会停在 CaptureFlow。每档各开一轮新窗口，判交付一次、窗口收起、
 *          closed 一次；交付之后再按 Esc，计数不许再涨。
 */
TEST_F(AnnotationWindowFixture, DeliveryExitsEmitClosedOnce)
{
    using DeliverySignal = void (AnnotationWindow::*)(const QImage &);
    const std::vector<std::tuple<Qt::Key, Qt::KeyboardModifiers, DeliverySignal>> cases{
        {Qt::Key_Return, Qt::NoModifier, &AnnotationWindow::copyRequested},
        {Qt::Key_S, Qt::ControlModifier, &AnnotationWindow::saveRequested},
        {Qt::Key_D, Qt::ControlModifier, &AnnotationWindow::pinRequested},
        {Qt::Key_O, Qt::ControlModifier, &AnnotationWindow::ocrRequested},
    };

    for (const auto &[key, modifiers, signal]: cases)
    {
        auto window = makeWindow();
        window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
        ASSERT_TRUE(window->isVisible());
        ASSERT_TRUE(window->toolbar().isVisible());

        int deliveries = 0;
        QObject::connect(window.get(), signal, window.get(), [&deliveries](const QImage &) { ++deliveries; });
        QSignalSpy closedSpy(window.get(), &AnnotationWindow::closed);
        ASSERT_TRUE(closedSpy.isValid());

        pressKeyOn(*window, key, modifiers);

        EXPECT_EQ(deliveries, 1) << "按键 " << static_cast<int>(key) << " 没走到交付出口";
        EXPECT_FALSE(window->isVisible()) << "交付之后标注窗还留在屏上";
        EXPECT_FALSE(window->toolbar().isVisible()) << "交付之后工具栏还浮在桌面上";
        EXPECT_EQ(closedSpy.count(), 1) << "交付出口发了 " << closedSpy.count() << " 次 closed()";

        // 窗口虽已藏起，事件仍能送达：Esc 走同一条收场路时必须被防重挡下
        pressKeyOn(*window, Qt::Key_Escape);
        EXPECT_EQ(closedSpy.count(), 1) << "交付之后再关一次又发了一回 closed()";
    }
}

/**
 * @brief 钉住「识别二维码」按钮：交出去的是烘好的成品，而且窗口不收场（与打印同一口径）
 * @details 与识别文字不同：扫码不另开结果窗，认没认出来都该留在标注窗里——多半只是想知道
 *          「这里头是什么」，顺手关掉现场是最烦的一种收场。
 */
TEST_F(AnnotationWindowFixture, ScanButtonEmitsTheBakedExportAndKeepsTheWindow)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    ASSERT_TRUE(window->isVisible());

    auto   scanCalls = 0;
    QImage scanned;
    QObject::connect(window.get(), &AnnotationWindow::scanRequested,
                     [&](const QImage &image)
                     {
                         ++scanCalls;
                         scanned = image;
                     });

    ASSERT_TRUE(drawAndSelect({10, 10}, {60, 40}).has_value());
    ASSERT_TRUE(window->toolbar().isVisible());

    QToolButton *scanButton = nullptr;
    for (auto *candidate: window->toolbar().findChildren<QToolButton *>())
    {
        if (candidate->accessibleName() == QString::fromUtf8("识别二维码"))
        {
            scanButton = candidate;
            break;
        }
    }
    ASSERT_NE(scanButton, nullptr) << "工具栏上找不到「识别二维码」按钮";
    scanButton->click();

    EXPECT_EQ(scanCalls, 1) << "点了按钮没走到扫码那一路";
    ASSERT_FALSE(scanned.isNull());
    EXPECT_EQ(scanned.size(), QSize(400, 200)) << "交出去的不是画布的物理尺寸";
    EXPECT_NE(scanned.pixelColor(60, 20), QColor(180, 180, 180)) << "交出去的是底图，不是画上图形的成品";
    EXPECT_TRUE(window->isVisible()) << "扫码把窗口收了：认没认出来都该留着编辑现场";
    EXPECT_TRUE(window->toolbar().isVisible());
}

/**
 * @brief 钉住「隐私打码」按钮：交出去的是画布原图，而且窗口不收场
 * @details 隐私扫描认的是底图上的文字与码框，不是烘上图形的成品；入口与扫码同一口径——
 *          检查结果回到宿主再弹审核，编辑现场必须留着。
 */
TEST_F(AnnotationWindowFixture, PrivacyButtonEmitsTheCanvasImageAndKeepsTheWindow)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    ASSERT_TRUE(window->isVisible());

    auto   privacyCalls = 0;
    QImage requested;
    quint64 requestedRevision = 0;
    QObject::connect(window.get(), &AnnotationWindow::privacyRequested,
                     [&](const QImage &image, const quint64 contentRevision)
                     {
                         ++privacyCalls;
                         requested         = image;
                         requestedRevision = contentRevision;
                     });

    ASSERT_TRUE(drawAndSelect({10, 10}, {60, 40}).has_value());
    ASSERT_TRUE(window->toolbar().isVisible());

    QToolButton *privacyButton = nullptr;
    for (auto *candidate: window->toolbar().findChildren<QToolButton *>())
    {
        if (candidate->accessibleName() == QString::fromUtf8("隐私打码"))
        {
            privacyButton = candidate;
            break;
        }
    }
    ASSERT_NE(privacyButton, nullptr) << "工具栏上找不到「隐私打码」按钮";
    privacyButton->click();

    EXPECT_EQ(privacyCalls, 1) << "点了按钮没走到隐私打码那一路";
    ASSERT_FALSE(requested.isNull());
    EXPECT_EQ(requested.size(), QSize(400, 200)) << "交出去的不是画布的物理尺寸";
    EXPECT_EQ(requested.cacheKey(), window->canvas().image.cacheKey()) << "交出去的应当是画布原图，而不是烘上图形的成品";
    EXPECT_EQ(requestedRevision, window->contentRevision()) << "发起时没带当前内容的修订号";
    EXPECT_NE(requestedRevision, 0U) << "真引擎的修订号不该还停在 0";
    EXPECT_TRUE(window->isVisible()) << "隐私打码把窗口收了：检查结果还没回来，编辑现场得留着";
    EXPECT_TRUE(window->toolbar().isVisible());
}

/**
 * @brief 钉住轮次守卫：开窗置真，刷新底图仍在同一轮，收场之后才置假
 * @details 关窗后引擎与画布还留着上一轮内容，异步结果回来时只能靠这一句分辨
 *          「用户还在看这一轮」还是「窗已经关了」。重抓只是换底图，不算收场。
 */
TEST_F(AnnotationWindowFixture, RoundStaysActiveUntilTheWindowCloses)
{
    auto window = makeWindow();
    EXPECT_FALSE(window->isRoundActive()) << "还没开窗就报这一轮在编辑";

    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    EXPECT_TRUE(window->isRoundActive()) << "开窗之后没报这一轮在编辑";

    window->refreshCapture(makeCanvas({200, 100}));
    EXPECT_TRUE(window->isRoundActive()) << "刷新底图把这一轮当成收场了";

    pressKeyOn(*window, Qt::Key_Escape);
    EXPECT_FALSE(window->isRoundActive()) << "Esc 收起之后还报这一轮在编辑";

    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    EXPECT_TRUE(window->isRoundActive()) << "新一轮开窗没有把轮次守卫重新立起来";
}

/**
 * @brief 钉住系统关窗（Alt+F4、任务栏关闭）也走收场：closed 只发一次，轮次守卫落下
 * @details 只 hide 不报收场时，迟到的隐私识别结果仍以为这一轮在编辑，会开审核并往看不见的画布上落笔。
 */
TEST_F(AnnotationWindowFixture, CloseEventEndsTheRoundOnce)
{
    auto window = makeWindow();
    QSignalSpy closed{window.get(), &AnnotationWindow::closed};
    ASSERT_TRUE(closed.isValid());

    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    ASSERT_TRUE(window->isVisible());
    ASSERT_TRUE(window->isRoundActive());

    window->close();
    EXPECT_FALSE(window->isVisible()) << "系统关窗之后窗口还留着";
    EXPECT_FALSE(window->isRoundActive()) << "系统关窗之后这一轮还报「在编辑」";
    EXPECT_EQ(closed.count(), 1) << "系统关窗没有走 closed() 收场，或一轮报了几次";

    window->close();
    EXPECT_EQ(closed.count(), 1) << "重复关窗又报了一次 closed()";
}

/**
 * @brief 钉住 Ctrl+Shift+↑/↓ 与 Home/End 从窗口接到引擎
 * @details 两条实心矩形盖同一块地，中心像素就是层叠读数；四条键各按一次核对读数。
 */
TEST_F(AnnotationWindowFixture, LayerShortcutsReachTheEngine)
{
    auto window = makeWindow();

    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor{255, 0, 0}, .lineWidth = 2, .fontSize = 16, .fillStyle = 2}).has_value());
    engine().beginStroke({10, 10});
    engine().moveStroke({90, 60});
    const auto first = engine().endStroke();
    ASSERT_TRUE(first.has_value()) << first.error().message;

    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor{0, 0, 255}, .lineWidth = 2, .fontSize = 16, .fillStyle = 2}).has_value());
    engine().beginStroke({10, 10});
    engine().moveStroke({90, 60});
    ASSERT_TRUE(engine().endStroke().has_value());

    // 物理坐标：(50,35) 逻辑的二倍是 (100,70)
    const auto centerColor = [this] { return engine().exportImage().pixelColor(100, 70); };
    ASSERT_EQ(centerColor(), QColor(0, 0, 255)) << "后画的该在上面，后面的对照就没基准";

    ASSERT_TRUE(engine().select(*first).has_value());
    pressKeyOn(*window, Qt::Key_Up, Qt::ControlModifier | Qt::ShiftModifier);
    EXPECT_EQ(centerColor(), QColor(255, 0, 0)) << "Ctrl+Shift+↑ 没把选中的那条上移一层";

    pressKeyOn(*window, Qt::Key_Home, Qt::ControlModifier | Qt::ShiftModifier);
    EXPECT_EQ(centerColor(), QColor(0, 0, 255)) << "Ctrl+Shift+Home 没把选中的那条置底";

    pressKeyOn(*window, Qt::Key_End, Qt::ControlModifier | Qt::ShiftModifier);
    EXPECT_EQ(centerColor(), QColor(255, 0, 0)) << "Ctrl+Shift+End 没把选中的那条置顶";

    pressKeyOn(*window, Qt::Key_Down, Qt::ControlModifier | Qt::ShiftModifier);
    EXPECT_EQ(centerColor(), QColor(0, 0, 255)) << "Ctrl+Shift+↓ 没把选中的那条下移一层";
}

/**
 * @brief 换工具会按新尺寸把工具栏重摆一次：变宽之后仍以选区为中心
 * @details 可见段随工具收放（矩形档只剩填充/圆角/线型）。宽度 Qt 自己会跟着布局走，
 *          位置不会——这条钉的是 contextLayoutChanged 那条接线独有的产物。期望值不重算
 *          placeToolbar（重算与实现同源会成同义反复），用居中不变式：宽了 Δ，x 该左移 Δ/2。
 */
TEST_F(AnnotationWindowFixture, SwitchingToolsReplacesTheToolbarAgainstTheSelection)
{
    auto window = makeWindow();
    // 选区摆在屏幕中间：两侧都不贴边，重新居中的位移才出得来（贴边时被 clamp 吃掉了）
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{800, 400, 320, 200});
    ASSERT_TRUE(window->isVisible());

    auto      &toolbar = window->toolbar();
    const auto before  = toolbar.geometry();
    EXPECT_EQ(before.width(), toolbar.sizeHint().width()) << "开局那一次摆放就该用当时的 sizeHint";

    toolbar.setActiveTool(ToolKind::Text);
    const auto after = toolbar.geometry();
    EXPECT_EQ(after.width(), toolbar.sizeHint().width()) << "宽度没跟上新尺寸";
    EXPECT_NE(after.width(), before.width()) << "文字档该比矩形档宽，这条判据的前提没成立";
    EXPECT_NEAR(after.x(), before.x() - (after.width() - before.width()) / 2.0, 1.0) << "收放后没有按选区重新居中：x " << before.x() << " -> " << after.x();
}

/**
 * @brief 读数用例：底图 2560×1440、画布上 30 个图形时，整窗重绘一次要多少毫秒（不断言时间）
 * @details 结论要进 README 的「性能实测」。标注窗每次改动都走整幅 `update()`（`canvasChanged` → `update()`），
 *          成本主要是把底图缩放画一遍、再把图形那一层叠上去，所以这一格要有自己的读数——
 *          「重绘是不是整幅重画」是形状判据，慢不慢只有量了才知道。
 *          它不断言时间：跑在什么机器上就报什么数。
 */
TEST_F(AnnotationWindowFixture, ReportsTheCostOfRepaintingAWindowFullOfShapes)
{
    constexpr int kShapes = 30;

    auto window = makeWindow();
    window->startAnnotation(makeCanvas(QSize(2560, 1440), 1.0), QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 800, 600));
    ASSERT_TRUE(window->isVisible());

    // 三十个矩形铺满画布：图形多到一定程度，重绘成本里图形那一层才看得出来
    for (int index = 0; index < kShapes; ++index)
    {
        const auto x = 40 + (index % 10) * 240;
        const auto y = 40 + (index / 10) * 420;
        engine().beginStroke({x, y});
        engine().moveStroke({x + 180, y + 320});
        ASSERT_TRUE(engine().endStroke().has_value()) << "第 " << index << " 个矩形没画上，后面的读数不成立";
    }

    constexpr int       kRounds = 10;
    std::vector<double> milliseconds;
    milliseconds.reserve(kRounds);
    for (int round = 0; round < kRounds; ++round)
    {
        QElapsedTimer watch;
        watch.start();
        const auto frame = window->grab();
        milliseconds.push_back(static_cast<double>(watch.nsecsElapsed()) / 1'000'000.0);
        ASSERT_FALSE(frame.isNull()) << "抓不到整窗画面，读数不成立";
    }

    std::ranges::sort(milliseconds);
    std::printf("[读数] 标注窗整幅重绘一次：中位 %.1fms（底图 2560×1440、%d 个图形、%d 轮，min %.1f / max %.1f）\n", milliseconds[static_cast<std::size_t>(kRounds) / 2U], kShapes,
                kRounds, milliseconds.front(), milliseconds.back());
}

/**
 * @brief 钉住屏显与导出的图形边缘走同一档抗锯齿，且在高倍比下也对得上
 * @details 屏显走 AnnotationView 的普通分支、导出走 AnnotationEngine::exportImage()，两条路各自设渲染提示；
 *          图形那层漏掉抗锯齿时，斜线与箭头的边缘会在屏上糊出一圈成品里没有的灰边。
 *          画布按 2 倍出图：真机高倍屏下提示的落点与 1 倍不同，只在 1 倍下比对会漏掉这一档。
 *          判据是同一块区域逐像素相等：四边各留 8 个物理像素，那里只有仅屏显才有的提示线。
 */
TEST_F(AnnotationWindowFixture, ScreenAndExportUseTheSameAntialiasing)
{
    // 画布按 2 倍出图：屏显仍是 200x100 逻辑像素，导出烘出 400x200 物理像素
    engine().loadCanvas(makeCanvas(QSize{200, 100}, 2.0));
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Pen).has_value());
    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor{255, 0, 0}, .lineWidth = 3, .fontSize = 16, .fillStyle = 0}).has_value());

    // 起笔与行进没有返回值，这一笔能不能落定由收笔那一下说了算
    engine().beginStroke({20, 20});
    engine().moveStroke({180, 80});
    const auto settled = engine().endStroke();
    ASSERT_TRUE(settled.has_value()) << settled.error().message;

    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);
    ASSERT_EQ(view.size(), QSize(200, 100)) << "控件没按 200x100 摆，下面的坐标对不上";

    // 与导出同一个倍比烘屏显：render 按逻辑坐标走，画布上先放大 2 倍，落到的物理像素才与导出一一对应
    QImage screen{400, 200, QImage::Format_ARGB32};
    screen.fill(Qt::transparent);
    {
        QPainter painter{&screen};
        painter.scale(2.0, 2.0);
        view.render(&painter);
    }

    const auto exported = engine().exportImage();
    ASSERT_EQ(screen.size(), QSize(400, 200)) << "屏显那一路的图不是 400x200，后面的坐标对不上";
    ASSERT_EQ(exported.size(), QSize(400, 200)) << "导出图不是 400x200，后面的坐标对不上";

    // 阳性对照：屏显上真有一笔红色笔迹，逐像素对照才是在比「同一笔的两条渲染路径」，
    // 两边都空白时差异恒为 0，抗锯齿去掉也照样绿
    int penPixels = 0;
    for (int y = 0; y < screen.height(); ++y)
    {
        for (int x = 0; x < screen.width(); ++x)
        {
            const QColor pixel = screen.pixelColor(x, y);
            if (pixel.red() > 200 && pixel.green() < 80 && pixel.blue() < 80)
            {
                ++penPixels;
            }
        }
    }
    EXPECT_GT(penPixels, 0) << "屏显上找不到笔迹：两边都是空白，逐像素对照等于没比";

    constexpr int kMargin = 8; // 提示线压在控件最外一圈，2 倍下是 4 个物理像素，留 8 足够
    int           differences = 0;
    std::string   firstDifference;
    for (int y = kMargin; y < screen.height() - kMargin; ++y)
    {
        for (int x = kMargin; x < screen.width() - kMargin; ++x)
        {
            const QColor screenColor = screen.pixelColor(x, y);
            const QColor exportColor = exported.pixelColor(x, y);
            if (screenColor == exportColor)
            {
                continue;
            }
            if (differences == 0)
            {
                firstDifference = std::format("第一处差异在 ({}, {})：屏显 ({},{},{},{})、导出 ({},{},{},{})", x, y, screenColor.red(), screenColor.green(), screenColor.blue(),
                                              screenColor.alpha(), exportColor.red(), exportColor.green(), exportColor.blue(), exportColor.alpha());
            }
            ++differences;
        }
    }
    EXPECT_EQ(differences, 0) << firstDifference;
}

/**
 * @brief 钉住矩形在拖动途中就画出来，而不是松手才出现
 * @details 引擎默认工具此前没标成 active，paintPending 直接跳过，用户只能看到松手后的成品。
 */
TEST_F(AnnotationWindowFixture, ThePendingRectangleIsPaintedWhileDragging)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas(QSize(200, 100)), QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Rectangle).has_value());
    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor{255, 0, 0}, .lineWidth = 4, .fontSize = 16, .fillStyle = 0}).has_value());

    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    QMouseEvent press{QEvent::MouseButtonPress, QPointF{20, 20}, QPointF{20, 20}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{120, 80}, QPointF{120, 80}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    QApplication::processEvents();

    const auto shot = view->grab().toImage();
    const auto edge = shot.pixelColor(70, 20);
    EXPECT_GT(edge.red(), 180) << "拖动中的矩形上边没画出来：松手前还是空白";
    EXPECT_LT(edge.green(), 100);
}

/**
 * @brief 钉住「选择」档拖图内空白只搬窗口：第一帧立即跟手，节拍只取最后一帧，移动期间不重绘
 * @details 窗口位置就是编辑器的位置，与截图范围无关：拖动不重抓、不换画布。
 *          按帧重绘加逐帧搬窗会把主线程占满，所以第一次立即落、之后按 16ms 一拍取最后一帧，
 *          移动期间连一次绘制事件都不该有——只关更新开关不够，还得确认真的没有绘制。
 */
TEST_F(AnnotationWindowFixture, WindowMoveIsImmediateThenCoalescedAndRepaintsOnlyOnRelease)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 100));
    captured.logicalRegion = QRect(100, 100, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    PaintWatcher paints{view};
    QApplication::processEvents();
    paints.count = 0;

    const QRect   original    = window->geometry();
    const QPointF local       = QPointF{100, 50};
    const QPointF pressGlobal = view->mapToGlobal(QPoint{100, 50});
    QMouseEvent   press{QEvent::MouseButtonPress, local, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent first{QEvent::MouseMove, local + QPointF{5, 0}, pressGlobal + QPointF{5, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &first);

    EXPECT_EQ(window->geometry(), original.translated(5, 0)) << "第一帧没有立即跟手";
    EXPECT_FALSE(view->updatesEnabled()) << "移动期间视图还在更新";
    QApplication::processEvents();
    EXPECT_EQ(paints.count, 0) << "移动期间发生了重绘";

    QMouseEvent second{QEvent::MouseMove, local + QPointF{20, 0}, pressGlobal + QPointF{20, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &second);
    QTest::qWait(40);
    EXPECT_EQ(window->geometry(), original.translated(20, 0)) << "节拍上没有落到最后一帧";

    QMouseEvent release{QEvent::MouseButtonRelease, local + QPointF{20, 0}, pressGlobal + QPointF{20, 0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);

    EXPECT_TRUE(view->updatesEnabled()) << "松手后视图没有恢复更新";
    EXPECT_EQ(window->geometry(), original.translated(20, 0)) << "松手把手的位置改了";
    QApplication::processEvents();
    EXPECT_GE(paints.count, 1) << "松手之后至少该重绘一次";
}

/**
 * @brief 钉住一串移动只先落第一帧，节拍后落最后一帧，松手冲刷
 */
TEST_F(AnnotationWindowFixture, WindowMoveBurstKeepsOnlyTheLastFrameAndFlushesOnRelease)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 100));
    captured.logicalRegion = QRect(100, 100, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    PaintWatcher paints{view};
    QApplication::processEvents();
    paints.count = 0;

    const QRect   original    = window->geometry();
    const QPointF local       = QPointF{100, 50};
    const QPointF pressGlobal = view->mapToGlobal(QPoint{100, 50});
    QMouseEvent   press{QEvent::MouseButtonPress, local, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    for (int step = 1; step <= 20; ++step)
    {
        const QPointF offset(step, step);
        QMouseEvent   move{QEvent::MouseMove, local + offset, pressGlobal + offset, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &move);
    }

    EXPECT_EQ(window->geometry(), original.translated(2, 2)) << "一串移动没有只落第一帧";
    EXPECT_EQ(paints.count, 0) << "拖动的节拍之间重绘了";

    QTest::qWait(40);
    EXPECT_EQ(window->geometry(), original.translated(20, 20)) << "节拍上没有落到最后一帧";
    EXPECT_EQ(paints.count, 0) << "拖动途中重绘了";

    const QPointF releaseOffset{20, 20};
    QMouseEvent   release{QEvent::MouseButtonRelease, local + releaseOffset, pressGlobal + releaseOffset, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);

    EXPECT_EQ(window->geometry(), original.translated(20, 20)) << "松手把手的位置改了";
    EXPECT_TRUE(view->updatesEnabled()) << "松手后视图没有恢复更新";
    QApplication::processEvents();
    EXPECT_GE(paints.count, 1) << "松手冲刷之后至少该重绘一次";
}

/**
 * @brief 钉住拖动途中按 Esc 关窗时把视图更新开关一起收回
 * @details 不收回的话，下一轮开窗视图一直停在「不更新」，画布看着是空的。
 */
TEST_F(AnnotationWindowFixture, EscapeDuringWindowMoveRestoresViewUpdates)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas(QSize(200, 100)), QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    const QPointF local       = QPointF{100, 50};
    const QPointF pressGlobal = view->mapToGlobal(QPoint{100, 50});
    QMouseEvent   press{QEvent::MouseButtonPress, local, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent move{QEvent::MouseMove, local + QPointF{10, 0}, pressGlobal + QPointF{10, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    ASSERT_FALSE(view->updatesEnabled()) << "拖动还没开始，用例前提不成立";

    pressKeyOn(*window, Qt::Key_Escape);

    EXPECT_TRUE(view->updatesEnabled()) << "拖到一半关窗，视图更新开关没有收回";
}

/**
 * @brief 钉住拖到一半就交付时把挪窗状态一起收回
 * @details 只藏窗口不收标志的话，这一轮的视图停在「不更新」，下一轮画布一直不绘制；
 *          之后的鼠标移动还会按上一轮的起点把窗口拖到指针下。
 */
TEST_F(AnnotationWindowFixture, DeliverDuringWindowMoveReleasesMoveState)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas(QSize(200, 100)), QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    QSignalSpy copies{window.get(), &GyanisScribe::Gui::AnnotationWindow::copyRequested};

    const QPointF local       = QPointF{100, 50};
    const QPointF pressGlobal = view->mapToGlobal(QPoint{100, 50});
    QMouseEvent   press{QEvent::MouseButtonPress, local, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent move{QEvent::MouseMove, local + QPointF{10, 0}, pressGlobal + QPointF{10, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    ASSERT_FALSE(view->updatesEnabled()) << "拖动还没开始，用例前提不成立";

    pressKeyOn(*window, Qt::Key_Return);

    EXPECT_EQ(copies.count(), 1) << "拖动途中按回车没有交付";
    EXPECT_TRUE(view->updatesEnabled()) << "交付时没有把视图更新开关收回";

    const QRect settled = window->geometry();
    QMouseEvent  further{QEvent::MouseMove, local + QPointF{40, 0}, pressGlobal + QPointF{40, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &further);
    QTest::qWait(40);
    EXPECT_EQ(window->geometry(), settled) << "交付之后鼠标还按着，窗口又跟着走了";
}

/**
 * @brief 钉住拖动中被切走时收回挪窗与平移的状态
 * @details 失活时收不到鼠标抬起：节拍与标志留着的话，回来一划窗口或画布就按旧起点接着走。
 */
TEST_F(AnnotationWindowFixture, WindowDeactivateRetractsMoveAndPanState)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas(QSize(200, 100)), QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    PaintWatcher paints{view};
    QApplication::processEvents();
    paints.count = 0;

    const QPointF local       = QPointF{100, 50};
    const QPointF pressGlobal = view->mapToGlobal(QPoint{100, 50});
    QMouseEvent   press{QEvent::MouseButtonPress, local, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent firstMove{QEvent::MouseMove, local + QPointF{10, 0}, pressGlobal + QPointF{10, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &firstMove);
    ASSERT_FALSE(view->updatesEnabled()) << "挪窗还没开始，用例前提不成立";

    window->retractForDeactivation();

    EXPECT_TRUE(view->updatesEnabled()) << "失活时没有把视图更新开关收回";
    QApplication::processEvents();
    EXPECT_GE(paints.count, 1) << "失活之后没有补上移动期间欠下的那一帧";

    const QRect settled = window->geometry();
    QMouseEvent  further{QEvent::MouseMove, local + QPointF{40, 0}, pressGlobal + QPointF{40, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &further);
    QTest::qWait(40);
    EXPECT_EQ(window->geometry(), settled) << "失活之后指针一动又把窗口搬走了";

    // 换一张长画布验平移：中键拖到一半切走，回来再动不该接着滚
    auto longCanvas          = makeCanvas(QSize(200, 400));
    longCanvas.logicalRegion = QRect(100, 100, 200, 400);
    window->startAnnotation(longCanvas, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 400));
    QApplication::processEvents();
    window->resize(200, 100);
    QApplication::processEvents();

    const auto panPressLocal  = QPointF{100, 50};
    const auto panPressGlobal = QPointF{view->mapToGlobal(panPressLocal.toPoint())};
    QMouseEvent panPress{QEvent::MouseButtonPress, panPressLocal, panPressGlobal, Qt::MiddleButton, Qt::MiddleButton, Qt::NoModifier};
    QApplication::sendEvent(view, &panPress);
    QMouseEvent panMove{QEvent::MouseMove, panPressLocal + QPointF{0, -30}, panPressGlobal + QPointF{0, -30}, Qt::NoButton, Qt::MiddleButton, Qt::NoModifier};
    QApplication::sendEvent(view, &panMove);
    const auto panned = view->panOffsetForTesting();
    ASSERT_GT(panned.y(), 0) << "平移还没开始，用例前提不成立";

    window->retractForDeactivation();
    QMouseEvent panFurther{QEvent::MouseMove, panPressLocal + QPointF{0, -90}, panPressGlobal + QPointF{0, -90}, Qt::NoButton, Qt::MiddleButton, Qt::NoModifier};
    QApplication::sendEvent(view, &panFurther);
    QTest::qWait(40);
    EXPECT_EQ(view->panOffsetForTesting(), panned) << "失活之后指针一动画布又接着滚了";
}

/**
 * @brief 钉住本地裁剪拖到一半被切走时按松手提交
 * @details 失活时收不到鼠标抬起：不提交的话抓点一直亮着，回来一划画布就按旧矩形继续缩。
 */
TEST_F(AnnotationWindowFixture, WindowDeactivateCommitsLocalCrop)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 100));
    captured.logicalRegion = QRect(100, 100, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    QSignalSpy cropped{window.get(), &GyanisScribe::Gui::AnnotationWindow::canvasCropped};

    const QPointF local       = QPointF{0, 50};
    const QPointF pressGlobal = view->mapToGlobal(QPoint{0, 50});
    QMouseEvent   press{QEvent::MouseButtonPress, local, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{10, 50}, pressGlobal + QPointF{10, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    QApplication::processEvents();
    ASSERT_EQ(window->width(), 190) << "裁剪还没开始，用例前提不成立";

    window->retractForDeactivation();
    QApplication::processEvents();

    EXPECT_EQ(cropped.count(), 1) << "失活时没有把拖到一半的裁剪提交";
    EXPECT_EQ(engine().canvas().logicalSize, QSize(190, 100));

    const QRect settled = window->geometry();
    QMouseEvent  further{QEvent::MouseMove, QPointF{20, 50}, pressGlobal + QPointF{20, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &further);
    QApplication::processEvents();
    EXPECT_EQ(window->geometry(), settled) << "失活之后不带按键的移动又缩了画布";
    EXPECT_EQ(cropped.count(), 1) << "失活之后又提交了一次裁剪";
}

/**
 * @brief 钉住画到一半被切走时那一笔按松手落定，回来再划不会接着拉
 * @details 失活时收不到鼠标抬起：标志留着的话，回来指针一动就把那条已经落定的图形接着拽，
 *          而落定的那一下也没进撤销栈——用户看到的图形与撤销栈对不上。
 */
TEST_F(AnnotationWindowFixture, WindowDeactivateSettlesTheHalfDrawnStroke)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);

    const auto send = [&view](const QEvent::Type type, const QPoint &position, const Qt::MouseButtons buttons)
    {
        QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, buttons, Qt::NoModifier};
        QApplication::sendEvent(&view, &event);
    };

    // 画布逻辑 200x100 铺满 200x100 的视图：控件坐标就是逻辑坐标
    send(QEvent::MouseButtonPress, QPoint{20, 20}, Qt::LeftButton);
    send(QEvent::MouseMove, QPoint{60, 40}, Qt::LeftButton);
    ASSERT_FALSE(engine().contentBounds().has_value()) << "还没松手就落定了一条，用例前提不成立";

    view.cancelInterruptedDrags();

    const auto settled = engine().contentBounds();
    ASSERT_TRUE(settled.has_value()) << "失活时没有把画到一半的那一笔落定";
    EXPECT_EQ(settled->topLeft(), QPoint(20, 20));
    EXPECT_EQ(settled->bottomRight(), QPoint(60, 40));

    // 松手之后才回来的那一次移动：没有按键，不该再把落定的那条拉长
    send(QEvent::MouseMove, QPoint{120, 90}, Qt::NoButton);
    QApplication::processEvents();
    const auto after = engine().contentBounds();
    ASSERT_TRUE(after.has_value()) << "不带按键的移动把那一条作废了";
    EXPECT_EQ(after->bottomRight(), QPoint(60, 40)) << "失活之后指针一动又接着拉长了那一笔";
}

/**
 * @brief 钉住拖动选中项、拖手柄被切走时按松手收口，回来一划不会再挪一次
 * @details 失活时收不到鼠标抬起：标志留着的话，松手之后不带按键的移动会照旧搬图形/缩手柄。
 */
TEST_F(AnnotationWindowFixture, WindowDeactivateEndsTheShapeDrag)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);

    const auto send = [&view](const QEvent::Type type, const QPoint &position, const Qt::MouseButtons buttons)
    {
        QMouseEvent event{type, QPointF{position}, QPointF{position}, Qt::LeftButton, buttons, Qt::NoModifier};
        QApplication::sendEvent(&view, &event);
    };

    engine().beginStroke({10, 10});
    engine().moveStroke({60, 40});
    const auto settled = engine().endStroke();
    ASSERT_TRUE(settled.has_value()) << settled.error().message;
    ASSERT_TRUE(engine().select(*settled).has_value());

    // 按住图形内部挪整组
    send(QEvent::MouseButtonPress, QPoint{30, 30}, Qt::LeftButton);
    send(QEvent::MouseMove, QPoint{40, 40}, Qt::LeftButton);
    auto moved = engine().selectionBounds();
    ASSERT_TRUE(moved.has_value());
    ASSERT_EQ(moved->topLeft(), QPoint(20, 20)) << "拖动还没开始，用例前提不成立";

    view.cancelInterruptedDrags();
    send(QEvent::MouseMove, QPoint{100, 80}, Qt::NoButton);
    QApplication::processEvents();
    const auto afterMove = engine().selectionBounds();
    ASSERT_TRUE(afterMove.has_value());
    EXPECT_EQ(afterMove->topLeft(), QPoint(20, 20)) << "失活之后指针一动又搬了一次图形";

    // 再验手柄那一路：拖右边中点，切走，再划不接着缩
    send(QEvent::MouseButtonPress, QPoint{71, 35}, Qt::LeftButton);
    send(QEvent::MouseMove, QPoint{91, 35}, Qt::LeftButton);
    const auto grown = engine().selectionBounds();
    ASSERT_TRUE(grown.has_value());
    ASSERT_NEAR(grown->right(), 90, 2.5) << "手柄还没拖起来，用例前提不成立";

    view.cancelInterruptedDrags();
    send(QEvent::MouseMove, QPoint{150, 35}, Qt::NoButton);
    QApplication::processEvents();
    const auto afterHandle = engine().selectionBounds();
    ASSERT_TRUE(afterHandle.has_value());
    EXPECT_NEAR(afterHandle->right(), 90, 2.5) << "失活之后指针一动又接着缩手柄";
}

/**
 * @brief 钉住纯挪窗不裁剪画布：窗口位置与截图范围是两件事
 */
TEST_F(AnnotationWindowFixture, WindowMoveDoesNotRequestRecapture)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 100));
    captured.screenName    = QStringLiteral("FakeScreen-9");
    captured.logicalRegion = QRect(100, 100, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    QSignalSpy crops{window.get(), &GyanisScribe::Gui::AnnotationWindow::canvasCropped};

    const QRect original = window->geometry();
    QMouseEvent  press{QEvent::MouseButtonPress, QPointF{100, 50}, view->mapToGlobal(QPoint{100, 50}), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{120, 60}, view->mapToGlobal(QPoint{120, 60}), Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    QTest::qWait(40);
    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{120, 60}, view->mapToGlobal(QPoint{120, 60}), Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QApplication::processEvents();

    EXPECT_EQ(window->geometry(), original.translated(20, 10)) << "窗口没有被拖走";
    EXPECT_EQ(crops.count(), 0) << "整体挪动裁剪了画布";
}

/**
 * @brief 钉住四边本地裁剪只向内收：画面在屏幕上不动，窗口随新边界走
 * @details 判据一起看三处：窗口几何、画布尺寸与平移偏移。只看窗口变了会把「向外拉也动」
 *          误当成裁剪成功，只看画布尺寸又看不出画面有没有跟着跳。
 */
TEST_F(AnnotationWindowFixture, LocalCropShrinksCanvasAndKeepsTheImageStationary)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 100));
    captured.logicalRegion = QRect(100, 100, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    QSignalSpy cropped{view, &GyanisScribe::Gui::AnnotationView::canvasCropped};

    QMouseEvent press{QEvent::MouseButtonPress, QPointF{0, 50}, view->mapToGlobal(QPoint{0, 50}), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{50, 50}, view->mapToGlobal(QPoint{50, 50}), Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    EXPECT_EQ(view->canvasDisplayRectForTesting().topLeft(), QPoint(-50, 0)) << "左边裁剪时画面没有保持不动";
    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{50, 50}, view->mapToGlobal(QPoint{50, 50}), Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QApplication::processEvents();

    ASSERT_EQ(cropped.count(), 1);
    EXPECT_EQ(cropped.last().at(0).toRect(), QRect(50, 0, 150, 100));
    EXPECT_EQ(engine().canvas().logicalSize, QSize(150, 100));
    EXPECT_EQ(window->geometry(), QRect(150, 100, 150, 100));
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 0));
}

/**
 * @brief 钉住四条边各自只收自己那一边：对边与另一轴原样不动
 */
TEST_F(AnnotationWindowFixture, LocalCropFromEachEdgeOnlyContracts)
{
    struct EdgeCase
    {
        QPoint pressPoint;
        QPoint movePoint;
        QRect  expectedWindow;
        QRect  expectedLocal;
    };
    const std::array<EdgeCase, 4> cases{{
            {QPoint{0, 50}, QPoint{20, 50}, QRect(120, 100, 180, 100), QRect(20, 0, 180, 100)},
            {QPoint{100, 0}, QPoint{100, 20}, QRect(100, 120, 200, 80), QRect(0, 20, 200, 80)},
            {QPoint{199, 50}, QPoint{179, 50}, QRect(100, 100, 180, 100), QRect(0, 0, 180, 100)},
            {QPoint{100, 99}, QPoint{100, 79}, QRect(100, 100, 200, 80), QRect(0, 0, 200, 80)},
    }};

    for (const auto &edge: cases)
    {
        auto window            = makeWindow();
        auto captured          = makeCanvas(QSize(200, 100));
        captured.logicalRegion = QRect(100, 100, 200, 100);
        window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
        QApplication::processEvents();
        ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
        auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
        ASSERT_NE(view, nullptr);
        QSignalSpy cropped{window.get(), &GyanisScribe::Gui::AnnotationWindow::canvasCropped};

        dragOnView(*view, edge.pressPoint, edge.movePoint);
        QApplication::processEvents();

        EXPECT_EQ(window->geometry(), edge.expectedWindow);
        EXPECT_EQ(engine().canvas().logicalSize, edge.expectedLocal.size());
        ASSERT_EQ(cropped.count(), 1);
        EXPECT_EQ(cropped.last().at(0).toRect(), edge.expectedLocal);
        EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 0));
    }
}

/**
 * @brief 钉住本地裁剪的宽高下限：拖过头停在 8×8 而不是收成一条线
 * @details 宽度或高度只剩一两像素时画布既看不清也点不着抓点；两条轴都要能停在 8。
 */
TEST_F(AnnotationWindowFixture, LocalCropStopsAtEightPixels)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 100));
    captured.logicalRegion = QRect(100, 100, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    QSignalSpy cropped{window.get(), &GyanisScribe::Gui::AnnotationWindow::canvasCropped};

    dragOnView(*view, QPoint{199, 50}, QPoint{-301, 50});
    QApplication::processEvents();
    ASSERT_EQ(cropped.count(), 1);
    EXPECT_EQ(cropped.last().at(0).toRect(), QRect(0, 0, 8, 100)) << "宽度收过头没有停在 8";
    EXPECT_EQ(engine().canvas().logicalSize, QSize(8, 100));
    EXPECT_EQ(window->geometry(), QRect(100, 100, 8, 100));

    // 画布已经只有 8 宽：再往上边收，高度同样停在 8
    dragOnView(*view, QPoint{4, 99}, QPoint{4, -301});
    QApplication::processEvents();
    ASSERT_EQ(cropped.count(), 2);
    EXPECT_EQ(cropped.last().at(0).toRect(), QRect(0, 0, 8, 8)) << "高度收过头没有停在 8";
    EXPECT_EQ(engine().canvas().logicalSize, QSize(8, 8));
    EXPECT_EQ(window->geometry(), QRect(100, 100, 8, 8));
}

/**
 * @brief 钉住松手冲刷最后一帧：两个节拍之间抬笔时，裁的是光标停下那一块
 * @details 第一次移动立即生效并起表，第二次移动落在节拍之间只记待落；松手不冲刷的话
 *          窗口已经挪到第二帧，画布却按第一帧裁，成品会被多裁一截。
 */
TEST_F(AnnotationWindowFixture, LocalCropReleaseFlushesTheLastFrame)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 100));
    captured.logicalRegion = QRect(100, 100, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    QSignalSpy cropped{window.get(), &GyanisScribe::Gui::AnnotationWindow::canvasCropped};

    const QPointF pressGlobal = view->mapToGlobal(QPoint{0, 50});
    QMouseEvent   press{QEvent::MouseButtonPress, QPointF{0, 50}, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent firstMove{QEvent::MouseMove, QPointF{50, 50}, pressGlobal + QPointF{50, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &firstMove);
    // 这一帧落在 16ms 节拍之间：没有事件循环时间，只有松手的冲刷能把它落下
    QMouseEvent secondMove{QEvent::MouseMove, QPointF{100, 50}, pressGlobal + QPointF{100, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &secondMove);
    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{100, 50}, pressGlobal + QPointF{100, 0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QApplication::processEvents();

    ASSERT_EQ(cropped.count(), 1);
    EXPECT_EQ(cropped.last().at(0).toRect(), QRect(100, 0, 100, 100)) << "松手没有冲刷最后一帧，裁的是上一帧";
    EXPECT_EQ(engine().canvas().logicalSize, QSize(100, 100));
    EXPECT_EQ(window->geometry(), QRect(200, 100, 100, 100));
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 0));
}

/**
 * @brief 钉住向外拖不动：本地裁剪只允许向内收缩，不出现白边或扩大的窗口
 */
TEST_F(AnnotationWindowFixture, LocalCropOutwardDoesNothing)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 100));
    captured.logicalRegion = QRect(100, 100, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    QSignalSpy  cropped{window.get(), &GyanisScribe::Gui::AnnotationWindow::canvasCropped};
    const QRect before = window->geometry();

    dragOnView(*view, QPoint{0, 50}, QPoint{-30, 50});
    QApplication::processEvents();

    EXPECT_EQ(window->geometry(), before) << "向左拖到画布外把窗口扩大了";
    EXPECT_EQ(engine().canvas().logicalSize, QSize(200, 100)) << "向外拖不该改画布";
    EXPECT_EQ(cropped.count(), 0) << "矩形没变也报了裁剪";
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 0));
}

/**
 * @brief 钉住本地裁剪把已有标注按同一位移搬走，并清掉撤销栈
 * @details 撤销命令记的是旧坐标，留着重做会把图形插回裁切前的位置；裁剪本身不可撤销。
 */
TEST_F(AnnotationWindowFixture, LocalCropShiftsAnnotationsAndClearsUndo)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 100));
    captured.logicalRegion = QRect(100, 100, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(drawAndSelect({20, 20}, {80, 60}).has_value());
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    QSignalSpy cropped{window.get(), &GyanisScribe::Gui::AnnotationWindow::canvasCropped};

    dragOnView(*view, QPoint{0, 50}, QPoint{10, 50});
    QApplication::processEvents();

    ASSERT_EQ(cropped.count(), 1);
    ASSERT_EQ(engine().canvas().logicalSize, QSize(190, 100));
    const auto baked = engine().exportImage();
    const auto inked = [](const QColor &pixel) { return pixel.red() > 180 && pixel.green() < 100 && pixel.blue() < 100; };
    QRect      inkBounds;
    for (int y = 0; y < baked.height(); ++y)
    {
        for (int x = 0; x < baked.width(); ++x)
        {
            if (inked(baked.pixelColor(x, y)))
            {
                const QRect pixelRect{QPoint{x, y}, QSize{1, 1}};
                inkBounds = inkBounds.isNull() ? pixelRect : inkBounds.united(pixelRect);
            }
        }
    }
    ASSERT_FALSE(inkBounds.isEmpty()) << "裁剪之后画布上找不到标注";
    // 矩形原在逻辑 (20,20)-(80,60)；裁掉左边 10 像素后应整体左移 20 物理像素，按 dpr 2 折成物理边界。
    // 边界含 2 逻辑像素的描边，判据给两像素余量
    EXPECT_NEAR(inkBounds.left(), 16, 2) << "墨迹边界 " << inkBounds.left() << ".." << inkBounds.right();
    EXPECT_NEAR(inkBounds.right(), 145, 2) << "墨迹边界 " << inkBounds.left() << ".." << inkBounds.right();
    EXPECT_NEAR(inkBounds.top(), 36, 2) << "墨迹边界 " << inkBounds.top() << ".." << inkBounds.bottom();
    EXPECT_NEAR(inkBounds.bottom(), 125, 2) << "墨迹边界 " << inkBounds.top() << ".." << inkBounds.bottom();
    EXPECT_FALSE(engine().undo().has_value()) << "本地裁剪之后撤销栈没有被清空";
}

/**
 * @brief 钉住本地裁剪拖动与提交时工具栏跟着窗口走
 * @details 工具栏是独立顶层窗：窗口下沿一变而不重摆，它会悬在旧位置，裁剪后离选区越来越远。
 *          判据只取下沿留白一条：工具栏比这一轮的窗口宽，横向会被可用区夹住，居中位移不可比。
 */
TEST_F(AnnotationWindowFixture, ToolbarFollowsTheWindowDuringLocalCrop)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 400));
    captured.logicalRegion = QRect(100, 100, 200, 400);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 400));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    auto      &toolbar            = window->toolbar();
    const auto expectToolbarBelow = [&](const char *when)
    {
        EXPECT_EQ(toolbar.geometry().top(), window->geometry().bottom() + 1 + GyanisScribe::Gui::kToolbarGap) << when << "：工具栏没有跟到窗口下沿";
    };
    expectToolbarBelow("裁剪之前");

    // 按下在下边界，往上拖 100：拖动途中窗口就已经变矮，工具栏要跟着升上去
    const QPointF pressLocal{100, 399};
    const QPointF pressGlobal{view->mapToGlobal(QPoint{100, 399})};
    QMouseEvent   press{QEvent::MouseButtonPress, pressLocal, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{100, 299}, pressGlobal + QPointF{0, -100}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    QApplication::processEvents();
    ASSERT_EQ(window->height(), 300) << "裁剪拖动没有让窗口变矮，用例前提不成立";
    expectToolbarBelow("裁剪拖动途中");

    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{100, 299}, pressGlobal + QPointF{0, -100}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QApplication::processEvents();
    expectToolbarBelow("裁剪松手之后");
}

/**
 * @brief 钉住没有捕获区域的画布也能本地裁剪：视图照报，宿主不凭空造区域
 * @details 空白画布与没有区域的窗口截图走这一条：裁剪只改画布，F5 仍按无区域处理。
 */
TEST_F(AnnotationWindowFixture, LocalCropWithEmptyCaptureRegionStaysUnbookkept)
{
    auto window   = makeWindow();
    auto captured = makeCanvas(QSize(200, 100));
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect{});
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    QSignalSpy cropped{window.get(), &GyanisScribe::Gui::AnnotationWindow::canvasCropped};

    dragOnView(*view, QPoint{0, 50}, QPoint{20, 50});
    QApplication::processEvents();

    ASSERT_EQ(cropped.count(), 1) << "没有捕获区域时视图仍要报本地裁剪";
    const auto localRect = cropped.last().at(0).toRect();
    EXPECT_EQ(localRect, QRect(20, 0, 180, 100));
    EXPECT_TRUE(GyanisScribe::Core::regionAfterCanvasCrop(QRect{}, localRect).isNull()) << "空捕获区域被裁剪凭空造出了一块区域";
}

/**
 * @brief 钉住小数倍比下的本地裁剪：裁出来的物理像素与逻辑尺寸互指同一块
 */
TEST_F(AnnotationWindowFixture, LocalCropAtFractionalDeviceRatiosKeepsPhysicalPixelsAligned)
{
    for (const qreal ratio: {1.25, 1.5, 2.0})
    {
        auto window            = makeWindow();
        auto captured          = makeCanvas(QSize(200, 100), ratio);
        captured.logicalRegion = QRect(100, 100, 200, 100);
        window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
        QApplication::processEvents();
        ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
        auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
        ASSERT_NE(view, nullptr);

        dragOnView(*view, QPoint{0, 50}, QPoint{30, 50});
        QApplication::processEvents();

        const auto &canvas = engine().canvas();
        ASSERT_EQ(canvas.logicalSize, QSize(170, 100)) << "倍比 " << ratio;
        EXPECT_DOUBLE_EQ(canvas.devicePixelRatio, ratio);
        const auto physical = GyanisScribe::Core::toPhysicalRect(QRect{QPoint{0, 0}, canvas.logicalSize}, ratio);
        ASSERT_TRUE(physical.has_value()) << "倍比 " << ratio;
        EXPECT_EQ(physical->size(), canvas.image.size()) << "倍比 " << ratio << " 下逻辑尺寸与物理像素没有互指同一块";
        EXPECT_EQ(window->geometry(), QRect(130, 100, 170, 100));
    }
}

/**
 * @brief 钉住长图与超屏画布只平移、不裁剪：边界抓点不显形也不起步
 */
TEST_F(AnnotationWindowFixture, LongCanvasDoesNotShowOrStartCropGrips)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 2000));
    captured.logicalRegion = QRect(100, 100, 200, 2000);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 2000));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_GT(view->canvasDisplayRectForTesting().height(), view->height()) << "长图没有溢出，用例前提不成立";

    QSignalSpy  cropped{window.get(), &GyanisScribe::Gui::AnnotationWindow::canvasCropped};
    const QRect before = window->geometry();

    dragOnView(*view, QPoint{0, 500}, QPoint{0, 400});
    QApplication::processEvents();

    EXPECT_EQ(window->geometry(), before) << "长图边缘被当成了裁剪抓点";
    EXPECT_EQ(engine().canvas().logicalSize, QSize(200, 2000)) << "长图被裁了";
    EXPECT_EQ(cropped.count(), 0);
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 100)) << "拖边缘没有平移长图";
    EXPECT_TRUE(view->cropMagnifierRectForTesting().isEmpty()) << "长图不该出现裁剪放大镜";
}

/**
 * @brief 钉住裁剪抓点跟着悬停显形，且只在状态翻转时重绘
 * @details 按生产默认的选择档开窗：载入画布与改窗口尺寸都会算一次抓点，那时指针还没进来，
 *          抓点不能按默认的 (0,0) 亮在第一帧上；贴到边界才亮并重绘一次；
 *          停在同一片抓点带里继续移动不重绘；回到画布中央与离开视图都收起来并重绘；
 *          重开一轮也不沿用上一轮的悬停状态。
 *          抓点是不是真的画出来另取一小块窗口像素核对：只看状态位查不出绘制有没有读它。
 */
TEST_F(AnnotationWindowFixture, CropGripsFollowTheHoverAndRepaintOnlyOnChange)
{
    // 工具要在开窗之前就切好：生产默认就是选择档，开窗路径上那两次重算都按它走
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 100));
    captured.logicalRegion = QRect(100, 100, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_EQ(view->size(), QSize(200, 100)) << "视图没铺满窗口，控件坐标与画布坐标对不上";
    ASSERT_EQ(engine().activeTool(), ToolKind::Select) << "开窗后的工具不是选择档，用例前提不成立";

    // 左边中点那一枚抓点及其上下几行：整块比对，单个像素容易正压在提示线上
    const auto leftGripPatch = [view] { return view->grab().toImage().copy(QRect{0, 45, 7, 9}); };

    PaintWatcher paints{view};
    QApplication::processEvents();
    EXPECT_FALSE(view->canvasGripsVisibleForTesting()) << "开窗后光标还没进来，抓点就亮着了";
    const auto openPatch = leftGripPatch();

    // 每次从投递前的计数起算：取像素的 grab() 自己也可能带出一次重绘，绝对计数会把它算进来
    const auto hover = [&](const QPoint &point)
    {
        const int  before = paints.count;
        QMouseEvent move{QEvent::MouseMove, QPointF{point}, view->mapToGlobal(point), Qt::NoButton, Qt::NoButton, Qt::NoModifier};
        QApplication::sendEvent(view, &move);
        QApplication::processEvents();
        return paints.count - before;
    };

    EXPECT_EQ(hover(QPoint{100, 50}), 0) << "光标在画布中央也重绘了";
    EXPECT_FALSE(view->canvasGripsVisibleForTesting()) << "光标在画布中央，抓点不该亮";

    EXPECT_EQ(hover(QPoint{0, 50}), 1) << "抓点亮起来没有重绘一次";
    EXPECT_TRUE(view->canvasGripsVisibleForTesting()) << "光标贴到画布左边界，抓点没亮";
    EXPECT_NE(leftGripPatch(), openPatch) << "状态位说抓点亮了，画面上却没画出来";

    EXPECT_EQ(hover(QPoint{4, 52}), 0) << "状态没变却按帧重绘";
    EXPECT_TRUE(view->canvasGripsVisibleForTesting()) << "同一条边上换了个点，抓点不该收起来";

    EXPECT_EQ(hover(QPoint{100, 50}), 1) << "抓点收起来没有重绘一次";
    EXPECT_FALSE(view->canvasGripsVisibleForTesting()) << "光标回到画布中央，抓点还亮着";
    EXPECT_EQ(leftGripPatch(), openPatch) << "开窗那一帧已经画着抓点：悬停判定没管住绘制";

    ASSERT_EQ(hover(QPoint{0, 50}), 1) << "抓点没有跟着再亮一次";
    ASSERT_TRUE(view->canvasGripsVisibleForTesting()) << "光标又贴回边界，抓点没再亮";
    const int beforeLeave = paints.count;
    QEvent    leave{QEvent::Leave};
    QApplication::sendEvent(view, &leave);
    QApplication::processEvents();
    EXPECT_EQ(paints.count - beforeLeave, 1) << "离开视图没有把抓点收起来重绘";
    EXPECT_FALSE(view->canvasGripsVisibleForTesting()) << "光标离开视图，抓点还亮着";

    // 再贴回边界把状态置成「指针在视图里、抓点正亮着」，然后重开一轮：这套状态不能跟着过来
    ASSERT_EQ(hover(QPoint{0, 50}), 1) << "抓点没有为下一轮的准备再亮一次";
    auto nextCanvas          = makeCanvas(QSize(160, 90));
    nextCanvas.logicalRegion = QRect(200, 200, 160, 90);
    window->startAnnotation(nextCanvas, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(200, 200, 160, 90));
    QApplication::processEvents();
    EXPECT_FALSE(view->canvasGripsVisibleForTesting()) << "新一轮开窗沿用了上一轮的悬停状态";
}

/**
 * @brief 钉住裁剪放大镜从当前画布取样
 * @details 画布灰：放大镜中心是灰才说明取样源是引擎画布，而不是别的画面。
 */
TEST_F(AnnotationWindowFixture, CropMagnifierSamplesTheCurrentCanvas)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(400, 400));
    captured.logicalRegion = QRect(100, 100, 400, 400);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 400, 400));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    const QPoint  pressLocal{399, 150};
    const QPoint  moveLocal{379, 150};
    const QPointF pressGlobal{view->mapToGlobal(pressLocal)};
    const QPointF moveGlobal{view->mapToGlobal(moveLocal)};
    QMouseEvent   press{QEvent::MouseButtonPress, QPointF{pressLocal}, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{moveLocal}, moveGlobal, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    QApplication::processEvents();

    const auto magnifier = view->cropMagnifierRectForTesting();
    ASSERT_FALSE(magnifier.isEmpty()) << "拖右边框时没有出现放大镜";
    EXPECT_TRUE(view->rect().contains(magnifier)) << "放大镜画到了控件外";
    EXPECT_FALSE(view->cropMagnifierReadoutRectForTesting().isEmpty()) << "放大镜下沿没有读数条";
    // 读数报的是这一块新范围（右边从 400 拖到 380），不是视图本身的 400×400
    EXPECT_TRUE(view->cropReadoutTextForTesting().startsWith(QStringLiteral("380×400")))
            << "读数条报的不是这一趟裁剪的新范围：" << view->cropReadoutTextForTesting().toStdString();

    const auto shot = view->grab().toImage();
    EXPECT_EQ(shot.pixelColor(magnifier.center()), QColor(180, 180, 180)) << "放大镜没有从当前画布取样";

    QSignalSpy  cropped{window.get(), &GyanisScribe::Gui::AnnotationWindow::canvasCropped};
    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{moveLocal}, moveGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QApplication::processEvents();

    EXPECT_TRUE(view->cropMagnifierRectForTesting().isEmpty()) << "松手后放大镜还留在画面上";
    ASSERT_EQ(cropped.count(), 1);
    EXPECT_EQ(cropped.last().at(0).toRect(), QRect(0, 0, 380, 400));
}

/**
 * @brief 钉住贴着画布边缘的图形身体先被选中，抓点排在图形命中之后
 * @details 按下点在左边界 8 像素带内、又落在图形身上：这里要拖的是图形，
 *          先问抓点会把这一趟变成缩小画布，图形一动不动。
 */
TEST_F(AnnotationWindowFixture, ShapeBodyNearTheEdgeIsSelectedBeforeCropGrip)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 100));
    captured.logicalRegion = QRect(100, 100, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(drawAndSelect({2, 20}, {100, 80}).has_value());
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    const auto boundsBefore = engine().selectionBounds();
    ASSERT_TRUE(boundsBefore.has_value());
    const QRect windowBefore = window->geometry();
    QSignalSpy  cropped{window.get(), &GyanisScribe::Gui::AnnotationWindow::canvasCropped};

    dragOnView(*view, QPoint{5, 60}, QPoint{15, 65});
    QApplication::processEvents();

    EXPECT_EQ(window->geometry(), windowBefore) << "贴着画布边缘的图形被当成了裁剪抓点";
    EXPECT_EQ(engine().canvas().logicalSize, QSize(200, 100)) << "按下图形却裁了画布";
    EXPECT_EQ(cropped.count(), 0);
    const auto boundsAfter = engine().selectionBounds();
    ASSERT_TRUE(boundsAfter.has_value());
    EXPECT_EQ(boundsAfter->topLeft(), boundsBefore->topLeft() + QPoint(10, 5)) << "按在图形身上没有把它拖走";
}

/**
 * @brief 钉住图内单击仍只是清选中：新的整体挪动不能把一次点击变成一次搬窗或裁剪
 */
TEST_F(AnnotationWindowFixture, ClickInsideBlankWithoutMovingStillClearsSelection)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(200, 100));
    captured.screenName    = QStringLiteral("FakeScreen-9");
    captured.logicalRegion = QRect(100, 100, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    ASSERT_TRUE(drawAndSelect({10, 10}, {80, 60}).has_value());
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    int crops = 0;
    QObject::connect(window.get(), &GyanisScribe::Gui::AnnotationWindow::canvasCropped, [&crops](const QRect &) { ++crops; });

    const auto    before = window->geometry();
    const QPointF global = view->mapToGlobal(QPoint{150, 25});
    QMouseEvent   press{QEvent::MouseButtonPress, QPointF{150, 25}, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{150, 25}, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);

    EXPECT_EQ(window->geometry(), before) << "单击把窗口挪走了";
    EXPECT_TRUE(engine().selections().empty()) << "单击空白没有清掉图形的选中";
    EXPECT_EQ(crops, 0) << "单击空白不该裁剪画布";
}

/**
 * @brief 钉住工具栏空白处按住拖动也能整体搬窗
 * @details 工具栏是独立浮窗，没有标题栏可拖；空白处是它唯一的拖动入口。
 *          空白点按 childAt 实找，不假定某个坐标一定是空的。
 */
TEST_F(AnnotationWindowFixture, ToolbarBlankDragMovesWindow)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas(QSize(200, 100)), QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();

    auto &toolbar = window->toolbar();
    ASSERT_TRUE(toolbar.isVisible());

    QPoint blank{-1, -1};
    for (int y = 0; y < toolbar.height() && blank.x() < 0; ++y)
    {
        for (int x = 0; x < toolbar.width(); ++x)
        {
            if (toolbar.childAt(QPoint{x, y}) == nullptr)
            {
                blank = QPoint{x, y};
                break;
            }
        }
    }
    ASSERT_GE(blank.x(), 0) << "工具栏上找不到不属于任何子控件的空白点";

    const QRect   original    = window->geometry();
    const QPointF pressGlobal = toolbar.mapToGlobal(blank);
    QMouseEvent   press{QEvent::MouseButtonPress, QPointF{blank}, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(&toolbar, &press);
    const QPointF moveGlobal = pressGlobal + QPointF{10, 6};
    QMouseEvent   move{QEvent::MouseMove, QPointF{blank} + QPointF{10, 6}, moveGlobal, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(&toolbar, &move);

    EXPECT_EQ(window->geometry(), original.translated(10, 6)) << "拖工具栏空白没有搬动窗口";

    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{blank} + QPointF{10, 6}, moveGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(&toolbar, &release);

    EXPECT_EQ(window->geometry(), original.translated(10, 6)) << "松手把手的位置改了";
}

/**
 * @brief 钉住按在工具栏按钮上不搬窗：按钮上的一拖属于按钮自己
 */
TEST_F(AnnotationWindowFixture, ToolbarButtonPressDoesNotMoveWindow)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas(QSize(200, 100)), QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();

    auto &toolbar = window->toolbar();
    auto *button  = toolbar.findChild<QToolButton *>(QStringLiteral("annotationColorButton"));
    ASSERT_NE(button, nullptr);

    const QRect   original = window->geometry();
    const QPoint  local    = button->mapTo(&toolbar, button->rect().center());
    const QPointF pressGlobal = toolbar.mapToGlobal(local);
    QMouseEvent   press{QEvent::MouseButtonPress, QPointF{local}, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(&toolbar, &press);
    const QPointF moveGlobal = pressGlobal + QPointF{15, 9};
    QMouseEvent   move{QEvent::MouseMove, QPointF{local} + QPointF{15, 9}, moveGlobal, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(&toolbar, &move);
    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{local} + QPointF{15, 9}, moveGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(&toolbar, &release);

    EXPECT_EQ(window->geometry(), original) << "按在按钮上把窗口拖走了";
}

/**
 * @brief 钉住按在工具栏分组竖线上不搬窗：竖线是控件，不算空白
 * @details 竖线设了鼠标穿透，childAt 会跳过它；只按 childAt 判空白的话，按在线上的一拖
 *          会把整扇窗口搬走。
 */
TEST_F(AnnotationWindowFixture, ToolbarSeparatorPressDoesNotMoveWindow)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas(QSize(200, 100)), QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();

    auto &toolbar = window->toolbar();
    ASSERT_TRUE(toolbar.isVisible());

    // 竖线是工具栏上唯一设了鼠标穿透的直接子控件，按这个属性找它，不假定它落在哪个坐标
    QWidget *separator = nullptr;
    for (auto *child: toolbar.findChildren<QWidget *>(QString{}, Qt::FindDirectChildrenOnly))
    {
        if (!child->isHidden() && child->testAttribute(Qt::WA_TransparentForMouseEvents))
        {
            separator = child;
            break;
        }
    }
    ASSERT_NE(separator, nullptr) << "工具栏上找不到分组竖线";

    const QPoint local = separator->mapTo(&toolbar, separator->rect().center());
    ASSERT_EQ(toolbar.childAt(local), nullptr) << "分组竖线没有鼠标穿透，用例前提不成立";

    const QRect   original    = window->geometry();
    const QPointF pressGlobal = toolbar.mapToGlobal(local);
    QMouseEvent   press{QEvent::MouseButtonPress, QPointF{local}, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(&toolbar, &press);
    const QPointF moveGlobal = pressGlobal + QPointF{12, 7};
    QMouseEvent   move{QEvent::MouseMove, QPointF{local} + QPointF{12, 7}, moveGlobal, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(&toolbar, &move);
    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{local} + QPointF{12, 7}, moveGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(&toolbar, &release);

    EXPECT_EQ(window->geometry(), original) << "按在分组竖线上把窗口拖走了";
}

/**
 * @brief 钉住画布溢出时选择档拖空白是平移画布，不是搬窗
 * @details 长图与超屏截图的本事在平移：这时窗口本身就是整块屏幕大，搬窗没有意义。
 */
TEST_F(AnnotationWindowFixture, SelectBlankDragOnOversizedCanvasPansInsteadOfMovingWindow)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(600, 400));
    captured.logicalRegion = QRect(0, 0, 600, 400);
    window->startAnnotation(captured, QRect(0, 0, 300, 200), QRect(0, 0, 300, 200), QRect(0, 0, 600, 400));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(view->canvasDisplayRectForTesting().height() > view->height()) << "这张画布没有溢出，用例前提不成立";

    const QRect original = window->geometry();
    QMouseEvent  press{QEvent::MouseButtonPress, QPointF{100, 50}, view->mapToGlobal(QPoint{100, 50}), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{80, 40}, view->mapToGlobal(QPoint{80, 40}), Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);

    EXPECT_EQ(window->geometry(), original) << "画布溢出时把窗口搬走了";
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(20, 10)) << "画布没有跟着拖动平移";

    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{80, 40}, view->mapToGlobal(QPoint{80, 40}), Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(20, 10)) << "松手把手的位置改了";
}

/**
 * @brief 钉住整屏画布也能把窗口挪出屏幕一部分
 * @details 移动不做屏内夹取：边界由指针决定，用户可把整屏窗口拖到大半在屏外。
 */
TEST_F(AnnotationWindowFixture, FullScreenWindowCanMovePartiallyOffScreen)
{
    auto window            = makeWindow();
    auto captured          = makeCanvas(QSize(1920, 1080));
    captured.logicalRegion = QRect(0, 0, 1920, 1080);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(0, 0, 1920, 1080));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    const QRect original = window->geometry();
    QMouseEvent  press{QEvent::MouseButtonPress, QPointF{900, 500}, view->mapToGlobal(QPoint{900, 500}), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{950, 520}, view->mapToGlobal(QPoint{950, 520}), Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{950, 520}, view->mapToGlobal(QPoint{950, 520}), Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);

    EXPECT_EQ(window->geometry(), original.translated(50, 20)) << "整屏窗口被夹住，挪不动";
    EXPECT_GT(window->geometry().right(), 1920) << "窗口没能越出屏幕一部分";
}

/**
 * @brief 钉住标注窗四周有一圈只上屏的主色提示线
 * @details 标注窗与桌面内容逐像素相同，没有这圈线时用户分不清哪一块是截图。
 *          判据同时反向确认它没有进成品：exportImage 的边缘仍是底图色。
 */
TEST_F(AnnotationWindowFixture, TheAnnotationWindowShowsAScreenOnlyFrame)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas(QSize(200, 100)), QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();

    const auto frame = window->grab().toImage();
    ASSERT_FALSE(frame.isNull());
    const auto accent = GyanisScribe::Gui::kAccentColor;
    const auto edgeY  = frame.height() / 2;
    EXPECT_EQ(frame.pixelColor(0, edgeY), accent) << "左边没有提示线";
    EXPECT_EQ(frame.pixelColor(frame.width() - 1, edgeY), accent) << "右边没有提示线";
    EXPECT_EQ(frame.pixelColor(frame.width() / 2, 0), accent) << "上边没有提示线";
    EXPECT_EQ(frame.pixelColor(frame.width() / 2, frame.height() - 1), accent) << "下边没有提示线";

    EXPECT_EQ(engine().exportImage().pixelColor(0, 50), QColor(180, 180, 180)) << "提示线被烘进成品了";
}

/**
 * @brief 钉住比视口小的画布按 1:1 居中摆放，画布之外铺主题窗口色
 * @details 画布不再放大填满视口：屏幕上的一个逻辑像素就是一个画布像素。视口比画布大时
 *          画布居中，四周留出的位置必须填主题窗口色，否则无边框窗会露出系统白底。
 */
TEST_F(AnnotationWindowFixture, ViewportDrawsCanvasAtOneToOneOverThemeBackground)
{
    auto window   = makeWindow();
    auto captured = makeCanvas(QSize(200, 100));
    captured.logicalRegion = QRect(100, 100, 200, 100);
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    window->resize(400, 300);
    QApplication::processEvents();
    EXPECT_EQ(view->canvasDisplayRectForTesting(), QRect(100, 100, 200, 100)) << "画布被缩放了";

    const QImage image = view->grab().toImage();
    EXPECT_EQ(image.pixelColor(2, 2), view->palette().color(QPalette::Window)) << "画布外不是主题底";
    EXPECT_EQ(image.pixelColor(4, 4), view->palette().color(QPalette::Window));
}

/**
 * @brief 钉住不透明底图铺满视口时不再先铺一遍窗口底色
 * @details 那层底色会被紧接着的整窗 drawImage 整体盖掉，只剩一次多余的整窗写。
 *          判据同时反向确认该铺的照铺：视口比画布大时要露出主题底，带透明通道的底图更要垫一层。
 */
TEST_F(AnnotationWindowFixture, OpaqueCanvasFillingTheViewportSkipsTheBackgroundFill)
{
    const auto opaqueCanvas = [](const QSize &logicalSize)
    {
        CapturedImage captured;
        captured.image            = QImage{logicalSize, QImage::Format_RGB32};
        captured.image.fill(QColor{180, 180, 180});
        captured.logicalSize      = logicalSize;
        captured.devicePixelRatio = 1.0;
        captured.screenName       = QStringLiteral("TestScreen");
        return captured;
    };

    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);
    engine().loadCanvas(opaqueCanvas(QSize{200, 100}));
    view.grab();
    EXPECT_EQ(view.backgroundFillCountForTesting(), 0) << "不透明底图铺满视口，窗口底色还是先铺了一遍";

    // 视口放大：画布按 1:1 居中，四周露出来的那圈必须铺主题底
    view.resize(400, 300);
    view.grab();
    EXPECT_EQ(view.backgroundFillCountForTesting(), 1) << "画布之外没铺窗口底色";

    // 带透明通道的底图下面要垫一层，棋盘格才透得出格线
    CapturedImage transparent;
    transparent.image            = QImage{QSize{200, 100}, QImage::Format_ARGB32_Premultiplied};
    transparent.image.fill(Qt::transparent);
    transparent.logicalSize      = QSize{200, 100};
    transparent.devicePixelRatio = 1.0;
    transparent.screenName       = QStringLiteral("TestScreen");
    view.resize(200, 100);
    engine().loadCanvas(transparent);
    view.grab();
    EXPECT_EQ(view.backgroundFillCountForTesting(), 2) << "透明底图没垫窗口底色";
}

/**
 * @brief 钉住滚轮平移：一格走 48 逻辑像素，滚到底夹在溢出量上，无溢出的轴不动
 * @details 画布 400 高、视口 100 高，纵向可动范围是 300。滚轮向下一格应当下移 48 像素；
 *          再滚很多格只能停在 300；横向没有溢出，Shift 把滚轮切成横滚也不该改偏移。
 */
TEST_F(AnnotationWindowFixture, WheelPansLongCanvasAndClampsToOverflow)
{
    auto window   = makeWindow();
    auto captured = makeCanvas(QSize(200, 400));
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 400));
    QApplication::processEvents();
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    window->resize(200, 100);
    QApplication::processEvents();

    const auto wheel = [view](const int notches, const Qt::KeyboardModifiers modifiers)
    {
        const QPointF local{100.0, 50.0};
        QWheelEvent event{local,
                          QPointF{view->mapToGlobal(local.toPoint())},
                          QPoint{},
                          QPoint{0, -120 * notches},
                          Qt::NoButton,
                          modifiers,
                          Qt::NoScrollPhase,
                          false};
        QApplication::sendEvent(view, &event);
    };

    wheel(1, Qt::NoModifier);
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 48)) << "滚轮一格没走 48 逻辑像素";
    wheel(100, Qt::NoModifier);
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 300)) << "滚到底没有夹在画布与视口的高度差上";
    wheel(1, Qt::ShiftModifier);
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 300)) << "横向没有溢出，Shift 滚轮却改了偏移";

    // 换成横向溢出的画布：Shift 把滚轮切成横滚，一格同样走 48 逻辑像素
    auto wideCanvas          = makeCanvas(QSize(400, 100));
    wideCanvas.logicalRegion = QRect(100, 100, 400, 100);
    window->startAnnotation(wideCanvas, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 400, 100));
    QApplication::processEvents();
    window->resize(200, 100);
    QApplication::processEvents();

    wheel(1, Qt::ShiftModifier);
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(48, 0)) << "横向有溢出时 Shift 滚轮没有把纵向滚切成横滚";
}

/**
 * @brief 钉住画布滚轮调线宽：步进、夹住、滑块/提示/选中图形同步，连续滚轮一步撤销，不连带平移
 * @details 点工具栏「矩形」后画一条并选中，滚轮每格走一档（4→6→8），顶档再往上停住；
 *          向下滚走回底档并在 2 停住；拖滑块再滚轮从新档位接着走。滚轮走的也是 toolbar 的滑块路径，
 *          选中的矩形随之改线宽且连滚多档只占一步撤销。
 */
TEST_F(AnnotationWindowFixture, WheelOverCanvasStepsWidthAndSyncsSliderPreviewAndUndo)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    QApplication::processEvents();
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    auto *slider = window->toolbar().findChild<QSlider *>();
    ASSERT_NE(slider, nullptr);
    ASSERT_EQ(engine().activeTool(), ToolKind::Rectangle);
    ASSERT_EQ(window->toolbar().currentWidth(), 4);

    const auto selectedShapeWidth = [this]() -> int
    {
        const auto *annotationEngine = dynamic_cast<const GyanisScribe::Core::AnnotationEngine *>(&engine());
        if (annotationEngine == nullptr)
        {
            return -1;
        }
        const auto shape = annotationEngine->shapeForTesting(GyanisScribe::Core::AnnotationSelection{ToolKind::Rectangle, 0});
        return shape.has_value() ? shape->lineWidth : -1;
    };
    ASSERT_TRUE(drawAndSelect({20, 20}, {80, 60}).has_value()) << "用例前提没画上矩形";
    ASSERT_EQ(selectedShapeWidth(), 4) << "用例前提选中项的线宽不是默认档";

    const auto wheel = [view](const int angleY)
    {
        const QPointF local{100.0, 50.0};
        QWheelEvent event{local, QPointF{view->mapToGlobal(local.toPoint())}, QPoint{}, QPoint{0, angleY}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false};
        QApplication::sendEvent(view, &event);
    };

    wheel(120);
    EXPECT_EQ(window->toolbar().currentWidth(), 6) << "滚轮向上一格没有从 4 走到 6";
    EXPECT_EQ(slider->value(), 2) << "滚轮改了线宽，滑块没跟着走";
    EXPECT_EQ(slider->toolTip(), QString::fromUtf8("线宽（当前 6 像素；在画布上滚动滚轮可调节）")) << "滚轮调整时提示没实时反馈当前粗细";
    EXPECT_EQ(selectedShapeWidth(), 6) << "滚轮改了线宽，选中的矩形预览没跟上";

    wheel(120);
    EXPECT_EQ(window->toolbar().currentWidth(), 8);
    EXPECT_EQ(slider->value(), 3);
    EXPECT_EQ(selectedShapeWidth(), 8);
    wheel(120);
    EXPECT_EQ(window->toolbar().currentWidth(), 8) << "顶档再往上该停住";
    EXPECT_EQ(slider->value(), 3);
    EXPECT_EQ(selectedShapeWidth(), 8);

    wheel(-120);
    EXPECT_EQ(window->toolbar().currentWidth(), 6);
    EXPECT_EQ(slider->value(), 2);
    EXPECT_EQ(selectedShapeWidth(), 6);
    wheel(-120 * 10);
    EXPECT_EQ(window->toolbar().currentWidth(), 2) << "向下滚该一直走到并夹在底档";
    EXPECT_EQ(slider->value(), 0);
    EXPECT_EQ(slider->toolTip(), QString::fromUtf8("线宽（当前 2 像素；在画布上滚动滚轮可调节）"));
    EXPECT_EQ(selectedShapeWidth(), 2);
    wheel(-120);
    EXPECT_EQ(window->toolbar().currentWidth(), 2) << "底档再往下该停住";
    EXPECT_EQ(selectedShapeWidth(), 2);

    // 手动拖滑块和滚轮是同一份状态：滑块拖到 6 像素后，滚轮从 6 接着走
    slider->setValue(2);
    EXPECT_EQ(window->toolbar().currentWidth(), 6);
    EXPECT_EQ(selectedShapeWidth(), 6) << "拖滑块没把选中图形改到新线宽";
    wheel(120);
    EXPECT_EQ(window->toolbar().currentWidth(), 8) << "拖过滑块后滚轮没从滑块的新档位接着走";
    EXPECT_EQ(slider->value(), 3);
    EXPECT_EQ(selectedShapeWidth(), 8);
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 0)) << "调线宽顺手把画布滚了";

    // 这一串滚轮与拖滑块落在同一目标上，撤销一步回到最初的 4 像素
    ASSERT_TRUE(engine().undo().has_value());
    EXPECT_EQ(selectedShapeWidth(), 4) << "连续滚轮改线宽占了多步撤销，一步没回到最初的 4 像素";
}

/**
 * @brief 钉住滚轮优先级：裸纵向滚轮在画布内归线宽；带修饰键、在画布外或工具不吃线宽时照旧走平移
 * @details 长画布（200×400 放进 200×100 视口）上裸滚轮调宽后偏移必须还是 0，不能顺手滚走画布；
 *          Ctrl+滚轮落回原平移路；Shift+滚轮始终是横滚（换 400×100 宽画布验一格 48）；文字工具不吃线宽，
 *          裸滚轮仍应平移；画布小于视口时居中，落在画布外的裸滚轮也不改线宽。
 */
TEST_F(AnnotationWindowFixture, WheelOverCanvasStepsWidthAndKeepsOtherGesturesPanning)
{
    auto window = makeWindow();
    const auto wheelOn = [](GyanisScribe::Gui::AnnotationView &view, const QPointF local, const int angleY, const Qt::KeyboardModifiers modifiers)
    {
        QWheelEvent event{local, QPointF{view.mapToGlobal(local.toPoint())}, QPoint{}, QPoint{0, angleY}, Qt::NoButton, modifiers, Qt::NoScrollPhase, false};
        QApplication::sendEvent(&view, &event);
    };

    window->startAnnotation(makeCanvas({200, 400}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{100, 100, 200, 400});
    QApplication::processEvents();
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    window->resize(200, 100);
    QApplication::processEvents();
    ASSERT_EQ(engine().activeTool(), ToolKind::Rectangle);
    ASSERT_EQ(window->toolbar().currentWidth(), 4);

    wheelOn(*view, {100.0, 50.0}, 120, Qt::NoModifier);
    EXPECT_EQ(window->toolbar().currentWidth(), 6) << "画布内的裸纵向滚轮该调线宽";
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 0)) << "调线宽顺带把长画布平移了，两种滚轮行为打架";

    wheelOn(*view, {100.0, 50.0}, -120, Qt::ControlModifier);
    EXPECT_EQ(window->toolbar().currentWidth(), 6) << "Ctrl+滚轮不归线宽管，不该改线宽";
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 48)) << "带 Ctrl 的滚轮没有落回原来的平移路";

    // 换横向溢出的宽画布：Shift 把纵向滚轮切成横滚，不能改线宽
    auto wideCanvas = makeCanvas(QSize(400, 100));
    wideCanvas.logicalRegion = QRect(100, 100, 400, 100);
    window->startAnnotation(wideCanvas, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 400, 100));
    QApplication::processEvents();
    window->resize(200, 100);
    QApplication::processEvents();
    const int widthBeforeShift = window->toolbar().currentWidth();
    ASSERT_EQ(view->panOffsetForTesting(), QPoint(0, 0)) << "换画布后平移偏移没归零";
    wheelOn(*view, {100.0, 50.0}, -120, Qt::ShiftModifier);
    EXPECT_EQ(window->toolbar().currentWidth(), widthBeforeShift) << "Shift+滚轮该留给横滚，不改线宽";
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(48, 0)) << "横向有溢出时 Shift+纵向滚轮没有切成横滚";

    // 文字工具不吃线宽：换回竖向长画布，裸滚轮回到平移路，不偷偷改宽度
    auto *slider = window->toolbar().findChild<QSlider *>();
    ASSERT_NE(slider, nullptr);
    window->startAnnotation(makeCanvas({200, 400}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{100, 100, 200, 400});
    QApplication::processEvents();
    window->resize(200, 100);
    QApplication::processEvents();
    slider->setValue(1);
    ASSERT_EQ(window->toolbar().currentWidth(), 4);
    pressKeyOn(*window, Qt::Key_T);
    ASSERT_EQ(engine().activeTool(), ToolKind::Text) << "按 T 没切到文字工具";
    wheelOn(*view, {100.0, 50.0}, -120, Qt::NoModifier);
    EXPECT_EQ(window->toolbar().currentWidth(), 4) << "文字不吃线宽，裸滚轮却改了线宽";
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 48)) << "文字工具下裸滚轮没有回到平移";

    // 画布比视口小：画布居中在视口内，画布外的裸滚轮不改线宽
    window->startAnnotation(makeCanvas({100, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{100, 100, 100, 100});
    QApplication::processEvents();
    window->resize(200, 200);
    QApplication::processEvents();
    ASSERT_EQ(view->canvasDisplayRectForTesting(), QRect(50, 50, 100, 100)) << "用例前提画布没居中在视口里";
    pressKeyOn(*window, Qt::Key_R);
    ASSERT_EQ(engine().activeTool(), ToolKind::Rectangle);
    ASSERT_EQ(window->toolbar().currentWidth(), 4);
    wheelOn(*view, {10.0, 10.0}, 120, Qt::NoModifier);
    EXPECT_EQ(window->toolbar().currentWidth(), 4) << "指针在画布外的裸滚轮不该改线宽";
    wheelOn(*view, {100.0, 100.0}, 120, Qt::NoModifier);
    EXPECT_EQ(window->toolbar().currentWidth(), 6) << "指针回到画布内后滚轮该恢复调线宽";
}

/**
 * @brief 钉住高精度滚轮先攒满一格再走一档，换手势时余量清零
 * @details 触控板一格常远小于 120：60 两次才该走一档；攒了 60 后插入一次 Shift+滚轮（不属线宽手势），
 *          余量不能留到下一次裸滚轮里。
 */
TEST_F(AnnotationWindowFixture, WheelWidthAccumulatesHighPrecisionDeltasAndResetsOnOtherGestures)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    QApplication::processEvents();
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_EQ(engine().activeTool(), ToolKind::Rectangle);
    ASSERT_EQ(window->toolbar().currentWidth(), 4);
    const auto wheel = [view](const int angleY, const Qt::KeyboardModifiers modifiers)
    {
        const QPointF local{100.0, 50.0};
        QWheelEvent event{local, QPointF{view->mapToGlobal(local.toPoint())}, QPoint{}, QPoint{0, angleY}, Qt::NoButton, modifiers, Qt::NoScrollPhase, false};
        QApplication::sendEvent(view, &event);
    };

    wheel(60, Qt::NoModifier);
    EXPECT_EQ(window->toolbar().currentWidth(), 4) << "不足一格就改了档位";
    wheel(60, Qt::NoModifier);
    EXPECT_EQ(window->toolbar().currentWidth(), 6) << "两次 60 攒满一格没走一档";
    wheel(60, Qt::NoModifier);
    EXPECT_EQ(window->toolbar().currentWidth(), 6) << "余下的 60 不该提前走档";

    // 插入一次不归线宽管的滚轮手势：余量清零，下一次 60 不能与旧的 60 凑成一格
    wheel(60, Qt::ShiftModifier);
    EXPECT_EQ(window->toolbar().currentWidth(), 6) << "Shift+滚轮不该改线宽";
    wheel(60, Qt::NoModifier);
    EXPECT_EQ(window->toolbar().currentWidth(), 6) << "余量没清零，旧的 60 与新的 60 凑成了一格";
    wheel(60, Qt::NoModifier);
    EXPECT_EQ(window->toolbar().currentWidth(), 8) << "重新攒满 60+60 没走一档";
}

/**
 * @brief 钉住全屏静止层只有画布框内改线宽：压暗区上的滚轮归平移，且不攒线宽余量
 * @details 冻屏层铺满 1920×1080，画布显示区是选区 (100,100,200,100)；压暗区上的裸滚轮老规则是平移，
 *          不能改线宽，也不能把不足一格的线宽余量带进画布内。
 */
TEST_F(AnnotationWindowFixture, WheelOnFrozenStageStepsWidthOnlyInsideCanvas)
{
    auto window = makeFrozenWindow();
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    auto *slider = window->toolbar().findChild<QSlider *>();
    ASSERT_NE(slider, nullptr);
    ASSERT_EQ(engine().activeTool(), ToolKind::Rectangle);
    ASSERT_EQ(window->toolbar().currentWidth(), 4);
    const QRect canvasRect = view->canvasDisplayRectForTesting();
    ASSERT_EQ(canvasRect, QRect(100, 100, 200, 100)) << "用例前提冻屏显示区不对";
    const QPointF inside = QPointF{canvasRect.center()};
    const QPointF outside{10.0, 10.0};
    ASSERT_TRUE(canvasRect.contains(inside.toPoint()));
    ASSERT_FALSE(canvasRect.contains(outside.toPoint()));
    const auto wheel = [view](const QPointF local, const int angleY)
    {
        QWheelEvent event{local, QPointF{view->mapToGlobal(local.toPoint())}, QPoint{}, QPoint{0, angleY}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false};
        QApplication::sendEvent(view, &event);
    };

    wheel(outside, 120);
    EXPECT_EQ(window->toolbar().currentWidth(), 4) << "压暗区上的裸滚轮改了线宽";
    EXPECT_EQ(slider->value(), 1);
    wheel(outside, 60);   // 压暗区半格：不属线宽路，余量清零
    wheel(inside, 60);    // 画布内半格：只应攒到 60
    EXPECT_EQ(window->toolbar().currentWidth(), 4) << "压暗区的半格被带进画布内凑成了一格";
    wheel(inside, 60);
    EXPECT_EQ(window->toolbar().currentWidth(), 6) << "画布内两次 60 没走一档";
    wheel(inside, 120);
    EXPECT_EQ(window->toolbar().currentWidth(), 8);
}

/**
 * @brief 钉住画布滚轮调线宽只在标注编辑态生效：Esc 收工后同一视图上的滚轮不再改线宽，重开一轮恢复
 */
TEST_F(AnnotationWindowFixture, WheelWidthStopsOnceTheRoundCloses)
{
    auto window = makeWindow();
    const auto start = [&window]
    {
        window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
        QApplication::processEvents();
    };
    start();
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(window->isRoundActive());
    const auto wheel = [view]
    {
        const QPointF local{100.0, 50.0};
        QWheelEvent event{local, QPointF{view->mapToGlobal(local.toPoint())}, QPoint{}, QPoint{0, 120}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false};
        QApplication::sendEvent(view, &event);
    };

    ASSERT_EQ(window->toolbar().currentWidth(), 4);
    wheel();
    ASSERT_EQ(window->toolbar().currentWidth(), 6) << "用例前提：编辑态下滚轮没改线宽";

    pressKeyOn(*window, Qt::Key_Escape);
    ASSERT_FALSE(window->isRoundActive()) << "Esc 没收起这一轮";
    wheel();
    EXPECT_EQ(window->toolbar().currentWidth(), 6) << "编辑态结束后画布滚轮还改了线宽";

    start();
    ASSERT_TRUE(window->isRoundActive());
    wheel();
    EXPECT_EQ(window->toolbar().currentWidth(), 8) << "重开一轮后滚轮没恢复调线宽";
}

/**
 * @brief 钉住中键拖动平移：第一个移动立即生效，其后的连发按节拍只落最后一帧
 * @details 拖动时鼠标每次移动都重画整窗会卡；第一帧必须立刻跟手，同一节拍内的后续帧
 *          合成一次。中键平移只改画布偏移，窗口本身不动。
 */
TEST_F(AnnotationWindowFixture, MiddleDragPansImmediatelyAndCoalescesBurst)
{
    auto window   = makeWindow();
    auto captured = makeCanvas(QSize(200, 400));
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 400));
    QApplication::processEvents();
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    window->resize(200, 100);
    QApplication::processEvents();

    ASSERT_TRUE(drawAndSelect({20, 20}, {80, 60}).has_value()) << "用例前提没画上图形";
    ASSERT_EQ(engine().selections().size(), 1U) << "用例前提没选上：下面这条等于没测";

    const auto before      = window->geometry();
    const auto pressLocal  = QPointF{100.0, 50.0};
    const auto pressGlobal = QPointF{view->mapToGlobal(pressLocal.toPoint())};

    QMouseEvent press{QEvent::MouseButtonPress, pressLocal, pressGlobal, Qt::MiddleButton, Qt::MiddleButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    for (int step = 1; step <= 20; ++step)
    {
        const auto offset = QPointF{0.0, -5.0 * step};
        QMouseEvent move{QEvent::MouseMove,
                         pressLocal + offset,
                         pressGlobal + offset,
                         Qt::NoButton,
                         Qt::MiddleButton,
                         Qt::NoModifier};
        QApplication::sendEvent(view, &move);
        if (step == 1)
        {
            EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 5)) << "第一个移动没有立即生效";
        }
    }

    QTest::qWait(60);
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 100)) << "同一节拍内的连发没有落到最后一帧";
    EXPECT_EQ(engine().selections().size(), 1U) << "平移把选中清掉了：松手之后用户还得重新选一遍";

    QMouseEvent release{QEvent::MouseButtonRelease,
                        pressLocal + QPointF{0.0, -100.0},
                        pressGlobal + QPointF{0.0, -100.0},
                        Qt::MiddleButton,
                        Qt::NoButton,
                        Qt::NoModifier};
    QApplication::sendEvent(view, &release);

    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 100));
    EXPECT_EQ(window->geometry(), before) << "中键平移把窗口挪了";
}

/**
 * @brief 钉住空格加左拖在任何工具档都能平移画布，且不落笔
 * @details 空格是临时抓手：矩形档下按下空格再左拖仍是平移，不能画出选框，
 *          也不能落到选择档的空白拖窗分支上去移动窗口。
 */
TEST_F(AnnotationWindowFixture, SpaceDragPansInAnyTool)
{
    auto window   = makeWindow();
    auto captured = makeCanvas(QSize(200, 400));
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 400));
    QApplication::processEvents();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Rectangle).has_value());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    window->resize(200, 100);
    QApplication::processEvents();
    pressKeyOn(*window, Qt::Key_Space);

    const auto before      = window->geometry();
    const auto pressLocal  = QPointF{100.0, 50.0};
    const auto pressGlobal = QPointF{view->mapToGlobal(pressLocal.toPoint())};
    QMouseEvent press{QEvent::MouseButtonPress, pressLocal, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    for (int step = 1; step <= 3; ++step)
    {
        const auto offset = QPointF{0.0, -10.0 * step};
        QMouseEvent move{QEvent::MouseMove, pressLocal + offset, pressGlobal + offset, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &move);
    }
    QMouseEvent release{QEvent::MouseButtonRelease,
                        pressLocal + QPointF{0.0, -30.0},
                        pressGlobal + QPointF{0.0, -30.0},
                        Qt::LeftButton,
                        Qt::NoButton,
                        Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QTest::qWait(60);

    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 30)) << "空格加左拖没有平移画布";
    EXPECT_FALSE(engine().canUndo()) << "平移那一段被当成一笔图形落了地";
    EXPECT_TRUE(engine().selections().empty()) << "平移顺带选中了图形";
    EXPECT_EQ(window->geometry(), before) << "空格加左拖把窗口挪了";

    QKeyEvent spaceRelease{QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier};
    QApplication::sendEvent(window.get(), &spaceRelease);

    // 松开空格之后再左拖：回到当前工具（矩形），既不接着平移，也不挪窗口
    const auto offsetAfterPan = view->panOffsetForTesting();
    const auto geometryNow    = window->geometry();
    const auto dragLocal      = QPointF{50, 50};
    const auto dragGlobal     = QPointF{view->mapToGlobal(dragLocal.toPoint())};
    QMouseEvent pressAgain{QEvent::MouseButtonPress, dragLocal, dragGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &pressAgain);
    QMouseEvent moveAgain{QEvent::MouseMove, dragLocal + QPointF{40, 30}, dragGlobal + QPointF{40, 30}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &moveAgain);
    QMouseEvent releaseAgain{QEvent::MouseButtonRelease, dragLocal + QPointF{40, 30}, dragGlobal + QPointF{40, 30}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &releaseAgain);
    QTest::qWait(60);

    EXPECT_EQ(view->panOffsetForTesting(), offsetAfterPan) << "松开空格之后左拖还在平移";
    EXPECT_TRUE(engine().canUndo()) << "松开空格之后左拖没有画出矩形";
    EXPECT_EQ(window->geometry(), geometryNow) << "松开空格之后左拖把窗口挪了";
}

/**
 * @brief 钉住提示线只画在画布露在视口里的边上
 * @details 画布比视口长，纵向已经滚出窗口，窗口上下沿不再是画布边界：那两条不该有提示线，
 *          否则用户会把窗口边当成画布边。左右两条仍在窗口里，照画。
 */
TEST_F(AnnotationWindowFixture, FrameFollowsVisibleCanvasEdges)
{
    auto window   = makeWindow();
    auto captured = makeCanvas(QSize(200, 400));
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 400));
    QApplication::processEvents();
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    window->resize(200, 100);
    QApplication::processEvents();

    const QPointF local{100.0, 50.0};
    QWheelEvent wheel{local,
                      QPointF{view->mapToGlobal(local.toPoint())},
                      QPoint{},
                      QPoint{0, -120},
                      Qt::NoButton,
                      Qt::NoModifier,
                      Qt::NoScrollPhase,
                      false};
    QApplication::sendEvent(view, &wheel);
    ASSERT_EQ(view->panOffsetForTesting(), QPoint(0, 48));

    const auto shot = view->grab().toImage();
    EXPECT_EQ(shot.pixelColor(1, 50), GyanisScribe::Gui::kAccentColor) << "画布左边还露在窗口里，提示线该画";
    EXPECT_NE(shot.pixelColor(100, 0), GyanisScribe::Gui::kAccentColor) << "画布上边已滚到窗口外，窗口上沿不该再画提示线";
    EXPECT_NE(shot.pixelColor(100, 99), GyanisScribe::Gui::kAccentColor) << "画布下边已滚到窗口外，窗口下沿不该再画提示线";
}

/**
 * @brief 钉住行内编辑器去边框后高度仍按内容行数算，文本不被裁
 * @details 浅色与深色档给 editor 留的是 1px 透明边框占位：可见描边没了，边框仍算在盒模型里。
 *          resizeTextEditorToContent 的高度按块数乘行距，再加文档边距与 frameWidth 现算；
 *          两行与四行各核一次，期望值用编辑器自己的度量重算，不靠界面截图目测。
 *          文本没被裁的判据是视口高度装得下整份文档。
 */
TEST_F(AnnotationWindowFixture, BorderlessInlineEditorResizesToItsContent)
{
    struct StyleGuard final
    {
        QString sheet = qApp->styleSheet();
        ~StyleGuard()
        {
            qApp->setStyleSheet(sheet);
        }
    } guard;
    qApp->setStyleSheet(GyanisScribe::Gui::ThemeManager::styleSheetFor(GyanisScribe::Gui::ThemeKind::Light));

    // 画布给到 200x200：输入框高度上限取视口里的画布高，4 行内容要装得下
    engine().loadCanvas(makeCanvas(QSize{200, 200}));
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 200);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Text).has_value());
    engine().beginStroke(QPoint(20, 20));
    ASSERT_TRUE(engine().setPendingText(QStringLiteral("AB")).has_value());
    const auto placed = engine().endStroke();
    ASSERT_TRUE(placed.has_value()) << placed.error().message;
    ASSERT_TRUE(engine().select(*placed).has_value());

    const auto bounds = engine().selectionBounds();
    ASSERT_TRUE(bounds.has_value());
    const QPoint widgetCenter{bounds->center().x() + 1, bounds->center().y() + 1};
    QMouseEvent doubleClick{QEvent::MouseButtonDblClick, QPointF{widgetCenter}, QPointF{widgetCenter}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(&view, &doubleClick);

    auto *editor = view.findChild<QTextEdit *>();
    ASSERT_NE(editor, nullptr) << "双击一条文字没有打开输入框";
    editor->ensurePolished();
    // 去边框之后靠这条 1px 透明占位保住盒模型：可见边缘没有，但边框仍占一格
    const auto sheet = GyanisScribe::Gui::ThemeManager::styleSheetFor(GyanisScribe::Gui::ThemeKind::Light);
    const QRegularExpression editorRule{QStringLiteral(R"(QTextEdit#annotationTextEditor\s*\{([^}]*)\})")};
    const auto               ruleMatch = editorRule.match(sheet);
    ASSERT_TRUE(ruleMatch.hasMatch()) << "浅色样式表里没有行内编辑器的规则";
    EXPECT_NE(ruleMatch.captured(1).indexOf(QStringLiteral("border: 1px solid transparent")), -1) << "1px 透明边框占位被删掉了";
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    EXPECT_EQ(editor->font().featureValue(QFont::Tag("tnum")), 0u) << "标注正文被误加了等宽数字";
#endif

    for (const auto lineCount: {2, 4})
    {
        QString text;
        for (int line = 0; line < lineCount; ++line)
        {
            if (line > 0)
            {
                text += QLatin1Char('\n');
            }
            text += QStringLiteral("第 %1 行").arg(line + 1);
        }
        editor->setPlainText(text);
        QCoreApplication::processEvents();
        ASSERT_EQ(editor->document()->blockCount(), lineCount) << "用例造的行数没有落进文档";

        const QFontMetricsF metrics{editor->font()};
        const auto          contentHeight = static_cast<int>(std::ceil(metrics.lineSpacing() * static_cast<qreal>(lineCount)));
        const auto          expected      = std::clamp(contentHeight + static_cast<int>(2 * editor->document()->documentMargin()) + 2 * editor->frameWidth() + 6, 24, 200);
        EXPECT_EQ(editor->height(), expected) << lineCount << " 行时输入框高度与内容行数对不上";
        // 文本没被裁：视口装得下整份文档（含上下文档边距），不靠截图目测
        EXPECT_GE(editor->viewport()->height(), editor->document()->size().toSize().height()) << lineCount << " 行时文本被输入框裁掉了一截";
    }
}

/**
 * @brief 钉住贴着窗口边缘的图形手柄优先于裁剪抓点
 * @details 上边中点手柄落在画布上边八格抓点带里：按下这一点时用户要拉的是图形。
 *          先问裁剪抓点会把这一趟变成缩小画布，图形一动不动而窗口整体挪走。
 *          按下点取两者命中区的交集（手柄圆心在 y=10，窗口上边带在 y<=8），
 *          拖动方向朝窗口左上，两条路的产物一眼分得开。
 */
TEST_F(AnnotationWindowFixture, EdgeHandleBeatsWindowGrip)
{
    auto window         = makeWindow();
    auto captured       = makeCanvas(QSize(200, 100));
    captured.screenName = QStringLiteral("FakeScreen-9");
    window->startAnnotation(captured, QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), QRect(100, 100, 200, 100));
    QApplication::processEvents();

    ASSERT_TRUE(drawAndSelect({10, 10}, {190, 90}).has_value()) << "选中的矩形没画出来，后面的手柄判定没有对象";
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_EQ(view->size(), QSize(200, 100)) << "视图没铺满窗口，控件坐标与画布坐标对不上";

    const auto frameBefore  = engine().selectionFrame();
    const auto windowBefore = window->geometry();
    ASSERT_TRUE(frameBefore.has_value()) << "选中一条图形之后没有手柄框";
    ASSERT_EQ(windowBefore.size(), QSize(200, 100)) << "窗口没按开窗时的画布尺寸摆好";

    const QPoint  pressLocal{100, 8};
    const QPoint  moveLocal{80, -12};
    const QPointF pressGlobal{view->mapToGlobal(pressLocal)};
    const QPointF moveGlobal{view->mapToGlobal(moveLocal)};
    for (const auto &[type, local, global]: {std::tuple{QEvent::MouseButtonPress, pressLocal, pressGlobal}, std::tuple{QEvent::MouseMove, moveLocal, moveGlobal},
                                             std::tuple{QEvent::MouseButtonRelease, moveLocal, moveGlobal}})
    {
        QMouseEvent event{type, QPointF{local}, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &event);
    }

    const auto frameAfter = engine().selectionFrame();
    ASSERT_TRUE(frameAfter.has_value());
    // 上边手柄只动上沿：上沿往上走，下沿与左右两边留在原处
    EXPECT_LT((*frameAfter)[0].y(), (*frameBefore)[0].y() - 5.0) << "拖上边中点手柄没把上沿拉上去：这一按被当成了本地裁剪";
    EXPECT_DOUBLE_EQ((*frameAfter)[4].y(), (*frameBefore)[4].y()) << "拉上沿把下沿也带走了：拖的不是上边手柄";
    EXPECT_DOUBLE_EQ((*frameAfter)[0].x(), (*frameBefore)[0].x()) << "拉上沿改了左边：拖的不是上边手柄";
    EXPECT_EQ(window->geometry(), windowBefore) << "按下图形手柄却挪走了窗口";
}

/**
 * @brief 钉住文字输入框跟着成品字体与基线摆
 * @details 成品把 position 当首行基线画字，输入框若把基线点当左上角，
 *          提交瞬间文字会向上跳一个 ascent；输入框还必须是画笔参数拼出的那个字体。
 */
TEST_F(AnnotationWindowFixture, TextEditorUsesTheProductFontAndBaseline)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);
    ASSERT_EQ(view.size(), QSize(200, 100)) << "视图没按画布逻辑尺寸摆，按下点与基线对不上";

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Text).has_value());
    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 2, .fontSize = 20, .fillStyle = 0}).has_value());

    const QPoint pressPoint{50, 50};
    QMouseEvent  press{QEvent::MouseButtonPress, QPointF{pressPoint}, QPointF{pressPoint}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(&view, &press);

    auto *editor = view.findChild<QTextEdit *>(QStringLiteral("annotationTextEditor"));
    ASSERT_NE(editor, nullptr) << "文字工具下按下画布没有打开输入框";
    EXPECT_EQ(editor->font().pointSize(), 20) << "输入框用的不是画笔参数里的字号";

    const QFontMetricsF metrics{editor->font()};
    const auto expectedTop = pressPoint.y() - static_cast<int>(std::ceil(metrics.ascent() + editor->document()->documentMargin() + static_cast<qreal>(editor->frameWidth())));
    EXPECT_EQ(editor->geometry().top(), expectedTop) << "输入框上沿还停在基线上，没有退一个 ascent 与文档边距";
    EXPECT_EQ(editor->geometry().left(), pressPoint.x()) << "输入框左沿不该跟着基线调整一起挪";
}

/**
 * @brief 钉住提交前后首行字形顶不跳
 * @details 输入框与成品走两条渲染路：判据取两边各自首行第一个墨点的行号。
 *          输入框把基线当左上角时，提交后成品字会整体上移一个 ascent，两边的墨点顶差出一行多。
 *          输入框与画布同为 200×100，控件坐标与画布逻辑坐标一一对应，导出图按倍比 2 折算物理行号。
 */
TEST_F(AnnotationWindowFixture, TextEditorCommitKeepsItsTopEdge)
{
    GyanisScribe::Gui::AnnotationView view{engine()};
    view.resize(200, 100);
    ASSERT_EQ(view.size(), QSize(200, 100)) << "视图没按画布逻辑尺寸摆，两边的行号不能直接比";

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Text).has_value());
    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 2, .fontSize = 20, .fillStyle = 0}).has_value());

    const QPoint pressPoint{50, 50};
    QMouseEvent  press{QEvent::MouseButtonPress, QPointF{pressPoint}, QPointF{pressPoint}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(&view, &press);

    auto *editor = view.findChild<QTextEdit *>(QStringLiteral("annotationTextEditor"));
    ASSERT_NE(editor, nullptr) << "文字工具下按下画布没有打开输入框";
    editor->setPlainText(QStringLiteral("H"));
    editor->selectAll();
    editor->setTextColor(QColor(255, 0, 0));
    editor->moveCursor(QTextCursor::End);

    const auto firstInkRow = [](const QImage &image)
    {
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                const QColor pixel = image.pixelColor(x, y);
                if (pixel.red() > 180 && pixel.green() < 100 && pixel.blue() < 100)
                {
                    return y;
                }
            }
        }
        return -1;
    };

    QImage editorShot{editor->size(), QImage::Format_ARGB32};
    editorShot.fill(Qt::white);
    {
        QPainter painter{&editorShot};
        editor->render(&painter);
    }
    const int editorInkTop = firstInkRow(editorShot);
    ASSERT_GE(editorInkTop, 0) << "输入框里找不到红字，后面的对照没有基准";
    const int editorInkTopInView = editor->geometry().top() + editorInkTop;

    pressKeyOn(*editor, Qt::Key_Return, Qt::ControlModifier);
    const int exportedInkTop = firstInkRow(engine().exportImage());
    ASSERT_GE(exportedInkTop, 0) << "导出图里找不到红字，提交没落到画布上";
    EXPECT_LE(std::abs(exportedInkTop - editorInkTopInView * 2), 1)
            << "提交后首行字形顶跳了：输入框在视图第 " << editorInkTopInView << " 行，成品在第 " << exportedInkTop << " 行（物理）";
}

/**
 * @brief 钉住信息面板：开关开着且来源齐备时，四行文本逐项写明应用、窗口、屏幕与时刻
 * @details 面板是独立顶层窗，用例经只读接缝取它；应用名要去掉 .exe，时间按同一份格式核对。
 *          顺带钉住两件事：面板不跑出本轮屏幕可用区，且「未知」那一档不冒充任何字段。
 */
TEST_F(AnnotationWindowFixture, InfoPanelShowsTheSourceFieldsWhenEnabled)
{
    ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kCaptureShowInfoPanel, true).has_value()) << "写入信息面板开关失败";
    auto window = makeWindow();

    CaptureSourceInfo source;
    source.processName = QStringLiteral("notepad.exe");
    source.windowTitle = QStringLiteral("无标题 - 记事本");
    source.screenName  = QStringLiteral("TestScreen");
    source.capturedAt  = QDateTime{QDate{2026, 11, 9}, QTime{13, 14, 15}};
    const QRect available{0, 0, 1920, 1080};

    window->startAnnotation(makeCanvas({200, 100}), available, available, QRect{800, 400, 200, 100}, source);

    ASSERT_TRUE(window->isInfoPanelVisible()) << "开关开着、来源齐备，信息面板却没露出来";
    const QWidget *panel = window->infoPanelForTesting();
    ASSERT_NE(panel, nullptr) << "面板可见却取不到它";
    EXPECT_EQ(panel->objectName(), QStringLiteral("captureInfoPanel"));
    EXPECT_TRUE(panel->isWindow()) << "面板得是顶层窗：当子控件会被窗口裁切，也说不清有没有被导出";
    EXPECT_TRUE(panel->windowFlags().testFlag(Qt::Tool)) << "面板该是工具窗：不进任务栏、不抢焦点";

    EXPECT_EQ(panelLabelText(*panel, "captureInfoApp"), QStringLiteral("notepad")) << "应用名要去掉 .exe";
    EXPECT_EQ(panelLabelText(*panel, "captureInfoTitle"), source.windowTitle);
    EXPECT_EQ(panelLabelText(*panel, "captureInfoMonitor"), source.screenName);
    EXPECT_EQ(panelLabelText(*panel, "captureInfoTime"), QStringLiteral("2026-11-09 13:14:15"));

    const auto summary = window->infoPanelText();
    EXPECT_TRUE(summary.contains(QStringLiteral("notepad")));
    EXPECT_TRUE(summary.contains(source.windowTitle));
    EXPECT_TRUE(summary.contains(source.screenName));
    EXPECT_TRUE(summary.contains(QStringLiteral("2026-11-09 13:14:15")));

    EXPECT_TRUE(available.contains(panel->geometry())) << "面板摆到了屏幕可用区外面：" << panel->geometry().x() << "," << panel->geometry().y();
    EXPECT_FALSE(panel->geometry().intersects(QRect{800, 400, 200, 100})) << "有地方摆时面板不该压住截下来的选区：" << panel->geometry().x() << "," << panel->geometry().y();
}

/**
 * @brief 钉住面板的三个不露面条件：开关默认关、开关关、来源全空
 * @details 空白画布与回溯换帧的轮次传的是空来源，拿未知四项凑一块面板只是噪声；
 *          开关关掉之后再开一轮，上一轮的面板也不能留在桌面上。
 */
TEST_F(AnnotationWindowFixture, InfoPanelStaysHiddenWhenDisabledOrSourceEmpty)
{
    auto              window = makeWindow();
    const QRect       available{0, 0, 1920, 1080};
    const QRect       selection{800, 400, 200, 100};
    CaptureSourceInfo source;
    source.processName = QStringLiteral("notepad.exe");
    source.windowTitle = QStringLiteral("无标题 - 记事本");
    source.screenName  = QStringLiteral("TestScreen");
    source.capturedAt  = QDateTime{QDate{2026, 11, 9}, QTime{13, 14, 15}};

    window->startAnnotation(makeCanvas({200, 100}), available, available, selection, source);
    EXPECT_FALSE(window->isInfoPanelVisible()) << "开关默认关着，面板不该自己跑出来";

    ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kCaptureShowInfoPanel, true).has_value()) << "写入信息面板开关失败";
    window->startAnnotation(makeCanvas({200, 100}), available, available, selection, {});
    EXPECT_FALSE(window->isInfoPanelVisible()) << "来源全空的轮次不该显示信息面板";

    window->startAnnotation(makeCanvas({200, 100}), available, available, selection, source);
    ASSERT_TRUE(window->isInfoPanelVisible()) << "开关开着、来源齐备时面板没出来，后面的收起判据没有基准";

    ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kCaptureShowInfoPanel, false).has_value()) << "写入信息面板开关失败";
    window->startAnnotation(makeCanvas({200, 100}), available, available, selection, source);
    EXPECT_FALSE(window->isInfoPanelVisible()) << "开关关掉后新一轮还留着面板";
}

/**
 * @brief 钉住面板右上角那枚关闭：只收这一轮的面板，标注窗不动；下一轮开窗再摆出来
 * @details 面板是可选的信息层，关掉它不该等于结束标注；开关还开着时，下一轮必须重新显示，
 *          否则用户会以为这一格开关只管第一次。
 */
TEST_F(AnnotationWindowFixture, InfoPanelCloseButtonHidesOnlyThisRound)
{
    ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kCaptureShowInfoPanel, true).has_value()) << "写入信息面板开关失败";
    auto window = makeWindow();

    CaptureSourceInfo source;
    source.processName = QStringLiteral("notepad.exe");
    source.windowTitle = QStringLiteral("无标题 - 记事本");
    source.screenName  = QStringLiteral("TestScreen");
    source.capturedAt  = QDateTime{QDate{2026, 11, 9}, QTime{13, 14, 15}};
    const QRect available{0, 0, 1920, 1080};
    const QRect selection{800, 400, 200, 100};

    window->startAnnotation(makeCanvas({200, 100}), available, available, selection, source);
    ASSERT_TRUE(window->isInfoPanelVisible());

    const QWidget *panel = window->infoPanelForTesting();
    ASSERT_NE(panel, nullptr);
    auto *closeButton = panel->findChild<QAbstractButton *>(QStringLiteral("captureInfoClose"));
    ASSERT_NE(closeButton, nullptr) << "信息面板上找不到关闭按钮";
    closeButton->click();

    EXPECT_FALSE(window->isInfoPanelVisible()) << "点了关闭按钮面板还浮在桌面上";
    EXPECT_TRUE(window->isVisible()) << "关信息面板把整轮标注一起收了";

    window->startAnnotation(makeCanvas({200, 100}), available, available, selection, source);
    EXPECT_TRUE(window->isInfoPanelVisible()) << "下一轮开窗没有把面板重新摆出来";
}

/**
 * @brief 钉住抓屏前的浮层收起：面板随窗口与工具栏一起消失，抓完只按本轮策略恢复
 * @details F5 与拖边框重抓都走这条路。面板是独立顶层窗，只藏窗口与工具栏会把它留在抓帧里；
 *          用户在这一轮亲手收起过面板时，恢复不许替用户打开，下一轮开窗仍按开关与来源重新判定。
 */
TEST_F(AnnotationWindowFixture, CaptureHidingTakesTheInfoPanelAndRestoresOnlyAllowedOnes)
{
    ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kCaptureShowInfoPanel, true).has_value()) << "写入信息面板开关失败";
    auto window = makeWindow();

    CaptureSourceInfo source;
    source.processName = QStringLiteral("notepad.exe");
    source.windowTitle = QStringLiteral("无标题 - 记事本");
    source.screenName  = QStringLiteral("TestScreen");
    source.capturedAt  = QDateTime{QDate{2026, 11, 9}, QTime{13, 14, 15}};
    const QRect available{0, 0, 1920, 1080};
    const QRect selection{800, 400, 200, 100};

    window->startAnnotation(makeCanvas({200, 100}), available, available, selection, source);
    ASSERT_TRUE(window->isInfoPanelVisible());
    const QWidget *panel = window->infoPanelForTesting();
    ASSERT_NE(panel, nullptr);

    window->hideOverlaysForCapture();
    EXPECT_FALSE(window->isVisible()) << "抓屏前标注窗还露着，会把自己拍进底图";
    EXPECT_FALSE(window->toolbar().isVisible()) << "抓屏前工具栏还露着，会把自己拍进底图";
    EXPECT_FALSE(window->isInfoPanelVisible()) << "抓屏前信息面板还露着，会把自己拍进底图";

    window->restoreOverlaysAfterCapture();
    EXPECT_TRUE(window->isVisible()) << "抓完没把标注窗放回来";
    EXPECT_TRUE(window->toolbar().isVisible()) << "抓完没把工具栏放回来";
    EXPECT_TRUE(window->isInfoPanelVisible()) << "抓完没把本轮该露的信息面板放回来";

    // 用户点了面板右上角的关闭，再走一轮抓屏：恢复只还窗口与工具栏，面板不复活
    auto *closeButton = panel->findChild<QAbstractButton *>(QStringLiteral("captureInfoClose"));
    ASSERT_NE(closeButton, nullptr);
    closeButton->click();
    ASSERT_FALSE(window->isInfoPanelVisible());

    window->hideOverlaysForCapture();
    window->restoreOverlaysAfterCapture();
    EXPECT_TRUE(window->isVisible());
    EXPECT_TRUE(window->toolbar().isVisible());
    EXPECT_FALSE(window->isInfoPanelVisible()) << "用户亲手收起的面板被抓屏恢复重新打开了";

    // 新一轮开窗重置「本轮收起」：开关与来源仍成立时面板要重新露出来
    window->startAnnotation(makeCanvas({200, 100}), available, available, selection, source);
    EXPECT_TRUE(window->isInfoPanelVisible()) << "新一轮没有按开关与来源重新评估面板";
}

/**
 * @brief 钉住窄屏兜底：工具栏两侧都放不下时面板落到可用区左上角内缩一格
 * @details 摆放下限是「不出屏」：兜底位仍要整块落在可用区内，也不压住截下来的选区；
 *          位置钉死是为了让后续改摆放顺序时，这一档不会悄悄漂走。
 */
TEST_F(AnnotationWindowFixture, InfoPanelFallsBackToTheAvailableCornerOnANarrowScreen)
{
    ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kCaptureShowInfoPanel, true).has_value()) << "写入信息面板开关失败";
    auto window = makeWindow();

    CaptureSourceInfo source;
    source.processName = QStringLiteral("notepad.exe");
    source.windowTitle = QStringLiteral("无标题 - 记事本");
    source.screenName  = QStringLiteral("TestScreen");
    source.capturedAt  = QDateTime{QDate{2026, 11, 9}, QTime{13, 14, 15}};
    const QRect available{0, 0, 360, 720};
    const QRect selection{80, 300, 200, 100};

    window->startAnnotation(makeCanvas({200, 100}), available, available, selection, source);

    ASSERT_TRUE(window->isInfoPanelVisible());
    const QWidget *panel = window->infoPanelForTesting();
    ASSERT_NE(panel, nullptr);
    const QPoint expectedFallback = available.topLeft() + QPoint(12, 12);
    EXPECT_EQ(panel->geometry().topLeft(), expectedFallback) << "窄屏兜底位不是可用区左上角内缩 12px";
    EXPECT_TRUE(available.contains(panel->geometry())) << "兜底位把面板摆出了屏幕可用区";
    EXPECT_FALSE(panel->geometry().intersects(selection)) << "兜底位压住了截下来的选区";
}

/**
 * @brief 钉住收场各出口都收面板：Esc 与交付（回车复制）都不许把面板留在桌面上
 * @details 面板是独立顶层窗，只藏标注窗会把它留在原地；每档各开一轮新窗口分别核对。
 */
TEST_F(AnnotationWindowFixture, InfoPanelHidesWhenTheRoundEnds)
{
    ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kCaptureShowInfoPanel, true).has_value()) << "写入信息面板开关失败";

    CaptureSourceInfo source;
    source.processName = QStringLiteral("notepad.exe");
    source.windowTitle = QStringLiteral("无标题 - 记事本");
    source.screenName  = QStringLiteral("TestScreen");
    source.capturedAt  = QDateTime{QDate{2026, 11, 9}, QTime{13, 14, 15}};
    const QRect available{0, 0, 1920, 1080};
    const QRect selection{800, 400, 200, 100};

    const std::vector<std::pair<Qt::Key, Qt::KeyboardModifiers>> endings{
            {Qt::Key_Escape, Qt::NoModifier},
            {Qt::Key_Return, Qt::NoModifier},
    };
    for (const auto &[key, modifiers]: endings)
    {
        auto window = makeWindow();
        window->startAnnotation(makeCanvas({200, 100}), available, available, selection, source);
        ASSERT_TRUE(window->isInfoPanelVisible()) << "按键 " << static_cast<int>(key) << " 那一轮的开始面板没出来";

        pressKeyOn(*window, key, modifiers);

        EXPECT_FALSE(window->isVisible()) << "按键 " << static_cast<int>(key) << " 没收起标注窗";
        EXPECT_FALSE(window->isInfoPanelVisible()) << "按键 " << static_cast<int>(key) << " 收场后信息面板还留在桌面上";
    }

    // 系统关窗与工具栏最右那枚 X 也汇到同一条收场路：面板不许留在桌面上
    auto closedBySystem = makeWindow();
    closedBySystem->startAnnotation(makeCanvas({200, 100}), available, available, selection, source);
    ASSERT_TRUE(closedBySystem->isInfoPanelVisible());
    closedBySystem->close();
    EXPECT_FALSE(closedBySystem->isInfoPanelVisible()) << "系统关窗之后信息面板还留在桌面上";

    auto closedByToolbar = makeWindow();
    closedByToolbar->startAnnotation(makeCanvas({200, 100}), available, available, selection, source);
    ASSERT_TRUE(closedByToolbar->isInfoPanelVisible());
    QToolButton *toolbarClose = nullptr;
    for (auto *candidate: closedByToolbar->toolbar().findChildren<QToolButton *>())
    {
        if (candidate->accessibleName() == GyanisScribe::Base::uiText("关闭标注"))
        {
            toolbarClose = candidate;
        }
    }
    ASSERT_NE(toolbarClose, nullptr) << "工具栏上找不到关闭按钮";
    toolbarClose->click();
    EXPECT_FALSE(closedByToolbar->isInfoPanelVisible()) << "点了工具栏的 X 之后信息面板还留在桌面上";
}

/**
 * @brief 钉住面板不改画布与选中：底图、逻辑尺寸与选中包围盒都与没有面板时同解
 * @details 面板是盖在屏幕上的另一扇窗，不该进引擎：底图不变、选中还在原处，
 *          导出走的仍是画布那一份（400×200 物理像素，不会把面板烘进去）。
 */
TEST_F(AnnotationWindowFixture, InfoPanelLeavesTheCanvasAndSelectionAlone)
{
    ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kCaptureShowInfoPanel, true).has_value()) << "写入信息面板开关失败";
    auto window = makeWindow();

    CaptureSourceInfo source;
    source.processName = QStringLiteral("notepad.exe");
    source.windowTitle = QStringLiteral("无标题 - 记事本");
    source.screenName  = QStringLiteral("TestScreen");
    source.capturedAt  = QDateTime{QDate{2026, 11, 9}, QTime{13, 14, 15}};
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{800, 400, 200, 100}, source);
    ASSERT_TRUE(window->isInfoPanelVisible());

    const auto canvasKey = window->canvas().image.cacheKey();
    const auto selected  = drawAndSelect({10, 10}, {60, 40});
    ASSERT_TRUE(selected.has_value());

    EXPECT_EQ(window->canvas().image.cacheKey(), canvasKey) << "面板露出来时底图被换了";
    EXPECT_EQ(window->canvas().logicalSize, QSize(200, 100)) << "面板改了画布逻辑尺寸";
    EXPECT_EQ(engine().selections().size(), 1U) << "面板把选中集改了";
    EXPECT_EQ(engine().selectionBounds(), selected) << "面板挪动了选中项";
    EXPECT_EQ(window->canvas().image.size(), QSize(400, 200)) << "导出用的画布被面板改了尺寸";
}

/**
 * @brief 钉住部分来源照样显示：应用与标题空着时给「未知」两档，屏幕与时刻照实写
 * @details 回溯换帧那类来源只报屏幕与时刻；控制器要的是把拿到的那几项摆出来，
 *          不是整块面板一起藏掉。
 */
TEST_F(AnnotationWindowFixture, InfoPanelKeepsPartialSourceWithUnknownFields)
{
    ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kCaptureShowInfoPanel, true).has_value()) << "写入信息面板开关失败";
    auto window = makeWindow();

    CaptureSourceInfo source;
    source.screenName = QStringLiteral("TestScreen");
    source.capturedAt = QDateTime{QDate{2026, 11, 9}, QTime{8, 9, 10}};

    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{800, 400, 200, 100}, source);

    ASSERT_TRUE(window->isInfoPanelVisible()) << "只有屏幕与时刻也算有来源，面板该露出来";
    const QWidget *panel = window->infoPanelForTesting();
    ASSERT_NE(panel, nullptr);
    EXPECT_EQ(panelLabelText(*panel, "captureInfoApp"), GyanisScribe::Base::uiText("未知应用"));
    EXPECT_EQ(panelLabelText(*panel, "captureInfoTitle"), GyanisScribe::Base::uiText("未知窗口"));
    EXPECT_EQ(panelLabelText(*panel, "captureInfoMonitor"), source.screenName);
    EXPECT_EQ(panelLabelText(*panel, "captureInfoTime"), QStringLiteral("2026-11-09 08:09:10"));

    // 只剩应用名时另外三项都写「未知」：进程名带路径也按主名显示，时刻无效不猜一个现在
    CaptureSourceInfo appOnly;
    appOnly.processName = QStringLiteral("C:/Tools/notepad.exe");
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{800, 400, 200, 100}, appOnly);

    ASSERT_TRUE(window->isInfoPanelVisible()) << "只有应用名也算有来源，面板该露出来";
    EXPECT_EQ(panelLabelText(*panel, "captureInfoApp"), QStringLiteral("notepad")) << "带路径的进程名也要只留主名";
    EXPECT_EQ(panelLabelText(*panel, "captureInfoTitle"), GyanisScribe::Base::uiText("未知窗口"));
    EXPECT_EQ(panelLabelText(*panel, "captureInfoMonitor"), GyanisScribe::Base::uiText("未知屏幕"));
    EXPECT_EQ(panelLabelText(*panel, "captureInfoTime"), GyanisScribe::Base::uiText("未知时间"));
}

/**
 * @brief 钉住「美化分享」入口：发出成品、标注窗不收场
 * @details 美化是继续编辑之前的出口，不是交付终点；与复制/保存不同，
 *          点完按钮窗还开着、轮次还活着，也不能发 closed。
 *          成品与画布原图同为 400x200，靠倍比与笔迹像素区分，判的就是「烘过没有」。
 */
TEST_F(AnnotationWindowFixture, ShareButtonEmitsTheBakedImageAndKeepsTheRoundOpen)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    ASSERT_TRUE(window->isVisible());

    // 画一条：交出去的若是画布原图，成品上就找不到这条笔迹
    ASSERT_TRUE(drawAndSelect({10, 10}, {60, 40}).has_value());

    QToolButton *share = nullptr;
    for (auto *candidate: window->toolbar().findChildren<QToolButton *>())
    {
        if (candidate->objectName() == QStringLiteral("shareButton"))
        {
            share = candidate;
            break;
        }
    }
    ASSERT_NE(share, nullptr) << "工具栏上找不到美化分享按钮";
    EXPECT_TRUE(share->toolTip().contains(QStringLiteral("美化分享")));

    QSignalSpy shared{window.get(), &AnnotationWindow::shareRequested};
    QSignalSpy closed{window.get(), &AnnotationWindow::closed};
    share->click();

    ASSERT_EQ(shared.count(), 1) << "按钮点了没把成品发出来";
    const auto image = shared.at(0).at(0).value<QImage>();
    EXPECT_FALSE(image.isNull());
    EXPECT_EQ(image.size(), QSize(400, 200)) << "交出去的不是画布的物理尺寸";
    // 画布原图的倍比是 1、导出图按物理/逻辑算成 2：只比尺寸时两者都是 400x200，判不出烘没烘
    EXPECT_DOUBLE_EQ(image.devicePixelRatio(), 2.0) << "交出去的是画布原图，不是标回倍比的成品";
    // 矩形上边框那一段在物理图上不会是底色的灰（逻辑坐标乘 2）
    EXPECT_NE(image.pixelColor(60, 20), QColor(180, 180, 180)) << "交出去的是底图，不是画上图形的成品";
    EXPECT_TRUE(window->isVisible()) << "美化分享把标注窗关了";
    EXPECT_TRUE(window->isRoundActive()) << "美化分享把这一轮画上了句号";
    EXPECT_EQ(closed.count(), 0) << "美化分享不该发 closed";
}

/**
 * @brief 钉住「Bug 报告」入口：交出去的是成品，窗口不收场
 * @details 与美化分享同口径：报告里要的是用户看到的成品，宿主拿着它去拼报告；
 *          报告对话框由宿主接手，标注窗留着，这一轮也不算收场。
 */
TEST_F(AnnotationWindowFixture, BugReportButtonEmitsTheRenderedImageAndKeepsTheWindow)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    ASSERT_TRUE(window->isVisible());
    ASSERT_TRUE(drawAndSelect({10, 10}, {60, 40}).has_value());

    auto *button = window->toolbar().findChild<QToolButton *>(QStringLiteral("bugReportButton"));
    ASSERT_NE(button, nullptr) << "工具栏上找不到 Bug 报告按钮";
    EXPECT_TRUE(button->toolTip().contains(QStringLiteral("Bug 报告")));

    QSignalSpy requested{window.get(), &AnnotationWindow::bugReportRequested};
    QSignalSpy closed{window.get(), &AnnotationWindow::closed};
    button->click();

    ASSERT_EQ(requested.count(), 1) << "按钮点了没发 bugReportRequested";
    const auto image = requested.at(0).at(0).value<QImage>();
    ASSERT_FALSE(image.isNull());
    EXPECT_EQ(image.size(), QSize(400, 200));
    EXPECT_DOUBLE_EQ(image.devicePixelRatio(), 2.0) << "交出去的是画布原图，不是标回倍比的成品";
    EXPECT_NE(image.pixelColor(60, 20), QColor(180, 180, 180)) << "交出去的是底图，不是画上图形的成品";
    EXPECT_TRUE(window->isVisible()) << "Bug 报告把标注窗收了";
    EXPECT_TRUE(window->isRoundActive());
    EXPECT_EQ(closed.count(), 0);
}

/**
 * @brief 钉住长截图的自动发起：置了标记时载入底图后自己发一次，且只发一次
 * @details 标记是一次性的：下一次普通载入不该再触发，否则每张截图都会弹一遍审核。
 */
TEST_F(AnnotationWindowFixture, AutoPrivacyOnLoadFiresOnceAndOnlyOnce)
{
    auto window       = makeWindow();
    auto privacyCalls = 0;
    QObject::connect(window.get(), &AnnotationWindow::privacyRequested, [&](const QImage &, quint64) { ++privacyCalls; });

    window->setAutoPrivacyOnLoad(true);
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    QElapsedTimer watch;
    watch.start();
    while (privacyCalls == 0 && watch.elapsed() < 3'000)
    {
        QApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    ASSERT_EQ(privacyCalls, 1) << "长截图落地后没有自动发起隐私打码";

    // 第二次普通载入：标记已清，不该再发
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    for (int round = 0; round < 5; ++round)
    {
        QApplication::processEvents();
    }
    EXPECT_EQ(privacyCalls, 1) << "一次性标记没有清掉，第二张也被扫了";
}

/**
 * @brief 钉住带冻屏的截图进入全屏静止选框层
 * @details Snipaste 的框选层是整屏不动的：窗口铺满捕获屏，选框只是屏上的一块区域；
 *          工具栏也跟着进窗口，不能再是浮在桌面上的独立顶层窗。
 */
TEST_F(AnnotationWindowFixture, FrozenCaptureOpensAFullScreenStationaryStage)
{
    auto window = makeFrozenWindow();
    ASSERT_TRUE(window->isVisible());

    EXPECT_EQ(window->geometry(), QRect(0, 0, 1920, 1080)) << "标注窗没有铺满捕获屏";
    EXPECT_TRUE(window->fullScreenStageForTesting());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    EXPECT_TRUE(view->frozenStageActiveForTesting());
    EXPECT_EQ(view->stageSelectionForTesting(), QRect(100, 100, 200, 100));
    EXPECT_EQ(window->toolbar().parentWidget(), window.get()) << "工具栏还是独立顶层窗";
    EXPECT_FALSE(window->toolbar().isWindow());
}

/**
 * @brief 钉住全屏层的画面：选框内是冻屏原图，选框外压暗
 */
TEST_F(AnnotationWindowFixture, FrozenStagePaintsTheWholeDesktopAndDimsOutsideTheSelection)
{
    const QColor frozenColor{10, 200, 30};
    auto         window = makeFrozenWindowWithColor(frozenColor);
    const QImage image  = window->grab().toImage();

    EXPECT_EQ(image.pixelColor(150, 150), frozenColor) << "选框内不是冻屏原图";
    EXPECT_NE(image.pixelColor(900, 700), frozenColor) << "选框外没有压暗";
}

/**
 * @brief 钉住没有冻屏的轮次仍走原来的小窗：长图、空白画布与窗口截图不铺整屏
 */
TEST_F(AnnotationWindowFixture, NonFrozenCaptureKeepsTheExistingWindowModel)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{800, 400, 200, 100});
    QApplication::processEvents();

    EXPECT_FALSE(window->fullScreenStageForTesting());
    EXPECT_EQ(window->geometry(), QRect(800, 400, 200, 100));
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    EXPECT_FALSE(view->frozenStageActiveForTesting());
    EXPECT_TRUE(window->toolbar().isWindow()) << "小窗模式的工具栏又降成子控件了";
}

/**
 * @brief 钉住全屏层里拖工具栏空白不搬窗：画面与选框都不许动
 */
TEST_F(AnnotationWindowFixture, FullScreenStageToolbarBlankDoesNotMoveAnything)
{
    auto window = makeFrozenWindow();
    auto &toolbar = window->toolbar();
    ASSERT_TRUE(toolbar.isVisible());

    QPoint blank{-1, -1};
    for (int y = 0; y < toolbar.height() && blank.x() < 0; ++y)
    {
        for (int x = 0; x < toolbar.width(); ++x)
        {
            if (toolbar.childAt(QPoint{x, y}) == nullptr)
            {
                blank = QPoint{x, y};
                break;
            }
        }
    }
    ASSERT_GE(blank.x(), 0) << "工具栏上找不到不属于任何子控件的空白点";

    const QRect beforeGeometry = window->geometry();
    const QRect beforeSelection = window->findChild<GyanisScribe::Gui::AnnotationView *>()->stageSelectionForTesting();
    const QPointF pressGlobal = toolbar.mapToGlobal(blank);
    QMouseEvent press{QEvent::MouseButtonPress, QPointF{blank}, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(&toolbar, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{blank} + QPointF{30, 20}, pressGlobal + QPointF{30, 20}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(&toolbar, &move);
    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{blank} + QPointF{30, 20}, pressGlobal + QPointF{30, 20}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(&toolbar, &release);

    EXPECT_EQ(window->geometry(), beforeGeometry) << "全屏层的窗口被拖走了";
    EXPECT_EQ(window->findChild<GyanisScribe::Gui::AnnotationView *>()->stageSelectionForTesting(), beforeSelection) << "拖工具栏空白改动了选框";
}

/**
 * @brief 钉住全屏层里的信息面板也是窗口的子控件：跟着窗口一起进出，不单独浮在桌面上
 */
TEST_F(AnnotationWindowFixture, InfoPanelIsChildInFullScreenStage)
{
    ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kCaptureShowInfoPanel, true).has_value()) << "写入信息面板开关失败";
    auto window = makeWindow();

    CaptureSourceInfo source;
    source.processName = QStringLiteral("notepad.exe");
    source.windowTitle = QStringLiteral("无标题 - 记事本");
    source.screenName  = QStringLiteral("TestScreen");
    source.capturedAt  = QDateTime{QDate{2026, 11, 16}, QTime{9, 30, 0}};
    useQtStageOnly(*window);
    window->startAnnotation(makeFrozenCanvas(QSize{1920, 1080}, QRect{100, 100, 200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1080},
                            QRect{100, 100, 200, 100}, source);
    QApplication::processEvents();

    ASSERT_TRUE(window->isInfoPanelVisible());
    const QWidget *panel = window->infoPanelForTesting();
    ASSERT_NE(panel, nullptr);
    EXPECT_EQ(panel->parentWidget(), window.get()) << "全屏层的信息面板还是独立顶层窗";
    EXPECT_FALSE(panel->isWindow());
}

/**
 * @brief 钉住全屏层开窗只整屏画一次：首帧之后不再逐帧重绘整屏
 */
TEST_F(AnnotationWindowFixture, RootStagePaintsOnlyOnceOnOpen)
{
    auto window = makeFrozenWindow();
    auto *view   = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    QElapsedTimer watch;
    watch.start();
    while (view->lastPaintRegionForTesting().isEmpty() && watch.elapsed() < 3'000)
    {
        QApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    ASSERT_FALSE(view->lastPaintRegionForTesting().isEmpty()) << "全屏层开窗后一帧都没画";
    const QRect expectedRegion{QPoint{0, 0}, view->size()};
    EXPECT_EQ(view->lastPaintRegionForTesting().boundingRect(), expectedRegion) << "首帧没有覆盖整块屏";

    PaintWatcher watcher{view};
    // 开窗时可能还有一拍收尾绘制（子控件上屏带出的暴露），先让它落定
    for (int round = 0; round < 10; ++round)
    {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    const int settledPaints = watcher.count;
    for (int round = 0; round < 10; ++round)
    {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    EXPECT_EQ(watcher.count, settledPaints) << "首帧之后静止层还在持续重绘";
}

/**
 * @brief 钉住选框拖动：画面在屏上不动，只有选框在冻屏上滑，顶层窗口一步都不挪
 */
TEST_F(AnnotationWindowFixture, MovingTheSelectionIsScreenAnchoredAndNeverMovesTheWindow)
{
    const QColor frozenColor{220, 30, 30};
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    auto         window = makeFrozenWindowWithColor(frozenColor);
    const QRect  screen = window->geometry();
    auto        *view   = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    WindowMoveWatcher watcher{window.get()};
    dragOnView(*view, QPoint{150, 150}, QPoint{200, 150});
    QApplication::processEvents();

    EXPECT_EQ(window->geometry(), screen) << "移动选框时顶层窗口动了";
    EXPECT_EQ(watcher.count(), 0) << "移动选框时出现了顶层 Move/Resize";
    EXPECT_EQ(view->stageSelectionForTesting(), QRect(150, 100, 200, 100));
    QTest::qWait(20);
    const QPoint viewOrigin = view->mapToGlobal(QPoint{0, 0});
    const QImage shot = view->screen()
                                ->grabWindow(0, viewOrigin.x(), viewOrigin.y(), view->width(), view->height())
                                .toImage();
    if (shot.isNull())
    {
        QSKIP("屏幕抓图不可用");
    }
    ASSERT_EQ(shot.size(), view->size());
    EXPECT_EQ(shot.pixelColor(300, 150), frozenColor) << "选框里不是冻屏新位置的像素";
}

/**
 * @brief 钉住全屏层的边框覆盖层：一拍之内连续移动，边框立即跟到最后一点
 * @details 视图的压暗与图形仍按 16ms 落帧；覆盖层不排队，否则快速移动时旧边框会多留一帧。
 */
TEST_F(AnnotationWindowFixture, StageBorderFollowsThePointerWithinOneDragTick)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    ASSERT_TRUE(view->stageBorderOverlayVisibleForTesting()) << "全屏层没有显示边框覆盖层";

    const QPointF pressGlobal = view->mapToGlobal(QPoint{150, 150});
    QMouseEvent   press{QEvent::MouseButtonPress, QPointF{150, 150}, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);

    QMouseEvent firstMove{QEvent::MouseMove, QPointF{156, 150}, pressGlobal + QPointF{6, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &firstMove);
    EXPECT_EQ(view->stageSelectionForTesting(), QRect(106, 100, 200, 100)) << "第一次移动没有立即落帧";

    QMouseEvent secondMove{QEvent::MouseMove, QPointF{250, 150}, pressGlobal + QPointF{100, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &secondMove);
    EXPECT_EQ(view->stageBorderSelectionForTesting(), QRect(200, 100, 200, 100)) << "覆盖层没有即时跟手";
    EXPECT_EQ(view->stageDimSelectionForTesting(), QRect(200, 100, 200, 100)) << "压暗边没有即时跟手";
    EXPECT_EQ(view->stageSelectionForTesting(), QRect(106, 100, 200, 100)) << "视图选框抢在节拍前落帧";

    QTest::qWait(30);
    EXPECT_EQ(view->stageSelectionForTesting(), QRect(200, 100, 200, 100)) << "节拍没有落下最后一帧";
    EXPECT_EQ(view->stageDimSelectionForTesting(), view->stageSelectionForTesting()) << "压暗边与视图选框不一致";
    EXPECT_EQ(view->stageBorderSelectionForTesting(), view->stageSelectionForTesting()) << "覆盖层与视图选框不一致";

    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{250, 150}, pressGlobal + QPointF{100, 0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QApplication::processEvents();
}

/// @brief 平移尚未落帧时，抓点消失不能把边框退回已落帧的旧位置。
TEST_F(AnnotationWindowFixture, GripHideKeepsTheLatestMovingStageBorderBetweenTicks)
{
    auto  window = makeFrozenWindow();
    auto *view   = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    const QPoint pressPoint{280, 150};
    QMouseEvent  press{QEvent::MouseButtonPress, QPointF{pressPoint}, view->mapToGlobal(pressPoint), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    for (const QPoint point: {QPoint{288, 150}, QPoint{300, 150}})
    {
        QMouseEvent move{QEvent::MouseMove, QPointF{point}, view->mapToGlobal(point), Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &move);
    }
    ASSERT_TRUE(view->canvasGripsVisibleForTesting());
    ASSERT_EQ(view->stageSelectionForTesting(), QRect(108, 100, 200, 100));
    ASSERT_EQ(view->stageBorderSelectionForTesting(), QRect(120, 100, 200, 100));
    ASSERT_EQ(view->stageDimSelectionForTesting(), QRect(120, 100, 200, 100));

    QEvent leave{QEvent::Leave};
    QApplication::sendEvent(view, &leave);
    EXPECT_FALSE(view->canvasGripsVisibleForTesting());
    EXPECT_EQ(view->stageBorderSelectionForTesting(), QRect(120, 100, 200, 100));
    EXPECT_EQ(view->stageSelectionForTesting(), QRect(108, 100, 200, 100));

    const QPoint releasePoint{300, 150};
    QMouseEvent  release{QEvent::MouseButtonRelease, QPointF{releasePoint}, view->mapToGlobal(releasePoint), Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    EXPECT_EQ(view->stageSelectionForTesting(), QRect(120, 100, 200, 100));
    EXPECT_EQ(view->stageBorderSelectionForTesting(), QRect(120, 100, 200, 100));
}

/// @brief 缩放尚未落帧时，抓点消失不能把边框退回已落帧的旧尺寸。
TEST_F(AnnotationWindowFixture, GripHideKeepsTheLatestResizingStageBorderBetweenTicks)
{
    auto  window = makeFrozenWindow();
    auto *view   = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    const QPoint pressPoint{299, 150};
    QMouseEvent  hover{QEvent::MouseMove, QPointF{pressPoint}, view->mapToGlobal(pressPoint), Qt::NoButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &hover);
    QMouseEvent press{QEvent::MouseButtonPress, QPointF{pressPoint}, view->mapToGlobal(pressPoint), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    for (const QPoint point: {QPoint{303, 150}, QPoint{307, 150}})
    {
        QMouseEvent move{QEvent::MouseMove, QPointF{point}, view->mapToGlobal(point), Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &move);
    }
    ASSERT_TRUE(view->canvasGripsVisibleForTesting());
    ASSERT_EQ(view->stageSelectionForTesting(), QRect(100, 100, 204, 100));
    ASSERT_EQ(view->stageBorderSelectionForTesting(), QRect(100, 100, 208, 100));
    ASSERT_EQ(view->stageDimSelectionForTesting(), QRect(100, 100, 208, 100));

    QEvent leave{QEvent::Leave};
    QApplication::sendEvent(view, &leave);
    EXPECT_FALSE(view->canvasGripsVisibleForTesting());
    EXPECT_EQ(view->stageBorderSelectionForTesting(), QRect(100, 100, 208, 100));
    EXPECT_EQ(view->stageSelectionForTesting(), QRect(100, 100, 204, 100));

    const QPoint releasePoint{307, 150};
    QMouseEvent  release{QEvent::MouseButtonRelease, QPointF{releasePoint}, view->mapToGlobal(releasePoint), Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    EXPECT_EQ(view->stageSelectionForTesting(), QRect(100, 100, 208, 100));
    EXPECT_EQ(view->stageBorderSelectionForTesting(), QRect(100, 100, 208, 100));
}

/**
 * @brief 钉住覆盖层自己擦旧像素：同一张图连续 render 两次，旧边框/旧抓点必须消失
 * @details 指针先贴右边框让抓点显形，再按住右边框缩放；覆盖层若仍依赖父视图擦除，
 *          第二次 render 只画新边框，旧 A 的右边框和右上抓点会留在图上。
 */
TEST_F(AnnotationWindowFixture, StageBorderOverlayErasesItsOwnPreviousFrame)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    QWidget *overlay = view->stageBorderOverlayForTesting();
    ASSERT_NE(overlay, nullptr);
    // 原生窗可用时这层被子控件是藏着的（真正上屏的是原生窗）：直接 render 它，
    // 这样本用例覆盖的仍是回退路径的自擦逻辑

    const QPoint  edge{299, 150};
    const QPointF edgeGlobal = view->mapToGlobal(edge);

    QMouseEvent hover{QEvent::MouseMove, QPointF{edge}, edgeGlobal, Qt::NoButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &hover);
    QMouseEvent press{QEvent::MouseButtonPress, QPointF{edge}, edgeGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);

    QImage surface(view->size(), QImage::Format_ARGB32_Premultiplied);
    surface.fill(Qt::transparent);
    // 不画窗口背景，才能确认旧像素是覆盖层自己擦掉的，而不是 render() 先把图清空了
    overlay->render(&surface, QPoint{}, QRegion{}, QWidget::DrawChildren);
    // 右中抓点的 8×8 底衬盖住 (299,150)：边框探针往上让开抓点，取 (299,130)
    EXPECT_EQ(surface.pixelColor(299, 130), GyanisScribe::Gui::kAccentColor) << "初始右边框没有画出来";
    EXPECT_EQ(surface.pixelColor(299, 96), GyanisScribe::Gui::kAccentColor) << "初始右上抓点没有画出来";

    const QPoint  moved{349, 150};
    const QPointF movedGlobal = view->mapToGlobal(moved);
    QMouseEvent move{QEvent::MouseMove, QPointF{moved}, movedGlobal, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    EXPECT_EQ(view->stageBorderSelectionForTesting(), QRect(100, 100, 250, 100)) << "覆盖层没有即时跟手";

    overlay->render(&surface, QPoint{}, QRegion{}, QWidget::DrawChildren);
    EXPECT_NE(surface.pixelColor(299, 130), GyanisScribe::Gui::kAccentColor) << "旧右边框仍留在覆盖层表面";
    EXPECT_NE(surface.pixelColor(299, 96), GyanisScribe::Gui::kAccentColor) << "旧右上抓点仍留在覆盖层表面";
    EXPECT_EQ(surface.pixelColor(349, 130), GyanisScribe::Gui::kAccentColor) << "新右边框没有画出来";

    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{moved}, movedGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
}

/**
 * @brief 钉住覆盖层在真实屏幕上擦掉旧边框：连续移动后旧边框位置不能再是主色
 * @details 覆盖层只重绘脏环；若没有先擦掉上一帧的边框，屏幕上会留下那条蓝线。
 */
TEST_F(AnnotationWindowFixture, StageBorderOverlayErasesTheOldBorderOnScreen)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    ASSERT_TRUE(view->stageBorderOverlayVisibleForTesting()) << "全屏层没有显示边框覆盖层";
#ifdef Q_OS_WIN
    ASSERT_NE(view->stageBorderWindowHandleForTesting(), 0) << "原生分层边框窗口没有接上";
#else
    QSKIP("原生分层边框窗口只在 Windows 上可用");
#endif

    const QPointF pressGlobal = view->mapToGlobal(QPoint{150, 150});
    QMouseEvent   press{QEvent::MouseButtonPress, QPointF{150, 150}, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);

    QMouseEvent firstMove{QEvent::MouseMove, QPointF{156, 150}, pressGlobal + QPointF{6, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &firstMove);
    QTest::qWait(40);

    QMouseEvent secondMove{QEvent::MouseMove, QPointF{250, 150}, pressGlobal + QPointF{100, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &secondMove);
    QTest::qWait(40);

    QScreen *screen = view->screen();
    ASSERT_NE(screen, nullptr);
    const auto grabAt = [view, screen](const QPoint &local)
    {
        const QPoint global = view->mapToGlobal(local);
        const QImage image  = screen->grabWindow(0, global.x(), global.y(), 2, 1).toImage();
        return image.isNull() ? QColor{} : image.pixelColor(0, 0);
    };
    const QColor oldBorder = grabAt(QPoint{106, 150});
    const QColor newBorder = grabAt(QPoint{200, 150});
    if (!oldBorder.isValid() || !newBorder.isValid())
    {
        QSKIP("屏幕抓图不可用");
    }
    EXPECT_EQ(newBorder, GyanisScribe::Gui::kAccentColor) << "覆盖层的新边框没有上屏";
    EXPECT_NE(oldBorder, GyanisScribe::Gui::kAccentColor) << "旧边框仍在屏幕上，覆盖层没有擦掉它";

    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{250, 150}, pressGlobal + QPointF{100, 0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
}

/**
 * @brief 钉住真实屏幕上抓点显形时快速拖动：旧右边框不能留在屏幕上
 * @details 指针贴着右边框按下，抓点显形；每次移动后抓真实屏幕，旧右边缘不得是主色。
 */
TEST_F(AnnotationWindowFixture, FastDragWithVisibleGripsLeavesNoOldBorderOnScreen)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
#ifdef Q_OS_WIN
    ASSERT_NE(view->stageBorderWindowHandleForTesting(), 0) << "原生分层边框窗口没有接上";
#else
    QSKIP("原生分层边框窗口只在 Windows 上可用");
#endif

    QScreen *screen = view->screen();
    ASSERT_NE(screen, nullptr);

    const QPoint  edge{299, 150};
    const QPointF edgeGlobal = view->mapToGlobal(edge);
    QMouseEvent hover{QEvent::MouseMove, QPointF{edge}, edgeGlobal, Qt::NoButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &hover);
    QMouseEvent press{QEvent::MouseButtonPress, QPointF{edge}, edgeGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);

    const auto colorAt = [view, screen](const QPoint &local)
    {
        const QPoint global = view->mapToGlobal(local);
        const QImage image  = screen->grabWindow(0, global.x(), global.y(), 2, 1).toImage();
        return image.isNull() ? QColor{} : image.pixelColor(0, 0);
    };

    int previousRight = 299;
    for (int step = 1; step <= 5; ++step)
    {
        const int  nextRight = 299 + step * 20;
        const QPointF nextGlobal = view->mapToGlobal(QPoint{nextRight, 150});
        QMouseEvent move{QEvent::MouseMove, QPointF(nextRight, 150), nextGlobal, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &move);
        QApplication::processEvents();

        // 鼠标点保持 y=150 让右中抓点显形；像素探针取 y=130，避开抓点底衬。
        const QColor oldColor = colorAt(QPoint{previousRight, 130});
        const QColor newColor = colorAt(QPoint{nextRight, 130});
        if (!oldColor.isValid() || !newColor.isValid())
        {
            QSKIP("屏幕抓图不可用");
        }
        EXPECT_NE(oldColor, GyanisScribe::Gui::kAccentColor) << "第 " << step << " 步旧右边框仍在屏幕上";
        EXPECT_EQ(newColor, GyanisScribe::Gui::kAccentColor) << "第 " << step << " 步新右边框没有上屏";
        previousRight = nextRight;
    }

    const QPointF releaseGlobal = view->mapToGlobal(QPoint{previousRight, 150});
    QMouseEvent release{QEvent::MouseButtonRelease, QPointF(previousRight, 150), releaseGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
}

/**
 * @brief 钉住原生分层边框窗：拖动即时跟手，标注窗隐藏时一起隐藏
 * @details 原生窗是独立顶层窗口，不走 Qt 重绘节拍：移动事件里就得挪到位；标注窗收起时
 *          不能把边框留在桌面上（最小化/关闭后边框还在=破）。
 */
TEST_F(AnnotationWindowFixture, NativeBorderWindowTracksTheSelectionAndHidesWithTheStage)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    const quintptr handle = view->stageBorderWindowHandleForTesting();
#ifdef Q_OS_WIN
    ASSERT_NE(handle, 0) << "原生分层边框窗口没有接上";
#else
    Q_UNUSED(handle)
    QSKIP("原生分层边框窗口只在 Windows 上可用");
#endif
    EXPECT_TRUE(view->stageBorderWindowVisibleForTesting());

    QMouseEvent press{QEvent::MouseButtonPress, QPointF{150, 150},
                      view->mapToGlobal(QPoint{150, 150}), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{250, 150},
                     view->mapToGlobal(QPoint{250, 150}), Qt::NoButton,
                     Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    EXPECT_EQ(view->stageBorderSelectionForTesting(), QRect(200, 100, 200, 100))
        << "边框窗口没有即时跟手";

    window->hide();
    QApplication::processEvents();
    EXPECT_FALSE(view->stageBorderWindowVisibleForTesting())
        << "标注窗隐藏后边框窗口还在";
}

/**
 * @brief 钉住标注锚在原屏位置：选框滑走，画过的图形仍钉在原来那块敏感内容上
 */
TEST_F(AnnotationWindowFixture, MovingTheSelectionKeepsTheAnnotationsAnchored)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Rectangle).has_value());
    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 2, .fontSize = 16, .fillStyle = 0}).has_value());
    engine().beginStroke(QPoint{20, 20});
    engine().moveStroke(QPoint{80, 60});
    ASSERT_TRUE(engine().endStroke().has_value());
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    engine().clearSelection();
    QApplication::processEvents();

    const auto redAt = [](const QImage &image, const QPoint &point)
    {
        const auto color = image.pixelColor(point);
        return color.red() > 180 && color.green() < 100 && color.blue() < 100;
    };
    ASSERT_TRUE(redAt(view->grab().toImage(), QPoint{140, 120})) << "画上的图形没出现在选框里的预期位置";

    // 按在选框里的空白处（图形下方）：命中图形会拖图形，这一条钉的是选框本身在滑
    dragOnView(*view, QPoint{150, 180}, QPoint{200, 180});
    QApplication::processEvents();

    EXPECT_EQ(view->stageSelectionForTesting(), QRect(150, 100, 200, 100)) << "选框没有按拖动位移平移";
    const QImage after = view->grab().toImage();
    EXPECT_TRUE(redAt(after, QPoint{140, 120})) << "选框移动之后图形跟着走了：它该钉在原屏位置";
    EXPECT_FALSE(redAt(after, QPoint{190, 120})) << "图形滑到了新屏位，不再盖住原来的敏感内容";
}

/**
 * @brief 钉住选框不许拖出冻屏：到边就停，尺寸不变
 */
TEST_F(AnnotationWindowFixture, SelectionMoveStaysInsideTheFrozenScreen)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    dragOnView(*view, QPoint{150, 150}, QPoint{-200, -200});
    QApplication::processEvents();

    EXPECT_EQ(view->stageSelectionForTesting(), QRect(0, 0, 200, 100)) << "选框跑出了冻屏";
}

/**
 * @brief 钉住选框拖动整视图重绘：任何旧边框/抓点/浮层旧位置都不会残留
 */
TEST_F(AnnotationWindowFixture, SelectionMoveRepaintsTheWholeView)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    const QPointF pressGlobal = view->mapToGlobal(QPoint{150, 150});
    QMouseEvent   press{QEvent::MouseButtonPress, QPointF{150, 150}, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{200, 150}, pressGlobal + QPointF{50, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    QApplication::processEvents();

    const auto region = view->lastPaintRegionForTesting();
    ASSERT_FALSE(region.isEmpty()) << "拖动选框之后一帧都没画";
    EXPECT_EQ(region.boundingRect(), view->rect()) << "拖动没有整视图重绘，旧边框/抓点可能残留";

    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{200, 150}, pressGlobal + QPointF{50, 0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
}

/**
 * @brief 钉住缩放选框整视图重绘：旧边框与抓点不会留在重叠区里
 */
TEST_F(AnnotationWindowFixture, ResizingTheSelectionRepaintsTheWholeView)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    const QRect   oldSelection = view->stageSelectionForTesting();
    const QRect   oldLocal     = oldSelection.translated(-view->mapToGlobal(QPoint{0, 0}));
    const QPoint  oldRight{oldLocal.right(), oldLocal.center().y()};
    const QPointF pressGlobal = view->mapToGlobal(oldRight);
    QMouseEvent   press{QEvent::MouseButtonPress, QPointF{oldRight}, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    const QPoint  target{oldRight.x() + 50, oldRight.y()};
    const QPointF moveGlobal = view->mapToGlobal(target);
    QMouseEvent   move{QEvent::MouseMove, QPointF{target}, moveGlobal, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    QApplication::processEvents();

    EXPECT_EQ(view->lastPaintRegionForTesting().boundingRect(), view->rect()) << "缩放没有整视图重绘，旧边框/抓点可能残留";

    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{target}, moveGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QApplication::processEvents();
}

/**
 * @brief 钉住左边缘向外拖：选框变大、窗口不动，标注留在原屏幕位置
 * @details 新露出来的那块从冻屏同一帧里取；画布原点左移多少，图形画布坐标就右移多少。
 */
TEST_F(AnnotationWindowFixture, DraggingTheLeftEdgeOutwardExpandsTheSelectionAndKeepsShapesOnScreen)
{
    auto window = makeFrozenWindowWithShapeAtCanvas(QPoint{10, 10});
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    const QPoint shapeBefore = shapeScreenTopLeft(*window);
    ASSERT_GE(shapeBefore.x(), 0) << "冻屏层里找不到画上的图形";
    const QRect windowBefore = window->geometry();

    dragOnView(*view, QPoint{100, 150}, QPoint{60, 150});
    QApplication::processEvents();

    EXPECT_EQ(view->stageSelectionForTesting(), QRect(60, 100, 240, 100));
    EXPECT_EQ(shapeScreenTopLeft(*window), shapeBefore) << "缩放时标注没有保持屏幕位置";
    EXPECT_EQ(window->geometry(), windowBefore) << "缩放选框时窗口动了";
    EXPECT_EQ(engine().canvas().logicalSize, QSize(240, 100));
}

/**
 * @brief 钉住右边缘向内拖：选框变小，标注仍钉在屏幕原处
 */
TEST_F(AnnotationWindowFixture, ShrinkingTheRightEdgeKeepsShapesOnScreen)
{
    auto window = makeFrozenWindowWithShapeAtCanvas(QPoint{10, 10});
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    const QPoint shapeBefore = shapeScreenTopLeft(*window);
    ASSERT_GE(shapeBefore.x(), 0) << "冻屏层里找不到画上的图形";

    dragOnView(*view, QPoint{299, 150}, QPoint{259, 150});
    QApplication::processEvents();

    EXPECT_EQ(view->stageSelectionForTesting(), QRect(100, 100, 160, 100));
    EXPECT_EQ(shapeScreenTopLeft(*window), shapeBefore) << "缩放时标注没有保持屏幕位置";
    EXPECT_EQ(engine().canvas().logicalSize, QSize(160, 100));
}

/**
 * @brief 钉住选框不越出冻屏：往外拖到屏幕外就停在屏边
 */
TEST_F(AnnotationWindowFixture, SelectionCannotLeaveTheFrozenScreen)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    dragOnView(*view, QPoint{100, 150}, QPoint{-200, 150});
    QApplication::processEvents();

    EXPECT_EQ(view->stageSelectionForTesting(), QRect(0, 100, 300, 100)) << "选框越出了冻屏左边";
}

/**
 * @brief 钉住缩放下限：右上角往左收过头，停在 8 像素宽而不是收成一条线
 */
TEST_F(AnnotationWindowFixture, SelectionStopsAtEightPixels)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    dragOnView(*view, QPoint{299, 150}, QPoint{50, 150});
    QApplication::processEvents();

    EXPECT_EQ(view->stageSelectionForTesting(), QRect(100, 100, 8, 100)) << "宽度收过头没有停在 8";
    EXPECT_EQ(engine().canvas().logicalSize, QSize(8, 100));
}

/**
 * @brief 钉住边框优先于落笔：绘图工具按在选框边上，动的是选框，不是画一条
 */
TEST_F(AnnotationWindowFixture, CropGripWinsOverDrawingAtTheBorderInAnyTool)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Rectangle).has_value());
    const QRect windowBefore = window->geometry();

    dragOnView(*view, QPoint{100, 150}, QPoint{80, 150});
    QApplication::processEvents();

    EXPECT_EQ(view->stageSelectionForTesting(), QRect(80, 100, 220, 100)) << "边框拖动没改成缩放选框";
    EXPECT_FALSE(engine().canUndo()) << "按在边框上却落了一条图形";
    EXPECT_EQ(window->geometry(), windowBefore);
    EXPECT_EQ(engine().canvas().logicalSize, QSize(220, 100));
}

/**
 * @brief 钉住框内仍能正常落笔：绘图工具在选框内一拖就是在画
 */
TEST_F(AnnotationWindowFixture, DrawingInsideTheSelectionStillStartsAStroke)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Rectangle).has_value());

    dragOnView(*view, QPoint{150, 150}, QPoint{200, 180});
    QApplication::processEvents();

    EXPECT_TRUE(engine().canUndo()) << "选框内没有落笔";
    EXPECT_EQ(view->stageSelectionForTesting(), QRect(100, 100, 200, 100)) << "框内落笔却挪了选框";
    EXPECT_EQ(engine().canvas().logicalSize, QSize(200, 100)) << "框内落笔却裁了画布";
}

/**
 * @brief 钉住压暗区吞掉按下：不落笔、不挪选框、不搬窗口
 */
TEST_F(AnnotationWindowFixture, DimAreaPressIsSwallowed)
{
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Rectangle).has_value());
    const QRect windowBefore = window->geometry();

    dragOnView(*view, QPoint{500, 500}, QPoint{560, 540});
    QApplication::processEvents();

    EXPECT_FALSE(engine().canUndo()) << "压暗区落了一条图形";
    EXPECT_EQ(view->stageSelectionForTesting(), QRect(100, 100, 200, 100)) << "压暗区拖动了选框";
    EXPECT_EQ(window->geometry(), windowBefore) << "压暗区把窗口搬走了";
}

/**
 * @brief 钉住图形手柄优先于选框边框：手柄正落在边框抓点带里时，缩放的是图形
 */
TEST_F(AnnotationWindowFixture, ShapeHandleBeatsSelectionGripInTheStage)
{
    auto window = makeFrozenWindow();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Rectangle).has_value());
    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 2, .fontSize = 16, .fillStyle = 0}).has_value());
    engine().beginStroke(QPoint{0, 0});
    engine().moveStroke(QPoint{192, 90});
    const auto shape = engine().endStroke();
    ASSERT_TRUE(shape.has_value());
    ASSERT_TRUE(engine().select(*shape).has_value());
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    settleStagePaints(*window);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    const auto boundsBefore = engine().selectionBounds();
    ASSERT_TRUE(boundsBefore.has_value());
    // 图形右中手柄在画布 (192,45)，屏幕 (292,145)：离选框右边 7 像素，正落在抓点带里
    dragOnView(*view, QPoint{292, 145}, QPoint{272, 145});
    QApplication::processEvents();

    EXPECT_EQ(view->stageSelectionForTesting(), QRect(100, 100, 200, 100)) << "拉图形手柄却缩放整个选框";
    EXPECT_EQ(engine().canvas().logicalSize, QSize(200, 100)) << "拉图形手柄却裁了画布";
    const auto boundsAfter = engine().selectionBounds();
    ASSERT_TRUE(boundsAfter.has_value());
    EXPECT_LT(boundsAfter->width(), boundsBefore->width()) << "图形手柄没有把图形缩小";
}

/**
 * @brief 钉住全屏层的圆角预览：选框四角被同样形状的遮罩切掉，内里不动
 * @details 成品交付时才真切图；屏上先按同一份连续曲率路径压暗角外那一小块，
 *          用户看到的画面与最终复制出去的四角是同一个形状。
 */
TEST_F(AnnotationWindowFixture, StagePreviewDrawsTheSameRoundedCornerMask)
{
    ASSERT_TRUE(settings().setValue(GyanisScribe::Core::kCaptureRoundCorners, true).has_value()) << "写入圆角开关失败";
    auto window = makeFrozenWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    const QImage shot = view->grab().toImage();
    EXPECT_EQ(shot.pixelColor(150, 150), QColor(180, 180, 180)) << "选框内里被一起切了";
    const auto corner = shot.pixelColor(101, 101);
    EXPECT_NE(corner, QColor(180, 180, 180)) << "选框角上没有画圆角遮罩";
    EXPECT_LT(corner.lightness(), QColor(180, 180, 180).lightness()) << "角上的遮罩没有压暗";
    EXPECT_EQ(corner.alpha(), 255) << "预览遮罩不该把窗口画成透明";
}

/**
 * @brief 钉住全屏层只由冻屏决定：同一扇窗在两种模型之间来回切
 * @details 普通截图铺满捕获屏，长图/空白/窗口截图仍按原位开小窗；
 *          工具栏与信息面板的归属也要跟着切回来，不能留在全屏层的子控件状态。
 */
TEST_F(AnnotationWindowFixture, FullScreenStageIsChosenOnlyWhenTheCaptureCarriesAFrozenScreen)
{
    auto window = makeWindow();
    const QRect screen{0, 0, 1920, 1080};
    const QRect smallRegion{800, 400, 200, 100};

    useQtStageOnly(*window);
    window->startAnnotation(makeFrozenCanvas(screen.size(), QRect{100, 100, 200, 100}), screen, screen, QRect{100, 100, 200, 100});
    QApplication::processEvents();
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    EXPECT_TRUE(window->fullScreenStageForTesting());
    EXPECT_TRUE(view->frozenStageActiveForTesting());
    EXPECT_FALSE(window->toolbar().isWindow()) << "全屏层里工具栏还是顶层窗";

    window->startAnnotation(makeCanvas({200, 100}), screen, QRect{0, 0, 1920, 1040}, smallRegion);
    QApplication::processEvents();
    EXPECT_FALSE(window->fullScreenStageForTesting());
    EXPECT_FALSE(view->frozenStageActiveForTesting());
    EXPECT_TRUE(window->toolbar().isWindow()) << "小窗模式没有把工具栏恢复成独立浮层";
    EXPECT_EQ(window->geometry(), smallRegion);

    window->startAnnotation(makeFrozenCanvas(screen.size(), QRect{300, 200, 200, 100}), screen, screen, QRect{300, 200, 200, 100});
    QApplication::processEvents();
    EXPECT_TRUE(window->fullScreenStageForTesting());
    EXPECT_TRUE(view->frozenStageActiveForTesting());
    EXPECT_FALSE(window->toolbar().isWindow()) << "回到全屏层时工具栏没有重新收进窗口";
}

/**
 * @brief 钉住长图仍是一比一平移的小窗：没有冻屏，不铺整屏，滚轮只滚画布
 */
TEST_F(AnnotationWindowFixture, LongCanvasKeepsTheOneToOnePanModel)
{
    auto window = makeWindow();
    auto captured = makeCanvas({600, 5000}, 1.0);
    window->startAnnotation(captured, QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{100, 100, 600, 5000});
    QApplication::processEvents();

    EXPECT_FALSE(window->fullScreenStageForTesting());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    EXPECT_FALSE(view->frozenStageActiveForTesting());
    EXPECT_EQ(view->sizeHint(), QSize(600, 5000));
    EXPECT_EQ(window->geometry(), QRect(100, 0, 600, 1080));

    const QPointF local{100.0, 50.0};
    QWheelEvent   wheel{local, QPointF{view->mapToGlobal(local.toPoint())}, QPoint{}, QPoint{0, -120}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false};
    QApplication::sendEvent(view, &wheel);
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 48)) << "长图滚轮不再平移画布";
}

/**
 * @brief 钉住空白画布仍是居中开的小窗：没有冻屏、没有区域，不走全屏壳
 */
TEST_F(AnnotationWindowFixture, BlankCanvasKeepsTheExistingModel)
{
    auto window = makeWindow();
    window->startAnnotation(makeCanvas({1280, 720}, 1.0), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, {});
    QApplication::processEvents();

    EXPECT_FALSE(window->fullScreenStageForTesting());
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    EXPECT_FALSE(view->frozenStageActiveForTesting());
    EXPECT_EQ(window->geometry(), QRect(320, 160, 1280, 720)) << "空白画布没有居中在可用区";
    EXPECT_TRUE(window->toolbar().isWindow()) << "空白画布把工具栏收成了子控件";
}

/**
 * @brief 钉住 4K 大选区拖动：顶层几何一次不动，每一步整视图重绘
 * @details 连续 40 步 1–8 像素的小位移，每一步都让事件循环画一帧；任何一次顶层 Move/Resize
 *          都会让实机手感掉回「追窗口」；整帧重绘保证旧边框/抓点/浮层旧位置不残留。
 */
TEST_F(AnnotationWindowFixture, FourKSelectionDragRepaintsWholeFramesWithoutMovingTheWindow)
{
    auto window = makeFrozenWindow(QSize{3840, 2160}, QRect{200, 200, 3200, 1600}, QRect{0, 0, 3840, 2160});
    const QRect screen = window->geometry();
    auto       *view   = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    WindowMoveWatcher   geometryWatcher{window.get()};
    PaintRegionWatcher  paintWatcher{view};
    const QPoint        pressLocal{1800, 1000};
    const QPointF       pressGlobal = view->mapToGlobal(pressLocal);
    QMouseEvent         press{QEvent::MouseButtonPress, QPointF{pressLocal}, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);

    QPoint offset{};
    for (int step = 0; step < 40; ++step)
    {
        offset += QPoint{(step % 8) + 1, step % 3};
        QMouseEvent move{QEvent::MouseMove, QPointF{pressLocal + offset}, pressGlobal + QPointF{offset}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &move);
        // 拖动按 16ms 节拍合并，给节拍和绘制各留一次事件循环
        QTest::qWait(20);
    }
    const int maxDragArea = paintWatcher.maxArea();
    EXPECT_GT(paintWatcher.count(), 0) << "40 步拖动一帧都没画";
    EXPECT_EQ(maxDragArea, screen.width() * screen.height()) << "拖动没有整视图重绘，旧边框可能残留";

    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{pressLocal + offset}, pressGlobal + QPointF{offset}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QApplication::processEvents();

    EXPECT_EQ(window->geometry(), screen) << "4K 拖动把顶层窗口挪了";
    EXPECT_EQ(geometryWatcher.count(), 0) << "拖动期间出现了顶层 Move/Resize";
}

/**
 * @brief 钉住整视图重绘，且画过的图形在选框拖动后仍钉在原屏位置
 */
TEST_F(AnnotationWindowFixture, SelectionMoveRepaintsTheWholeViewAndKeepsShapesAnchored)
{
    auto window = makeFrozenWindowWithShapeAtCanvas(QPoint{10, 10});
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    const QPoint shapeBefore = firstRedPixel(view->grab().toImage());
    ASSERT_GE(shapeBefore.x(), 0) << "拖动前图形就不见了";

    PaintRegionWatcher watcher{view};
    const QPointF      pressGlobal = view->mapToGlobal(QPoint{150, 180});
    QMouseEvent        press{QEvent::MouseButtonPress, QPointF{150, 180}, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{158, 180}, pressGlobal + QPointF{8, 0}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    QApplication::processEvents();

    const int maxArea = watcher.maxArea();
    ASSERT_GT(watcher.count(), 0) << "拖动没有产生绘制";
    EXPECT_EQ(maxArea, window->width() * window->height()) << "一帧没有整视图重绘";

    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{158, 180}, pressGlobal + QPointF{8, 0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QApplication::processEvents();

    const QPoint shapeAfter = firstRedPixel(view->grab().toImage());
    ASSERT_GE(shapeAfter.x(), 0) << "拖动后图形不见了";
    EXPECT_LE(std::abs(shapeAfter.x() - shapeBefore.x()), 1) << "选框拖动把图形带离了原屏位置";
    EXPECT_LE(std::abs(shapeAfter.y() - shapeBefore.y()), 1) << "选框拖动把图形带离了原屏位置";
}

/**
 * @brief 钉住全屏层开窗只画整帧：没有先画半块再补，落定后也不再重绘
 * @details 平台可能在首次暴露时再补一帧整屏；两帧都是完整画面，界面上看不到半成品。
 */
TEST_F(AnnotationWindowFixture, StageOpenPaintsOnlyWholeFrames)
{
    auto window = makeWindow();
    auto *view  = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    PaintRegionWatcher watcher{view};
    const QRect        screen{0, 0, 1920, 1080};

    useQtStageOnly(*window);
    window->startAnnotation(makeFrozenCanvas(screen.size(), QRect{100, 100, 200, 100}), screen, screen, QRect{100, 100, 200, 100});
    for (int round = 0; round < 20; ++round)
    {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
    }

    ASSERT_GE(watcher.count(), 1) << "开窗一帧都没画";
    EXPECT_EQ(watcher.maxArea(), screen.width() * screen.height()) << "开窗画了不完整的帧";
    EXPECT_LE(watcher.count(), 2) << "开窗出现了逐块补画";

    const int afterOpen = watcher.count();
    for (int round = 0; round < 10; ++round)
    {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    EXPECT_EQ(watcher.count(), afterOpen) << "开窗落定后还在重绘";
}

TEST_F(AnnotationWindowFixture, StageFrameRendererKeepsInteriorTransparentAndFrameAccent)
{
    const QImage image = GyanisScribe::Gui::renderStageFrameImage(
        QSize{200, 100}, 1.0, QRect{5, 5, 190, 90}, true);
    ASSERT_EQ(image.size(), (QSize{200, 100}));
    EXPECT_EQ(image.pixelColor(100, 50).alpha(), 0) << "选框内部必须透明";
    EXPECT_EQ(image.pixelColor(5, 30), GyanisScribe::Gui::kAccentColor) << "左边框";
    EXPECT_EQ(image.pixelColor(194, 30), GyanisScribe::Gui::kAccentColor) << "右边框";
    EXPECT_EQ(image.pixelColor(5, 1), GyanisScribe::Gui::kAccentColor) << "左上抓点";
    EXPECT_EQ(image.pixelColor(0, 0).alpha(), 0) << "窗口外扩区必须透明";
}

TEST_F(AnnotationWindowFixture, StageFrameRendererScalesToDevicePixelRatio)
{
    const QImage image = GyanisScribe::Gui::renderStageFrameImage(
        QSize{200, 100}, 2.0, QRect{5, 5, 190, 90}, false);
    ASSERT_EQ(image.size(), (QSize{400, 200}));
    EXPECT_EQ(image.pixelColor(10, 100), GyanisScribe::Gui::kAccentColor) << "左边框物理位置";
    EXPECT_EQ(image.pixelColor(11, 100), GyanisScribe::Gui::kAccentColor) << "2 逻辑像素线宽=4 物理像素";
    EXPECT_EQ(image.pixelColor(14, 100).alpha(), 0) << "边框内侧必须透明";
    EXPECT_EQ(image.pixelColor(200, 100).alpha(), 0) << "内部透明";
}

TEST_F(AnnotationWindowFixture, StageBorderPhysicalRectFollowsDpr)
{
    const QRect selection{100, 100, 200, 100};
    const QRect screen{0, 0, 1920, 1080};
    EXPECT_EQ(GyanisScribe::Gui::stageBorderPhysicalRect(selection, screen, 1.0, 5),
              QRect(95, 95, 210, 110));
    EXPECT_EQ(GyanisScribe::Gui::stageBorderPhysicalRect(selection, screen, 1.5, 5),
              QRect(143, 143, 315, 165));
    EXPECT_EQ(GyanisScribe::Gui::stageBorderPhysicalRect(selection, screen, 2.0, 5),
              QRect(190, 190, 420, 220));

    // 捕获屏原点不为 0 时仍然只扣屏原点：2020-1920=100，与主屏上的选区无关
    const QRect secondaryScreen{1920, 0, 1920, 1080};
    const QRect secondarySelection{2020, 100, 200, 100};
    EXPECT_EQ(GyanisScribe::Gui::stageBorderPhysicalRect(secondarySelection, secondaryScreen, 1.0, 0),
              QRect(100, 100, 200, 100));
}

/**
 * @brief 钉住非冻屏标注窗的工具栏子控件：窗口快捷键照旧生效，控件自己的按键仍归控件
 * @details 窗口截图与空白画布的工具栏是独立的 Qt::Tool 顶层窗。焦点落在滑条、字号下拉或按钮上时，
 *          按键只能在工具栏那棵子树里找接收者，到不了 AnnotationWindow::keyPressEvent。
 *          窗口必须给工具栏子树装过滤器把撤销、保存、关闭、换工具与空格平移转回去；
 *          但无修饰的方向键是滑条与下拉调自己的档，按钮的空格就是按按钮，这些不能被截走。
 */
TEST_F(AnnotationWindowFixture, ToolbarControlsForwardWindowShortcutsButKeepTheirOwnKeys)
{
    auto window = makeWindow();
    ASSERT_NE(window, nullptr);
    window->startAnnotation(makeCanvas({200, 100}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{0, 0, 200, 100});
    QApplication::processEvents();
    ASSERT_TRUE(window->isVisible());
    ASSERT_TRUE(window->toolbar().isVisible());
    EXPECT_TRUE(window->toolbar().isWindow()) << "非冻屏小窗的工具栏应是独立浮窗，这条用例的前提不成立";

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Rectangle).has_value());
    auto *slider = window->toolbar().findChild<QSlider *>();
    ASSERT_NE(slider, nullptr);
    ASSERT_TRUE(slider->isVisible());

    engine().beginStroke(QPoint{20, 20});
    engine().moveStroke(QPoint{80, 60});
    ASSERT_TRUE(engine().endStroke().has_value());
    ASSERT_TRUE(engine().canUndo());

    window->toolbar().activateWindow();
    QApplication::processEvents();
    slider->setFocus();
    QTest::qWait(120);
    QApplication::processEvents();
    ASSERT_TRUE(slider->hasFocus()) << "滑条没拿到键盘焦点，测不到焦点在工具栏这条真实路径（active=" << (QApplication::activeWindow() != nullptr ? QApplication::activeWindow()->metaObject()->className() : "none") << "）";

    // 无 Ctrl 的方向键是滑条自己的：只改线宽档，不撤销，也不把焦点送走
    const int stepBefore = slider->value();
    const int widthBefore = window->toolbar().currentWidth();
    pressKeyOn(*slider, Qt::Key_Right);
    EXPECT_EQ(slider->value(), stepBefore + 1) << "滑条上的右方向键被截走，调不了线宽";
    EXPECT_EQ(window->toolbar().currentWidth(), GyanisScribe::Gui::kAnnotationWidths[static_cast<std::size_t>(slider->value())]);
    EXPECT_NE(window->toolbar().currentWidth(), widthBefore) << "方向键改了档位却没用上新线宽";
    EXPECT_TRUE(engine().canUndo()) << "滑条上的方向键走到了撤销";
    EXPECT_TRUE(slider->hasFocus());

    pressKeyOn(*slider, Qt::Key_Z, Qt::ControlModifier);
    EXPECT_FALSE(engine().canUndo()) << "焦点在滑条上时 Ctrl+Z 没有撤销";

    pressKeyOn(*slider, Qt::Key_T);
    EXPECT_EQ(engine().activeTool(), ToolKind::Text) << "焦点在滑条上时字母键没有切工具";
    EXPECT_TRUE(window->toolbar().isVisible());

    QComboBox *fontSizeCombo = nullptr;
    for (auto *candidate: window->toolbar().findChildren<QComboBox *>())
    {
        if (candidate->accessibleName() == GyanisScribe::Base::uiText("字号"))
        {
            fontSizeCombo = candidate;
            break;
        }
    }
    ASSERT_NE(fontSizeCombo, nullptr) << "工具栏上找不到字号下拉";
    ASSERT_TRUE(fontSizeCombo->isVisible());
    window->toolbar().activateWindow();
    QApplication::processEvents();
    fontSizeCombo->setFocus();
    QTest::qWait(120);
    QApplication::processEvents();
    ASSERT_TRUE(fontSizeCombo->hasFocus()) << "字号下拉没拿到键盘焦点";

    // 无 Ctrl 的方向键是下拉自己的：改字号档，不是微调选中项
    const int sizeIndexBefore = fontSizeCombo->currentIndex();
    const int sizeBefore = window->toolbar().currentFontSize();
    const Qt::Key stepKey = sizeIndexBefore + 1 < fontSizeCombo->count() ? Qt::Key_Down : Qt::Key_Up;
    const int expectedIndex = stepKey == Qt::Key_Down ? sizeIndexBefore + 1 : sizeIndexBefore - 1;
    pressKeyOn(*fontSizeCombo, stepKey);
    EXPECT_EQ(fontSizeCombo->currentIndex(), expectedIndex) << "字号下拉上的方向键被截走";
    EXPECT_EQ(window->toolbar().currentFontSize(), fontSizeCombo->currentData().toInt());
    EXPECT_NE(window->toolbar().currentFontSize(), sizeBefore) << "方向键改了档位却没用上新字号";

    QSignalSpy saveSpy(window.get(), &AnnotationWindow::saveRequested);
    QSignalSpy closedSpy(window.get(), &AnnotationWindow::closed);
    ASSERT_TRUE(saveSpy.isValid());
    ASSERT_TRUE(closedSpy.isValid());
    pressKeyOn(*fontSizeCombo, Qt::Key_S, Qt::ControlModifier);
    EXPECT_EQ(saveSpy.count(), 1) << "焦点在字号下拉上时 Ctrl+S 没有交出成品";
    EXPECT_FALSE(window->isVisible()) << "Ctrl+S 之后标注窗还留在屏上";
    EXPECT_FALSE(window->toolbar().isVisible()) << "Ctrl+S 之后工具栏还浮在桌面上";
    EXPECT_EQ(closedSpy.count(), 1) << "Ctrl+S 之后没有发 closed()（或发重了）";

    // 另一轮：按钮的空格按按钮，滑条的空格加拖仍是临时抓手，Esc 从获焦控件也能关窗
    auto second = makeWindow();
    ASSERT_NE(second, nullptr);
    second->startAnnotation(makeCanvas({200, 400}), QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1040}, QRect{100, 100, 200, 400});
    QApplication::processEvents();
    second->resize(200, 100);
    QApplication::processEvents();
    ASSERT_TRUE(second->isVisible());
    ASSERT_TRUE(second->toolbar().isVisible());
    // 用窗口自己的键路把工具切回矩形（走桥同步引擎与按钮）：直接改引擎不会回灌按钮，工具栏仍停在上一轮的「文字」
    pressKeyOn(*second, Qt::Key_R);
    ASSERT_EQ(engine().activeTool(), ToolKind::Rectangle);

    auto *textButton = second->toolbar().toolButtonAt(7);
    ASSERT_NE(textButton, nullptr);
    QVERIFY(!textButton->isChecked());
    second->toolbar().activateWindow();
    QApplication::processEvents();
    textButton->setFocus();
    QTest::qWait(120);
    QApplication::processEvents();
    ASSERT_TRUE(textButton->hasFocus()) << "工具按钮没拿到键盘焦点";
    pressKeyOn(*textButton, Qt::Key_Space);
    EXPECT_TRUE(textButton->isDown()) << "空格按下没有把按钮压下去";
    QKeyEvent buttonSpaceRelease{QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier};
    QApplication::sendEvent(textButton, &buttonSpaceRelease);
    EXPECT_EQ(engine().activeTool(), ToolKind::Text) << "焦点在按钮上时空格没有当成按按钮";
    EXPECT_TRUE(textButton->isChecked()) << "空格按下松开之后工具按钮没有选中";

    // 切回矩形档，滑条重新出现
    pressKeyOn(*textButton, Qt::Key_R);
    ASSERT_EQ(engine().activeTool(), ToolKind::Rectangle);
    auto *secondSlider = second->toolbar().findChild<QSlider *>();
    ASSERT_NE(secondSlider, nullptr);
    ASSERT_TRUE(secondSlider->isVisible());
    second->toolbar().activateWindow();
    QApplication::processEvents();
    secondSlider->setFocus();
    QTest::qWait(120);
    QApplication::processEvents();
    ASSERT_TRUE(secondSlider->hasFocus()) << "换了一轮之后滑条不再拿得到键盘焦点";

    auto *view = second->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    const bool undoBeforePan = engine().canUndo();
    pressKeyOn(*secondSlider, Qt::Key_Space);
    const auto panPressLocal = QPointF{100.0, 50.0};
    const auto panPressGlobal = QPointF{view->mapToGlobal(panPressLocal.toPoint())};
    QMouseEvent panPress{QEvent::MouseButtonPress, panPressLocal, panPressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &panPress);
    for (int step = 1; step <= 3; ++step)
    {
        const auto offset = QPointF{0.0, -10.0 * step};
        QMouseEvent panMove{QEvent::MouseMove, panPressLocal + offset, panPressGlobal + offset, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &panMove);
    }
    QMouseEvent panRelease{QEvent::MouseButtonRelease, panPressLocal + QPointF{0.0, -30.0}, panPressGlobal + QPointF{0.0, -30.0}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &panRelease);
    QTest::qWait(60);
    EXPECT_EQ(view->panOffsetForTesting(), QPoint(0, 30)) << "焦点在滑条上时按空格再左拖没有平移画布";
    EXPECT_EQ(engine().canUndo(), undoBeforePan) << "空格加左拖落了笔";
    QKeyEvent panSpaceRelease{QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier};
    QApplication::sendEvent(secondSlider, &panSpaceRelease);

    QSignalSpy secondClosed(second.get(), &AnnotationWindow::closed);
    ASSERT_TRUE(secondClosed.isValid());
    pressKeyOn(*secondSlider, Qt::Key_Escape);
    EXPECT_EQ(secondClosed.count(), 1) << "焦点在滑条上时 Esc 没有关窗";
    EXPECT_FALSE(second->isVisible()) << "按了 Esc 标注窗还留在屏上";
    EXPECT_FALSE(second->toolbar().isVisible()) << "按了 Esc 工具栏还浮在桌面上";
}

/**
 * @brief 拖选框换底图后，已落定的马赛克仍压在原屏敏感内容上，选中与撤销重做都还在，并且还能挪、能删
 * @details 敏感内容是一块逐像素红蓝交替的棋盘：打了马赛克后每块是红蓝均值，撤掉遮罩才露出纯红或纯蓝，
 *          单看一个探针就知道遮罩是不是还钉在原位。
 */
TEST_F(AnnotationWindowFixture, SelectionMoveKeepsRedactionAnchoredSelectedAndUndoable)
{
    const QRect selection{100, 100, 200, 100};
    const QRect sensitive{110, 110, 40, 40};
    CapturedImage captured = makeFrozenCanvas(QSize{1920, 1080}, selection);
    for (int y = sensitive.top(); y <= sensitive.bottom(); ++y)
    {
        for (int x = sensitive.left(); x <= sensitive.right(); ++x)
        {
            captured.frozenScreen->image.setPixelColor(x, y, ((x + y) & 1) == 0 ? QColor{255, 0, 0} : QColor{0, 0, 255});
        }
    }
    auto window = makeWindow();
    useQtStageOnly(*window);
    window->startAnnotation(captured, QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1080}, selection);
    settleStagePaints(*window);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());

    const std::array boxes{GyanisScribe::Core::RedactionRequest{.logicalRect = QRect{10, 10, 40, 40}, .mosaicBlockSize = 8}};
    ASSERT_TRUE(engine().addRedactions(boxes, ToolKind::Mosaic).has_value());
    settleStagePaints(*window);
    ASSERT_EQ(engine().selections().size(), 1U);
    EXPECT_EQ(engine().selections().front().tool, ToolKind::Mosaic);
    ASSERT_TRUE(engine().selectionBounds().has_value());
    EXPECT_EQ(*engine().selectionBounds(), QRect(10, 10, 40, 40));

    const auto purpleAt = [](const QColor &color) { return color.red() > 100 && color.blue() > 100 && color.green() < 80; };
    const auto pureAt   = [](const QColor &color) { return (color.red() > 200 && color.blue() < 60) || (color.blue() > 200 && color.red() < 60); };
    ASSERT_TRUE(purpleAt(view->grab().toImage().pixelColor(114, 122))) << "换选框前马赛克就没盖住敏感块：" << view->grab().toImage().pixelColor(114, 122).name().toStdString();

    dragOnView(*view, QPoint{260, 180}, QPoint{210, 180});
    settleStagePaints(*window);
    ASSERT_EQ(view->stageSelectionForTesting(), QRect(50, 100, 200, 100));
    EXPECT_EQ(engine().selections().size(), 1U) << "拖选框换底图把打码的选中态清了";
    ASSERT_TRUE(engine().selectionBounds().has_value());
    EXPECT_EQ(*engine().selectionBounds(), QRect(60, 10, 40, 40)) << "选中框没有跟着画布坐标一起平移";
    QImage viewImage = view->grab().toImage();
    EXPECT_TRUE(purpleAt(viewImage.pixelColor(114, 122))) << "换底图后马赛克离开了原屏敏感内容：" << viewImage.pixelColor(114, 122).name().toStdString();

    ASSERT_TRUE(engine().undo().has_value());
    settleStagePaints(*window);
    viewImage = view->grab().toImage();
    EXPECT_TRUE(pureAt(viewImage.pixelColor(114, 122)))
        << "撤销没有收走换底图前落的遮罩，或撤销命令仍记着旧画布坐标：" << viewImage.pixelColor(114, 122).name().toStdString();
    ASSERT_TRUE(engine().redo().has_value());
    settleStagePaints(*window);
    viewImage = view->grab().toImage();
    EXPECT_TRUE(purpleAt(viewImage.pixelColor(114, 122)))
        << "重做把遮罩放回了旧画布坐标，没钉在新底图的同一块原图内容上：" << viewImage.pixelColor(114, 122).name().toStdString();

    const GyanisScribe::Core::AnnotationSelection redaction{ToolKind::Mosaic, 0};
    ASSERT_TRUE(engine().select(redaction).has_value());
    ASSERT_TRUE(engine().moveSelectionBy(QPoint{8, 0}).has_value());
    settleStagePaints(*window);
    ASSERT_TRUE(engine().selectionBounds().has_value());
    EXPECT_EQ(*engine().selectionBounds(), QRect(68, 10, 40, 40));
    viewImage = view->grab().toImage();
    EXPECT_TRUE(pureAt(viewImage.pixelColor(114, 122))) << "换底图后遮罩挪不动，或挪完没露出下面原来的像素";
    EXPECT_TRUE(purpleAt(viewImage.pixelColor(122, 126))) << "挪完遮罩没有在新位置重新打码";

    ASSERT_TRUE(engine().removeSelection().has_value());
    settleStagePaints(*window);
    viewImage = view->grab().toImage();
    EXPECT_TRUE(pureAt(viewImage.pixelColor(122, 126))) << "换底图后选中的遮罩删不掉";
}

/**
 * @brief 拖选框换底图后，红色矩形仍钉在原屏位；撤销重做与重新选中后的移动、删除都还可用
 */
TEST_F(AnnotationWindowFixture, SelectionMoveKeepsDrawnAnnotationEditableThroughHistory)
{
    auto window = makeFrozenWindowWithShapeAtCanvas(QPoint{10, 10});
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().select(GyanisScribe::Core::AnnotationSelection{ToolKind::Rectangle, 0}).has_value());
    ASSERT_TRUE(engine().selectionBounds().has_value());
    const QRect boundsBefore = *engine().selectionBounds();
    settleStagePaints(*window);
    const QPoint redBefore = firstRedPixel(view->grab().toImage());
    ASSERT_GE(redBefore.x(), 0);

    dragOnView(*view, QPoint{260, 180}, QPoint{210, 180});
    settleStagePaints(*window);
    ASSERT_EQ(view->stageSelectionForTesting(), QRect(50, 100, 200, 100));
    ASSERT_EQ(engine().selections().size(), 1U) << "拖选框换底图把选中项清了";
    ASSERT_TRUE(engine().selectionBounds().has_value());
    EXPECT_EQ(*engine().selectionBounds(), boundsBefore.translated(QPoint{50, 0}));
    QPoint redAfter = firstRedPixel(view->grab().toImage());
    ASSERT_GE(redAfter.x(), 0) << "换底图后矩形不见了";
    EXPECT_LE(std::abs(redAfter.x() - redBefore.x()), 1) << "矩形跟着新画布原点跑了，离开了原屏位";
    EXPECT_LE(std::abs(redAfter.y() - redBefore.y()), 1) << "矩形跟着新画布原点跑了，离开了原屏位";

    ASSERT_TRUE(engine().undo().has_value());
    settleStagePaints(*window);
    EXPECT_EQ(firstRedPixel(view->grab().toImage()), QPoint(-1, -1)) << "撤销没有收走换底图前的矩形";
    ASSERT_TRUE(engine().redo().has_value());
    settleStagePaints(*window);
    ASSERT_GE(firstRedPixel(view->grab().toImage()).x(), 0) << "重做后矩形没回来";
    ASSERT_TRUE(engine().select(GyanisScribe::Core::AnnotationSelection{ToolKind::Rectangle, 0}).has_value());
    settleStagePaints(*window);
    redAfter = firstRedPixel(view->grab().toImage());
    EXPECT_LE(std::abs(redAfter.x() - redBefore.x()), 1) << "重做把矩形放回了旧画布坐标";
    EXPECT_LE(std::abs(redAfter.y() - redBefore.y()), 1) << "重做把矩形放回了旧画布坐标";

    ASSERT_TRUE(engine().moveSelectionBy(QPoint{10, 0}).has_value());
    ASSERT_TRUE(engine().selectionBounds().has_value());
    EXPECT_EQ(*engine().selectionBounds(), boundsBefore.translated(QPoint{60, 0}));
    ASSERT_TRUE(engine().removeSelection().has_value());
    settleStagePaints(*window);
    EXPECT_EQ(firstRedPixel(view->grab().toImage()), QPoint(-1, -1)) << "换底图后选中的矩形删不掉";
    ASSERT_TRUE(engine().undo().has_value());
    settleStagePaints(*window);
    ASSERT_GE(firstRedPixel(view->grab().toImage()).x(), 0) << "撤销删除没有把挪过的矩形送回来";
    ASSERT_TRUE(engine().select(GyanisScribe::Core::AnnotationSelection{ToolKind::Rectangle, 0}).has_value());
    ASSERT_TRUE(engine().selectionBounds().has_value());
    EXPECT_EQ(*engine().selectionBounds(), boundsBefore.translated(QPoint{60, 0})) << "撤销删除后矩形回错了画布位置";
}

/**
 * @brief 刷新截图（F5）换掉底图后，已加的马赛克仍按同一画布坐标盖住新底图的对应位置，选中与撤销重做都还在
 * @details 刷新时画布整体换新但坐标原点不动：探针位置不变，变的是底图内容（红蓝棋盘换成深浅绿棋盘）。
 */
TEST_F(AnnotationWindowFixture, RefreshCaptureKeepsMosaicAnchoredSelectedAndUndoable)
{
    const QRect selection{100, 100, 200, 100};
    CapturedImage captured = makeFrozenCanvas(QSize{1920, 1080}, selection);
    for (int y = 110; y < 150; ++y)
    {
        for (int x = 110; x < 150; ++x)
        {
            captured.frozenScreen->image.setPixelColor(x, y, ((x + y) & 1) == 0 ? QColor{255, 0, 0} : QColor{0, 0, 255});
        }
    }
    auto window = makeWindow();
    useQtStageOnly(*window);
    window->startAnnotation(captured, QRect{0, 0, 1920, 1080}, QRect{0, 0, 1920, 1080}, selection);
    settleStagePaints(*window);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    const std::array boxes{GyanisScribe::Core::RedactionRequest{.logicalRect = QRect{10, 10, 40, 40}, .mosaicBlockSize = 8}};
    ASSERT_TRUE(engine().addRedactions(boxes, ToolKind::Mosaic).has_value());
    settleStagePaints(*window);
    const auto purpleAt = [](const QColor &color) { return color.red() > 100 && color.blue() > 100 && color.green() < 80; };
    ASSERT_TRUE(purpleAt(view->grab().toImage().pixelColor(122, 126))) << "刷新截图前马赛克就没盖住敏感块";

    // 与 CaptureCoordinator::refreshLastCapture 同序：先换画布（新一帧由冻结屏按当前选区裁出），再换整屏冻屏
    CapturedImage fresh = makeFrozenCanvas(QSize{1920, 1080}, selection, QColor{0, 100, 0});
    for (int y = 110; y < 150; ++y)
    {
        for (int x = 110; x < 150; ++x)
        {
            fresh.frozenScreen->image.setPixelColor(x, y, ((x + y) & 1) == 0 ? QColor{0, 230, 0} : QColor{0, 90, 0});
        }
    }
    fresh.image = fresh.frozenScreen->image.copy(selection);
    fresh.image.setDevicePixelRatio(1.0);
    fresh.logicalSize = selection.size();
    window->refreshCapture(fresh);
    window->refreshFrozenScreen(*fresh.frozenScreen);
    settleStagePaints(*window);
    ASSERT_EQ(engine().selections().size(), 1U) << "刷新截图把打码的选中态清了";
    ASSERT_TRUE(engine().selectionBounds().has_value());
    EXPECT_EQ(*engine().selectionBounds(), QRect(10, 10, 40, 40));

    const auto meanGreenAt = [](const QColor &color) { return color.red() < 30 && color.blue() < 30 && color.green() >= 140 && color.green() <= 180; };
    const auto rawGreenAt  = [](const QColor &color) {
        return color.red() < 30 && color.blue() < 30 && (color.green() > 200 || (color.green() > 60 && color.green() < 120));
    };
    QImage viewImage = view->grab().toImage();
    EXPECT_TRUE(meanGreenAt(viewImage.pixelColor(122, 126)))
        << "刷新后的马赛克没有盖在新底图同一画布位置上，或还贴的是旧底图：" << viewImage.pixelColor(122, 126).name().toStdString();
    const QImage exported = engine().exportImage();
    EXPECT_TRUE(meanGreenAt(exported.pixelColor(22, 26))) << "导出没有把马赛克烘进新底图";
    EXPECT_TRUE(rawGreenAt(engine().canvas().image.pixelColor(22, 26))) << "导出改动了画布源图，打码不是活图层了";

    ASSERT_TRUE(engine().undo().has_value());
    settleStagePaints(*window);
    viewImage = view->grab().toImage();
    EXPECT_TRUE(rawGreenAt(viewImage.pixelColor(122, 126))) << "刷新截图后撤销不再收走马赛克：" << viewImage.pixelColor(122, 126).name().toStdString();
    ASSERT_TRUE(engine().redo().has_value());
    settleStagePaints(*window);
    viewImage = view->grab().toImage();
    EXPECT_TRUE(meanGreenAt(viewImage.pixelColor(122, 126))) << "刷新截图后重做没有把遮罩放回原位";

    ASSERT_TRUE(engine().select(GyanisScribe::Core::AnnotationSelection{ToolKind::Mosaic, 0}).has_value());
    ASSERT_TRUE(engine().removeSelection().has_value());
    settleStagePaints(*window);
    viewImage = view->grab().toImage();
    EXPECT_TRUE(rawGreenAt(viewImage.pixelColor(122, 126))) << "刷新截图后选中的马赛克删不掉";
}

#ifdef Q_OS_WIN
TEST_F(AnnotationWindowFixture, LayeredBorderWindowIsLayeredClickThroughAndOwned)
{
    QWidget owner;
    // 无边框保证属主没有标题栏偏移；具体原点由下面读到的原生矩形决定，不依赖 DPI 缩放
    owner.setWindowFlags(Qt::FramelessWindowHint);
    owner.setGeometry(80, 60, 400, 300);
    owner.show();
    QApplication::processEvents();
    RECT ownerRect{};
    ASSERT_TRUE(GetWindowRect(reinterpret_cast<HWND>(owner.winId()), &ownerRect));

    GyanisScribe::Platform::Windows::LayeredBorderWindow window{static_cast<quintptr>(owner.winId())};
    ASSERT_TRUE(window.isValid());
    QImage pixels(120, 80, QImage::Format_ARGB32_Premultiplied);
    pixels.fill(QColor(0, 0, 0, 0));
    // 属主内坐标 100,100 + 属主屏幕原点 = 屏幕上 ownerRect.left+100, ownerRect.top+100
    ASSERT_TRUE(window.setContent(pixels, QRect{100, 100, 120, 80}));
    window.show();

    const HWND hwnd = reinterpret_cast<HWND>(window.handleForTesting());
    ASSERT_NE(hwnd, nullptr);
    EXPECT_EQ(GetWindow(hwnd, GW_OWNER), reinterpret_cast<HWND>(owner.winId()));
    const auto style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    EXPECT_TRUE((style & WS_EX_LAYERED) != 0);
    EXPECT_TRUE((style & WS_EX_TRANSPARENT) != 0);
    EXPECT_TRUE((style & WS_EX_NOACTIVATE) != 0);
    EXPECT_TRUE((style & WS_EX_TOOLWINDOW) != 0);
    RECT rect{};
    ASSERT_TRUE(GetWindowRect(hwnd, &rect));
    EXPECT_EQ(rect.left, ownerRect.left + 100);
    EXPECT_EQ(rect.top, ownerRect.top + 100);
    EXPECT_EQ(rect.right, ownerRect.left + 100 + 120);
    EXPECT_EQ(rect.bottom, ownerRect.top + 100 + 80);

    // 同尺寸移动也必须走 UpdateLayeredWindow，而不是只挪 HWND：分层窗只挪窗口时，
    // DWM/MPO 可能把旧表面多留几帧，屏幕上就是边框拖影。
    ASSERT_TRUE(window.moveTo(QRect{140, 130, 120, 80}));
    ASSERT_TRUE(GetWindowRect(hwnd, &rect));
    EXPECT_EQ(rect.left, ownerRect.left + 140);
    EXPECT_EQ(rect.top, ownerRect.top + 130);
    EXPECT_EQ(rect.right, ownerRect.left + 140 + 120);
    EXPECT_EQ(rect.bottom, ownerRect.top + 130 + 80);
    window.hide();
}

/**
 * @brief 钉住 GPU stage 顶层窗的身份：tool window、不激活、置顶，且设备/交换链建得起来
 * @details 本任务只建窗与设备，不画 stage；机器没有可用 GPU 或系统拒绝建窗时跳过并记录原因。
 */
TEST_F(AnnotationWindowFixture, GpuStageWindowCreatesTopmostToolWindow)
{
    GyanisScribe::Platform::Windows::GpuStageWindow gpu;
    if (!gpu.create(QRect{0, 0, 640, 480}, 1.0))
    {
        GTEST_SKIP() << "GPU window unavailable";
    }
    ASSERT_NE(gpu.handleForTesting(), nullptr);
    const LONG_PTR exStyle = GetWindowLongPtrW(gpu.handleForTesting(), GWL_EXSTYLE);
    EXPECT_NE(exStyle & WS_EX_TOOLWINDOW, 0) << "缺少 WS_EX_TOOLWINDOW";
    EXPECT_NE(exStyle & WS_EX_NOACTIVATE, 0) << "缺少 WS_EX_NOACTIVATE";
    EXPECT_NE(exStyle & WS_EX_TOPMOST, 0) << "缺少 WS_EX_TOPMOST";
    gpu.destroy();
}

/**
 * @brief 钉住一帧 GPU stage：冻屏铺满、选区外压暗、accent 边框落在选区边界
 * @details mask 用不透明黑，屏幕抓图后可直接比像素；屏幕抓图或建窗不可用时跳过并记录原因。
 */
TEST_F(AnnotationWindowFixture, GpuStageWindowPaintsFrozenDimAndSelection)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "screen unavailable";
    }
    const QRect                                     windowRect{0, 0, 640, 480};
    GyanisScribe::Platform::Windows::GpuStageWindow gpu;
    if (!gpu.create(windowRect, 1.0))
    {
        GTEST_SKIP() << "GPU window unavailable";
    }
    ASSERT_TRUE(gpu.show());

    const QColor                                   frozenColor{200, 60, 40};
    const QColor                                   maskColor{0, 0, 0, 255};
    const QColor                                   accentColor{0, 90, 220};
    GyanisScribe::Platform::Windows::GpuStageFrame frame;
    frame.frozen = QImage{QSize{windowRect.width(), windowRect.height()}, QImage::Format_ARGB32_Premultiplied};
    frame.frozen.fill(frozenColor);
    frame.selection     = QRect{100, 100, 200, 100};
    frame.dim           = frame.selection;
    frame.maskColor     = maskColor;
    frame.accentColor   = accentColor;
    frame.gripFillColor = QColor{235, 235, 235};

    const auto grabWindow = [screen, &windowRect]()
    {
        QApplication::processEvents();
        QTest::qWait(60);
        return screen->grabWindow(0, windowRect.x(), windowRect.y(), windowRect.width(), windowRect.height()).toImage();
    };
    const auto probe = [&windowRect](const QImage &shot, const QPoint &logicalPoint)
    {
        const qreal scale = static_cast<qreal>(shot.width()) / static_cast<qreal>(windowRect.width());
        return shot.pixelColor(qBound(0, qRound(logicalPoint.x() * scale), shot.width() - 1), qBound(0, qRound(logicalPoint.y() * scale), shot.height() - 1));
    };

    ASSERT_TRUE(gpu.setFrame(frame)) << "setFrame 拒绝了合法帧";
    QImage shot = grabWindow();
    if (shot.isNull() || probe(shot, QPoint{150, 150}) != frozenColor)
    {
        // 首帧可能和 DWM 合帧赛跑：再等一拍重抓一次，断言不放松
        shot = grabWindow();
    }
    if (shot.isNull())
    {
        static_cast<void>(gpu.hide());
        GTEST_SKIP() << "屏幕抓图不可用";
    }

    EXPECT_EQ(probe(shot, QPoint{150, 150}), frozenColor) << "选区内应看到冻屏";
    EXPECT_EQ(probe(shot, QPoint{40, 40}), maskColor) << "选区外应压暗";
    EXPECT_EQ(probe(shot, QPoint{600, 400}), maskColor) << "选区外应压暗";
    EXPECT_EQ(probe(shot, QPoint{100, 130}), accentColor) << "左边框应为 accent";
    EXPECT_EQ(probe(shot, QPoint{150, 100}), accentColor) << "上边框应为 accent";
    // 与 Qt 的 QRect 闭区间一致：边框落在 x+w-1 / y+h-1，x+w / y+h 已在选区外
    EXPECT_EQ(probe(shot, QPoint{299, 120}), accentColor) << "右边框应在 x+w-1";
    EXPECT_EQ(probe(shot, QPoint{300, 120}), maskColor) << "x+w 已在选区外";
    EXPECT_EQ(probe(shot, QPoint{150, 199}), accentColor) << "下边框应在 y+h-1";
    EXPECT_EQ(probe(shot, QPoint{150, 200}), maskColor) << "y+h 已在选区外";

    // 整窗选框：贴视图左/上沿的线往里让 1px，右/下沿仍取闭区间
    frame.selection = QRect{0, 0, windowRect.width(), windowRect.height()};
    frame.dim       = frame.selection;
    ASSERT_TRUE(gpu.setFrame(frame)) << "整窗选框 setFrame 失败";
    shot = grabWindow();
    if (shot.isNull() || probe(shot, QPoint{1, 50}) != accentColor)
    {
        shot = grabWindow();
    }
    if (shot.isNull())
    {
        static_cast<void>(gpu.hide());
        GTEST_SKIP() << "屏幕抓图不可用";
    }
    EXPECT_EQ(probe(shot, QPoint{1, 50}), accentColor) << "左边框应内让 1px";
    EXPECT_EQ(probe(shot, QPoint{50, 1}), accentColor) << "上边框应内让 1px";
    EXPECT_EQ(probe(shot, QPoint{windowRect.width() - 2, 50}), accentColor) << "右边框应在 x+w-1";
    EXPECT_EQ(probe(shot, QPoint{100, windowRect.height() - 2}), accentColor) << "下边框应在 y+h-1";
    static_cast<void>(gpu.hide());
    gpu.destroy();
}

/**
 * @brief 钉住八个抓点：开关打开时角与边中点都是 gripFill，关掉后原位回到压暗色
 */
TEST_F(AnnotationWindowFixture, GpuStageWindowPaintsGrips)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "screen unavailable";
    }
    const QRect                                     windowRect{0, 0, 640, 480};
    GyanisScribe::Platform::Windows::GpuStageWindow gpu;
    if (!gpu.create(windowRect, 1.0))
    {
        GTEST_SKIP() << "GPU window unavailable";
    }
    ASSERT_TRUE(gpu.show());

    const QColor                                   maskColor{0, 0, 0, 255};
    const QColor                                   accentColor{0, 90, 220};
    const QColor                                   gripFillColor{240, 230, 80};
    GyanisScribe::Platform::Windows::GpuStageFrame frame;
    frame.frozen = QImage{QSize{windowRect.width(), windowRect.height()}, QImage::Format_ARGB32_Premultiplied};
    frame.frozen.fill(QColor{30, 110, 70});
    frame.selection     = QRect{100, 100, 200, 100};
    frame.dim           = frame.selection;
    frame.maskColor     = maskColor;
    frame.accentColor   = accentColor;
    frame.gripFillColor = gripFillColor;

    const auto grabWindow = [screen, &windowRect]()
    {
        QApplication::processEvents();
        QTest::qWait(60);
        return screen->grabWindow(0, windowRect.x(), windowRect.y(), windowRect.width(), windowRect.height()).toImage();
    };
    const auto probe = [&windowRect](const QImage &shot, const QPoint &logicalPoint)
    {
        const qreal scale = static_cast<qreal>(shot.width()) / static_cast<qreal>(windowRect.width());
        return shot.pixelColor(qBound(0, qRound(logicalPoint.x() * scale), shot.width() - 1), qBound(0, qRound(logicalPoint.y() * scale), shot.height() - 1));
    };

    frame.gripsVisible = true;
    ASSERT_TRUE(gpu.setFrame(frame));
    QImage shot = grabWindow();
    if (shot.isNull() || probe(shot, QPoint{300, 100}) != gripFillColor)
    {
        shot = grabWindow();
    }
    if (shot.isNull())
    {
        static_cast<void>(gpu.hide());
        GTEST_SKIP() << "屏幕抓图不可用";
    }

    // 八个抓点中心（四角 + 四边中点）：中心必须是实心 gripFill，1px 描边只压最外一圈
    const QPoint gripCenters[] = {QPoint{100, 100}, QPoint{200, 100}, QPoint{300, 100}, QPoint{300, 150}, QPoint{300, 200}, QPoint{200, 200}, QPoint{100, 200}, QPoint{100, 150}};
    for (const QPoint &center: gripCenters)
    {
        EXPECT_EQ(probe(shot, center), gripFillColor) << "抓点中心不是 gripFill: " << center.x() << "," << center.y();
    }
    // 抓点方块也是 8px 闭区间：右/下沿不再多盖 1px（旧实现会落到 303/203）
    EXPECT_EQ(probe(shot, QPoint{303, 150}), maskColor) << "右中抓点右沿多画了 1px";
    EXPECT_EQ(probe(shot, QPoint{203, 200}), maskColor) << "下中抓点下沿多画了 1px";

    frame.gripsVisible = false;
    ASSERT_TRUE(gpu.setFrame(frame));
    // 右上抓点原先伸到选框外的那一点，关掉后应回到压暗色
    shot = grabWindow();
    if (shot.isNull() || probe(shot, QPoint{302, 98}) == accentColor)
    {
        shot = grabWindow();
    }
    if (shot.isNull())
    {
        static_cast<void>(gpu.hide());
        GTEST_SKIP() << "屏幕抓图不可用";
    }
    EXPECT_EQ(probe(shot, QPoint{302, 98}), maskColor) << "gripsVisible=false 仍画了抓点";
    static_cast<void>(gpu.hide());
    gpu.destroy();
}

/**
 * @brief 非 (0,0) 窗口原点：dim 是窗口局部坐标，不能拿全局屏幕矩形去裁
 * @details 旧实现拿 logicalRect（屏幕矩形）与局部 dim 求交，非零原点时洞被裁空、整窗压暗。
 */
TEST_F(AnnotationWindowFixture, GpuStageWindowPaintsLocalDimAtNonZeroOrigin)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "screen unavailable";
    }
    const QRect windowRect{100, 50, 320, 200};
    if (!screen->geometry().contains(windowRect))
    {
        GTEST_SKIP() << "window origin unavailable";
    }
    GyanisScribe::Platform::Windows::GpuStageWindow gpu;
    if (!gpu.create(windowRect, 1.0))
    {
        GTEST_SKIP() << "GPU window unavailable";
    }
    ASSERT_TRUE(gpu.show());

    const QColor                                   frozenColor{40, 120, 200};
    const QColor                                   maskColor{0, 0, 0, 255};
    GyanisScribe::Platform::Windows::GpuStageFrame frame;
    frame.frozen = QImage{QSize{windowRect.width(), windowRect.height()}, QImage::Format_ARGB32_Premultiplied};
    frame.frozen.fill(frozenColor);
    frame.dim       = QRect{10, 10, 50, 50};
    frame.maskColor = maskColor;

    const auto grabWindow = [screen, &windowRect]()
    {
        QApplication::processEvents();
        QTest::qWait(60);
        return screen->grabWindow(0, windowRect.x(), windowRect.y(), windowRect.width(), windowRect.height()).toImage();
    };
    const auto probe = [&windowRect](const QImage &shot, const QPoint &logicalPoint)
    {
        const qreal scale = static_cast<qreal>(shot.width()) / static_cast<qreal>(windowRect.width());
        return shot.pixelColor(qBound(0, qRound(logicalPoint.x() * scale), shot.width() - 1), qBound(0, qRound(logicalPoint.y() * scale), shot.height() - 1));
    };

    ASSERT_TRUE(gpu.setFrame(frame));
    QImage shot = grabWindow();
    if (shot.isNull() || probe(shot, QPoint{20, 20}) != frozenColor)
    {
        shot = grabWindow();
    }
    if (shot.isNull())
    {
        static_cast<void>(gpu.hide());
        GTEST_SKIP() << "屏幕抓图不可用";
    }
    EXPECT_EQ(probe(shot, QPoint{20, 20}), frozenColor) << "局部 dim 洞内应看到冻屏";
    EXPECT_EQ(probe(shot, QPoint{150, 150}), maskColor) << "洞外应压暗";
    static_cast<void>(gpu.hide());
    gpu.destroy();
}

namespace
{
    /// @brief 主屏可用区里切一块给 B 拓扑用例：留边避开任务栏和屏幕边沿
    [[nodiscard]] QRect gpuStageTestRect(QScreen &screen)
    {
        const QRect available = screen.availableGeometry();
        const int   width     = qMin(640, available.width() - 80);
        const int   height    = qMin(480, available.height() - 80);
        if (width < 400 || height < 240)
        {
            return {};
        }
        return QRect{available.topLeft() + QPoint{40, 40}, QSize{width, height}};
    }

    /// @brief 桌面上抓一块：DWM 合成有延迟，先等一拍；抓空再等一拍重试一次（判据不放松）
    [[nodiscard]] QImage grabGpuStageRect(QScreen &screen, const QRect &rect)
    {
        QApplication::processEvents();
        QTest::qWait(80);
        QImage shot = screen.grabWindow(0, rect.x(), rect.y(), rect.width(), rect.height()).toImage();
        if (shot.isNull())
        {
            QApplication::processEvents();
            QTest::qWait(120);
            shot = screen.grabWindow(0, rect.x(), rect.y(), rect.width(), rect.height()).toImage();
        }
        return shot;
    }

    /// @brief 逻辑点对应的抓图像素；抓图按屏幕倍比放大，这里按宽度比例换算
    [[nodiscard]] QColor gpuStageShotPixel(const QImage &shot, const QRect &rect, const QPoint &logicalPoint)
    {
        if (shot.isNull() || rect.isEmpty())
        {
            return {};
        }
        const qreal scale = static_cast<qreal>(shot.width()) / static_cast<qreal>(rect.width());
        return shot.pixelColor(qBound(0, qRound(logicalPoint.x() * scale), shot.width() - 1), qBound(0, qRound(logicalPoint.y() * scale), shot.height() - 1));
    }

    /// @brief alpha 1 的透明底会把下层颜色压暗不足 1/255，比色留几个数的容差
    [[nodiscard]] bool gpuStageColorNear(const QColor &actual, const QColor &expected, const int tolerance = 8)
    {
        return actual.isValid() && qAbs(actual.red() - expected.red()) <= tolerance && qAbs(actual.green() - expected.green()) <= tolerance &&
               qAbs(actual.blue() - expected.blue()) <= tolerance;
    }

    [[nodiscard]] HWND gpuStageWindowFromGlobal(const QPoint &globalPoint)
    {
        const POINT nativePoint{globalPoint.x(), globalPoint.y()};
        return WindowFromPoint(nativePoint);
    }

    /// @brief 与 putFrame 同解：冻屏是物理像素，DPR 只给标注图换算用
    [[nodiscard]] GyanisScribe::Platform::Windows::GpuStageFrame solidGpuFrame(const QRect &logicalRect, const QColor &color, const qreal dpr)
    {
        const QSize physical{qMax(1, qRound(logicalRect.width() * dpr)), qMax(1, qRound(logicalRect.height() * dpr))};
        GyanisScribe::Platform::Windows::GpuStageFrame frame;
        frame.frozen = QImage{physical, QImage::Format_ARGB32_Premultiplied};
        frame.frozen.setDevicePixelRatio(dpr);
        frame.frozen.fill(color);
        return frame;
    }

    /// @brief B 拓扑的公用布景：透明标注窗 + 一个不透明 Qt 控件 + alpha 1 的视图底
    struct GpuStageScene
    {
        GyanisScribe::Gui::AnnotationView *view   = nullptr;
        QTextEdit                         *editor = nullptr;
    };

    [[nodiscard]] GpuStageScene dressGpuStageScene(AnnotationWindow &window, const QRect &rect)
    {
        GpuStageScene scene;
        scene.view = window.findChild<GyanisScribe::Gui::AnnotationView *>();
        if (scene.view == nullptr)
        {
            return scene;
        }
        window.setGeometry(rect);
        scene.view->setGpuStageActive(true);

        scene.editor = new QTextEdit{&window};
        scene.editor->setObjectName(QStringLiteral("gpuStageControlProbe"));
        scene.editor->setGeometry(QRect{QPoint{24, 24}, QSize{320, 80}});
        scene.editor->setPlainText(QStringLiteral("QT CONTROL ABOVE GPU"));
        scene.editor->setStyleSheet(QStringLiteral("QTextEdit{background:#ffffff;color:#000000;}"));
        scene.editor->show();
        scene.editor->raise();
        return scene;
    }

    /// @brief 读当前显示亲和性；读不到或与期望不符都返回 false
    [[nodiscard]] bool gpuStageHasAffinity(const HWND window, const DWORD expected)
    {
        DWORD affinity = 0;
        return window != nullptr && GetWindowDisplayAffinity(window, &affinity) != 0 && affinity == expected;
    }

    /// @brief 记下生产态亲和性，临时放开捕获；恢复时必须回到记下的那个值，而不是写死一个
    [[nodiscard]] bool gpuStageBeginCapture(const HWND window, DWORD &previousAffinity)
    {
        previousAffinity = 0;
        return window != nullptr && GetWindowDisplayAffinity(window, &previousAffinity) != 0 && SetWindowDisplayAffinity(window, WDA_NONE) != 0;
    }

    [[nodiscard]] bool gpuStageEndCapture(const HWND window, const DWORD previousAffinity)
    {
        return window != nullptr && SetWindowDisplayAffinity(window, previousAffinity) != 0;
    }

    /// @brief 冻屏被 120/255 的黑遮罩压暗后的颜色：GPU 与 Qt 两条路径都该得到这个值
    [[nodiscard]] QColor gpuStageDimmed(const QColor &frozen)
    {
        const qreal keep = (255 - GyanisScribe::Gui::kCaptureMaskColor.alpha()) / 255.0;
        return QColor{qRound(frozen.red() * keep), qRound(frozen.green() * keep), qRound(frozen.blue() * keep)};
    }
}

/**
 * @brief B 拓扑打底：透明 Qt 标注窗盖在 GPU 阶段层上，控件不透明、alpha 1 的底不抢鼠标
 * @details 抓屏看到的必须是「GPU 颜色 + Qt 控件」，命中测试在透明区与控件上都落回标注窗。
 *          显示亲和性先钉住 prepare 的捕获排除，再临时放开——桌面抓图同样跳过被排除的窗，
 *          不放开就拍不到合成结果；这里验的是 z 序与 alpha，不是排除本身。
 */
TEST_F(AnnotationWindowFixture, TransparentAnnotationWindowKeepsQtControlsAboveGpu)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect stageRect = gpuStageTestRect(*screen);
    if (stageRect.isEmpty())
    {
        GTEST_SKIP() << "屏幕太小，放不下 B 拓扑用例";
    }

    auto window = makeWindow();
    ASSERT_NE(window, nullptr);
    GpuStageScene scene = dressGpuStageScene(*window, stageRect);
    ASSERT_NE(scene.view, nullptr);
    ASSERT_NE(scene.editor, nullptr);
    EXPECT_TRUE(window->testAttribute(Qt::WA_TranslucentBackground)) << "标注窗应为透明背景，GPU 层才透得上来";
    EXPECT_TRUE(window->testAttribute(Qt::WA_NoSystemBackground));
    EXPECT_TRUE(scene.view->gpuStageActiveForTesting());

    window->show();
    window->raise();
    QApplication::processEvents();
    QTest::qWait(100);

    GyanisScribe::Gui::StageGpuPresenter presenter;
    ASSERT_TRUE(presenter.prepare(stageRect, screen->devicePixelRatio(), *window)) << "GPU 阶段层 prepare 失败";
    EXPECT_TRUE(presenter.isActive());
    const HWND gpuHwnd = presenter.windowHandleForTesting();
    ASSERT_NE(gpuHwnd, nullptr);

    DWORD affinity = 0;
    if (GetWindowDisplayAffinity(gpuHwnd, &affinity) != 0)
    {
        EXPECT_EQ(affinity, static_cast<DWORD>(WDA_EXCLUDEFROMCAPTURE)) << "prepare 应把 GPU 层排除出捕获";
    }
    ASSERT_TRUE(SetWindowDisplayAffinity(gpuHwnd, WDA_NONE) != 0) << "临时放开捕获排除失败";

    const QColor gpuColor{20, 170, 80};
    ASSERT_TRUE(presenter.updateFrame(solidGpuFrame(stageRect, gpuColor, screen->devicePixelRatio())));
    ASSERT_TRUE(presenter.show());
    QApplication::processEvents();
    QTest::qWait(120);

    const QPoint gpuPoint{stageRect.width() * 3 / 4, stageRect.height() * 3 / 4};
    const QPoint editorPoint   = scene.editor->geometry().center() + QPoint{120, 30};
    QImage       shot          = grabGpuStageRect(*screen, stageRect);
    if (shot.isNull() || !gpuStageColorNear(gpuStageShotPixel(shot, stageRect, gpuPoint), gpuColor))
    {
        shot = grabGpuStageRect(*screen, stageRect);
    }
    if (shot.isNull())
    {
        presenter.release();
        GTEST_SKIP() << "屏幕抓图不可用";
    }
    const QColor gpuPixel = gpuStageShotPixel(shot, stageRect, gpuPoint);
    EXPECT_TRUE(gpuStageColorNear(gpuPixel, gpuColor)) << "透明区应透出 GPU 阶段层，实际 " << gpuPixel.name().toStdString();
    const QColor editorPixel = gpuStageShotPixel(shot, stageRect, editorPoint);
    EXPECT_TRUE(gpuStageColorNear(editorPixel, QColor{255, 255, 255})) << "Qt 控件应盖在 GPU 层之上，实际 " << editorPixel.name().toStdString();

    const HWND annotationHwnd = reinterpret_cast<HWND>(window->winId());
    ASSERT_NE(annotationHwnd, nullptr);
    EXPECT_EQ(gpuStageWindowFromGlobal(window->mapToGlobal(gpuPoint)), annotationHwnd) << "alpha 1 的透明区应命中标注窗";
    EXPECT_EQ(gpuStageWindowFromGlobal(scene.editor->mapToGlobal(QPoint{160, 70})), annotationHwnd) << "Qt 控件区域也应命中标注窗";

    presenter.release();
    window->hide();
}

/**
 * @brief B 拓扑的 z 序重钉：GPU 先露脸，标注窗再 show/激活，Qt 控件仍得在上面
 * @details 断言三件事：Show/激活后 GPU 在标注窗正下方；阶段层自己再 show 一次也会立刻压回；
 *          外部把它抬起来后，标注窗改尺寸触发过滤器 Resize 分支同样能压回。像素与命中测试收尾。
 */
TEST_F(AnnotationWindowFixture, GpuStageRestacksBelowAnnotationOnShow)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect stageRect = gpuStageTestRect(*screen);
    if (stageRect.isEmpty())
    {
        GTEST_SKIP() << "屏幕太小，放不下 B 拓扑用例";
    }

    auto window = makeWindow();
    ASSERT_NE(window, nullptr);
    GpuStageScene scene = dressGpuStageScene(*window, stageRect);
    ASSERT_NE(scene.view, nullptr);
    ASSERT_NE(scene.editor, nullptr);

    GyanisScribe::Gui::StageGpuPresenter presenter;
    ASSERT_TRUE(presenter.prepare(stageRect, screen->devicePixelRatio(), *window)) << "GPU 阶段层 prepare 失败";
    const HWND gpuHwnd = presenter.windowHandleForTesting();
    ASSERT_NE(gpuHwnd, nullptr);
    ASSERT_TRUE(SetWindowDisplayAffinity(gpuHwnd, WDA_NONE) != 0) << "临时放开捕获排除失败";

    const QColor gpuColor{20, 170, 80};
    ASSERT_TRUE(presenter.updateFrame(solidGpuFrame(stageRect, gpuColor, screen->devicePixelRatio())));
    ASSERT_TRUE(presenter.show()) << "GPU 层应先于标注窗露脸";

    window->show();
    window->raise();
    window->activateWindow();
    QApplication::processEvents();
    QTest::qWait(150);

    const HWND annotationHwnd = reinterpret_cast<HWND>(window->winId());
    ASSERT_NE(annotationHwnd, nullptr);
    // GW_HWNDPREV 是 z 序上更靠上的那一扇：GPU 的上一扇必须是标注窗
    EXPECT_EQ(GetWindow(gpuHwnd, GW_HWNDPREV), annotationHwnd) << "GPU 层应紧贴在标注窗正下方";

    // 阶段层再露一次脸：show() 自己会先抬到置顶带最前，随后必须压回标注窗下面
    ASSERT_TRUE(presenter.show());
    QApplication::processEvents();
    EXPECT_EQ(GetWindow(gpuHwnd, GW_HWNDPREV), annotationHwnd) << "show() 之后 GPU 层应立刻压回标注窗正下方";

    // 外部把阶段层重新抬起后，Qt 窗改尺寸（过滤器的 Resize 分支）必须把它压回去
    ASSERT_TRUE(SetWindowPos(gpuHwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) != 0);
    QApplication::processEvents();
    window->resize(window->width() - 4, window->height() - 4);
    QApplication::processEvents();
    QTest::qWait(80);
    EXPECT_EQ(GetWindow(gpuHwnd, GW_HWNDPREV), annotationHwnd) << "标注窗改尺寸后 GPU 层应重新压回其下";

    const QPoint gpuPoint    = QPoint{stageRect.width() * 3 / 4, stageRect.height() * 3 / 4};
    const QPoint editorPoint = scene.editor->geometry().center() + QPoint{120, 30};
    QImage       shot        = grabGpuStageRect(*screen, stageRect);
    if (shot.isNull() || !gpuStageColorNear(gpuStageShotPixel(shot, stageRect, editorPoint), QColor{255, 255, 255}))
    {
        shot = grabGpuStageRect(*screen, stageRect);
    }
    if (shot.isNull())
    {
        presenter.release();
        GTEST_SKIP() << "屏幕抓图不可用";
    }
    const QColor editorPixel = gpuStageShotPixel(shot, stageRect, editorPoint);
    EXPECT_TRUE(gpuStageColorNear(editorPixel, QColor{255, 255, 255})) << "标注窗重新 show 后 Qt 控件仍应在 GPU 之上，实际 " << editorPixel.name().toStdString();
    const QColor gpuPixel = gpuStageShotPixel(shot, stageRect, gpuPoint);
    EXPECT_TRUE(gpuStageColorNear(gpuPixel, gpuColor)) << "压回下层后 GPU 层仍应在透明区透出来，实际 " << gpuPixel.name().toStdString();
    EXPECT_EQ(gpuStageWindowFromGlobal(scene.editor->mapToGlobal(QPoint{160, 70})), annotationHwnd) << "控件区域应命中标注窗";

    presenter.release();
    window->hide();
}

/**
 * @brief 全屏冻屏打开后由 GPU 单表面画出冻屏、压暗与边框，首帧信号只发一次
 * @details 生产路径把 GPU 层排除出捕获，桌面抓图必须临时放开 WDA_NONE；抓完立刻恢复并复核，
 *          否则「测试能拍到」会把生产上的防截屏能力一起关掉。
 */
TEST_F(AnnotationWindowFixture, GpuStageShowsFrozenAndSelection)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect screenRect = screen->geometry();
    if (screenRect.width() < 640 || screenRect.height() < 480)
    {
        GTEST_SKIP() << "屏幕太小，放不下全屏 GPU 用例";
    }

    const QColor frozenColor{190, 70, 45};
    const QRect  selection{QPoint{screenRect.left() + (screenRect.width() - 200) / 2, screenRect.top() + (screenRect.height() - 140) / 2}, QSize{200, 140}};
    auto         window = makeWindow();
    ASSERT_NE(window, nullptr);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    QSignalSpy firstFrame{view, &GyanisScribe::Gui::AnnotationView::firstFramePainted};

    window->startAnnotation(makeFrozenCanvas(screenRect.size(), selection, frozenColor), screenRect, screenRect, selection);
    settleStagePaints(*window);

    ASSERT_TRUE(view->gpuStageActiveForTesting()) << "全屏冻屏应改由 GPU 单表面上屏";
    const HWND gpuWindow = view->gpuStageWindowForTesting();
    ASSERT_NE(gpuWindow, nullptr) << "GPU 阶段层窗口没有创建";
    EXPECT_EQ(firstFrame.count(), 1) << "GPU 首帧上屏后应只发一次 firstFramePainted";
    EXPECT_TRUE(view->gpuStageCaptureExcludedForTesting()) << "生产路径必须记录捕获排除成功";
    EXPECT_TRUE(gpuStageHasAffinity(gpuWindow, static_cast<DWORD>(WDA_EXCLUDEFROMCAPTURE))) << "生产路径应把 GPU 层排除出捕获";
    DWORD previousAffinity = 0;
    ASSERT_TRUE(gpuStageBeginCapture(gpuWindow, previousAffinity)) << "临时放开捕获排除失败";

    const QImage shot = grabGpuStageRect(*screen, screenRect);
    if (shot.isNull())
    {
        EXPECT_TRUE(gpuStageEndCapture(gpuWindow, previousAffinity));
        window->hide();
        GTEST_SKIP() << "屏幕抓图不可用";
    }

    const QPoint screenOrigin = screenRect.topLeft();
    const QColor inside       = gpuStageShotPixel(shot, screenRect, selection.center() - screenOrigin);
    EXPECT_TRUE(gpuStageColorNear(inside, frozenColor, 10)) << "选框内应看到冻屏，实际 " << inside.name().toStdString();
    const QColor outside = gpuStageShotPixel(shot, screenRect, QPoint{20, 20});
    EXPECT_TRUE(gpuStageColorNear(outside, gpuStageDimmed(frozenColor), 12)) << "选框外应压暗，实际 " << outside.name().toStdString();
    const QPoint borderPoint{selection.left() - screenOrigin.x(), selection.top() + selection.height() / 4 - screenOrigin.y()};
    const QColor border = gpuStageShotPixel(shot, screenRect, borderPoint);
    EXPECT_TRUE(gpuStageColorNear(border, GyanisScribe::Gui::kAccentColor, 8)) << "GPU 边框没有上屏，实际 " << border.name().toStdString();

    EXPECT_TRUE(gpuStageEndCapture(gpuWindow, previousAffinity)) << "恢复捕获排除失败";
    EXPECT_TRUE(gpuStageHasAffinity(gpuWindow, previousAffinity)) << "必须恢复抓图前的显示亲和性";
    window->hide();
}

/**
 * @brief 快速连续拖动后，屏幕上只能留下最新选框：旧边框与旧抓点必须已经消失
 * @details 每个鼠标事件都推 GPU 帧，不等 16ms 节拍；抓图前临时放开 WDA，抓完恢复排除。
 */
TEST_F(AnnotationWindowFixture, GpuStageMovesSelectionWithoutOldBorderOnScreen)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect screenRect = screen->geometry();
    if (screenRect.width() < 800 || screenRect.height() < 600)
    {
        GTEST_SKIP() << "屏幕太小，放不下全屏 GPU 拖动用例";
    }

    const QColor frozenColor{200, 120, 60};
    const QRect  selection{QPoint{screenRect.left() + (screenRect.width() - 200) / 2, screenRect.top() + (screenRect.height() - 140) / 2}, QSize{200, 140}};
    auto         window = makeWindow();
    ASSERT_NE(window, nullptr);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    window->startAnnotation(makeFrozenCanvas(screenRect.size(), selection, frozenColor), screenRect, screenRect, selection);
    settleStagePaints(*window);

    ASSERT_TRUE(view->gpuStageActiveForTesting());
    const HWND gpuWindow = view->gpuStageWindowForTesting();
    ASSERT_NE(gpuWindow, nullptr);
    DWORD previousAffinity = 0;
    ASSERT_TRUE(gpuStageBeginCapture(gpuWindow, previousAffinity)) << "临时放开捕获排除失败";

    // 纯拖动只换边框与原点，不该按节拍把标注纹理整张重烘
    const std::size_t buildsBeforeDrag = view->gpuAnnotationsBuildCountForTesting();
    const QPoint      pressGlobal      = selection.center();
    QMouseEvent       press{QEvent::MouseButtonPress, QPointF{view->mapFromGlobal(pressGlobal)}, QPointF{pressGlobal}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    for (int step = 0; step < 20; ++step)
    {
        const QPoint moveGlobal = pressGlobal + QPoint{6 * (step + 1), 0};
        QMouseEvent   move{QEvent::MouseMove, QPointF{view->mapFromGlobal(moveGlobal)}, QPointF{moveGlobal}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &move);
        QApplication::processEvents();
    }
    EXPECT_EQ(view->gpuAnnotationsBuildCountForTesting(), buildsBeforeDrag) << "拖动选框途中不该重建标注纹理";
    const QPoint releaseGlobal = pressGlobal + QPoint{120, 0};
    QMouseEvent   release{QEvent::MouseButtonRelease, QPointF{view->mapFromGlobal(releaseGlobal)}, QPointF{releaseGlobal}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QApplication::processEvents();
    QTest::qWait(30);
    QApplication::processEvents();

    const QRect moved = selection.translated(120, 0);
    EXPECT_EQ(view->stageSelectionForTesting(), moved) << "松手后选框应停在光标位置";

    const QImage shot = grabGpuStageRect(*screen, screenRect);
    if (shot.isNull())
    {
        EXPECT_TRUE(gpuStageEndCapture(gpuWindow, previousAffinity));
        window->hide();
        GTEST_SKIP() << "屏幕抓图不可用";
    }

    const QPoint screenOrigin = screenRect.topLeft();
    const QColor oldBorder = gpuStageShotPixel(shot, screenRect, QPoint{selection.left(), selection.top() + selection.height() / 4} - screenOrigin);
    EXPECT_FALSE(gpuStageColorNear(oldBorder, GyanisScribe::Gui::kAccentColor, 8)) << "旧边框仍留在屏幕上，实际 " << oldBorder.name().toStdString();
    // 抓点边框在方块最外一圈 1px 描边上；取样中心只会取到深色填充，测不到残留
    const QPoint oldGripOutline{selection.right() - GyanisScribe::Gui::kSelectionGripEdge / 2, selection.center().y()};
    const QColor oldGrip = gpuStageShotPixel(shot, screenRect, oldGripOutline - screenOrigin);
    EXPECT_FALSE(gpuStageColorNear(oldGrip, GyanisScribe::Gui::kAccentColor, 8)) << "旧抓点仍留在屏幕上，实际 " << oldGrip.name().toStdString();
    const QColor newBorder = gpuStageShotPixel(shot, screenRect, QPoint{moved.left(), moved.top() + moved.height() / 4} - screenOrigin);
    EXPECT_TRUE(gpuStageColorNear(newBorder, GyanisScribe::Gui::kAccentColor, 8)) << "新边框没有上屏，实际 " << newBorder.name().toStdString();
    const QColor inside = gpuStageShotPixel(shot, screenRect, moved.center() - screenOrigin);
    EXPECT_TRUE(gpuStageColorNear(inside, frozenColor, 10)) << "选框内应看到冻屏，实际 " << inside.name().toStdString();

    EXPECT_TRUE(gpuStageEndCapture(gpuWindow, previousAffinity));
    window->hide();
}

/**
 * @brief GPU 单表面不可用时回退 Qt 阶段层：不崩溃、不留顶窗，冻屏与边框照常上屏
 */
TEST_F(AnnotationWindowFixture, GpuStageFallsBackToQtWhenUnavailable)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect screenRect = screen->geometry();
    if (screenRect.width() < 640 || screenRect.height() < 480)
    {
        GTEST_SKIP() << "屏幕太小，放不下全屏回退用例";
    }

    const QColor frozenColor{60, 130, 200};
    const QRect  selection{QPoint{screenRect.left() + (screenRect.width() - 200) / 2, screenRect.top() + (screenRect.height() - 140) / 2}, QSize{200, 140}};
    auto         window = makeWindow();
    ASSERT_NE(window, nullptr);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    view->setGpuStageFailureForTesting(true);
    QSignalSpy firstFrame{view, &GyanisScribe::Gui::AnnotationView::firstFramePainted};
    window->startAnnotation(makeFrozenCanvas(screenRect.size(), selection, frozenColor), screenRect, screenRect, selection);
    settleStagePaints(*window);

    EXPECT_FALSE(view->gpuStageActiveForTesting()) << "注入失败后不应启用 GPU 层";
    EXPECT_EQ(view->gpuStageWindowForTesting(), nullptr) << "注入失败后不应留下 GPU 顶窗";
    EXPECT_EQ(firstFrame.count(), 1) << "Qt 阶段层首帧应只发一次 firstFramePainted";
    EXPECT_TRUE(view->stageBorderOverlayVisibleForTesting()) << "Qt 阶段边框应照常上屏";
    EXPECT_EQ(view->stageBorderSelectionForTesting(), selection);

    const QImage shot = grabGpuStageRect(*screen, screenRect);
    if (shot.isNull())
    {
        window->hide();
        GTEST_SKIP() << "屏幕抓图不可用";
    }

    const QPoint screenOrigin = screenRect.topLeft();
    const QColor inside       = gpuStageShotPixel(shot, screenRect, selection.center() - screenOrigin);
    EXPECT_TRUE(gpuStageColorNear(inside, frozenColor, 8)) << "Qt 回退路径的选框内应看到冻屏，实际 " << inside.name().toStdString();
    const QColor outside = gpuStageShotPixel(shot, screenRect, QPoint{20, 20});
    EXPECT_TRUE(gpuStageColorNear(outside, gpuStageDimmed(frozenColor), 12)) << "Qt 回退路径的选框外应压暗，实际 " << outside.name().toStdString();
    window->hide();
}

/**
 * @brief 在途笔迹必须立刻进 GPU 纹理：不松手时屏幕抓图就能看到笔色，松手后仍在
 */
TEST_F(AnnotationWindowFixture, GpuStageShowsLiveStrokePreview)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect screenRect = screen->geometry();
    if (screenRect.width() < 640 || screenRect.height() < 480)
    {
        GTEST_SKIP() << "屏幕太小，放不下全屏在途笔迹用例";
    }

    const QColor frozenColor{180, 180, 180};
    const QRect  selection{QPoint{screenRect.left() + (screenRect.width() - 240) / 2, screenRect.top() + (screenRect.height() - 180) / 2}, QSize{240, 180}};
    auto         window = makeWindow();
    ASSERT_NE(window, nullptr);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    window->startAnnotation(makeFrozenCanvas(screenRect.size(), selection, frozenColor), screenRect, screenRect, selection);
    settleStagePaints(*window);

    ASSERT_TRUE(view->gpuStageActiveForTesting()) << "全屏冻屏应改由 GPU 单表面上屏";
    const HWND gpuWindow = view->gpuStageWindowForTesting();
    ASSERT_NE(gpuWindow, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Pen).has_value());
    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor(0, 220, 60), .lineWidth = 6, .fontSize = 16, .fillStyle = 0}).has_value());

    DWORD previousAffinity = 0;
    ASSERT_TRUE(gpuStageBeginCapture(gpuWindow, previousAffinity)) << "临时放开捕获排除失败";

    const QPoint startGlobal = QPoint{selection.left() + 60, selection.center().y()};
    QMouseEvent   press{QEvent::MouseButtonPress, QPointF{view->mapFromGlobal(startGlobal)}, QPointF{startGlobal}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    for (int step = 1; step <= 5; ++step)
    {
        const QPoint moveGlobal = startGlobal + QPoint{16 * step, 0};
        QMouseEvent   move{QEvent::MouseMove, QPointF{view->mapFromGlobal(moveGlobal)}, QPointF{moveGlobal}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &move);
        QApplication::processEvents();
    }
    QTest::qWait(30);
    QApplication::processEvents();

    const QPoint onPathGlobal = startGlobal + QPoint{40, 0};
    const QImage heldShot     = grabGpuStageRect(*screen, screenRect);
    if (heldShot.isNull())
    {
        EXPECT_TRUE(gpuStageEndCapture(gpuWindow, previousAffinity));
        window->hide();
        GTEST_SKIP() << "屏幕抓图不可用";
    }
    const QColor heldPixel = gpuStageShotPixel(heldShot, screenRect, onPathGlobal - screenRect.topLeft());
    EXPECT_TRUE(gpuStageColorNear(heldPixel, QColor(0, 220, 60), 24)) << "不松手时笔迹就应上 GPU 屏，实际 " << heldPixel.name().toStdString();

    const QPoint endGlobal = startGlobal + QPoint{80, 0};
    QMouseEvent   release{QEvent::MouseButtonRelease, QPointF{view->mapFromGlobal(endGlobal)}, QPointF{endGlobal}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QApplication::processEvents();
    // 收笔后新图形会带白底选择手柄；清掉选择再抓，笔迹本身才不会被手柄盖住
    engine().clearSelection();
    QApplication::processEvents();
    QTest::qWait(30);
    QApplication::processEvents();

    const QImage committedShot = grabGpuStageRect(*screen, screenRect);
    if (!committedShot.isNull())
    {
        const QColor committedPixel = gpuStageShotPixel(committedShot, screenRect, onPathGlobal - screenRect.topLeft());
        EXPECT_TRUE(gpuStageColorNear(committedPixel, QColor(0, 220, 60), 24)) << "松手落定后笔迹仍应上屏，实际 " << committedPixel.name().toStdString();
    }

    EXPECT_TRUE(gpuStageEndCapture(gpuWindow, previousAffinity));
    window->hide();
}

/**
 * @brief 全屏 GPU 下在途笔迹只做局部重绘与子矩形上传，常驻纹理不整张重建
 * @details 旧实现每个鼠标移动事件都重建整张画布 QImage 并整张上传。这里用计数断言：移动期间全建次数不变，
 *          局部重绘、局部上传与上传像素都增长且远小于整张物理像素；同时核对纹理和上屏像素都看得到在途笔迹，
 *          松手落定后图形仍在上屏。
 */
TEST_F(AnnotationWindowFixture, GpuStageInFlightStrokeReusesTextureWithPartialUploads)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect screenRect = screen->geometry();
    if (screenRect.width() < 640 || screenRect.height() < 480)
    {
        GTEST_SKIP() << "屏幕太小，放不下全屏在途笔迹用例";
    }

    const QColor frozenColor{180, 180, 180};
    const QRect  selection{QPoint{screenRect.left() + (screenRect.width() - 240) / 2, screenRect.top() + (screenRect.height() - 180) / 2}, QSize{240, 180}};
    auto         window = makeWindow();
    ASSERT_NE(window, nullptr);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    window->startAnnotation(makeFrozenCanvas(screenRect.size(), selection, frozenColor), screenRect, screenRect, selection);
    settleStagePaints(*window);
    ASSERT_TRUE(view->gpuStageActiveForTesting()) << "全屏冻屏应改由 GPU 单表面上屏";
    const HWND gpuWindow = view->gpuStageWindowForTesting();
    ASSERT_NE(gpuWindow, nullptr);
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Pen).has_value());
    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor(0, 220, 60), .lineWidth = 6, .fontSize = 16, .fillStyle = 0}).has_value());

    const QImage textureBefore = view->gpuAnnotationsForTesting();
    ASSERT_FALSE(textureBefore.isNull());
    const std::size_t buildsBefore            = view->gpuAnnotationsBuildCountForTesting();
    const std::size_t repaintsBefore          = view->gpuAnnotationsPartialRepaintCountForTesting();
    const quint64     repaintedPixelsBefore   = view->gpuAnnotationsRepaintedPixelsForTesting();
    const quint64     partialUploadsBefore    = view->gpuAnnotationsPartialUploadCountForTesting();
    const quint64     uploadedPixelsBefore    = view->gpuAnnotationsUploadedPixelsForTesting();
    const quint64     fullPhysicalPixels      = static_cast<quint64>(textureBefore.width()) * static_cast<quint64>(textureBefore.height());
    const qreal       dpr                     = textureBefore.devicePixelRatio();

    DWORD previousAffinity = 0;
    ASSERT_TRUE(gpuStageBeginCapture(gpuWindow, previousAffinity)) << "临时放开捕获排除失败";

    const QPoint startGlobal = QPoint{selection.left() + 40, selection.center().y() - 16};
    QMouseEvent   press{QEvent::MouseButtonPress, QPointF{view->mapFromGlobal(startGlobal)}, QPointF{startGlobal}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    // 先只走一步，量这一次子矩形上传的像素数：累计八步的脏区并集当然可能大于一张纹理，
    // 要钉住的是每一次移动都只上传这一小段，而不是整张重传
    const QPoint firstGlobal = startGlobal + QPoint{12, 4};
    QMouseEvent   firstMove{QEvent::MouseMove, QPointF{view->mapFromGlobal(firstGlobal)}, QPointF{firstGlobal}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &firstMove);
    QTest::qWait(40);
    QApplication::processEvents();
    const quint64 firstMoveUploadedPixels = view->gpuAnnotationsUploadedPixelsForTesting() - uploadedPixelsBefore;
    EXPECT_GT(firstMoveUploadedPixels, 0u) << "第一步移动没有把在途笔迹传到 GPU";
    EXPECT_LT(firstMoveUploadedPixels, fullPhysicalPixels) << "单次移动不应整张纹理上传";
    for (int step = 2; step <= 8; ++step)
    {
        const QPoint moveGlobal = startGlobal + QPoint{12 * step, 4 * step};
        QMouseEvent   move{QEvent::MouseMove, QPointF{view->mapFromGlobal(moveGlobal)}, QPointF{moveGlobal}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &move);
        QApplication::processEvents();
    }
    QTest::qWait(40);
    QApplication::processEvents();

    const QPoint onPathGlobal = startGlobal + QPoint{36, 12};
    const QImage heldTexture  = view->gpuAnnotationsForTesting();
    ASSERT_FALSE(heldTexture.isNull());
    EXPECT_EQ(view->gpuAnnotationsBuildCountForTesting(), buildsBefore) << "在途笔迹不应重建整张标注画布";
    EXPECT_GT(view->gpuAnnotationsPartialRepaintCountForTesting(), repaintsBefore) << "在途笔迹应走局部重绘";
    EXPECT_GT(view->gpuAnnotationsRepaintedPixelsForTesting(), repaintedPixelsBefore);
    EXPECT_GT(view->gpuAnnotationsPartialUploadCountForTesting(), partialUploadsBefore) << "在途笔迹应走子矩形上传";
    const quint64 uploadedPixels = view->gpuAnnotationsUploadedPixelsForTesting() - uploadedPixelsBefore;
    EXPECT_GT(uploadedPixels, 0u);
    EXPECT_EQ(view->gpuAnnotationsFullUploadCountForTesting(), 1u) << "常驻纹理只应在冻结场景建立时整张上传一次";

    // 纹理只包画布：原点是 canvasDisplayRect 的左上，不是窗口/屏幕原点
    const QPoint viewPoint{qRound((onPathGlobal.x() - screenRect.x()) * 1.0), qRound((onPathGlobal.y() - screenRect.y()) * 1.0)};
    const QPoint texturePoint{qRound((viewPoint.x() - view->canvasDisplayRectForTesting().left()) * dpr), qRound((viewPoint.y() - view->canvasDisplayRectForTesting().top()) * dpr)};
    ASSERT_TRUE(heldTexture.rect().contains(texturePoint));
    const QColor texturePixel = heldTexture.pixelColor(texturePoint);
    EXPECT_TRUE(gpuStageColorNear(texturePixel, QColor(0, 220, 60), 40)) << "在途笔迹应画进常驻纹理，实际 " << texturePixel.name().toStdString();

    const QImage heldShot = grabGpuStageRect(*screen, screenRect);
    if (heldShot.isNull())
    {
        EXPECT_TRUE(gpuStageEndCapture(gpuWindow, previousAffinity));
        window->hide();
        GTEST_SKIP() << "屏幕抓图不可用";
    }
    const QColor heldPixel = gpuStageShotPixel(heldShot, screenRect, onPathGlobal - screenRect.topLeft());
    EXPECT_TRUE(gpuStageColorNear(heldPixel, QColor(0, 220, 60), 24)) << "不松手时笔迹就应上 GPU 屏，实际 " << heldPixel.name().toStdString();

    const QPoint endGlobal = startGlobal + QPoint{96, 32};
    QMouseEvent   release{QEvent::MouseButtonRelease, QPointF{view->mapFromGlobal(endGlobal)}, QPointF{endGlobal}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QApplication::processEvents();
    engine().clearSelection();
    QApplication::processEvents();
    QTest::qWait(30);
    QApplication::processEvents();

    // 收笔落定是一条新图形：整建一次属预期；关键是之前最后一次局部内容在整建后仍保留
    EXPECT_GT(view->gpuAnnotationsBuildCountForTesting(), buildsBefore) << "落定新图形后应有整建";
    const QImage committedShot = grabGpuStageRect(*screen, screenRect);
    if (!committedShot.isNull())
    {
        const QColor committedPixel = gpuStageShotPixel(committedShot, screenRect, onPathGlobal - screenRect.topLeft());
        EXPECT_TRUE(gpuStageColorNear(committedPixel, QColor(0, 220, 60), 24)) << "松手落定后笔迹仍应上屏，实际 " << committedPixel.name().toStdString();
    }
    const QImage committedTexture = view->gpuAnnotationsForTesting();
    ASSERT_FALSE(committedTexture.isNull());
    ASSERT_TRUE(committedTexture.rect().contains(texturePoint));
    const QColor committedTexturePixel = committedTexture.pixelColor(texturePoint);
    EXPECT_TRUE(gpuStageColorNear(committedTexturePixel, QColor(0, 220, 60), 40)) << "落定后的纹理仍应画着这条笔迹，实际 " << committedTexturePixel.name().toStdString();

    EXPECT_TRUE(gpuStageEndCapture(gpuWindow, previousAffinity));
    window->hide();
}

/**
 * @brief 没落成图形的在途预览必须从常驻纹理里擦掉，且不因收笔整建整张画布
 * @details 只横拖 6 像素的矩形包围盒高度为 0，引擎拒收（画笔则任何非空点列都落定）；若局部重绘只算新包围盒
 *          不算旧预览区，这条被否决的绿框会留在屏上。这里在空画布上拉一个不够高的矩形，核对计数未整建、纹理该处恢复透明。
 */
TEST_F(AnnotationWindowFixture, GpuStageRejectedStrokeErasesPreviewWithoutFullRebuild)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect screenRect = screen->geometry();
    if (screenRect.width() < 640 || screenRect.height() < 480)
    {
        GTEST_SKIP() << "屏幕太小，放不下全屏在途笔迹用例";
    }

    const QColor frozenColor{180, 180, 180};
    const QRect  selection{QPoint{screenRect.left() + (screenRect.width() - 240) / 2, screenRect.top() + (screenRect.height() - 180) / 2}, QSize{240, 180}};
    auto         window = makeWindow();
    ASSERT_NE(window, nullptr);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    window->startAnnotation(makeFrozenCanvas(screenRect.size(), selection, frozenColor), screenRect, screenRect, selection);
    settleStagePaints(*window);
    ASSERT_TRUE(view->gpuStageActiveForTesting()) << "全屏冻屏应改由 GPU 单表面上屏";
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Rectangle).has_value());
    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor(0, 220, 60), .lineWidth = 6, .fontSize = 16, .fillStyle = 0}).has_value());
    settleStagePaints(*window);

    const QImage      textureBefore = view->gpuAnnotationsForTesting();
    ASSERT_FALSE(textureBefore.isNull());
    const std::size_t buildsBefore  = view->gpuAnnotationsBuildCountForTesting();
    const qreal       dpr           = textureBefore.devicePixelRatio();

    const QPoint startGlobal = QPoint{selection.left() + 40, selection.center().y()};
    QMouseEvent   press{QEvent::MouseButtonPress, QPointF{view->mapFromGlobal(startGlobal)}, QPointF{startGlobal}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    const QPoint onPathGlobal = startGlobal + QPoint{6, 0};
    QMouseEvent   move{QEvent::MouseMove, QPointF{view->mapFromGlobal(onPathGlobal)}, QPointF{onPathGlobal}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &move);
    QTest::qWait(40);
    QApplication::processEvents();

    const QPoint viewPoint{qRound((onPathGlobal.x() - screenRect.x()) * 1.0), qRound((onPathGlobal.y() - screenRect.y()) * 1.0)};
    const QPoint texturePoint{qRound((viewPoint.x() - view->canvasDisplayRectForTesting().left()) * dpr), qRound((viewPoint.y() - view->canvasDisplayRectForTesting().top()) * dpr)};
    const QImage heldTexture = view->gpuAnnotationsForTesting();
    ASSERT_FALSE(heldTexture.isNull());
    ASSERT_TRUE(heldTexture.rect().contains(texturePoint));
    EXPECT_TRUE(gpuStageColorNear(heldTexture.pixelColor(texturePoint), QColor(0, 220, 60), 40)) << "在途预览应先画进常驻纹理";

    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{view->mapFromGlobal(onPathGlobal)}, QPointF{onPathGlobal}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QTest::qWait(40);
    QApplication::processEvents();

    const QImage settledTexture = view->gpuAnnotationsForTesting();
    ASSERT_FALSE(settledTexture.isNull());
    EXPECT_EQ(view->gpuAnnotationsBuildCountForTesting(), buildsBefore) << "被引擎拒收的笔画不应触发整建";
    const QColor settledPixel = settledTexture.pixelColor(texturePoint);
    EXPECT_EQ(settledPixel.alpha(), 0) << "被拒收的预览应被擦掉，实际 " << settledPixel.name().toStdString() << " alpha=" << settledPixel.alpha();
    window->hide();
}

/**
 * @brief 全屏 GPU 纹理里的旋转柄必须落在图形正上方
 * @details 纹理原点是画布左上，控件原点才是窗口左上，两者差一个画布原点偏移。旧实现把柄算在控件坐标里、
 *          线却按纹理坐标连，连线斜着甩向图形右下，柄本身也跑到视觉位置之外。判据直接量纹理里那段连线。
 */
TEST_F(AnnotationWindowFixture, GpuStageRotateHandleStaysAboveShape)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect screenRect = screen->geometry();
    if (screenRect.width() < 640 || screenRect.height() < 480)
    {
        GTEST_SKIP() << "屏幕太小，放不下全屏旋转柄用例";
    }

    const QRect selection{QPoint{screenRect.left() + (screenRect.width() - 200) / 2, screenRect.top() + (screenRect.height() - 120) / 2}, QSize{200, 120}};
    auto        window = makeWindow();
    ASSERT_NE(window, nullptr);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    window->startAnnotation(makeFrozenCanvas(screenRect.size(), selection), screenRect, screenRect, selection);
    settleStagePaints(*window);
    ASSERT_TRUE(view->gpuStageActiveForTesting()) << "全屏冻屏应改由 GPU 单表面上屏";
    if (view->canvasDisplayRectForTesting().topLeft().isNull())
    {
        window->hide();
        GTEST_SKIP() << "画布原点落在 (0,0)，量不出控件坐标与纹理坐标的错位";
    }

    // 画布 200x120：矩形 (40,50)-(160,110)，上边上面留出 24 像素给旋转柄
    engine().beginStroke({40, 50});
    engine().moveStroke({160, 110});
    const auto settled = engine().endStroke();
    ASSERT_TRUE(settled.has_value()) << settled.error().message;
    ASSERT_TRUE(engine().select(*settled).has_value());
    settleStagePaints(*window);

    const auto bounds = engine().selectionBounds();
    ASSERT_TRUE(bounds.has_value()) << "选中后没有联合包围盒";
    const QImage texture = view->gpuAnnotationsForTesting();
    ASSERT_FALSE(texture.isNull()) << "GPU 标注纹理没建起来";
    const qreal dpr = texture.devicePixelRatio() > 0.0 ? texture.devicePixelRatio() : 1.0;

    // 只扫上边线上方那条带：缩放手柄离上边线不超过 4 像素，不会混进来
    const int   bandTop         = qMax(0, qRound(4 * dpr));
    const int   bandBottom      = qMax(bandTop, qRound((bounds->top() - 6) * dpr));
    const int   bandLeft        = qMax(0, qRound((bounds->left() - 8) * dpr));
    const int   bandRight       = qMin(texture.width() - 1, qRound((bounds->right() + 8) * dpr));
    const qreal expectedCenterX = (bounds->left() + bounds->right() + 1) / 2.0 * dpr;

    // 连线与柄都应该贴着上边中点：正常时整条墨迹离中心不超过柄半径加笔宽，斜线会整段甩开
    int accentCount = 0;
    int maxDrift    = 0;
    for (int y = bandTop; y <= bandBottom; ++y)
    {
        for (int x = bandLeft; x <= bandRight; ++x)
        {
            const QColor pixel = texture.pixelColor(x, y);
            if (pixel.alpha() <= 128)
            {
                continue;
            }
            if (qAbs(pixel.red() - GyanisScribe::Gui::kAccentColor.red()) > 8 || qAbs(pixel.green() - GyanisScribe::Gui::kAccentColor.green()) > 8 ||
                qAbs(pixel.blue() - GyanisScribe::Gui::kAccentColor.blue()) > 8)
            {
                continue;
            }
            ++accentCount;
            maxDrift = qMax(maxDrift, qAbs(x - qRound(expectedCenterX)));
        }
    }

    EXPECT_GT(accentCount, 0) << "纹理里没画出旋转柄连线：柄跑到画布外或压根没画";
    EXPECT_LE(maxDrift, qRound(5 * dpr)) << "旋转柄连线斜了：纹理里那段墨偏到中点 " << maxDrift << " 像素之外";

    window->hide();
}

/**
 * @brief 缩放选框时画布原点钉在起始位置：图形屏幕位置不动，GPU 也不能按节拍重烘纹理
 */
TEST_F(AnnotationWindowFixture, GpuStageResizeKeepsAnnotationsScreenAnchored)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect screenRect = screen->geometry();
    if (screenRect.width() < 800 || screenRect.height() < 600)
    {
        GTEST_SKIP() << "屏幕太小，放不下全屏缩放用例";
    }

    const QColor frozenColor{140, 160, 180};
    const QRect  selection{QPoint{screenRect.left() + (screenRect.width() - 240) / 2, screenRect.top() + (screenRect.height() - 180) / 2}, QSize{240, 180}};
    auto         window = makeWindow();
    ASSERT_NE(window, nullptr);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    window->startAnnotation(makeFrozenCanvas(screenRect.size(), selection, frozenColor), screenRect, screenRect, selection);
    settleStagePaints(*window);
    ASSERT_TRUE(view->gpuStageActiveForTesting()) << "全屏冻屏应改由 GPU 单表面上屏";

    ASSERT_TRUE(engine().setActiveTool(ToolKind::Rectangle).has_value());
    // 4px 宽：缩放后按原屏幕左边沿取一个像素就能稳定命中，不依赖 2px 笔画的栅格化落点
    ASSERT_TRUE(engine().setPenParameters(PenParameters{.color = QColor(255, 0, 0), .lineWidth = 4, .fontSize = 16, .fillStyle = 0}).has_value());
    engine().beginStroke(QPoint{60, 60});
    engine().moveStroke(QPoint{140, 120});
    ASSERT_TRUE(engine().endStroke().has_value());
    engine().clearSelection();
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Select).has_value());
    settleStagePaints(*window);

    const HWND gpuWindow = view->gpuStageWindowForTesting();
    ASSERT_NE(gpuWindow, nullptr);
    DWORD previousAffinity = 0;
    ASSERT_TRUE(gpuStageBeginCapture(gpuWindow, previousAffinity)) << "临时放开捕获排除失败";

    const std::size_t buildsBeforeResize = view->gpuAnnotationsBuildCountForTesting();
    const QPoint      screenOrigin       = screenRect.topLeft();
    // 图形画在画布 (60,60)-(140,120)：原左边沿这个点在正确实现里始终是红的，图形若跟着边框平移就会离开它
    const QPoint      shapeEdgeGlobal    = selection.topLeft() + QPoint{60, selection.height() / 2};
    const QPoint      pressGlobal        = QPoint{selection.left(), selection.center().y()};
    QMouseEvent       press{QEvent::MouseButtonPress, QPointF{view->mapFromGlobal(pressGlobal)}, QPointF{pressGlobal}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(view, &press);
    for (int step = 1; step <= 5; ++step)
    {
        const QPoint moveGlobal = pressGlobal + QPoint{-8 * step, 0};
        QMouseEvent   move{QEvent::MouseMove, QPointF{view->mapFromGlobal(moveGlobal)}, QPointF{moveGlobal}, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
        QApplication::sendEvent(view, &move);
        QApplication::processEvents();
    }
    EXPECT_EQ(view->gpuAnnotationsBuildCountForTesting(), buildsBeforeResize) << "缩放选框途中不该重建标注纹理";

    const QImage dragShot = grabGpuStageRect(*screen, screenRect);
    if (!dragShot.isNull())
    {
        const QColor dragShape = gpuStageShotPixel(dragShot, screenRect, shapeEdgeGlobal - screenOrigin);
        EXPECT_TRUE(gpuStageColorNear(dragShape, QColor(255, 0, 0), 24)) << "拖动途中图形不应跟着边框移动，实际 " << dragShape.name().toStdString();
    }

    const QPoint releaseGlobal = pressGlobal + QPoint{-40, 0};
    QMouseEvent   release{QEvent::MouseButtonRelease, QPointF{view->mapFromGlobal(releaseGlobal)}, QPointF{releaseGlobal}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(view, &release);
    QApplication::processEvents();
    QTest::qWait(30);
    QApplication::processEvents();

    const QRect resized = view->stageSelectionForTesting();
    EXPECT_EQ(resized.left(), selection.left() - 40) << "左边框应向左扩 40";

    const QImage shot = grabGpuStageRect(*screen, screenRect);
    if (shot.isNull())
    {
        EXPECT_TRUE(gpuStageEndCapture(gpuWindow, previousAffinity));
        window->hide();
        GTEST_SKIP() << "屏幕抓图不可用";
    }

    const QColor shapePixel = gpuStageShotPixel(shot, screenRect, shapeEdgeGlobal - screenOrigin);
    EXPECT_TRUE(gpuStageColorNear(shapePixel, QColor(255, 0, 0), 24)) << "缩放落帧后图形屏幕位置应不动，实际 " << shapePixel.name().toStdString();
    const QColor newBorder = gpuStageShotPixel(shot, screenRect, QPoint{resized.left(), resized.top() + resized.height() / 4} - screenOrigin);
    EXPECT_TRUE(gpuStageColorNear(newBorder, GyanisScribe::Gui::kAccentColor, 8)) << "新边框没有上屏，实际 " << newBorder.name().toStdString();
    const QColor oldBorder = gpuStageShotPixel(shot, screenRect, QPoint{selection.left(), selection.top() + selection.height() / 4} - screenOrigin);
    EXPECT_FALSE(gpuStageColorNear(oldBorder, GyanisScribe::Gui::kAccentColor, 8)) << "旧边框仍留在屏幕上，实际 " << oldBorder.name().toStdString();

    EXPECT_TRUE(gpuStageEndCapture(gpuWindow, previousAffinity));
    window->hide();
}

/**
 * @brief 失活到别的应用窗口时 GPU 顶窗必须退场，回到标注窗再restack 到它下面
 */
TEST_F(AnnotationWindowFixture, GpuStageHidesWhenAnotherWindowActivates)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect screenRect = screen->geometry();
    if (screenRect.width() < 640 || screenRect.height() < 480)
    {
        GTEST_SKIP() << "屏幕太小，放不下失活用例";
    }

    const QRect selection{QPoint{screenRect.left() + (screenRect.width() - 200) / 2, screenRect.top() + (screenRect.height() - 140) / 2}, QSize{200, 140}};
    auto        window = makeWindow();
    ASSERT_NE(window, nullptr);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    window->startAnnotation(makeFrozenCanvas(screenRect.size(), selection, QColor{180, 180, 180}), screenRect, screenRect, selection);
    settleStagePaints(*window);

    ASSERT_TRUE(view->gpuStageActiveForTesting()) << "全屏冻屏应改由 GPU 单表面上屏";
    const HWND gpuWindow = view->gpuStageWindowForTesting();
    ASSERT_NE(gpuWindow, nullptr);
    const HWND annotationWindow = reinterpret_cast<HWND>(window->winId());

    QWidget other;
    other.setGeometry(QRect{QPoint{40, 40}, QSize{160, 120}});
    other.show();
    other.raise();
    other.activateWindow();
    SetForegroundWindow(reinterpret_cast<HWND>(other.winId()));
    QTest::qWait(150);
    QApplication::processEvents();
    if (GetForegroundWindow() != reinterpret_cast<HWND>(other.winId()))
    {
        window->hide();
        GTEST_SKIP() << "系统拒绝切换前台窗口，无法验证失活";
    }

    EXPECT_FALSE(IsWindowVisible(gpuWindow)) << "失活到别的应用后 GPU 顶窗不该留在屏幕上";

    other.hide();
    window->raise();
    window->activateWindow();
    SetForegroundWindow(annotationWindow);
    QTest::qWait(150);
    QApplication::processEvents();

    EXPECT_TRUE(IsWindowVisible(gpuWindow)) << "回到标注窗后 GPU 顶窗应重新上屏";
    EXPECT_EQ(GetWindow(gpuWindow, GW_HWNDPREV), annotationWindow) << "恢复后应紧贴标注窗下方";
    window->hide();
}

/**
 * @brief CPU 侧只入队逻辑尺寸；窗口物理矩形必须按 DPR 放大，高清屏不糊
 */
TEST_F(AnnotationWindowFixture, GpuStageWindowPhysicalRectHonorsDpr)
{
    GyanisScribe::Platform::Windows::GpuStageWindow gpu;
    ASSERT_TRUE(gpu.create(QRect{100, 50, 800, 600}, 1.0));
    HWND window = gpu.handleForTesting();
    ASSERT_NE(window, nullptr);
    RECT rect{};
    ASSERT_NE(GetWindowRect(window, &rect), 0);
    EXPECT_EQ(rect.left, 100);
    EXPECT_EQ(rect.top, 50);
    EXPECT_EQ(rect.right - rect.left, 800);
    EXPECT_EQ(rect.bottom - rect.top, 600);
    gpu.destroy();

    ASSERT_TRUE(gpu.create(QRect{10, 20, 800, 600}, 1.5));
    window = gpu.handleForTesting();
    ASSERT_NE(window, nullptr);
    rect = {};
    ASSERT_NE(GetWindowRect(window, &rect), 0);
    EXPECT_EQ(rect.left, 15);
    EXPECT_EQ(rect.top, 30);
    EXPECT_EQ(rect.right - rect.left, 1200);
    EXPECT_EQ(rect.bottom - rect.top, 900);
    gpu.destroy();

    ASSERT_TRUE(gpu.create(QRect{0, 0, 640, 480}, 2.0));
    window = gpu.handleForTesting();
    ASSERT_NE(window, nullptr);
    rect = {};
    ASSERT_NE(GetWindowRect(window, &rect), 0);
    EXPECT_EQ(rect.right - rect.left, 1280);
    EXPECT_EQ(rect.bottom - rect.top, 960);
    gpu.destroy();
}

/**
 * @brief 钉住 GPU 单表面与全屏标注窗的对齐：同一块屏幕，同一组逻辑坐标，物理窗口按 DPR 放大
 * @details 这里跑的是生产上屏路径：冻屏窗口铺满捕获屏，GPU 窗与标注窗的物理矩形必须按屏幕逻辑
 *          矩形乘实际 DPR 取整；文字输入框仍按逻辑选框摆放，屏幕位置不能因为底下多了一扇 GPU 窗而偏移。
 *          本机屏幕往往是 1.0，所以父进程再派生两个子进程，用 QT_SCALE_FACTOR 在 1.5/2.0 下跑同一
 *          生产路径；子进程的屏幕 DPR、标注窗 DPR 与物理矩形都在它自己的 Qt 会话里核对。子进程输出
 *          出错时原样贴进失败信息，不把它藏起来。
 */
TEST_F(AnnotationWindowFixture, GpuStageFullScreenAndDprAreAligned)
{
    const bool    isDprChild  = qgetenv("GYANIS_GPU_DPR_CHILD") == QByteArrayLiteral("1");
    const QString targetText  = QString::fromLocal8Bit(qgetenv("GYANIS_GPU_DPR_TARGET"));
    bool          targetValid = false;
    const qreal   targetDpr   = targetText.toDouble(&targetValid);

    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    if (isDprChild)
    {
        ASSERT_TRUE(targetValid) << "高 DPR 子进程缺少有效的 GYANIS_GPU_DPR_TARGET";
        const qreal screenDpr = screen->devicePixelRatio();
        ASSERT_LE(qAbs(screenDpr - targetDpr), 0.02)
                << "子进程屏幕 DPR 没有达到 QT_SCALE_FACTOR 目标：target=" << targetDpr << " actual=" << screenDpr
                << "；高 DPR 判据没有真正跑起来";
        std::fprintf(stderr, "[ T5-DPR ] target=%.3f screen=%.3f\n", static_cast<double>(targetDpr), static_cast<double>(screenDpr));
    }

    const QRect screenRect = screen->geometry();
    if (screenRect.width() < 640 || screenRect.height() < 480)
    {
        GTEST_SKIP() << "屏幕太小，放不下全屏 GPU 用例";
    }

    // 冻屏图仍按 1.0 造：它只代表画面内容；物理矩形与输入框定位都走真实屏幕 DPR 和逻辑坐标。
    const QRect selection{QPoint{screenRect.left() + (screenRect.width() - 200) / 2, screenRect.top() + (screenRect.height() - 140) / 2}, QSize{200, 140}};
    auto        runBody = [&] {
        auto window = makeWindow();
        ASSERT_NE(window, nullptr);
        auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
        ASSERT_NE(view, nullptr);

        window->startAnnotation(makeFrozenCanvas(screenRect.size(), selection, QColor{120, 80, 200}), screenRect, screenRect, selection);
        settleStagePaints(*window);

        ASSERT_TRUE(view->gpuStageActiveForTesting()) << "全屏冻屏应改由 GPU 单表面上屏";
        EXPECT_EQ(window->geometry(), screenRect) << "标注窗没有铺满捕获屏";
        EXPECT_EQ(view->geometry(), QRect(QPoint(0, 0), screenRect.size())) << "标注视图没有铺满标注窗";

        const HWND gpuWindow = view->gpuStageWindowForTesting();
        ASSERT_NE(gpuWindow, nullptr) << "GPU 阶段层窗口没有创建";
        const qreal dpr = window->devicePixelRatioF();
        if (isDprChild)
        {
            ASSERT_LE(qAbs(dpr - targetDpr), 0.02) << "标注窗 DPR 没有达到子进程目标：target=" << targetDpr << " actual=" << dpr;
            std::fprintf(stderr, "[ T5-DPR ] target=%.3f window=%.3f\n", static_cast<double>(targetDpr), static_cast<double>(dpr));
        }

        const QRect expectedPhysical{qRound(screenRect.left() * dpr),
                                     qRound(screenRect.top() * dpr),
                                     qRound(screenRect.width() * dpr),
                                     qRound(screenRect.height() * dpr)};
        const auto  expectPhysicalNear = [&](const RECT &native, const char *what) {
            const QRect actual{native.left, native.top, native.right - native.left, native.bottom - native.top};
            EXPECT_LE(qAbs(actual.left() - expectedPhysical.left()), 1) << what << " 左边没有按 DPR 对齐（dpr=" << dpr << "）";
            EXPECT_LE(qAbs(actual.top() - expectedPhysical.top()), 1) << what << " 顶边没有按 DPR 对齐（dpr=" << dpr << "）";
            EXPECT_LE(qAbs(actual.width() - expectedPhysical.width()), 1) << what << " 宽度没有按 DPR 对齐（dpr=" << dpr << "）";
            EXPECT_LE(qAbs(actual.height() - expectedPhysical.height()), 1) << what << " 高度没有按 DPR 对齐（dpr=" << dpr << "）";
        };

        RECT gpuPhysical{};
        ASSERT_NE(GetWindowRect(gpuWindow, &gpuPhysical), 0);
        expectPhysicalNear(gpuPhysical, "GPU 物理窗口");

        const HWND annotationWindow = reinterpret_cast<HWND>(window->winId());
        ASSERT_NE(annotationWindow, nullptr) << "标注窗没有原生窗口句柄";
        RECT annotationPhysical{};
        ASSERT_NE(GetWindowRect(annotationWindow, &annotationPhysical), 0);
        expectPhysicalNear(annotationPhysical, "标注窗");

        // 文字输入框是 Qt 控制层里的子控件：点哪，框就该出现在选框里的对应位置，不能被 GPU 层的偏移带走
        ASSERT_TRUE(engine().setActiveTool(ToolKind::Text).has_value());
        const QPoint canvasPoint{40, 40};
        const QPoint viewPoint = selection.topLeft() - screenRect.topLeft() + canvasPoint;
        QTest::mouseClick(view, Qt::LeftButton, Qt::NoModifier, viewPoint);
        auto *editor = view->findChild<QTextEdit *>();
        ASSERT_NE(editor, nullptr) << "GPU 单表面打开后，文字工具没有弹出输入框";
        EXPECT_LE(qAbs(editor->mapToGlobal(QPoint(0, 0)).x() - (selection.left() + canvasPoint.x())), 1)
                << "输入框的屏幕横坐标没有落在逻辑选框的对应点上";
        EXPECT_TRUE(editor->isVisible());
    };
    ASSERT_NO_FATAL_FAILURE(runBody());

    if (isDprChild)
    {
        return;
    }

    // 父进程本机只跑真实屏幕（这台机器是 1.0）；其余 DPR 由同一测试二进制自派生子进程验证，
    // QT_SCALE_FACTOR 会真正改变 Qt 的逻辑尺寸/DPR，子进程不会再派生，避免递归。
    for (const QString &scale: {QStringLiteral("1.5"), QStringLiteral("2.0")})
    {
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("QT_SCALE_FACTOR"), scale);
        environment.insert(QStringLiteral("QT_SCALE_FACTOR_ROUNDING_POLICY"), QStringLiteral("PassThrough"));
        environment.insert(QStringLiteral("GYANIS_GPU_DPR_CHILD"), QStringLiteral("1"));
        environment.insert(QStringLiteral("GYANIS_GPU_DPR_TARGET"), scale);

        QProcess child;
        child.setProcessChannelMode(QProcess::MergedChannels);
        child.setProcessEnvironment(environment);
        child.setWorkingDirectory(QCoreApplication::applicationDirPath());
        child.setProgram(QCoreApplication::applicationFilePath());
        child.setArguments({QStringLiteral("--gtest_filter=AnnotationWindowFixture.GpuStageFullScreenAndDprAreAligned"),
                            QStringLiteral("--gtest_color=no")});
        child.start();
        if (!child.waitForStarted(15000))
        {
            GTEST_SKIP() << "无法启动高 DPR 子进程（scale=" << scale.toStdString() << "）：" << child.errorString().toStdString();
        }
        if (!child.waitForFinished(180000))
        {
            child.kill();
            child.waitForFinished(5000);
            FAIL() << "高 DPR 子进程超时（scale=" << scale.toStdString() << "）：\n" << QString::fromLocal8Bit(child.readAllStandardOutput()).toStdString();
        }

        const QString output = QString::fromLocal8Bit(child.readAllStandardOutput());
        for (const QString &line: output.split(QLatin1Char('\n')))
        {
            if (line.contains(QStringLiteral("[ T5-DPR ]")))
            {
                std::fprintf(stderr, "%s\n", line.toLocal8Bit().constData());
            }
        }
        if (child.exitStatus() != QProcess::NormalExit || child.exitCode() != 0)
        {
            FAIL() << "高 DPR 子进程失败（scale=" << scale.toStdString() << ", exit=" << child.exitCode() << "）：\n" << output.toStdString();
        }
        if (output.contains(QStringLiteral("[  SKIPPED ]")))
        {
            GTEST_SKIP() << "高 DPR 子进程跳过（scale=" << scale.toStdString() << "）：\n" << output.toStdString();
        }
        // 子进程退出码为 0 不代表判据跑过：filter 写错或改名会只跑 0 条用例并以 0 退出。
        // 必须同时看到子进程的 DPR 标记和“恰好 1 条用例通过”，否则这里就是假装通过。
        const bool dprCriterionRan = output.contains(QStringLiteral("[ T5-DPR ]"));
        const bool oneTestPassed  = output.contains(QStringLiteral("[  PASSED  ] 1 test."));
        if (!dprCriterionRan || !oneTestPassed)
        {
            FAIL() << "高 DPR 子进程没有真正执行到达标判据（scale=" << scale.toStdString() << "）：要求输出包含 `[ T5-DPR ]` 与 `[  PASSED  ] 1 test.`；零用例或过滤条件写错不能当通过。\n"
                   << output.toStdString();
        }
    }
}

/**
 * @brief 钉住生产路径的截图排除：GPU 层必须设 WDA_EXCLUDEFROMCAPTURE，抓屏读不回自己
 * @details 系统不支持该亲和性时只跳过本机判据，不能把 SKIP 当通过；仍先断言生产路径已记录成功。
 */
TEST_F(AnnotationWindowFixture, GpuStageIsExcludedFromCapture)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect screenRect = screen->geometry();
    if (screenRect.width() < 640 || screenRect.height() < 480)
    {
        GTEST_SKIP() << "屏幕太小，放不下全屏 GPU 用例";
    }

    const QRect selection{QPoint{screenRect.left() + (screenRect.width() - 200) / 2, screenRect.top() + (screenRect.height() - 140) / 2}, QSize{200, 140}};
    auto        window = makeWindow();
    ASSERT_NE(window, nullptr);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    window->startAnnotation(makeFrozenCanvas(screenRect.size(), selection, QColor{40, 160, 90}), screenRect, screenRect, selection);
    settleStagePaints(*window);

    ASSERT_TRUE(view->gpuStageActiveForTesting()) << "全屏冻屏应改由 GPU 单表面上屏";
    const HWND gpuWindow = view->gpuStageWindowForTesting();
    ASSERT_NE(gpuWindow, nullptr) << "GPU 阶段层窗口没有创建";

    DWORD savedAffinity = 0;
    const bool haveSavedAffinity = GetWindowDisplayAffinity(gpuWindow, &savedAffinity) != 0;
    const auto restoreAffinity = [&] {
        if (haveSavedAffinity)
        {
            static_cast<void>(SetWindowDisplayAffinity(gpuWindow, savedAffinity));
        }
    };

    if (!view->gpuStageCaptureExcludedForTesting())
    {
        // 生产标记为 false 不一定是系统不支持：测试自己再调一次 API。若测试能设成功，
        // 说明系统支持而生产漏设，必须失败；只有 API 本身失败（同一条生产路径）才允许跳过。
        if (SetWindowDisplayAffinity(gpuWindow, static_cast<DWORD>(WDA_EXCLUDEFROMCAPTURE)))
        {
            restoreAffinity();
            FAIL() << "生产路径没有为 GPU 窗口设置 WDA_EXCLUDEFROMCAPTURE：测试直接调用同一 API 却成功了";
        }
        const DWORD error = GetLastError();
        restoreAffinity();
        GTEST_SKIP() << "本机不支持 SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE)（GetLastError=" << error
                     << "），未验证截图排除（跳过不等于通过）";
    }

    EXPECT_TRUE(gpuStageHasAffinity(gpuWindow, static_cast<DWORD>(WDA_EXCLUDEFROMCAPTURE)))
            << "生产路径记录了捕获排除成功，窗口亲和性却不是 WDA_EXCLUDEFROMCAPTURE";
    DWORD affinity = 0;
    ASSERT_NE(GetWindowDisplayAffinity(gpuWindow, &affinity), 0) << "读取窗口显示亲和性失败";
    EXPECT_EQ(affinity, static_cast<DWORD>(WDA_EXCLUDEFROMCAPTURE));
    EXPECT_TRUE(IsWindowVisible(gpuWindow));
    restoreAffinity();
    window->hide();
}

/**
 * @brief 钉住 GPU 单表面上的文字输入：打开输入框、点进去、拿到焦点、敲进去的字符真的落进框里
 * @details 自动化只覆盖键盘输入链路；IME 候选窗的翻页/提交是两扇置顶窗的合成行为，留作人工验收。
 */
TEST_F(AnnotationWindowFixture, GpuStageTextEditorAcceptsFocus)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect screenRect = screen->geometry();
    if (screenRect.width() < 640 || screenRect.height() < 480)
    {
        GTEST_SKIP() << "屏幕太小，放不下全屏 GPU 用例";
    }

    const QRect selection{QPoint{screenRect.left() + (screenRect.width() - 200) / 2, screenRect.top() + (screenRect.height() - 140) / 2}, QSize{200, 140}};
    auto        window = makeWindow();
    ASSERT_NE(window, nullptr);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);

    window->startAnnotation(makeFrozenCanvas(screenRect.size(), selection, QColor{60, 60, 170}), screenRect, screenRect, selection);
    settleStagePaints(*window);

    ASSERT_TRUE(view->gpuStageActiveForTesting()) << "全屏冻屏应改由 GPU 单表面上屏";
    ASSERT_TRUE(engine().setActiveTool(ToolKind::Text).has_value());

    const QPoint canvasPoint{40, 40};
    const QPoint viewPoint = selection.topLeft() - screenRect.topLeft() + canvasPoint;
    QTest::mouseClick(view, Qt::LeftButton, Qt::NoModifier, viewPoint);
    auto *editor = view->findChild<QTextEdit *>();
    ASSERT_NE(editor, nullptr) << "文字工具点击后没有打开输入框";
    ASSERT_TRUE(editor->isVisible());

    // 输入框打开时生产代码已经 setFocus；为了证明“点进去”能重新拿回焦点，先临时摘掉视图的
    // FocusOut 过滤器再 clearFocus——否则失焦会按生产逻辑提交并关掉这一格，就没得点了。
    editor->removeEventFilter(view);
    editor->clearFocus();
    QApplication::processEvents();
    EXPECT_NE(QApplication::focusWidget(), editor) << "清焦点失败，无法证明焦点是点击拿到的";

    // 真实点击落在 QTextEdit 的 viewport 上；把合成事件直接送给 QTextEdit 本身时，
    // QWidgetTextControl 会把控件坐标当成 viewport 坐标，Qt 单测里会判成框外而丢焦点。
    // 因此这里点 viewport——正是用户在输入框里落点的那一层。
    QTest::mouseClick(editor->viewport(), Qt::LeftButton, Qt::NoModifier, editor->viewport()->rect().center());
    editor->installEventFilter(view);
    EXPECT_EQ(QApplication::focusWidget(), editor) << "点进输入框后焦点没有落在框上，键盘输入会丢";
    EXPECT_TRUE(editor->hasFocus()) << "点进输入框后焦点没有落在框上，键盘输入会丢";
    QTest::keyClicks(editor, QStringLiteral("A"));
    EXPECT_EQ(editor->toPlainText(), QStringLiteral("A")) << "敲进去的字符没有落进输入框";
    window->hide();
}

/**
 * @brief 钉住非冻屏小窗的真实上屏不透明度：没有 GPU/全屏层时，窗口仍是主题底，不能露透明或黑底
 * @details 旧门禁只用 view->grab() 看视图自己的绘制结果，证明不了顶层透明窗合成之后的样子；
 *          这里在屏上抓像素，拿窗口背后的高饱和色做对照，透明/漏底会立刻显形。
 */
TEST_F(AnnotationWindowFixture, SmallWindowStaysOpaqueWithoutFrozenStage)
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen == nullptr)
    {
        GTEST_SKIP() << "无可用屏幕";
    }
    const QRect screenRect = screen->geometry();
    if (screenRect.width() < 640 || screenRect.height() < 480)
    {
        GTEST_SKIP() << "屏幕太小，放不下小窗不透明度用例";
    }

    const QSize windowSize{400, 300};
    const QRect windowRect{QPoint{screenRect.left() + (screenRect.width() - windowSize.width()) / 2, screenRect.top() + (screenRect.height() - windowSize.height()) / 2}, windowSize};

    // 背景窗铺一块与主题底截然不同的绿色：标注窗若变透明/漏底，抓到的就不是主题色
    const QColor backdropColor{0, 255, 0};
    QWidget      backdrop;
    backdrop.setWindowFlags(Qt::FramelessWindowHint | Qt::Window);
    backdrop.setAutoFillBackground(true);
    QPalette backdropPalette = backdrop.palette();
    backdropPalette.setColor(QPalette::Window, backdropColor);
    backdrop.setPalette(backdropPalette);
    backdrop.setGeometry(windowRect.adjusted(-40, -40, 40, 40).intersected(screenRect));
    backdrop.show();
    QTest::qWait(50);

    auto window = makeWindow();
    ASSERT_NE(window, nullptr);
    auto *view = window->findChild<GyanisScribe::Gui::AnnotationView *>();
    ASSERT_NE(view, nullptr);
    const QRect selection{QPoint{windowRect.left() + 100, windowRect.top() + 100}, QSize{200, 100}};
    window->startAnnotation(makeCanvas({200, 100}), screenRect, screenRect, selection);
    QApplication::processEvents();

    EXPECT_FALSE(window->fullScreenStageForTesting());
    EXPECT_FALSE(view->frozenStageActiveForTesting());
    EXPECT_FALSE(view->gpuStageActiveForTesting()) << "非冻屏小窗不应启用 GPU 单表面";

    window->resize(windowSize);
    QApplication::processEvents();
    QTest::qWait(80);
    QApplication::processEvents();
    ASSERT_EQ(window->size(), windowSize);

    const QPoint probeGlobal = view->mapToGlobal(QPoint{20, 20});
    const QColor expected    = view->palette().color(QPalette::Window);
    QImage       shot;
    // 合成器偶尔晚半拍；一次不等就重抓，避免把时序抖动误判成漏底。真漏底时三次都仍是背景色。
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        shot = screen->grabWindow(0, probeGlobal.x(), probeGlobal.y(), 2, 2).toImage();
        if (!shot.isNull() && gpuStageColorNear(shot.pixelColor(0, 0), expected, 8))
        {
            break;
        }
        QTest::qWait(40);
    }
    if (shot.isNull())
    {
        window.reset();
        backdrop.hide();
        GTEST_SKIP() << "屏幕抓图不可用";
    }

    const QColor actual = shot.pixelColor(0, 0);
    EXPECT_TRUE(gpuStageColorNear(actual, expected, 8))
            << "小窗画布外不是标注窗主题底，实际 " << actual.name().toStdString() << "，期望 " << expected.name().toStdString();
    EXPECT_NE(actual, backdropColor) << "标注窗漏出了背后的背景窗，透明层没有铺满";

    window.reset();
    backdrop.hide();
}
#endif
