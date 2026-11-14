#include "App/CustomHotkeys.h"
#include "App/HotkeyFailureReport.h"
#include "App/HotkeyLabels.h"
#include "Base/Text.h"
#include "Core/Hotkey/IHotkeyManager.h"

#include <gtest/gtest.h>

using namespace GyanisScribe;

namespace
{
    Core::HotkeyFailure fixedFailure(const Core::HotkeyAction action, const char *combination)
    {
        return {action, QString::fromUtf8(combination), Base::Error{Base::ErrorCode::Busy, "替身：占用"}};
    }
} // namespace

/**
 * @brief 钉住固定动作的失败合成一张卡
 */
TEST(HotkeyFailureReport, FixedFailuresBecomeOneCard)
{
    Core::HotkeyReloadReport report;
    report.failures = {fixedFailure(Core::HotkeyAction::Record, "Ctrl+Alt+R"), fixedFailure(Core::HotkeyAction::Rewind, "Ctrl+Alt+Z"),
                       fixedFailure(Core::HotkeyAction::SceneClear, "Ctrl+Alt+X")};

    const auto card = App::buildHotkeyFailureCard(report);
    EXPECT_EQ(card.title, Base::uiText("3 个全局快捷键未能注册"));
    ASSERT_EQ(card.lines.size(), 3);
    EXPECT_TRUE(card.lines[0].contains(Base::uiText("录屏")));
    EXPECT_TRUE(card.lines[0].contains(QStringLiteral("Ctrl+Alt+R")));
    EXPECT_TRUE(card.footer.contains(Base::uiText("已被其他程序占用")));
}

/**
 * @brief 钉住自定义失败用可绑功能的显示名，而不是词表标识
 */
TEST(HotkeyFailureReport, CustomFailuresUseTheBindableLabel)
{
    Core::HotkeyReloadReport report;
    report.customFailures = {{QStringLiteral("ManagePinGroups"), QStringLiteral("Ctrl+Alt+8"), Base::Error{Base::ErrorCode::Busy, "替身：占用"}}};

    const auto card = App::buildHotkeyFailureCard(report);
    EXPECT_EQ(card.title, Base::uiText("1 个自定义快捷键未能注册"));
    ASSERT_EQ(card.lines.size(), 1);
    EXPECT_TRUE(card.lines[0].contains(App::bindableActionLabel(App::TrayAction::ManagePinGroups)));
    EXPECT_TRUE(card.lines[0].contains(QStringLiteral("Ctrl+Alt+8")));
}

/**
 * @brief 钉住原因不一致时脚注改成「部分」句式
 */
TEST(HotkeyFailureReport, MixedReasonsUseThePartialFooter)
{
    Core::HotkeyReloadReport report;
    report.failures = {fixedFailure(Core::HotkeyAction::Record, "Ctrl+Alt+R"),
                       {Core::HotkeyAction::Capture, QStringLiteral("Ctrl+Alt+A"), Base::Error{Base::ErrorCode::PlatformUnsupported, "替身：平台不支持"}}};

    const auto card = App::buildHotkeyFailureCard(report);
    EXPECT_TRUE(card.footer.contains(Base::uiText("部分组合键")));
}

/**
 * @brief 钉住固定动作名与设置页使用同一套词
 */
TEST(HotkeyLabels, FixedActionsKeepTheSettingsPageWords)
{
    EXPECT_EQ(App::hotkeyActionLabel(Core::HotkeyAction::Record), Base::uiText("录屏"));
    EXPECT_EQ(App::hotkeyActionLabel(Core::HotkeyAction::SceneClear), Base::uiText("清场截图"));
}
