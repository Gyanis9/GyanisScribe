/**
 * @file IScreenCaptureSource.h
 * @brief 抓帧来源的契约：把「像素从哪来」与「编排怎么走下去」分开
 * @author Gyanis
 * @date 2026-10-09
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Core/Capture/CursorPixels.h"
#include "Base/Types.h"

#include <QtGlobal>

#include <QString>

#include <optional>

namespace GyanisScribe::Core
{

    /**
     * @brief 抓帧来源
     * @details 现在这一份是 QScreen::grabWindow；换成 Windows Graphics Capture 或 DXGI 桌面重复时，
     *          新增一份实现即可，编排层与选区换算都不动——那条替换路径就靠这个接口留着。
     * @note 返回的帧里 physical 像素与 logicalSize、devicePixelRatio 三者必须自洽，
     *       下游的裁图与标注全按这一套互指的读数算。
     */
    class IScreenCaptureSource
    {
    public:
        IScreenCaptureSource()                                        = default;
        virtual ~IScreenCaptureSource()                               = default;
        IScreenCaptureSource(const IScreenCaptureSource &)            = delete;
        IScreenCaptureSource &operator=(const IScreenCaptureSource &) = delete;

        /**
         * @brief 抓一块屏幕的全部像素
         * @param screenName 目标屏幕名；空串表示「光标所在那块」
         * @return 成功返回整帧
         * @return 屏幕不存在或抓回空图时返回 ScreenUnavailable，文案点名是哪块屏
         */
        [[nodiscard]] virtual Base::Expected<Base::CapturedImage> grabScreen(const QString &screenName) const = 0;

        /**
         * @brief 抓一帧，不等新的画面变化
         * @param screenName 目标屏幕名；空串表示光标所在那块
         * @return 成功返回当前或最近一帧；首帧未就绪或抓不到时返回原因
         * @details 默认实现转调 grabScreen()，保证既有来源与测试替身不用改；DXGI 来源按 0 超时取帧，
         *          静态画面直接交回缓存帧。只有 DXGI 这条缓存路径不阻塞，回落 Qt 时仍按 Qt 的抓帧阻塞。
         */
        [[nodiscard]] virtual Base::Expected<Base::CapturedImage> tryGrabScreen(const QString &screenName) const
        {
            return grabScreen(screenName);
        }

        /**
         * @brief 实时取景用的一帧：不落到会阻塞的回落路径
         * @param screenName 目标屏幕名；空串表示「光标所在那块」
         * @return 成功返回当前或最近一帧；DXGI 取不到时返回原因而不是回落 Qt
         * @details 默认实现转调 tryGrabScreen()；只有 supportsNonBlockingGrab() 为真的来源才会被实时取景调用，
         *          真正不阻塞的来源必须覆写这一条，不能靠默认实现。
         */
        [[nodiscard]] virtual Base::Expected<Base::CapturedImage> tryGrabScreenNonBlocking(const QString &screenName) const
        {
            return tryGrabScreen(screenName);
        }

        /**
         * @brief 这份来源的 tryGrabScreenNonBlocking() 会不会阻塞
         * @return true 表示 tryGrabScreenNonBlocking() 不会卡住调用线程；默认假
         * @details 默认实现只是转调 tryGrabScreen()，可能落到会阻塞的抓帧路径；DXGI 的覆写为真，
         *          它的实时取景入口取不到画面时返回失败、从不回落 Qt。实时取景只在真时启用：
         *          Qt 的 GDI 回落一次要几十毫秒，按 30fps 排会把界面拖住。
         */
        [[nodiscard]] virtual bool supportsNonBlockingGrab() const noexcept
        {
            return false;
        }

        /**
         * @brief 抓一个窗口
         * @param windowHandle 平台窗口句柄（Qt 的 WId）
         * @return 成功返回该窗口的帧，逻辑尺寸按所在屏的缩放因子算
         * @return 句柄已失效、或本平台抓不出窗口时返回原因
         */
        [[nodiscard]] virtual Base::Expected<Base::CapturedImage> grabWindow(quintptr windowHandle) const = 0;

        /**
         * @brief 取鼠标指针当前的形状与落点
         * @param screenName 与同一次 grabScreen() 传的同一个屏名，空串表示「光标所在那块」
         * @return 拿得出时返回形状；本平台拿不到、指针此刻没显示、或落点算不出时返回空
         * @note 缺省实现返回空：一份来源没接这一格，编排层就跳过合成并在日志里说明，
         *       而不是画一枚凭空的指针冒充「含指针」。
         */
        [[nodiscard]] virtual std::optional<CursorSprite> grabCursor(const QString &screenName) const
        {
            Q_UNUSED(screenName);
            return std::nullopt;
        }
    };

} // namespace GyanisScribe::Core
