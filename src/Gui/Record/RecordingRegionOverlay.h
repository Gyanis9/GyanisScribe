/**
 * @file RecordingRegionOverlay.h
 * @brief 录屏区域选择遮罩：整屏压暗、框出要录的那一块、底下一层实时取景
 * @author Gyanis
 * @date 2026-11-22
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Core/Capture/ScreenUtils.h"
#include "Core/Record/RecorderConfig.h"
#include "Core/Rewind/FrameChangeDetector.h"

#include <QImage>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QWidget>

class QTimer;

namespace GyanisScribe::Core
{
    class IScreenCaptureSource;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Platform
{
    class IPlatformIntegration;
} // namespace GyanisScribe::Platform

namespace GyanisScribe::Base
{
    struct CapturedImage;
} // namespace GyanisScribe::Base

namespace GyanisScribe::Gui
{

    /// 实时取景的刷新间隔，毫秒：与截图那边的实时取景同档，再快就只是白烧 CPU
    inline constexpr int kRegionPreviewIntervalMs = 33;

    /// 实时取景连续抓帧失败到这个次数就停表：屏幕锁住或捕获失效时，33ms 一跳只是白烧
    inline constexpr int kRegionPreviewFailureLimit = 3;

    /**
     * @brief 一块屏幕上的录屏区域选择遮罩
     * @details 一个实例只管一块屏：屏的原点与缩放因子在构造时交进来，之后所有换算都按那一块的读边走。
     *          它不认识设置也不认识录制器——只负责画面、鼠标与「选中了哪一块」，其余交给控制器接线。
     * @note 遮罩上刻意不放按钮：放上去就会盖住用户正想框住的东西。
     */
    class RecordingRegionOverlay final : public QWidget
    {
        Q_OBJECT

    public:
        /**
         * @brief 造一块遮罩
         * @param source 取帧源，用来铺底图与实时取景
         * @param integration 平台集成，用来把遮罩自己排除在捕获之外
         * @param screenName 这块屏的标识，取帧时原样传回去
         * @param screenGeometry 这块屏在桌面上的逻辑矩形，遮罩就摆在这里
         * @param devicePixelRatio 这块屏的缩放因子，底图按它换算物理像素
         * @param parent 父控件，通常为空（遮罩是顶层窗）
         */
        explicit RecordingRegionOverlay(const Core::IScreenCaptureSource &source,
                                        const Platform::IPlatformIntegration &integration,
                                        const QString                        &screenName,
                                        const QRect                          &screenGeometry,
                                        qreal                                 devicePixelRatio,
                                        QWidget                              *parent = nullptr);

        /**
         * @brief 换录制模式
         * @param mode 整屏 / 区域（窗口模式不走这块遮罩）
         * @details 切到整屏时保留已选的区域：用户临时看一眼整屏再切回来，不该得重框一遍。
         */
        void setMode(Core::RecordMode mode);

        /// 当前模式
        [[nodiscard]] Core::RecordMode mode() const noexcept;

        /**
         * @brief 交一块初始选区进来
         * @param region 屏幕内逻辑坐标的矩形，越界的部分被夹回遮罩里
         * @details 上次留下的选区可能一半在屏幕外，不夹的话录屏后端会拿到负坐标或越界宽高。
         */
        void setInitialRegion(const QRect &region);

        /// 选中的区域，遮罩内的逻辑坐标；整屏模式下仍返回上一次选中的那一块
        [[nodiscard]] QRect selectedRegion() const noexcept;

        /// 实时取景此刻在不在跑
        [[nodiscard]] bool isLivePreviewRunningForTesting() const noexcept;

        /// 立即走一次实时取景这一跳：用例不靠等 33ms，直接钉住计数与停表状态
        void refreshLivePreviewForTesting();

        /// 当前底图：用例拿它钉住「未变帧不替换、失败保留上一帧」
        [[nodiscard]] const QImage &backdropForTesting() const noexcept;

        /// 底图被新帧替换过几次：用例据此断言未变帧没有触发整窗重绘
        [[nodiscard]] quint64 adoptedFrameCountForTesting() const noexcept;

    signals:
        /// 选区变了（拖新块、拉把手、平移都会走这里）
        void regionChanged(const QRect &region);

        /// 用户按 Esc 取消这一轮
        void dismissed();

    protected:
        /**
         * @brief 铺底图、压暗选区以外的地方，再描选区框与尺寸读数
         * @details 重写 QWidget::paintEvent()：底图先整层贴回去，压暗层用裁剪挖洞而不是在洞里重画一遍；
         * 一张底图都没取到时整片压暗、不挖洞——洞里只会露出窗口底色，比压暗更难看。整屏模式只描边不压暗，
         * 因为那时没有「选区之外」可言。读数贴选区左下角外侧，贴到屏幕底或右边就翻边、夹回遮罩里。
         * @param event 绘制事件，本实现不看它的区域
         */
        void paintEvent(QPaintEvent *event) override;
        /**
         * @brief 按下左键：认把手就进拖动，否则起一块新的
         * @details 重写 QWidget::mousePressEvent()：非左键与整屏模式都原样交回基类——整屏模式下屏幕上没有框可看，
         * 拖拽改的是看不见的东西。按下点先夹回遮罩范围再记，免得拖出屏幕后收不回来。
         * @param event 鼠标事件，取按下位置与按键
         */
        void mousePressEvent(QMouseEvent *event) override;
        /**
         * @brief 拖动中：起新块或拉把手，没按住时只换光标
         * @details 重写 QWidget::mouseMoveEvent()：起新块时把当前点也夹回遮罩范围再归一化；拉把手按按下前的选区做增量，
         * 而不是逐帧累加，抖动就不会越积越大。两者都不成立时只按落点换光标，不改选区。整屏模式一律交回基类。
         * @param event 鼠标事件，取当前位置
         */
        void mouseMoveEvent(QMouseEvent *event) override;
        /**
         * @brief 松开左键：收起拖动状态
         * @details 重写 QWidget::mouseReleaseEvent()：选区在拖动过程中已经实时改好，这里只把起块与把手两个状态清掉；
         * 非左键交回基类。
         * @param event 鼠标事件，只认左键
         */
        void mouseReleaseEvent(QMouseEvent *event) override;
        /**
         * @brief 窗口失活时取消进行中的拖拽
         * @details 重写 QWidget::changeEvent()：失活收不到松手，不取消的话鼠标再路过也会接着改选区。
         * @param event 窗口事件，只认 WindowDeactivate
         */
        void changeEvent(QEvent *event) override;
        /**
         * @brief 键盘焦点离开时同样取消进行中的拖拽
         * @param event 焦点事件
         */
        void focusOutEvent(QFocusEvent *event) override;
        /**
         * @brief 只认 Esc：取消这一轮
         * @details 重写 QWidget::keyPressEvent()：不绑 Enter——录制器里有别的默认按钮，抢过去会误触开始录制；
         * 其余按键一律交回基类。
         * @param event 键盘事件，只认 Esc
         */
        void keyPressEvent(QKeyEvent *event) override;
        /**
         * @brief 首次显示时问一次能不能排除自己，能就开实时取景
         * @details 重写 QWidget::showEvent()：
         * 排除自己与取帧源支持非阻塞取帧这两条都成立才开定时器——排除不掉时底图里套着一个自己越看越糊，
         * 退化成阻塞抓屏则每 33ms 卡一次界面。这一问只做一次，之后显示不再重探；不能实时就退回一张静帧。
         * @param event 显示事件
         */
        void showEvent(QShowEvent *event) override;
        /**
         * @brief 藏起来就停掉取景定时器
         * @details 重写 QWidget::hideEvent()：藏起来还在抓帧纯属白花电；底图留着，再显示时接着用。
         * @param event 隐藏事件
         */
        void hideEvent(QHideEvent *event) override;

    private:
        /// 遮罩内部可用的坐标范围，右下角是闭区间，与共用几何函数的约定一致
        [[nodiscard]] QRect limit() const;

        /// 改选区：真变了才重画并报出去，逐帧移动不至于把同一块区域报几十遍
        void setRegion(const QRect &region);

        /// 清掉起块与拉把手状态，保留当前选区；失活、丢松手、无键移动共用这一处
        void cancelInterruptedDrag();

        /// 定时器每一跳：非阻塞取一帧，指纹相同就不重画；连续失败到上限就停表
        void refreshLivePreview();

        /// 把一帧收作底图，顺带按它的缩放因子标好，绘制时才能按逻辑坐标贴回原位
        void adoptBackdrop(const Base::CapturedImage &frame);

        /// 取一张静帧当底图：放弃实时取景时用，取不到就只剩压暗与边框
        void takeStaticBackdrop();

        const Core::IScreenCaptureSource     &m_source;            ///< 取帧源
        const Platform::IPlatformIntegration &m_integration;       ///< 平台集成
        QString                               m_screenName;        ///< 这块屏的标识
        qreal                                 m_devicePixelRatio;  ///< 这块屏的缩放因子

        Core::RecordMode m_mode = Core::RecordMode::Region;        ///< 当前模式
        QRect            m_region;                                 ///< 已选区域，遮罩内逻辑坐标
        QImage           m_backdrop;                               ///< 底图，空表示一张都没取到

        QTimer *m_timer = nullptr;                                 ///< 实时取景定时器，随本控件一起销毁

        bool m_previewProbed = false;                              ///< 排不排除得了自己这件事只问一次
        bool m_liveAllowed   = false;                              ///< 这一轮允许实时取景
        Core::FrameFingerprint m_lastFingerprint;                  ///< 上一张实时帧的指纹，用来跳过未变帧
        int  m_previewFailures = 0;                                ///< 连续抓帧失败次数，成功即清零
        quint64 m_adoptedFrameCount = 0;                           ///< 底图被替换的次数，只供用例计数

        bool                m_boxing = false;                      ///< 正在拖一块新的
        Core::SelectionGrip m_grip   = Core::SelectionGrip::None;  ///< 正在拖的是哪一处把手
        QPoint              m_anchor;                              ///< 框新块时按下那一点
        QPoint              m_dragFrom;                            ///< 拖把手/平移时按下那一点
        QRect               m_dragStartRegion;                     ///< 拖把手/平移开始前的那一块
    };

} // namespace GyanisScribe::Gui
