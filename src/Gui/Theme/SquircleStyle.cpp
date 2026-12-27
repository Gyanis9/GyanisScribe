#include "Gui/Theme/SquircleStyle.h"

#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Controls/Menu.h"
#include "Gui/Controls/ScrollBar.h"
#include "Gui/Controls/Slider.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/PopupSurface.h"

#include <QAbstractScrollArea>
#include <QApplication>
#include <QFontMetrics>
#include <QIcon>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QPointF>
#include <QRectF>
#include <QStyleOptionMenuItem>
#include <QStyleOptionSlider>
#include <QWidget>

namespace
{
    /// 进程内只装一次：重复包装会把上一次的代理套进新代理里
    bool s_installed = false;

    /**
     * @brief 控件是否是由本应用自绘的菜单
     * @param widget 待判定控件
     * @return 控件是 Gui::Menu 时为真
     * @details Gui::Menu 没有 Q_OBJECT，不能用 qobject_cast；菜单与代理样式同在 Gui 模块内，
     *          RTTI 判定足够。
     */
    bool isSquircleMenu(const QWidget *widget)
    {
        return dynamic_cast<const GyanisScribe::Gui::Menu *>(widget) != nullptr;
    }

    /**
     * @brief 是否压掉原生菜单面板与空区底
     * @param widget 目标控件
     * @return 目标不是 Qt 原生 QMenu 时为真
     * @details Gui::Menu 自绘菜单面板；QComboBox 的弹层容器也借 PE_PanelMenu 与 CE_MenuEmptyArea
     *          铺底，而它的面板由 Gui::ListView 自绘，同样要压掉。要放行的只有 Qt 自己造的
     *          原生 QMenu：系统文本控件的标准右键菜单属于这一类，面板与高亮必须落回原生风格。
     */
    bool suppressesNativeMenuChrome(const QWidget *widget)
    {
        return qobject_cast<const QMenu *>(widget) == nullptr || isSquircleMenu(widget);
    }

    /**
     * @brief 控件是否由自己铺底并画边界
     * @param widget 待判定控件
     * @return 控件自身或直接父控件带 squircle 属性时为真
     * @details 输入类在构造时打上 squircle 属性；微调框与可编辑下拉框内部的行编辑是子控件，
     *          它们自己没打属性，但原生面板同样会盖住外层的自绘底，所以父级判定也要算。
     */
    bool paintsItsOwnChrome(const QWidget *widget)
    {
        if (widget == nullptr)
        {
            return false;
        }
        if (widget->property("squircle").toBool())
        {
            return true;
        }
        const auto *parent = widget->parentWidget();
        return parent != nullptr && parent->property("squircle").toBool();
    }

    /**
     * @brief 控件是否是 Qt 内部的提示弹层窗口
     * @param widget 待判定控件
     * @return 类名链里带 QTipLabel 时为真
     * @details QToolTip 的窗口类型 QTipLabel 只在 Qt 私有头里声明，这里按类名认；
     *          提示窗是顶层原生窗口，透明底与掩膜开关都要在它身上单独落下。
     */
    bool isTipLabel(const QWidget *widget)
    {
        return widget != nullptr && widget->inherits("QTipLabel");
    }

    /**
     * @brief 自绘菜单项是否需要预留图标/勾选槽
     * @param item 菜单项绘制参数
     * @return 菜单内有图标、有可勾选项或本项带勾时为真
     * @details 与 QMenu::updateActionRects 判定 maxIconWidth 的口径一致：整列要么都留槽，
     *          要么都不留，同一菜单内文字才会对齐
     */
    bool menuItemHasLeadingSlot(const QStyleOptionMenuItem &item)
    {
        return item.maxIconWidth > 0 || item.menuHasCheckableItems || item.checkType != QStyleOptionMenuItem::NotCheckable || !item.icon.isNull();
    }

    /**
     * @brief 画一枚细线折角箭头
     * @param painter 目标画家（已开抗锯齿）
     * @param a 起点
     * @param tip 尖端
     * @param b 终点
     * @param pen 画笔
     */
    void drawMenuChevron(QPainter &painter, const QPointF &a, const QPointF &tip, const QPointF &b, const QPen &pen)
    {
        QPainterPath path;
        path.moveTo(a);
        path.lineTo(tip);
        path.lineTo(b);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
    }
} // namespace

namespace GyanisScribe::Gui
{
    void SquircleStyle::install()
    {
        if (!s_installed)
        {
            QApplication::setStyle(new SquircleStyle);
            s_installed = true;
        }
    }

    void SquircleStyle::polish(QWidget *widget)
    {
        QProxyStyle::polish(widget);
        // 提示窗与下拉弹层都由 Qt 在显示时现建：透明底要赶在原生表面创建前落下，
        // 晚一步整窗就落到不透明表面上，圆角外只剩黑块
        if (isTipLabel(widget) || widget->windowType() == Qt::ToolTip)
        {
            preparePopupSurface(widget, Core::CornerRole::Compact);
        }
        else if (widget->inherits("QComboBoxPrivateContainer"))
        {
            preparePopupSurface(widget, Core::CornerRole::Control);
        }
    }

    int SquircleStyle::styleHint(const StyleHint hint, const QStyleOption *option, const QWidget *widget, QStyleHintReturn *returnData) const
    {
        // QTipLabel::resizeEvent 按这个提示装一圈原生掩膜：掩膜按矩形或原生圆角裁角，
        // 会把自绘的连续曲率角切掉。返回 0 之后窗口只按透明底合成
        if (hint == SH_ToolTip_Mask && isTipLabel(widget))
        {
            return 0;
        }
        // 下拉弹层与自绘菜单在 resizeEvent 里同样会按 SH_Menu_Mask 再装一次原生掩膜，
        // 那圈掩膜是方的，会把 PopupSurface 套好的连续曲率掩膜覆盖掉，第一帧就露出方角。
        // 对这两种自绘浮层说「没有原生掩膜」，圆角只由 PopupSurface 负责
        if (hint == SH_Menu_Mask && returnData != nullptr && (isSquircleMenu(widget) || (widget != nullptr && widget->inherits("QComboBoxPrivateContainer"))))
        {
            return 0;
        }
        return QProxyStyle::styleHint(hint, option, widget, returnData);
    }

    void SquircleStyle::drawPrimitive(const PrimitiveElement element, const QStyleOption *option, QPainter *painter, const QWidget *widget) const
    {
        // 自绘菜单的面板与边框都由 Gui::Menu 按连续曲率画；原生风格照常落笔就会盖住高亮、
        // 并在圆角外补一块方底。系统文本控件里的原生 QMenu 不是自绘菜单，必须交给原生风格画
        if ((element == PE_PanelMenu || element == PE_FrameMenu) && suppressesNativeMenuChrome(widget))
        {
            return;
        }
        // 提示弹层没有自绘类：面板与描边就在这里按紧凑档画出。QSS 的 QToolTip 规则只留文字色
        // 与内边距，不能有任何边框声明——样式表引擎只要判得出可画内容，就会自己画完这一层，
        // 本方法收不到这次调用
        if (element == PE_PanelTipLabel)
        {
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing, true);
            Core::paintContinuousCorner(*painter, QRectF{option->rect}.adjusted(0.5, 0.5, -0.5, -0.5), Core::cornerShapeFor(Core::CornerRole::Compact), activePalette().surface,
                                        QPen{activePalette().borderStrong, static_cast<qreal>(themeBorderWidth(activeThemeKind()))});
            painter->restore();
            return;
        }
        // 输入类的连续曲率底同样不能被原生输入面板、输入边框与滚动区边框盖掉
        if (paintsItsOwnChrome(widget))
        {
            if (element == PE_PanelLineEdit || element == PE_FrameLineEdit)
            {
                return;
            }
            if (element == PE_Frame && qobject_cast<const QAbstractScrollArea *>(widget) != nullptr)
            {
                return;
            }
        }
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }

    void SquircleStyle::drawControl(const ControlElement element, const QStyleOption *option, QPainter *painter, const QWidget *widget) const
    {
        // 空区底只对自绘菜单与同样自绘面板的下拉弹层跳过；原生 QMenu 的空区照常交给原生风格
        if (element == CE_MenuEmptyArea && suppressesNativeMenuChrome(widget))
        {
            return;
        }
        // 菜单项整项自绘只对自绘菜单生效：原生菜单的选中高亮与项文字必须留给大家原生风格
        if (element == CE_MenuItem && isSquircleMenu(widget))
        {
            if (const auto *item = qstyleoption_cast<const QStyleOptionMenuItem *>(option); item != nullptr)
            {
                const ThemePalette &palette = activePalette();
                const ThemeKind     kind    = activeThemeKind();
                const QRect         r       = item->rect;
                painter->save();
                painter->setRenderHint(QPainter::Antialiasing, true);

                if (item->menuItemType == QStyleOptionMenuItem::Separator)
                {
                    // 分隔线与菜单项同宽，左右各让出项内边距；线色取主题 border，厚度随高对比加倍
                    const int lineWidth = r.width() - kMenuLeftPadding - kMenuRightPadding;
                    if (lineWidth > 0)
                    {
                        const int thickness = themeBorderWidth(kind);
                        const int lineY     = r.top() + (r.height() - thickness) / 2;
                        painter->fillRect(QRect{r.left() + kMenuLeftPadding, lineY, lineWidth, thickness}, palette.border);
                    }
                    painter->restore();
                    return;
                }

                const bool selected = (item->state & State_Selected) != 0;
                const bool sunken   = (item->state & State_Sunken) != 0;
                const bool enabled  = (item->state & State_Enabled) != 0;

                // 当前项高亮：紧凑档连续曲率底；高对比再用主题文字色描一圈，高亮与底色不会糊在一起
                if (selected || sunken)
                {
                    Core::paintContinuousCorner(*painter, QRectF{r}, Core::cornerShapeFor(Core::CornerRole::Compact),
                                                sunken ? palette.pressed : palette.hover, QPen{Qt::NoPen});
                    if (kind == ThemeKind::HighContrast)
                    {
                        Core::paintContinuousCorner(*painter, QRectF{r}, Core::cornerShapeFor(Core::CornerRole::Compact), QBrush{Qt::NoBrush},
                                                    QPen{palette.text, static_cast<qreal>(themeBorderWidth(kind))});
                    }
                }

                const bool leading = menuItemHasLeadingSlot(*item);
                const QRect iconRect{r.left() + kMenuLeftPadding, r.top() + (r.height() - kMenuIconSize) / 2, kMenuIconSize, kMenuIconSize};
                if (!item->icon.isNull())
                {
                    const QIcon::Mode mode = !enabled ? QIcon::Disabled : (selected ? QIcon::Active : QIcon::Normal);
                    item->icon.paint(painter, iconRect, Qt::AlignCenter, mode);
                }
                else if (item->checkType != QStyleOptionMenuItem::NotCheckable && item->checked)
                {
                    // 无图标时用文字主强调色画一枚细线勾：勾选状态只靠颜色区分不够，走势本身就说明了状态
                    QPainterPath check;
                    const QPointF  origin{iconRect.topLeft()};
                    check.moveTo(origin + QPointF{3.4, 8.4});
                    check.lineTo(origin + QPointF{6.8, 11.8});
                    check.lineTo(origin + QPointF{12.8, 4.8});
                    painter->setPen(QPen{palette.accent, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin});
                    painter->setBrush(Qt::NoBrush);
                    painter->drawPath(check);
                }

                const bool    subMenu   = item->menuItemType == QStyleOptionMenuItem::SubMenu;
                const QString fullText  = item->text;
                const int     tab       = fullText.indexOf(QLatin1Char('\t'));
                const QString label     = tab >= 0 ? fullText.left(tab) : fullText;
                const QString shortcut  = tab >= 0 ? fullText.mid(tab + 1) : QString{};
                const QFont   itemFont  = item->font;
                const QFontMetrics metrics{itemFont};
                const int     textX     = r.left() + kMenuLeftPadding + (leading ? kMenuIconSize + kMenuIconTextGap : 0);
                const int     rightLine = r.right() + 1 - kMenuRightPadding - (subMenu ? kMenuSubmenuSlot : 0);
                const int     shortcutWidth = shortcut.isEmpty() ? 0 : metrics.horizontalAdvance(shortcut);
                const int     labelWidth    = shortcut.isEmpty() ? rightLine - textX : rightLine - shortcutWidth - kMenuShortcutGap - textX;
                painter->setFont(itemFont);
                painter->setPen(enabled ? palette.text : palette.secondaryText);
                painter->drawText(QRect{textX, r.top(), qMax(0, labelWidth), r.height()},
                                  Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine | Qt::TextShowMnemonic, label);
                if (!shortcut.isEmpty())
                {
                    // 快捷键统一右对齐、固定次要文字色，与左侧标签之间留出至少 kMenuShortcutGap 的呼吸位
                    painter->setPen(palette.secondaryText);
                    painter->drawText(QRect{rightLine - shortcutWidth, r.top(), shortcutWidth, r.height()},
                                      Qt::AlignRight | Qt::AlignVCenter | Qt::TextSingleLine, shortcut);
                }
                if (subMenu)
                {
                    const QPointF center{r.right() + 1 - kMenuRightPadding - kMenuSubmenuSlot / 2.0, r.center().y() + 0.5};
                    drawMenuChevron(*painter, center + QPointF{2.5, -4.5}, center + QPointF{-2.5, 0.0}, center + QPointF{2.5, 4.5},
                                    QPen{palette.secondaryText, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin});
                }
                painter->restore();
                return;
            }
        }
        // 可滚动菜单的上下提示：一条居中的细线箭头，底色沿用面板，不另铺色带
        if (element == CE_MenuScroller && isSquircleMenu(widget))
        {
            if (const auto *item = qstyleoption_cast<const QStyleOptionMenuItem *>(option); item != nullptr)
            {
                painter->save();
                painter->setRenderHint(QPainter::Antialiasing, true);
                const bool    down    = (item->state & State_DownArrow) != 0;
                const QPointF center  = QRectF{item->rect}.center();
                const qreal   tipY    = down ? 2.5 : -2.5;
                const qreal   tailY   = down ? -2.5 : 2.5;
                const QPen    pen{activePalette().secondaryText, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin};
                drawMenuChevron(*painter, center + QPointF{-4.5, tailY}, center + QPointF{0.0, tipY}, center + QPointF{4.5, tailY}, pen);
                painter->restore();
                return;
            }
        }
        QProxyStyle::drawControl(element, option, painter, widget);
    }

    QSize SquircleStyle::sizeFromContents(const ContentsType type, const QStyleOption *option, const QSize &size, const QWidget *widget) const
    {
        if (!isSquircleMenu(widget))
        {
            return QProxyStyle::sizeFromContents(type, option, size, widget);
        }
        // 面板内边距已经由 pixelMetric 的 PM_MenuHMargin/PM_MenuVMargin 进到列宽与总高里，
        // CT_Menu 不能再叠一层，否则四周会双倍留白
        if (type == CT_Menu)
        {
            return size;
        }
        if (type == CT_MenuItem)
        {
            if (const auto *item = qstyleoption_cast<const QStyleOptionMenuItem *>(option); item != nullptr)
            {
                if (item->menuItemType == QStyleOptionMenuItem::Separator)
                {
                    return QSize{qMax(size.width(), 0), kMenuSeparatorHeight};
                }
                const bool leading     = menuItemHasLeadingSlot(*item);
                const bool hasShortcut = item->text.contains(QLatin1Char('\t')) || item->reservedShortcutWidth > 0;
                const int  width       = size.width() + kMenuLeftPadding + kMenuRightPadding
                                   + (leading ? kMenuIconSize + kMenuIconTextGap : 0)
                                   + (hasShortcut ? kMenuShortcutGap : 0)
                                   + (item->menuItemType == QStyleOptionMenuItem::SubMenu ? kMenuSubmenuSlot : 0);
                return QSize{width, kMenuItemHeight};
            }
            return size;
        }
        return QProxyStyle::sizeFromContents(type, option, size, widget);
    }

    void SquircleStyle::drawComplexControl(const ComplexControl control, const QStyleOptionComplex *option, QPainter *painter, const QWidget *widget) const
    {
        // 下拉框与微调框的主体是原生底加边框；自绘类已经铺好连续曲率底，这里整支跳过这两个复杂控件。
        // 样式表路径不会走到本方法：QStyleSheetStyle 自己画边框与 ::down-arrow。
        // CC_ComboBox 这一支里还带着原生下拉箭头，随主体一起跳过之后，不自绘箭头的下拉框就没有箭头；
        // 应用里的下拉框依赖三份主题 QSS 的 QComboBox::down-arrow 提供箭头，不套样式表的 QComboBox 不会自带箭头。
        if (paintsItsOwnChrome(widget) && (control == CC_ComboBox || control == CC_SpinBox))
        {
            return;
        }
        QProxyStyle::drawComplexControl(control, option, painter, widget);
    }

    QRect SquircleStyle::subControlRect(const ComplexControl control, const QStyleOptionComplex *option, const SubControl subControl, const QWidget *widget) const
    {
        if (control == CC_ScrollBar && widget != nullptr)
        {
            const auto *scrollBar = qstyleoption_cast<const QStyleOptionSlider *>(option);
            if (scrollBar != nullptr)
            {
                const QRect track    = scrollBarTrackRect(*scrollBar, *widget).toRect();
                const QRect slider   = scrollBarSliderRect(*scrollBar, *widget).toRect();
                const bool  vertical = scrollBar->orientation == Qt::Vertical;
                if (!track.isEmpty() && !slider.isEmpty())
                {
                    switch (subControl)
                    {
                        case SC_ScrollBarSlider:
                            return slider;
                        case SC_ScrollBarGroove:
                            return track;
                        case SC_ScrollBarSubLine:
                        case SC_ScrollBarAddLine:
                            // 自绘滚动条没有两端的步进按钮，命中也不该落在那两条上
                            return {};
                        case SC_ScrollBarSubPage:
                            return vertical ? QRect{track.left(), track.top(), track.width(), slider.top() - track.top()}
                                            : QRect{track.left(), track.top(), slider.left() - track.left(), track.height()};
                        case SC_ScrollBarAddPage:
                            return vertical ? QRect{track.left(), slider.top() + slider.height(), track.width(), track.top() + track.height() - slider.top() - slider.height()}
                                            : QRect{slider.left() + slider.width(), track.top(), track.left() + track.width() - slider.left() - slider.width(), track.height()};
                        default:
                            break;
                    }
                }
            }
        }
        return QProxyStyle::subControlRect(control, option, subControl, widget);
    }

    int SquircleStyle::pixelMetric(const PixelMetric metric, const QStyleOption *option, const QWidget *widget) const
    {
        if (isSquircleMenu(widget))
        {
            // 自绘菜单的度量全部收在这一处：行几何、滚动区与面板内边距都用同一组菜单常量
            switch (metric)
            {
                case PM_MenuHMargin:
                case PM_MenuVMargin:
                    // QMenu 把 HMargin/VMargin 当成「窗口边到项矩形」的距离：窗口四周还有一圈留给阴影的透明边，
                    // 面板内边距要加在阴影之外，项矩形才会落在面板里面，不会压到面板上沿
                    return kMenuPanelPadding + menuShadowMargin();
                case PM_MenuPanelWidth:
                    // 面板与边框都由 Gui::Menu 在窗口内画，QMenu 不需要再留原生面板厚度
                    return 0;
                case PM_MenuScrollerHeight:
                    return kMenuScrollerHeight;
                case PM_MenuTearoffHeight:
                    return 0;
                default:
                    break;
            }
        }
        switch (metric)
        {
            case PM_ScrollBarExtent:
                return kScrollBarThickness;
            case PM_ScrollBarSliderMin:
                return kScrollBarMinimumHandle;
            case PM_SliderLength:
                // QSlider 的按下命中、拖动换算都用这个长度解手柄矩形；自绘手柄按同一档边长画，
                // 度量的仍由原生风格给出时，按在手柄可见边缘上会被判成点槽
                if (qobject_cast<const Slider *>(widget) != nullptr)
                {
                    return kSliderHandleEdge;
                }
                break;
            default:
                break;
        }
        return QProxyStyle::pixelMetric(metric, option, widget);
    }
} // namespace GyanisScribe::Gui
