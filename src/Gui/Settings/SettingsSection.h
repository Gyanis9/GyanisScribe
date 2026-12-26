/**
 * @file SettingsSection.h
 * @brief 设置分组：标题、直属行、可选子节与筛选后的可见性
 */

#pragma once

#include "Gui/Settings/SettingsRow.h"

#include <QList>
#include <QString>
#include <QWidget>

class QLabel;
class QVBoxLayout;

namespace GyanisScribe::Gui
{
    /**
     * @brief 一组设置行，也可作为父组里的子节；不读取或保存任何设置值
     * @details 标题为次要色正文，标题下 12px 开始排直属行；子节沿用同一行列表但标题
     *          使用子节名。筛选只切换可见性，不重建行或字段。
     */
    class SettingsSection final : public QWidget
    {
        Q_OBJECT

    public:
        /**
         * @brief 创建分组
         * @param title 分组标题，使用当前界面语言
         * @param description 可选的整组说明
         * @param parent Qt 父对象
         */
        explicit SettingsSection(QString title, QString description = {}, QWidget *parent = nullptr);

        /** @return 标题原文。 */
        [[nodiscard]] QString title() const;
        /** @return 分组标题标签；筛选控制它与本组一起显隐。 */
        [[nodiscard]] QLabel *titleLabel() const;
        /**
         * @brief 把字段接到本组直属行末尾
         * @param title 项名
         * @param description 可选的可见说明
         * @param field 既有字段，所有权交给行
         * @param placement 默认字段在名称右侧
         * @param aliases 可选检索别名
         * @return 新行；其父对象是本分组
         */
        SettingsRow *addRow(const QString &title, const QString &description, QWidget *field,
                            SettingsRowPlacement placement = SettingsRowPlacement::Inline, QStringList aliases = {});
        /**
         * @brief 创建并登记一个子节，后续行由返回的分组管理
         * @param title 子节名，如快捷键动作族
         * @return 子节；按添加位置参与父组排序与筛选
         */
        SettingsSection *addSubsection(const QString &title);
        /**
         * @brief 取直属行
         * @param includeSubsections true 时按界面顺序展开所有后代行
         * @return 行指针列表，不转移所有权
         */
        [[nodiscard]] QList<SettingsRow *> rows(bool includeSubsections = false) const;
        /**
         * @brief 按行名或别名切换本组、子节与行的可见性
         * @param query 空查询恢复本组所有行；只显示名称命中，不搜说明和 tooltip
         * @param wholePage true 展示本组全部行，例如页名命中或空查询
         */
        void setSearchFilter(QStringView query, bool wholePage);

    signals:
        /** 新增行或子节可能改变同页短字段的公共右列宽。 */
        void preferredColumnsChanged();

    private:
        SettingsSection(QString title, QString description, bool subsection, QWidget *parent);
        void updateDividers();
        /** @brief 绘制分组卡片：浅色圆角底板与 1px 描边，标题留在卡片外。 */
        void paintEvent(QPaintEvent *event) override;

        QLabel *m_titleLabel = nullptr;
        QVBoxLayout *m_layout = nullptr;
        QVBoxLayout *m_entriesLayout = nullptr;
        QList<QWidget *> m_entries;
        bool m_subsection = false;
    };
} // namespace GyanisScribe::Gui
