#include "Gui/Annotation/AnnotationToolbarGeometry.h"

#include "Base/Text.h"

#include <algorithm>
#include <format>

namespace GyanisScribe::Gui
{
    Base::Expected<ToolbarPlacement> placeToolbar(const QRect &screenAvailable, const QSize &toolbarSize, const QRect &selection)
    {
        // 尺寸与选区先判：这三项为 0 或负数时后面的加减还能跑，但算出来的是一个看不见的工具栏，
        // 那种结果传下去比当场拒掉更难查
        if (toolbarSize.width() <= 0 || toolbarSize.height() <= 0)
        {
            return Base::Expected<ToolbarPlacement>{std::unexpected{Base::Error{
                    .code    = Base::ErrorCode::InvalidArgument,
                    .message = GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("工具栏尺寸 {}x{} 不成立，摆放前要先有有效的 sizeHint"), toolbarSize.width(),
                                                            toolbarSize.height()),
            }}};
        }
        if (selection.width() <= 0 || selection.height() <= 0)
        {
            return Base::Expected<ToolbarPlacement>{std::unexpected{Base::Error{
                    .code    = Base::ErrorCode::InvalidArgument,
                    .message = GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("选区 {}x{} 是空的，没有可参照的位置"), selection.width(), selection.height()),
            }}};
        }
        if (screenAvailable.width() <= 0 || screenAvailable.height() <= 0)
        {
            return Base::Expected<ToolbarPlacement>{std::unexpected{Base::Error{
                    .code    = Base::ErrorCode::ScreenUnavailable,
                    .message = GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("屏幕可用区 {}x{} 放不下任何东西，请确认目标屏幕还在"), screenAvailable.width(),
                                                            screenAvailable.height()),
            }}};
        }

        // 宽度不按可用区夹：夹窄了也没用——Qt 会把小于最小宽的几何静默保回最小宽，
        // 窗口照样从夹出来的左端往右长，右端那几枚还是出屏。溢出交给下面的横向摆放去让位
        const auto width  = toolbarSize.width();
        const auto height = toolbarSize.height();

        // 横向以选区中心对齐，再夹进可用区：靠右边缘的选区不该把工具栏推出屏幕。
        // 用 left + (选区宽 - 工具栏宽)/2 而不是 QRect::center()：后者的中心点会向低一位取整，
        // 偶数宽度的选区会整体偏 1 像素，手算的期望值也就对不上。
        // 工具栏比可用区还宽时靠右优先：左侧工具都有快捷键，右端的复制、保存、固定、关闭没有第二条路，
        // 所以让左边溢出去、右边贴住可用区右边缘。std::clamp 在 lo > hi 时是未定义行为，这一档单独走
        const auto rightAlignedX = screenAvailable.right() - width + 1;
        const auto centeredX     = selection.left() + (selection.width() - width) / 2;
        const auto x             = width > screenAvailable.width() ? rightAlignedX : std::clamp(centeredX, screenAvailable.left(), rightAlignedX);

        // QRect 的下边是闭区间（bottom = top + height - 1），所以「放得下」判的是 bottom + 1
        const auto belowTop = selection.bottom() + 1 + kToolbarGap;
        const auto aboveTop = selection.top() - kToolbarGap - height;

        // 优先下方：右手持鼠标时上方那只手更少被挡住
        if (belowTop + height <= screenAvailable.bottom() + 1)
        {
            return ToolbarPlacement{QRect{x, belowTop, width, height}, ToolbarSide::Below};
        }
        if (aboveTop >= screenAvailable.top())
        {
            return ToolbarPlacement{QRect{x, aboveTop, width, height}, ToolbarSide::Above};
        }

        // 两侧都不够高：挑空隙更大的一侧贴边放，纵坐标夹回可用区。
        // 这里宁可压住选区边缘，也不让工具栏缺一角——缺角的那几个按钮就点不到了
        const auto belowRoom = screenAvailable.bottom() + 1 - belowTop;
        const auto aboveRoom = selection.top() - kToolbarGap - screenAvailable.top();
        const auto chosenTop = belowRoom >= aboveRoom ? belowTop : aboveTop;
        const auto side      = belowRoom >= aboveRoom ? ToolbarSide::Below : ToolbarSide::Above;

        // 屏幕比工具栏还矮时 maxY 会小于 top，用 max 兜住上界，避免 clamp 收到 lo > hi
        const auto maxY = std::max(screenAvailable.top(), screenAvailable.bottom() + 1 - height);
        const auto y    = std::clamp(chosenTop, screenAvailable.top(), maxY);
        return ToolbarPlacement{QRect{x, y, width, height}, side};
    }

} // namespace GyanisScribe::Gui
