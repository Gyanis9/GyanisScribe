/**
 * @file SettingsBrowser.h
 * @brief 设置目录与真实页面的显示宿主，只拥有显示层状态
 * @author Gyanis
 * @date 2026-12-19
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QVariant>
#include <QWidget>

#include <functional>

class QIcon;
class QStackedWidget;
class QWidget;

namespace GyanisScribe::Gui
{
    class SettingsNavigation;
    class SettingsPage;
    class SettingsSearchEdit;

    /** @brief 左侧有名称搜索的分组目录，右侧是交入的真实页面与共享空态。 */
    class SettingsBrowser final : public QWidget
    {
        Q_OBJECT

    public:
        /** @param parent Qt 父对象 */
        explicit SettingsBrowser(QWidget *parent = nullptr);

        /** @brief 按目录顺序登记一个现有页面，不取得页面的所有权。 */
        void addPage(const QVariant &pageId, const QString &section, const QString &title, const QString &iconName, SettingsPage *page);
        /**
         * @brief 按目录顺序登记一个延迟构建的页面，首次打开或搜索时才调用 buildPage
         * @details 目录行与身份在登记时就位，构建后的页面留在栈里直到宿主销毁，不重复构建。
         */
        void addLazyPage(const QVariant &pageId, const QString &section, const QString &title, const QString &iconName,
                         std::function<SettingsPage *()> buildPage);
        /** @brief 打开可见页；同一身份不重复通知，已隐藏的页面不会成为当前页。 */
        void open(const QVariant &pageId);
        /** @brief 替换同一个页面的目录图标，不改变当前页面。 */
        void setPageIcon(const QVariant &pageId, const QIcon &icon);
        /** @brief 让搜索框获得焦点并全选查询文字，不改变页面。 */
        void focusSearch();
        /** @brief 只调整目录到紧凑宽度，不修改查询或页面。 */
        void setCompact(bool compact);
        /** @return 最近一个仍存在的可见页身份；无结果时保留离开前的身份。 */
        [[nodiscard]] QVariant currentPageId() const;
        /** @return 当前身份对应的真实页面；处于共享空态时仍返回该身份的原页。 */
        [[nodiscard]] SettingsPage *currentPage() const;
        /** @return 内部目录，供宿主接键盘快捷键及主题刷新。 */
        [[nodiscard]] SettingsNavigation *navigation() const;
        /** @return 搜索框；清晰数据不会改写它。 */
        [[nodiscard]] SettingsSearchEdit *searchEdit() const;

    signals:
        /** @brief 当前可见页的真实身份与上次 notified 的身份不同。 */
        void currentPageChanged(const QVariant &pageId);

    private:
        [[nodiscard]] qsizetype entryIndex(const QVariant &pageId) const;
        /** @brief 尚未构建的页面在这里按需构建并挂进栈；返回空则不选择。 */
        SettingsPage *ensurePage(qsizetype index);
        /** @brief 以单一入口应用选择与通知，搜索暂时隐藏当前页不通知。 */
        void applySelection(const QVariant &pageId, bool visible);
        /** @brief 持久更新目录可见集合，再按保持／最前／空态选择内容。 */
        void refreshSearch();
        /** @brief 清空查询并让搜索框保留键盘焦点。 */
        void clearQuery();

        QWidget *m_directory = nullptr; ///< 目录侧栏，surface 底由事件绘制。
        SettingsSearchEdit *m_search = nullptr; ///< 搜索框，未提交文字不自动干预。
        SettingsNavigation *m_navigation = nullptr; ///< 分组目录，只保存页面身份。
        QStackedWidget *m_stack = nullptr; ///< 只承载真实页面与一个共享空态。
        QWidget *m_emptyState = nullptr; ///< 不属于任何业务页的无结果面板。
        QList<QVariant> m_pageIds; ///< 按登记顺序排列的不透明页面身份。
        QList<SettingsPage *> m_pages; ///< 与身份一一对应的真实页面，随栈保活。
        QList<std::function<SettingsPage *()>> m_builders; ///< 延迟页面的构建器；已构建或直接登记的为空。
        QList<bool> m_matches; ///< 每页在最近一次查询中的名称命中状态。
        QVariant m_currentId; ///< 当前可见页的身份；无结果时仍是上次选中的身份。
        QVariant m_notifiedId; ///< 上次已通知宿主的身份，无结果时与当前身份分离。
        bool m_syncing = false; ///< 目录的程序性选择不回写成新的用户激活。
        bool m_compact = false; ///< 登记新页时沿用已选目录与页壳宽度档。
    };
} // namespace GyanisScribe::Gui
