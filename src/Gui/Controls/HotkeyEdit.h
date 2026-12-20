/**
 * @file HotkeyEdit.h
 * @brief 可录制的快捷键输入框：按一下就把组合写进配置
 * @author Gyanis
 * @date 2026-10-10
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Core/Hotkey/HotkeyCombination.h"
#include "Core/Settings/ISettingsStore.h"

#include <QString>
#include <QWidget>

#include <optional>
#include <string_view>

class QFocusEvent;
class QEvent;

namespace GyanisScribe::Gui
{

    class SurfaceLabel;

    /**
     * @brief 判断一次按键能不能当热键的「按键本体」
     * @param keyCode 事件里的键值，Qt::Key 的原始值
     * @return 归一后的按键；按下的是修饰键本身时返回空
     * @details 小键盘的数字要归到主键盘数字，否则同一颗键在两台机器上会存成两种写法；
     *          只按到 Ctrl 这类修饰键不是「录好了」，返回空让界面继续等真正的按键。
     */
    [[nodiscard]] std::optional<Qt::Key> editableKeyFromEvent(int keyCode);

    /**
     * @brief 这一格录下来的键要拿去干什么
     * @details 校验的松紧与提示文案都由它决定：登记到系统的那一档必须是组合，
     *          界面里的那一档一颗裸键就够。
     */
    enum class HotkeyEditScope
    {
        Global,   ///< 全局热键：至少一个修饰键，登记到操作系统
        InWindow, ///< 界面按键：裸键合法，只在程序自己有焦点的窗口里认
    };

    /**
     * @brief 快捷键录制框
     * @details 认识配置键而不是认识某个具体设置：设置页只管把键名给它，
     *          读写与校验都走 ISettingsStore 与 HotkeyCombination 那两处真源。
     */
    class HotkeyEdit : public QWidget
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造录制框
         * @param settings 配置存储，生命周期必须长于本控件
         * @param parent Qt 父对象
         */
        explicit HotkeyEdit(Core::ISettingsStore &settings, QWidget *parent = nullptr);

        /**
         * @brief 绑定到某个配置键并载入现值
         * @param key 键名，例如 Hotkey/Capture
         * @param title 中文名，用于无障碍名称与提示
         * @param defaultText 键不存在时的默认取值文本
         * @param scope 这一格是全局热键还是界面按键：决定校验松紧与提示文案
         */
        void bindTo(std::string_view key, const QString &title, const QString &defaultText, HotkeyEditScope scope);

        /**
         * @brief 这一格绑着的配置键名
         * @return bindTo 传进来的那个键；没绑过时为空
         * @note 给「同一页上混着两档作用域」的读端用：设置页要按前缀挑出全局那一批
         */
        [[nodiscard]] std::string_view boundKey() const noexcept;

        /**
         * @brief 取消这一格的绑定：把键从配置里去掉，显示回落成默认文本
         * @details 固定那八个动作没有这一档（它们各有默认组合，去掉键等于把用户的改动悄悄还原）；
         *          只有「可绑可不绑」的那几行给这个出口。删键而不是存一个空串：空文本每次读都算「填坏了」。
         *          删掉之后显示的是绑定时的默认文本：界面按键那一档回到它自己的默认键，
         *          没有默认文本的自定义行回落为空，不会留一个并不存在的组合。
         */
        void clearBinding();


        /**
         * @brief 校验并写入一个组合
         * @param combination 待写入的组合
         * @return 成功返回空载荷；不合格时返回原因且不写配置，显示回到绑定值；
         *         存储写入失败时同样不动绑定值，并在框里提示「写入失败」（原因由调用点记日志）
         */
        [[nodiscard]] Base::Expected<void> applyCombination(const Core::HotkeyCombination &combination);

    protected:
        /**
         * @brief 录制状态下接住按键；不在录制状态时交回 Qt
         * @param event 按键事件
         * @details 重写 QWidget::keyPressEvent()：只有录制态才吃掉按键，其余时候原样交回基类；
         *          Esc 是放弃这次录制并回到配置现值，只按到修饰键时留在录制态继续等，凑齐了才写入。
         */
        void keyPressEvent(QKeyEvent *event) override;

        /**
         * @brief 点一下就进入录制状态
         * @param event 鼠标事件
         * @details 重写 QWidget::mousePressEvent()：只有左键才进录制态并抢过焦点——
         *          焦点不在本控件上时 keyPressEvent 根本不会送来；右键与其他按键仍交回基类。
         */
        void mousePressEvent(QMouseEvent *event) override;

        /**
         * @brief 录制中失去焦点时取消这次录制，显示回到绑定值
         * @param event 焦点事件
         * @details 重写 QWidget::focusOutEvent()：点走别处等于用户放弃这次录制，
         *          录制态若留着，下一次 Tab 回来随手按的键就会被当成这次录制的成果写进配置。
         */
        void focusOutEvent(QFocusEvent *event) override;

        /**
         * @brief 启用状态变化时重算显示框的铺底角色
         * @param event 状态变化事件
         * @details 重写 QWidget::changeEvent()：禁用态铺 mutedFill，重新启用回到 controlFill；
         *          其余事件原样交给基类
         */
        void changeEvent(QEvent *event) override;

    private:
        void showPrompt(const QString &text);

        /**
         * @brief 按录制态与启用态重算显示框的铺底与描边
         * @details 录制态铺 accentSoft 并加主色边，禁用态铺 mutedFill，其余铺 controlFill；
         *          高对比度档的 2px 静息边由 SurfaceLabel 的 setHighContrastBorder 补上
         */
        void refreshDisplayFill();

        /**
         * @brief 放弃当前录制：退出录制态并把显示恢复成配置里的现值
         */
        void cancelRecording();

        /**
         * @brief 切换录制态
         * @param recording 进入/退出录制态
         * @details 显示框的铺底与描边由 SurfaceLabel 自绘：录制态铺 accentSoft 并换成主色边，
         *          退出后按启用状态回到 controlFill 或 mutedFill；recording 属性同时留在显示框上，
         *          作为可观察的录制状态
         */
        void setRecordingState(bool recording);

        Core::ISettingsStore &m_settings;                          ///< 配置存储，不拥有
        QMetaObject::Connection m_settingsConnection;              ///< 当前绑定对 valueChanged 的订阅；改绑前先断开
        std::string           m_key;                               ///< 绑定的配置键名
        HotkeyEditScope       m_scope   = HotkeyEditScope::Global; ///< 这一格录下来的键归哪一档
        SurfaceLabel         *m_display = nullptr;                 ///< 显示组合文本的标签，也是录制状态的提示位
        QString               m_displayText;                       ///< 配置里的现值文本；录制中的提示不覆盖它
        QString               m_defaultText;                       ///< 键不存在时的默认文本；清掉绑定后显示回落到它
        bool                  m_recording = false;                 ///< 是否正在等一次按键
    };

} // namespace GyanisScribe::Gui
