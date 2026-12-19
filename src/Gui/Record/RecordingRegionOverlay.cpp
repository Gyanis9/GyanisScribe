/**
 * @file RecordingRegionOverlay.cpp
 * @brief 录屏区域选择遮罩的实现：压暗、挖洞、拉把手、贴读数
 * @author Gyanis
 * @date 2026-11-22
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#include "Gui/Record/RecordingRegionOverlay.h"

#include "Base/Logger.h"
#include "Core/Capture/IScreenCaptureSource.h"
#include "Core/Capture/ScreenUtils.h"
#include "Core/Rewind/FrameChangeDetector.h"
#include "Gui/Annotation/StageFrameRenderer.h"
#include "Gui/Theme/DesignTokens.h"
#include "Platform/IPlatformIntegration.h"
#include "Platform/PlatformCapabilities.h"

#include <QFont>
#include <QFontMetrics>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QRegion>
#include <QShowEvent>
#include <QTimer>

#include <algorithm>
#include <format>

namespace GyanisScribe::Gui
{

    RecordingRegionOverlay::RecordingRegionOverlay(const Core::IScreenCaptureSource &source,
                                                   const Platform::IPlatformIntegration &integration,
                                                   const QString                        &screenName,
                                                   const QRect                          &screenGeometry,
                                                   qreal                                 devicePixelRatio,
                                                   QWidget                              *parent)
        : QWidget(parent), m_source(source), m_integration(integration), m_screenName(screenName),
          m_devicePixelRatio(devicePixelRatio)
    {
        // 无边框 + 置顶 + Tool：Tool 让它不进任务栏，选区域时不该多出一个窗口条目
        setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
        setGeometry(screenGeometry);
        setMouseTracking(true); // 不按鼠标也要换光标，用户才知道哪条边能拉
        setCursor(Qt::CrossCursor);
        setFocusPolicy(Qt::StrongFocus);

        m_timer = new QTimer(this);
        m_timer->setTimerType(Qt::PreciseTimer);
        m_timer->setInterval(kRegionPreviewIntervalMs);
        connect(m_timer, &QTimer::timeout, this, &RecordingRegionOverlay::refreshLivePreview);
    }

    void RecordingRegionOverlay::setMode(const Core::RecordMode mode)
    {
        if (m_mode == mode)
            return;
        m_mode = mode;
        // 换模式就把光标复位：整屏模式下拖不动任何把手，别留着区域模式里那只拉伸手形骗人；
        // 切回区域模式同理，鼠标一动就会重新按 gripAt 算出该是哪只
        setCursor(Qt::CrossCursor);
        update(); // 区域保留不动：切回 Region 时用户不必重框
    }

    Core::RecordMode RecordingRegionOverlay::mode() const noexcept
    {
        return m_mode;
    }

    void RecordingRegionOverlay::setInitialRegion(const QRect &region)
    {
        // 上次的选区可能一半在屏幕外，不夹回来录制后端会拿到负坐标或越界宽高
        m_region = region.intersected(limit());
        update();
    }

    QRect RecordingRegionOverlay::selectedRegion() const noexcept
    {
        return m_region;
    }

    bool RecordingRegionOverlay::isLivePreviewRunningForTesting() const noexcept
    {
        return m_timer->isActive();
    }

    void RecordingRegionOverlay::refreshLivePreviewForTesting()
    {
        refreshLivePreview();
    }

    const QImage &RecordingRegionOverlay::backdropForTesting() const noexcept
    {
        return m_backdrop;
    }

    quint64 RecordingRegionOverlay::adoptedFrameCountForTesting() const noexcept
    {
        return m_adoptedFrameCount;
    }

    QRect RecordingRegionOverlay::limit() const
    {
        return QRect{QPoint{0, 0}, size()};
    }

    void RecordingRegionOverlay::setRegion(const QRect &region)
    {
        if (region == m_region)
            return;
        m_region = region;
        update();
        emit regionChanged(m_region);
    }

    void RecordingRegionOverlay::adoptBackdrop(const Base::CapturedImage &frame)
    {
        if (frame.image.isNull())
            return;
        m_backdrop = frame.image;
        // 按这一帧自己的缩放因子标好，逻辑坐标贴回去才不会错位或糊
        const qreal ratio = frame.devicePixelRatio > 0.0 ? frame.devicePixelRatio : m_devicePixelRatio;
        m_backdrop.setDevicePixelRatio(ratio);
        ++m_adoptedFrameCount;
        update();
    }

    void RecordingRegionOverlay::takeStaticBackdrop()
    {
        // 放弃实时取景时只留这一张：取不到就只画压暗与边框，录屏本身不受影响
        const auto frame = m_source.tryGrabScreen(m_screenName);
        if (frame)
            adoptBackdrop(*frame);
    }

    void RecordingRegionOverlay::refreshLivePreview()
    {
        const auto frame = m_source.tryGrabScreenNonBlocking(m_screenName);
        if (!frame)
        {
            // 取不到就留着上一张；连续失败到上限说明捕获已失效（锁屏、源断开），别再每 33ms 空转
            ++m_previewFailures;
            if (m_previewFailures >= kRegionPreviewFailureLimit)
            {
                m_timer->stop();
                Base::Logger::warning(std::format("录屏区域实时取景连续 {} 次抓帧失败，停在最后一帧并停止取景：{}", m_previewFailures,
                                                  frame.error().message));
            }
            return;
        }
        m_previewFailures = 0;
        // 只比 64×36 灰度指纹：画面没变就不换底图不重绘，静止桌面下每一跳都整窗重画纯属白烧
        const Core::FrameFingerprint fingerprint = Core::makeFrameFingerprint(frame->image, QString{});
        if (Core::isSameFrame(m_lastFingerprint, fingerprint))
            return;
        m_lastFingerprint = fingerprint;
        adoptBackdrop(*frame);
    }

    void RecordingRegionOverlay::showEvent(QShowEvent *event)
    {
        QWidget::showEvent(event);

        if (!m_previewProbed)
        {
            m_previewProbed = true;
            // 两条都得成立：自己得被排除在捕获之外，否则底图里套着一个自己，越看越糊；
            // 取帧源得真能非阻塞取帧，否则默认实现会退回阻塞抓屏，取景期间每 33ms 卡一次界面
            const bool excluded = m_integration.capabilities().captureExclusion &&
                                  m_integration.excludeWindowFromCapture(static_cast<quintptr>(winId()));
            // 排除成功才谈得上实时；取帧源不会非阻塞取帧时也不做，否则定时器每一跳都退化成阻塞抓屏
            m_liveAllowed = excluded && m_source.supportsNonBlockingGrab();
            if (!m_liveAllowed)
                takeStaticBackdrop();
        }

        if (m_liveAllowed)
        {
            // 重新显示时给实时取景一次新的机会：上次可能因连续失败停表，隐藏期间屏幕已经回来了
            m_previewFailures = 0;
            // 隐藏期间画面可能变了，旧指纹不能拿来跳过重新显示后的第一帧
            m_lastFingerprint = Core::FrameFingerprint{};
            m_timer->start(kRegionPreviewIntervalMs);
        }
    }

    void RecordingRegionOverlay::hideEvent(QHideEvent *event)
    {
        m_timer->stop(); // 藏起来还在抓帧就纯属白花电
        QWidget::hideEvent(event);
    }

    void RecordingRegionOverlay::paintEvent(QPaintEvent *event)
    {
        Q_UNUSED(event);

        QPainter painter(this);
        const QRect widgetRect{QPoint{0, 0}, size()};
        if (!m_backdrop.isNull())
            painter.drawImage(QPoint{0, 0}, m_backdrop);

        if (m_mode == Core::RecordMode::FullScreen)
        {
            paintSelectionFrame(painter, widgetRect, widgetRect, false); // 整屏只描边，不压暗
            return;
        }

        painter.setPen(Qt::NoPen);
        painter.setBrush(kCaptureMaskColor);
        if (m_region.isEmpty() || m_backdrop.isNull())
        {
            // 一张底图都没有时别挖洞：洞里只会露出窗口底色，比整片压暗更难看
            painter.drawRect(widgetRect);
        }
        else
        {
            // 用裁剪挖洞：洞里的底图前面已经画过，读出来就是「没被压暗的那一块」
            painter.setClipRegion(QRegion(widgetRect) - QRegion(m_region));
            painter.drawRect(widgetRect);
            painter.setClipping(false);
        }

        if (m_region.isEmpty())
            return;

        paintSelectionFrame(painter, m_region, widgetRect, true);

        // 读数贴在选区左下角外侧，先摆下方，贴到屏幕底就翻到上方
        QFont hintFont = font();
        hintFont.setPointSizeF(std::max<qreal>(kHintFontSize, font().pointSizeF()));
        hintFont = tabularFont(hintFont, TextScript::Mixed);
        const QFontMetrics metrics{hintFont};
        const QString hint = Core::formatSelectionHint(m_region);
        const QSize textSize = metrics.size(Qt::TextSingleLine, hint);
        QRect hintRect{QPoint{m_region.left(), m_region.bottom() + kSelectionBorderWidth + kHintPadding},
                       textSize + QSize{kHintPadding * 2, kHintPadding}};
        if (hintRect.bottom() > widgetRect.bottom())
            hintRect.moveTop(m_region.top() - hintRect.height() - kSelectionBorderWidth - kHintPadding);
        if (hintRect.right() > widgetRect.right())
            hintRect.moveRight(widgetRect.right());
        if (hintRect.left() < widgetRect.left())
            hintRect.moveLeft(widgetRect.left());

        painter.setPen(Qt::NoPen);
        painter.setBrush(kCaptureHintBackgroundColor);
        painter.drawRect(hintRect);
        painter.setFont(hintFont);
        painter.setPen(kCaptureHintTextColor);
        painter.drawText(hintRect, Qt::AlignCenter, hint);
    }

    void RecordingRegionOverlay::mousePressEvent(QMouseEvent *event)
    {
        if (event->button() != Qt::LeftButton)
        {
            QWidget::mousePressEvent(event);
            return;
        }

        // 整屏模式下屏幕上没有选区框可看，拖拽改的是看不见的东西：一律不认
        if (m_mode == Core::RecordMode::FullScreen)
        {
            QWidget::mousePressEvent(event);
            return;
        }

        const QPoint point = event->position().toPoint();
        const QRect  bounds = limit();
        m_dragFrom = point;
        m_dragStartRegion = m_region;
        m_grip = Core::gripAt(m_region, point);
        m_boxing = m_grip == Core::SelectionGrip::None;
        if (m_boxing)
        {
            // 起新块：按下那一点记住，越界的部分夹回来，免得拖出屏幕后收不住
            m_anchor = QPoint{std::clamp(point.x(), bounds.left(), bounds.right()),
                              std::clamp(point.y(), bounds.top(), bounds.bottom())};
        }
        setCursor(Core::cursorForGrip(m_grip));
    }

    void RecordingRegionOverlay::mouseMoveEvent(QMouseEvent *event)
    {
        // 同上：整屏模式不认拖拽，光标也不按把手变
        if (m_mode == Core::RecordMode::FullScreen)
        {
            QWidget::mouseMoveEvent(event);
            return;
        }

        const QPoint point = event->position().toPoint();
        const QRect  bounds = limit();

        // 松手事件可能落在别处（失活、切窗、弹出系统界面）：没按着左键的移动只能是悬停，不能接着改选区
        if (!event->buttons().testFlag(Qt::LeftButton))
        {
            cancelInterruptedDrag();
            setCursor(Core::cursorForGrip(Core::gripAt(m_region, point)));
            return;
        }

        if (m_boxing)
        {
            const QPoint current{std::clamp(point.x(), bounds.left(), bounds.right()),
                                 std::clamp(point.y(), bounds.top(), bounds.bottom())};
            setRegion(QRect{m_anchor, current}.normalized());
            return;
        }

        if (m_grip != Core::SelectionGrip::None)
        {
            setRegion(Core::dragRegionByGrip(m_dragStartRegion, m_grip, point - m_dragFrom, bounds));
            return;
        }

        setCursor(Core::cursorForGrip(Core::gripAt(m_region, point)));
    }

    void RecordingRegionOverlay::mouseReleaseEvent(QMouseEvent *event)
    {
        if (event->button() != Qt::LeftButton)
        {
            QWidget::mouseReleaseEvent(event);
            return;
        }

        m_boxing = false;
        m_grip = Core::SelectionGrip::None;
    }

    void RecordingRegionOverlay::cancelInterruptedDrag()
    {
        // 只收起进行中的手势：已完成（或拖到一半）的选区留在原处，用户不用重框
        m_boxing = false;
        m_grip = Core::SelectionGrip::None;
    }

    void RecordingRegionOverlay::changeEvent(QEvent *event)
    {
        // 失活后收不到松手；不取消的话鼠标再路过会按旧锚点/旧起点继续改选区
        if (event->type() == QEvent::WindowDeactivate)
            cancelInterruptedDrag();
        QWidget::changeEvent(event);
    }

    void RecordingRegionOverlay::focusOutEvent(QFocusEvent *event)
    {
        cancelInterruptedDrag();
        QWidget::focusOutEvent(event);
    }

    void RecordingRegionOverlay::keyPressEvent(QKeyEvent *event)
    {
        // 只认 Esc：不绑 Enter，免得和录制器里别的默认按钮抢
        if (event->key() == Qt::Key_Escape)
        {
            emit dismissed();
            return;
        }
        QWidget::keyPressEvent(event);
    }

} // namespace GyanisScribe::Gui
