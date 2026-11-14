#include "App/HotkeyLabels.h"

#include "Base/Text.h"

namespace GyanisScribe::App
{
    QString hotkeyActionLabel(const Core::HotkeyAction action)
    {
        switch (action)
        {
            case Core::HotkeyAction::Capture:
                return Base::uiText("截图");
            case Core::HotkeyAction::Record:
                return Base::uiText("录屏");
            case Core::HotkeyAction::Ocr:
                return Base::uiText("文字识别");
            case Core::HotkeyAction::Pick:
                return Base::uiText("屏幕取色");
            case Core::HotkeyAction::CaptureLong:
                return Base::uiText("滚动长截图");
            case Core::HotkeyAction::TogglePins:
                return Base::uiText("收起 / 显示全部贴图");
            case Core::HotkeyAction::NextPinGroup:
                return Base::uiText("切换到下一组贴图");
            case Core::HotkeyAction::QuickSave:
                return Base::uiText("快速保存");
            case Core::HotkeyAction::Rewind:
                return Base::uiText("回溯缓冲");
            case Core::HotkeyAction::Steps:
                return Base::uiText("步骤记录");
            case Core::HotkeyAction::PickElement:
                return Base::uiText("拾取界面元素");
            case Core::HotkeyAction::SceneClear:
                return Base::uiText("清场截图");
        }
        return {};
    }
} // namespace GyanisScribe::App
