/**
 * @file DxgiCaptureSource.h
 * @brief Windows 上基于 DXGI 桌面重复的抓帧来源
 * @author Gyanis
 * @date 2026-10-11
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Core/Capture/IScreenCaptureSource.h"

#include <memory>
#include <string_view>

namespace GyanisScribe::Plugins
{

#ifdef Q_OS_WIN
    class DxgiScreenDuplicator;
    class QScreenCaptureSource;

    /**
     * @brief DXGI 桌面重复抓帧
     * @details 与 Qt 的 grabWindow（GDI 位图往返）相比，这一路直接从显示适配器取桌面合成后的画面：
     *          抓一帧的中位耗时见 README 性能实测，那是录屏帧率那一格欠账的根因所在。
     *          桌面重复只提交「变过的帧」——等待超时说明这一格桌面没变，交回上一次拿到的那一张，
     *          所以它天然是「每次都有一帧可写」的供帧形状。
     * @note 抓窗口与取指针这两格仍走 Qt：桌面重复给的是整块桌面，「某个窗口」不在它的语义里；
     *       拿不到 DXGI 的机器（远程会话、驱动不认、桌面格式不是 BGRA）在帧这一层回落到 Qt 并记日志。
     */
    class DxgiCaptureSource final : public Core::IScreenCaptureSource
    {
    public:
        /**
         * @brief 建 D3D11 设备与桌面重复层
         * @details 设备建不起来时对象仍然可用，只是 isUsable() 为假——工厂据此回落 Qt 那一份，
         *          而不是让构造函数抛异常（这一条的可用性只是「本机能不能用这套原语」，不是错误）。
         */
        DxgiCaptureSource();

        /**
         * @brief 析构：放掉每块屏的重复接口与暂存纹理
         */
        ~DxgiCaptureSource() override;

        DxgiCaptureSource(const DxgiCaptureSource &)            = delete;
        DxgiCaptureSource &operator=(const DxgiCaptureSource &) = delete;

        /**
         * @brief 这套原语在这台机器上建起来了没有
         * @return true 表示 D3D11 设备可用
         */
        [[nodiscard]] bool isUsable() const noexcept;

        /**
         * @brief 真正从 DXGI 取到过几帧
         * @return 累计帧数：只统计把新画面从桌面重复拷入暂存纹理并成功映射成非空图的次数；
         *         等待超时交回的缓存帧、仅指针更新、映射失败或空图以及 Qt 回落都不计，一次都没取到时为 0
         * @details 回落是静默的（同一份来源在拿不到 DXGI 时就交 Qt 的结果），
         *          没有这个读数，用例会把「回落也抓到了图」当成「DXGI 在工作」。
         */
        [[nodiscard]] int framesFromDxgi() const noexcept;

        /**
         * @brief 按屏名或光标所在屏从桌面重复取一帧，等不到新帧就交回上一张，抓不到时回落 Qt；
         * 接口语义见 Core::IScreenCaptureSource::grabScreen()
         * @param screenName 目标屏幕名；空串表示光标所在那块
         * @return 成功返回整帧；拿不到 DXGI 帧时回落 Qt 那一份并把原因记进日志
         */
        [[nodiscard]] Base::Expected<Base::CapturedImage> grabScreen(const QString &screenName) const override;

        /**
         * @brief 以 0 超时取这一格已就绪的帧，静态画面直接交缓存，抓不到时仍回落 Qt；
         * 接口语义见 Core::IScreenCaptureSource::tryGrabScreen()
         * @param screenName 目标屏幕名；空串表示光标所在那块
         * @return 成功返回当前或最近一帧；首帧未就绪或抓不到时返回原因
         * @details 以 0 超时取帧，静态画面直接交回缓存帧；DXGI 不可用时回落 Qt，那一次仍会阻塞。
         *          回落日志只在进入回落状态时写一条，DXGI 恢复后重新计数。
         */
        [[nodiscard]] Base::Expected<Base::CapturedImage> tryGrabScreen(const QString &screenName) const override;

        /**
         * @brief 声明实时取景那条入口不会阻塞，因为那条入口从不回落 Qt；
         * 接口语义见 Core::IScreenCaptureSource::supportsNonBlockingGrab()
         * @return 恒真：主路径走 DXGI 的 0 超时取帧，静态画面直接交缓存
         */
        [[nodiscard]] bool supportsNonBlockingGrab() const noexcept override;

        /**
         * @brief 实时取景只走 DXGI 的 0 超时取帧，拿不到就交回原因而不回落 Qt；
         * 接口语义见 Core::IScreenCaptureSource::tryGrabScreenNonBlocking()
         * @param screenName 目标屏幕名；空串表示「光标所在那块」
         * @return 成功返回当前或最近一帧；DXGI 拿不到时交回原因，不回落 Qt
         * @details 回落 Qt 的那一次抓帧会阻塞界面线程，正好毁掉实时取景要保的流畅；
         *          这条入口因此只走 DXGI 的 0 超时取帧，拿不到就交给调用方按失败计数。
         */
        [[nodiscard]] Base::Expected<Base::CapturedImage> tryGrabScreenNonBlocking(const QString &screenName) const override;

        /**
         * @brief 把窗口句柄原样转给内置的 Qt 抓帧来源，本类不参与取窗口像素；
         * 接口语义见 Core::IScreenCaptureSource::grabWindow()
         * @param windowHandle 平台窗口句柄
         * @return 转发给 Qt 那一份的结果
         */
        [[nodiscard]] Base::Expected<Base::CapturedImage> grabWindow(quintptr windowHandle) const override;

        /**
         * @brief 把屏名转给内置的 Qt 抓帧来源取指针形状与落点，本类不参与；
         * 接口语义见 Core::IScreenCaptureSource::grabCursor()
         * @param screenName 与同一次抓屏传的同一个屏名
         * @return 转发给 Qt 那一份的结果
         */
        [[nodiscard]] std::optional<Core::CursorSprite> grabCursor(const QString &screenName) const override;

    private:
        /// 回落日志的密度
        enum class FallbackLogMode
        {
            EveryOccurrence, ///< 一次性抓帧：每次回落都写一条
            OnTransition,    ///< 0 超时路径：只在进入回落状态时写一条
        };

        /**
         * @brief 抓一块屏的公共实现
         * @param screenName 目标屏幕名；空串表示「光标所在那块」
         * @param timeoutMs 等新帧的上限，毫秒；0 表示只取已就绪的帧
         * @param logTag 日志前缀，点名是哪条抓帧路径
         * @param logMode 回落日志的密度
         * @param allowQtFallback 假表示 DXGI 拿不到就交回原因、不回落 Qt（实时取景那条路：Qt 抓帧会阻塞）
         * @return 成功返回整帧；DXGI 抓不到时按 allowQtFallback 决定回落 Qt 还是交回原因
         */
        [[nodiscard]] Base::Expected<Base::CapturedImage> grabScreenImpl(const QString &screenName, unsigned int timeoutMs, std::string_view logTag, FallbackLogMode logMode,
                                                                        bool allowQtFallback) const;

        std::unique_ptr<DxgiScreenDuplicator> m_duplicator;                    ///< 设备与每块屏的重复接口
        std::unique_ptr<QScreenCaptureSource> m_qtFallback;                    ///< 窗口抓取、指针与降级都走它
        mutable bool                          m_fallbackWarningLogged = false; ///< 0 超时路径是否已报过回落；DXGI 恢复后清掉
    };
#endif

} // namespace GyanisScribe::Plugins
