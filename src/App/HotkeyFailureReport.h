/**
 * @file HotkeyFailureReport.h
 * @brief 把一轮热键登记失败组装成一张提示卡
 * @author Gyanis
 * @date 2026-11-15
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Core/Hotkey/IHotkeyManager.h"
#include "Gui/Controls/Toast.h"

namespace GyanisScribe::App
{
    /**
     * @brief 把一轮热键登记失败组装成一张卡片
     * @param report 热键登记报告
     * @return 标题、行与脚注；没有失败时为空卡
     * @details 固定动作与自定义绑定合并成一张卡，行里用动作名区分；完整原因仍由调用方写日志。
     */
    [[nodiscard]] Gui::ToastCard buildHotkeyFailureCard(const Core::HotkeyReloadReport &report);
} // namespace GyanisScribe::App
