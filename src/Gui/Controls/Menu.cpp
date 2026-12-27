#include "Gui/Controls/Menu.h"

#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/PopupSurface.h"

#include <QAction>
#include <QColor>
#include <QPainter>
#include <QPen>
#include <QShowEvent>
#include <QWidgetAction>
#include <cmath>

namespace
{
    /**
     * @brief 让菜单窗口不铺系统底色，圆角外才能真的透明
     * @param menu 目标菜单
     * @note 菜单面板与边框由 SquircleStyle 按 PE_PanelMenu/PE_FrameMenu 跳过原生绘制；
     *       Qt 原生 QMenu 不在此列，属性同时把样式表规则限定到自绘类，
     *       系统文本控件的标准右键菜单因此保留原生面板与高亮
     */
    void applyTranslucentWindow(GyanisScribe::Gui::Menu &menu)
    {
        GyanisScribe::Gui::preparePopupSurface(&menu, GyanisScribe::Core::CornerRole::Panel);
    }
} // namespace

namespace GyanisScribe::Gui
{
    Menu::Menu(QWidget *parent) : QMenu(parent)
    {
        setProperty("squircle", true);
        applyTranslucentWindow(*this);
    }

    Menu::Menu(const QString &title, QWidget *parent) : QMenu(title, parent)
    {
        setProperty("squircle", true);
        applyTranslucentWindow(*this);
    }

    int menuShadowMargin()
    {
        return activeThemeKind() == ThemeKind::HighContrast ? 0 : kMenuShadowMargin;
    }

    void Menu::paintEvent(QPaintEvent *event)
    {
        QPainter painter{this};
        // 整窗是透明浮层：先清掉上一帧留下的像素，圆角与阴影之外才能真的透过去
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(rect(), Qt::transparent);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const int           shadow    = menuShadowMargin();
        const QRectF        panelRect = QRectF{rect()}.adjusted(shadow, shadow, -shadow, -shadow);
        const ThemePalette &palette   = activePalette();
        if (shadow > 0)
        {
            // 柔性阴影按距离逐层叠出：每层在上一层的剩余不透明度上再盖 alpha，
            // 累计到面板边缘处正好是目标深度；颜色随主题变化，浅色用文字墨色、深色用纯黑
            const bool   dark     = activeThemeKind() == ThemeKind::Dark;
            const int    maxAlpha = dark ? 120 : 34;
            QColor       ink      = dark ? QColor{Qt::black} : QColor{palette.text};
            const int    layer    = qRound(255.0 * (1.0 - std::pow(1.0 - maxAlpha / 255.0, 1.0 / shadow)));
            ink.setAlpha(layer);
            const Core::CornerShape shape = Core::cornerShapeFor(Core::CornerRole::Panel);
            for (int i = shadow; i >= 1; --i)
            {
                painter.fillPath(Core::continuousCornerPath(panelRect.adjusted(-i, -i, i, i), shape), ink);
            }
        }
        Core::paintContinuousCorner(painter, panelRect, Core::cornerShapeFor(Core::CornerRole::Panel), palette.surface,
                                    QPen{palette.borderStrong, static_cast<qreal>(themeBorderWidth(activeThemeKind()))});
        QMenu::paintEvent(event);
    }

    void Menu::showEvent(QShowEvent *event)
    {
        QMenu::showEvent(event);
        const int shadow = menuShadowMargin();
        if (shadow > 0)
        {
            // 子菜单的纵坐标由 Qt 按「第一项与父项齐头」算好，窗口整体上移阴影量后第一项会高出父项一截；
            // 子菜单只横向让出阴影，纵向保持 Qt 的摆放，面板打开时首项仍与父项齐平。
            // menuAction() 对每个 QMenu 都非空（构造时就建了默认 action），只有被 addMenu() 挂到
            // 另一个菜单上之后它才会被登记进对方的动作表（associatedObjects），据此区分根菜单与子菜单
            const bool isSubmenu = menuAction() != nullptr && !menuAction()->associatedObjects().isEmpty();
            move(isSubmenu ? pos() - QPoint(shadow, 0) : pos() - QPoint(shadow, shadow));
        }
    }
} // namespace GyanisScribe::Gui
