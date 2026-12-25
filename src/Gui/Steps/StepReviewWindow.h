/**
 * @file StepReviewWindow.h
 * @brief 停止录制后的步骤审核窗：改说明、补步、调序、导出与放弃
 * @author Gyanis
 * @date 2026-11-11
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Types.h"
#include "Core/Steps/StepTypes.h"

#include <QDialog>
#include <QDateTime>
#include <QFuture>
#include <QFutureWatcher>
#include <QHash>
#include <QIcon>
#include <QImage>
#include <QString>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <vector>

class QCloseEvent;
class QLabel;
class QLineEdit;
class QListWidget;

namespace GyanisScribe::Core
{
    class ISettingsStore;
    class StepSession;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Gui
{
    class Button;

    /**
     * @brief 按截图目录设置与导出时刻拼出默认导出路径
     * @param settings 配置存储，截图目录读它的 Paths/Screenshot
     * @param moment 导出时刻，决定文件名里的日期与时刻
     * @param extension 扩展名，不带点，例如 html、pdf
     * @return 截图目录下形如 GyanisScribe_教程_20261111_123456.pdf 的路径；重名时已在扩展名前去重
     * @details 设置里没填目录时回落到用户图片目录下的 GyanisScribe；文件名模板与截图保存共用一份规则。
     */
    [[nodiscard]] std::filesystem::path suggestedStepExportPath(Core::ISettingsStore &settings, const QDateTime &moment, const QString &extension);

    /**
     * @brief 步骤审核窗
     * @details 左侧列出带最终序号的缩略图，右侧编辑当前一步的说明。
     *          补步走构造时注入的抓屏回调，成功后才追加到会话；导出与放弃都不写历史、
     *          不跑外部命令。文件对话框只出现在导出按钮的槽里，确认框只出现在放弃与关闭路径，
     *          其余公开方法可以直接由协调器与用例调用。
     */
    class StepReviewWindow : public QDialog
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造审核窗
         * @param session 本次会话，步骤表与临时截图都从这里读写
         * @param settings 配置存储，默认导出目录读截图目录设置
         * @param captureForManualStep 补一步时调用一次的抓屏回调，返回整屏图或失败原因
         * @param parent 父窗口，可空
         */
        StepReviewWindow(Core::StepSession &session, Core::ISettingsStore &settings, std::function<Base::Expected<QImage>()> captureForManualStep, QWidget *parent = nullptr);

        /**
         * @brief 析构审核窗
         */
        ~StepReviewWindow() override;

        /**
         * @brief 按会话当前步骤增量同步列表并恢复选中项
         * @details 录制方在停止后调用；按缩略图身份与录制字段复用列表行和图标，只给新增步骤构建图标，
         *          行文本里的显示序号随删除或调序更新，已不存在步骤的图标缓存同步淘汰。
         */
        void refresh();

        /**
         * @brief 在后台导出单文件 HTML 教程，立即返回
         * @param filePath 目标文件
         * @details 在 GUI 线程只提交尚未落库的说明编辑并快照步骤值，立即返回；读截图、画点击标记、
         *          内嵌编码与写盘都在后台线程执行，界面事件循环不被读盘或标注阻塞。导出期间步骤的
         *          删除、调序、补步与说明编辑都被禁用，成功提示始终对应当前步骤集合。完成时状态行写
         *          已导出路径；失败时状态行写失败原因且旧目标保持不变。已有导出进行中时忽略本次调用，
         *          不会出现两个导出同时运行或同时写文件。本地导出不可取消，放弃或析构会等它安全结束。
         */
        void exportHtml(const std::filesystem::path &filePath);

        /**
         * @brief 在后台导出 PDF 教程，立即返回
         * @param filePath 目标文件
         * @details 与 exportHtml 相同，GUI 线程只提交编辑并快照步骤值，读截图、画点击标记、排版打印
         *          与原子写盘全在后台线程执行，立即返回。导出期间编辑动作禁用；完成时状态行写已导出
         *          路径；失败时状态行写失败原因且旧目标保持不变。已有导出进行中时忽略本次调用。
         */
        void exportPdf(const std::filesystem::path &filePath);

        /**
         * @brief 取状态行当前文字
         * @return 最近一次操作的结果或错误原因
         */
        [[nodiscard]] QString statusText() const;

        /**
         * @brief 走抓屏回调补一步，等同于点「补充一步」
         */
        void addManualStepForTesting();

        /**
         * @brief 跳过确认直接清理并关闭，等同于在确认框里选「是」
         */
        void discardWithoutConfirmationForTesting();

        /**
         * @brief 注入放弃确认回调
         * @param confirmation 收到当前步骤数，返回是否真的放弃；传空函数恢复默认的原生确认框
         * @details 默认走 Gui::MessageDialog 的自绘确认框；用例可以换成自己的判定，免去在测试里驱动模态弹窗。
         */
        void setDiscardConfirmation(std::function<bool(int)> confirmation);

        /**
         * @brief 取本窗口构建缩略图图标的累计次数
         * @return 实际做 scaledToWidth + QPixmap + QIcon 的次数；命中缓存的刷新不增加
         */
        [[nodiscard]] int iconBuildCountForTesting() const noexcept;

        /**
         * @brief 取当前仍有效的缩略图图标缓存条目数
         * @return 与现存步骤缩略图身份对应的缓存条目数
         */
        [[nodiscard]] int iconCacheSizeForTesting() const noexcept;

        /**
         * @brief 是否有后台导出正在进行（或已完成但结果尚未送回 GUI）
         */
        [[nodiscard]] bool isExportingForTesting() const noexcept;

        /**
         * @brief 等当前后台导出结束，并在调用线程同步结算结果、状态行与按钮状态
         * @details 供用例与协调器等待后台导出完成；没有进行中的导出时直接返回。
         *          必须在 GUI 线程调用；本地导出不可取消，等待时间取决于读盘、标注、排版、编码与写盘。
         */
        void waitForExportForTesting();

        /**
         * @brief 取最近一次已结算导出的结果
         * @return 成功返回空载荷，失败返回原错误；新导出开始时清空，被放弃或析构打断的导出不结算
         */
        [[nodiscard]] std::optional<Base::Expected<void>> lastExportResultForTesting() const;

        /**
         * @brief 注入后台导出 worker 开头的钩子，仅供用例制造确定性阻塞或异常
         * @param hook 在自己的 worker 线程、真正写文件前调用；传空函数清除注入
         */
        void setExportWorkerHookForTesting(std::function<void()> hook);

        /**
         * @brief 注入后台导出每步准备截图前的钩子，仅供用例确认读盘与标注不在 GUI 线程并制造阻塞
         * @param hook 在自己的 worker 线程内，每步读截图、画标记之前调用，参数为该步在快照中的下标（从 0 起）；
         *             传空函数清除注入
         */
        void setExportPrepareHookForTesting(std::function<void(std::size_t)> hook);

        /**
         * @brief 注入后台导出提交前的钩子，仅供用例模拟启动异常并验证完整回滚
         * @param hook 在 GUI 线程、本次导出的临时状态已建立且 worker 尚未入队前调用；抛异常则本次导出不启动、
         *             该临时状态回滚，由调用方记录失败原因并恢复按钮，随后可再次导出；传空函数清除注入
         */
        void setExportLaunchHookForTesting(std::function<void()> hook);

        /**
         * @brief 注入 worker 已启动、完成通知尚未回接时的钩子，仅供用例模拟回接异常
         * @param hook 在 GUI 线程、任务所有权已由本窗口持有且 worker 可能已运行时调用；抛异常时
         *             保留原任务并等它在 GUI 线程安全结算，不放行第二个写者；传空函数清除注入
         */
        void setExportAttachHookForTesting(std::function<void()> hook);

    signals:
        /**
         * @brief 会话已清理、窗口即将关闭
         */
        void discardConfirmed();

    protected:
        /**
         * @brief 关闭窗口前走放弃确认
         * @param event 关闭事件
         * @details 确认后清理临时目录并发 discardConfirmed，再关窗；拒绝时保留窗口与步骤。
         */
        void closeEvent(QCloseEvent *event) override;

        /**
         * @brief Esc 与「放弃记录」同一条确认路径
         */
        void reject() override;

    private:
        Q_DISABLE_COPY(StepReviewWindow)

        /// 搭出列表、说明编辑与按钮
        void buildUi();
        /// 当前选中项的数组下标；没有选中时为空
        [[nodiscard]] std::optional<std::size_t> selectedIndex() const;
        /// 把选中项的说明灌进编辑框
        void loadSelectedDescription();
        /// 按步骤数与选中位置更新按钮可用状态
        void updateActions();
        /// 把编辑框内容写回当前步骤
        void applyDescription();
        /// 删除当前步骤
        void deleteSelected();
        /// 把当前步骤移动 offset 位，负数为上移
        void moveSelected(int offset);
        /// 抓屏并追加一步手动记录
        void addManualStep();
        /// 弹文件对话框并导出 HTML
        void chooseAndExportHtml();
        /// 弹文件对话框并导出 PDF
        void chooseAndExportPdf();
        /// 放弃前向用户确认；没有可放弃的内容时直接放行
        [[nodiscard]] bool confirmDiscard();
        /// 清理会话、发信号并关闭
        void discardNow();
        /// 设状态行文字
        void setStatus(const QString &text, bool error);
        /// 导出格式
        enum class ExportKind
        {
            Html,
            Pdf,
        };
        /// 开始后台导出；调用前已按值快照步骤，读图、标注与写盘都在 worker 内完成
        void startExport(ExportKind kind,
                         const std::filesystem::path &filePath,
                         std::vector<Core::RecordedStep> steps,
                         const QDateTime &generatedAt);
        /// 后台导出结束时在 GUI 线程从窗口持有的 future 读取并结算结果、状态与按钮
        void handleExportFinished();
        /// 当前任务已完成时原子地收尾：先释放活动标记和任务所有权，再安全取出结果交给 settleExport
        void finishExport();
        /// 结算一次导出结果：按值收下结果后更新状态行与按钮
        void settleExport(Base::Expected<void> result);
        /// 断开回接并等窗口持有的原任务结束；不依赖通知回接成功，本地导出不可取消
        void waitForRunningExport();

        Core::StepSession                      &m_session;              ///< 本次记录的会话
        Core::ISettingsStore                   &m_settings;             ///< 配置存储，默认导出目录走它
        std::function<Base::Expected<QImage>()> m_captureForManualStep; ///< 补一步用的抓屏回调
        std::function<bool(int)>                m_confirmDiscard;       ///< 放弃确认；空表示用默认的确认框

        std::optional<std::size_t> m_editIndex; ///< 开始编辑说明时所在的行；写回时以它为准，选中项换了也不改投

        QHash<QString, QIcon> m_icons;           ///< 缩略图身份到列表图标的缓存，失效条目在 refresh 淘汰
        int                   m_iconBuildCount = 0; ///< 构建缩略图图标的累计次数，只增不减

        QFutureWatcher<Base::Expected<void>> m_exportWatcher; ///< 后台导出的完成通知
        bool                                  m_exporting = false; ///< 是否有导出在后台运行或等待结算
        std::optional<QFuture<Base::Expected<void>>> m_exportFuture; ///< 已启动导出的任务所有权与权威结果；直到结算前始终保留
        ExportKind                            m_exportKind = ExportKind::Html; ///< 当前导出格式
        std::filesystem::path                 m_exportPath; ///< 当前导出目标，用于完成提示
        std::optional<Base::Expected<void>>   m_lastExportResult; ///< 最近一次已结算的导出结果
        std::function<void()>                 m_exportWorkerHookForTesting; ///< 用例注入的 worker 开头钩子
        std::function<void(std::size_t)>      m_exportPrepareHookForTesting; ///< 用例注入的每步读图标注前钩子
        std::function<void()>                 m_exportLaunchHookForTesting; ///< 用例注入的入队前异常钩子
        std::function<void()>                 m_exportAttachHookForTesting; ///< 用例注入的入队后回接前异常钩子

        QListWidget *m_list        = nullptr; ///< 左侧步骤列表
        QLineEdit   *m_description = nullptr; ///< 当前步骤说明
        Button      *m_addManual   = nullptr; ///< 补充一步
        Button      *m_delete      = nullptr; ///< 删除当前步骤
        Button      *m_moveUp      = nullptr; ///< 当前步骤上移
        Button      *m_moveDown    = nullptr; ///< 当前步骤下移
        Button      *m_exportHtml  = nullptr; ///< 导出 HTML
        Button      *m_exportPdf   = nullptr; ///< 导出 PDF
        Button      *m_discard     = nullptr; ///< 放弃整次记录
        QLabel      *m_status      = nullptr; ///< 状态行
    };

} // namespace GyanisScribe::Gui
