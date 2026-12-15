/**
 * @file RecordingToolbar.h
 * @brief 录屏浮动工具栏：模式、帧率、格式、倒计时、两路声音与光标高亮，外加开始与取消
 * @author Gyanis
 * @date 2026-11-22
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Core/Record/RecorderConfig.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QPushButton;
class QSpinBox;
class QToolButton;

namespace GyanisScribe::Gui
{
    class IconProvider;
} // namespace GyanisScribe::Gui

namespace GyanisScribe::Gui
{

    /**
     * @brief 工具栏上那几格的值
     * @details 与 Core::RecorderConfig 的那几格同名同义，只是不带落盘路径与比特率：
     *          工具栏只决定「这一轮怎么录」，其余仍以设置里的值为准。
     */
    struct RecordingToolbarOptions
    {
        Core::RecordMode   mode               = Core::RecordMode::Region;       ///< 录整屏还是录选区
        int                frameRate          = Core::kDefaultFrameRate;        ///< 目标帧率
        Core::OutputFormat format             = Core::OutputFormat::Mp4;        ///< 输出格式
        bool               microphoneEnabled  = true;                           ///< 是否录麦克风
        bool               systemSoundEnabled = true;                           ///< 是否录系统声音
        int                countdownSeconds   = Core::kDefaultCountdownSeconds; ///< 开始前倒数几秒
        bool               cursorHighlight    = false;                          ///< 是否高亮光标
    };

    /**
     * @brief 盖在选区遮罩上的那一条浮动工具栏
     * @details 工具栏自己不知道设置存在，也不碰录制器：它只持有用户在这一轮挑的值，
     *          把点不了的格子按原因灰掉，然后把「开始」「取消」「值变了」三件事发出去。
     *          定位与生命周期都归控制器，工具栏不自己搬自己。
     */
    class RecordingToolbar final : public QWidget
    {
        Q_OBJECT

    public:
        /**
         * @brief 按一套初值搭出工具栏
         * @param icons 图标供给器
         * @param initial 初值，通常来自设置里的那一套
         * @param microphoneConfigured 设置里选过麦克风设备
         * @param systemSoundConfigured 设置里选过系统声设备
         * @param parent 父控件，默认无
         * @details 初值照抄不动，置灰规则统一在 applyGating 里跑一遍：
         *          初值本身就是「GIF + 两个声音都打开」时，这一轮也得当场灰掉。
         */
        explicit RecordingToolbar(const Gui::IconProvider &icons, const RecordingToolbarOptions &initial, bool microphoneConfigured, bool systemSoundConfigured,
                                  QWidget *parent = nullptr);

        /**
         * @brief 当前挑的那一套值
         * @return 用户此刻在工具栏上看到的值
         * @details 读的是控件本身而不是缓存：置灰时帧率会被夹到 GIF 的上限，夹完的值才是真的值。
         */
        [[nodiscard]] RecordingToolbarOptions options() const;

        /**
         * @brief 用户真挑的帧率，跟 GIF 当下的上限无关
         * @return 夹取前用户挑的那一档；没被夹时就是缓存里的值
         * @details 回写设置的人要的是这一条：GIF 的 24 只是这一档能录多少，不是用户改了主意，
         *          存成长期偏好就会把 30 永久压成 24。建会话的人该读 `options()`（那边给的是能录的值）。
         */
        [[nodiscard]] int preferredFrameRate() const noexcept;

        /**
         * @brief 从外面整体换一套值
         * @param options 新的那一套
         * @details 换完要重跑置灰：从 MP4 换成 GIF 时，「两个声音点不动」必须当场生效，
         *          不能等用户再拨一次别的东西才想起来。
         */
        void setOptions(const RecordingToolbarOptions &options);

        /**
         * @brief 选区有没有得录
         * @param available Region 模式下当前是否已有可用选区
         * @details Region 模式且选区为空时禁用「开始」：按下它只会录出一整屏。
         */
        void setRegionAvailable(bool available);

        /**
         * @brief 工具栏上当前选中的那一档录制范围
         * @return 用户点的档；两个互斥按钮谁也没选中时退回最近一次的值
         * @details 遮罩要跟着这一档换行为：不换成整屏档，用户框选区时鼠标事件被直接交给
         *          QWidget，既框不出也开不了。
         */
        [[nodiscard]] Core::RecordMode currentMode() const;

        /// 换主题后按名字重取所有按钮与勾选项的图标（QIcon 是取色那一刻的快照）
        void refreshThemeIcons();

    signals:
        /// 用户按了开始
        void startRequested();

        /// 用户按了取消
        void cancelRequested();

        /// 用户改了工具栏上的任意一格
        void optionsChanged();

    protected:
        /**
         * @brief 画工具栏的连续曲率面板与边框
         * @details 重写 QWidget::paintEvent()：无边框工具窗的圆角来自这里，
         *          面板底的 surface 与 borderStrong 微边缘都由本控件自绘
         * @param event 绘制事件
         */
        void paintEvent(QPaintEvent *event) override;

    private:
        /// 把控件上的值写回 m_options；不发信号，给 setOptions 与改值槽共用
        [[nodiscard]] RecordingToolbarOptions optionsFromControls() const;

        /// 把 m_options 铺到控件上；每格都屏蔽信号，免得铺的过程被当成用户改动
        void applyOptionsToControls();

        /// 按三档原因决定哪几格点不动：GIF 不带声音、设备没配、选区还没有
        void applyGating();

        /// 当前格式：读下拉框的数据，解析不了就退回最近一次的值
        [[nodiscard]] Core::OutputFormat currentFormat() const;

        /// 任意一格改动后走这里：重跑置灰、刷新缓存、发 optionsChanged
        void onControlChanged();

        /// 用户亲手拨了帧率：这是最新意图，夹取时记下的旧值就此作废，不许以后再复活
        void onFrameRateEdited();

        const Gui::IconProvider &m_icons;                  ///< 图标供给器
        const bool               m_microphoneConfigured;   ///< 设置里有没有选过麦克风设备
        const bool               m_systemSoundConfigured;  ///< 设置里有没有选过系统声设备
        bool                     m_regionAvailable = true; ///< 当前有没有可用选区
        int                      m_frameRateIntent = 0;    ///< 被 GIF 夹掉之前用户挑的帧率；0 表示当前没夹
        RecordingToolbarOptions  m_options;                ///< 最近一次读回来的值

        QToolButton *m_regionButton     = nullptr; ///< 录选区
        QToolButton *m_fullScreenButton = nullptr; ///< 录整屏
        QSpinBox    *m_frameRate        = nullptr; ///< 帧率
        QComboBox   *m_format           = nullptr; ///< 输出格式
        QSpinBox    *m_countdown        = nullptr; ///< 倒计时秒数
        QCheckBox   *m_microphone       = nullptr; ///< 麦克风
        QCheckBox   *m_systemSound      = nullptr; ///< 系统声音
        QCheckBox   *m_cursorHighlight  = nullptr; ///< 光标高亮
        QPushButton *m_startButton      = nullptr; ///< 开始录制
        QPushButton *m_cancelButton     = nullptr; ///< 取消
    };

} // namespace GyanisScribe::Gui
