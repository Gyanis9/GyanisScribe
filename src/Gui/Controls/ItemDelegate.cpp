#include "Gui/Controls/ItemDelegate.h"

#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/DesignTokens.h"

#include <QAbstractItemView>
#include <QPainter>
#include <QPen>

namespace GyanisScribe::Gui
{
    ItemDelegate::ItemDelegate(QObject *parent) : QStyledItemDelegate(parent)
    {
    }

    void ItemDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const
    {
        QStyleOptionViewItem opt{option};
        initStyleOption(&opt, index);
        // 字体预览一类派生行为在这里换参数，高亮与文字仍走下面的统一路径
        prepareOption(opt, index);
        const bool selected = opt.state.testFlag(QStyle::State_Selected);
        const bool hover    = opt.state.testFlag(QStyle::State_MouseOver);
        if (selected || hover)
        {
            // 高对比度档的选中项补一圈主色边：这一档不靠底色分层，纯色底在纯白面板上分不出选中与悬停
            const QPen border = selected && activeThemeKind() == ThemeKind::HighContrast
                                        ? QPen{activePalette().accent, static_cast<qreal>(themeBorderWidth(ThemeKind::HighContrast))}
                                        : QPen{Qt::NoPen};
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing, true);
            Core::paintContinuousCorner(*painter, QRectF{opt.rect}, Core::cornerShapeFor(Core::CornerRole::Compact), selected ? activePalette().accentSoft : activePalette().hover,
                                        border);
            // 导航的选中项在底上再压一条左竖条：这一案例里淡底与悬停底只差一档，靠色阶分不出「现在在哪一页」。
            // 画在文字之前：条子压在图标上就成了遮挡
            if (m_selectionBarVisible && selected && activeThemeKind() != ThemeKind::HighContrast)
            {
                const QRectF bar{static_cast<qreal>(opt.rect.left() + kSpacingTiny), static_cast<qreal>(opt.rect.top() + kSpacingTiny), static_cast<qreal>(kSpacingHairline),
                                 static_cast<qreal>(opt.rect.height() - 2 * kSpacingTiny)};
                // 竖条是 2px 宽的胶囊：圆角与仓内其他自绘件同走连续曲率，不在调用点写圆角半径
                Core::paintContinuousCorner(*painter, bar, Core::cornerShapeFor(Core::CornerRole::Handle, bar.size()), activePalette().accent, QPen{Qt::NoPen});
            }
            painter->restore();
        }
        // 样式表不在时基类按 HighlightedText 画选中项文字，那一支是压在主色上的浅色，落到 accentSoft 上读不出
        opt.palette.setColor(QPalette::HighlightedText, opt.palette.color(QPalette::Text));
        // 选中底已经画过：把 Highlight 画刷清空，基类才不会在圆角底上再补一块方角
        opt.palette.setBrush(QPalette::Highlight, Qt::NoBrush);
        // ponytail: Windows11 风格会忽略空 Highlight 画刷，自己再画一层选中指示盖住竖条；
        // 去掉选中/悬停状态让基类只落文字与图标（底与竖条上面已画完）。
        opt.state &= ~(QStyle::State_Selected | QStyle::State_MouseOver);
        QStyledItemDelegate::paint(painter, opt, index);
    }

    void ItemDelegate::setSelectionBarVisible(const bool visible)
    {
        if (m_selectionBarVisible == visible)
        {
            return;
        }
        m_selectionBarVisible = visible;
        // 视图直接调用本方法时也要重画；挂在视图上时委托的父对象就是该视图
        if (auto *view = qobject_cast<QAbstractItemView *>(parent()))
        {
            view->viewport()->update();
        }
    }

    void ItemDelegate::prepareOption(QStyleOptionViewItem &option, const QModelIndex &index) const
    {
        // 默认不改绘制参数；派生类覆盖后按需换字体等
        Q_UNUSED(option);
        Q_UNUSED(index);
    }
} // namespace GyanisScribe::Gui
