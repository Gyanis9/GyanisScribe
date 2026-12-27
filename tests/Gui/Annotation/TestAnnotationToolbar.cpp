#include "Gui/Annotation/AnnotationToolbar.h"
#include "Gui/Annotation/AnnotationToolbarGeometry.h"

#include "Core/Annotation/AnnotationTool.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/Controls/AppShortcuts.h"
#include "Core/Annotation/AnnotationPalette.h"
#include "Gui/Theme/ControlPalette.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/SquircleStyle.h"
#include "Gui/Theme/ThemeKind.h"
#include "Gui/Theme/ThemeManager.h"
#include "Gui/Resources/IconProvider.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QColor>
#include <QComboBox>
#include <QFont>
#include <QFontComboBox>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QImage>
#include <QMenu>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QSlider>
#include <QString>
#include <QStringList>
#include <QToolButton>
#include <QWheelEvent>
#include <QWidget>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <memory>
#include <string_view>
#include <tuple>
#include <vector>

using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Core::kAnnotationPaletteColors;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Core::ToolKind;
using GyanisScribe::Gui::AnnotationToolbar;
using GyanisScribe::Gui::IconProvider;
using GyanisScribe::Gui::kAnnotationWidths;
using GyanisScribe::Gui::kFontSizes;
using GyanisScribe::Gui::placeToolbar;
using GyanisScribe::Gui::ToolbarSide;

namespace
{
    std::unique_ptr<QApplication> application;
    std::unique_ptr<IconProvider> icons;

    /// 工具按钮的中文名，顺序与工具表同解；这一份是照需求第五节抄来的独立期望值
    constexpr std::array<std::string_view, 14> kToolLabels = {"选择", "矩形", "椭圆", "箭头",     "画笔",   "高亮", "马赛克",
                                                              "文字", "序号", "直线", "高斯模糊", "橡皮擦", "折线", "放大镜"};

    /// 工具按钮该在提示里带上的字母键位，同样是一份独立抄来的期望值：与 Gui/Controls/AppShortcuts.h 那份清册的默认那颗交叉核对
    constexpr std::array<std::string_view, 14> kToolShortcuts = {"V", "R", "E", "A", "P", "H", "M", "T", "N", "L", "B", "X", "G", "F"};

    /// 动作按钮的中文名，按这一排上从左到右的实际次序抄一份：一次性动作组在前，离开界面组在后
    constexpr std::array<std::string_view, 8> kActionLabels = {"美化分享", "识别文字", "识别二维码", "隐私打码", "Bug 报告",
                                                              "复制到剪贴板", "保存为文件", "固定到屏幕"};

    /// 一次性动作组：点一下就走完，不改变下一笔画什么
    constexpr std::array<std::string_view, 5> kOneShotActionLabels = {"美化分享", "识别文字", "识别二维码", "隐私打码", "Bug 报告"};

    /// 离开界面那一组：复制、保存、固定之后就是关闭
    constexpr std::array<std::string_view, 3> kExitActionLabels = {"复制到剪贴板", "保存为文件", "固定到屏幕"};

    /// 全 1920x1080、原点的可用区，几何用例的默认舞台
    constexpr QRect kScreen{0, 0, 1920, 1080};

    QString text(std::string_view value)
    {
        return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
    }

    /**
     * @brief 工具栏控件用例的夹具
     * @details 工具栏要真建控件、真点按钮，因此需要 QApplication 与已经接好的图标供给器。
     */
    class ToolbarFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝，
            // 而 QCoreApplication::applicationDirPath() 这类调用是在装置函数返回之后才读它们。
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestAnnotationToolbar";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
            // 颜色菜单是 Gui::Menu：本进程的第二套夹具不再新建应用，因此这里装一次就够
            GyanisScribe::Gui::SquircleStyle::install();
            icons                       = std::make_unique<IconProvider>();
            // 描边色钉死成深色，不让它跟着本机深浅色走：本机是深色主题时默认描边就是白，
            // 「白色色块有没有画边框」就变成拿白对白判，永远成立
            icons->setTintColor(QColor{20, 20, 20});
        }

        static void TearDownTestSuite()
        {
            icons.reset();
            application.reset();
        }

        void SetUp() override
        {
            // 每条用例一份自己的 INI：ctest 并行时每个用例是一个独立进程，
            // 共用一份配置的话「最近使用颜色」那条写进去会读到别人写的值
            const auto *info = ::testing::UnitTest::GetInstance()->current_test_info();
            m_iniPath        = std::filesystem::temp_directory_path() / std::format("GyanisScribe-Toolbar-{}-{}.ini", info->test_suite_name(), info->name());
            std::error_code ignored;
            std::filesystem::remove(m_iniPath, ignored);
            m_settings = std::make_unique<SettingsStore>(m_iniPath);
        }

        void TearDown() override
        {
            // 先放 store（它会冲刷配置），再删文件
            m_settings.reset();
            std::error_code ignored;
            std::filesystem::remove(m_iniPath, ignored);
        }

        /// 本用例独占的配置文件与 store，工具栏的最近使用颜色就落在这里
        std::filesystem::path          m_iniPath;
        std::unique_ptr<SettingsStore> m_settings;

        /// 工具栏每条信号的落地处，用例按「谁发了几次」判接线是否成环
        struct SignalLog
        {
            std::vector<ToolKind> tools;            ///< toolChanged 收到的工具
            std::vector<QColor>   colors;           ///< colorChanged 收到的颜色
            std::vector<int>      widths;           ///< widthChanged 收到的线宽
            std::vector<int>      fontSizes;        ///< fontSizeChanged 收到的字号
            std::vector<int>      fillStyles;       ///< fillStyleChanged 收到的填充档
            std::vector<int>      lineStyles;       ///< lineStyleChanged 收到的线型档
            std::vector<int>      roundedRects;     ///< roundedRectChanged 收到的开关（1 开 0 关）
            std::vector<int>      doubleHeaded;     ///< doubleHeadedChanged 收到的开关（1 开 0 关）
            std::vector<int>      arrowReversed;    ///< arrowReversedChanged 收到的开关（1 开 0 关）
            std::vector<int>      ellipticals;      ///< ellipticalChanged 收到的开关（1 椭圆 0 矩形）
            std::vector<int>      strokeSteps;      ///< textStrokeColorStepChanged 收到的档（0 自动、1 白、2 黑）
            std::vector<int>      outlineWidths;    ///< textOutlineWidthStepChanged 收到的档（0 细、1 中、2 粗）
            std::vector<int>      plateSteps;       ///< textPlateColorStepChanged 收到的档（0 自动、1 白、2 黑、3 用标注色）
            std::vector<int>      numberGroups;     ///< numberGroupChanged 收到的组号（1..3）
            std::vector<int>      mosaicBlockSizes; ///< mosaicBlockSizeChanged 收到的粒度
            std::vector<int>      highlightAlphas;  ///< highlightAlphaChanged 收到的透明度
            std::vector<int>      highlightWidths;  ///< highlightWidthFactorChanged 收到的加宽倍数
            std::vector<int>      arrowHeadStyles;  ///< arrowHeadStyleChanged 收到的款式（0 实心、1 空心、2 开口）
            std::vector<double>   arrowHeadScales;  ///< arrowHeadScaleChanged 收到的大小倍数
            std::vector<QString>  fontFamilies;     ///< fontFamilyChanged 收到的字体族
            std::vector<int>      textBolds;        ///< textBoldChanged 收到的开关（1 开 0 关）
            std::vector<int>      textItalics;      ///< textItalicChanged 收到的开关（1 开 0 关）
            std::vector<int>      textOutlines;     ///< textOutlineChanged 收到的开关（1 开 0 关）
            std::vector<int>      textBackgrounds;  ///< textBackgroundChanged 收到的开关（1 开 0 关）
            int                   actions{};        ///< 八个动作按钮的合计触发次数
            int                   undo{};           ///< undoClicked 次数
            int                   redo{};           ///< redoClicked 次数
            int                   closes{};         ///< closeClicked 次数
        };

        /// 建一把工具栏，并把它的每条信号都记进 log
        [[nodiscard]] std::unique_ptr<AnnotationToolbar> makeToolbarLogged(SignalLog &log)
        {
            auto toolbar = std::make_unique<AnnotationToolbar>(*m_settings, *icons);
            QObject::connect(toolbar.get(), &AnnotationToolbar::toolChanged, [&log](ToolKind kind) { log.tools.push_back(kind); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::colorChanged, [&log](const QColor &color) { log.colors.push_back(color); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::widthChanged, [&log](int width) { log.widths.push_back(width); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::fontSizeChanged, [&log](int fontSize) { log.fontSizes.push_back(fontSize); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::fillStyleChanged, [&log](int style) { log.fillStyles.push_back(style); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::lineStyleChanged, [&log](int style) { log.lineStyles.push_back(style); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::roundedRectChanged, [&log](bool enabled) { log.roundedRects.push_back(enabled ? 1 : 0); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::doubleHeadedChanged, [&log](bool enabled) { log.doubleHeaded.push_back(enabled ? 1 : 0); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::arrowReversedChanged, [&log](bool enabled) { log.arrowReversed.push_back(enabled ? 1 : 0); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::ellipticalChanged, [&log](bool enabled) { log.ellipticals.push_back(enabled ? 1 : 0); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::textStrokeColorStepChanged, [&log](int step) { log.strokeSteps.push_back(step); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::textOutlineWidthStepChanged, [&log](int step) { log.outlineWidths.push_back(step); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::textPlateColorStepChanged, [&log](int step) { log.plateSteps.push_back(step); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::numberGroupChanged, [&log](int group) { log.numberGroups.push_back(group); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::mosaicBlockSizeChanged, [&log](int blockSize) { log.mosaicBlockSizes.push_back(blockSize); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::highlightAlphaChanged, [&log](int alpha) { log.highlightAlphas.push_back(alpha); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::highlightWidthFactorChanged, [&log](int factor) { log.highlightWidths.push_back(factor); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::arrowHeadStyleChanged, [&log](int style) { log.arrowHeadStyles.push_back(style); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::arrowHeadScaleChanged, [&log](double scale) { log.arrowHeadScales.push_back(scale); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::fontFamilyChanged, [&log](const QString &family) { log.fontFamilies.push_back(family); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::textBoldChanged, [&log](bool enabled) { log.textBolds.push_back(enabled ? 1 : 0); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::textItalicChanged, [&log](bool enabled) { log.textItalics.push_back(enabled ? 1 : 0); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::textOutlineChanged, [&log](bool enabled) { log.textOutlines.push_back(enabled ? 1 : 0); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::textBackgroundChanged, [&log](bool enabled) { log.textBackgrounds.push_back(enabled ? 1 : 0); });
            QObject::connect(toolbar.get(), &AnnotationToolbar::undoClicked, [&log] { ++log.undo; });
            QObject::connect(toolbar.get(), &AnnotationToolbar::redoClicked, [&log] { ++log.redo; });
            QObject::connect(toolbar.get(), &AnnotationToolbar::closeClicked, [&log] { ++log.closes; });
            for (auto signal: {&AnnotationToolbar::copyClicked, &AnnotationToolbar::saveClicked, &AnnotationToolbar::shareClicked, &AnnotationToolbar::pinClicked,
                               &AnnotationToolbar::ocrClicked, &AnnotationToolbar::scanClicked, &AnnotationToolbar::privacyClicked, &AnnotationToolbar::bugReportClicked})
            {
                QObject::connect(toolbar.get(), signal, [&log] { ++log.actions; });
            }
            return toolbar;
        }

        /// 建一把工具栏并把布局跑实：按钮几何要有真值，滚轮的落点才算得出来
        [[nodiscard]] std::unique_ptr<AnnotationToolbar> makeToolbarLaidOut(SignalLog &log)
        {
            auto toolbar = makeToolbarLogged(log);
            // 隐藏的窗口上布局不给子控件算位置（全是 (0,0)+sizeHint 叠成一堆），show 才走一遍 doLayout；
            // WA_DontShowOnScreen 让这一趟不真的往桌面上落一块窗
            toolbar->setAttribute(Qt::WA_DontShowOnScreen);
            toolbar->show();
            return toolbar;
        }

        /// 按无障碍名称找按钮：名称是需求的可访问性契约，用它定位比记序号更稳
        [[nodiscard]] static QToolButton *buttonByLabel(const AnnotationToolbar &toolbar, std::string_view label)
        {
            for (auto *button: toolbar.findChildren<QToolButton *>())
            {
                if (button->accessibleName() == text(label))
                {
                    return button;
                }
            }
            return nullptr;
        }

        /// 展开颜色菜单：面板挂在 aboutToShow 上现建，不发这一下，菜单里那几格按钮还不存在
        [[nodiscard]] static QMenu *openColorMenu(AnnotationToolbar &toolbar)
        {
            auto *menu = toolbar.findChild<QMenu *>(QStringLiteral("annotationColorMenu"));
            if (menu != nullptr)
            {
                // 直接发信号而不真把菜单弹出来：用例不需要窗口，也不该让一枚浮层抢走焦点
                QMetaObject::invokeMethod(menu, "aboutToShow", Qt::DirectConnection);
            }
            return menu;
        }

        /// 往工具栏投一条滚轮事件：落点是窗口内坐标，角度增量按 Qt 的缺省档给 120 的整数倍
        static void wheelOn(QWidget &target, const QPoint &localPoint, const int angleDeltaY)
        {
            const QPointF local{localPoint};
            const QPointF global{target.mapToGlobal(localPoint)};
            QWheelEvent   event{local, global, QPoint{}, QPoint{0, angleDeltaY}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false};
            QApplication::sendEvent(&target, &event);
        }

        /// 按「本名或本名：后缀」找参数控件：开关类按钮随状态改名（「填充：实心」这类），精确名会漏
        [[nodiscard]] static QWidget *namedControl(const AnnotationToolbar &toolbar, const std::string_view base)
        {
            const auto expected = text(base);
            for (auto *widget: toolbar.findChildren<QWidget *>())
            {
                const auto name = widget->accessibleName();
                if (name == expected || name.startsWith(expected + QStringLiteral("：")))
                {
                    return widget;
                }
            }
            return nullptr;
        }
    };


    /**
     * @brief 参数控件跟着工具收放：每一档只留画出来的东西用得上的那几枚
     * @details 全常显会把工具栏撑到两千多像素（实测 2374），
     *          窄屏上右端的动作按钮整排落在屏外。下面这份表是照 AnnotationShape.h 各字段注释
     *          （「仅 X 用」）独立抄来的期望值：与实现里那份名单交叉核对，改了一处漏了另一处才会红。
     */
    TEST_F(ToolbarFixture, ContextSectionsFollowTheActiveTool)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLaidOut(log);

        // 全部参数控件的名单（按无障碍名）；每档工具下，表里没写「看得见」的都该收起来
        const std::array<std::string_view, 22> allControls = {"线宽",       "填充",     "圆角",     "线型",     "双向箭头", "反向箭头", "椭圆形状", "马赛克粒度",
                                                              "高亮透明度", "高亮加宽", "箭头样式", "箭头大小", "字体",     "字号",     "粗体",     "斜体",
                                                              "描边",       "描边色",   "描边粗细", "计数组",   "背景",     "底板色"};
        struct Expectation
        {
            ToolKind                      tool;
            std::vector<std::string_view> visible;
        };
        const std::vector<Expectation> expectations = {
                {ToolKind::Select, {}},
                {ToolKind::Rectangle, {"线宽", "填充", "圆角", "线型"}},
                {ToolKind::Ellipse, {"线宽", "填充", "线型"}},
                {ToolKind::Arrow, {"线宽", "线型", "双向箭头", "反向箭头", "箭头样式", "箭头大小"}},
                {ToolKind::Pen, {"线宽", "线型"}},
                {ToolKind::Highlight, {"线宽", "椭圆形状", "高亮透明度", "高亮加宽"}},
                {ToolKind::Mosaic, {"椭圆形状", "马赛克粒度"}},
                {ToolKind::Text, {"字体", "字号", "粗体", "斜体", "描边", "背景"}},
                {ToolKind::Number, {"字号", "计数组"}},
                {ToolKind::Line, {"线宽", "线型"}},
                {ToolKind::Blur, {"椭圆形状"}},
                {ToolKind::Eraser, {"线宽", "椭圆形状"}},
                {ToolKind::Polyline, {"线宽", "线型"}},
                {ToolKind::Magnifier, {"线宽", "线型"}},
        };

        for (const auto &entry: expectations)
        {
            toolbar->setActiveTool(entry.tool);
            for (const auto &name: allControls)
            {
                auto *control = namedControl(*toolbar, name);
                ASSERT_NE(control, nullptr) << "工具栏上没有「" << std::string{name} << "」这一枚，名单已经过期";
                const auto wanted = std::find(entry.visible.begin(), entry.visible.end(), name) != entry.visible.end();
                EXPECT_EQ(!control->isHidden(), wanted) << "工具序号 " << static_cast<int>(entry.tool) << " 下「" << std::string{name} << "」的显隐与表不同解";
            }
        }
    }

    /**
     * @brief 文字工具的两个开关把各自的子档带出来：描边开门才摆描边色/描边粗细、底板开门才摆底板色
     * @details 子档改不了「关着的主开关」的任何东西，常摆着只会让人点了以为没反应；
     *          收放在 setTextOutline/setTextBackground 里与按钮态一起走，这条钉的是那条接线。
     */
    TEST_F(ToolbarFixture, TextSwitchesRevealTheirSubOptions)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLaidOut(log);
        toolbar->setActiveTool(ToolKind::Text);

        auto *strokeColor  = namedControl(*toolbar, "描边色");
        auto *outlineWidth = namedControl(*toolbar, "描边粗细");
        auto *plateColor   = namedControl(*toolbar, "底板色");
        ASSERT_NE(strokeColor, nullptr);
        ASSERT_NE(outlineWidth, nullptr);
        ASSERT_NE(plateColor, nullptr);
        EXPECT_TRUE(strokeColor->isHidden()) << "描边关着，描边色却摆着";
        EXPECT_TRUE(outlineWidth->isHidden());
        EXPECT_TRUE(plateColor->isHidden()) << "底板关着，底板色却摆着";

        toolbar->setTextOutline(true);
        EXPECT_FALSE(strokeColor->isHidden()) << "描边开了，描边色该跟着出来";
        EXPECT_FALSE(outlineWidth->isHidden());
        EXPECT_TRUE(plateColor->isHidden()) << "底板还关着，别把底板色也带出来";

        toolbar->setTextBackground(true);
        EXPECT_FALSE(plateColor->isHidden()) << "底板开了，底板色该跟着出来";

        toolbar->setTextOutline(false);
        EXPECT_TRUE(strokeColor->isHidden()) << "描边又关了，子档该收回去";
        EXPECT_TRUE(outlineWidth->isHidden());
    }

    /**
     * @brief 钉住工具栏的紧凑档参数
     * @details 只改宽度契约会被「当前已经低于 1536」骗过去；这一条直接量布局与图标，
     *          没有收档之前必红。
     */
    TEST_F(ToolbarFixture, ToolbarUsesTheCompactMetrics)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLaidOut(log);

        auto *layout = qobject_cast<QHBoxLayout *>(toolbar->layout());
        ASSERT_NE(layout, nullptr);
        EXPECT_EQ(layout->contentsMargins().left(), GyanisScribe::Gui::kSpacingTiny);
        EXPECT_EQ(layout->spacing(), GyanisScribe::Gui::kSpacingHairline);

        auto *button = toolbar->toolButtonAt(0);
        ASSERT_NE(button, nullptr);
        // 宏实参里不用花括号：逗号会被 GoogleTest 当成两个参数拆开（既有踩坑记录）。
        // 图标取 16：紧凑档下按钮缩到 22，16 是 Lucide 的原生网格，笔画最清楚
        EXPECT_EQ(button->iconSize(), QSize(16, 16));
    }

    /**
     * @brief 套上真实浅色样式表量最宽一档
     * @details 旧判据没有套 QSS，量到的是布局原始值；用户看到的是 QSS 把按钮档叠上去之后的宽度。
     *          这里用当前主题样式表量真正的屏上宽度，并把门槛从 1920 收到 1536。
     */
    TEST_F(ToolbarFixture, EveryToolStaysWithinTheCommonScreenWidth)
    {
        struct StyleSheetGuard
        {
            QString previous;
            ~StyleSheetGuard()
            {
                application->setStyleSheet(previous);
            }
        } guard{application->styleSheet()};
        application->setStyleSheet(GyanisScribe::Gui::ThemeManager::styleSheetFor(GyanisScribe::Gui::ThemeKind::Light));

        SignalLog log;
        auto      toolbar = makeToolbarLaidOut(log);
        toolbar->ensurePolished();
        toolbar->adjustSize();

        for (const auto &entry: GyanisScribe::Gui::kToolTable)
        {
            toolbar->setActiveTool(std::get<0>(entry));
            EXPECT_LE(toolbar->sizeHint().width(), 1536) << "「" << std::string{std::get<2>(entry)} << "」档工具栏宽度 " << toolbar->sizeHint().width();
        }

        toolbar->setActiveTool(ToolKind::Text);
        toolbar->setTextOutline(true);
        toolbar->setTextBackground(true);
        EXPECT_LE(toolbar->sizeHint().width(), 1536) << "文字全开档（最宽一档）超过 1536：" << toolbar->sizeHint().width();
    }


    /**
     * @brief 钉住填充按钮：点一下走一档（无 → 半透明 → 实心 → 无），提示与无障碍名跟着这一档走
     * @details 一枚图标说不清现在是哪一档，所以提示就是它的读数：三档各点一次，提示要三种都对得上。
     */
    TEST_F(ToolbarFixture, FillButtonCyclesAndNamesTheCurrentStyle)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "填充");
        ASSERT_NE(button, nullptr) << "工具栏上找不到填充按钮";

        EXPECT_EQ(toolbar->currentFillStyle(), 0) << "起点该是「无」";
        button->click();
        EXPECT_EQ(toolbar->currentFillStyle(), 1);
        EXPECT_EQ(log.fillStyles, std::vector<int>{1}) << "走了一档却没把信号发出去";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("填充：半透明")) << "提示没跟上当前档";

        button->click();
        EXPECT_EQ(toolbar->currentFillStyle(), 2);
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("填充：实心"));

        button->click();
        EXPECT_EQ(toolbar->currentFillStyle(), 0) << "三档之后该回到「无」";
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("填充：无")) << "无障碍名没跟上当前档";
    }

    /**
     * @brief 钉住双向箭头开关：点一下开、再点一下关，按下态、提示与信号三者同解
     * @details 与「填充」那种走档按钮不同，这是个保持按下态的开关：按钮的 checked、工具栏读数
     *          与发出去的信号必须同时翻，否则按钮按着、画出来却还是单头。
     */
    TEST_F(ToolbarFixture, DoubleArrowButtonTogglesAndNamesTheState)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "双向箭头");
        ASSERT_NE(button, nullptr) << "工具栏上找不到双向箭头按钮";

        EXPECT_FALSE(toolbar->currentDoubleHeaded()) << "起点该是关";
        EXPECT_FALSE(button->isChecked()) << "起点按钮该是弹起态";

        button->click();
        EXPECT_TRUE(toolbar->currentDoubleHeaded());
        EXPECT_EQ(log.doubleHeaded, std::vector<int>{1}) << "开了却没把信号发出去";
        EXPECT_TRUE(button->isChecked()) << "开关开了按钮却没保持按下";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("双向箭头：开")) << "提示没跟上开关";

        button->click();
        EXPECT_FALSE(toolbar->currentDoubleHeaded());
        EXPECT_EQ(log.doubleHeaded, (std::vector<int>{1, 0}));
        EXPECT_FALSE(button->isChecked()) << "关掉之后按钮还按着";
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("双向箭头：关")) << "无障碍名没跟上开关";
    }

    /**
     * @brief 钉住反向箭头开关：点一下开、再点一下关，按下态、提示与信号三者同解
     * @details 与双向那一枚同为保持按下态的开关，但两档各自记账：开反向不该把双向弹掉，
     *          否则用户「先开双向再开反向」这一步就偷偷改了两个参数。
     */
    TEST_F(ToolbarFixture, ReversedArrowButtonTogglesAndNamesTheState)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "反向箭头");
        ASSERT_NE(button, nullptr) << "工具栏上找不到反向箭头按钮";

        EXPECT_FALSE(toolbar->currentArrowReversed()) << "起点该是关";
        EXPECT_FALSE(button->isChecked()) << "起点按钮该是弹起态";

        button->click();
        EXPECT_TRUE(toolbar->currentArrowReversed());
        EXPECT_EQ(log.arrowReversed, std::vector<int>{1}) << "开了却没把信号发出去";
        EXPECT_TRUE(button->isChecked()) << "开关开了按钮却没保持按下";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("反向箭头：开")) << "提示没跟上开关";

        button->click();
        EXPECT_FALSE(toolbar->currentArrowReversed());
        EXPECT_EQ(log.arrowReversed, (std::vector<int>{1, 0}));
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("反向箭头：关")) << "无障碍名没跟上开关";

        // 两档独立：开反向不动双向，开双向也不动反向
        button->click();
        auto *doubleButton = buttonByLabel(*toolbar, "双向箭头");
        ASSERT_NE(doubleButton, nullptr);
        doubleButton->click();
        EXPECT_TRUE(toolbar->currentArrowReversed()) << "开双向把反向偷偷关掉了";
        EXPECT_TRUE(toolbar->currentDoubleHeaded());
    }

    /**
     * @brief 钉住马赛克粒度按钮：点一下走一档（中 → 粗 → 细 → 中），提示与无障碍名跟着读数走
     * @details 与填充同一套口径：一枚图标说不清现在是哪一档，提示就是它的读数。
     */
    TEST_F(ToolbarFixture, MosaicGrainButtonCyclesAndNamesTheStep)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "马赛克粒度");
        ASSERT_NE(button, nullptr) << "工具栏上找不到马赛克粒度按钮";

        EXPECT_EQ(toolbar->currentMosaicBlockSize(), 12) << "起点该是「中」12";
        button->click();
        EXPECT_EQ(toolbar->currentMosaicBlockSize(), 20);
        EXPECT_EQ(log.mosaicBlockSizes, std::vector<int>{20}) << "走了一档却没把信号发出去";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("马赛克粒度：粗")) << "提示没跟上当前档";

        button->click();
        EXPECT_EQ(toolbar->currentMosaicBlockSize(), 8);
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("马赛克粒度：细"));

        button->click();
        EXPECT_EQ(toolbar->currentMosaicBlockSize(), 12) << "三档之后该回到「中」";
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("马赛克粒度：中")) << "无障碍名没跟上当前档";
    }

    /**
     * @brief 钉住圆角开关：保持按下态的开关，提示与信号一起走
     */
    TEST_F(ToolbarFixture, RoundedRectTogglesAndNamesTheState)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "圆角");
        ASSERT_NE(button, nullptr) << "工具栏上找不到圆角按钮";

        EXPECT_FALSE(toolbar->currentRoundedRect()) << "起点该是关";
        button->click();
        EXPECT_TRUE(toolbar->currentRoundedRect());
        EXPECT_EQ(log.roundedRects, std::vector<int>{1}) << "开了却没把信号发出去";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("圆角：开")) << "提示没跟上";

        button->click();
        EXPECT_FALSE(toolbar->currentRoundedRect());
        EXPECT_EQ(log.roundedRects, (std::vector<int>{1, 0}));
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("圆角：关"));
    }

    /**
     * @brief 钉住椭圆形状开关：保持按下态的开关，提示与信号一起走
     */
    TEST_F(ToolbarFixture, EllipticalTogglesAndNamesTheState)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "椭圆形状");
        ASSERT_NE(button, nullptr) << "工具栏上找不到椭圆形状按钮";

        EXPECT_FALSE(toolbar->currentElliptical()) << "起点该是矩形档";
        button->click();
        EXPECT_TRUE(toolbar->currentElliptical());
        EXPECT_EQ(log.ellipticals, std::vector<int>{1}) << "开起来却没把信号发出去";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("椭圆形状：椭圆")) << "提示没跟上";

        button->click();
        EXPECT_FALSE(toolbar->currentElliptical());
        EXPECT_EQ(log.ellipticals, (std::vector<int>{1, 0}));
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("椭圆形状：矩形")) << "无障碍名没跟上";
    }

    /**
     * @brief 钉住描边色按钮的三档循环：自动 → 白 → 黑 → 自动，提示与无障碍名跟着读数走
     */
    TEST_F(ToolbarFixture, StrokeColorButtonCyclesAndNamesTheStep)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "描边色");
        ASSERT_NE(button, nullptr) << "工具栏上找不到描边色按钮";

        EXPECT_EQ(toolbar->currentTextStrokeColorStep(), 0) << "起点该是「自动」";
        button->click();
        EXPECT_EQ(toolbar->currentTextStrokeColorStep(), 1);
        EXPECT_EQ(log.strokeSteps, std::vector<int>{1}) << "走了一档却没把信号发出去";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("描边色：白")) << "提示没跟上当前档";

        button->click();
        EXPECT_EQ(toolbar->currentTextStrokeColorStep(), 2);
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("描边色：黑"));

        button->click();
        EXPECT_EQ(toolbar->currentTextStrokeColorStep(), 0) << "三档之后该回到「自动」";
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("描边色：自动")) << "无障碍名没跟上当前档";
    }

    /**
     * @brief 钉住描边粗细按钮的三档循环：起点「中」（与旧的写死值同解），信号与提示一起走
     * @details 起点档必须落在中档：这一格出现之前只有一种厚度，起点挪走等于把老图样重画成别的粗细。
     */
    TEST_F(ToolbarFixture, TextOutlineWidthButtonCyclesAndNamesTheStep)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "描边粗细");
        ASSERT_NE(button, nullptr) << "工具栏上找不到描边粗细按钮";

        EXPECT_EQ(toolbar->currentTextOutlineWidthStep(), 1) << "起点该是「中」：与这一格出现之前的写死值同解";
        button->click();
        EXPECT_EQ(toolbar->currentTextOutlineWidthStep(), 2);
        EXPECT_EQ(log.outlineWidths, std::vector<int>{2}) << "走了一档却没把信号发出去";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("描边粗细：粗")) << "提示没跟上当前档";

        button->click();
        EXPECT_EQ(toolbar->currentTextOutlineWidthStep(), 0);
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("描边粗细：细"));

        button->click();
        EXPECT_EQ(toolbar->currentTextOutlineWidthStep(), 1) << "三档之后该回到「中」";
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("描边粗细：中")) << "无障碍名没跟上当前档";
    }

    /**
     * @brief 钉住底板色按钮的四档循环：起点「自动」，白 / 黑 / 用标注色各占一档
     * @details 比描边色多出的那一档「用标注色」是本形状那支色当底板，字身跟着换成反差色；
     *          读数写在提示里，因为按钮上那一枚图标说不出现在是哪一色。
     */
    TEST_F(ToolbarFixture, TextPlateColorButtonCyclesAndNamesTheStep)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "底板色");
        ASSERT_NE(button, nullptr) << "工具栏上找不到底板色按钮";

        EXPECT_EQ(toolbar->currentTextPlateColorStep(), 0) << "起点该是「自动」：与这一格出现之前同解";
        button->click();
        EXPECT_EQ(toolbar->currentTextPlateColorStep(), 1);
        EXPECT_EQ(log.plateSteps, std::vector<int>{1}) << "走了一档却没把信号发出去";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("底板色：白")) << "提示没跟上当前档";

        button->click();
        EXPECT_EQ(toolbar->currentTextPlateColorStep(), 2);
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("底板色：黑"));

        button->click();
        EXPECT_EQ(toolbar->currentTextPlateColorStep(), 3);
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("底板色：跟随标注色"));

        button->click();
        EXPECT_EQ(toolbar->currentTextPlateColorStep(), 0) << "四档之后该回到「自动」";
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("底板色：自动")) << "无障碍名没跟上当前档";
    }

    /**
     * @brief 钉住计数组按钮的三档循环：第 1 组 → 第 2 组 → 第 3 组 → 第 1 组
     */
    TEST_F(ToolbarFixture, NumberGroupButtonCyclesAndNamesTheStep)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "计数组");
        ASSERT_NE(button, nullptr) << "工具栏上找不到计数组按钮";

        EXPECT_EQ(toolbar->currentNumberGroup(), 1) << "起点该是第 1 组";
        button->click();
        EXPECT_EQ(toolbar->currentNumberGroup(), 2);
        EXPECT_EQ(log.numberGroups, std::vector<int>{2}) << "走了一档却没把信号发出去";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("计数组：第 2 组")) << "提示没跟上当前档";

        button->click();
        EXPECT_EQ(toolbar->currentNumberGroup(), 3);
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("计数组：第 3 组"));

        button->click();
        EXPECT_EQ(toolbar->currentNumberGroup(), 1) << "三档之后该回到第 1 组";
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("计数组：第 1 组")) << "无障碍名没跟上当前档";
    }

    /**
     * @brief 钉住线型按钮的三档循环：起点「实线」（与旧写法同解），信号与提示一起走
     */
    TEST_F(ToolbarFixture, LineStyleButtonCyclesAndNamesTheStep)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "线型");
        ASSERT_NE(button, nullptr) << "工具栏上找不到线型按钮";

        EXPECT_EQ(toolbar->currentLineStyle(), 0) << "起点该是「实线」：这一格出现之前只有这一档";
        button->click();
        EXPECT_EQ(toolbar->currentLineStyle(), 1);
        EXPECT_EQ(log.lineStyles, std::vector<int>{1}) << "走了一档却没把信号发出去";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("线型：虚线")) << "提示没跟上当前档";

        button->click();
        EXPECT_EQ(toolbar->currentLineStyle(), 2);
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("线型：点线"));

        button->click();
        EXPECT_EQ(toolbar->currentLineStyle(), 0) << "三档之后该回到「实线」";
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("线型：实线")) << "无障碍名没跟上当前档";
    }

    /**
     * @brief 钉住高亮透明度按钮：点一下走一档（中 → 重 → 轻 → 中）
     */
    TEST_F(ToolbarFixture, HighlightAlphaButtonCyclesAndNamesTheStep)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "高亮透明度");
        ASSERT_NE(button, nullptr) << "工具栏上找不到高亮透明度按钮";

        EXPECT_EQ(toolbar->currentHighlightAlpha(), 110) << "起点该是「中」110";
        button->click();
        EXPECT_EQ(toolbar->currentHighlightAlpha(), 170);
        EXPECT_EQ(log.highlightAlphas, std::vector<int>{170}) << "走了一档却没把信号发出去";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("高亮透明度：重")) << "提示没跟上当前档";

        button->click();
        EXPECT_EQ(toolbar->currentHighlightAlpha(), 60);
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("高亮透明度：轻"));

        button->click();
        EXPECT_EQ(toolbar->currentHighlightAlpha(), 110) << "三档之后该回到「中」";
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("高亮透明度：中")) << "无障碍名没跟上当前档";
    }

    /**
     * @brief 钉住高亮加宽按钮的三档循环：起点「中」=4（与旧写死值同解），信号与提示一起走
     */
    TEST_F(ToolbarFixture, HighlightWidthButtonCyclesAndNamesTheStep)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "高亮加宽");
        ASSERT_NE(button, nullptr) << "工具栏上找不到高亮加宽按钮";

        EXPECT_EQ(toolbar->currentHighlightWidthFactor(), 4) << "起点该是「中」4：与这一格出现之前的写死值同解，老图样不受影响";
        button->click();
        EXPECT_EQ(toolbar->currentHighlightWidthFactor(), 8);
        EXPECT_EQ(log.highlightWidths, std::vector<int>{8}) << "走了一档却没把信号发出去";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("高亮加宽：宽")) << "提示没跟上当前档";

        button->click();
        EXPECT_EQ(toolbar->currentHighlightWidthFactor(), 2);
        button->click();
        EXPECT_EQ(toolbar->currentHighlightWidthFactor(), 4) << "三档之后该回到「中」";
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("高亮加宽：中")) << "无障碍名没跟上当前档";
    }

    /**
     * @brief 钉住箭头款式按钮的三档循环：起点「实心」（与旧写法同解），信号与提示一起走
     */
    TEST_F(ToolbarFixture, ArrowHeadStyleButtonCyclesAndNamesTheStep)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "箭头样式");
        ASSERT_NE(button, nullptr) << "工具栏上找不到箭头样式按钮";

        EXPECT_EQ(toolbar->currentArrowHeadStyle(), 0) << "起点该是「实心」：这一格出现之前只有这一档";
        button->click();
        EXPECT_EQ(toolbar->currentArrowHeadStyle(), 1);
        EXPECT_EQ(log.arrowHeadStyles, std::vector<int>{1}) << "走了一档却没把信号发出去";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("箭头样式：空心")) << "提示没跟上当前档";

        button->click();
        EXPECT_EQ(toolbar->currentArrowHeadStyle(), 2);
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("箭头样式：开口"));

        button->click();
        EXPECT_EQ(toolbar->currentArrowHeadStyle(), 0) << "三档之后该回到「实心」";
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("箭头样式：实心")) << "无障碍名没跟上当前档";
    }

    /**
     * @brief 钉住箭头大小按钮的三档循环：起点「中」=3.5（与旧写死值同解），信号与提示一起走
     */
    TEST_F(ToolbarFixture, ArrowHeadScaleButtonCyclesAndNamesTheStep)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);
        auto     *button  = buttonByLabel(*toolbar, "箭头大小");
        ASSERT_NE(button, nullptr) << "工具栏上找不到箭头大小按钮";

        EXPECT_EQ(toolbar->currentArrowHeadScale(), 3.5) << "起点该是「中」3.5：与这一格出现之前的写死值同解，老图样不受影响";
        button->click();
        EXPECT_EQ(toolbar->currentArrowHeadScale(), 5.0);
        EXPECT_EQ(log.arrowHeadScales, std::vector<double>{5.0}) << "走了一档却没把信号发出去";
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("箭头大小：大")) << "提示没跟上当前档";

        button->click();
        EXPECT_EQ(toolbar->currentArrowHeadScale(), 2.5);
        EXPECT_EQ(button->toolTip(), QString::fromUtf8("箭头大小：小"));

        button->click();
        EXPECT_EQ(toolbar->currentArrowHeadScale(), 3.5) << "三档之后该回到「中」";
        EXPECT_EQ(button->accessibleName(), QString::fromUtf8("箭头大小：中")) << "无障碍名没跟上当前档";
    }

    /**
     * @brief 钉住文字样式三件：字体下拉换族发信号，粗体/斜体是保持按下态的开关
     * @details 字体族从本机字体库里现取一个与当前不同的：写死家族名在别的机器上可能落到同一个
     *          替代字体上，信号那格就验不出东西。
     */
    TEST_F(ToolbarFixture, TextStyleControlsDriveTheSignals)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);

        auto *fontCombo = toolbar->findChild<QFontComboBox *>();
        ASSERT_NE(fontCombo, nullptr) << "工具栏上找不到字体下拉";
        const auto families = QFontDatabase::families();
        ASSERT_GE(families.size(), 2) << "这台机器只有一个字体家族，换族无从验起";
        QString other;
        for (const auto &family: families)
        {
            if (family != fontCombo->currentFont().family())
            {
                other = family;
                break;
            }
        }
        ASSERT_FALSE(other.isEmpty());
        fontCombo->setCurrentFont(QFont{other});
        EXPECT_EQ(toolbar->currentFontFamily(), other);
        ASSERT_EQ(log.fontFamilies.size(), 1) << "换族没把信号发出去";
        EXPECT_EQ(log.fontFamilies.back(), other);

        auto *boldButton = buttonByLabel(*toolbar, "粗体");
        ASSERT_NE(boldButton, nullptr) << "工具栏上找不到粗体按钮";
        EXPECT_FALSE(toolbar->currentTextBold()) << "起点该是常规档";
        boldButton->click();
        EXPECT_TRUE(toolbar->currentTextBold());
        EXPECT_EQ(log.textBolds, std::vector<int>{1}) << "开了却没把信号发出去";
        EXPECT_TRUE(boldButton->isChecked()) << "开关开了按钮却没保持按下";
        EXPECT_EQ(boldButton->toolTip(), QString::fromUtf8("粗体：开")) << "提示没跟上开关";
        boldButton->click();
        EXPECT_FALSE(toolbar->currentTextBold());
        EXPECT_EQ(log.textBolds, (std::vector<int>{1, 0}));

        auto *italicButton = buttonByLabel(*toolbar, "斜体");
        ASSERT_NE(italicButton, nullptr) << "工具栏上找不到斜体按钮";
        EXPECT_FALSE(toolbar->currentTextItalic()) << "起点该是常规档";
        italicButton->click();
        EXPECT_TRUE(toolbar->currentTextItalic());
        EXPECT_EQ(log.textItalics, std::vector<int>{1}) << "开了却没把信号发出去";
        EXPECT_EQ(italicButton->toolTip(), QString::fromUtf8("斜体：开")) << "提示没跟上开关";
        italicButton->click();
        EXPECT_FALSE(toolbar->currentTextItalic());
        EXPECT_EQ(italicButton->accessibleName(), QString::fromUtf8("斜体：关")) << "无障碍名没跟上开关";
    }

    /**
     * @brief 钉住描边与背景两个开关：按下态、提示、无障碍名与信号四处同解
     */
    TEST_F(ToolbarFixture, TextEffectTogglesDriveTheSignals)
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);

        auto *outlineButton = buttonByLabel(*toolbar, "描边");
        ASSERT_NE(outlineButton, nullptr) << "工具栏上找不到描边按钮";
        EXPECT_FALSE(toolbar->currentTextOutline()) << "起点该是关";
        outlineButton->click();
        EXPECT_TRUE(toolbar->currentTextOutline());
        EXPECT_EQ(log.textOutlines, std::vector<int>{1}) << "开了却没把信号发出去";
        EXPECT_EQ(outlineButton->toolTip(), QString::fromUtf8("描边：开")) << "提示没跟上开关";
        outlineButton->click();
        EXPECT_FALSE(toolbar->currentTextOutline());
        EXPECT_EQ(outlineButton->accessibleName(), QString::fromUtf8("描边：关")) << "无障碍名没跟上开关";

        auto *backgroundButton = buttonByLabel(*toolbar, "背景");
        ASSERT_NE(backgroundButton, nullptr) << "工具栏上找不到背景按钮";
        EXPECT_FALSE(toolbar->currentTextBackground()) << "起点该是关";
        backgroundButton->click();
        EXPECT_TRUE(toolbar->currentTextBackground());
        EXPECT_EQ(log.textBackgrounds, std::vector<int>{1}) << "开了却没把信号发出去";
        EXPECT_EQ(backgroundButton->toolTip(), QString::fromUtf8("背景：开")) << "提示没跟上开关";
        backgroundButton->click();
        EXPECT_FALSE(toolbar->currentTextBackground());
        EXPECT_EQ(log.textBackgrounds, (std::vector<int>{1, 0}));
    }

} // namespace

/**
 * @brief 钉住「下方有位置就放下方」
 * @details 四个数字全部手算：摆放差 8 像素就会盖住选区边缘，所以断言的是精确矩形，不是「大概在这附近」。
 */
TEST(ToolbarGeometry, SitsBelowSelectionWhenThereIsRoom)
{
    const QRect selection{100, 100, 200, 100};
    const auto  placed = placeToolbar(kScreen, QSize{300, 40}, selection);
    ASSERT_TRUE(placed.has_value()) << placed.error().message;
    // 选区 bottom = 100+100-1 = 199，加 1 再加间距 8 → 208；横向中心 200 减一半宽 150 → 50
    EXPECT_EQ(placed->frame, QRect(50, 208, 300, 40));
    EXPECT_EQ(placed->side, ToolbarSide::Below);
    EXPECT_GE(placed->frame.top(), selection.bottom() + 2) << "浮放的工具栏不许压住选区";
}

/**
 * @brief 钉住「下方放不下就翻上方」
 * @details 选区贴到屏幕下边时工具栏必须出现在上边，翻面之后仍然完整可见、不碰选区。
 */
TEST(ToolbarGeometry, FlipsAboveWhenBottomEdgeHasNoRoom)
{
    const auto selection = QRect{100, 1000, 200, 60};
    const auto placed    = placeToolbar(kScreen, QSize{300, 40}, selection);
    ASSERT_TRUE(placed.has_value()) << placed.error().message;
    // 下方要从 1068 起、高 40 → 1108 超出 1080；上方 = 1000-8-40 = 952
    EXPECT_EQ(placed->side, ToolbarSide::Above);
    EXPECT_EQ(placed->frame, QRect(50, 952, 300, 40));
    EXPECT_LE(placed->frame.bottom(), selection.top() - 1) << "翻到上方之后仍然压住了选区";
    EXPECT_TRUE(kScreen.contains(placed->frame)) << "摆放结果必须整块落在可用区里";
}

/**
 * @brief 钉住横向夹边与宽度收缩
 * @details 靠右边缘的选区会把居中的工具栏推出屏幕，要夹住；屏幕比工具栏还窄时宽度收到可用区宽，
 *          让界面层按宽度自己重排，而不是裁掉几个按钮。
 */
TEST(ToolbarGeometry, ClampsHorizontallyAndShrinksToNarrowScreen)
{
    const auto rightEdge = placeToolbar(kScreen, QSize{300, 40}, QRect{1750, 300, 160, 100});
    ASSERT_TRUE(rightEdge.has_value()) << rightEdge.error().message;
    EXPECT_EQ(rightEdge->frame.left(), 1620) << "屏幕右边只容到 1620，再往右就出界";
    EXPECT_LE(rightEdge->frame.right(), kScreen.right()) << "工具栏被推出屏幕";

    const QRect smallScreen{0, 0, 100, 600};
    const auto  narrow = placeToolbar(smallScreen, QSize{300, 40}, QRect{10, 100, 60, 40});
    ASSERT_TRUE(narrow.has_value()) << narrow.error().message;
    // 比可用区还宽时宽度不夹：夹窄了 Qt 也会把几何保回最小宽，只会让左端更糟。
    // 改成让左边溢出去、右边贴住可用区右边缘——右端是复制、保存、固定、关闭，它们没有快捷键可退
    EXPECT_EQ(narrow->frame.width(), 300) << "宽度不该被夹：布局不会因为 frame 变窄而收缩";
    EXPECT_EQ(narrow->frame.right(), smallScreen.right()) << "溢出时右端没贴住可用区右边缘";
    EXPECT_LT(narrow->frame.left(), smallScreen.left()) << "左边溢出是这条的代价，得让出来";
}

/**
 * @brief 钉住「两侧都放不下时贴更大的一边并夹回屏内」
 * @details 屏幕比「选区加两侧间距」还矮时两个方向都不成立；这时可以压住选区边缘，
 *          但绝不能缺一角——缺角的那几个按钮就点不到了。
 */
TEST(ToolbarGeometry, ClampsIntoScreenWhenNeitherSideFits)
{
    const QRect screen{0, 0, 800, 200};
    const auto  placed = placeToolbar(screen, QSize{300, 90}, QRect{100, 80, 200, 40});
    ASSERT_TRUE(placed.has_value()) << placed.error().message;
    // 下方 128 起、上方 -18，两边都放不下；两个方向的余量都是 72，取平手的下方
    EXPECT_EQ(placed->side, ToolbarSide::Below);
    EXPECT_EQ(placed->frame.top(), 110) << "纵坐标应被夹到可用区下边界内缩一个高度：199+1-90";
    EXPECT_EQ(placed->frame.height(), 90);
    EXPECT_TRUE(screen.contains(placed->frame)) << "夹完之后仍然要整块可见";
}

/**
 * @brief 钉住三个退化入参各自被拒
 * @details 尺寸、选区、可用区为 0 时后面的算术照样能跑，跑出来的是一个看不见的位置；
 *          这类输入必须当场报错而不是往下传，且两类故障的ErrorCode不同。
 */
TEST(ToolbarGeometry, RejectsDegenerateInputs)
{
    const auto badToolbar = placeToolbar(kScreen, QSize{0, 40}, QRect{10, 10, 20, 20});
    ASSERT_FALSE(badToolbar.has_value());
    EXPECT_EQ(badToolbar.error().code, ErrorCode::InvalidArgument);
    EXPECT_NE(badToolbar.error().message.find("sizeHint"), std::string::npos) << badToolbar.error().message;

    const auto badSelection = placeToolbar(kScreen, QSize{300, 40}, QRect{10, 10, 0, 0});
    ASSERT_FALSE(badSelection.has_value());
    EXPECT_EQ(badSelection.error().code, ErrorCode::InvalidArgument);

    const auto badScreen = placeToolbar(QRect{}, QSize{300, 40}, QRect{10, 10, 20, 20});
    ASSERT_FALSE(badScreen.has_value());
    EXPECT_EQ(badScreen.error().code, ErrorCode::ScreenUnavailable) << "屏幕没了不是参数不合法，调用方的处理完全不同";
}

/**
 * @brief 钉住字体下拉不再落回可编辑原生框
 * @details QFontComboBox 的可编辑行编辑会带出白底黑框的方行编辑与系统箭头，和同一排的
 *          QComboBox/QSpinBox 完全两副样子；这里只做选字体，收掉行编辑，自绘文字与 chevron。
 */
TEST_F(ToolbarFixture, FontComboUsesTheCustomNonEditableChrome)
{
    SignalLog  log;
    const auto toolbar = makeToolbarLogged(log);
    auto      *font    = toolbar->findChild<QFontComboBox *>(QStringLiteral("annotationFontCombo"));
    ASSERT_NE(font, nullptr) << "工具栏里没有字体下拉";
    EXPECT_FALSE(font->isEditable()) << "字体下拉又落回可编辑原生框";
    EXPECT_EQ(font->lineEdit(), nullptr) << "字体下拉又带出了原生行编辑方框";
}

/**
 * @brief 钉住工具栏的控件齐全且都带无障碍名称
 * @details 需求要那几件工具、八色加自定义、撤销重做与八个动作，并要每个图标按钮都有 tooltip
 *          与无障碍名称。这条按控件树逐个核，不看布局画得好不好。
 *          tooltip 比无障碍名多一段键位提示：读屏要的是工具本名，眼睛要的是「按哪个键也能切过去」。
 */
TEST_F(ToolbarFixture, ExposesEveryRequiredControlWithAccessibleNames)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    ASSERT_EQ(AnnotationToolbar::toolButtonCount(), kToolLabels.size()) << "工具栏的按钮数要与这份独立写下的标签表同解";
    ASSERT_EQ(kToolLabels.size(), kToolShortcuts.size()) << "两份独立清单长度不同，交叉核对就没做了";
    ASSERT_EQ(toolbar->colorButtonCount(), static_cast<int>(kAnnotationPaletteColors.size()) + 1) << "配置是空的：预设八格加自定义一枚";

    for (std::size_t index = 0; index < kToolLabels.size(); ++index)
    {
        auto *button = toolbar->toolButtonAt(index);
        ASSERT_NE(button, nullptr) << index;
        // 中文名与抄来的清单同解：图标画得出来但名字叫「按钮 3」，读屏的用户还是用不了
        EXPECT_EQ(button->accessibleName(), text(kToolLabels[index])) << index;
        EXPECT_EQ(button->toolTip(), text(kToolLabels[index]) + QStringLiteral(" (") + text(kToolShortcuts[index]) + QStringLiteral(")")) << index;
        EXPECT_TRUE(button->isCheckable()) << index;
        EXPECT_FALSE(button->icon().isNull()) << index << " 没取到图标，图标名拼错或资源没进 qrc";
    }

    // 控件树里不允许有任何没名字的交互控件：这条同时兜住以后加按钮忘了写 tooltip 的情况
    for (auto *button: toolbar->findChildren<QToolButton *>())
    {
        EXPECT_FALSE(button->accessibleName().isEmpty()) << "有个按钮没写无障碍名称";
        EXPECT_FALSE(button->toolTip().isEmpty()) << "有个按钮没写 tooltip";
    }
    for (auto *slider: toolbar->findChildren<QSlider *>())
    {
        EXPECT_FALSE(slider->accessibleName().isEmpty());
    }
    for (auto *combo: toolbar->findChildren<QComboBox *>())
    {
        EXPECT_FALSE(combo->accessibleName().isEmpty());
    }

    for (const auto label: kActionLabels)
    {
        EXPECT_NE(buttonByLabel(*toolbar, label), nullptr) << label;
    }
    EXPECT_NE(buttonByLabel(*toolbar, "撤销（Ctrl+Z）"), nullptr);
    EXPECT_NE(buttonByLabel(*toolbar, "重做（Ctrl+Y）"), nullptr);
}

/**
 * @brief 钉住工具按钮的键位提示跟着清册走：建窗前改过的要读对，建完后改的也要当场跟上
 * @details 按键分派读的是清册，提示若停在写死的那一颗字母上，用户照着屏幕按键就切不动工具——
 *          「改了设置没反应」正是这条要挡的。两截各钉一处：起步就读对，改完当场重排（订阅配置变更）。
 */
TEST_F(ToolbarFixture, ToolKeyHintsFollowTheShortcutRegistry)
{
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Gui::appShortcutKey("Annotation/Pen").toStdString(), QStringLiteral("K")).has_value()) << "写入失败";

    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    auto *pen = buttonByLabel(*toolbar, "画笔");
    ASSERT_NE(pen, nullptr);
    EXPECT_EQ(pen->toolTip(), text("画笔") + QStringLiteral(" (K)")) << "清册里换过的那一档，提示要读换成后的那颗";

    auto *rect = buttonByLabel(*toolbar, "矩形");
    ASSERT_NE(rect, nullptr);
    EXPECT_EQ(rect->toolTip(), text("矩形") + QStringLiteral(" (R)")) << "没改过的那一档该停在默认那颗上";

    // 建完之后再改：不订阅配置变更就停在启动那一刻的旧键上
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Gui::appShortcutKey("Annotation/Rectangle").toStdString(), QStringLiteral("Q")).has_value()) << "写入失败";
    EXPECT_EQ(rect->toolTip(), text("矩形") + QStringLiteral(" (Q)")) << "设置页改完，按钮提示没跟着重排";
}

/**
 * @brief 钉住色板里那格白色仍然画得出边界
 * @details 色块只有填充没有描边时，白色那一格在白底界面上是一片空，用户会当成禁用位；
 *          描边取主题的图标色，所以判据是「图标色真的出现在这一格的位图里」。
 */
TEST_F(ToolbarFixture, WhiteSwatchKeepsAVisibleOutline)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    ASSERT_NE(openColorMenu(*toolbar), nullptr);
    auto *whiteSwatch = buttonByLabel(*toolbar, "颜色 8");
    ASSERT_NE(whiteSwatch, nullptr);
    constexpr int kSwatchEdge = static_cast<int>(GyanisScribe::Gui::IconSize::Medium);
    const auto    bitmap      = whiteSwatch->icon().pixmap(QSize(kSwatchEdge, kSwatchEdge)).toImage().convertToFormat(QImage::Format_ARGB32);
    ASSERT_FALSE(bitmap.isNull());
    ASSERT_GT(bitmap.width(), 0);

    const auto outline = icons->tintColor();
    const auto fill    = kAnnotationPaletteColors[kAnnotationPaletteColors.size() - 1];
    int        outlinePixels{};
    int        fillPixels{};
    for (int y = 0; y < bitmap.height(); ++y)
    {
        const auto *line = reinterpret_cast<const QRgb *>(bitmap.constScanLine(y));
        for (int x = 0; x < bitmap.width(); ++x)
        {
            if (qAlpha(line[x]) == 0)
            {
                continue;
            }
            const auto differenceTo = [pixel = QColor{line[x]}](const QColor &color)
            { return std::abs(pixel.red() - color.red()) + std::abs(pixel.green() - color.green()) + std::abs(pixel.blue() - color.blue()); };
            // 抗锯齿让边缘是混色，判「接近」而不是判相等
            if (differenceTo(outline) <= 8)
            {
                ++outlinePixels;
            }
            if (differenceTo(fill) <= 8)
            {
                ++fillPixels;
            }
        }
    }
    EXPECT_GT(outlinePixels, 0) << "白底上一格没有描边的白色色块等于看不见，用户会以为那一格是禁用的";
    EXPECT_GT(fillPixels, 0) << "色块没填上色板里的颜色";
    // 路径从 1 逻辑像素处起笔，最外圈对直角与圆角都是透明的，钉不住形状；
    // 取往里第一个像素的角（按位图的物理倍比换算）：3px 连续曲率在那里只压住一部分，
    // 路径退化成直角时这个像素会被填满，alpha 到 255
    const int cornerInset = std::max(1, qRound(static_cast<qreal>(bitmap.width()) / static_cast<qreal>(kSwatchEdge)));
    EXPECT_LT(bitmap.pixelColor(cornerInset, cornerInset).alpha(), 255) << "色块左上角没有圆角，路径还是方的";
    EXPECT_LT(bitmap.pixelColor(bitmap.width() - 1 - cornerInset, bitmap.height() - 1 - cornerInset).alpha(), 255) << "色块右下角没有圆角，路径还是方的";
}

/**
 * @brief 钉住初值落在定义过的阶梯上
 * @details 默认工具矩形、默认色是色板第一格、线宽 4、字号 14；这四值一漂，界面就会出现需求没定义的
 *          3.5 线宽或 15 号字。撤销/重做初值必须是禁用的。
 */
TEST_F(ToolbarFixture, StartsOnDefinedLadderValues)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    EXPECT_EQ(toolbar->currentColor(), kAnnotationPaletteColors[0]);
    EXPECT_EQ(toolbar->currentWidth(), 4) << "默认线宽应是阶梯里的那一档";
    EXPECT_EQ(toolbar->currentFontSize(), 14);
    EXPECT_TRUE(toolbar->toolButtonAt(0)->isChecked()) << "默认工具应是选择/指针";
    EXPECT_FALSE(buttonByLabel(*toolbar, "撤销（Ctrl+Z）")->isEnabled()) << "刚建好没有历史，亮着的撤销点了没反应";
    EXPECT_FALSE(buttonByLabel(*toolbar, "重做（Ctrl+Y）")->isEnabled());

    // 字号下拉的取值必须恰好是那六个数，一个不多一个少。字体下拉是后来加进来的同类控件
    // （QFontComboBox 继承 QComboBox）：按无障碍名挑出字号那一个再数，别把系统字体名也算进去
    QComboBox *sizeCombo = nullptr;
    for (auto *combo: toolbar->findChildren<QComboBox *>())
    {
        if (combo->accessibleName() == QString::fromUtf8("字号"))
        {
            sizeCombo = combo;
            break;
        }
    }
    ASSERT_NE(sizeCombo, nullptr) << "工具栏上找不到字号下拉";
    std::vector<int> listedSizes;
    for (int index = 0; index < sizeCombo->count(); ++index)
    {
        listedSizes.push_back(sizeCombo->itemData(index).toInt());
    }
    EXPECT_EQ(listedSizes, std::vector<int>(kFontSizes.begin(), kFontSizes.end())) << "字号下拉列出了需求之外的档位";

    auto *fontCombo = toolbar->findChild<QFontComboBox *>();
    ASSERT_NE(fontCombo, nullptr) << "工具栏上找不到字体下拉";
    EXPECT_GT(fontCombo->count(), 0) << "字体下拉一个家族都没列出来";
}

/**
 * @brief 钉住点击工具按钮发信号、保持互斥、不重复发
 * @details 「点第 4 个按钮收到 Pen」这一条抓住登记表顺序与 ToolKind 顺序错位；
 *          重复点同一个工具不再二次发信号，否则宿主每次点击都要问一遍引擎并刷一轮按钮。
 */
TEST_F(ToolbarFixture, ClickingToolEmitsOnceAndKeepsExclusive)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    toolbar->toolButtonAt(4)->click();
    ASSERT_EQ(log.tools.size(), 1u);
    EXPECT_EQ(log.tools[0], ToolKind::Pen);
    EXPECT_TRUE(toolbar->toolButtonAt(4)->isChecked());
    EXPECT_FALSE(toolbar->toolButtonAt(0)->isChecked()) << "两个工具同时亮着，用户看不出自己在用哪个";

    toolbar->toolButtonAt(4)->click();
    EXPECT_EQ(log.tools.size(), 1u) << "重复点已经在用的工具又发了一次信号";
}

/**
 * @brief 钉住宿主回灌工具态时不回发信号
 * @details setActiveTool 是「引擎→界面」的方向，若它再把 toolChanged 发出去就成回环；
 *          这条专门抓那种两边互相触发、界面卡死的现场。回灌也算「当前工具变了」，
 *          所以回灌之后再点同一个按钮同样不该重发。
 */
TEST_F(ToolbarFixture, SetActiveToolSyncsButtonsWithoutEchoing)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    toolbar->setActiveTool(ToolKind::Mosaic);
    EXPECT_TRUE(toolbar->toolButtonAt(6)->isChecked());
    EXPECT_FALSE(toolbar->toolButtonAt(0)->isChecked());
    EXPECT_TRUE(log.tools.empty()) << "回灌工具态又发了一次 toolChanged，宿主会跟着再切一遍引擎";

    // 回灌过的工具已经是当前工具，再点它不该发第二次；点另一个才发
    toolbar->toolButtonAt(6)->click();
    EXPECT_TRUE(log.tools.empty()) << "当前工具已经是它，重复点不该再通知宿主";
    toolbar->toolButtonAt(7)->click();
    ASSERT_EQ(log.tools.size(), 1u);
    EXPECT_EQ(log.tools[0], ToolKind::Text);

    // 不存在的工具序号不该把按钮状态带跑
    toolbar->setActiveTool(static_cast<ToolKind>(99));
    EXPECT_TRUE(toolbar->toolButtonAt(7)->isChecked());
}

/**
 * @brief 钉住滑块档位与线宽表同解
 * @details 滑块只走 0..3，每一步映射到 2/4/6/8；映射错位会让界面显示的宽度和实际画的宽度不一致。
 */
TEST_F(ToolbarFixture, SliderStepsMapToLadderWidths)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    auto *slider = toolbar->findChild<QSlider *>();
    ASSERT_NE(slider, nullptr);
    EXPECT_EQ(slider->maximum(), static_cast<int>(kAnnotationWidths.size()) - 1);

    for (int step = 0; step <= slider->maximum(); ++step)
    {
        slider->setValue(step);
    }
    EXPECT_EQ(log.widths, std::vector<int>(kAnnotationWidths.begin(), kAnnotationWidths.end())) << "滑块档位与线宽表不同解";
    EXPECT_EQ(toolbar->currentWidth(), kAnnotationWidths[kAnnotationWidths.size() - 1]);
}

/**
 * @brief 钉住 stepWidth 与滑块同解：往上加粗、往下变细、两端夹住，提示读数跟着走
 * @details 滚轮走的就是这一个入口，它必须和手动拖滑块改出同一个宽度、发同一个信号；
 *          顶档再往上、底档再往下不能越界也不能重发。
 */
TEST_F(ToolbarFixture, StepWidthWalksLadderClampsAndSyncsSlider)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);
    auto     *slider  = toolbar->findChild<QSlider *>();
    ASSERT_NE(slider, nullptr);
    ASSERT_EQ(toolbar->currentWidth(), 4) << "默认工具是选择，先切矩形再判线宽";
    toolbar->setActiveTool(ToolKind::Rectangle);
    EXPECT_EQ(slider->toolTip(), QString::fromUtf8("线宽（当前 4 像素；在画布上滚动滚轮可调节）")) << "初值读数没写上";

    toolbar->stepWidth(1);
    EXPECT_EQ(toolbar->currentWidth(), 6) << "往上一格从 4 到 6";
    EXPECT_EQ(slider->value(), 2) << "滑块没跟着滚轮走";
    EXPECT_EQ(slider->toolTip(), QString::fromUtf8("线宽（当前 6 像素；在画布上滚动滚轮可调节）")) << "读数没跟上";

    toolbar->stepWidth(1);
    EXPECT_EQ(toolbar->currentWidth(), 8);
    toolbar->stepWidth(1);
    EXPECT_EQ(toolbar->currentWidth(), 8) << "顶档再往上该停住";
    ASSERT_EQ(log.widths, std::vector<int>({6, 8})) << "夹住后不该重发 widthChanged";

    toolbar->stepWidth(-10);
    EXPECT_EQ(toolbar->currentWidth(), 2) << "一次多格该夹到底档";
    EXPECT_EQ(slider->value(), 0);
    toolbar->stepWidth(-1);
    EXPECT_EQ(toolbar->currentWidth(), 2) << "底档再往下该停住";
    ASSERT_EQ(log.widths, std::vector<int>({6, 8, 2})) << "越界那段多发了信号";

    // 反过来手动拖滑块，stepWidth 从新档位接着走，两边始终是同一份状态
    slider->setValue(2);
    EXPECT_EQ(toolbar->currentWidth(), 6);
    toolbar->stepWidth(1);
    EXPECT_EQ(toolbar->currentWidth(), 8);
    EXPECT_EQ(slider->value(), 3);
    EXPECT_EQ(log.widths, std::vector<int>({6, 8, 2, 6, 8}));
}

/**
 * @brief 钉住不吃线宽的工具上滚轮步进无效
 * @details 马赛克、文字、选择没有描边粗细：视图不会为它们发步进，宿主误调时这里也不能悄悄改掉线宽
 *          或替它们发一次 widthChanged。
 */
TEST_F(ToolbarFixture, StepWidthIgnoresToolsWithoutStrokeWidth)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);
    auto     *slider  = toolbar->findChild<QSlider *>();
    ASSERT_NE(slider, nullptr);
    const int before = slider->value();
    ASSERT_EQ(before, 1);

    for (const auto tool: {ToolKind::Select, ToolKind::Mosaic, ToolKind::Text, ToolKind::Number, ToolKind::Blur})
    {
        toolbar->setActiveTool(tool);
        toolbar->stepWidth(1);
        toolbar->stepWidth(-1);
        EXPECT_EQ(toolbar->currentWidth(), 4) << "不吃线宽的工具不该被滚轮改宽";
        EXPECT_EQ(slider->value(), before);
    }
    EXPECT_TRUE(log.widths.empty()) << "没改宽度却发了 widthChanged";

    toolbar->setActiveTool(ToolKind::Arrow);
    toolbar->stepWidth(1);
    EXPECT_EQ(toolbar->currentWidth(), 6) << "回到吃线宽的工具该恢复步进";
    EXPECT_EQ(log.widths, std::vector<int>({6}));
}

/**
 * @brief 钉住颜色菜单里的色块与动作按钮各归各位
 * @details 点色块发 colorChanged；点八个动作各发一次对应信号，混在一起的话「复制」就会去存文件。
 *          最右那枚 X 只发 closeClicked，不能顺手把图交出去。
 */
TEST_F(ToolbarFixture, ColorSwatchesAndActionButtonsEmitTheirOwnSignals)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    ASSERT_NE(openColorMenu(*toolbar), nullptr);
    // 第二格色块按名称取：findChildren 的顺序不保证等于菜单里的摆法，记序号会点错格
    auto *secondSwatch = buttonByLabel(*toolbar, "颜色 2");
    ASSERT_NE(secondSwatch, nullptr);
    secondSwatch->click();
    ASSERT_EQ(log.colors.size(), 1u);
    EXPECT_EQ(log.colors[0], kAnnotationPaletteColors[1]) << "色块顺序与色板顺序不同解";
    EXPECT_EQ(toolbar->currentColor(), kAnnotationPaletteColors[1]);

    for (const auto label: kActionLabels)
    {
        auto *button = buttonByLabel(*toolbar, label);
        ASSERT_NE(button, nullptr) << label;
        button->click();
    }
    EXPECT_EQ(log.actions, 8) << "八个动作按钮的信号没各自分开落地";
    EXPECT_EQ(log.undo, 0);
    EXPECT_EQ(log.redo, 0);

    toolbar->setUndoRedoAvailable(true, false);
    EXPECT_TRUE(buttonByLabel(*toolbar, "撤销（Ctrl+Z）")->isEnabled());
    EXPECT_FALSE(buttonByLabel(*toolbar, "重做（Ctrl+Y）")->isEnabled());
    buttonByLabel(*toolbar, "撤销（Ctrl+Z）")->click();
    EXPECT_EQ(log.undo, 1);

    auto *closeButton = buttonByLabel(*toolbar, "关闭标注");
    ASSERT_NE(closeButton, nullptr) << "工具栏缺一枚显式的关闭入口";
    closeButton->click();
    EXPECT_EQ(log.closes, 1);
    EXPECT_EQ(log.actions, 8) << "点关闭不该把图交出去";
}

/**
 * @brief 钉住隐私打码入口：按钮在场，点一下只发 privacyClicked
 * @details 隐私打码与扫码同属动作按钮，不切工具、也不改画笔参数；单独钉一条是为了让
 *          「入口漏接」在工具栏这一层就现形，而不是等到画布上什么都不发生。
 */
TEST_F(ToolbarFixture, PrivacyActionExistsAndEmitsItsOwnSignal)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    auto *button = buttonByLabel(*toolbar, "隐私打码");
    ASSERT_NE(button, nullptr) << "工具栏缺少隐私打码入口";
    EXPECT_EQ(button->toolTip(), QString::fromUtf8("隐私打码"));

    int privacyCalls = 0;
    QObject::connect(toolbar.get(), &AnnotationToolbar::privacyClicked, [&privacyCalls] { ++privacyCalls; });
    button->click();

    EXPECT_EQ(privacyCalls, 1) << "点了隐私打码却没发 privacyClicked";
    EXPECT_EQ(log.actions, 1) << "隐私打码的信号没有单独落地";
    EXPECT_TRUE(log.tools.empty()) << "隐私打码不该顺手切工具";
}

/**
 * @brief 钉住「没有隐私流程的宿主可以把这枚按钮收起来」
 * @details 贴图上的直接标注复用同一把工具栏，但那里没有审核对话框与批量落笔的宿主：
 *          按钮留在栏上就是一枚点了没反应的死控件。收起之后重开也要能回来，
 *          否则将来别处复用这把工具栏就少了一档。
 */
TEST_F(ToolbarFixture, PrivacyActionCanBeHiddenByAHostWithoutAPrivacyFlow)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    auto *button = buttonByLabel(*toolbar, "隐私打码");
    ASSERT_NE(button, nullptr);
    EXPECT_FALSE(button->isHidden()) << "默认该露着：标注窗接了这一路";

    toolbar->setPrivacyAvailable(false);
    EXPECT_TRUE(button->isHidden()) << "宿主没有隐私流程时按钮还占着一格，那是一枚死控件";
    EXPECT_FALSE(button->isEnabled()) << "收起的按钮仍然可点，键盘焦点还能落上去";

    toolbar->setPrivacyAvailable(true);
    EXPECT_FALSE(button->isHidden()) << "重新接线后按钮该回到工具栏上";
    EXPECT_TRUE(button->isEnabled());
}

/**
 * @brief 钉住「最近使用颜色」从配置回到色板，点了就发那条颜色
 * @details 清单本身的算法在 TestRecentColors 里钉；这条端到端验的是接线——
 *          存好配置后重开一份 store，等价于用户重启程序再回来。
 *          「自定义取色之后写入配置」那一半没在这里验：QColorDialog 是无头的，
 *          点不到它（界面的硬限制），算法侧的序列化与读回已经成对钉住。
 */
TEST_F(ToolbarFixture, RecentColorsFromSettingsBecomeSwatches)
{
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kAnnotationRecentColors, QStringList{QStringLiteral("#FF0000"), QStringLiteral("#0078FF")}).has_value());
    ASSERT_TRUE(m_settings->sync().has_value());
    m_settings = std::make_unique<SettingsStore>(m_iniPath);

    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    ASSERT_EQ(toolbar->colorButtonCount(), static_cast<int>(kAnnotationPaletteColors.size()) + 3) << "预设八格 + 最近两格 + 自定义一枚";

    ASSERT_NE(openColorMenu(*toolbar), nullptr);
    auto *second = buttonByLabel(*toolbar, "最近使用颜色 2");
    ASSERT_NE(second, nullptr) << "第二格没按清单排出来，顺序就不再是「最近」";
    second->click();
    ASSERT_EQ(log.colors.size(), 1U);
    EXPECT_EQ(log.colors[0], QColor(0, 0x78, 0xFF)) << "按下的是第二格，发出来的却是别的颜色";
}

/**
 * @brief 钉住「默认线宽与字号」读写两头都接在配置上
 * @details 只测读端的话，控件调档没写回配置也能绿；这里调完再重开一份 store，
 *          让「下一次启动是不是从这里起」这一格真的被断到。
 */
TEST_F(ToolbarFixture, AdjustedWidthAndFontSizeAreRememberedAcrossRestart)
{
    {
        SignalLog log;
        auto      toolbar = makeToolbarLogged(log);

        auto *slider = toolbar->findChild<QSlider *>();
        ASSERT_NE(slider, nullptr);
        slider->setValue(3); // 阶梯最后一档 = 8

        auto *combo = toolbar->findChild<QComboBox *>();
        ASSERT_NE(combo, nullptr);
        combo->setCurrentIndex(5); // 字号阶梯最后一档 = 24
        ASSERT_TRUE(m_settings->sync().has_value());
    }

    m_settings = std::make_unique<SettingsStore>(m_iniPath);
    EXPECT_EQ(m_settings->intValue(GyanisScribe::Core::kAnnotationDefaultWidth, -1), 8) << "调过线宽没写进配置";
    EXPECT_EQ(m_settings->intValue(GyanisScribe::Core::kAnnotationDefaultFontSize, -1), 24) << "调过字号没写进配置";

    SignalLog log;
    auto      second = makeToolbarLogged(log);
    EXPECT_EQ(second->currentWidth(), 8) << "配置存着 8，起点却不是 8";
    EXPECT_EQ(second->currentFontSize(), 24);
}

/**
 * @brief 钉住阶梯外的存量值回默认档，且不被悄悄改掉
 * @details 就近取一档会让用户以为存的 5 生效了；把 5 改写成 4 更糟——配置文件里那条
 *          本来是别处（手改或旧版本）留下的，静默改掉等于抹掉现场。
 */
TEST_F(ToolbarFixture, OffLadderStoredDefaultsFallBackWithoutRewriting)
{
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kAnnotationDefaultWidth, 5).has_value());
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kAnnotationDefaultFontSize, 15).has_value());
    ASSERT_TRUE(m_settings->sync().has_value());

    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);
    EXPECT_EQ(toolbar->currentWidth(), 4) << "阶梯外的 5 应当回默认档 4";
    EXPECT_EQ(toolbar->currentFontSize(), 14) << "字号同理";

    ASSERT_TRUE(m_settings->sync().has_value());
    EXPECT_EQ(m_settings->intValue(GyanisScribe::Core::kAnnotationDefaultWidth, -1), 5) << "构造期把坏值改写了";
    EXPECT_EQ(m_settings->intValue(GyanisScribe::Core::kAnnotationDefaultFontSize, -1), 15);
}

/**
 * @brief 钉住每种形状各记各的颜色：切回一个形状就换回它自己那格色
 * @details 判据喂的是两格不同的色板色（矩形第二格、箭头第五格）——只断「切回去有颜色」认不出「两档共用一份色」，
 *          那是这张色表最省事的坏法（记表的那一步被去掉，切换就退化成沿用上一次的颜色）。
 */
TEST_F(ToolbarFixture, EachShapeRemembersItsOwnColor)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    // 默认是选择/指针；先切到矩形，再给它挑色板第二格
    buttonByLabel(*toolbar, "矩形")->click();
    ASSERT_NE(openColorMenu(*toolbar), nullptr);
    auto *secondSwatch = buttonByLabel(*toolbar, "颜色 2");
    ASSERT_NE(secondSwatch, nullptr);
    secondSwatch->click();
    ASSERT_EQ(toolbar->currentColor(), kAnnotationPaletteColors[1]);

    auto *arrowButton = buttonByLabel(*toolbar, "箭头");
    ASSERT_NE(arrowButton, nullptr);
    arrowButton->click();
    auto *fifthSwatch = buttonByLabel(*toolbar, "颜色 5");
    ASSERT_NE(fifthSwatch, nullptr);
    fifthSwatch->click();
    ASSERT_EQ(toolbar->currentColor(), kAnnotationPaletteColors[4]);

    auto *rectangleButton = buttonByLabel(*toolbar, "矩形");
    ASSERT_NE(rectangleButton, nullptr);
    rectangleButton->click();
    EXPECT_EQ(toolbar->currentColor(), kAnnotationPaletteColors[1]) << "切回矩形该拿回矩形自己那格色";

    arrowButton->click();
    EXPECT_EQ(toolbar->currentColor(), kAnnotationPaletteColors[4]) << "再切回箭头，箭头那格不许被矩形那次覆盖掉";
}

/**
 * @brief 钉住没挑过色的形状沿用当前颜色，不回落到色板第一格
 * @details 「新形状从默认色起步」听着也合理，但它会把用户正在用的那支色凭空换掉——切个工具颜色就跳，
 *          比多记一格更让人以为程序出错。
 */
TEST_F(ToolbarFixture, ShapeWithoutItsOwnColorKeepsTheOneInUse)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    ASSERT_NE(openColorMenu(*toolbar), nullptr);
    auto *thirdSwatch = buttonByLabel(*toolbar, "颜色 3");
    ASSERT_NE(thirdSwatch, nullptr);
    thirdSwatch->click();

    const auto colorsBeforeSwitch = log.colors.size();
    auto      *penButton          = buttonByLabel(*toolbar, "画笔");
    ASSERT_NE(penButton, nullptr);
    penButton->click();

    EXPECT_EQ(toolbar->currentColor(), kAnnotationPaletteColors[2]) << "没挑过色的形状该沿用当前色";
    EXPECT_EQ(log.colors.size(), colorsBeforeSwitch) << "没换色也别发信号：宿主收到一次 colorChanged 就要重下一遍画笔参数";
}

/**
 * @brief 钉住切工具时沿用该形状自己的颜色不算用户改色
 * @details 工具栏切回记过颜色的形状会换色，但那是「下一笔用什么」，不是用户对选中项的改样式；
 *          把它发成 colorChanged，桥会立刻重设选中图形的颜色并压入一步撤销。
 */
TEST_F(ToolbarFixture, SwitchingToolDoesNotPretendTheUserChangedTheColor)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    // 矩形与箭头各记一格色：切回去时工具栏会沿用它，正是旧实现发 colorChanged 的那一步
    ASSERT_NE(openColorMenu(*toolbar), nullptr);
    buttonByLabel(*toolbar, "矩形")->click();
    buttonByLabel(*toolbar, "颜色 2")->click();
    buttonByLabel(*toolbar, "箭头")->click();
    buttonByLabel(*toolbar, "颜色 5")->click();
    const auto colorsBeforeSwitch = log.colors.size();

    buttonByLabel(*toolbar, "矩形")->click();
    EXPECT_EQ(toolbar->currentColor(), kAnnotationPaletteColors[1]) << "切回矩形该沿用矩形自己那一格";
    buttonByLabel(*toolbar, "箭头")->click();
    EXPECT_EQ(toolbar->currentColor(), kAnnotationPaletteColors[4]) << "切回箭头该沿用箭头自己那一格";

    EXPECT_EQ(log.colors.size(), colorsBeforeSwitch) << "切工具把「沿用该形状自己的颜色」发成了用户改色";
}

/**
 * @brief 钉住工具栏那枚颜色按钮显示的就是当前形状的颜色
 * @details 菜单收起之后，按钮上的色块是唯一能看出「现在用的是哪支」的地方；
 *          形状各记各的色，切回去时按钮也得跟着换。
 */
TEST_F(ToolbarFixture, ColorButtonShowsTheShapeColor)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    ASSERT_NE(openColorMenu(*toolbar), nullptr);
    const auto shownColor = [&toolbar]
    {
        auto      *button = buttonByLabel(*toolbar, "颜色");
        const auto edge   = static_cast<int>(GyanisScribe::Gui::IconSize::Medium);
        return button->icon().pixmap(QSize(edge, edge)).toImage().pixelColor(edge / 2, edge / 2);
    };

    buttonByLabel(*toolbar, "矩形")->click();
    buttonByLabel(*toolbar, "颜色 2")->click();
    EXPECT_EQ(shownColor().rgb(), kAnnotationPaletteColors[1].rgb());

    auto *arrowButton = buttonByLabel(*toolbar, "箭头");
    ASSERT_NE(arrowButton, nullptr);
    arrowButton->click();
    buttonByLabel(*toolbar, "颜色 5")->click();
    EXPECT_EQ(shownColor().rgb(), kAnnotationPaletteColors[4].rgb());

    buttonByLabel(*toolbar, "矩形")->click();
    EXPECT_EQ(shownColor().rgb(), kAnnotationPaletteColors[1].rgb()) << "切回矩形，颜色按钮还停在箭头那一格";
}

/**
 * @brief 钉住换主题后工具栏图标与颜色按钮色块都会重画
 * @details 色块不走 IconProvider 的通用刷新（它豁免了图标名登记）：漏掉 refreshColorButton
 *          时主图标会换、色块仍停在浅色描边上，深色工具条上的色块就看不见了。
 */
TEST_F(ToolbarFixture, ThemeRefreshReResolvesIconsAndRepaintsTheSwatch)
{
    SignalLog log;
    auto      toolbar = makeToolbarLaidOut(log);
    auto     *rect    = buttonByLabel(*toolbar, "矩形");
    auto     *color   = buttonByLabel(*toolbar, "颜色");
    ASSERT_NE(rect, nullptr);
    ASSERT_NE(color, nullptr);
    const auto rectKey  = rect->icon().cacheKey();
    const auto colorKey = color->icon().cacheKey();
    const auto edge     = static_cast<int>(GyanisScribe::Gui::IconSize::Medium);
    const auto containsColor = [](const QImage &image, const QColor &expected)
    {
        for (int y = 0; y < image.height(); ++y)
        {
            const auto *line = reinterpret_cast<const QRgb *>(image.constScanLine(y));
            for (int x = 0; x < image.width(); ++x)
            {
                if (qAlpha(line[x]) == 0)
                {
                    continue;
                }
                const int difference = std::abs(qRed(line[x]) - expected.red()) + std::abs(qGreen(line[x]) - expected.green()) +
                                       std::abs(qBlue(line[x]) - expected.blue());
                if (difference <= 2)
                {
                    return true;
                }
            }
        }
        return false;
    };
    const auto swatchCenter = [color, edge]
    {
        return color->icon().pixmap(QSize(edge, edge)).toImage().convertToFormat(QImage::Format_ARGB32).pixelColor(edge / 2, edge / 2);
    };
    const auto centerBefore = swatchCenter();

    const QColor darkTint{240, 240, 240};
    icons->setTintColor(darkTint);
    toolbar->refreshThemeIcons();
    EXPECT_NE(rect->icon().cacheKey(), rectKey) << "换主题后矩形的图标没重取";
    EXPECT_NE(color->icon().cacheKey(), colorKey) << "换主题后颜色按钮的色块没重画";
    EXPECT_TRUE(containsColor(rect->icon().pixmap(QSize(32, 32)).toImage().convertToFormat(QImage::Format_ARGB32), darkTint)) << "矩形图标换了 key，但画出来仍是旧描边色";
    EXPECT_TRUE(containsColor(color->icon().pixmap(QSize(edge, edge)).toImage().convertToFormat(QImage::Format_ARGB32), darkTint))
            << "色块图标换了 key，但边框仍是旧描边色";
    EXPECT_EQ(swatchCenter().rgb(), centerBefore.rgb()) << "换肤把颜色按钮里的形状色也改了";
    icons->setTintColor(QColor{20, 20, 20});
}

/**
 * @brief 钉住颜色按钮上的滚轮改的是当前形状颜色的不透明度
 * @details 判据盯两处最容易算错的地方：一档的百分比（5）与「百分比 → alpha」的换算。
 *          少一次换算（把 95 当成 alpha 写进去）会得到几乎全黑的一笔；RGB 被顺带改掉的话，
 *          用户看到的就不是「淡一点」而是换了个颜色。
 */
TEST_F(ToolbarFixture, WheelOnTheColorRowDimsTheShapeColor)
{
    SignalLog log;
    auto      toolbar = makeToolbarLaidOut(log);

    ASSERT_NE(openColorMenu(*toolbar), nullptr);
    auto *fifthSwatch = buttonByLabel(*toolbar, "颜色 5");
    ASSERT_NE(fifthSwatch, nullptr);
    fifthSwatch->click();
    ASSERT_EQ(toolbar->currentColorOpacityPercent(), 100) << "色板那一格该以完全不透明起步";

    auto *colorButton = buttonByLabel(*toolbar, "颜色");
    ASSERT_NE(colorButton, nullptr);
    ASSERT_FALSE(colorButton->geometry().isEmpty()) << "布局没跑实，滚轮落点算不出来";
    wheelOn(*toolbar, colorButton->geometry().center(), -120);

    EXPECT_EQ(toolbar->currentColorOpacityPercent(), 95);
    EXPECT_EQ(toolbar->currentColor().alpha(), 242) << "一档 5% 要落进 alpha：95% × 255 四舍五入 = 242";
    EXPECT_EQ(toolbar->currentColor().red(), kAnnotationPaletteColors[4].red()) << "滚轮只该改 alpha，不该动色相";
    EXPECT_EQ(toolbar->currentColor().green(), kAnnotationPaletteColors[4].green());
    EXPECT_EQ(toolbar->currentColor().blue(), kAnnotationPaletteColors[4].blue());

    // 点那一格发一次、滚一档再发一次：两次都对，第二次带的才是淡掉的那支
    ASSERT_EQ(log.colors.size(), 2u) << "滚了一档却没把颜色通知宿主";
    EXPECT_EQ(log.colors.back().alpha(), 242);
    EXPECT_EQ(colorButton->toolTip(), QString::fromUtf8("颜色（当前不透明度 95%；在按钮上滚动滚轮可调节）")) << "读数没跟上";
}

/**
 * @brief 钉住不透明度的两头：滚过头停在最淡那一档，滚回来停在完全不透明
 * @details 20 档 × 5% 正好把 100% 减到 0：夹住的这一档是「还能看得见」的下界。
 *          越界不设限的话 alpha 会被写成 0，那一笔就彻底消失，用户只会以为程序没画上。
 */
TEST_F(ToolbarFixture, WheelOpacityClampsAtBothEnds)
{
    SignalLog log;
    auto      toolbar = makeToolbarLaidOut(log);

    ASSERT_NE(openColorMenu(*toolbar), nullptr);
    auto *fifthSwatch = buttonByLabel(*toolbar, "颜色 5");
    ASSERT_NE(fifthSwatch, nullptr);
    fifthSwatch->click();
    auto *colorButton = buttonByLabel(*toolbar, "颜色");
    ASSERT_NE(colorButton, nullptr);
    const auto center = colorButton->geometry().center();

    for (int notch = 0; notch < 20; ++notch)
    {
        wheelOn(*toolbar, center, -120);
    }
    EXPECT_EQ(toolbar->currentColorOpacityPercent(), 10) << "往下滚过头要停在最淡那一档，不许把 alpha 滚成 0";

    for (int notch = 0; notch < 30; ++notch)
    {
        wheelOn(*toolbar, center, 120);
    }
    EXPECT_EQ(toolbar->currentColorOpacityPercent(), 100) << "往上滚过头要停在完全不透明";
    EXPECT_EQ(toolbar->currentColor().alpha(), 255);
}

/**
 * @brief 钉住滚轮只吃颜色按钮：落在工具按钮上什么都不改
 * @details 工具栏是一整条横排，滑块与下拉框自己也吃轮。整个控件都收轮的话，
 *          调线宽时颜色会跟着变淡，而用户从没想过要改颜色。
 */
TEST_F(ToolbarFixture, WheelOffTheColorRowLeavesTheColorAlone)
{
    SignalLog log;
    auto      toolbar = makeToolbarLaidOut(log);

    ASSERT_NE(openColorMenu(*toolbar), nullptr);
    buttonByLabel(*toolbar, "颜色 5")->click();

    auto *colorButton = buttonByLabel(*toolbar, "颜色");
    auto *arrowButton = buttonByLabel(*toolbar, "箭头");
    ASSERT_NE(colorButton, nullptr);
    ASSERT_NE(arrowButton, nullptr);
    ASSERT_NE(arrowButton->geometry(), colorButton->geometry()) << "两枚按钮叠在同一格，这条验不出落点在哪";

    const auto colorsBeforeWheel = log.colors.size();
    wheelOn(*toolbar, arrowButton->geometry().center(), -120);

    EXPECT_EQ(toolbar->currentColorOpacityPercent(), 100) << "滚轮落在工具按钮上不该改颜色";
    EXPECT_EQ(log.colors.size(), colorsBeforeWheel) << "没改色也别发信号：宿主收到一次就要重下一遍画笔参数";
}

/**
 * @brief 钉住不透明度记在形状那一格上：切回这个形状还是它自己那一档
 * @details 滚轮走的是「给当前形状上色」同一条路，所以淡掉的那支色进了形状色表。
 *          只改 m_currentColor 而不进表的话，切个工具回来不透明度就丢了。
 */
TEST_F(ToolbarFixture, WheelOpacityIsRememberedPerShape)
{
    SignalLog log;
    auto      toolbar = makeToolbarLaidOut(log);

    buttonByLabel(*toolbar, "矩形")->click();
    ASSERT_NE(openColorMenu(*toolbar), nullptr);
    auto *fifthSwatch = buttonByLabel(*toolbar, "颜色 5");
    ASSERT_NE(fifthSwatch, nullptr);
    fifthSwatch->click();
    auto *colorButton = buttonByLabel(*toolbar, "颜色");
    ASSERT_NE(colorButton, nullptr);
    const auto center = colorButton->geometry().center();

    wheelOn(*toolbar, center, -120);
    ASSERT_EQ(toolbar->currentColorOpacityPercent(), 95);

    auto *arrowButton = buttonByLabel(*toolbar, "箭头");
    ASSERT_NE(arrowButton, nullptr);
    arrowButton->click();
    wheelOn(*toolbar, center, -120);
    wheelOn(*toolbar, center, -120);
    ASSERT_EQ(toolbar->currentColorOpacityPercent(), 85);

    auto *rectangleButton = buttonByLabel(*toolbar, "矩形");
    ASSERT_NE(rectangleButton, nullptr);
    rectangleButton->click();
    EXPECT_EQ(toolbar->currentColorOpacityPercent(), 95) << "切回矩形该拿回它自己那一档不透明度";

    arrowButton->click();
    EXPECT_EQ(toolbar->currentColorOpacityPercent(), 85) << "再切回箭头，箭头那一档不许被矩形盖掉";
}

/**
 * @brief 钉住色板那一排读的是配置里那一份，而不是写死的八格
 * @details 自定义色板换的是整排：格数、顺序与颜色都跟着配置走；「最近使用」与自定义那两枚仍排在其后，
 *          那是两件事的账，不该被自定义色板挤掉。
 */
TEST_F(ToolbarFixture, PaletteFromSettingsDrivesTheSwatchRow)
{
    const QStringList tokens{QStringLiteral("#112233"), QStringLiteral("#445566"), QStringLiteral("#778899")};
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kAnnotationPalette, tokens).has_value());
    ASSERT_TRUE(m_settings->sync().has_value());
    m_settings = std::make_unique<SettingsStore>(m_iniPath);

    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    ASSERT_EQ(toolbar->colorButtonCount(), static_cast<int>(tokens.size()) + 1) << "三格色板加自定义一枚；预设那八格不该还摆着";

    ASSERT_NE(openColorMenu(*toolbar), nullptr);
    auto *second = buttonByLabel(*toolbar, "颜色 2");
    ASSERT_NE(second, nullptr) << "色板那一排没按存进来的顺序摆出来";
    second->click();
    ASSERT_EQ(log.colors.size(), 1U);
    EXPECT_EQ(log.colors[0], QColor(0x44, 0x55, 0x66)) << "按下第二格，发出来的却是别的颜色";
}

/**
 * @brief 钉住色板名单被改坏时回落到内置那八格，而不是摆出一排空的
 * @details 配置是能手改的：那一格写坏了不该让工具栏少一整排颜色，一句警告进日志、桌面照常用。
 */
TEST_F(ToolbarFixture, BrokenPaletteFallsBackToTheBuiltinRow)
{
    ASSERT_TRUE(m_settings->setValue(GyanisScribe::Core::kAnnotationPalette, QStringList{QStringLiteral("crimson")}).has_value());
    ASSERT_TRUE(m_settings->sync().has_value());
    m_settings = std::make_unique<SettingsStore>(m_iniPath);

    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    EXPECT_EQ(toolbar->colorButtonCount(), static_cast<int>(kAnnotationPaletteColors.size()) + 1) << "坏名单把整排色板带走了";
    EXPECT_EQ(toolbar->currentColor(), kAnnotationPaletteColors[0]) << "回落的那一排第一格该是内置的第一格";
}

/**
 * @brief 钉住标注工具栏的面板由自绘的连续曲率铺底
 * @details 工具栏嵌在标注窗里，样式表不再铺底：左上角要透出宿主底色，
 *          上沿中部只该有面板的 surface
 */
TEST_F(ToolbarFixture, PanelIsPaintedWithSquircleCorners)
{
    GyanisScribe::Gui::setTextThemeKind(GyanisScribe::Gui::ThemeKind::Light);
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);
    toolbar->setAttribute(Qt::WA_DontShowOnScreen);
    toolbar->resize(toolbar->sizeHint());
    toolbar->show();
    QCoreApplication::processEvents();

    const QImage image = toolbar->grab().toImage();
    EXPECT_EQ(image.pixelColor(0, 0).alpha(), 0) << "工具栏左上角不透明：方形底露出来了";
    EXPECT_EQ(image.pixelColor(toolbar->width() / 2, 2), GyanisScribe::Gui::activePalette().surface);
}

/**
 * @brief 钉住工具栏内的按钮走自绘的紧凑焦点边
 * @details 工具栏不装 6px 外扩焦点环，按钮的焦点边只能由 Gui::ToolButton 自己画；
 *          判定入口必须认得出工具栏里的按钮，也要把工具栏外的按钮排除在外。
 */
TEST_F(ToolbarFixture, ToolButtonsUseTheInlineFocusBorder)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);

    auto *button = toolbar->toolButtonAt(0);
    ASSERT_NE(button, nullptr) << "工具栏上找不到按钮，判据没有落点";
    EXPECT_TRUE(GyanisScribe::Gui::usesInlineFocusBorder(*button)) << "工具栏内的按钮没被认成自绘焦点边";

    QToolButton outside;
    EXPECT_FALSE(GyanisScribe::Gui::usesInlineFocusBorder(outside)) << "工具栏外的按钮不该走紧凑焦点边";
}

/**
 * @brief 钉住 Bug 报告动作的位置与可用性开关
 * @details 报告入口排在隐私打码之后、关闭之前，是这一排动作里最后一项业务承诺；
 *          贴图上的直接标注没有报告宿主，靠同一个开关把这一枚整枚收起，留它在那儿就是一枚死控件。
 */
TEST_F(ToolbarFixture, BugReportActionSitsAfterPrivacyAndCanBeHidden)
{
    SignalLog log;
    auto      toolbar       = makeToolbarLogged(log);
    auto     *bugButton     = buttonByLabel(*toolbar, "Bug 报告");
    auto     *privacyButton = buttonByLabel(*toolbar, "隐私打码");
    auto     *closeButton   = buttonByLabel(*toolbar, "关闭标注");
    ASSERT_NE(bugButton, nullptr) << "工具栏缺少 Bug 报告入口";
    ASSERT_NE(privacyButton, nullptr);
    ASSERT_NE(closeButton, nullptr);
    ASSERT_NE(toolbar->layout(), nullptr);
    EXPECT_GT(toolbar->layout()->indexOf(bugButton), toolbar->layout()->indexOf(privacyButton)) << "Bug 报告没排在隐私打码之后";
    EXPECT_LT(toolbar->layout()->indexOf(bugButton), toolbar->layout()->indexOf(closeButton)) << "Bug 报告没排在关闭之前";

    toolbar->setBugReportAvailable(false);
    EXPECT_TRUE(bugButton->isHidden());
    EXPECT_FALSE(bugButton->isEnabled());
    toolbar->setBugReportAvailable(true);
    EXPECT_FALSE(bugButton->isHidden());
    EXPECT_TRUE(bugButton->isEnabled());
}

/**
 * @brief 钉住两组动作各被竖线夹住、离开界面那一组贴在最右
 * @details 用户报的毛病是整条只有一处分隔线、几十枚按钮平铺：一次性动作与「切换下一笔怎么画」的工具、
 *          以及收场那几枚混成一片。这里读布局里的实际次序，而不是照抄一份期望顺序——
 *          抄的顺序改了源码那头还能对上，边界少一道或错一位就会红。
 * @note 组内节距只有 2px，所以「分组」全靠这几道 5px 的竖线：竖线少了，按钮就退回平铺。
 */
TEST_F(ToolbarFixture, OneShotAndExitGroupsAreBracketedBySeparators)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);
    auto     *layout  = qobject_cast<QHBoxLayout *>(toolbar->layout());
    ASSERT_NE(layout, nullptr);

    // 竖线认出它的对象名，而不是类型：ToolbarSeparator 落在匿名命名空间里，测试这一侧看不见
    const auto isSeparator = [](QWidget *widget) { return widget != nullptr && widget->objectName() == QStringLiteral("toolbarSeparator"); };
    // 组首前面、组尾后面各是一道竖线，组内不留空档
    const auto expectBracketed = [&](const auto &labels)
    {
        auto *first = buttonByLabel(*toolbar, labels.front());
        auto *last  = buttonByLabel(*toolbar, labels.back());
        ASSERT_NE(first, nullptr) << labels.front();
        ASSERT_NE(last, nullptr) << labels.back();
        const int firstIndex = layout->indexOf(first);
        const int lastIndex  = layout->indexOf(last);
        EXPECT_EQ(lastIndex - firstIndex, static_cast<int>(labels.size()) - 1) << "组内混进了别的控件";
        ASSERT_GT(firstIndex, 0) << "组首前面什么都没有，等于没有分组";
        EXPECT_TRUE(isSeparator(layout->itemAt(firstIndex - 1)->widget())) << "组首前面缺竖线";
        EXPECT_TRUE(isSeparator(layout->itemAt(lastIndex + 1)->widget())) << "组尾后面缺竖线";
    };
    expectBracketed(kOneShotActionLabels);
    expectBracketed(kExitActionLabels);

    // 位置：一次性动作组紧跟工具组（在颜色入口之前），离开界面组贴最右（关闭的前两项就是它的组尾）
    auto *colorButton = buttonByLabel(*toolbar, "颜色");
    auto *closeButton = buttonByLabel(*toolbar, "关闭标注");
    ASSERT_NE(colorButton, nullptr);
    ASSERT_NE(closeButton, nullptr);
    EXPECT_LT(layout->indexOf(buttonByLabel(*toolbar, kOneShotActionLabels.front())), layout->indexOf(colorButton))
            << "一次性动作组没排在颜色入口之前";
    EXPECT_GT(layout->indexOf(buttonByLabel(*toolbar, kExitActionLabels.front())), layout->indexOf(buttonByLabel(*toolbar, "撤销（Ctrl+Z）")))
            << "离开界面组没排在撤销/重做之后";
    EXPECT_EQ(layout->count() - 1, layout->indexOf(closeButton)) << "关闭标注不在最右端";

    // 七段之间一共六道竖线：工具组┃一次性动作组┃颜色┃参数┃撤销重做┃离开界面组┃关闭。
    // 少一道就有两段并成一段，多一道就凭空切出一段
    EXPECT_EQ(toolbar->findChildren<QWidget *>(QStringLiteral("toolbarSeparator")).size(), 6) << "分组边界数目不对，某处要么退回平铺、要么被凭空切开";
}

/**
 * @brief 钉住宽度不够时工具栏还是一行、不换行
 * @details 需求第四条：窗口变窄或工具变多时右端分组不许换行、不许被挤出可视区。
 *          换行会先在这条上露馅——换成会折行的布局，最小高度就不再等于单行高度。
 * @note 溢出时靠右对齐交给 placeToolbar，那条在 ToolbarGeometry 的用例里钉。
 */
TEST_F(ToolbarFixture, KeepsASingleRowWhenSqueezed)
{
    SignalLog log;
    auto      toolbar = makeToolbarLogged(log);
    toolbar->setAttribute(Qt::WA_DontShowOnScreen);
    toolbar->resize(toolbar->sizeHint());
    toolbar->show();
    QCoreApplication::processEvents();

    const auto rowHeight = toolbar->sizeHint().height();
    EXPECT_EQ(toolbar->minimumSizeHint().height(), rowHeight) << "最小高度不等于单行高度：布局会折行";
    EXPECT_EQ(toolbar->height(), rowHeight) << "铺开之后的实际高度与单行高度不同";
}
