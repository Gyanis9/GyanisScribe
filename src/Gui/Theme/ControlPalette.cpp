#include "Gui/Theme/ControlPalette.h"

#include "Gui/Theme/CornerStyle.h"

namespace GyanisScribe::Gui
{
    namespace
    {
        /**
         * @brief 取聚焦时的描边；不该有可见边时返回空
         * @param palette 当前主题的语义色
         * @param kind 当前主题档
         * @param focused 是否持有焦点
         * @param inlineFocus 是否由控件自绘焦点边
         * @return 空表示不画边；高对比度档任何时候有焦点都画主色边
         */
        ControlColors focusedBorder(const ThemePalette &palette, const ThemeKind kind, const bool focused, const bool inlineFocus)
        {
            if (!focused || (kind != ThemeKind::HighContrast && !inlineFocus))
            {
                return {};
            }
            return {QColor{}, palette.accent, themeBorderWidth(kind)};
        }

        /**
         * @brief 补上高对比度档的静息底边
         * @param colors 已按状态算好的颜色，就地补边
         * @param palette 当前主题的语义色
         * @param kind 当前主题档
         * @note 高对比度档的控件一律 2px 纯黑边，不靠底色分层次；焦点边已在调用前算好，
         *       这里只补 borderWidth 仍为 0 的那一档，主色焦点边因此不会被覆盖
         */
        void applyHighContrastBaseBorder(ControlColors &colors, const ThemePalette &palette, const ThemeKind kind)
        {
            if (colors.borderWidth == 0 && kind == ThemeKind::HighContrast)
            {
                colors.border      = palette.borderStrong;
                colors.borderWidth = themeBorderWidth(kind);
            }
        }

        /**
         * @brief 补上高对比度档工具按钮选中态的主色边
         * @param colors 已按状态算好的颜色，就地补边
         * @param palette 当前主题的语义色
         * @param kind 当前主题档
         * @param enabled 是否启用
         * @param checked 是否选中
         * @note 对齐这一档工具按钮选中态的约定：只有启用且选中的工具按钮才带 2px 主色边；
         *       同一档的禁用态把边压成透明，焦点边已在调用前算好，因此只补 borderWidth 仍为 0 的那一档
         */
        void applyHighContrastCheckedBorder(ControlColors &colors, const ThemePalette &palette, const ThemeKind kind, const bool enabled, const bool checked)
        {
            if (colors.borderWidth == 0 && kind == ThemeKind::HighContrast && enabled && checked)
            {
                colors.border      = palette.accent;
                colors.borderWidth = themeBorderWidth(kind);
            }
        }
    } // namespace

    ControlColors buttonColors(const ThemePalette &palette, const ThemeKind kind, const bool isDefault, const bool enabled, const bool hover, const bool down, const bool focused,
                               const bool inlineFocus, const bool outline)
    {
        ControlColors colors;
        if (!enabled)
        {
            colors.fill = palette.mutedFill;
        } else if (isDefault)
        {
            colors.fill = (hover || down) ? palette.accentHover : palette.accent;
        } else
        {
            colors.fill = down ? palette.pressed : (hover ? palette.hover : palette.controlFill);
        }
        const auto border  = focusedBorder(palette, kind, focused, inlineFocus);
        colors.border      = border.border;
        colors.borderWidth = border.borderWidth;
        applyHighContrastBaseBorder(colors, palette, kind);
        // 铺在 surface 上的对话框里 controlFill 与底只差 1.09:1，静息按钮会融进背景：
        // 开了描边开关就补一圈 borderStrong。高对比度档已有 2px 边、聚焦边也已在上面算好，
        // 因此只补 borderWidth 仍为 0 的那一档
        if (colors.borderWidth == 0 && outline)
        {
            colors.border      = palette.borderStrong;
            colors.borderWidth = themeBorderWidth(kind);
        }
        return colors;
    }

    ControlColors dangerButtonColors(const ThemePalette &palette, const ThemeKind kind, const bool enabled, const bool hover, const bool down, const bool focused,
                                    const bool inlineFocus)
    {
        ControlColors colors;
        if (!enabled)
        {
            colors.fill = palette.mutedFill;
        } else
        {
            // danger 没有悬停与按下两档：按它现算一点明暗，这是本仓唯一一处派生色
            colors.fill = down ? palette.danger.darker(112) : (hover ? palette.danger.lighter(108) : palette.danger);
        }
        const auto border  = focusedBorder(palette, kind, focused, inlineFocus);
        colors.border      = border.border;
        colors.borderWidth = border.borderWidth;
        applyHighContrastBaseBorder(colors, palette, kind);
        return colors;
    }

    ControlColors toolButtonColors(const ThemePalette &palette, const ThemeKind kind, const bool checked, const bool enabled, const bool hover, const bool down, const bool focused,
                                   const bool inlineFocus)
    {
        ControlColors colors;
        if (enabled)
        {
            if (checked)
            {
                colors.fill = palette.accentSoft;
            } else if (down)
            {
                colors.fill = palette.pressed;
            } else if (hover)
            {
                colors.fill = palette.hover;
            }
        }
        const auto border  = focusedBorder(palette, kind, focused, inlineFocus);
        colors.border      = border.border;
        colors.borderWidth = border.borderWidth;
        applyHighContrastCheckedBorder(colors, palette, kind, enabled, checked);
        return colors;
    }

    ControlColors inputColors(const ThemePalette &palette, const ThemeKind kind, const bool enabled, const bool readOnly, const bool focused, const bool inlineFocus)
    {
        ControlColors colors;
        const bool    active = enabled && !readOnly;
        colors.fill          = active ? palette.controlFill : palette.mutedFill;
        // 静息也要有边：浅深档的 controlFill 与卡片 surface 只差一档微明度，没有边时输入框会融进卡片。
        // 禁用/只读退到 border 弱一档；高对比度档靠 borderStrong 的 2px 边分层次，与这一档的契约一致
        colors.border      = (kind == ThemeKind::HighContrast || active) ? palette.borderStrong : palette.border;
        colors.borderWidth = themeBorderWidth(kind);
        const auto border  = focusedBorder(palette, kind, focused, inlineFocus);
        if (border.borderWidth > 0)
        {
            colors.border      = border.border;
            colors.borderWidth = border.borderWidth;
        }
        return colors;
    }

    bool usesInlineFocusBorder(const QWidget &widget)
    {
        for (const auto *candidate = widget.parentWidget(); candidate != nullptr; candidate = candidate->parentWidget())
        {
            if (candidate->objectName() == QStringLiteral("AnnotationToolbar"))
            {
                return true;
            }
        }
        return false;
    }
} // namespace GyanisScribe::Gui
