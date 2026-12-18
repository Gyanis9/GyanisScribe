/**
 * @file SettingsPage.h
 * @brief 设置页的公共外壳：固定页头、限宽列与独立纵向滚动正文
 * @author Gyanis
 * @date 2026-12-19
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QList>
#include <QStringView>
#include <QWidget>

class QSpacerItem;

class QLabel;
class QScrollArea;
namespace GyanisScribe::Gui
{
    class SettingsSection;
}
class QHBoxLayout;
class QVBoxLayout;

namespace GyanisScribe::Gui
{
    /// 页头与正文共用的最大列宽；宽窗左对齐，多出的空间留在右侧。
    inline constexpr int kSettingsPageMaxContentWidth = 820;
    /// 宽档目录宽度。
    inline constexpr int kSettingsNavWidthWide = 224;
    /// 紧凑档（窗宽小于 1040）目录宽度。
    inline constexpr int kSettingsNavWidthCompact = 176;
    /// 宽档页壳两侧留白。
    inline constexpr int kSettingsBodyInsetWide = 32;
    /// 紧凑档页壳两侧留白。
    inline constexpr int kSettingsBodyInsetCompact = 24;

    /**
     * @brief 一页的固定页头与独立滚动正文，不持有或创建业务控件
     * @details 标题用页标题角色，说明用正文角色与 pageHint 语义色；两者与正文共用一条
     *          左对齐的最大 820px 列。只把说明接到标题的描述槽上，标题与说明的文本起点
     *          各留 16px，与后续设置行的网格对齐。滚动条走全应用同一份自绘实现。
     */
    class SettingsPage final : public QWidget
    {
        Q_OBJECT

    public:
        /**
         * @brief 创建页壳
         * @param title 本页标题，由调用方提供当前界面语言的文字
         * @param intro 本页说明；保留业务含义，按可用宽自然折行
         * @param parent Qt 父对象
         */
        explicit SettingsPage(const QString &title, const QString &intro, QWidget *parent = nullptr);

        /**
         * @brief 切换侧栏紧凑档对应的左右留白
         * @param compact true 用 24px，false 用 32px；只调整现有布局，不重建页头或滚动区
         */
        void setCompact(bool compact);

        /**
         * @brief 在正文末尾新增一组按名排列的设置行
         * @param title 分组标题，使用当前界面语言
         * @param description 可选的整组说明
         * @return 新分组；其父对象是本页，所有权归页壳
         */
        SettingsSection *addSection(const QString &title, const QString &description = {});
        /** @return 按界面顺序排列的设置分组，不包含快捷键族等子节。 */
        [[nodiscard]] QList<SettingsSection *> sections() const;

        /**
         * @brief 按可见设置名筛选标准行；不触碰页面内的业务控件或值
         * @param query 搜索框原文，去除首尾空白后匹配页名或行名
         * @return 空查询、页名命中或任一行名命中时为 true；不包含特殊页内部的筛选
         */
        [[nodiscard]] bool applySearchFilter(QStringView query);

        /**
         * @brief 把业务控件接到可滚动正文的末尾
         * @param widget 控件；所有权交给正文列，可重复添加
         */
        void addBodyWidget(QWidget *widget);

        /** @return 本页唯一的标题标签。 */
        [[nodiscard]] QLabel *titleLabel() const;
        /** @return 本页唯一的说明标签。 */
        [[nodiscard]] QLabel *introLabel() const;
        /** @return 承载正文的滚动区；页头在其外。 */
        [[nodiscard]] QScrollArea *scrollArea() const;
        /** @return 正文列容器，调用方不要把业务控件直接挂到页壳上。 */
        [[nodiscard]] QWidget *contentWidget() const;

    private:
        QLabel *m_title = nullptr; ///< 固定在正文外的页标题。
        QLabel *m_intro = nullptr; ///< 标题下方的说明，可折行。
        QWidget *m_header = nullptr; ///< 页头外容器，统一上下留白。
        QScrollArea *m_scroll = nullptr; ///< 正文视口；滚动只作用于其中的内容。
        QWidget *m_content = nullptr; ///< 可滚动正文列，设置组与特殊视图挂在这里。
        QHBoxLayout *m_headerOuter = nullptr; ///< 页头外布局：切档时只改左右边距。
        QHBoxLayout *m_scrollOuter = nullptr; ///< 滚动区外布局：与页头同步留白。
        QVBoxLayout *m_contentBody = nullptr; ///< 正文内的纵向排列，末尾由弹性空白补齐短页。
        QList<SettingsSection *> m_sections; ///< 按添加顺序排列的标准分组。
        int m_nextColumnWidth = 0; ///< 同页短字段公共右列的最大内容宽。
    };
} // namespace GyanisScribe::Gui
