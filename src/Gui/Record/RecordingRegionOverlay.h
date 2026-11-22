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

        /// 停掉实时取景。给用例一个确定的落点：取景只该在允许的时候跑
        void stopLivePreviewForTesting();

        /// 实时取景此刻在不在跑
        [[nodiscard]] bool isLivePreviewRunningForTesting() const noexcept;

    signals:
        /// 选区变了（拖新块、拉把手、平移都会走这里）
        void regionChanged(const QRect &region);

        /// 用户按 Esc 取消这一轮
        void dismissed();

    protected:
        void paintEvent(QPaintEvent *event) override;
        void mousePressEvent(QMouseEvent *event) override;
        void mouseMoveEvent(QMouseEvent *event) override;
        void mouseReleaseEvent(QMouseEvent *event) override;
        void keyPressEvent(QKeyEvent *event) override;
        void showEvent(QShowEvent *event) override;
        void hideEvent(QHideEvent *event) override;

    private:
        /// 遮罩内部可用的坐标范围，右下角是闭区间，与共用几何函数的约定一致
        [[nodiscard]] QRect limit() const;

        /// 改选区：真变了才重画并报出去，逐帧移动不至于把同一块区域报几十遍
        void setRegion(const QRect &region);

        /// 定时器每一跳：非阻塞取一帧换底图；取不到就留着上一张，不因此退避也不计数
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

        bool                m_boxing = false;                      ///< 正在拖一块新的
        Core::SelectionGrip m_grip   = Core::SelectionGrip::None;  ///< 正在拖的是哪一处把手
        QPoint              m_anchor;                              ///< 框新块时按下那一点
        QPoint              m_dragFrom;                            ///< 拖把手/平移时按下那一点
        QRect               m_dragStartRegion;                     ///< 拖把手/平移开始前的那一块
    };

} // namespace GyanisScribe::Gui
