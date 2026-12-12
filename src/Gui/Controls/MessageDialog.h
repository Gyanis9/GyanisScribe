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
     * @details 与 MessageDialog 的两个静态入口一一对应：confirm 要两枚按钮（cancelText 必须非空），
     *          inform 只给一枚（cancelText 留空）。destructive 只换确认键的危险档配色，
     *          不改文案语义，也不改按钮次序——取消仍在左、仍是默认。
     */
    struct MessageDialogRequest
    {
        QString title;                  ///< 标题，画在正文上方，也是窗标题
        QString body;                   ///< 正文，按阅读宽度折行
        QString confirmText;            ///< 确认按钮的文字
        QString cancelText;             ///< 取消按钮的文字；留空表示只有一个「知道了」，不给退路也就没有确认可言
        bool    destructive    = false; ///< 确认之后东西就没了，确认按钮走危险档
    };

    /**
     * @brief 按设计系统画的确认弹窗
     * @details 换掉 QMessageBox 的四条理由：原生 QStyle 不受样式表约束（见 Button 的类注释）、
     *          按钮文案靠 Qt 自带语言包而它没跟包走（于是中文界面里出现 Yes/No）、
     *          危险动作与无害动作长得一模一样、正文没有标题层次也没有阅读宽度。
     *          排版照 StepConsentDialog：appRoot 铺底、四边 kSpacingLarge、组间距 kSpacingMedium。
     * @note 两键时默认按钮是取消：这些框都在问「要不要丢掉东西」，误按回车不该直接确认；
     *       单键（cancelText 为空）时那一枚就是默认，回车与 Esc 都只是收场。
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
         * @brief 只告知一句，不索取决定
         * @param parent 父窗口，用于居中与模态归属
         * @param request 标题、正文与那枚按钮的文字；cancelText 留空
         * @details 对应 QMessageBox::information / warning：解析失败、名单写错这类事只能让用户知道，
         *          给两枚按钮等于逼他先做一次没有意义的选择。cancelText 必须留空。
         * @note 与 confirm 分开而不是加一个 bool 参数：调用点读起来该是「告知」还是「询问」，
         *       在签名上就分得清，不必去数 request 里哪个字段空着。
         */
        static void inform(QWidget *parent, const MessageDialogRequest &request);

        /**
         * @brief 构造确认弹窗
         * @param request 标题、正文与两枚按钮的文字
         * @param parent 父窗口
         */
        explicit MessageDialog(const MessageDialogRequest &request, QWidget *parent = nullptr);

        /**
         * @brief 析构确认弹窗
         * @details 本类没有要在关闭前主动做的事：子控件与成员按声明逆序释放即可，因此定义处不写函数体，
         *          只写成 `= default`；真需要收尾（例如主动关窗、落盘）时改这里，而不是让调用方去补。
         */
        ~MessageDialog() override;

    private:
        Q_DISABLE_COPY(MessageDialog)
    };

} // namespace GyanisScribe::Gui
