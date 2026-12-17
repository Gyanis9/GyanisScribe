#include "Gui/Controls/Button.h"

#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Theme/ControlPalette.h"
#include "Gui/Theme/DesignTokens.h"

#include <QBrush>
#include <QIcon>
#include <QPainter>
#include <QPen>
#include <QStyle>
#include <QStyleOptionButton>
#include <QStyleOptionToolButton>

#include <algorithm>
#include <cmath>

namespace GyanisScribe::Gui
{
    namespace
    {
        /**
         * @brief 把无效填充色翻成不铺底
         * @param color ControlPalette 给出的填充色
         * @return 有效色按实心刷；无效色给 NoBrush
         * @note QColor 直接隐式转 QBrush 时总是 SolidPattern，无效色会被画成黑块
         */
        QBrush fillBrush(const QColor &color)
        {
            return color.isValid() ? QBrush{color} : QBrush{Qt::NoBrush};
        }

        /**
         * @brief sRGB 通道的线性化亮度分量（WCAG 相对亮度定义）
         * @param channel 0..255 的通道值
         * @return 0..1 的线性亮度
         */
        double linearChannel(const int channel)
        {
            const double scaled = static_cast<double>(channel) / 255.0;
            return scaled <= 0.04045 ? scaled / 12.92 : std::pow((scaled + 0.055) / 1.055, 2.4);
        }

        /**
         * @brief 两种颜色之间的 WCAG 对比度
         * @param left 颜色一
         * @param right 颜色二
         * @return 1..21 的对比度
         */
        double contrastRatio(const QColor &left, const QColor &right)
        {
            const double first  = 0.2126 * linearChannel(left.red()) + 0.7152 * linearChannel(left.green()) + 0.0722 * linearChannel(left.blue());
            const double second = 0.2126 * linearChannel(right.red()) + 0.7152 * linearChannel(right.green()) + 0.0722 * linearChannel(right.blue());
            return (std::max(first, second) + 0.05) / (std::min(first, second) + 0.05);
        }

        /**
         * @brief 色板底上读得出来的标签色
         * @param color 色板底色
         * @return 白色与近黑两者里对比度更高的那一个
         * @note 按 WCAG AA 的对比度取色而不是按某个亮度阈值：中亮度底色（如灰蓝）用 BT.601
         *          阈值会选到对比度不足 4.5:1 的白字，按对比度直接挑才在所有底色上最可读
         */
        QColor swatchLabelColor(const QColor &color)
        {
            const QColor nearBlack{0x14, 0x14, 0x12};
            const QColor white{Qt::white};
            return contrastRatio(nearBlack, color) >= contrastRatio(white, color) ? nearBlack : white;
        }
    } // namespace

    Button::Button(QWidget *parent) : QPushButton(parent)
    {
        setProperty("squircle", true);
    }

    Button::Button(const QString &text, QWidget *parent) : QPushButton(text, parent)
    {
        setProperty("squircle", true);
    }

    void Button::setSwatchColor(const QColor &color)
    {
        if (m_swatchColor == color)
        {
            return;
        }
        m_swatchColor = color;
        update();
    }

    void Button::setOutlineVisible(const bool visible)
    {
        if (m_outlineVisible == visible)
        {
            return;
        }
        m_outlineVisible = visible;
        update();
    }

    bool Button::outlineVisible() const noexcept
    {
        return m_outlineVisible;
    }

    void Button::setDestructive(const bool destructive)
    {
        if (m_destructive == destructive)
        {
            return;
        }
        m_destructive = destructive;
        update();
    }

    bool Button::destructive() const noexcept
    {
        return m_destructive;
    }

    void Button::paintEvent(QPaintEvent *)
    {
        QPainter   painter{this};
        const auto palette = activePalette();
        // 破坏性动作走危险档：主色是「推荐你点这个」的意思，拿它标删除会把话说反
        const bool dangerActive = m_destructive && isEnabled() && !m_swatchColor.isValid();
        const auto colors = dangerActive ? dangerButtonColors(palette, activeThemeKind(), isEnabled(), underMouse(), isDown(), hasFocus(), usesInlineFocusBorder(*this))
                                         : buttonColors(palette, activeThemeKind(), isDefault(), isEnabled(), underMouse(), isDown(), hasFocus(), usesInlineFocusBorder(*this), m_outlineVisible);
        auto       fill   = fillBrush(colors.fill);
        auto       pen    = colors.borderWidth > 0 ? QPen{colors.border, static_cast<qreal>(colors.borderWidth)} : QPen{Qt::NoPen};
        // 色板按钮整块底就是那支颜色：禁用时回到主题的静默底
        const bool swatchActive = m_swatchColor.isValid() && isEnabled();
        if (swatchActive)
        {
            fill = QBrush{m_swatchColor};
            // 只有没焦点时才换成本档的静息描边：聚焦边是主题给的可达性提示（高对比度档是一圈主色），
            // 色板只管换底，不能把它一起涂掉
            if (!hasFocus())
            {
                pen = QPen{activePalette().borderStrong, 1.0};
            }
        }
        Core::paintContinuousCorner(painter, QRectF{rect()}, Core::cornerShapeFor(Core::CornerRole::Control), fill, pen);

        QStyleOptionButton option;
        initStyleOption(&option);
        if (m_swatchColor.isValid())
        {
            // 标签直接落笔：QStyleSheetStyle 只按样式表规则取文字色，塞进 option.palette 的反差色
            // 到不了画笔上；禁用态与样式表的禁用色同源，取主题的次要文字色
            painter.setFont(font());
            painter.setPen(swatchActive ? swatchLabelColor(m_swatchColor) : activePalette().secondaryText);
            painter.drawText(option.rect, Qt::AlignCenter | Qt::TextShowMnemonic, option.text);
            return;
        }
        if (dangerActive)
        {
            // 标签按 danger 的反差落笔：样式表的 :default 色规则按主色与底算，标不到这支红上
            painter.setFont(font());
            painter.setPen(palette.onAccent);
            painter.drawText(option.rect, Qt::AlignCenter | Qt::TextShowMnemonic, option.text);
            return;
        }
        style()->drawControl(QStyle::CE_PushButtonLabel, &option, &painter, this);
    }

    ToolButton::ToolButton(QWidget *parent) : QToolButton(parent)
    {
        setProperty("squircle", true);
    }

    void ToolButton::paintEvent(QPaintEvent *)
    {
        QPainter   painter{this};
        const auto colors = toolButtonColors(activePalette(), activeThemeKind(), isChecked(), isEnabled(), underMouse(), isDown(), hasFocus(), usesInlineFocusBorder(*this));
        const QPen pen    = colors.borderWidth > 0 ? QPen{colors.border, static_cast<qreal>(colors.borderWidth)} : QPen{Qt::NoPen};
        Core::paintContinuousCorner(painter, QRectF{rect()}, Core::cornerShapeFor(Core::CornerRole::Compact), fillBrush(colors.fill), pen);

        QStyleOptionToolButton option;
        initStyleOption(&option);
        style()->drawControl(QStyle::CE_ToolButtonLabel, &option, &painter, this);

        if (!option.features.testFlag(QStyleOptionToolButton::HasMenu))
        {
            return;
        }
        // 菜单指示器只有 CC_ToolButton 会画：把面板、焦点边、文字与图标都关掉，只留右下角那枚箭头；
        // 走样式引擎而不是自己画 PE_IndicatorArrowDown，样式表的 ::menu-indicator（image: none）才管得住它
        option.subControls = QStyle::SC_None;
        option.state &= ~QStyle::State_HasFocus;
        option.text.clear();
        option.icon = QIcon{};
        style()->drawComplexControl(QStyle::CC_ToolButton, &option, &painter, this);
    }
} // namespace GyanisScribe::Gui
