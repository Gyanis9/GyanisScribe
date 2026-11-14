/**
 * @file HotkeyLabels.h
 * @brief 固定全局动作在界面上的名字
 * @author Gyanis
 * @date 2026-11-15
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Core/Hotkey/IHotkeyManager.h"

#include <QString>

namespace GyanisScribe::App
{
    /**
     * @brief 固定全局动作在界面上的名字
     * @param action 动作
     * @return 与快捷键页同一套词；没有登记的动作返回空串
     * @details 设置页与启动失败提示共用这一处：同一件事在两处各写一遍，改一处就会分家。
     */
    [[nodiscard]] QString hotkeyActionLabel(Core::HotkeyAction action);
} // namespace GyanisScribe::App
