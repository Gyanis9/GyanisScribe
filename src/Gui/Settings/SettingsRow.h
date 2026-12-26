/**
 * @file SettingsRow.h
 * @brief 设置行：项名、可选说明与字段的共用排版
 */

#pragma once

#include <QString>
#include <QStringList>
#include <QWidget>

class QCheckBox;
class QLabel;

namespace GyanisScribe::Gui
{
    /** @brief 字段相对行名的位置；Shortcut 与 Inline 共用公共右列。 */
    enum class SettingsRowPlacement
    {
        Inline,
        Below,
        Shortcut,
    };

    /**
     * @brief 显示一项设置的标题、说明与单个字段，不持有业务配置
     * @details 行内边距 16／12；短字段与快捷键字段右对齐在同一页的公共右列，长字段另起
     *          整行。空间不足时，同一行把字段折到说明下，不重建字段，不改业务信号。
     */
    class SettingsRow final : public QWidget
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造一行设置
         * @param title 项名，10pt 正文；不自动从字段或 tooltip 推断
         * @param description 可选的说明，空串不占位
         * @param field 既有业务控件，所有权交给本行
         * @param placement 字段在行内的位置；字段在折叠时仍归本行所有
         * @param aliases 供按名筛选的既有别名
         * @param parent Qt 父对象
         */
        explicit SettingsRow(QString title, QString description, QWidget *field, SettingsRowPlacement placement,
                             QStringList aliases = {}, QWidget *parent = nullptr);

        /** @return 可见项名标签；它是复选框的 buddy。 */
        [[nodiscard]] QLabel *titleLabel() const;
        /** @return 说明标签；无说明时隐藏且仍可安全访问。 */
        [[nodiscard]] QLabel *descriptionLabel() const;
        /** @return 调用方交入的字段，保持同一实例。 */
        [[nodiscard]] QWidget *field() const;
        /** @return 显示名、别名及原复选字段的可访问名，去重并保留顺序。 */
        [[nodiscard]] QStringList searchNames() const;
        /**
         * @brief 按可见名称匹配当前查询
         * @param query 已输入的文字，首尾空白忽略，英文不区分大小写
         * @return 匹配项名或任一别名时返回 true；不匹配说明与 tooltip
         */
        [[nodiscard]] bool matchesName(QStringView query) const;
        /** @return 该行希望占用的右列宽；Below 不参与右列，返回 0；快捷键行留足整列。 */
        [[nodiscard]] int preferredColumnWidth() const;
        /** @param width 本页 Public 右列的最大宽度；只重排本行，不拉伸短字段。 */
        void setInlineColumnWidth(int width);
        /** @param visible 与上一可见直属行之间是否画顶部分隔线。 */
        void setShowTopDivider(bool visible);

    protected:
        /**
         * @brief 响应子文字控件的布局请求
         * @param event 事件
         * @return 与基类同解
         * @details 行没有子布局，标题或说明字体变化时由自己按当前行宽重算高度与字段位置。
         */
        bool event(QEvent *event) override;
        /** @brief 绘制悬停底色与行顶部分隔线。 */
        void paintEvent(QPaintEvent *event) override;
        void enterEvent(QEnterEvent *event) override;
        void leaveEvent(QEvent *event) override;
        void resizeEvent(QResizeEvent *event) override;
        void changeEvent(QEvent *event) override;
        void showEvent(QShowEvent *event) override;
        [[nodiscard]] QSize sizeHint() const override;
        [[nodiscard]] QSize minimumSizeHint() const override;
        [[nodiscard]] bool hasHeightForWidth() const override;
        [[nodiscard]] int heightForWidth(int width) const override;
        bool eventFilter(QObject *watched, QEvent *event) override;

    private:
        /// 按给定行宽更新折叠态、字段尺寸约束与全部子控件位置。
        void applyWidth(int width);
        /// 仅摆放当前子控件，不改变字段的所有权。
        void relayout();
        [[nodiscard]] bool isFoldedAt(int rowWidth) const;
        [[nodiscard]] int titleWidthAt(int rowWidth) const;
        [[nodiscard]] int fieldWidthAt(int rowWidth) const;
        [[nodiscard]] int fieldHeightAt(int fieldWidth) const;
        [[nodiscard]] int textHeightAt(int textWidth) const;
        void updateDescriptionVisibility();

        QLabel *m_titleLabel = nullptr;
        QLabel *m_descriptionLabel = nullptr;
        QWidget *m_field = nullptr;
        QCheckBox *m_checkBox = nullptr;
        SettingsRowPlacement m_placement = SettingsRowPlacement::Inline;
        QStringList m_searchNames;
        int m_inlineColumnWidth = 0;
        bool m_folded = false;
        bool m_showTopDivider = false;
        bool m_hovered = false;
    };
} // namespace GyanisScribe::Gui
