#include "Gui/Annotation/StageBorderWindow.h"

#include "Gui/Annotation/StageFrameRenderer.h"

#ifdef Q_OS_WIN
#include "Platform/Windows/LayeredBorderWindow.h"
#endif

#include <QImage>
#include <QPoint>
#include <QSize>

namespace GyanisScribe::Gui
{
    QRect stageBorderPhysicalRect(const QRect &globalSelection, const QRect &screenRectLogical, const qreal dpr, const int outset)
    {
        const QRect outsetLogical{globalSelection.topLeft() - QPoint{outset, outset},
                                  globalSelection.size() + QSize{outset * 2, outset * 2}};
        const QRect local = outsetLogical.translated(-screenRectLogical.topLeft());
        return QRect{qRound(static_cast<qreal>(local.x()) * dpr),
                     qRound(static_cast<qreal>(local.y()) * dpr),
                     qRound(static_cast<qreal>(local.width()) * dpr),
                     qRound(static_cast<qreal>(local.height()) * dpr)};
    }

    struct StageBorderWindow::Impl
    {
        quintptr ownerWindow = 0;
        QRect    screenRectLogical;
        qreal    dpr         = 1.0;
        QRect    selection;
        bool     gripsVisible = false;
        bool     visible      = false;

        /// 运行时失败后整轮不再重试：上层改走子控件覆盖层
        bool failed = false;

        /// 最近一次成功上屏的内容由这三样唯一决定：物理尺寸、dpr、抓点可见性
        bool  hasContent           = false;
        QSize renderedPhysicalSize;
        qreal renderedDpr          = 0.0;
        bool  renderedGripsVisible = false;

#ifdef Q_OS_WIN
        std::unique_ptr<Platform::Windows::LayeredBorderWindow> native;
#endif

        /// 收掉原生窗并标成本轮不可用：失败后不重试，免得每帧拖动都往系统里撞一次
        void fail() noexcept
        {
            failed  = true;
            visible = false;
#ifdef Q_OS_WIN
            if (native != nullptr)
            {
                native->hide();
            }
#endif
        }
    };

    StageBorderWindow::StageBorderWindow(const quintptr ownerWindow) : m_impl{std::make_unique<Impl>()}
    {
        m_impl->ownerWindow = ownerWindow;
#ifdef Q_OS_WIN
        m_impl->native = std::make_unique<Platform::Windows::LayeredBorderWindow>(ownerWindow);
#endif
    }

    StageBorderWindow::~StageBorderWindow() = default;

    bool StageBorderWindow::isAvailable() const noexcept
    {
#ifdef Q_OS_WIN
        return m_impl != nullptr && !m_impl->failed && m_impl->native != nullptr && m_impl->native->isValid();
#else
        return false;
#endif
    }

    bool StageBorderWindow::isVisible() const noexcept
    {
        return m_impl != nullptr && m_impl->visible;
    }

    quintptr StageBorderWindow::handleForTesting() const noexcept
    {
#ifdef Q_OS_WIN
        return m_impl != nullptr && m_impl->native != nullptr ? m_impl->native->handleForTesting() : 0;
#else
        return 0;
#endif
    }

    QRect StageBorderWindow::selectionForTesting() const
    {
        return m_impl != nullptr ? m_impl->selection : QRect{};
    }

    void StageBorderWindow::configure(const QRect &screenRectLogical, const qreal dpr)
    {
        m_impl->screenRectLogical = screenRectLogical;
        m_impl->dpr               = dpr;
    }

    bool StageBorderWindow::setSelection(const QRect &globalSelection, const bool gripsVisible)
    {
        m_impl->selection    = globalSelection;
        m_impl->gripsVisible = gripsVisible;
        if (!isAvailable())
        {
            return false;
        }
        if (globalSelection.isEmpty())
        {
            hide();
            return true;
        }

        const QRect physicalRect = stageBorderPhysicalRect(globalSelection, m_impl->screenRectLogical, m_impl->dpr, kStageFrameOutset);
        const bool  repaint      = !m_impl->hasContent
                            || physicalRect.size() != m_impl->renderedPhysicalSize
                            || m_impl->dpr != m_impl->renderedDpr
                            || m_impl->gripsVisible != m_impl->renderedGripsVisible;
        if (!repaint)
        {
            if (!m_impl->native->moveTo(physicalRect))
            {
                m_impl->fail();
                return false;
            }
            return true;
        }

        const QSize  logicalSize = globalSelection.size() + QSize{kStageFrameOutset * 2, kStageFrameOutset * 2};
        const QImage pixels      = renderStageFrameImage(
                logicalSize, m_impl->dpr,
                QRect{QPoint{kStageFrameOutset, kStageFrameOutset}, globalSelection.size()},
                m_impl->gripsVisible);
        if (!m_impl->native->setContent(pixels, physicalRect))
        {
            m_impl->fail();
            return false;
        }
        m_impl->hasContent           = true;
        m_impl->renderedPhysicalSize = physicalRect.size();
        m_impl->renderedDpr          = m_impl->dpr;
        m_impl->renderedGripsVisible = m_impl->gripsVisible;
        return true;
    }

    bool StageBorderWindow::show()
    {
        if (!isAvailable())
        {
            return false;
        }
#ifdef Q_OS_WIN
        if (!m_impl->native->show())
        {
            m_impl->fail();
            return false;
        }
        m_impl->visible = true;
        return true;
#else
        return false;
#endif
    }

    void StageBorderWindow::hide()
    {
        m_impl->visible = false;
#ifdef Q_OS_WIN
        if (m_impl->native != nullptr)
        {
            m_impl->native->hide();
        }
#endif
    }

} // namespace GyanisScribe::Gui
