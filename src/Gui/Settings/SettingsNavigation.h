/**
 * @file SettingsNavigation.h
 * @brief 设置目录的分组列表与不透明页面身份
 * @author Gyanis
 * @date 2026-12-19
 * @version 0.1.0
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Gui/Controls/ListWidget.h"

#include <QIcon>
#include <QList>
#include <QVariant>

class QListWidgetItem;

namespace GyanisScribe::Gui
{
    /**
     * @brief 按分区组织的设置目录
     * @details 只持有列表项与页面标识，不创建页面也不读取配置。分区标题读作分组标题，
     *          不可被选中或键盘聚焦，但可点击切换展开/折叠；页面标识由调用方提供，不依赖行号。
     *          目录由自绘委托显示父级与子项各自的悬停、按下与选中态，并沿用公共的键盘焦点环。
     */
    class SettingsNavigation final : public ListWidget
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造空的设置目录
         * @param parent Qt 父对象
         */
        explicit SettingsNavigation(QWidget *parent = nullptr);

        /**
         * @brief 登记一个页面并按首次出现的分区顺序归组
         * @param pageId 不透明页面身份；重复身份不再登记
         * @param section 分区标题
         * @param label 页面显示名
         * @param iconName 图标资源名；空名不显示装饰
         * @note 页面插在本分区最后一个页面之后，分组之间没有空页项
         */
        void addEntry(const QVariant &pageId, const QString &section, const QString &label, const QString &iconName = QString{});

        /// 当前目录页面的身份；没有选中页时返回无效 QVariant
        [[nodiscard]] QVariant currentPageId() const;

        /**
         * @brief 按页面身份选中目录项
         * @param pageId 页面身份
         * @return 找到且显示时返回 true；该操作不发送 userActivated
         */
        [[nodiscard]] bool selectPage(const QVariant &pageId);

        /// 按目录显示顺序返回全部可见页面身份
        [[nodiscard]] QList<QVariant> visiblePageIds() const;

        /**
         * @brief 显示或隐藏页面及其空分区
         * @param pageId 页面身份
         * @param visible true 显示，false 隐藏
         * @note 隐藏当前页会清空目录选择，但不发送 userActivated；恢复显示也不自动选中
         */
        void setEntryVisible(const QVariant &pageId, bool visible);

        /**
         * @brief 替换指定页面的装饰图标
         * @param pageId 页面身份
         * @param icon 新图标
         */
        void setEntryIcon(const QVariant &pageId, const QIcon &icon);

        /**
         * @brief 切换目录宽度档
         * @param compact true 为 176px，false 为 224px
         */
        void setCompact(bool compact);

        /**
         * @brief 查询分组当前是否展开
         * @param section 分组标题
         * @return 未登记的分组按展开处理
         * @note 当前页所在分组始终保持展开，只有其它多页分组可被用户折叠
         */
        [[nodiscard]] bool isSectionExpanded(const QString &section) const;

    signals:
        /**
         * @brief 用户选择了一个与当前不同的页面
         * @param pageId 新页面身份
         * @note 程序调用 selectPage 与重复选择当前页不发送此信号
         */
        void userActivated(const QVariant &pageId);

    protected:
        /**
         * @brief 在目录自己的绘制事件里铺平铺底
         * @param event 事件
         * @return 与基类同解
         * @details 重写 ListWidget::event()：目录使用整块 surface，不用基类的圆角面板底
         */
        bool event(QEvent *event) override;

        /**
         * @brief 按当前宽度重新排列目录项
         * @param event 尺寸变化事件
         * @details 重写 ListWidget::resizeEvent()：紧宽档与字体变化后刷新视口与行宽
         */
        void resizeEvent(QResizeEvent *event) override;

        /**
         * @brief 记录左键按下的页面
         * @param event 鼠标事件
         * @details 重写 QListWidget::mousePressEvent()：先标记按下态，再把选择交给基类
         */
        void mousePressEvent(QMouseEvent *event) override;

        /**
         * @brief 释放按下态
         * @param event 鼠标事件
         * @details 重写 QListWidget::mouseReleaseEvent()：先清标记，再交基类完成点击
         */
        void mouseReleaseEvent(QMouseEvent *event) override;

        /**
         * @brief 失焦时清掉按下态
         * @param event 焦点事件
         * @details 重写 ListWidget::focusOutEvent()：不让按住态的底色残留到其他窗口激活之后
         */
        void focusOutEvent(QFocusEvent *event) override;

        /**
         * @brief 字体变化时重算页面与标题字体
         * @param event 变化事件
         * @details 重写 ListWidget::changeEvent()：放大字重排行高并更新视口
         */
        void changeEvent(QEvent *event) override;

        /**
         * @brief 离开视口时复位按下态
         * @param watched 被观察对象
         * @param event 事件
         * @return 与基类同解
         * @details 重写 ListWidget::eventFilter()：只处理视口的 Leave，其他事件交回基类
         */
        bool eventFilter(QObject *watched, QEvent *event) override;

    private:
        struct Entry
        {
            QVariant         id;   ///< 页面不透明身份
            QListWidgetItem *item = nullptr; ///< 对应的列表项
        };

        struct Section
        {
            QString                 name;   ///< 分区标题
            QListWidgetItem        *header = nullptr; ///< 不可选的标题行：点击切换展开/折叠
            QList<QListWidgetItem *> pages; ///< 按登记顺序的页面行
            bool                    collapsed = false; ///< 用户折叠状态；当前页所在分组会被强制展开
        };

        void onCurrentItemChanged(QListWidgetItem *current);
        /**
         * @brief 按可见页面更新分区标题
         * @note 单页分组的标题与页面同名时隐藏标题，避免目录连续出现两次同名；
         *       标题项仍保留，其他页面可见后重新出现
         */
        void updateSectionHeaders();
        void applyEntryFonts();
        void toggleSection(QListWidgetItem *header);
        void clearPressed();
        [[nodiscard]] QListWidgetItem *findEntryItem(const QVariant &pageId) const;
        [[nodiscard]] Section *findSection(const QString &name);
        [[nodiscard]] const Section *findSection(const QString &name) const;

        QList<Entry>   m_entries;   ///< 全部已登记页面，按登记顺序
        QList<Section> m_sections;  ///< 分区，按首次出现顺序
        QVariant       m_currentId; ///< 当前选择对应的页面身份
        QVariant       m_pressedId; ///< 左键按住中的页面身份
        QListWidgetItem *m_pressedItem = nullptr; ///< 左键按住中的行（父级标题也记录按下态）
        bool           m_updating = false; ///< 程序重入选择时屏蔽用户信号
        bool           m_compact  = false; ///< 当前是否为紧宽档
    };
} // namespace GyanisScribe::Gui
