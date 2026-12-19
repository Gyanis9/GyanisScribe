/**
 * @file StageGpuPresenter.h
 * @brief 全屏阶段层的 GPU 窗呈现者：建窗、供帧、钉在 Qt 标注窗正下方
 * @author Gyanis
 * @date 2026-11-22
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QObject>

#ifdef Q_OS_WIN

#include <QPointer>
#include <QRect>

#include <memory>

#include "Platform/Windows/GpuStageWindow.h"

class QWidget;
class QEvent;

namespace GyanisScribe::Gui
{
    /**
     * @brief 全屏阶段层走 GPU 窗呈现，Qt 标注窗只留透明底与控件
     * @details B 拓扑：GPU 窗与标注窗都不设属主，二者各自置顶，本类用 SetWindowPos 把 GPU 窗
     *          压到标注窗正下方。Qt 窗 show/激活/改尺寸后 z 序会被系统重排，事件过滤器在
     *          QEvent::Show/WindowActivate/Resize 上重新压一次，避免 GPU 层盖住控件。
     *          帧矩形沿用 GpuStageFrame 的窗口内逻辑坐标，屏幕全局坐标的换算留给调用方。
     */
    class StageGpuPresenter final : public QObject
    {
    public:
        /**
         * @brief 构造一个还没接上任何窗口的呈现器
         * @param parent Qt 父对象
         * @details 这里什么都不建：GPU 窗要等 prepare 拿到屏幕几何与 dpr 才能定尺寸，
         *          提前建出来只会先按错误的 dpr 铺一层再撤掉。
         */
        explicit StageGpuPresenter(QObject *parent = nullptr);

        /**
         * @brief 析构前先撤掉 GPU 窗与 z 序重压
         * @details 重写 QObject 析构：release() 必须在成员析构之前走完——
         *          它要拆的是外部窗口与置顶关系，基类析构开始后再动就晚了。
         */
        ~StageGpuPresenter() override;

        StageGpuPresenter(const StageGpuPresenter &)            = delete;
        StageGpuPresenter &operator=(const StageGpuPresenter &) = delete;

        /**
         * @brief 建 GPU 窗并接管标注窗的 z 序与捕获排除
         * @param screenGeometry GPU 窗的全局逻辑矩形，通常就是捕获屏矩形
         * @param dpr 设备像素比
         * @param annotationWindow 叠在上面的 Qt 标注窗，本类不拥有，只在它身上装事件过滤器
         * @return GPU 窗建成返回 true；参数非法或设备/交换链创建失败返回 false
         * @details 捕获排除是尽力而为：系统不支持 WDA_EXCLUDEFROMCAPTURE 时照样建窗，只是不再截图。
         */
        [[nodiscard]] bool prepare(const QRect &screenGeometry, qreal dpr, QWidget &annotationWindow);

        /// 摘掉事件过滤器、隐藏并销毁 GPU 窗；析构与重复 prepare 都走这里
        void release();

        /// GPU 窗是否可用；prepare 失败或已 release 为 false
        [[nodiscard]] bool isActive() const noexcept;

        /// 原生句柄，仅供用例核对
        [[nodiscard]] HWND windowHandleForTesting() const noexcept;

        /// 生产路径是否成功把 GPU 窗排除出屏幕捕获；失败只降级展示，不拦建窗
        [[nodiscard]] bool captureExcludedForTesting() const noexcept;

        /// 透传 GPU 窗的上传计数：整张重建 / 子矩形更新 / 累计上传像素
        [[nodiscard]] quint64 annotationsFullUploadCountForTesting() const noexcept;
        [[nodiscard]] quint64 annotationsPartialUploadCountForTesting() const noexcept;
        [[nodiscard]] quint64 annotationsUploadedPixelsForTesting() const noexcept;

        /// 先让 GPU 窗露脸，再压到标注窗正下方；不可用或平台显示失败返回 false
        bool show();

        /// 隐藏 GPU 窗；不可用时返回 false
        bool hide();

        /**
         * @brief 把 GPU 窗压到 Qt 标注窗正下方（不移动、不激活、不改尺寸）
         * @details 不设属主：属主销毁会连带销毁 GPU 窗，而 Qt 窗的销毁时机不受本类控制。
         *          两个置顶窗相邻，SetWindowPos 的 insertAfter 就是「紧贴其上」。
         */
        void restackBelowAnnotation();

        /// 换上这一帧；GPU 窗不可用或上传失败返回 false
        bool updateFrame(const Platform::Windows::GpuStageFrame &frame);

    protected:
        /**
         * @brief 标注窗显示、激活或改尺寸后重新把 GPU 窗压到它下面
         * @param watched 事件接收者
         * @param event 事件
         * @return 恒为 false：本过滤器只观察，不吞事件
         * @details 重写 QObject::eventFilter()：Qt 在这三种时机都会重排置顶 z 序，
         *          压下去的那一层随之浮上来，所以每次都要补一次，而不是只在 show 时压。
         */
        bool eventFilter(QObject *watched, QEvent *event) override;

    private:
        std::unique_ptr<Platform::Windows::GpuStageWindow> m_gpu;              ///< 置顶的 GPU 层；没 prepare 前为空
        QPointer<QWidget>                                  m_annotationWindow; ///< 压在上面那一窗；用 QPointer 免得它先被销毁
        bool                                               m_restacking     = false; ///< 防事件过滤器与 restack 递归
        bool                                               m_captureExcluded = false; ///< WDA 是否设置成功；失败只是截屏里会带上这一层
    };
} // namespace GyanisScribe::Gui

#endif // Q_OS_WIN
