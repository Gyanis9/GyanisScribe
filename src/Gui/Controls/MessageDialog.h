/**
 * @file MessageDialog.h
 * @brief 自绘的确认弹窗
 * @author Gyanis
 * @date 2026-12-06
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QDialog>
#include <QString>

namespace GyanisScribe::Gui
{
    /**
     * @brief 一个确认框要说的全部内容
     */
    struct MessageDialogRequest
    {
        QString title;                  ///< 标题，画在正文上方，也是窗标题
        QString body;                   ///< 正文，按阅读宽度折行
        QString confirmText;            ///< 确认按钮的文字
        QString cancelText;             ///< 取消按钮的文字
        bool    destructive    = false; ///< 确认之后东西就没了，确认按钮走危险档
    };

    /**
     * @brief 按设计系统画的确认弹窗
     * @details 换掉 QMessageBox 的四条理由：原生 QStyle 不受样式表约束（见 Button 的类注释）、
     *          按钮文案靠 Qt 自带语言包而它没跟包走（于是中文界面里出现 Yes/No）、
     *          危险动作与无害动作长得一模一样、正文没有标题层次也没有阅读宽度。
     *          排版照 StepConsentDialog：appRoot 铺底、四边 kSpacingLarge、组间距 kSpacingMedium。
     * @note 默认按钮一律是取消：这些框都在问「要不要丢掉东西」，误按回车不该直接确认。
     */
    class MessageDialog : public QDialog
    {
        Q_OBJECT

    public:
        /**
         * @brief 问一句，返回用户是否确认
         * @param parent 父窗口，用于居中与模态归属
         * @param request 标题、正文与两枚按钮的文字
         * @return 点了确认按钮为真；取消、Esc、关窗都为假
         */
        [[nodiscard]] static bool confirm(QWidget *parent, const MessageDialogRequest &request);

        /**
         * @brief 构造确认弹窗
         * @param request 标题、正文与两枚按钮的文字
         * @param parent 父窗口
         */
        explicit MessageDialog(const MessageDialogRequest &request, QWidget *parent = nullptr);

        /**
         * @brief 析构确认弹窗
         */
        ~MessageDialog() override;

    private:
        Q_DISABLE_COPY(MessageDialog)
    };

} // namespace GyanisScribe::Gui
