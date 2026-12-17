/**
 * @file RecordingRegionController.h
 * @brief 录屏选区一条链：读设置 → 造遮罩与工具栏 → 收层 → 写回 → 起录
 * @author Gyanis
 * @date 2026-11-22
 * @version 0.0.1
 * @copyright Copyright (c) 2026 Gyanis. All rights reserved.
 */

#pragma once

#include "Core/Record/RecorderConfig.h"
#include "Gui/Controls/Toast.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariant>

#include <string_view>

class QScreen;

namespace GyanisScribe
{
    namespace Core
    {
        class IScreenCaptureSource;
        class ISettingsStore;
    } // namespace Core

    namespace Gui
    {
        class IconProvider;
        class RecordingRegionOverlay;
        class RecordingToolbar;
    } // namespace Gui

    namespace Platform
    {
        class IPlatformIntegration;
    } // namespace Platform

    namespace App
    {
        class RecordingCoordinator;

        /// 遮罩收起之后留一格给合成器把旧内容撤掉，服务在倒计时期间就开始抓帧
        inline constexpr int kOverlaySettleDelayMs = 100;

        /**
         * @brief 录屏选区控制器
         * @details 用户按下录屏快捷键后的那一档「先框再录」：读设置里的范围档，整屏与选区这一档由本类接管，
         *          造出选区遮罩与浮动工具栏；点了开始才把工具栏上的选择写回设置、把选区记进历史，
         *          再请协调器按这块屏起录。取消（Esc 或工具栏的取消）只收层，一个设置都不写。
         *          用户可读的提示走 messageForUser；遮罩与工具栏的生命期都归本类：点开始或取消时收层即 deleteLater，
         *          控制器自己先走也照样把这两个窗口带走（它们没有父对象，留着就成了孤儿窗）。
         *
         *          目标屏在 begin() 里定一次就钉住，之后摆工具栏、拼请求都读这一份：层开着的时候
         *          光标挪到另一块屏，也不该让选区被记到错的屏名底下。
         *
         *          起录失败（非 Busy）的提示归协调器：它在 startRecording 里对参数装配失败与服务拒收
         *          都会发一条 Danger，本类不重复发，只发自己发现的几种：没有可用屏幕、选区为空、上一轮还没收尾。
         */
        class RecordingRegionController : public QObject
        {
            Q_OBJECT

        public:
            /**
             * @brief 构造控制器
             * @param coordinator 真起录的那一位，失败提示也归它
             * @param source 抓帧来源，转交遮罩做静态底图
             * @param integration 平台集成，转交遮罩做捕获排除
             * @param settings 设置库，读档与写回都走它
             * @param icons 工具栏的图标来源
             * @param parent 父对象
             */
            explicit RecordingRegionController(RecordingCoordinator &coordinator, Core::IScreenCaptureSource &source, Platform::IPlatformIntegration &integration,
                                               Core::ISettingsStore &settings, Gui::IconProvider &icons, QObject *parent = nullptr);

            /**
             * @brief 能弹层就弹并返回 true；本模式不走选区层则返回 false
             * @return true 表示这一轮由本类接管（层已弹出，或已就此提示过用户）；false 表示调用方退回旧路径
             * @details 范围档是窗口、或读不出来时返回 false；层已经挂着时按「取消」处理并返回 true。
             */
            bool begin();

            /**
             * @brief 析构：层还挂着就把两个窗口直接带走，不留孤儿窗
             * @details 这里不能用 deleteLater：控制器先于事件循环退出时投递的删除没人处理。
             */
            ~RecordingRegionController() override;

            /**
             * @brief 遮罩此刻是否露着
             * @return 露着为 true
             */
            [[nodiscard]] bool isOverlayVisibleForTesting() const noexcept;

            /**
             * @brief 这一层还占着桌面没有
             * @return 遮罩或工具栏还挂着，或已点开始、正在等起录的那一段交接窗口，都为 true
             * @details 交接窗口里两个窗口已经被送走、协调器也还没起录，光看可见性两头都判不出「还占着」；
             *          入口的互斥门禁与「再按一次」的守卫都读这一条，免得那 100ms 里叠出第二层。
             */
            [[nodiscard]] bool isLayerActive() const noexcept;

            /// 换主题后让选区工具栏按名字重取图标（工具栏不在时什么都不做）
            void refreshThemeIcons();

        signals:
            /**
             * @brief 要出给用户的话
             * @param message 已本地化的文案
             * @param kind 提示档位
             */
            void messageForUser(const QString &message, GyanisScribe::Gui::ToastKind kind);

        protected:
            /**
             * @brief 这一轮该框哪块屏
             * @return 光标所在屏，回退主屏；都没有返回空
             */
            [[nodiscard]] virtual QScreen *targetScreen() const;

        private:
            /**
             * @brief 点了开始录制：写回设置、记下选区、收层、请协调器起录
             */
            void handleStart();

            /**
             * @brief 取消：只收层，不写任何设置
             */
            void handleCancel();

            /**
             * @brief 把工具栏摆到选区旁边；选区为空时摆到屏可用区底边居中
             */
            void positionToolbar();

            /**
             * @brief 收层：两个窗口都藏起来再自毁，可重复调用
             */
            void teardown();

            /**
             * @brief 拆两个窗口并清掉钉住的屏，可重复调用
             * @param deferred true 走 deleteLater（收层时事件循环还在）；false 当场 delete（析构时）
             */
            void destroyWindows(bool deferred);

            /**
             * @brief 写回一个键，失败只记日志不中断
             * @param key 设置键
             * @param value 要写的值
             */
            void save(const std::string_view key, const QVariant &value);

            RecordingCoordinator           &m_coordinator; ///< 真起录的那一位，不拥有
            Core::IScreenCaptureSource     &m_source;      ///< 抓帧来源，不拥有
            Platform::IPlatformIntegration &m_integration; ///< 平台集成，不拥有
            Core::ISettingsStore           &m_settings;    ///< 设置库，不拥有
            Gui::IconProvider              &m_icons;       ///< 图标来源，不拥有

            bool                                  m_handoffPending = false; ///< 已点开始、正在等那 100ms 交接窗口起录
            QPointer<QScreen>                     m_screen;                 ///< begin() 时钉住的目标屏，之后不再重找
            QPointer<Gui::RecordingRegionOverlay> m_overlay;                ///< 选区遮罩，收层即自毁，不拥有
            QPointer<Gui::RecordingToolbar>       m_toolbar;                ///< 浮动工具栏，收层即自毁，不拥有
        };
    } // namespace App
} // namespace GyanisScribe
