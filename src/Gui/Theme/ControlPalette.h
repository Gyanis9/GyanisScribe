/**
 * @file ControlPalette.h
 * @brief 控件状态到语义色的映射
 * @author Gyanis
 * @date 2026-11-08
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Gui/Theme/DesignTokens.h"

#include <QColor>
#include <QWidget>

namespace GyanisScribe::Gui
{

    /// SurfaceWidget/Label 用哪一档语义色铺底
    enum class SurfaceFillRole
    {
        None,             ///< 不铺底
        WindowBackground, ///< 窗口底
        Surface,          ///< 卡片与浮层
        ControlFill,      ///< 按钮与输入
        MutedFill,        ///< 静默底：禁用与只读的输入
        AccentSoft        ///< 选中底：快捷键录制态
    };

    /**
     * @brief 一次控件绘制的填充、描边与描边宽度
     * @details 自绘控件只认这三样，取色顺序与三档主题全留在取色函数里，控件本身不含主题分支。
     */
    struct ControlColors
    {
        QColor fill;            ///< 填充色
        QColor border;          ///< 描边色；borderWidth 为 0 时不画
        int    borderWidth = 0; ///< 描边宽度，逻辑像素
    };

    /**
     * @brief 按钮的填充与聚焦描边
     * @param palette 当前主题的语义色
     * @param kind 当前主题档
     * @param isDefault 是否主按钮
     * @param enabled 是否启用
     * @param hover 是否悬停
     * @param down 是否按下
     * @param focused 是否持有焦点
     * @param inlineFocus 是否由控件自绘焦点边（标注工具栏内）
     * @param outline 是否在浅色与深色档也补一圈静息描边
     * @return 填充与描边；浅色/深色普通控件不给描边，由焦点环覆盖层负责；
     *         高对比度档无焦点时也保留 borderStrong 描边，保住这一档「控件一律 2px 边」的契约；
     *         开了 outline 的按钮在浅深档补 borderStrong，铺在 surface 上的对话框靠它立出可点区域
     */
    [[nodiscard]] ControlColors buttonColors(const ThemePalette &palette, ThemeKind kind, bool isDefault, bool enabled, bool hover,
                                             bool down, bool focused, bool inlineFocus, bool outline = false);

    /**
     * @brief 破坏性动作按钮的填充与聚焦描边
     * @param palette 当前主题的语义色
     * @param kind 当前主题档
     * @param enabled 是否启用
     * @param hover 是否悬停
     * @param down 是否按下
     * @param focused 是否持有焦点
     * @param inlineFocus 是否由控件自绘焦点边
     * @return 填充为 danger（禁用时回到 mutedFill），描边规则与主按钮一致；
     *         标签色不在这里给出，由调用方取 palette.onAccent：danger 三档都是深底，白字读得出来
     * @note 与 buttonColors 分开而不是加一个布尔参数：两者对 fill 的取值来源完全不同，
     *       混进一个函数就得在里面按布尔分叉，读的人还看不出「危险的底不是主色」这件事
     */
    [[nodiscard]] ControlColors dangerButtonColors(const ThemePalette &palette, ThemeKind kind, bool enabled, bool hover, bool down, bool focused,
                                                   bool inlineFocus);

    /**
     * @brief 工具按钮的填充与聚焦描边
     * @param palette 当前主题的语义色
     * @param kind 当前主题档
     * @param checked 是否选中
     * @param enabled 是否启用
     * @param hover 是否悬停
     * @param down 是否按下
     * @param focused 是否持有焦点
     * @param inlineFocus 是否由控件自绘焦点边
     * @return 填充与描边；未选中且无状态时填充透明；高对比度档选中时补 accent 描边，
     *         对齐这一档工具按钮选中态的 2px 主色边
     */
    [[nodiscard]] ControlColors toolButtonColors(const ThemePalette &palette, ThemeKind kind, bool checked, bool enabled, bool hover,
                                                 bool down, bool focused, bool inlineFocus);

    /**
     * @brief 输入类控件的填充与聚焦描边
     * @param palette 当前主题的语义色
     * @param kind 当前主题档
     * @param enabled 是否启用
     * @param readOnly 是否只读
     * @param focused 是否持有焦点
     * @param inlineFocus 是否由控件自绘焦点边
     * @return 填充与描边；只读与禁用落 mutedFill 与弱一档的 border；
     *         浅深档启用态带 1px borderStrong 静息边（不然 controlFill 与卡片底几乎同色），
     *         焦点边由 FocusRing 覆盖层或标注工具栏内的自绘边接管；高对比度档一律 2px 边
     */
    [[nodiscard]] ControlColors inputColors(const ThemePalette &palette, ThemeKind kind, bool enabled, bool readOnly, bool focused,
                                            bool inlineFocus);

    /**
     * @brief 当前控件是否位于标注工具栏内
     * @param widget 待判定控件
     * @return 祖先链里出现对象名 `AnnotationToolbar` 时为真
     * @note 标注工具栏不装 6px 外扩焦点环，聚焦边由控件自己画；用祖先链判定，避免每个控件手工写属性
     */
    [[nodiscard]] bool usesInlineFocusBorder(const QWidget &widget);

} // namespace GyanisScribe::Gui
