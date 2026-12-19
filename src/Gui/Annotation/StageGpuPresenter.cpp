/**
 * @file StageGpuPresenter.cpp
 * @brief 全屏阶段层 GPU 窗的建窗、供帧与 z 序维持
 * @author Gyanis
 * @date 2026-11-22
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#include "Gui/Annotation/StageGpuPresenter.h"

#ifdef Q_OS_WIN

#include <QEvent>
#include <QWidget>

#include <cmath>

#include "Base/Logger.h"

namespace GyanisScribe::Gui
{
    StageGpuPresenter::StageGpuPresenter(QObject *parent) : QObject(parent)
    {
    }

    StageGpuPresenter::~StageGpuPresenter()
    {
        release();
    }

    bool StageGpuPresenter::prepare(const QRect &screenGeometry, const qreal dpr, QWidget &annotationWindow)
    {
        release();
        if (screenGeometry.isEmpty() || !std::isfinite(dpr) || dpr <= 0.0)
        {
            return false;
        }
        auto gpu = std::make_unique<Platform::Windows::GpuStageWindow>();
        if (!gpu->create(screenGeometry, dpr))
        {
            return false;
        }
        // 再截屏时别把自己的阶段层拍进去。系统不支持亲和性就只降级，不拦展示；
        // 成败都记下来：静默失败会让用户拿到带标注层的截图，还不明所以
        m_captureExcluded = gpu->excludeFromCapture();
        if (!m_captureExcluded)
        {
            Base::Logger::warning("GPU 阶段窗未能排除出屏幕捕获：系统不支持或设置失败，截屏可能带上标注层");
        }
        m_gpu              = std::move(gpu);
        m_annotationWindow = &annotationWindow;
        annotationWindow.installEventFilter(this);
        return true;
    }

    void StageGpuPresenter::release()
    {
        if (m_annotationWindow != nullptr)
        {
            m_annotationWindow->removeEventFilter(this);
            m_annotationWindow.clear();
        }
        if (m_gpu != nullptr)
        {
            static_cast<void>(m_gpu->hide());
            m_gpu->destroy();
            m_gpu.reset();
        }
        m_captureExcluded = false;
    }

    bool StageGpuPresenter::isActive() const noexcept
    {
        return m_gpu != nullptr && m_gpu->isAvailable();
    }

    HWND StageGpuPresenter::windowHandleForTesting() const noexcept
    {
        return m_gpu != nullptr ? m_gpu->handleForTesting() : nullptr;
    }

    bool StageGpuPresenter::captureExcludedForTesting() const noexcept
    {
        return m_captureExcluded;
    }

    bool StageGpuPresenter::show()
    {
        if (!isActive() || !m_gpu->show())
        {
            return false;
        }
        restackBelowAnnotation();
        return true;
    }

    bool StageGpuPresenter::hide()
    {
        return isActive() ? m_gpu->hide() : false;
    }

    void StageGpuPresenter::restackBelowAnnotation()
    {
        if (m_gpu == nullptr || m_annotationWindow == nullptr || m_restacking)
        {
            return;
        }
        // winId() 可能触发 Show 事件回到 eventFilter，先立递归闸
        m_restacking              = true;
        const HWND annotationHwnd = reinterpret_cast<HWND>(m_annotationWindow->winId());
        const HWND gpuHwnd        = m_gpu->handleForTesting();
        if (annotationHwnd != nullptr && gpuHwnd != nullptr)
        {
            // 不设属主：属主销毁会连带销毁 GPU 窗，而 Qt 窗的销毁时机不受这里控制。
            // 两扇窗都在置顶带里，insertAfter 标注窗就是「紧贴其下」
            static_cast<void>(SetWindowPos(gpuHwnd, annotationHwnd, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE));
        }
        m_restacking = false;
    }

    bool StageGpuPresenter::updateFrame(const Platform::Windows::GpuStageFrame &frame)
    {
        return isActive() ? m_gpu->setFrame(frame) : false;
    }

    quint64 StageGpuPresenter::annotationsFullUploadCountForTesting() const noexcept
    {
        return m_gpu != nullptr ? m_gpu->annotationsFullUploadCountForTesting() : 0;
    }

    quint64 StageGpuPresenter::annotationsPartialUploadCountForTesting() const noexcept
    {
        return m_gpu != nullptr ? m_gpu->annotationsPartialUploadCountForTesting() : 0;
    }

    quint64 StageGpuPresenter::annotationsUploadedPixelsForTesting() const noexcept
    {
        return m_gpu != nullptr ? m_gpu->annotationsUploadedPixelsForTesting() : 0;
    }

    bool StageGpuPresenter::eventFilter(QObject *watched, QEvent *event)
    {
        // show/激活/改尺寸后系统都会重排置顶 z 序，这三处重新压回标注窗下面
        if (m_gpu != nullptr && watched == m_annotationWindow && (event->type() == QEvent::Show || event->type() == QEvent::WindowActivate || event->type() == QEvent::Resize))
        {
            restackBelowAnnotation();
        }
        return QObject::eventFilter(watched, event);
    }
} // namespace GyanisScribe::Gui

#endif // Q_OS_WIN
