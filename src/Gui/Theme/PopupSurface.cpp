/**
 * @file PopupSurface.cpp
 * @brief 浮层窗口的透明表面与按尺寸缓存的连续曲率掩膜
 */
#include "Gui/Theme/PopupSurface.h"

#include <QEvent>
#include <QObject>
#include <QPainterPath>
#include <QPolygon>
#include <QRegion>
#include <QVariant>
#include <QWidget>

namespace
{
    /// 已经处理过的窗口打个记号：重复处理时只更新角色对应的掩膜
    constexpr auto kPreparedProperty = "gyanisPopupSurface";
    /// 掩膜使用的圆角档位，重复准备同一窗口时允许更换
    constexpr auto kRoleProperty = "gyanisPopupSurfaceRole";
    /// 上一次成功套用的掩膜快照：尺寸、档位与区域一致时不再重算路径
    constexpr auto kMaskSizeProperty = "gyanisPopupMaskSize";
    constexpr auto kMaskRoleProperty = "gyanisPopupMaskRole";
    constexpr auto kMaskRegionProperty = "gyanisPopupMaskRegion";

    /**
     * @brief 窗口当前应套的连续曲率掩膜，按尺寸与档位缓存
     * @details 掩膜交给系统裁剪四角：Windows 对弹出窗口的透明合成不可靠，
     *          只靠逐像素 alpha 时圆角外仍会显出黑块。路径与多边形拆分只在尺寸或档位
     *          变化时才重做；每帧绘制只比对缓存的区域，掩膜未被外力改掉就不再 setMask
     */
    void refreshPopupMask(QWidget *window)
    {
        if (window == nullptr)
        {
            return;
        }
        const QSize size = window->size();
        if (size.isEmpty())
        {
            return;
        }
        const int role = window->property(kRoleProperty).toInt();
        const QRegion cached = window->property(kMaskRegionProperty).value<QRegion>();
        const bool sameShape = window->property(kMaskSizeProperty).toSize() == size && window->property(kMaskRoleProperty).toInt() == role
                               && !cached.isEmpty() && window->mask() == cached;
        if (sameShape)
        {
            return;
        }
        const auto path = GyanisScribe::Core::continuousCornerPath(
            QRectF{QPointF{0.0, 0.0}, QSizeF{size}}, GyanisScribe::Core::cornerShapeFor(static_cast<GyanisScribe::Core::CornerRole>(role), QSizeF{size}));
        const QRegion region{path.toFillPolygon().toPolygon()};
        window->setProperty(kMaskSizeProperty, size);
        window->setProperty(kMaskRoleProperty, role);
        window->setProperty(kMaskRegionProperty, QVariant::fromValue(region));
        if (window->mask() != region)
        {
            window->setMask(region);
        }
    }

    /**
     * @brief 跟着窗口显示、改尺寸与绘制检查圆角掩膜
     * @details 弹层在 showPopup 内部才定下最终尺寸，而窗口此时已经可见：只接显示与改尺寸
     *          会让第一帧先露出方形四角。绘制事件在首帧提交之前，掩膜在这里补上，
     *          用户看到的第一帧就是圆角；尺寸与档位都没变时只做缓存比对
     */
    class MaskFilter final : public QObject
    {
    public:
        explicit MaskFilter(QWidget *window) : QObject(window), m_window(window)
        {
        }

    protected:
        bool eventFilter(QObject *watched, QEvent *event) override
        {
            switch (event->type())
            {
                case QEvent::Show:
                case QEvent::Resize:
                case QEvent::Paint:
                    refreshPopupMask(m_window);
                    break;
                default:
                    break;
            }
            return QObject::eventFilter(watched, event);
        }

    private:
        QWidget *m_window = nullptr;
    };
} // namespace

namespace GyanisScribe::Gui
{
    void preparePopupSurface(QWidget *window, const Core::CornerRole role)
    {
        if (window == nullptr)
        {
            return;
        }
        const bool prepared = window->property(kPreparedProperty).toBool();
        window->setProperty(kRoleProperty, static_cast<int>(role));
        if (prepared)
        {
            // 同一窗口换了角色：立即按新档位重裁，不重复挂属性与过滤器
            refreshPopupMask(window);
            return;
        }
        window->setAttribute(Qt::WA_TranslucentBackground);
        window->setAutoFillBackground(false);
        window->setProperty(kPreparedProperty, true);
        // 弹层可能已经显示出来：尺寸就位就先裁一次，之后的显示与改尺寸由过滤器接住
        refreshPopupMask(window);
        window->installEventFilter(new MaskFilter{window});
    }
} // namespace GyanisScribe::Gui
