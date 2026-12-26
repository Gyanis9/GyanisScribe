/**
 * @file SettingsSearchEdit.h
 * @brief 设置目录的搜索框：组词期间把编辑键留给输入法
 * @author Gyanis
 * @date 2026-12-19
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Gui/Controls/LineEdit.h"

namespace GyanisScribe::Gui
{
    /** @brief 不抢输入法按键的搜索输入框；Esc 清空后保留焦点。 */
    class SettingsSearchEdit final : public Gui::LineEdit
    {
        Q_OBJECT

    public:
        /** @param parent Qt 父对象 */
        explicit SettingsSearchEdit(QWidget *parent = nullptr);

        /** @return 输入法报告了尚未提交的组词内容时为 true。 */
        [[nodiscard]] bool isComposing() const noexcept;

    protected:
        /** @brief 记录组词生命周期，不在输入法处理键盘时清空文本。 */
        void inputMethodEvent(QInputMethodEvent *event) override;
        /** @brief 非空 Esc 清空并保留焦点；组词与非 Esc 键仍由基类处理。 */
        void keyPressEvent(QKeyEvent *event) override;
        /** @brief 基类画好底与文字后，在最左侧补一枚主题色的放大镜。 */
        void paintEvent(QPaintEvent *event) override;

    private:
        /** @brief 清空后把键盘还给搜索框；程序性写入非空查询不动焦点。 */
        void onTextChanged(const QString &text);
        bool m_composing = false; ///< 当前是否存在未提交的输入法组词。
    };
} // namespace GyanisScribe::Gui
