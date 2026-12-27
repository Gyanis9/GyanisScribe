#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Controls/Button.h"
#include "Gui/Controls/CheckBox.h"
#include "Gui/Controls/ComboBox.h"
#include "Gui/Controls/FontItemDelegate.h"
#include "Gui/Controls/ItemDelegate.h"
#include "Gui/Controls/LineEdit.h"
#include "Gui/Controls/ListView.h"
#include "Gui/Controls/ListWidget.h"
#include "Gui/Controls/Menu.h"
#include "Gui/Controls/ScrollBar.h"
#include "Gui/Controls/Slider.h"
#include "Gui/Controls/SpinBox.h"
#include "Gui/Controls/SurfaceWidget.h"
#include "Gui/Controls/TextEdit.h"
#include "Gui/Theme/ControlPalette.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/SquircleStyle.h"
#include "Gui/Theme/ThemeManager.h"

#include <gtest/gtest.h>

#include <QAction>
#include <QAbstractScrollArea>
#include <QApplication>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QEvent>
#include <QEventLoop>
#include <QFont>
#include <QHoverEvent>
#include <QImage>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QKeySequence>
#include <QPushButton>
#include <QStringListModel>
#include <QStyle>
#include <QStyleOption>
#include <QStyleOptionSlider>
#include <QStyledItemDelegate>
#include <QToolTip>
#include <QWidget>

#include <cstdlib>
#include <format>
#include <memory>

namespace
{
    std::unique_ptr<QApplication> application;

    /**
     * @brief 数一块区域里的深色笔画
     * @details 菜单指示器用文字色落笔，浅底上只有箭头笔画会同时压暗三个通道；
     *          宿主铺白底就是为了让这个判据分得清箭头与底色。
     * @param image 抓到的图
     * @param area 取样区域
     * @return 三个通道都低于 128 且不透明的像素数
     */
    int countInkPixels(const QImage &image, const QRect &area)
    {
        int count = 0;
        for (int y = area.top(); y <= area.bottom(); ++y)
        {
            for (int x = area.left(); x <= area.right(); ++x)
            {
                const QColor color = image.pixelColor(x, y);
                if (color.alpha() == 255 && color.red() < 128 && color.green() < 128 && color.blue() < 128)
                {
                    ++count;
                }
            }
        }
        return count;
    }

    /**
     * @brief 数一块区域里满足颜色判据的像素
     * @tparam Predicate 接受 QColor 并返回 bool 的判据
     * @param image 抓到的图
     * @param area 取样区域
     * @param predicate 颜色判据
     * @return 命中像素数
     */
    template<typename Predicate>
    int countPixelsWhere(const QImage &image, const QRect &area, Predicate predicate)
    {
        int count = 0;
        for (int y = area.top(); y <= area.bottom(); ++y)
        {
            for (int x = area.left(); x <= area.right(); ++x)
            {
                if (predicate(image.pixelColor(x, y)))
                {
                    ++count;
                }
            }
        }
        return count;
    }

    /**
     * @brief 比对半透明手柄的取样色
     * @details grab() 给出的是预乘格式，半透明色经预乘与反预乘会有取整误差：
     *          透明度必须完全一致，RGB 每通道允许 ±2 的误差。
     * @param actual 实际取到的颜色
     * @param expected 期望的手柄色
     */
    void expectHandleColor(const QColor &actual, const QColor &expected)
    {
        const auto describe = [&actual, &expected]()
        { return std::format("实际 {}，期望 {}", actual.name(QColor::HexArgb).toStdString(), expected.name(QColor::HexArgb).toStdString()); };
        EXPECT_EQ(actual.alpha(), expected.alpha()) << describe();
        EXPECT_LE(std::abs(actual.red() - expected.red()), 2) << describe();
        EXPECT_LE(std::abs(actual.green() - expected.green()), 2) << describe();
        EXPECT_LE(std::abs(actual.blue() - expected.blue()), 2) << describe();
    }

    /**
     * @brief 菜单指示器的取样窗口
     * @details Qt 把工具按钮的菜单指示器放在按钮右下角：原生风格用 PM_MenuButtonIndicator 见方的一小格，
     *          套上样式表后是 13px 见方的 ::menu-indicator 块，两档都落在右下角 20px 见方里
     * @param button 目标按钮
     * @return 相对按钮左上角的取样矩形
     */
    QRect menuIndicatorProbe(const QWidget &button)
    {
        constexpr int probeExtent = 20;
        return QRect{button.width() - probeExtent, button.height() - probeExtent, probeExtent, probeExtent};
    }

    /**
     * @brief 记录委托准备绘制参数时换上的字体族
     * @details FontItemDelegate::prepareOption() 是保护成员，用例通过子类在调用基类之后
     *          抄下 option.font 的族名，从而在离屏绘制里核对字体预览。
     */
    class RecordingFontItemDelegate : public GyanisScribe::Gui::FontItemDelegate
    {
    public:
        using GyanisScribe::Gui::FontItemDelegate::FontItemDelegate;

        mutable QString preparedFamily; ///< 最近一次绘制准备出的字体族

    protected:
        /**
         * @brief 抄下基类换好的字体族
         * @details 重写 FontItemDelegate::prepareOption()：先让基类换字体，再记录结果。
         * @param option 绘制参数
         * @param index 项下标
         */
        void prepareOption(QStyleOptionViewItem &option, const QModelIndex &index) const override
        {
            GyanisScribe::Gui::FontItemDelegate::prepareOption(option, index);
            preparedFamily = option.font.family();
        }
    };

    class CornerControlsFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // 像素判据按逻辑像素取样：真机 125%/150% 缩放下 grab() 给出的是更大的图，同一个采样点会落到别处。
            // 这个二进制里的像素用例共用同一份 QApplication，强制倍比为 1；真缩放屏的观感留给实机核对
            qputenv("QT_SCALE_FACTOR", "1");
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestCornerControls";
            static char *arguments[]    = {argumentZero, nullptr};
            application = std::make_unique<QApplication>(argumentCount, arguments);
            GyanisScribe::Gui::SquircleStyle::install();
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }

        void SetUp() override
        {
            GyanisScribe::Gui::setTextThemeKind(GyanisScribe::Gui::ThemeKind::Light);
        }
    };
} // namespace

TEST_F(CornerControlsFixture, SurfaceWidgetPaintsSurfaceAndLeavesCornersToTheHost)
{
    QWidget host;
    host.resize(140, 100);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});

    auto *surface = new GyanisScribe::Gui::SurfaceWidget{
            GyanisScribe::Core::CornerRole::Card, GyanisScribe::Gui::SurfaceFillRole::Surface, &host};
    surface->setGeometry(10, 10, 120, 80);
    host.show();
    QCoreApplication::processEvents();

    const QImage image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(70, 50), GyanisScribe::Gui::activePalette().surface);
    EXPECT_EQ(image.pixelColor(10, 10), (QColor{255, 0, 0})) << "左上角应露出宿主底色";
}

TEST_F(CornerControlsFixture, ButtonPaintsControlFillAndAccentDefault)
{
    QWidget host;
    host.resize(140, 60);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});

    auto *button = new GyanisScribe::Gui::Button{QStringLiteral("确定"), &host};
    button->setGeometry(10, 10, 120, 30);
    host.show();
    QCoreApplication::processEvents();

    QImage image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(70, 25), GyanisScribe::Gui::activePalette().controlFill);

    button->setDefault(true);
    button->update();
    QCoreApplication::processEvents();
    image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(70, 25), GyanisScribe::Gui::activePalette().accent);
}

/**
 * @brief 钉住工具按钮的选中底与禁用透明底
 * @details 选中态整块铺 accentSoft；禁用态不铺底，宿主底色原样露出来。
 *          「透明」用宿主的红底判：宿主是不透明窗口，抓图里那里的 alpha 本来就是 255，
 *          能区分铺底与否的是颜色本身。
 */
TEST_F(CornerControlsFixture, ToolButtonShowsCheckedAndDisabledStates)
{
    QWidget host;
    host.resize(80, 60);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});

    auto *button = new GyanisScribe::Gui::ToolButton{&host};
    button->setCheckable(true);
    button->setChecked(true);
    button->setGeometry(10, 10, 40, 40);
    host.show();
    QCoreApplication::processEvents();

    auto image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(30, 30), GyanisScribe::Gui::activePalette().accentSoft);

    button->setEnabled(false);
    button->update();
    QCoreApplication::processEvents();
    image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(30, 30), QColor(255, 0, 0)) << "禁用工具按钮应保持透明底，露出宿主色";
}

/**
 * @brief 钉住按钮的焦点边由自绘类画出
 * @details 高对比度档静息是 2px borderStrong 边、聚焦换成同宽主色边；
 *          这两档都只在 paintEvent 里落笔，QSS 已无按钮描边规则。
 */
TEST_F(CornerControlsFixture, ButtonSelfPaintsHighContrastBorderAndFocusEdge)
{
    GyanisScribe::Gui::setTextThemeKind(GyanisScribe::Gui::ThemeKind::HighContrast);
    const auto &palette = GyanisScribe::Gui::activePalette();

    QWidget host;
    host.resize(160, 60);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});

    auto *button = new GyanisScribe::Gui::Button{&host};
    button->setGeometry(10, 10, 120, 32);
    host.show();
    QCoreApplication::processEvents();
    // show 之后第一个可聚焦控件会自动拿到焦点：先清掉，量的才是静息边
    button->clearFocus();
    button->update();
    QCoreApplication::processEvents();

    QImage image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(70, 26), palette.controlFill) << "高对比度档的按钮底没铺 controlFill";
    EXPECT_EQ(image.pixelColor(11, 26), palette.borderStrong) << "无焦点时没有 2px 静息边";

    button->setFocus(Qt::OtherFocusReason);
    QCoreApplication::processEvents();
    ASSERT_TRUE(button->hasFocus()) << "判据的前提没构造出来：按钮没拿到焦点";
    button->update();
    QCoreApplication::processEvents();
    image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(11, 26), palette.accent) << "聚焦后没有换成主色焦点边";
}

/**
 * @brief 钉住色板按钮不吞掉主题的焦点边
 * @details 色板只换底：高对比度档无焦点时是一圈 1px 强描边，聚焦后换成 2px 主色边，
 *          底色始终是那支颜色。描边若被色板无条件写成 1px 强描边，聚焦后这里只会读到静息边。
 */
TEST_F(CornerControlsFixture, ButtonSwatchKeepsTheHighContrastFocusBorder)
{
    GyanisScribe::Gui::setTextThemeKind(GyanisScribe::Gui::ThemeKind::HighContrast);
    const auto &palette = GyanisScribe::Gui::activePalette();
    const auto  swatch  = QColor{0x2A, 0x2A, 0x2A};

    QWidget host;
    host.resize(160, 60);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});

    auto *button = new GyanisScribe::Gui::Button{&host};
    button->setSwatchColor(swatch);
    button->setGeometry(10, 10, 120, 32);
    host.show();
    QCoreApplication::processEvents();
    // show 之后第一个可聚焦控件会自动拿到焦点：先清掉，量的才是静息边
    button->clearFocus();
    button->update();
    QCoreApplication::processEvents();

    const auto buttonArea = button->geometry();
    QImage     image      = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(70, 26), swatch) << "色板底被描边色换掉了";
    EXPECT_LE(image.pixelColor(10, 26).lightness(), 8) << "无焦点时没有强描边";
    EXPECT_EQ(countPixelsWhere(image, buttonArea, [&palette](const QColor &color) { return color == palette.accent; }), 0) << "无焦点却画了主色边";

    button->setFocus(Qt::OtherFocusReason);
    QCoreApplication::processEvents();
    ASSERT_TRUE(button->hasFocus()) << "判据的前提没构造出来：色板按钮没拿到焦点";
    button->update();
    QCoreApplication::processEvents();
    image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(11, 26), palette.accent) << "聚焦后色板按钮没有换成主色焦点边";
    EXPECT_EQ(image.pixelColor(70, 26), swatch) << "聚焦把色板底也换掉了";
}

/**
 * @brief 钉住色板按钮的反差文字色不被样式表盖掉
 * @details 色板按钮的标签必须由自绘层直接落笔：交给 CE_PushButtonLabel 时，
 *          QStyleSheetStyle 按样式表的 color 规则上色，option.palette 里塞的反差色到不了画笔上。
 *          这里挂真实的浅色样式表，再给按钮一条按对象名匹配、优先级更高的红色文字规则：
 *          深色板上的笔画必须仍是白色，浅色板上必须仍是近黑，红色一格都不许出现；
 *          禁用后底色与文字回到主题档，白色不能再留下。
 */
TEST_F(CornerControlsFixture, ButtonSwatchLabelKeepsTheContrastColorUnderAConflictingStyleSheet)
{
    struct StyleSheetGuard
    {
        QString previous = qApp->styleSheet();

        ~StyleSheetGuard()
        {
            qApp->setStyleSheet(previous);
        }
    } guard;
    qApp->setStyleSheet(GyanisScribe::Gui::ThemeManager::styleSheetFor(GyanisScribe::Gui::ThemeKind::Light));

    QWidget host;
    host.resize(160, 100);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{Qt::white}});

    auto *dark = new GyanisScribe::Gui::Button{QStringLiteral("2A2A2A"), &host};
    dark->setObjectName(QStringLiteral("swatchContrastDark"));
    dark->setSwatchColor(QColor{0x2A, 0x2A, 0x2A});
    dark->setStyleSheet(QStringLiteral("QPushButton#swatchContrastDark { color: red; }"));
    dark->setGeometry(10, 10, 120, 30);

    auto *light = new GyanisScribe::Gui::Button{QStringLiteral("F2F2EE"), &host};
    light->setObjectName(QStringLiteral("swatchContrastLight"));
    light->setSwatchColor(QColor{0xF2, 0xF2, 0xEE});
    light->setStyleSheet(QStringLiteral("QPushButton#swatchContrastLight { color: red; }"));
    light->setGeometry(10, 50, 120, 30);

    host.show();
    QCoreApplication::processEvents();

    const auto isRed       = [](const QColor &color) { return color.red() > 200 && color.green() < 80 && color.blue() < 80; };
    const auto isWhite     = [](const QColor &color) { return color.alpha() == 255 && color.red() > 240 && color.green() > 240 && color.blue() > 240; };
    const auto isNearBlack = [](const QColor &color) { return color.alpha() == 255 && color.red() < 60 && color.green() < 60 && color.blue() < 60; };

    QImage image = dark->grab().toImage();
    const QRect darkLabel = dark->rect().adjusted(2, 2, -2, -2);
    EXPECT_GT(countPixelsWhere(image, darkLabel, isWhite), 10) << "深色板上的标签没有用白色落笔";
    EXPECT_EQ(countPixelsWhere(image, darkLabel, isRed), 0) << "样式表的红色文字盖掉了深色板的反差色";

    image = light->grab().toImage();
    const QRect lightLabel = light->rect().adjusted(2, 2, -2, -2);
    EXPECT_GT(countPixelsWhere(image, lightLabel, isNearBlack), 10) << "浅色板上的标签没有用近黑落笔";
    EXPECT_EQ(countPixelsWhere(image, lightLabel, isRed), 0) << "样式表的红色文字盖掉了浅色板的反差色";

    // 禁用态：底色回到主题填充，文字改用次要色；白色与红色都不该留下
    dark->setEnabled(false);
    dark->update();
    QCoreApplication::processEvents();
    image = dark->grab().toImage();
    EXPECT_EQ(countPixelsWhere(image, darkLabel, isWhite), 0) << "禁用后的色板按钮还在用白色文字";
    EXPECT_EQ(countPixelsWhere(image, darkLabel, isRed), 0) << "禁用后的色板按钮落到了样式表的红色文字";
    // 按主题角色取色，不钉十六进制：次要文字色是一支 token，改档位时这里要跟着走
    const QColor disabledText = GyanisScribe::Gui::activePalette().secondaryText;
    EXPECT_GT(countPixelsWhere(image, darkLabel, [&disabledText](const QColor &color) { return color == disabledText; }), 10)
            << "禁用后的色板按钮没有回到主题的次要文字色";
}

/**
 * @brief 钉住勾选指示器是连续曲率的自绘方框
 * @details 勾选底由 Gui::CheckBox 按 Indicator 档自绘：中心必须是主色；
 *          宿主铺红底，指示器左上角必须露出宿主色，方角没有把整块矩形填满。
 *          样式表只留尺寸占位。
 */
TEST_F(CornerControlsFixture, CheckedIndicatorIsAContinuousCorner)
{
    struct StyleSheetGuard
    {
        QString previous = qApp->styleSheet();

        ~StyleSheetGuard()
        {
            qApp->setStyleSheet(previous);
        }
    } guard;
    qApp->setStyleSheet(GyanisScribe::Gui::ThemeManager::styleSheetFor(GyanisScribe::Gui::ThemeKind::Light));

    QWidget host;
    host.resize(160, 60);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});
    auto *check = new GyanisScribe::Gui::CheckBox{&host};
    check->setText(QStringLiteral("勾选"));
    check->setChecked(true);
    check->setGeometry(20, 15, 120, 30);
    host.show();
    QCoreApplication::processEvents();

    const QImage image     = host.grab().toImage();
    const QRect  indicator = GyanisScribe::Gui::CheckBox::indicatorRectForTesting(*check);
    ASSERT_FALSE(indicator.isEmpty()) << "取不到指示器矩形，判据没有落点";
    const QRect onHost{check->mapTo(&host, indicator.topLeft()), indicator.size()};
    EXPECT_EQ(image.pixelColor(onHost.center()), GyanisScribe::Gui::activePalette().accent) << "勾选指示器没有铺主色底";
    EXPECT_EQ(image.pixelColor(onHost.left(), onHost.top()), QColor(255, 0, 0)) << "指示器左上角不该被填满";
}

/**
 * @brief 钉住标注工具栏内的按钮自绘紧凑焦点边
 * @details 工具栏内的按钮靠 usesInlineFocusBorder 认出来，焦点边由 paintEvent 画；
 *          未选中时按钮不铺底，中心露出宿主色，只有一圈 1px 主色边。
 */
TEST_F(CornerControlsFixture, ToolButtonInsideTheAnnotationToolbarPaintsTheInlineFocusEdge)
{
    QWidget host;
    host.resize(120, 80);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});
    QWidget toolbar{&host};
    toolbar.setObjectName(QStringLiteral("AnnotationToolbar"));
    toolbar.setGeometry(0, 0, 120, 80);

    auto *button = new GyanisScribe::Gui::ToolButton{&toolbar};
    button->setGeometry(20, 20, 32, 32);
    host.show();
    button->setFocus(Qt::OtherFocusReason);
    QCoreApplication::processEvents();
    ASSERT_TRUE(button->hasFocus()) << "判据的前提没构造出来：按钮没拿到焦点";

    const QImage image = toolbar.grab().toImage();
    EXPECT_EQ(image.pixelColor(20, 36), GyanisScribe::Gui::activePalette().accent) << "工具栏内的按钮没画 1px 主色焦点边";
    EXPECT_EQ(image.pixelColor(36, 36), QColor(255, 0, 0)) << "未选中、悬停与按下的工具按钮不该铺底，宿主色应露出来";
}

/**
 * @brief 钉住工具按钮的菜单指示箭头
 * @details 带菜单的 InstantPopup 按钮本该在右下角落下指示器；没有菜单的同尺寸按钮那里必须是空的。
 *          判据用宿主白底上的深色笔画，带菜单的那枚要数得出箭头，另一枚要一粒都没有。
 */
TEST_F(CornerControlsFixture, ToolButtonPaintsTheMenuIndicatorOnlyWhenItHasAMenu)
{
    QWidget host;
    host.resize(120, 80);
    host.setAutoFillBackground(true);
    // 白底上要看得见深色笔画：只把窗口/按钮底设白，文字色保持主题的深色。
    // 整份调色板都设白时，真实启用 QWindows11Style 的风格会照调色板把文字与箭头一起画成白色
    QPalette palette = qApp->palette();
    palette.setColor(QPalette::Window, Qt::white);
    palette.setColor(QPalette::Button, Qt::white);
    palette.setColor(QPalette::ButtonText, Qt::black);
    palette.setColor(QPalette::WindowText, Qt::black);
    host.setPalette(palette);

    auto *plain = new GyanisScribe::Gui::ToolButton{&host};
    plain->setGeometry(10, 10, 40, 40);

    auto *menu = new QMenu{&host};
    menu->addAction(QStringLiteral("一项"));
    auto *withMenu = new GyanisScribe::Gui::ToolButton{&host};
    withMenu->setGeometry(60, 10, 40, 40);
    withMenu->setPopupMode(QToolButton::InstantPopup);
    withMenu->setMenu(menu);
    // 子控件继承父调色板时只留颜色值、丢掉 "显式设过" 的解析位；QWindows11Style 据此决定用主题文字色还是调色板文字色，
    // 系统切到深色方案后箭头会变白。直接设在按钮上，断言才不随桌面色调漂移
    withMenu->setPalette(palette);

    host.show();
    QCoreApplication::processEvents();

    const QImage image = host.grab().toImage();
    const int    plainInk = countInkPixels(image, menuIndicatorProbe(*plain).translated(plain->pos()));
    const int    menuInk  = countInkPixels(image, menuIndicatorProbe(*withMenu).translated(withMenu->pos()));
    EXPECT_EQ(plainInk, 0) << "没有菜单的工具按钮不该出现指示器";
    EXPECT_GT(menuInk, 0) << "带菜单的 InstantPopup 工具按钮丢了菜单指示箭头";
}

/**
 * @brief 钉住色块按钮保留一枚自绘菜单指示器
 * @details 色块自己就是入口提示，但完全不露箭头会让人不知道它还带菜单；样式表给
 *          QToolButton#annotationColorButton::menu-indicator 一枚 6px chevron。
 *          同一档样式表下，把对象名换掉仍有原生指示器，两边都该有点墨迹。
 */
TEST_F(CornerControlsFixture, AnnotationColorButtonKeepsAVisibleMenuIndicator)
{
    struct StyleSheetGuard
    {
        QString previous = qApp->styleSheet();

        ~StyleSheetGuard()
        {
            qApp->setStyleSheet(previous);
        }
    } guard;
    qApp->setStyleSheet(GyanisScribe::Gui::ThemeManager::styleSheetFor(GyanisScribe::Gui::ThemeKind::Light));

    QWidget host;
    host.resize(140, 80);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{Qt::white}});

    auto *menu = new QMenu{&host};
    menu->addAction(QStringLiteral("一项"));

    auto *colorButton = new GyanisScribe::Gui::ToolButton{&host};
    colorButton->setObjectName(QStringLiteral("annotationColorButton"));
    colorButton->setPopupMode(QToolButton::InstantPopup);
    colorButton->setMenu(menu);
    colorButton->setGeometry(10, 10, 40, 40);

    auto *twin = new GyanisScribe::Gui::ToolButton{&host};
    twin->setPopupMode(QToolButton::InstantPopup);
    twin->setMenu(menu);
    twin->setGeometry(70, 10, 40, 40);

    host.show();
    QCoreApplication::processEvents();

    const QImage image = host.grab().toImage();
    const int    namedInk = countInkPixels(image, menuIndicatorProbe(*colorButton).translated(colorButton->pos()));
    const int    twinInk  = countInkPixels(image, menuIndicatorProbe(*twin).translated(twin->pos()));
    EXPECT_GT(twinInk, 0) << "同一档样式表下，没有这个对象名的按钮该有菜单指示箭头";
    EXPECT_GT(namedInk, 0) << "色块按钮的菜单提示被样式表收掉了";
}

/**
 * @brief 钉住工具栏祖先链的判定
 * @details 焦点边是否走紧凑档只看祖先里有没有 AnnotationToolbar；
 *          工具栏内的按钮认成自绘，工具栏外的按钮不认。
 */
TEST_F(CornerControlsFixture, InlineFocusBorderIsDetectedInsideTheAnnotationToolbar)
{
    QWidget host;
    QWidget toolbar{&host};
    toolbar.setObjectName(QStringLiteral("AnnotationToolbar"));
    GyanisScribe::Gui::ToolButton button{&toolbar};
    EXPECT_TRUE(GyanisScribe::Gui::usesInlineFocusBorder(button));
    GyanisScribe::Gui::ToolButton outside{&host};
    EXPECT_FALSE(GyanisScribe::Gui::usesInlineFocusBorder(outside));
}

TEST_F(CornerControlsFixture, MenuPaintsSquirclePanelAndActiveItem)
{
    GyanisScribe::Gui::Menu menu;
    auto *first = menu.addAction(QStringLiteral("第一项"));
    menu.addAction(QStringLiteral("第二项"));
    menu.setActiveAction(first);
    menu.show();
    QCoreApplication::processEvents();

    const QImage image = menu.grab().toImage();
    const QRect item = menu.actionGeometry(first);
    ASSERT_FALSE(item.isEmpty());
    // 高亮取项内靠上沿的一格：项中心正落在「一」字的横画上，那里必须是文字而不是底色
    const QPoint itemBackground{item.center().x(), item.top() + 2};
    EXPECT_EQ(image.pixelColor(itemBackground).alpha(), 255);
    EXPECT_EQ(image.pixelColor(itemBackground), GyanisScribe::Gui::activePalette().hover);
    EXPECT_EQ(image.pixelColor(0, 0).alpha(), 0) << "菜单左上角必须透明，不能露出方形面板";
    // 底部采样要落在面板里：窗口四周有一圈留给阴影的透明边，menu.height() - 8 已经掉进阴影带了
    const int shadow = GyanisScribe::Gui::menuShadowMargin();
    const QRect panel = QRect{menu.rect()}.adjusted(shadow, shadow, -shadow, -shadow);
    EXPECT_EQ(image.pixelColor(menu.width() / 2, panel.bottom() - 2), GyanisScribe::Gui::activePalette().surface);
}

/**
 * @brief 钉住菜单当前项高亮用的是紧凑档形状
 * @details 高亮由 Gui::Menu 按 CornerRole::Compact 自绘，样式表不再给 QMenu::item:selected 铺底。
 *          取样点取当前项左上角 (3, 2) 那格：当前项只有 43x21，Panel 档的 16px 半径会被短边
 *          夹到 10.5px，但仍比紧凑档的 8px 角切得深；这一格落在 Compact 形状内、Panel 形状外，
 *          圆角一旦退回 Panel，这里会露回面板底而不是悬停底。
 *          判据先用 continuousCornerPath 自证取样点的分辨力，再看像素。
 */
TEST_F(CornerControlsFixture, MenuHighlightUsesCompactShape)
{
    GyanisScribe::Gui::Menu menu;
    auto *action = menu.addAction(QStringLiteral("项"));
    menu.setActiveAction(action);
    menu.show();
    QCoreApplication::processEvents();
    const QRect  item  = menu.actionGeometry(action);
    const QImage image = menu.grab().toImage();
    ASSERT_FALSE(item.isEmpty());
    EXPECT_EQ(image.pixelColor(item.right() - 12, item.top() + 2), GyanisScribe::Gui::activePalette().hover) << "当前项没铺悬停底，判据的前提不成立";

    const QPointF sample{item.left() + 3.5, item.top() + 2.5};
    const auto compact = GyanisScribe::Core::continuousCornerPath(QRectF{item}, GyanisScribe::Core::cornerShapeFor(GyanisScribe::Core::CornerRole::Compact));
    const auto panel   = GyanisScribe::Core::continuousCornerPath(QRectF{item}, GyanisScribe::Core::cornerShapeFor(GyanisScribe::Core::CornerRole::Panel));
    ASSERT_TRUE(compact.contains(sample)) << "取样点不在紧凑档形状内，判据的前提不成立";
    ASSERT_FALSE(panel.contains(sample)) << "取样点落在面板档形状内，分辨不出 Compact 与 Panel";
    EXPECT_EQ(image.pixelColor(item.left() + 3, item.top() + 2), GyanisScribe::Gui::activePalette().hover) << "当前项高亮的角部不是紧凑档形状";
    // 项的角外露出的是面板底，不是高亮自己铺的悬停色：高亮是圆的，方形铺底会把这格也填成 hover
    EXPECT_NE(image.pixelColor(item.left(), item.top()), GyanisScribe::Gui::activePalette().hover) << "高亮左上角不应是方形";
}


/**
 * @brief 钉住菜单的 Codex 式密度、投影让位与分隔线在三档主题下都真实可见
 * @details 行高 32、面板内边距 6、分隔线行高 9 都由 SquircleStyle 的 sizeFromContents 给出；
 *          窗口四周留 12px 透明边放阴影（高对比度无阴影），根菜单 popup 后窗口整体让出一格阴影，
 *          面板左上角才落在调用方给的点上。分隔线由 SquircleStyle 在 CE_MenuItem 上画，
 *          判据取分隔线行中央的像素等于本档 border；若样式表把菜单规则写成 background: transparent，
 *          QStyleSheetStyle 会吞掉这一层，这里会抓到面板底色而不是分隔线色。
 */
TEST_F(CornerControlsFixture, MenuUsesCodexDensityAndDrawsSeparatorsInEachTheme)
{
    using namespace GyanisScribe::Gui;
    struct ThemeGuard
    {
        ThemeKind previous = activeThemeKind();
        ~ThemeGuard()
        {
            setTextThemeKind(previous);
        }
    } guard;
    const QPoint requested{400, 300};
    for (const ThemeKind kind: {ThemeKind::Light, ThemeKind::Dark, ThemeKind::HighContrast})
    {
        setTextThemeKind(kind);
        const ThemePalette &palette = activePalette();
        const int shadow = menuShadowMargin();
        EXPECT_EQ(shadow, kind == ThemeKind::HighContrast ? 0 : kMenuShadowMargin);

        Menu menu;
        auto *first = menu.addAction(QStringLiteral("第一项"));
        first->setShortcut(QKeySequence{QStringLiteral("Ctrl+Shift+X")});
        menu.addSeparator();
        auto *disabled = menu.addAction(QStringLiteral("禁用项"));
        disabled->setEnabled(false);
        menu.popup(requested);
        QCoreApplication::processEvents();

        EXPECT_EQ(menu.pos(), requested - QPoint(shadow, shadow)) << "根菜单窗口没有让出阴影，面板会偏离请求点";
        const QRect firstRect = menu.actionGeometry(first);
        EXPECT_EQ(firstRect.height(), kMenuItemHeight);
        EXPECT_EQ(firstRect.top(), shadow + kMenuPanelPadding) << "首项没有落在面板内边距之内";
        EXPECT_EQ(firstRect.left(), shadow + kMenuPanelPadding);
        EXPECT_EQ(firstRect.right(), menu.width() - shadow - kMenuPanelPadding - 1);
        auto *separator = menu.actions().at(1);
        const QRect separatorRect = menu.actionGeometry(separator);
        EXPECT_EQ(separatorRect.height(), kMenuSeparatorHeight);
        EXPECT_EQ(separatorRect.width(), firstRect.width());

        const QImage image = menu.grab().toImage();
        ASSERT_FALSE(image.isNull());
        const int lineThickness = themeBorderWidth(kind);
        const int lineY = separatorRect.top() + (separatorRect.height() - lineThickness) / 2;
        const QColor lineColor = image.pixelColor(separatorRect.center().x(), lineY);
        EXPECT_EQ(lineColor, palette.border) << "分隔线没有画出来或颜色不对";
        const QColor aboveLine = image.pixelColor(separatorRect.center().x(), separatorRect.top());
        const QColor belowLine = image.pixelColor(separatorRect.center().x(), lineY + lineThickness);
        EXPECT_EQ(aboveLine, palette.surface);
        EXPECT_EQ(belowLine, palette.surface);
        // 线的两端各让出 10px 内边距；高对比度档 2px 粗，线上下各多占一格
        EXPECT_EQ(image.pixelColor(separatorRect.left() + kMenuLeftPadding - 1, lineY), palette.surface);
        EXPECT_EQ(image.pixelColor(separatorRect.right() - kMenuRightPadding + 1, lineY), palette.surface);
        // 面板描边：浅色与深色 1px、高对比度 2px，线色取 borderStrong
        const int midY = menu.height() / 2;
        EXPECT_EQ(image.pixelColor(shadow, midY), palette.borderStrong);
        EXPECT_EQ(image.pixelColor(menu.width() - 1 - shadow, midY), palette.borderStrong);
        if (kind == ThemeKind::HighContrast)
        {
            EXPECT_EQ(image.pixelColor(shadow + 1, midY), palette.borderStrong) << "高对比度面板描边不足 2px";
        }
        else
        {
            // 取左侧阴影带中点（避开面板圆角外侧，最外层圆角路径正好把 (0,0) 让成透明）
            const int shadowAlpha = image.pixelColor(shadow / 2, midY).alpha();
            EXPECT_GT(shadowAlpha, 0) << "浅色/深色档没有投影";
            EXPECT_LT(shadowAlpha, 255);
        }

        // 快捷键用次要文本色靠右排：取首项中间几行里与面板底色不同的像素（避开圆角抗锯齿边缘；
        // 高对比度档的 ClearType 彩边不保证红蓝通道同时变暗，只看是否仍是底色），最右一笔必须贴近右侧内边距线
        const int rightLine = firstRect.right() + 1 - kMenuRightPadding;
        int rightmostInk = -1;
        for (int y = firstRect.top() + firstRect.height() / 4; y <= firstRect.bottom() - firstRect.height() / 4; ++y)
        {
            for (int x = firstRect.left(); x <= firstRect.right(); ++x)
            {
                if (image.pixelColor(x, y) != palette.surface)
                {
                    rightmostInk = qMax(rightmostInk, x);
                }
            }
        }
        EXPECT_GT(rightmostInk, rightLine - 60) << "快捷键没有靠右对齐";
        EXPECT_LE(rightmostInk, rightLine) << "快捷键越出右侧内边距";
        menu.hide();
        QCoreApplication::processEvents();
    }
}

/**
 * @brief 钉住根菜单让出整格阴影、子菜单只横向让位的弹出定位
 * @details QMenu::popup 把窗口左上角放到给定点，根菜单要让面板左上角而不是窗口左上角落在调用方给的点上，
 *          所以在 showEvent 里上移、左移一格阴影。子菜单的纵坐标由 Qt 按「首项与父项顶齐」算好（已含阴影边），
 *          再上移会让子菜单首项高出父项，因此只横向让位；高对比度档无阴影，两者都不动。
 */
TEST_F(CornerControlsFixture, RootMenuAnchorsItsPanelWhileSubmenuLeavesTheVerticalPositionAlone)
{
    using namespace GyanisScribe::Gui;
    struct ThemeGuard
    {
        ThemeKind previous = activeThemeKind();
        ~ThemeGuard()
        {
            setTextThemeKind(previous);
        }
    } guard;
    for (const ThemeKind kind: {ThemeKind::Light, ThemeKind::Dark, ThemeKind::HighContrast})
    {
        setTextThemeKind(kind);
        const int shadow = kind == ThemeKind::HighContrast ? 0 : kMenuShadowMargin;

        Menu root;
        root.addAction(QStringLiteral("整屏截图"));
        // 与 TrayController 的多屏子菜单同一条构造路径：Gui::Menu 再 addMenu(QMenu*)，不是 QMenu::addMenu(text)
        Menu submenu{QStringLiteral("显示器")};
        root.addMenu(&submenu);
        auto *subItem = submenu.addAction(QStringLiteral("显示器 1"));
        ASSERT_NE(subItem, nullptr);

        const QPoint rootRequested{400, 300};
        root.popup(rootRequested);
        QCoreApplication::processEvents();
        EXPECT_EQ(root.pos(), rootRequested - QPoint(shadow, shadow)) << "根菜单窗口没有让出整格阴影";

        const QPoint subRequested{460, 330};
        submenu.popup(subRequested);
        QCoreApplication::processEvents();
        EXPECT_EQ(submenu.pos(), subRequested - QPoint(shadow, 0)) << "子菜单纵向不该再让阴影，否则首项与父项错开";
        const QRect subFirst = submenu.actionGeometry(subItem);
        EXPECT_EQ(subFirst.height(), kMenuItemHeight);
        EXPECT_EQ(subFirst.top(), shadow + kMenuPanelPadding) << "子菜单首项没有落在自己的面板内边距之内";

        submenu.hide();
        root.hide();
        QCoreApplication::processEvents();
    }
}

/**
 * @brief 钉住自绘按钮与菜单在构造时就带上 squircle 属性
 * @details 属性是样式表与代理样式识别自绘类的唯一标记：漏掉时按钮会丢内边距与最小高度，
 *          菜单会退成原生面板；反过来，系统对话框与文本控件的原生控件绝不该带这个标记。
 */
TEST_F(CornerControlsFixture, SquircleClassesCarryTheScopingProperty)
{
    GyanisScribe::Gui::Button     button{QStringLiteral("确定")};
    GyanisScribe::Gui::ToolButton toolButton;
    GyanisScribe::Gui::Menu       menu;
    EXPECT_TRUE(button.property("squircle").toBool()) << "Gui::Button 没打 squircle 属性";
    EXPECT_TRUE(toolButton.property("squircle").toBool()) << "Gui::ToolButton 没打 squircle 属性";
    EXPECT_TRUE(menu.property("squircle").toBool()) << "Gui::Menu 没打 squircle 属性";

    QPushButton stockButton;
    QToolButton stockToolButton;
    QMenu       stockMenu;
    EXPECT_FALSE(stockButton.property("squircle").toBool()) << "原生按钮不该带自绘标记";
    EXPECT_FALSE(stockToolButton.property("squircle").toBool()) << "原生工具按钮不该带自绘标记";
    EXPECT_FALSE(stockMenu.property("squircle").toBool()) << "原生菜单不该带自绘标记";
}

/**
 * @brief 钉住文本控件的标准右键菜单保留原生面板与悬停高亮
 * @details QLineEdit::createStandardContextMenu() 交给 Qt 一个原生 QMenu，不是 Gui::Menu。
 *          样式表与代理样式的菜单拦截若不分类型，这个菜单只剩一圈透明边框：
 *          面板被置空、当前项高亮被清掉，弹出后是一块没有底的方区。
 *          判据分两半：菜单抓图的上下沿必须有不透明面板底；设上当前项后，
 *          项内像素必须相对无高亮时发生变化。
 */
TEST_F(CornerControlsFixture, StockContextMenusKeepNativePanelAndHighlight)
{
    struct StyleSheetGuard
    {
        QString previous = qApp->styleSheet();

        ~StyleSheetGuard()
        {
            qApp->setStyleSheet(previous);
        }
    } guard;
    qApp->setStyleSheet(GyanisScribe::Gui::ThemeManager::styleSheetFor(GyanisScribe::Gui::ThemeKind::Light));

    QLineEdit edit;
    edit.setText(QStringLiteral("选中文字"));
    edit.selectAll();
    edit.resize(240, 32);
    edit.show();
    QCoreApplication::processEvents();

    std::unique_ptr<QMenu> menu{edit.createStandardContextMenu()};
    ASSERT_NE(menu, nullptr);
    ASSERT_FALSE(menu->property("squircle").toBool()) << "标准右键菜单不该被当成自绘菜单";

    QAction *selected = nullptr;
    for (auto *action: menu->actions())
    {
        if (!action->isSeparator() && action->isEnabled())
        {
            selected = action;
            break;
        }
    }
    ASSERT_NE(selected, nullptr) << "标准右键菜单里没有可用项，判据没有落点";
    menu->setActiveAction(nullptr);
    menu->show();
    QCoreApplication::processEvents();

    // 面板：菜单上下沿都要有不透明底，文本与分隔线不会铺到这两个位置
    const QImage menuImage = menu->grab().toImage();
    EXPECT_EQ(menuImage.pixelColor(1, 1).alpha(), 255) << "标准右键菜单左上角没有面板底，露出透明窗口";
    EXPECT_EQ(menuImage.pixelColor(menu->width() / 2, menu->height() - 3).alpha(), 255) << "标准右键菜单底部没有面板底，只剩一串文本";

    const QRect item = menu->actionGeometry(selected);
    ASSERT_FALSE(item.isEmpty()) << "取不到菜单项矩形，判据没有落点";
    const QImage withoutHighlight = menu->grab().toImage();

    menu->setActiveAction(selected);
    QCoreApplication::processEvents();
    const QImage withHighlight = menu->grab().toImage();

    int changed = 0;
    for (int y = item.top(); y <= item.bottom(); ++y)
    {
        for (int x = item.left(); x <= item.right(); ++x)
        {
            if (withoutHighlight.pixelColor(x, y) != withHighlight.pixelColor(x, y))
            {
                ++changed;
            }
        }
    }
    EXPECT_GT(changed, 20) << "当前项没有原生高亮，标准右键菜单只剩一块没有底的方区";
}

/**
 * @brief 钉住提示面板由代理风格按连续曲率画出
 * @details QToolTip 的样式表只留文字色与内边距：任何边框声明（哪怕是透明的）都会让
 *          QStyleSheetStyle 抢先把这一层画完，代理收不到 PE_PanelTipLabel。
 *          判据直接调 drawPrimitive：左上角必须保持透明（角被切掉），中心必须是本档 surface。
 */
TEST_F(CornerControlsFixture, TooltipPanelIsDrawnByTheProxyStyle)
{
    QImage image{QSize{120, 40}, QImage::Format_ARGB32_Premultiplied};
    image.fill(Qt::transparent);
    QStyleOptionFrame option;
    option.rect = QRect{0, 0, 120, 40};
    {
        QPainter painter{&image};
        qApp->style()->drawPrimitive(QStyle::PE_PanelTipLabel, &option, &painter, nullptr);
    }
    EXPECT_EQ(image.pixelColor(0, 0).alpha(), 0);
    EXPECT_EQ(image.pixelColor(60, 20), GyanisScribe::Gui::activePalette().surface);
}

/**
 * @brief 钉住真实提示窗的透明底与关掉的原生掩膜
 * @details TooltipPanelIsDrawnByTheProxyStyle 只直接调了 drawPrimitive，widget 传的是空指针，
 *          窗口本身是不是不透明、有没有被原生掩膜裁角都不在判据里。这里经 QToolTip::showText
 *          造出真实的 QTipLabel：它必须带 WA_TranslucentBackground、关掉自动填底，
 *          SH_ToolTip_Mask 必须返回 0，否则四个角外会露出窗口色或被原生圆角掩膜切掉；
 *          抓图左上角必须是透明的。
 *          测试进程里提示窗不一定能真的建出来（无交互桌面、离屏平台），那种情况下退化为跳过，
 *          留下一条明确的限制说明，不把「没建窗」当成通过。
 */
TEST_F(CornerControlsFixture, RealTooltipWindowUsesTheTranslucentSquirclePanel)
{
    struct StyleSheetGuard
    {
        QString previous = qApp->styleSheet();

        ~StyleSheetGuard()
        {
            qApp->setStyleSheet(previous);
        }
    } styleSheetGuard;
    struct EffectGuard
    {
        bool fade    = QApplication::isEffectEnabled(Qt::UI_FadeTooltip);
        bool animate = QApplication::isEffectEnabled(Qt::UI_AnimateTooltip);

        ~EffectGuard()
        {
            QApplication::setEffectEnabled(Qt::UI_FadeTooltip, fade);
            QApplication::setEffectEnabled(Qt::UI_AnimateTooltip, animate);
        }
    } effectGuard;
    // 动画会推迟窗口的第一次显示：判据要抓的是一块已经存在的画面
    QApplication::setEffectEnabled(Qt::UI_FadeTooltip, false);
    QApplication::setEffectEnabled(Qt::UI_AnimateTooltip, false);
    qApp->setStyleSheet(GyanisScribe::Gui::ThemeManager::styleSheetFor(GyanisScribe::Gui::ThemeKind::Light));

    QWidget anchor;
    anchor.resize(120, 60);
    anchor.show();
    QCoreApplication::processEvents();

    const QPoint tipPosition = anchor.mapToGlobal(QPoint{10, 10});
    QToolTip::showText(tipPosition, QStringLiteral("提示"), &anchor);
    QCoreApplication::processEvents();

    QWidget *tip = nullptr;
    for (auto *candidate: QApplication::topLevelWidgets())
    {
        if (candidate->inherits("QTipLabel") && candidate->isVisible())
        {
            tip = candidate;
            break;
        }
    }
    if (tip == nullptr)
    {
        QToolTip::hideText();
        GTEST_SKIP() << "测试环境里 QToolTip 没有建出可见的 QTipLabel，提示窗的透明底与掩膜路径无法按像素核对";
    }

    EXPECT_TRUE(tip->testAttribute(Qt::WA_TranslucentBackground)) << "提示窗没开透明底，面板圆角外会露出窗口色";
    EXPECT_FALSE(tip->autoFillBackground()) << "提示窗还在自动填底，方底会盖住连续曲率面板";
    QStyleOption option;
    option.initFrom(tip);
    EXPECT_EQ(tip->style()->styleHint(QStyle::SH_ToolTip_Mask, &option, tip), 0) << "提示窗仍会装原生掩膜，连续曲率的角会被切掉";

    const QImage image = tip->grab().toImage();
    ASSERT_FALSE(image.isNull());
    EXPECT_EQ(image.pixelColor(0, 0).alpha(), 0) << "提示窗左上角不透明，" << tip->width() << "x" << tip->height() << " 的窗口在面板外铺了方底";
    EXPECT_EQ(image.pixelColor(tip->width() - 4, tip->height() / 2), GyanisScribe::Gui::activePalette().surface) << "提示窗的边距区没有铺出这一档的面板底";

    QToolTip::hideText();
    // hideText 先启动 300ms 的隐藏计时器，再把窗口 deleteLater；不等到它走完，
    // 提示窗会留在后面的用例顶上，抓图判据就会抓到别的窗口
    QElapsedTimer elapsed;
    elapsed.start();
    while (QToolTip::isVisible() && elapsed.elapsed() < 2000)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    EXPECT_FALSE(QToolTip::isVisible()) << "提示窗没有被收回，后续用例的顶层窗口判据会被它干扰";
}

/**
 * @brief 钉住列表的项高亮与容器底都由连续曲率自绘
 * @details 高亮取当前行矩形中心：那里必须是 accentSoft，样式表已经不画选中底了。
 *          容器底取两行之下的一格：那里必须铺 surface，样式表删掉 background 之后
 *          这块底只能由列表自己画；角部取自身抓图的左上角，那里必须透明，
 *          方角没有把整块矩形填满。
 */
TEST_F(CornerControlsFixture, ListWidgetPaintsItemHighlightAndContainer)
{
    GyanisScribe::Gui::ListWidget list;
    list.resize(200, 120);
    list.addItem(QStringLiteral("第一项"));
    list.addItem(QStringLiteral("第二项"));
    list.setCurrentRow(0);
    list.show();
    QCoreApplication::processEvents();

    const QImage viewportImage = list.viewport()->grab().toImage();
    const QRect  item          = list.visualItemRect(list.item(0));
    ASSERT_FALSE(item.isEmpty());
    EXPECT_EQ(viewportImage.pixelColor(item.center()), GyanisScribe::Gui::activePalette().accentSoft);
    const QImage image = list.grab().toImage();
    EXPECT_EQ(image.pixelColor(0, 0).alpha(), 0) << "列表容器左上角应透明";
    EXPECT_EQ(image.pixelColor(100, 100), GyanisScribe::Gui::activePalette().surface) << "列表容器底没铺 surface";
}

/**
 * @brief 钉住列表项的悬停反馈与选中优先
 * @details 悬停底与选中底都由 ItemDelegate 按项的 State_MouseOver 与 State_Selected 画，
 *          而这两个状态只在视口收到悬停事件后才更新。样式表撤掉 item:hover 之后，
 *          WA_Hover 与鼠标跟踪不会再被 QStyleSheetStyle 打开，所以先钉住视口的这两个属性，
 *          再手工把 HoverEnter 送到视口：QAbstractItemView 在 HoverEnter 上就会落下悬停项，
 *          一条事件即是最短可靠序列，不必先 Enter 再 Move。
 *          取样取项内靠右的一格：文字靠左，那里不会落到笔画上。
 *          最后把悬停移到选中行：选中底必须压过悬停底。
 */
TEST_F(CornerControlsFixture, ListWidgetItemShowsHoverAndSelectionWins)
{
    GyanisScribe::Gui::ListWidget list;
    list.resize(200, 120);
    list.addItem(QStringLiteral("第一项"));
    list.addItem(QStringLiteral("第二项"));
    list.setCurrentRow(0);
    list.show();
    QCoreApplication::processEvents();

    ASSERT_TRUE(list.viewport()->testAttribute(Qt::WA_Hover)) << "视口没开 WA_Hover，真实鼠标移动不会产生悬停事件";
    EXPECT_TRUE(list.viewport()->hasMouseTracking()) << "视口没开鼠标跟踪";

    const QRect hoveredItem = list.visualItemRect(list.item(1));
    ASSERT_FALSE(hoveredItem.isEmpty());
    const QPoint hoverProbe{hoveredItem.right() - 10, hoveredItem.center().y()};
    QHoverEvent  hoverEnter{QEvent::HoverEnter, QPointF{hoverProbe}, list.viewport()->mapToGlobal(hoverProbe), QPointF{hoverProbe}};
    QCoreApplication::sendEvent(list.viewport(), &hoverEnter);
    QCoreApplication::processEvents();

    QImage viewportImage = list.viewport()->grab().toImage();
    EXPECT_EQ(viewportImage.pixelColor(hoverProbe), GyanisScribe::Gui::activePalette().hover) << "悬停项没铺 hover 底";

    const QRect selectedItem = list.visualItemRect(list.item(0));
    ASSERT_FALSE(selectedItem.isEmpty());
    const QPoint selectedProbe{selectedItem.right() - 10, selectedItem.center().y()};
    QHoverEvent  hoverMove{QEvent::HoverMove, QPointF{selectedProbe}, list.viewport()->mapToGlobal(selectedProbe), QPointF{hoverProbe}};
    QCoreApplication::sendEvent(list.viewport(), &hoverMove);
    QCoreApplication::processEvents();

    viewportImage = list.viewport()->grab().toImage();
    EXPECT_EQ(viewportImage.pixelColor(selectedProbe), GyanisScribe::Gui::activePalette().accentSoft) << "悬停压过了选中底";
}

/**
 * @brief 钉住关掉容器底的列表完全透明
 * @details 导航压在别的面板上，setSurfaceVisible(false) 之后列表自己不铺 surface；
 *          宿主铺红底，列表中心与左上角都必须露出宿主色，说明容器底真的没画。
 *          列表里只放两项且不选中，项底与文字都落不进这两个取样点。
 */
TEST_F(CornerControlsFixture, ListWidgetWithoutSurfaceLeavesTheHostVisible)
{
    QWidget host;
    host.resize(220, 140);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});

    auto *list = new GyanisScribe::Gui::ListWidget{&host};
    list->resize(200, 120);
    list->move(10, 10);
    list->addItem(QStringLiteral("第一项"));
    list->addItem(QStringLiteral("第二项"));
    list->setSurfaceVisible(false);
    host.show();
    QCoreApplication::processEvents();

    const QImage image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(110, 100), QColor(255, 0, 0)) << "关掉容器底后列表中心应露出宿主底色";
    EXPECT_EQ(image.pixelColor(10, 10), QColor(255, 0, 0)) << "关掉容器底后列表左上角应露出宿主底色";
}

/**
 * @brief 钉住高对比度档选中项的主色描边
 * @details 这一档不靠底色分层：选中项在 accentSoft 底上再描一圈 2px 主色边。
 *          边取项内左沿第二列，底取项内靠右一格避开文字；切回浅色档后同一格必须是 accentSoft，
 *          说明描边只出现在高对比度档，其余档只铺底。
 */
TEST_F(CornerControlsFixture, HighContrastSelectedItemKeepsTheAccentOutline)
{
    GyanisScribe::Gui::setTextThemeKind(GyanisScribe::Gui::ThemeKind::HighContrast);
    const auto &palette = GyanisScribe::Gui::activePalette();

    GyanisScribe::Gui::ListWidget list;
    list.resize(200, 120);
    list.addItem(QStringLiteral("第一项"));
    list.addItem(QStringLiteral("第二项"));
    list.setCurrentRow(0);
    list.show();
    QCoreApplication::processEvents();

    const QRect item = list.visualItemRect(list.item(0));
    ASSERT_FALSE(item.isEmpty());
    const int edgeY = item.center().y();
    QImage    image = list.viewport()->grab().toImage();
    EXPECT_EQ(image.pixelColor(item.left() + 1, edgeY), palette.accent) << "高对比度档的选中项没有 2px 主色边";
    EXPECT_EQ(image.pixelColor(item.right() - 10, edgeY), palette.accentSoft) << "选中底没铺 accentSoft";

    GyanisScribe::Gui::setTextThemeKind(GyanisScribe::Gui::ThemeKind::Light);
    list.viewport()->update();
    QCoreApplication::processEvents();
    image = list.viewport()->grab().toImage();
    EXPECT_EQ(image.pixelColor(item.left() + 1, edgeY), GyanisScribe::Gui::activePalette().accentSoft) << "浅色档的选中项不该有描边";
}

/**
 * @brief 钉住「选中项左侧补一条主色竖条」这个开关
 * @details 设置导航的选中底是 accentSoft、悬停底是 hover，浅深档两者只差一档明度，
 *          所以导航另配一条左竖条。开着的列表里，选中项靠左的十几个像素内必须出现主色，
 *          未选中的那一项不许有；关掉之后同一块区域必须退回 accentSoft，
 *          说明条子只跟着这个开关走，不是底色本身带出来的。
 */
TEST_F(CornerControlsFixture, ListWidgetSelectionBarMarksTheCurrentItem)
{
    const auto &palette = GyanisScribe::Gui::activePalette();

    GyanisScribe::Gui::ListWidget list;
    list.resize(200, 120);
    list.addItem(QStringLiteral("第一项"));
    list.addItem(QStringLiteral("第二项"));
    list.setSelectionBarVisible(true);
    list.setCurrentRow(0);
    list.show();
    QCoreApplication::processEvents();

    // 条子画在项内左侧留白里：只在项的左沿到左沿加十来像素之间找，别扫到文字上
    const auto hasBar = [&palette](const QImage &image, const QRect &item)
    {
        for (int x = item.left(); x <= item.left() + 10; ++x)
        {
            if (image.pixelColor(x, item.center().y()) == palette.accent)
            {
                return true;
            }
        }
        return false;
    };

    const QRect selected = list.visualItemRect(list.item(0));
    const QRect plain    = list.visualItemRect(list.item(1));
    ASSERT_FALSE(selected.isEmpty());
    ASSERT_FALSE(plain.isEmpty());

    QImage image = list.viewport()->grab().toImage();
    EXPECT_TRUE(hasBar(image, selected)) << "选中项左侧没有主色竖条";
    EXPECT_FALSE(hasBar(image, plain)) << "未选中的项也画了竖条";

    list.setSelectionBarVisible(false);
    QCoreApplication::processEvents();
    image = list.viewport()->grab().toImage();
    EXPECT_FALSE(hasBar(image, selected)) << "关掉开关后选中项还留着竖条";
}

/**
 * @brief 钉住输入类控件的连续曲率填充
 * @details 宿主铺红底：控件中心必须是 controlFill，左上角必须露出宿主色，
 *          后者说明方角没有填满——圆角路径画在控件自己的矩形里。
 */
TEST_F(CornerControlsFixture, LineEditPaintsControlFill)
{
    QWidget host;
    host.resize(220, 60);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});
    auto *edit = new GyanisScribe::Gui::LineEdit{&host};
    edit->setGeometry(10, 10, 200, 32);
    host.show();
    QCoreApplication::processEvents();
    const QImage image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(120, 26), GyanisScribe::Gui::activePalette().controlFill);
    EXPECT_EQ(image.pixelColor(10, 10), (QColor{255, 0, 0}));
}

TEST_F(CornerControlsFixture, ComboBoxPaintsControlFill)
{
    QWidget host;
    host.resize(220, 60);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});
    auto *combo = new GyanisScribe::Gui::ComboBox{&host};
    combo->addItem(QStringLiteral("一"));
    combo->setGeometry(10, 10, 200, 32);
    host.show();
    QCoreApplication::processEvents();
    const QImage image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(120, 26), GyanisScribe::Gui::activePalette().controlFill);
    EXPECT_EQ(image.pixelColor(10, 10), (QColor{255, 0, 0}));
}

/**
 * @brief 钉住下拉弹层用的是连续曲率视图
 * @details 收起态由 paintEvent 自绘，弹层却由 QComboBox 在内部容器里显示；
 *          setView 之后弹层视图必须是 Gui::ListView，视口的悬停属性与鼠标跟踪也要打开，
 *          否则 ItemDelegate 的 State_MouseOver 分支永远不跑；省略模式保持 Qt 默认弹层的中间省略。
 */
TEST_F(CornerControlsFixture, ComboBoxPopupsUseTheSquircleListView)
{
    GyanisScribe::Gui::ComboBox combo;
    combo.addItem(QStringLiteral("一"));
    auto *comboView = dynamic_cast<GyanisScribe::Gui::ListView *>(combo.view());
    ASSERT_NE(comboView, nullptr) << "下拉框的弹层没用 Gui::ListView";
    EXPECT_TRUE(comboView->viewport()->testAttribute(Qt::WA_Hover)) << "弹层视口没开 WA_Hover";
    EXPECT_TRUE(comboView->viewport()->hasMouseTracking()) << "弹层视口没开鼠标跟踪";
    EXPECT_TRUE(comboView->window()->testAttribute(Qt::WA_TranslucentBackground)) << "弹层窗口没开透明背景，圆角外会露出方底";
    EXPECT_TRUE(comboView->window()->testAttribute(Qt::WA_NoSystemBackground)) << "弹层窗口还在铺系统底色";
    EXPECT_EQ(comboView->textElideMode(), Qt::ElideMiddle) << "弹层视图的省略模式偏离了 Qt 默认弹层的中间省略";

    GyanisScribe::Gui::FontComboBox fontCombo;
    auto *fontView = dynamic_cast<GyanisScribe::Gui::ListView *>(fontCombo.view());
    ASSERT_NE(fontView, nullptr) << "字体下拉框的弹层没用 Gui::ListView";
    EXPECT_TRUE(fontView->viewport()->testAttribute(Qt::WA_Hover)) << "字体弹层视口没开 WA_Hover";
    EXPECT_TRUE(fontView->window()->testAttribute(Qt::WA_TranslucentBackground)) << "字体弹层窗口没开透明背景";
}

/**
 * @brief 钉住弹层视图自己铺容器底并让出圆角
 * @details 样式表已删掉 QComboBox QAbstractItemView 的 background 与 border-radius，
 *          容器底只能由 ListView 在 event() 里画；中心取两行之下的一格必须是 surface，
 *          左上角取自身抓图必须透明，方角没有把整块矩形填满。
 */
TEST_F(CornerControlsFixture, ListViewPaintsSurfaceAndLeavesCornersToThePopup)
{
    QStringListModel model{QStringList{QStringLiteral("第一项"), QStringLiteral("第二项")}};
    GyanisScribe::Gui::ListView view;
    view.resize(200, 120);
    view.setModel(&model);
    view.show();
    QCoreApplication::processEvents();

    const QImage image = view.grab().toImage();
    EXPECT_EQ(image.pixelColor(100, 100), GyanisScribe::Gui::activePalette().surface) << "弹层视图没铺 surface";
    EXPECT_EQ(image.pixelColor(0, 0).alpha(), 0) << "弹层视图左上角应透明";
}

/**
 * @brief 钉住三档样式表下的弹层视图仍是自绘底
 * @details 其余弹层用例都没有挂应用样式表；三份 QSS 的 QComboBox QAbstractItemView 规则一旦补回
 *          background 或 border-radius，方底会压在自绘圆角上而用例仍全绿。
 *          弹层不打开时视图不可见、抓不到像素，这里在组合框下挂一个同源的 ListView 探针，
 *          让它走同一条 QComboBox QAbstractItemView 规则：中心必须是这一档的 surface，
 *          左上角必须透明；收尾把样式表与档位还原，别把状态留给后面的用例。
 */
TEST_F(CornerControlsFixture, ThemedPopupViewsKeepTheSquircleSurface)
{
    struct StyleSheetGuard
    {
        QString previous = qApp->styleSheet();

        ~StyleSheetGuard()
        {
            qApp->setStyleSheet(previous);
        }
    } styleSheetGuard;
    struct ThemeKindGuard
    {
        GyanisScribe::Gui::ThemeKind previous = GyanisScribe::Gui::activeThemeKind();

        ~ThemeKindGuard()
        {
            GyanisScribe::Gui::setTextThemeKind(previous);
        }
    } themeKindGuard;

    for (const auto kind: {GyanisScribe::Gui::ThemeKind::Light, GyanisScribe::Gui::ThemeKind::Dark, GyanisScribe::Gui::ThemeKind::HighContrast})
    {
        qApp->setStyleSheet(GyanisScribe::Gui::ThemeManager::styleSheetFor(kind));
        GyanisScribe::Gui::setTextThemeKind(kind);

        GyanisScribe::Gui::ComboBox combo;
        combo.resize(240, 160);
        combo.show();
        // 弹层要等打开才可见，抓不到离屏像素；这里用同源的 ListView 挂在组合框下，
        // 走同一条 QComboBox QAbstractItemView 规则，再按普通控件抓图
        auto *view = new GyanisScribe::Gui::ListView{&combo};
        view->setGeometry(20, 20, 200, 120);
        view->show();
        QCoreApplication::processEvents();
        const QImage image = view->grab().toImage();
        ASSERT_FALSE(image.isNull());
        EXPECT_EQ(image.pixelColor(100, 100), GyanisScribe::Gui::paletteFor(kind).surface)
                << static_cast<int>(kind) << " 档下弹层视图没铺该档 surface；中心取色 " << image.pixelColor(100, 100).name(QColor::HexArgb).toStdString();
        // 弹层是压在别的内容上的浮层：三档都要一圈 borderStrong 微边缘，浅深档 1px、高对比度档 2px。
        // 顶边中点在文字与项高亮之外，那里没有这一档的 borderStrong 就说明描边只落在高对比度档
        // 描边走抗锯齿路径，直边上某一通道也可能有 1 级的覆盖舍入；要求不透明且各通道贴近 borderStrong，
        // 不能把 surface 或透明像素当成描边。与半透明手柄的取样判据相同：alpha 精确、RGB 每通道 ±2
        const QColor topEdge = image.pixelColor(image.width() / 2, 0);
        const QColor border = GyanisScribe::Gui::paletteFor(kind).borderStrong;
        EXPECT_EQ(topEdge.alpha(), border.alpha())
                << static_cast<int>(kind) << " 档下弹层视图的顶边没有不透明的 borderStrong 微边缘；顶边取色 "
                << topEdge.name(QColor::HexArgb).toStdString();
        const auto describeTopEdge = [&]()
        { return std::format("{} 档下弹层顶边取色 {}", static_cast<int>(kind), topEdge.name(QColor::HexArgb).toStdString()); };
        EXPECT_LE(std::abs(topEdge.red() - border.red()), 2) << describeTopEdge();
        EXPECT_LE(std::abs(topEdge.green() - border.green()), 2) << describeTopEdge();
        EXPECT_LE(std::abs(topEdge.blue() - border.blue()), 2) << describeTopEdge();
        EXPECT_EQ(image.pixelColor(0, 0).alpha(), 0) << static_cast<int>(kind) << " 档下弹层视图左上角不透明，方角底又回来了；左上角取色 "
                                                     << image.pixelColor(0, 0).name(QColor::HexArgb).toStdString();
    }
}

/**
 * @brief 钉住 showPopup 只兜底核对弹层委托
 * @details Qt 不在 showPopup 里重装委托，ListView 构造时装的 ItemDelegate 会一直留着；
 *          这里先在视图上放一个普通委托当替身，模拟委托被换掉的情形，走一次 showPopup() 后必须补回 ItemDelegate。
 *          第二次打开只能做类型核对，不得再新建委托，否则每次打开都会多出一个。
 *          弹层在无交互桌面的测试进程里不会真的显示，所以委托判据只核类型、不核窗口可见性；
 *          容器左上角取自身渲染结果的 alpha，确认顶层窗口没在圆角外铺一块方底。
 */
TEST_F(CornerControlsFixture, ComboBoxReplacesThePopupDelegateAfterShowPopup)
{
    GyanisScribe::Gui::ComboBox combo;
    combo.addItem(QStringLiteral("第一项"));
    combo.addItem(QStringLiteral("第二项"));
    combo.resize(200, 32);
    combo.show();
    QCoreApplication::processEvents();

    auto *standIn = new QStyledItemDelegate{combo.view()};
    combo.view()->setItemDelegate(standIn);
    ASSERT_EQ(combo.view()->itemDelegate(), standIn);

    combo.showPopup();
    auto *installed = combo.view()->itemDelegate();
    ASSERT_NE(qobject_cast<GyanisScribe::Gui::ItemDelegate *>(installed), nullptr) << "弹层委托没有在 showPopup 之后补回 ItemDelegate";

    const QImage popupImage = combo.view()->window()->grab().toImage();
    EXPECT_EQ(popupImage.pixelColor(0, 0).alpha(), 0) << "弹层容器左上角应透明，不能露出方形窗口底";

    combo.hidePopup();
    combo.showPopup();
    EXPECT_EQ(combo.view()->itemDelegate(), installed) << "第二次打开又分配了一个委托";
    combo.hidePopup();
}

/**
 * @brief 钉住字体下拉弹层保留按族名预览的委托
 * @details 字体下拉框的视图在构造与 showPopup 之后都必须装 FontItemDelegate，
 *          普通下拉框仍用 ItemDelegate。离屏绘制一条族名项，委托准备出的字体族
 *          必须等于该项文本，否则弹层里的字体名会全部退回界面字体。
 */
TEST_F(CornerControlsFixture, FontComboPopupKeepsTheFamilyPreviewDelegate)
{
    GyanisScribe::Gui::FontComboBox fontCombo;
    EXPECT_NE(qobject_cast<GyanisScribe::Gui::FontItemDelegate *>(fontCombo.view()->itemDelegate()), nullptr) << "字体下拉框构造后没有装 FontItemDelegate";

    fontCombo.showPopup();
    EXPECT_NE(qobject_cast<GyanisScribe::Gui::FontItemDelegate *>(fontCombo.view()->itemDelegate()), nullptr) << "showPopup 之后字体预览委托被换掉了";
    fontCombo.hidePopup();

    GyanisScribe::Gui::ComboBox combo;
    combo.addItem(QStringLiteral("一"));
    EXPECT_EQ(qobject_cast<GyanisScribe::Gui::FontItemDelegate *>(combo.view()->itemDelegate()), nullptr) << "普通下拉框不该用字体预览委托";
    EXPECT_NE(dynamic_cast<GyanisScribe::Gui::ItemDelegate *>(combo.view()->itemDelegate()), nullptr) << "普通下拉框的弹层委托没走 ItemDelegate";

    const QString family = QStringLiteral("Courier New");
    ASSERT_NE(QFont{family}.family(), QApplication::font().family()) << "判据前提没构造出来：项族名与界面字体相同";

    QStringListModel          model{QStringList{family}};
    RecordingFontItemDelegate delegate;
    QImage                    image{120, 28, QImage::Format_ARGB32_Premultiplied};
    image.fill(Qt::transparent);
    QStyleOptionViewItem option;
    option.rect  = QRect{0, 0, 120, 28};
    option.state = QStyle::State_Enabled;
    {
        QPainter painter{&image};
        delegate.paint(&painter, option, model.index(0, 0));
    }
    EXPECT_EQ(delegate.preparedFamily, family) << "委托准备出的绘制字体还是界面字体，没有换成项自己的族名";
}

TEST_F(CornerControlsFixture, TextEditPaintsControlFill)
{
    QWidget host;
    host.resize(220, 120);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});
    auto *edit = new GyanisScribe::Gui::TextEdit{&host};
    edit->setGeometry(10, 10, 200, 100);
    host.show();
    QCoreApplication::processEvents();
    const QImage image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(120, 60), GyanisScribe::Gui::activePalette().controlFill);
    EXPECT_EQ(image.pixelColor(10, 10), (QColor{255, 0, 0}));
}

TEST_F(CornerControlsFixture, SpinBoxPaintsControlFill)
{
    QWidget host;
    host.resize(220, 60);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});
    auto *spin = new GyanisScribe::Gui::SpinBox{&host};
    spin->setGeometry(10, 10, 200, 32);
    host.show();
    QCoreApplication::processEvents();
    const QImage image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(60, 26), GyanisScribe::Gui::activePalette().controlFill);
}

/**
 * @brief 钉住数字框在主题样式表下仍画得出取值
 * @details Qt 6.12 的 QStyleSheetStyle 在微调框关掉原生按钮（NoButtons）、且自身命中带边框
 *          或内边距的样式表规则时，会把内部行编辑的矩形收成 1px 宽。取值文本还在，
 *          界面上却只剩一片空白。这里套上真实的浅色样式表，要求行编辑占住微调框的内容区，
 *          并在避开右侧自绘上下按钮的区域里数出取值文本的深色笔画。
 */
TEST_F(CornerControlsFixture, SpinBoxKeepsItsValueVisibleUnderTheThemeStyleSheet)
{
    struct StyleSheetGuard
    {
        QString previous = qApp->styleSheet();

        ~StyleSheetGuard()
        {
            qApp->setStyleSheet(previous);
        }
    } guard;
    qApp->setStyleSheet(GyanisScribe::Gui::ThemeManager::styleSheetFor(GyanisScribe::Gui::ThemeKind::Light));

    QWidget host;
    host.resize(240, 60);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});
    auto *spin = new GyanisScribe::Gui::SpinBox{&host};
    spin->setRange(0, 1000);
    spin->setSuffix(QStringLiteral(" 条"));
    spin->setValue(200);
    spin->setGeometry(10, 10, 200, 32);
    host.show();
    QCoreApplication::processEvents();
    // 焦点会带出一条闪烁光标，光标笔画不能被当成取值文本
    spin->clearFocus();
    spin->update();
    QCoreApplication::processEvents();

    auto *edit = spin->findChild<QLineEdit *>();
    ASSERT_NE(edit, nullptr) << "微调框没有内部行编辑，判据没有落点";
    EXPECT_GT(edit->width(), 1) << "内部行编辑被样式表收成一条线，取值画不出来";
    EXPECT_GT(edit->height(), 1) << "内部行编辑没有高度，取值画不出来";

    const QImage image = spin->grab().toImage();
    // 右侧留给自绘的上下按钮，箭头笔画不能算成取值文本
    const int ink = countInkPixels(image, QRect{0, 0, spin->width() - 26, spin->height()});
    EXPECT_GT(ink, 20) << "数字框的内容区里没有成形的深色笔画，取值不可见";
}

/**
 * @brief 钉住滑块自绘槽与手柄
 * @details 样式表已没有 QSlider 规则，槽、已走过的子页与手柄都由 Gui::Slider 画。
 *          值 50 落在「控件宽减手柄边长」区间的中点，取样两处：手柄中心必须是主色，
 *          手柄右侧必须只剩槽的静默底。只断言「不是全透明」不行——控件底会把整块铺满，
 *          那样不画任何笔也能过。滑块放在宿主里并把焦点留在宿主上，手柄才不会落成
 *          聚焦反转档（底色芯加正文色圈）。
 */
TEST_F(CornerControlsFixture, SliderPaintsGrooveAndHandle)
{
    QWidget host;
    auto   *slider = new GyanisScribe::Gui::Slider{Qt::Horizontal, &host};
    slider->setRange(0, 100);
    slider->setValue(50);
    slider->setGeometry(0, 0, 160, 20);
    host.resize(160, 20);
    host.setFocusPolicy(Qt::StrongFocus);
    host.show();
    host.setFocus();
    QCoreApplication::processEvents();
    ASSERT_FALSE(slider->hasFocus()) << "焦点没留在宿主上，手柄会落成聚焦反转档";
    const QImage image = slider->grab().toImage();
    EXPECT_EQ(image.pixelColor(80, 10), GyanisScribe::Gui::activePalette().accent) << "手柄中心没画成主色";
    EXPECT_EQ(image.pixelColor(150, 10), GyanisScribe::Gui::activePalette().mutedFill) << "手柄右侧的槽没铺静默底";
}

/**
 * @brief 钉住滑块的按下命中与画出来的手柄同宽
 * @details QSlider 的按下命中与拖动换算都问 PM_SliderLength；样式仍按原生长度给值时，
 *          按在手柄可见边缘上会被判成点槽，滑块会直接跳一档。判据先核对样式给出的长度，
 *          再按自绘手柄的同一个位置按下，滑块必须进入拖动态。
 */
TEST_F(CornerControlsFixture, SliderHandleHitTestingMatchesThePaintedHandle)
{
    GyanisScribe::Gui::Slider slider{Qt::Horizontal};
    slider.setRange(0, 100);
    slider.setValue(50);
    slider.resize(160, 20);
    slider.show();
    QCoreApplication::processEvents();

    EXPECT_EQ(slider.style()->pixelMetric(QStyle::PM_SliderLength, nullptr, &slider), GyanisScribe::Gui::kSliderHandleEdge)
            << "样式给出的手柄长度与自绘手柄不同宽";
    const int position = slider.style()->sliderPositionFromValue(slider.minimum(), slider.maximum(), slider.value(), slider.width() - GyanisScribe::Gui::kSliderHandleEdge, false);
    const QPoint pressPoint{position + 1, slider.height() / 2};
    QMouseEvent press{QEvent::MouseButtonPress, QPointF{pressPoint}, QPointF{pressPoint}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QCoreApplication::sendEvent(&slider, &press);
    EXPECT_TRUE(slider.isSliderDown()) << "按在手柄左沿内侧没有开始拖动：命中几何与自绘手柄不同宽";

    QMouseEvent release{QEvent::MouseButtonRelease, QPointF{pressPoint}, QPointF{pressPoint}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QCoreApplication::sendEvent(&slider, &release);
}

/**
 * @brief 钉住滚动条自绘圆角手柄、轨道透明与悬停加深
 * @details 样式表已没有 QScrollBar 规则，手柄由 Gui::ScrollBar 按细槽档画。值 0 时手柄贴着内轨道
 *          上端、最短 24px：手柄中心的颜色与透明度必须等于该档的静息值，整块铺满、换了颜色或
 *          画错一档透明度都会红；轨道其余位置必须透明。悬停档单独发一次进入事件，
 *          同一个取样点要加深一档。
 */
TEST_F(CornerControlsFixture, ScrollBarPaintsRoundedHandle)
{
    GyanisScribe::Gui::ScrollBar bar{Qt::Vertical};
    bar.setRange(0, 100);
    bar.setPageStep(20);
    bar.setValue(0);
    bar.resize(10, 120);
    bar.show();
    QCoreApplication::processEvents();

    const QPoint handleCenter{5, 2 + 12};
    const QColor lightRest{20, 20, 18, 41};
    const QColor lightHover{20, 20, 18, 82};
    const QColor darkRest{232, 232, 227, 36};

    QImage image = bar.grab().toImage();
    expectHandleColor(image.pixelColor(handleCenter), lightRest);
    EXPECT_EQ(image.pixelColor(5, 0).alpha(), 0) << "轨道上端应透明；实际取色 " << image.pixelColor(5, 0).name(QColor::HexArgb).toStdString();
    EXPECT_EQ(image.pixelColor(5, 60).alpha(), 0) << "手柄下沿以外应透明；实际取色 " << image.pixelColor(5, 60).name(QColor::HexArgb).toStdString();

    QEnterEvent enter{QPointF{handleCenter}, bar.mapToGlobal(handleCenter), QPointF{handleCenter}};
    QCoreApplication::sendEvent(&bar, &enter);
    ASSERT_TRUE(bar.underMouse()) << "前提没构造出来：进入事件没让滚动条进入悬停态";
    bar.update();
    QCoreApplication::processEvents();
    image = bar.grab().toImage();
    expectHandleColor(image.pixelColor(handleCenter), lightHover);

    QEvent leave{QEvent::Leave};
    QCoreApplication::sendEvent(&bar, &leave);
    ASSERT_FALSE(bar.underMouse());

    GyanisScribe::Gui::setTextThemeKind(GyanisScribe::Gui::ThemeKind::Dark);
    bar.update();
    QCoreApplication::processEvents();
    image = bar.grab().toImage();
    expectHandleColor(image.pixelColor(handleCenter), darkRest);
    GyanisScribe::Gui::setTextThemeKind(GyanisScribe::Gui::ThemeKind::Light);
}

/**
 * @brief 钉住滚动条命中几何与自绘手柄同源
 * @details 样式表删掉 QScrollBar 规则后，命中测试会退回原生风格的尺寸，与自绘的 10px 粗细、
 *          2px 留白、24px 最短手柄对不上：手柄两端会落进翻页区，拖动也换算到另一条轨道上。
 *          这里按 QScrollBar 的状态组一份 QStyleOptionSlider：样式给出的滑块矩形必须与
 *          Gui::scrollBarSliderRect() 完全相同，命中测试在手柄中心与下沿内侧都必须返回滑块；
 *          手柄以外一格必须是透明的。最后按下手柄中心再往下拖，值要跟着变。
 */
TEST_F(CornerControlsFixture, ScrollBarHitTestingFollowsThePaintedHandle)
{
    GyanisScribe::Gui::ScrollBar bar{Qt::Vertical};
    bar.setRange(0, 100);
    bar.setPageStep(20);
    bar.setValue(0);
    bar.resize(10, 120);
    bar.show();
    QCoreApplication::processEvents();

    QStyleOptionSlider option;
    option.initFrom(&bar);
    option.orientation       = bar.orientation();
    option.minimum           = bar.minimum();
    option.maximum           = bar.maximum();
    option.pageStep          = bar.pageStep();
    option.sliderPosition    = bar.sliderPosition();
    option.sliderValue       = bar.value();
    option.rect              = bar.rect();
    option.subControls       = QStyle::SC_All;
    option.activeSubControls = QStyle::SC_None;

    const QRect slider = bar.style()->subControlRect(QStyle::CC_ScrollBar, &option, QStyle::SC_ScrollBarSlider, &bar);
    ASSERT_FALSE(slider.isEmpty()) << "样式没给出滑块矩形，命中和拖动都会退成无控件";
    EXPECT_EQ(slider, GyanisScribe::Gui::scrollBarSliderRect(option, bar).toRect()) << "样式给出的滑块矩形与自绘手柄不同源";
    // 值 0 时手柄贴内轨道上端，粗细 10 减去两侧 2px 留白，最短 24px
    EXPECT_EQ(slider, (QRect{2, 2, 6, 24}));

    const QPoint center = slider.center();
    EXPECT_EQ(bar.style()->hitTestComplexControl(QStyle::CC_ScrollBar, &option, center, &bar), QStyle::SC_ScrollBarSlider) << "手柄中心被判成了别的子控件";
    const QPoint lowerHandle{center.x(), slider.top() + slider.height() - 1};
    EXPECT_EQ(bar.style()->hitTestComplexControl(QStyle::CC_ScrollBar, &option, lowerHandle, &bar), QStyle::SC_ScrollBarSlider) << "手柄下沿内侧落进了翻页区";

    const QImage image = bar.grab().toImage();
    EXPECT_GT(image.pixelColor(center).alpha(), 0) << "命中矩形中心没有画出手柄";
    EXPECT_EQ(image.pixelColor(5, slider.top() + slider.height()).alpha(), 0) << "手柄下沿以外应透明";

    QMouseEvent press{QEvent::MouseButtonPress, QPointF{center}, QPointF{center}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QCoreApplication::sendEvent(&bar, &press);
    ASSERT_TRUE(bar.isSliderDown()) << "按在手柄中心没有开始拖动";
    const QPointF dragPoint{static_cast<qreal>(center.x()), static_cast<qreal>(center.y() + 50)};
    QMouseEvent   drag{QEvent::MouseMove, dragPoint, dragPoint, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QCoreApplication::sendEvent(&bar, &drag);
    EXPECT_GT(bar.value(), 0) << "拖动之后值没变，拖动换算没走同一份几何";
    QMouseEvent release{QEvent::MouseButtonRelease, dragPoint, dragPoint, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QCoreApplication::sendEvent(&bar, &release);
}

/**
 * @brief 钉住三个自绘滚动区挂的是本类的滚动条
 * @details 样式表不再给 QScrollBar 尺寸与颜色，挂回原生滚动条就没有圆角手柄；
 *          文本区、列表与弹层视图在构造时就要换掉两条滚动条。
 */
TEST_F(CornerControlsFixture, GuiScrollAreasUseTheSquircleScrollBars)
{
    GyanisScribe::Gui::TextEdit   text;
    GyanisScribe::Gui::ListWidget list;
    GyanisScribe::Gui::ListView   view;
    for (auto *area: {static_cast<QAbstractScrollArea *>(&text), static_cast<QAbstractScrollArea *>(&list), static_cast<QAbstractScrollArea *>(&view)})
    {
        EXPECT_NE(qobject_cast<GyanisScribe::Gui::ScrollBar *>(area->verticalScrollBar()), nullptr) << "垂直滚动条还是原生件";
        EXPECT_NE(qobject_cast<GyanisScribe::Gui::ScrollBar *>(area->horizontalScrollBar()), nullptr) << "水平滚动条还是原生件";
    }
}

TEST_F(CornerControlsFixture, HighContrastInputFocusDrawsAccentBorder)
{
    GyanisScribe::Gui::setTextThemeKind(GyanisScribe::Gui::ThemeKind::HighContrast);
    QWidget host;
    host.resize(220, 60);
    host.setAutoFillBackground(true);
    host.setPalette(QPalette{QColor{255, 0, 0}});
    auto *edit = new GyanisScribe::Gui::LineEdit{&host};
    edit->setGeometry(10, 10, 200, 34);
    host.show();
    edit->setFocus(Qt::TabFocusReason);
    QCoreApplication::processEvents();
    const QImage image = host.grab().toImage();
    EXPECT_EQ(image.pixelColor(110, 10), GyanisScribe::Gui::activePalette().accent);
    GyanisScribe::Gui::setTextThemeKind(GyanisScribe::Gui::ThemeKind::Light);
}

TEST_F(CornerControlsFixture, ControlPaletteMapsStatesToThemeRoles)
{
    const auto &palette = GyanisScribe::Gui::activePalette();
    EXPECT_EQ(GyanisScribe::Gui::buttonColors(palette, GyanisScribe::Gui::ThemeKind::Light, false, true, false, false, false, false).fill,
              palette.controlFill);
    EXPECT_EQ(GyanisScribe::Gui::buttonColors(palette, GyanisScribe::Gui::ThemeKind::Light, false, false, false, false, false, false).fill,
              palette.mutedFill);
    EXPECT_EQ(GyanisScribe::Gui::buttonColors(palette, GyanisScribe::Gui::ThemeKind::Light, true, true, false, false, false, false).fill,
              palette.accent);
    EXPECT_EQ(GyanisScribe::Gui::buttonColors(palette, GyanisScribe::Gui::ThemeKind::HighContrast, false, true, false, false, true, false).borderWidth,
              2);

    // 高对比度档的控件不靠底色分层：无焦点也要一圈 borderStrong 2px 边，
    // 有焦点时换成主色边，不能被静息边盖回去
    const auto &contrast = GyanisScribe::Gui::paletteFor(GyanisScribe::Gui::ThemeKind::HighContrast);
    const auto  resting  = GyanisScribe::Gui::buttonColors(contrast, GyanisScribe::Gui::ThemeKind::HighContrast, false, true, false, false, false, false);
    EXPECT_EQ(resting.border, contrast.borderStrong);
    EXPECT_EQ(resting.borderWidth, 2);
    const auto focused = GyanisScribe::Gui::buttonColors(contrast, GyanisScribe::Gui::ThemeKind::HighContrast, false, true, false, false, true, false);
    EXPECT_EQ(focused.border, contrast.accent) << "聚焦的主色边被静息黑边盖住了";

    // 工具按钮在这一档选中时同样保留主色边，对齐 QSS 的 QToolButton:checked；
    // 禁用态的 :disabled 把边压成透明，输入控件无焦点也有一圈 borderStrong 2px 边
    const auto checkedTool = GyanisScribe::Gui::toolButtonColors(contrast, GyanisScribe::Gui::ThemeKind::HighContrast, true, true, false, false, false, false);
    EXPECT_EQ(checkedTool.border, contrast.accent);
    EXPECT_EQ(checkedTool.borderWidth, 2);
    const auto checkedDisabled = GyanisScribe::Gui::toolButtonColors(contrast, GyanisScribe::Gui::ThemeKind::HighContrast, true, false, false, false, false, false);
    EXPECT_EQ(checkedDisabled.borderWidth, 0) << "禁用态的工具按钮不该有可见边";
    const auto restingInput = GyanisScribe::Gui::inputColors(contrast, GyanisScribe::Gui::ThemeKind::HighContrast, true, false, false, false);
    EXPECT_EQ(restingInput.border, contrast.borderStrong);
    EXPECT_EQ(restingInput.borderWidth, 2);
}

/**
 * @brief 钉住色板按钮按 WCAG 对比度择优取深色或白色标签
 * @details 旧实现按 BT.601 亮度阈值一刀切：中亮度底色（如 0,136,187）会配白字，
 *          对比度只有 4.01:1。这里取几支中亮度色：前两支按 WCAG 必须落到近黑，
 *          第三支仍应以白字胜出；标签笔画像素计数直接判实际落笔色。
 */
TEST_F(CornerControlsFixture, SwatchLabelPicksTheHigherContrastInkForMidLuminanceColors)
{
    struct SwatchCase
    {
        QColor  fill;
        QString label;
        bool    expectNearBlack;
    };
    // 期望值按 WCAG 2.1 相对亮度算：0x141412 对第一支 4.60:1、对第二支 4.88:1；白色对第三支 4.98:1
    const SwatchCase cases[] = {
        {QColor{0, 136, 187}, QStringLiteral("中亮青"), true},
        {QColor{0, 153, 0}, QStringLiteral("中绿"), true},
        {QColor{0, 119, 170}, QStringLiteral("深青"), false},
    };
    const auto isWhite     = [](const QColor &color) { return color.alpha() == 255 && color.red() > 240 && color.green() > 240 && color.blue() > 240; };
    const auto isNearBlack = [](const QColor &color) { return color.alpha() == 255 && color.red() < 60 && color.green() < 60 && color.blue() < 60; };

    for (const auto &entry: cases)
    {
        GyanisScribe::Gui::Button button{QStringLiteral("ABB"), nullptr};
        button.setSwatchColor(entry.fill);
        button.resize(96, 30);
        button.show();
        QCoreApplication::processEvents();
        // 刚显示时首个按钮会拿到焦点，聚焦描边与圆角反锯齿都落在边带上；这里只量标签区域的墨水
        button.clearFocus();
        QCoreApplication::processEvents();

        const QImage image = button.grab().toImage();
        const QRect  ink   = button.rect().adjusted(8, 5, -8, -5);
        if (entry.expectNearBlack)
        {
            EXPECT_GT(countPixelsWhere(image, ink, isNearBlack), 10) << entry.label.toStdString() << " 底色没有配近黑标签";
            EXPECT_EQ(countPixelsWhere(image, ink, isWhite), 0) << entry.label.toStdString() << " 底色还在用对比度不足的白字";
        }
        else
        {
            EXPECT_GT(countPixelsWhere(image, ink, isWhite), 10) << entry.label.toStdString() << " 底色应保留白字";
            EXPECT_EQ(countPixelsWhere(image, ink, isNearBlack), 0) << entry.label.toStdString() << " 底色误配了近黑标签";
        }
    }
}

/**
 * @brief 钉住直接拨委托的选中竖条开关也会请求重绘
 * @details 列表的封装会自己再调一次 viewport()->update()，但委托才是开关的宿主：
 *          只拨委托时旧实现改了成员却不排重绘，画面要等下一次无关刷新才变。
 *          这里不碰视图的 update，只数视口的 Paint 事件并在抓图里核对竖条。
 */
TEST_F(CornerControlsFixture, SelectionBarToggleOnDelegateSchedulesRepaint)
{
    GyanisScribe::Gui::ListWidget list;
    list.resize(200, 120);
    list.addItem(QStringLiteral("第一项"));
    list.addItem(QStringLiteral("第二项"));
    list.setSelectionBarVisible(false);
    list.setCurrentRow(0);
    list.show();
    QCoreApplication::processEvents();

    auto *delegate = qobject_cast<GyanisScribe::Gui::ItemDelegate *>(list.itemDelegate());
    ASSERT_NE(delegate, nullptr);

    class PaintCounter final : public QObject
    {
    public:
        explicit PaintCounter(QObject *parent = nullptr) : QObject{parent}
        {
        }

        int paints = 0;

    protected:
        bool eventFilter(QObject *watched, QEvent *event) override
        {
            if (event->type() == QEvent::Paint)
            {
                ++paints;
            }
            return QObject::eventFilter(watched, event);
        }
    };
    PaintCounter counter;
    list.viewport()->installEventFilter(&counter);

    delegate->setSelectionBarVisible(true);
    QCoreApplication::processEvents();
    EXPECT_GT(counter.paints, 0) << "只拨委托开关没有排重绘";

    const auto &palette = GyanisScribe::Gui::activePalette();
    const QImage image  = list.viewport()->grab().toImage();
    const QRect selected = list.visualItemRect(list.item(0));
    ASSERT_FALSE(selected.isEmpty());
    bool hasBar = false;
    for (int x = selected.left(); x <= selected.left() + 10; ++x)
    {
        if (image.pixelColor(x, selected.center().y()) == palette.accent)
        {
            hasBar = true;
            break;
        }
    }
    EXPECT_TRUE(hasBar) << "委托开关拨开后选中项左侧没有主色竖条";
}
