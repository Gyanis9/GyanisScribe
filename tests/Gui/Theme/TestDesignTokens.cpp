#include "Core/Annotation/AnnotationPalette.h"
#include "Core/Record/CursorHighlight.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/ThemeKind.h"

#include <gtest/gtest.h>

#include <array>
#include <optional>

using GyanisScribe::Gui::darkReadoutWeight;
using GyanisScribe::Gui::kAccentColor;
using GyanisScribe::Gui::kAnnotationWidths;
using GyanisScribe::Gui::kDarkPalette;
using GyanisScribe::Gui::kFontSizes;
using GyanisScribe::Gui::kHighContrastPalette;
using GyanisScribe::Gui::kLightPalette;
using GyanisScribe::Gui::kTextRolePointSizeBody;
using GyanisScribe::Gui::paletteFor;
using GyanisScribe::Gui::stepIndexOf;
using GyanisScribe::Gui::TextRole;
using GyanisScribe::Gui::textRoleSpec;
using GyanisScribe::Gui::TextScript;
using GyanisScribe::Gui::ThemeKind;

/**
 * @brief 钉住「阶梯取值 ↔ 控件下标」的互指
 * @details 期望下标逐个手写，不拿表自己反推：把表改成 {2,4,6,8} 之外的任何东西都要能红，
 *          而只断「stepIndexOf(table, table[i]) == i」的写法换什么表都绿。
 */
TEST(DesignTokenSteps, MapsEachRungToItsIndex)
{
    EXPECT_EQ(stepIndexOf(kAnnotationWidths, 2).value(), 0);
    EXPECT_EQ(stepIndexOf(kAnnotationWidths, 4).value(), 1);
    EXPECT_EQ(stepIndexOf(kAnnotationWidths, 6).value(), 2);
    EXPECT_EQ(stepIndexOf(kAnnotationWidths, 8).value(), 3);

    EXPECT_EQ(stepIndexOf(kFontSizes, 12).value(), 0);
    EXPECT_EQ(stepIndexOf(kFontSizes, 13).value(), 1);
    EXPECT_EQ(stepIndexOf(kFontSizes, 14).value(), 2);
    EXPECT_EQ(stepIndexOf(kFontSizes, 16).value(), 3);
    EXPECT_EQ(stepIndexOf(kFontSizes, 20).value(), 4);
    EXPECT_EQ(stepIndexOf(kFontSizes, 24).value(), 5);
}

/**
 * @brief 钉住阶梯外的值返回空而不是就近取一档
 * @details 就近取档会让「配置里存的 5」看起来像生效了，界面上摆的却是 4 或 6。
 */
TEST(DesignTokenSteps, RejectsValuesOffTheLadderWithoutSnapping)
{
    for (const int offLadder: {0, 1, 3, 5, 7, 9, -4})
    {
        EXPECT_FALSE(stepIndexOf(kAnnotationWidths, offLadder).has_value()) << offLadder;
    }
    for (const int offLadder: {11, 15, 18, 25})
    {
        EXPECT_FALSE(stepIndexOf(kFontSizes, offLadder).has_value()) << offLadder;
    }
}

/**
 * @brief 光标高亮的圈色必须跟着主色走：两处各写一份字面量就会在某天分家
 */
TEST(DesignTokens, CursorHighlightColorFollowsTheAccent)
{
    EXPECT_EQ(GyanisScribe::Core::kCursorHighlightColor, kAccentColor);
}

/**
 * @brief 标注默认色板里「蓝」那一格必须与主色同值：色板搬去 Core 之后两处字面量最容易分家
 */
TEST(DesignTokens, AnnotationPaletteBlueFollowsTheAccent)
{
    EXPECT_EQ(GyanisScribe::Core::kAnnotationPaletteColors[4], kAccentColor);
}

/**
 * @brief 钉住浅深两档的微明度分层与无纯黑约束
 * @details 控件静息底必须同时区别于窗口底与卡片底，否则按钮与输入框会融进面里；
 *          浅色与深色档一律不出现不透明纯黑，纯黑只留给高对比度档。
 */
TEST(DesignTokens, MicroLayeringRolesAreDistinctAndFreeOfOpaqueBlack)
{
    for (const auto kind: {ThemeKind::Light, ThemeKind::Dark})
    {
        const auto &palette = paletteFor(kind);
        EXPECT_NE(palette.controlFill, palette.surface);
        EXPECT_NE(palette.controlFill, palette.windowBackground);

        const std::array colors = {palette.windowBackground, palette.surface, palette.controlFill,  palette.hover,     palette.pressed,  palette.mutedFill, palette.text,
                                   palette.secondaryText,    palette.border,  palette.borderStrong, palette.accent,    palette.onAccent, palette.selection, palette.icon,
                                   palette.success,          palette.danger,  palette.accentHover,  palette.accentSoft};
        for (const auto &color: colors)
        {
            EXPECT_NE(color, QColor(0, 0, 0)) << "Light/Dark 不该有不透明纯黑";
        }
    }
}

/**
 * @brief 钉住浅色与深色档的批准色表，逐角色核对 RGB
 * @details 每个角色都由主题真源统一供给；缺一个角色就会让若干控件退回旧色。
 */
TEST(DesignTokens, ApprovedLightAndDarkPalettesMatchEveryRole)
{
    const std::array expectedLight = {
        QColor(246, 248, 247), QColor(251, 252, 252), QColor(16, 20, 24), QColor(70, 81, 86), QColor(234, 236, 236), QColor(35, 109, 233),
        QColor(255, 255, 255), QColor(229, 238, 250), QColor(126, 136, 140), QColor(54, 117, 20), QColor(200, 50, 42), QColor(238, 242, 241),
        QColor(254, 254, 254), QColor(242, 243, 243), QColor(236, 237, 238), QColor(29, 97, 213), QColor(229, 238, 250), QColor(228, 231, 231),
    };
    const std::array expectedDark = {
        QColor(18, 21, 23), QColor(27, 31, 33), QColor(238, 242, 241), QColor(176, 186, 189), QColor(43, 47, 49), QColor(76, 141, 255),
        QColor(16, 20, 24), QColor(35, 49, 69), QColor(141, 151, 154), QColor(155, 227, 90), QColor(255, 90, 80), QColor(21, 24, 26),
        QColor(36, 40, 42), QColor(38, 42, 44), QColor(45, 49, 51), QColor(61, 127, 242), QColor(35, 49, 69), QColor(50, 53, 55),
    };
    const auto asColors = [](const auto &palette)
    {
        return std::array{palette.windowBackground, palette.surface, palette.text, palette.secondaryText, palette.border, palette.accent,
                          palette.onAccent, palette.selection, palette.icon, palette.success, palette.danger, palette.mutedFill, palette.controlFill,
                          palette.hover, palette.pressed, palette.accentHover, palette.accentSoft, palette.borderStrong};
    };
    EXPECT_EQ(asColors(kLightPalette), expectedLight);
    EXPECT_EQ(asColors(kDarkPalette), expectedDark);
}

/**
 * @brief 钉住高对比度档没有随浅深两档换色
 */
TEST(DesignTokens, HighContrastPaletteRemainsUnchanged)
{
    const std::array expected = {
        QColor(255, 255, 255), QColor(255, 255, 255), QColor(0, 0, 0), QColor(0, 0, 0), QColor(0, 0, 0), QColor(11, 87, 208),
        QColor(255, 255, 255), QColor(255, 229, 0), QColor(11, 11, 10), QColor(0, 100, 0), QColor(176, 0, 0), QColor(255, 255, 255),
        QColor(255, 255, 255), QColor(224, 224, 224), QColor(200, 200, 200), QColor(8, 68, 158), QColor(214, 228, 251), QColor(0, 0, 0),
    };
    const auto &palette = kHighContrastPalette;
    const std::array actual = {palette.windowBackground, palette.surface, palette.text, palette.secondaryText, palette.border, palette.accent,
                               palette.onAccent, palette.selection, palette.icon, palette.success, palette.danger, palette.mutedFill, palette.controlFill,
                               palette.hover, palette.pressed, palette.accentHover, palette.accentSoft, palette.borderStrong};
    EXPECT_EQ(actual, expected);
}

/**
 * @brief 钉住两档底色拉开了可辨识的色阶，描边仍能从卡片底分辨出来
 * @details 每个主题的窗口底、卡片底各自取色表值，不共享一个兜底色。
 */
TEST(DesignTokens, WindowAndCardColorsAreDistinctWithVisibleStrongBorder)
{
    for (const auto &palette: {kLightPalette, kDarkPalette})
    {
        EXPECT_NE(palette.windowBackground, palette.surface);
        const auto channelGap = std::max({std::abs(palette.borderStrong.red() - palette.surface.red()),
                                          std::abs(palette.borderStrong.green() - palette.surface.green()),
                                          std::abs(palette.borderStrong.blue() - palette.surface.blue())});
        EXPECT_GE(channelGap, 16);
    }
    EXPECT_EQ(kLightPalette.windowBackground, QColor(246, 248, 247));
    EXPECT_EQ(kDarkPalette.windowBackground, QColor(18, 21, 23));
}
/**
 * @brief 钉住暗色档纯 ASCII 读数的降重只在可变字族可用时发生
 * @details 40 是 600→560 与 400→360 两条路径的共同幅度；取不到可变字族时原样保留，
 *          否则中文回退会被一起推到 Bold。
 */
TEST(DesignTokens, DarkReadoutWeightDropsFortyOnlyWhenVariableFamilyIsAvailable)
{
    EXPECT_EQ(darkReadoutWeight(400, true), 360);
    EXPECT_EQ(darkReadoutWeight(600, true), 560);
    EXPECT_EQ(darkReadoutWeight(400, false), 400);
    EXPECT_EQ(darkReadoutWeight(600, false), 600);
}

/**
 * @brief 钉住正文与标题在任何字符集档下都不换字族、不降重
 */
TEST(DesignTokens, TextRoleSpecKeepsBodyAndTitleAtTheirFixedWeights)
{
    const auto bodyDark   = textRoleSpec(TextRole::Body, ThemeKind::Dark, true, TextScript::Mixed);
    const auto bodyAscii  = textRoleSpec(TextRole::Body, ThemeKind::Dark, true, TextScript::AsciiOnly);
    const auto titleDark  = textRoleSpec(TextRole::PageTitle, ThemeKind::Dark, true, TextScript::Mixed);
    const auto titleAscii = textRoleSpec(TextRole::PageTitle, ThemeKind::Dark, true, TextScript::AsciiOnly);

    EXPECT_EQ(bodyDark.weight, 400);
    EXPECT_FALSE(bodyDark.variableFamily);
    EXPECT_EQ(bodyAscii.weight, 400);
    EXPECT_FALSE(bodyAscii.variableFamily);
    EXPECT_EQ(titleDark.weight, 600);
    EXPECT_FALSE(titleDark.variableFamily);
    EXPECT_EQ(titleAscii.weight, 600);
    EXPECT_FALSE(titleAscii.variableFamily);

    // 对话框标题：字号跟正文同档（15 会撑行），字重与标题一样是半粗 600，且不随档位或字符集换字族
    for (const auto kind : {ThemeKind::Light, ThemeKind::Dark, ThemeKind::HighContrast})
    {
        for (const auto script : {TextScript::Mixed, TextScript::AsciiOnly})
        {
            const auto dialog = textRoleSpec(TextRole::DialogTitle, kind, true, script);
            EXPECT_EQ(dialog.pointSize, kTextRolePointSizeBody);
            EXPECT_EQ(dialog.weight, 600);
            EXPECT_FALSE(dialog.variableFamily);
        }
    }
}

/**
 * @brief 钉住暗色 Metric 只在纯 ASCII 读数上换可变字族并降到 560
 * @details Mixed 读数里可能含中文，换字族会把中文回退映射到 Bold；取不到可变字族时
 *          也留在默认字族的 600，这条路径与字符集无关，只看字族是否可用。
 */
TEST(DesignTokens, TextRoleSpecSwitchesMetricOnlyForAsciiReadoutsInDark)
{
    const auto mixed      = textRoleSpec(TextRole::Metric, ThemeKind::Dark, true, TextScript::Mixed);
    const auto ascii      = textRoleSpec(TextRole::Metric, ThemeKind::Dark, true, TextScript::AsciiOnly);
    const auto asciiNoVar = textRoleSpec(TextRole::Metric, ThemeKind::Dark, false, TextScript::AsciiOnly);

    EXPECT_EQ(mixed.weight, 600);
    EXPECT_FALSE(mixed.variableFamily);
    EXPECT_EQ(ascii.weight, 560);
    EXPECT_TRUE(ascii.variableFamily);
    EXPECT_EQ(asciiNoVar.weight, 600);
    EXPECT_FALSE(asciiNoVar.variableFamily);
}