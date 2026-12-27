#include "Gui/Annotation/AnnotationView.h"

#include "Gui/Annotation/StageBorderWindow.h"
#include "Gui/Annotation/StageFrameRenderer.h"

#ifdef Q_OS_WIN
#include "Gui/Annotation/StageGpuPresenter.h"
#endif

#include "Core/Geometry/ContinuousCorner.h"
#include "Core/Image/ImageFit.h"
#include "Core/Pick/PickGeometry.h"
#include "Base/Logger.h"
#include "Base/Text.h"
#include "Gui/Theme/DesignTokens.h"

#include <QEnterEvent>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPolygonF>
#include <QRectF>
#include <QResizeEvent>
#include <QTextCursor>
#include <QTextDocument>
#include "Gui/Controls/TextEdit.h"

#include <QTextEdit>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <format>

namespace
{
    using GyanisScribe::Core::IAnnotationEngine;

    /// 透明底垫的那格棋盘：一格取主题底色、一格取它深一档，两格并成一块可平铺的图
    [[nodiscard]] QPixmap checkerTile(const QColor &base)
    {
        constexpr int kCell = 8;
        QPixmap       tile{QSize{kCell * 2, kCell * 2}};
        tile.fill(base);
        QPainter painter{&tile};
        painter.setPen(Qt::NoPen);
        painter.setBrush(base.darker(118));
        painter.drawRect(0, 0, kCell, kCell);
        painter.drawRect(kCell, kCell, kCell, kCell);
        painter.end();
        return tile;
    }

    /// 行内文字输入框的默认宽度，逻辑像素：再窄就打不开一个像样的句子
    constexpr int kTextEditorWidth = 180;

    /// 输入框在文字行之外补的高度余量，逻辑像素：贴着字号摆会让光标被裁掉一半
    constexpr int kTextEditorHeightPad = 6;

    /// 输入框的高度下限，逻辑像素：至少装得下一行与光标
    constexpr int kTextEditorMinimumHeight = 24;

    /// 本地裁剪放大镜的边框线宽，逻辑像素：与截图遮罩那一枚同档
    constexpr int kMagnifierPenWidth = 2;

    /// 本地裁剪放大镜读数条的高度，逻辑像素
    constexpr int kMagnifierStripHeight = 24;

    /// 按住后挪多远算拖动：几像素的手抖仍按单击处理，不搬窗口也不清掉挪窗的机会
    constexpr int kCaptureMoveSlop = 3;

    /// 拖动节拍：16ms 一拍（约 60Hz），对齐常见显示器刷新率；再密只是把主线程烧在重复帧上
    constexpr int kDragUpdateIntervalMs = 16;

    /// 滚轮一格的平移距离，逻辑像素：与多数的看图工具同档，一屏长图滚十来格就走完
    constexpr int kWheelPanStep = 48;

    /// 提交前削掉尾巴上的空行：多半是「敲完回车就提交」带出来的，留着会在图形里多出一行空白
    QString textWithoutTrailingBlankLines(const QString &text)
    {
        QString trimmed = text;
        while (trimmed.endsWith(QLatin1Char('\n')))
        {
            trimmed.chop(1);
        }
        return trimmed;
    }

    /**
     * @brief 鼠标修饰键翻成拖手柄的两档开关：Ctrl 中心点、Shift 等比例，与主流图像工具同一套键位
     * @param modifiers 此刻按住的修饰键
     * @return 拖手柄时用的两档
     */
    [[nodiscard]] GyanisScribe::Core::SelectionDragModifiers selectionDragModifiersOf(const Qt::KeyboardModifiers modifiers)
    {
        return GyanisScribe::Core::SelectionDragModifiers{.fromCenter = modifiers.testFlag(Qt::ControlModifier), .proportional = modifiers.testFlag(Qt::ShiftModifier)};
    }

    /**
     * @brief 把本地裁剪的候选矩形夹到至少一个最小边长
     * @param candidate 这一帧算出的候选矩形
     * @param original 裁剪前的画布矩形，候选不会越过它
     * @param grip 抓住的那条边或那个角
     * @return 夹好后的矩形；动的是被拖的那条边，对边钉住不动
     * @details 原画布本身某一轴就不足最小边长时，那一轴保持原尺寸而不是反向撑大。
     */
    [[nodiscard]] QRect clampToMinimumCrop(const QRect &candidate, const QRect &original, const GyanisScribe::Core::SelectionGrip grip)
    {
        using GyanisScribe::Core::SelectionGrip;
        const auto pullsLeft   = grip == SelectionGrip::TopLeft || grip == SelectionGrip::Left || grip == SelectionGrip::BottomLeft;
        const auto pullsRight  = grip == SelectionGrip::TopRight || grip == SelectionGrip::Right || grip == SelectionGrip::BottomRight;
        const auto pullsTop    = grip == SelectionGrip::TopLeft || grip == SelectionGrip::Top || grip == SelectionGrip::TopRight;
        const auto pullsBottom = grip == SelectionGrip::BottomLeft || grip == SelectionGrip::Bottom || grip == SelectionGrip::BottomRight;

        QRect     rect         = candidate.intersected(original);
        const int minimumWidth = std::min(GyanisScribe::Gui::kMinimumCropSide, original.width());
        if (rect.width() < minimumWidth)
        {
            if (pullsLeft)
            {
                rect.setLeft(rect.right() - (minimumWidth - 1));
            } else if (pullsRight)
            {
                rect.setRight(rect.left() + (minimumWidth - 1));
            }
        }
        const int minimumHeight = std::min(GyanisScribe::Gui::kMinimumCropSide, original.height());
        if (rect.height() < minimumHeight)
        {
            if (pullsTop)
            {
                rect.setTop(rect.bottom() - (minimumHeight - 1));
            } else if (pullsBottom)
            {
                rect.setBottom(rect.top() + (minimumHeight - 1));
            }
        }
        return rect;
    }

    /// 选框边框与抓点所在的环；矩形为空时返回空区域
    [[nodiscard]] QRegion selectionFrameRing(const QRect &rect)
    {
        if (rect.isEmpty())
        {
            return {};
        }
        const QRect outer = rect.adjusted(-GyanisScribe::Gui::kStageFrameOutset, -GyanisScribe::Gui::kStageFrameOutset, GyanisScribe::Gui::kStageFrameOutset, GyanisScribe::Gui::kStageFrameOutset);
        const QRect inner = rect.adjusted(GyanisScribe::Gui::kStageFrameOutset, GyanisScribe::Gui::kStageFrameOutset, -GyanisScribe::Gui::kStageFrameOutset, -GyanisScribe::Gui::kStageFrameOutset);
        return QRegion{outer} - QRegion{inner};
    }

    /**
     * @brief 全屏层缩放选框的最小尺寸夹取：允许向外扩，只在本屏范围内收
     * @param candidate 按抓点与位移算出的选框，全局逻辑坐标
     * @param limit 冻屏的屏幕范围，全局逻辑坐标
     * @param grip 拖的是哪条边或哪个角
     * @return 夹到屏幕内且宽高不小于 8 的选框
     */
    [[nodiscard]] QRect clampToMinimumStageSelection(const QRect &candidate, const QRect &limit, const GyanisScribe::Core::SelectionGrip grip)
    {
        using GyanisScribe::Core::SelectionGrip;
        const auto pullsLeft   = grip == SelectionGrip::TopLeft || grip == SelectionGrip::Left || grip == SelectionGrip::BottomLeft;
        const auto pullsRight  = grip == SelectionGrip::TopRight || grip == SelectionGrip::Right || grip == SelectionGrip::BottomRight;
        const auto pullsTop    = grip == SelectionGrip::TopLeft || grip == SelectionGrip::Top || grip == SelectionGrip::TopRight;
        const auto pullsBottom = grip == SelectionGrip::BottomLeft || grip == SelectionGrip::Bottom || grip == SelectionGrip::BottomRight;

        QRect     rect         = candidate.intersected(limit);
        const int minimumWidth = std::min(GyanisScribe::Gui::kMinimumCropSide, limit.width());
        if (rect.width() < minimumWidth)
        {
            if (pullsLeft)
            {
                rect.setLeft(rect.right() - (minimumWidth - 1));
            } else if (pullsRight)
            {
                rect.setRight(rect.left() + (minimumWidth - 1));
            }
        }
        const int minimumHeight = std::min(GyanisScribe::Gui::kMinimumCropSide, limit.height());
        if (rect.height() < minimumHeight)
        {
            if (pullsTop)
            {
                rect.setTop(rect.bottom() - (minimumHeight - 1));
            } else if (pullsBottom)
            {
                rect.setBottom(rect.top() + (minimumHeight - 1));
            }
        }
        return rect;
    }

#ifdef Q_OS_WIN
    /// 前景窗是不是标注窗自己，或它的属主链上的窗口（工具栏/信息面板等 Qt::Tool 都算自己）
    [[nodiscard]] bool stageForegroundBelongsToAnnotation(const HWND annotationWindow)
    {
        if (annotationWindow == nullptr)
        {
            return false;
        }
        HWND candidate = GetAncestor(GetForegroundWindow(), GA_ROOT);
        for (int depth = 0; depth < 8 && candidate != nullptr; ++depth)
        {
            if (candidate == annotationWindow)
            {
                return true;
            }
            candidate = GetWindow(candidate, GW_OWNER);
        }
        return false;
    }
#endif
} // namespace

namespace GyanisScribe::Gui
{
    /**
     * @brief 全屏选框层的边框覆盖层：自己补底图、画提示线与抓点，不挡鼠标
     * @details 鼠标移动时它立即跟到最新选框，压暗底图与图形仍按 16ms 节拍落帧；
     *          脏环里先铺回底图，旧边框与旧抓点由自己擦掉，不等父视图重绘。
     */
    class StageBorderOverlay final : public QWidget
    {
    public:
        explicit StageBorderOverlay(AnnotationView *view) : QWidget(view), m_view(view)
        {
            setAttribute(Qt::WA_TransparentForMouseEvents);
            setAttribute(Qt::WA_NoSystemBackground);
            setFocusPolicy(Qt::NoFocus);
            hide();
        }

        void setSelection(const QRect &selection, bool gripsVisible)
        {
            if (selection == m_selection && gripsVisible == m_gripsVisible)
            {
                return;
            }
            const QRegion dirty = selectionFrameRing(m_selection) | selectionFrameRing(selection);
            m_selection         = selection;
            m_gripsVisible      = gripsVisible;
            // 旧边框就在这块脏环里：下一帧自己先铺底图，不再请父视图代劳
            update(dirty);
        }

        [[nodiscard]] QRect selectionForTesting() const noexcept
        {
            return m_selection;
        }

    protected:
        void paintEvent(QPaintEvent *event) override
        {
            QPainter painter{this};
            // 只处理污点环：环内先铺回底图，旧边框/旧抓点才可能被真正擦掉
            painter.setClipRegion(event->region());
            if (m_view != nullptr)
            {
                m_view->paintStageBase(painter);
            }
            paintSelectionFrame(painter, m_selection, rect(), m_gripsVisible);
        }

    private:
        AnnotationView *m_view = nullptr;
        QRect           m_selection;
        bool            m_gripsVisible = false;
    };

    QPoint toCanvasPoint(const QPoint &widgetPoint, const QRect &displayRect, const QSize &canvasLogicalSize)
    {
        if (displayRect.isEmpty() || canvasLogicalSize.isEmpty())
        {
            return {};
        }

        const auto scaleX = static_cast<qreal>(canvasLogicalSize.width()) / displayRect.width();
        const auto scaleY = static_cast<qreal>(canvasLogicalSize.height()) / displayRect.height();

        // 越界夹到边缘：拖出画布的意思是「画到边界」，把它当非法参数报出去只会让画笔在边缘卡住
        const auto x = std::clamp(static_cast<int>(std::lround((widgetPoint.x() - displayRect.left()) * scaleX)), 0, canvasLogicalSize.width() - 1);
        const auto y = std::clamp(static_cast<int>(std::lround((widgetPoint.y() - displayRect.top()) * scaleY)), 0, canvasLogicalSize.height() - 1);
        return {x, y};
    }

    QPoint toWidgetPoint(const QPoint &canvasPoint, const QRect &displayRect, const QSize &canvasLogicalSize)
    {
        if (displayRect.isEmpty() || canvasLogicalSize.isEmpty())
        {
            return {};
        }

        const auto scaleX = static_cast<qreal>(displayRect.width()) / canvasLogicalSize.width();
        const auto scaleY = static_cast<qreal>(displayRect.height()) / canvasLogicalSize.height();
        return {displayRect.left() + static_cast<int>(std::lround(canvasPoint.x() * scaleX)), displayRect.top() + static_cast<int>(std::lround(canvasPoint.y() * scaleY))};
    }

    /// 画布逻辑坐标下的一整块换成控件坐标下的那一块：四角都换算，缩放或平移时边界才不会被截掉
    QRect toWidgetRect(const QRect &canvasRect, const QRect &displayRect, const QSize &canvasLogicalSize)
    {
        if (canvasRect.isEmpty() || displayRect.isEmpty() || canvasLogicalSize.isEmpty())
        {
            return {};
        }
        const auto topLeft     = toWidgetPoint(canvasRect.topLeft(), displayRect, canvasLogicalSize);
        const auto bottomRight = toWidgetPoint(canvasRect.bottomRight(), displayRect, canvasLogicalSize);
        return QRect{topLeft, bottomRight}.normalized();
    }

    AnnotationView::AnnotationView(Core::IAnnotationEngine &engine, QWidget *parent) : QWidget(parent), m_engine(engine)
    {
        setMouseTracking(true);
        setCursor(Qt::ArrowCursor);
        // 整窗自己铺底：画布比视口小时四周要露主题底色，不该让系统先刷一遍窗口白
        setAttribute(Qt::WA_OpaquePaintEvent);
        // 全屏层的边框跟手靠这层透明子控件：视图按节拍落帧，它自己补底图、擦旧边框
        m_stageBorderOverlay = new StageBorderOverlay(this);
        // 拖动节拍常开：移动事件只记最后一帧，落几何与重绘都排在拍上；松手时冲刷并停表
        m_dragUpdateTimer.setTimerType(Qt::PreciseTimer);
        m_dragUpdateTimer.setInterval(kDragUpdateIntervalMs);
        m_dragUpdateTimer.setSingleShot(false);
        QObject::connect(&m_dragUpdateTimer, &QTimer::timeout, this,
                         [this]
                         {
                             if (m_hasPendingCropGeometry)
                             {
                                 applyPendingCropGeometry();
                             }
                             if (m_hasPendingPanOffset)
                             {
                                 applyPendingPanOffset();
                             }
                             if (m_hasPendingStageSelectionDrag)
                             {
                                 applyPendingStageSelectionDrag();
                             }
#ifdef Q_OS_WIN
                             if (m_hasPendingStrokeMove)
                             {
                                 applyPendingGpuStrokeMove();
                             }
                             // 折点续画/切档取消/改样式都不一定发 canvasChanged：拍末把上一版预览区擦回真实状态
                             refreshGpuPendingStrokePreview(m_gpuPreviewPaintedBounds, m_gpuAnnotationsRevision);
#endif
                         });
        // 引擎的图形变了就重绘：这里不缓存合成图，在途的那一条也要立刻看得见。
        // 顺带夹一次平移偏移：换了画布（尺寸变了）就从左上角看起，图形编辑不影响偏移
        QObject::connect(&engine, &Core::IAnnotationEngine::activeToolChanged, this, [this] { abandonStrokeForToolSwitch(); });
        QObject::connect(&engine, &Core::IAnnotationEngine::canvasChanged, this,
                         [this]
                         {
                             clampPanOffset();
                             // 换了画布尺寸，「整块看得见」可能跟着变，抓点要按新画布重算
                             refreshCanvasGripHover();
                             // 全屏层画的是那层冻屏，换画布不改屏上画面：只补当前选框那一小块
                             if (m_frozenStageActive)
                             {
#ifdef Q_OS_WIN
                                 if (m_gpuStagePresenter != nullptr && m_gpuStageActive)
                                 {
                                     // GPU 层没有 Qt 重绘兜底：换画布要立刻重建标注纹理
                                     static_cast<void>(refreshGpuStageFrame(m_stageDimSelection, true));
                                 }
#endif
                                 update(currentDisplayRect());
                             } else
                             {
                                 update();
                             }
                         });
    }

    // 定义必须在 .cpp：头文件里 StageBorderWindow 只是前向声明，unique_ptr 的析构需要完整类型
    AnnotationView::~AnnotationView() = default;

    QSize AnnotationView::sizeHint() const
    {
        return m_engine.canvas().logicalSize;
    }

    void AnnotationView::setFrozenStage(const Base::FrozenScreen &frozen, const QRect &globalSelection)
    {
        m_frozenStageActive      = true;
        m_frozenImage            = frozen.image;
        m_frozenLogicalSize      = frozen.logicalSize;
        m_frozenDevicePixelRatio = frozen.devicePixelRatio;
        m_frozenScreenName       = frozen.screenName;
        m_stageSelection         = globalSelection;
        m_stageDimSelection      = globalSelection;
        m_stageScreenOrigin      = window() != nullptr ? window()->mapToGlobal(QPoint{0, 0}) : QPoint{};
        m_stageCanvasOrigin      = globalSelection.topLeft();
        m_panOffset              = {};
        m_stageMovingSelection   = false;
        m_stageMoveMoved         = false;
        m_stageResizingSelection = false;
        m_stageResizeGrip        = Core::SelectionGrip::None;
        m_hasPendingStageSelectionDrag = false;
        m_pendingStageSelectionDrag    = QPoint{};
#ifdef Q_OS_WIN
        m_hasPendingStrokeMove             = false;
        m_pendingStrokePoint               = QPoint{};
        m_gpuAnnotationsPendingDirtyPixels = {};
#endif
        m_dragUpdateTimer.stop();
        m_firstFramePainted      = false;
        // 原生边框窗以顶层窗口为属主：属主先落好屏幕几何，这里才能算出绝对位置
        m_stageBorderWindow         = std::make_unique<StageBorderWindow>(window() != nullptr ? static_cast<quintptr>(window()->winId()) : 0);
        m_stageBorderFallbackWarned = false;
        m_stageBorderWindow->configure(QRect{m_stageScreenOrigin, m_frozenLogicalSize}, m_frozenDevicePixelRatio);
        m_stageBorderWindow->setSelection(m_stageSelection, m_canvasGripsVisible);
        if (window() != nullptr && window()->isVisible())
        {
            // 属主还没露面时先不 show：首帧只摆状态，等 showEvent 里再让边框上屏
            m_stageBorderWindow->show();
        }
        // 不可用/上屏失败/显示失败都在这里统一回退到子控件并记一条 warning
#ifdef Q_OS_WIN
        m_gpuStageWarned = false;
        prepareGpuStage();
#endif
        syncStageBorderOverlay();
        update();
        if (window() != nullptr)
        {
            // 切到别的应用或弹模态框时把边框收起来，回来再摆出去
            window()->installEventFilter(this);
        }
    }

    void AnnotationView::clearFrozenStage()
    {
#ifdef Q_OS_WIN
        // GPU 窗不能活过这一轮：先收掉，免得留一扇置顶窗盖住桌面
        if (m_gpuStagePresenter != nullptr)
        {
            m_gpuStagePresenter->release();
            m_gpuStagePresenter.reset();
        }
        m_gpuStageActive      = false;
        m_gpuAnnotations      = {};
        m_gpuAnnotationsDirty = true;
        m_gpuAnnotationsRevision           = 0;
        m_gpuAnnotationsPendingDirtyPixels = {};
        m_hasPendingStrokeMove             = false;
#endif
        m_frozenStageActive      = false;
        m_frozenImage            = {};
        m_frozenLogicalSize      = {};
        m_frozenDevicePixelRatio = 1.0;
        m_frozenScreenName       = {};
        m_stageSelection         = {};
        m_stageDimSelection      = {};
        m_stageScreenOrigin      = {};
        m_stageCanvasOrigin      = {};
        m_stageMovingSelection   = false;
        m_stageMoveMoved         = false;
        m_stageResizingSelection = false;
        m_stageResizeGrip        = Core::SelectionGrip::None;
        m_hasPendingStageSelectionDrag = false;
        m_pendingStageSelectionDrag    = QPoint{};
        m_dragUpdateTimer.stop();
        m_firstFramePainted      = false;
        // 原生窗不能活过属主窗口：退出全屏层就把它销毁
        if (m_stageBorderWindow != nullptr)
        {
            m_stageBorderWindow->hide();
            m_stageBorderWindow.reset();
        }
        if (m_stageBorderOverlay != nullptr)
        {
            m_stageBorderOverlay->hide();
        }
        update();
        if (window() != nullptr)
        {
            window()->removeEventFilter(this);
        }
    }

    void AnnotationView::refreshFrozenScreen(const Base::FrozenScreen &frozen)
    {
        if (!m_frozenStageActive)
        {
            return;
        }
        m_frozenImage            = frozen.image;
        m_frozenLogicalSize      = frozen.logicalSize;
        m_frozenDevicePixelRatio = frozen.devicePixelRatio;
        m_frozenScreenName       = frozen.screenName;
        // 逻辑尺寸/倍比换了，原生窗要按新参数重算再同步；只换背景不动几何会留着旧边框位置
        if (m_stageBorderWindow != nullptr)
        {
            m_stageBorderWindow->configure(QRect{m_stageScreenOrigin, m_frozenLogicalSize}, m_frozenDevicePixelRatio);
        }
        syncStageBorderOverlay();
        // 选框与画布原点都不动：刷新只换屏幕上的背景，编辑现场原样留着
        update();
    }

    bool AnnotationView::frozenStageActiveForTesting() const noexcept
    {
        return m_frozenStageActive;
    }

    void AnnotationView::setGpuStageActive(const bool active)
    {
        if (m_gpuStageActive == active)
        {
            return;
        }
        m_gpuStageActive = active;
        update();
    }

    bool AnnotationView::gpuStageActiveForTesting() const noexcept
    {
        return m_gpuStageActive;
    }

#ifdef Q_OS_WIN
    HWND AnnotationView::gpuStageWindowForTesting() const noexcept
    {
        return m_gpuStagePresenter != nullptr ? m_gpuStagePresenter->windowHandleForTesting() : nullptr;
    }

    bool AnnotationView::gpuStageCaptureExcludedForTesting() const noexcept
    {
        return m_gpuStagePresenter != nullptr && m_gpuStagePresenter->captureExcludedForTesting();
    }

    std::size_t AnnotationView::gpuAnnotationsBuildCountForTesting() const noexcept
    {
        return m_gpuAnnotationsBuildCount;
    }

    int AnnotationView::backgroundFillCountForTesting() const noexcept
    {
        return m_backgroundFillCount;
    }

    QImage AnnotationView::gpuAnnotationsForTesting() const
    {
        return m_gpuAnnotations;
    }

    std::size_t AnnotationView::gpuAnnotationsPartialRepaintCountForTesting() const noexcept
    {
        return m_gpuAnnotationsPartialRepaintCount;
    }

    quint64 AnnotationView::gpuAnnotationsRepaintedPixelsForTesting() const noexcept
    {
        return m_gpuAnnotationsRepaintedPixels;
    }

    quint64 AnnotationView::gpuAnnotationsFullUploadCountForTesting() const noexcept
    {
        return m_gpuStagePresenter != nullptr ? m_gpuStagePresenter->annotationsFullUploadCountForTesting() : 0;
    }

    quint64 AnnotationView::gpuAnnotationsPartialUploadCountForTesting() const noexcept
    {
        return m_gpuStagePresenter != nullptr ? m_gpuStagePresenter->annotationsPartialUploadCountForTesting() : 0;
    }

    quint64 AnnotationView::gpuAnnotationsUploadedPixelsForTesting() const noexcept
    {
        return m_gpuStagePresenter != nullptr ? m_gpuStagePresenter->annotationsUploadedPixelsForTesting() : 0;
    }
#endif

    void AnnotationView::setGpuStageFailureForTesting(const bool fail)
    {
        m_gpuStageFailureForTesting = fail;
#ifdef Q_OS_WIN
        if (fail && m_gpuStagePresenter != nullptr)
        {
            failGpuStage();
            syncStageBorderOverlay();
        }
#endif
    }

    QRect AnnotationView::stageSelectionForTesting() const
    {
        return m_stageSelection;
    }

    QRegion AnnotationView::lastPaintRegionForTesting() const noexcept
    {
        return m_lastPaintRegion;
    }

    bool AnnotationView::stageBorderOverlayVisibleForTesting() const noexcept
    {
#ifdef Q_OS_WIN
        // GPU 层接管时边框由 GPU 窗自己画，原生窗与子控件都退场，但对用例仍算「边框在」
        if (m_gpuStagePresenter != nullptr && m_gpuStageActive)
        {
            return true;
        }
#endif
        // 原生窗可用时回退子控件是藏着的：两个里有一个显形就算边框在
        return (m_stageBorderWindow != nullptr && m_stageBorderWindow->isVisible()) ||
               (m_stageBorderOverlay != nullptr && m_stageBorderOverlay->isVisible());
    }

    quintptr AnnotationView::stageBorderWindowHandleForTesting() const noexcept
    {
        return m_stageBorderWindow != nullptr ? m_stageBorderWindow->handleForTesting() : 0;
    }

    bool AnnotationView::stageBorderWindowVisibleForTesting() const noexcept
    {
        return m_stageBorderWindow != nullptr && m_stageBorderWindow->isVisible();
    }

    QRect AnnotationView::stageBorderSelectionForTesting() const
    {
#ifdef Q_OS_WIN
        // GPU 层：边框落在最新压暗选框上，原生窗与子控件都只是待命状态
        if (m_gpuStagePresenter != nullptr && m_gpuStageActive)
        {
            return m_stageDimSelection;
        }
#endif
        // 原生窗可见时以它为准：回退子控件虽然同步着状态，真正上屏的是原生窗
        if (m_stageBorderWindow != nullptr && m_stageBorderWindow->isVisible())
        {
            return m_stageBorderWindow->selectionForTesting();
        }
        return m_stageBorderOverlay != nullptr ? m_stageBorderOverlay->selectionForTesting().translated(m_stageScreenOrigin) : QRect{};
    }

    QWidget *AnnotationView::stageBorderOverlayForTesting() const noexcept
    {
        return m_stageBorderOverlay;
    }

    QRect AnnotationView::stageDimSelectionForTesting() const
    {
        return m_stageDimSelection;
    }

    QRect AnnotationView::stageDimDisplayRect() const
    {
        if (m_frozenStageActive && !m_stageDimSelection.isEmpty())
        {
            // 压暗边跟边框覆盖层同一拍：拖动时每个鼠标事件都更新这一份
            return m_stageDimSelection.translated(-m_stageScreenOrigin);
        }
        return currentDisplayRect();
    }

    QRect AnnotationView::currentDisplayRect() const
    {
        if (m_frozenStageActive)
        {
            // 全屏静止层：选块按屏幕坐标记，视图只把它换算成这一层的局部坐标，自己一步都不挪
            return m_stageSelection.translated(-m_stageScreenOrigin);
        }
        const auto canvasSize = m_engine.canvas().logicalSize;
        if (canvasSize.isEmpty())
        {
            return {};
        }
        // 画布按 1:1 摆：比视口大的那一轴跟着平移偏移走，比视口小的那一轴居中
        const int x = canvasSize.width() >= width() ? -m_panOffset.x() : (width() - canvasSize.width()) / 2;
        const int y = canvasSize.height() >= height() ? -m_panOffset.y() : (height() - canvasSize.height()) / 2;
        return {QPoint{x, y}, canvasSize};
    }

    QRect AnnotationView::canvasDisplayRect() const
    {
        if (m_frozenStageActive)
        {
            // 画布原点单独记：缩放选框时选框在变、画布原点不动，图形才钉在屏幕上
            return QRect{m_stageCanvasOrigin - m_stageScreenOrigin, m_engine.canvas().logicalSize};
        }
        return currentDisplayRect();
    }

    void AnnotationView::paintEvent(QPaintEvent *event)
    {
        m_lastPaintRegion = event->region();

        if (m_gpuStageActive)
        {
            // 阶段底在下面那扇 GPU 窗里：这里只留 alpha 1 的透明层，合成时透出 GPU，命中也留在 Qt 窗上
            QPainter painter{this};
            painter.fillRect(rect(), QColor(0, 0, 0, 1));
            if (!m_firstFramePainted)
            {
                // 首帧在 prepare 里就已经 Present 过；这里只负责把它报到宿主
                m_firstFramePainted = true;
                emit firstFramePainted();
            }
            return;
        }

        const auto &canvas     = m_engine.canvas();
        const auto  rect       = currentDisplayRect();
        const auto  dimRect    = stageDimDisplayRect();
        const auto  canvasRect = canvasDisplayRect();

        QPainter painter{this};
        if (m_frozenStageActive)
        {
            // 全屏层底图与覆盖层共用这一份：覆盖层在自己的脏区里重画它，旧边框才擦得干净
            paintStageBase(painter);
            if (canvas.image.isNull() || rect.isEmpty())
            {
                if (!m_firstFramePainted)
                {
                    m_firstFramePainted = true;
                    emit firstFramePainted();
                }
                return;
            }
            // 拖边时的像素放大镜排在最后：它要盖住边框与画面，用户正要看的就是光标落点
            paintCropMagnifier(painter);
            if (!m_firstFramePainted)
            {
                // 整屏第一帧已经落到屏幕上：宿主收到后才收掉底下那层框选遮罩
                m_firstFramePainted = true;
                emit firstFramePainted();
            }
            return;
        }

        // 画布之外先铺主题窗口色：1:1 摆放下画布往往比视口小，露出的那圈不能是系统白底。
        // 不透明底图又正好铺满整个视口时，这一层铺完就被紧接着的 drawImage 整体盖掉——省掉那次整窗写。
        if (canvas.image.isNull() || canvas.image.hasAlphaChannel() || rect != QRect{QPoint{0, 0}, size()})
        {
            ++m_backgroundFillCount;
            painter.fillRect(QRect{QPoint{0, 0}, size()}, palette().color(QPalette::Window));
        }
        if (canvas.image.isNull() || rect.isEmpty())
        {
            return;
        }

        // 底图按原尺寸落：一个画布像素对着一个逻辑像素，平滑插值只会把边缘糊掉
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        // 图形边缘与导出用同一档抗锯齿：斜线、箭头与椭圆的屏上样子要与成品逐像素对得上
        painter.setRenderHint(QPainter::Antialiasing);

        // 透明底要有东西衬着才看得出来：先垫一层棋盘格。白底那一路完全不透明，垫在上面也看不见
        if (canvas.image.hasAlphaChannel())
        {
            painter.fillRect(rect, QBrush{checkerTile(palette().color(QPalette::Base))});
        }

        // 底图按物理像素给源矩形、按逻辑矩形给目标：这样高 DPI 下两者对齐，不需要再乘一遍倍比
        painter.drawImage(QRectF{rect}, canvas.image, QRectF{{0.0, 0.0}, QSizeF{canvas.image.size()}});

        paintEngineContent(painter, canvasRect, dimRect);

        // 截图窗与桌面内容逐像素相同：屏上必须有一圈提示线，用户才知道哪一块是这张截图。
        // 画在画布边缘、只走屏显这一条路——exportImage 从引擎取图，不会带上这一笔。
        // 本地裁剪拖动期间窗口边就是新画布边：提示线改贴窗口画，被拖的那条边才看得见。
        paintCaptureFrame(painter, m_localCropping ? QRect{QPoint{0, 0}, size()} : rect);

        // 拖边时的像素放大镜排在最后：它要盖住边框与画面，用户正要看的就是光标落点
        paintCropMagnifier(painter);
    }

    void AnnotationView::paintStageBase(QPainter &painter)
    {
        const auto viewRect   = QRect{QPoint{0, 0}, size()};
        const auto canvasRect = canvasDisplayRect();
        const auto dimRect    = stageDimDisplayRect();

        // 画布之外先铺主题窗口色：1:1 摆放下画布往往比视口小，露出的那圈不能是系统白底
        painter.fillRect(viewRect, palette().color(QPalette::Window));
        if (!m_frozenImage.isNull() && !m_frozenLogicalSize.isEmpty())
        {
            // 冻屏按整屏逻辑尺寸铺在视图原点：视图本身就是整块屏，背景一格都不动
            painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
            painter.drawImage(QRectF{QPoint{0, 0}, QSizeF{m_frozenLogicalSize}}, m_frozenImage, QRectF{QPointF{0.0, 0.0}, QSizeF{m_frozenImage.size()}});
            if (!dimRect.isEmpty())
            {
                painter.save();
                painter.setClipRegion(QRegion{viewRect} - QRegion{dimRect});
                painter.fillRect(viewRect, GyanisScribe::Gui::kCaptureMaskColor);
                // 覆盖层传进来的排污区裁剪要留着：底图只补旧边框那一环
                painter.restore();
            }
        }

        const auto &canvas = m_engine.canvas();
        if (canvas.image.isNull() || canvasRect.isEmpty())
        {
            return;
        }
        paintEngineContent(painter, canvasRect, dimRect);
    }

    void AnnotationView::paintEngineContent(QPainter &painter, const QRect &canvasRect, const QRect &dimRect)
    {
        const auto &canvas = m_engine.canvas();

        // 底图按原尺寸落：一个画布像素对着一个逻辑像素，平滑插值只会把边缘糊掉
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        // 图形边缘与导出用同一档抗锯齿：斜线、箭头与椭圆的屏上样子要与成品逐像素对得上
        painter.setRenderHint(QPainter::Antialiasing);

        // 图形画在「画布原点 + 逻辑坐标」这一层：工具的坐标记的就是逻辑值，1:1 下不再缩放
        painter.save();
        painter.translate(canvasRect.topLeft());
        m_engine.paintShapes(painter);
        painter.restore();

        // 选框、手柄与提示线是界面辅助线，不要抗锯齿：虚线与小方块糊上一层灰边就看不清了
        painter.setRenderHint(QPainter::Antialiasing, false);

        // 选框走控件坐标而不是逻辑坐标：线宽与虚线间隔不该随缩放变粗变细
        if (const auto frame = m_engine.selectionFrame(); frame)
        {
            // 单条选中：画跟着图形一起转的定向框，四角连成多边形
            const auto toWidget = [&canvasRect, &canvas](const QPointF &canvasPoint)
            { return QPointF{toWidgetPoint(QPoint{qRound(canvasPoint.x()), qRound(canvasPoint.y())}, canvasRect, canvas.logicalSize)}; };

            QPolygonF outline;
            for (const int node: {0, 2, 4, 6})
            {
                outline << toWidget((*frame)[node]);
            }
            QPen outlinePen{GyanisScribe::Gui::kAccentColor, 1.0, Qt::DashLine};
            outlinePen.setCapStyle(Qt::FlatCap);
            painter.setPen(outlinePen);
            painter.setBrush(Qt::NoBrush);
            painter.drawPolygon(outline);

            // 缩放八枚手柄：白底描边的小方块，压在图形上也看得见
            QPen handlePen{GyanisScribe::Gui::kAccentColor, 1.0};
            painter.setPen(handlePen);
            painter.setBrush(Qt::white);
            for (const auto &node: *frame)
            {
                const QPoint widget = toWidget(node).toPoint();
                painter.drawRect(QRect{widget.x() - kHandleSizeWidget / 2, widget.y() - kHandleSizeWidget / 2, kHandleSizeWidget, kHandleSizeWidget});
            }

            // 旋转手柄：上边中点连一条细线到圆点，形状与缩放手柄分开，一眼认得出是「转」不是「拉」
            const QPointF rotatePoint = rotateHandlePointWidget(*frame, canvasRect);
            painter.drawLine(toWidget((*frame)[1]), rotatePoint);
            painter.drawEllipse(rotatePoint, kHandleSizeWidget / 2.0, kHandleSizeWidget / 2.0);
        } else if (const auto bounds = m_engine.selectionBounds(); bounds)
        {
            // 多选（或手柄算不出来的退化）：只画联合虚线框
            QPen outline{GyanisScribe::Gui::kAccentColor, 1.0, Qt::DashLine};
            outline.setCapStyle(Qt::FlatCap);
            painter.setPen(outline);
            painter.setBrush(Qt::NoBrush);
            const auto topLeft     = toWidgetPoint(bounds->topLeft(), canvasRect, canvas.logicalSize);
            const auto bottomRight = toWidgetPoint(bounds->bottomRight(), canvasRect, canvas.logicalSize);
            painter.drawRect(QRect{topLeft, bottomRight}.adjusted(0, 0, 1, 1));
        }

        // 全屏层预览圆角：与交付共用同一份连续曲率路径，只压暗选框角上那一小块
        if (m_frozenStageActive && m_captureCornerRadius > 0 && !dimRect.isEmpty())
        {
            const auto   shape = Core::cornerShapeForRadius(static_cast<qreal>(m_captureCornerRadius));
            QPainterPath outer;
            outer.addRect(QRectF{dimRect});
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.fillPath(outer.subtracted(Core::continuousCornerPath(QRectF{dimRect}, shape)), GyanisScribe::Gui::kCaptureMaskColor);
            painter.setRenderHint(QPainter::Antialiasing, false);
        }
    }

    void AnnotationView::paintCaptureFrame(QPainter &painter, const QRect &canvasRect)
    {
        const auto viewRect = QRect{QPoint{0, 0}, size()};
        // 选择档下才摆抓点；本地裁剪期间抓点跟着窗口边，其余时候跟着画布边
        const bool  drawGrips = (m_localCropping || m_canvasGripsVisible) && (m_frozenStageActive || m_engine.activeTool() == Core::ToolKind::Select);
        const QRect frameRect = m_localCropping ? viewRect : canvasRect;
        paintSelectionFrame(painter, frameRect, viewRect, drawGrips);
    }

    bool AnnotationView::canvasFullyVisible() const
    {
        const auto canvasSize = m_engine.canvas().logicalSize;
        return !canvasSize.isEmpty() && canvasSize.width() <= width() && canvasSize.height() <= height();
    }

    void AnnotationView::refreshCanvasGripHover()
    {
        bool visible = false;
        // 指针没进过视图就不判：开窗时视图会在载入与改尺寸里各算一次，
        // 那时记下的位置只是默认值，按它判会把抓点亮在第一帧上
        if (m_pointerInside && (m_frozenStageActive || m_engine.activeTool() == Core::ToolKind::Select) && canvasFullyVisible())
        {
            const auto grip = Core::gripAt(currentDisplayRect(), m_mousePointWidget, Core::kSelectionGripTolerance);
            visible         = grip != Core::SelectionGrip::None && grip != Core::SelectionGrip::Inside;
        }
        // 状态没变就不重绘：鼠标在画布上逐帧移动，抓点该不该显形大多时候是同一个答案
        if (visible == m_canvasGripsVisible)
        {
            return;
        }
        m_canvasGripsVisible = visible;
        syncStageBorderOverlay();
        update();
    }

    void AnnotationView::resetCanvasGripHover()
    {
        m_pointerInside = false;
        // 位置也挪到抓点容差之外：进入事件先于第一次移动，不清位置的话进窗时会按上一轮的点判
        m_mousePointWidget = QPoint{-Core::kSelectionGripTolerance - 1, -Core::kSelectionGripTolerance - 1};
        refreshCanvasGripHover();
    }

    void AnnotationView::requestCropGeometry(const QRect &geometry)
    {
        m_pendingCropGeometry    = geometry;
        m_hasPendingCropGeometry = true;
        if (!m_dragUpdateTimer.isActive())
        {
            // 第一次立即生效：按下后不该等到下一个节拍才看见窗口动
            m_dragUpdateTimer.start();
            applyPendingCropGeometry();
        }
    }

    void AnnotationView::applyPendingCropGeometry()
    {
        if (!m_hasPendingCropGeometry || window() == nullptr)
        {
            return;
        }
        const QRect geometry       = m_pendingCropGeometry;
        m_hasPendingCropGeometry   = false;
        m_localCropCurrentGeometry = geometry;
        // 窗口左上跟着新边界走，画布按同一位移往左上滚：屏幕上的画面与标注一动都不动
        m_panOffset = geometry.topLeft() - m_localCropOriginalGeometry.topLeft();
        // 贴到屏边时每帧算回同一个矩形：不重复 setGeometry，省掉一次窗口重排
        if (window()->geometry() != geometry)
        {
            window()->setGeometry(geometry);
        }
        // 放大镜随光标与窗口一起走；整窗重绘顺带把上一帧的放大镜从旧位置擦掉
        update();
    }

    void AnnotationView::flushPendingCropGeometry()
    {
        if (m_hasPendingCropGeometry)
        {
            applyPendingCropGeometry();
        }
        stopDragUpdateTimerIfIdle();
    }

    void AnnotationView::commitLocalCrop()
    {
        const QRect original = m_localCropOriginalGeometry;
        m_localCropping      = false;
        setCursor(Qt::ArrowCursor);
        // 松手落在两个节拍之间时最后一帧还没落：先冲刷，交出去的才是光标停下的那一块
        flushPendingCropGeometry();
        const QRect finalRect = m_localCropCurrentGeometry;
        update();
        if (finalRect == original || window() == nullptr)
        {
            // 矩形没变：点一下抓点或往外拉，不算一次裁剪，也不清撤销栈
            return;
        }

        const QRect localRect{finalRect.topLeft() - original.topLeft(), finalRect.size()};
        auto        cropped = Core::cropToLogicalRect(m_engine.canvas(), localRect);
        if (!cropped)
        {
            // 最终矩形始终在原画布内，失败只可能是逻辑/倍比状态已坏：退回原几何，画布不动
            Base::Logger::warning(std::format("本地裁剪失败，窗口退回原几何：{}", cropped.error().message));
            m_panOffset = {};
            window()->setGeometry(original);
            update();
            return;
        }

        // 画布图像按物理像素交回，倍比只走 devicePixelRatio 字段：标在图上会让导出再乘一次倍比
        cropped->image.setDevicePixelRatio(1.0);
        m_engine.recropCanvas(*cropped, -localRect.topLeft());
        window()->resize(finalRect.size());
        window()->move(finalRect.topLeft());
        // 新画布已经和窗口一样大：从左上角看起，不保留裁剪前的滚动量
        m_panOffset = {};
        update();
        emit canvasCropped(localRect);
    }

    void AnnotationView::commitStageSelectionMove()
    {
        Base::CapturedImage frozen;
        frozen.image            = m_frozenImage;
        frozen.logicalSize      = m_frozenLogicalSize;
        frozen.devicePixelRatio = m_frozenDevicePixelRatio;
        frozen.screenName       = m_frozenScreenName;
        frozen.logicalRegion    = QRect{QPoint{0, 0}, m_frozenLogicalSize};

        const QRect localSelection = m_stageSelection.translated(-m_stageScreenOrigin);
        auto        cropped        = Core::cropToLogicalRect(frozen, localSelection);
        if (!cropped)
        {
            // 选框始终夹在冻屏内，失败只可能是冻屏尺寸与倍比记录已坏：保持现状，不动窗口
            Base::Logger::warning(std::format("选框移动后裁不出新画布：{}", cropped.error().message));
            return;
        }

        // 新底图的左上角在冻屏里挪了：图形与撤销历史里存的坐标整体反向平移，屏幕上仍钉在原敏感内容处。
        // 先钉新原点再换底图：rebaseCanvas 同步发 canvasChanged，GPU 层在那次回调里就按新原点重烘。
        const QPoint offset = m_stageCanvasOrigin - m_stageSelection.topLeft();
        m_panOffset         = {};
        m_stageCanvasOrigin = m_stageSelection.topLeft();
        m_engine.rebaseCanvas(*cropped, offset);
        emit selectionCommitted(m_stageSelection);
    }

    void AnnotationView::commitStageSelectionResize()
    {
        const QRect startSelection = m_stageResizeStartSelection;
        const QRect newSelection   = m_stageSelection;
        // 新画布在旧画布里的局部矩形：左脚在起始选框，尺寸取新选框
        const QRect localRect{newSelection.topLeft() - startSelection.topLeft(), newSelection.size()};

        Base::CapturedImage frozen;
        frozen.image            = m_frozenImage;
        frozen.logicalSize      = m_frozenLogicalSize;
        frozen.devicePixelRatio = m_frozenDevicePixelRatio;
        frozen.screenName       = m_frozenScreenName;
        frozen.logicalRegion    = QRect{QPoint{0, 0}, m_frozenLogicalSize};

        const QRect localSelection = newSelection.translated(-m_stageScreenOrigin);
        auto        cropped        = Core::cropToLogicalRect(frozen, localSelection);
        if (!cropped)
        {
            Base::Logger::warning(std::format("缩放选框后裁不出新画布：{}", cropped.error().message));
            return;
        }

        m_panOffset = {};
        // 先钉新原点再换画布：recropCanvas 会同步发 canvasChanged，GPU 层在那次回调里就要按新原点重烘标注纹理；
        // 顺序反了首帧会拿旧原点配新坐标，松手瞬间图形整块跳一个缩放增量，且之后没有重绘机会纠正。
        m_stageCanvasOrigin = newSelection.topLeft();
        // 新画布原点相对旧画布挪了多少，图形坐标就反向挪多少：屏幕位置不变，撤销按现有语义清空
        m_engine.recropCanvas(*cropped, -localRect.topLeft());
        emit selectionCommitted(newSelection);
    }

    void AnnotationView::requestPanOffset(const QPoint &offset)
    {
        m_pendingPanOffset    = offset;
        m_hasPendingPanOffset = true;
        if (!m_dragUpdateTimer.isActive())
        {
            // 第一次立即生效：按下后不该等到下一个节拍才看见画布动
            m_dragUpdateTimer.start();
            applyPendingPanOffset();
        }
    }

    void AnnotationView::applyPendingPanOffset()
    {
        m_hasPendingPanOffset = false;
        m_panOffset           = m_pendingPanOffset;
        clampPanOffset();
        update();
    }

    void AnnotationView::flushPendingPanOffset()
    {
        if (m_hasPendingPanOffset)
        {
            applyPendingPanOffset();
        }
        stopDragUpdateTimerIfIdle();
    }

    void AnnotationView::requestStageSelectionDrag(const QPoint &globalPoint)
    {
        const QRect target = stageSelectionDragTarget(globalPoint);
        // 覆盖层与压暗边不排队：每个移动事件都先挪到最新目标，视图的图形仍按节拍落帧。
        // 原生窗由 syncStageBorderOverlay 在同一事件里同步，不排队，这里不再单独调一次。
        if (m_frozenStageActive && (m_stageResizingSelection || m_stageMovingSelection))
        {
            syncStageBorderOverlay(target);
            if (m_dragUpdateTimer.isActive() && target != m_stageDimSelection)
            {
                // 压暗边与覆盖层同拍：只补旧/新选框的对称差，图形仍等 16ms 节拍
                const QRect oldLocal = m_stageDimSelection.translated(-m_stageScreenOrigin);
                const QRect newLocal = target.translated(-m_stageScreenOrigin);
                m_stageDimSelection  = target;
                update(QRegion{oldLocal}.xored(QRegion{newLocal}));
            }
        }
        if (!m_dragUpdateTimer.isActive())
        {
            // 第一次立即生效：按下后不该等到下一个节拍才看见选框动
            m_dragUpdateTimer.start();
            applyStageSelectionDrag(globalPoint);
            return;
        }
        m_pendingStageSelectionDrag    = globalPoint;
        m_hasPendingStageSelectionDrag = true;
    }

    void AnnotationView::applyPendingStageSelectionDrag()
    {
        m_hasPendingStageSelectionDrag = false;
        applyStageSelectionDrag(std::exchange(m_pendingStageSelectionDrag, QPoint{}));
    }

    void AnnotationView::flushPendingStageSelectionDrag(const QPoint &finalGlobal)
    {
        // 抬起点的坐标比最后一个移动事件新：直接按它落最后一帧，别让选框停在节拍之间
        applyStageSelectionDrag(finalGlobal);
        m_hasPendingStageSelectionDrag = false;
        m_pendingStageSelectionDrag    = QPoint{};
        stopDragUpdateTimerIfIdle();
    }

    QRect AnnotationView::stageSelectionDragTarget(const QPoint &globalPoint) const
    {
        if (m_stageResizingSelection)
        {
            const auto  delta  = globalPoint - m_stageResizeStartGlobal;
            const QRect bounds{m_stageScreenOrigin, m_frozenLogicalSize};
            auto        moved = Core::dragRegionByGrip(m_stageResizeStartSelection, m_stageResizeGrip, delta, bounds);
            return clampToMinimumStageSelection(moved, bounds, m_stageResizeGrip);
        }

        if (m_stageMovingSelection)
        {
            const auto delta = globalPoint - m_stageMoveStartGlobal;
            if (!m_stageMoveMoved && std::abs(delta.x()) + std::abs(delta.y()) <= kCaptureMoveSlop)
            {
                // 几像素的手抖仍按单击：覆盖层也停在原处，别先滑出去再退回来
                return m_stageSelection;
            }
            QRect moved = m_stageMoveStartSelection.translated(delta);
            const QRect bounds{m_stageScreenOrigin, m_frozenLogicalSize};
            const int maxLeft = bounds.left() + bounds.width() - moved.width();
            const int maxTop  = bounds.top() + bounds.height() - moved.height();
            moved.moveLeft(std::clamp(moved.left(), bounds.left(), std::max(bounds.left(), maxLeft)));
            moved.moveTop(std::clamp(moved.top(), bounds.top(), std::max(bounds.top(), maxTop)));
            return moved;
        }

        return m_stageSelection;
    }

    bool AnnotationView::applyStageSelectionDrag(const QPoint &globalPoint)
    {
        if (!m_stageResizingSelection && !m_stageMovingSelection)
        {
            return false;
        }
        const QRect target = stageSelectionDragTarget(globalPoint);
        if (target == m_stageSelection)
        {
            return false;
        }
        if (m_stageMovingSelection)
        {
            // 移动期间不动画布原点：图形钉在冻屏的屏幕原处，提交时随底图一起搬坐标系
            m_stageMoveMoved = true;
        }
        // 缩放与移动期间画布原点都不动：新露出来的那块先压暗，图形钉在屏幕原处
        m_stageSelection    = target;
        m_stageDimSelection = target;
        // ponytail: 整视图重绘换取“任何旧边框/抓点/浮层旧位置都不残留”；
        // 4K 大选区快速拖动若实测掉帧，再按“新旧边框环 + 浮层旧区域”收敛脏区。
        update();
        // 原生窗与回退覆盖层都在这里同步跟手；原生窗失败时也在这里回退
        syncStageBorderOverlay();
        emit stageSelectionMoved(target);
        return true;
    }

    void AnnotationView::syncStageBorderOverlay()
    {
        if (m_stageBorderOverlay == nullptr)
        {
            return;
        }
        if (!m_frozenStageActive)
        {
            m_stageBorderOverlay->hide();
            return;
        }
        m_stageBorderOverlay->setGeometry(rect());
        syncStageBorderOverlay(m_stageDimSelection);
    }

    void AnnotationView::warnStageBorderFallback()
    {
        if (m_stageBorderFallbackWarned)
        {
            return;
        }
        m_stageBorderFallbackWarned = true;
        // 一轮只记一条：失败后本阶段不再重试，别让每帧拖动把日志刷满
        Base::Logger::warning("原生分层边框窗口不可用或上屏失败，回退到透明子控件覆盖层");
    }

#ifdef Q_OS_WIN
    void AnnotationView::prepareGpuStage()
    {
        if (m_gpuStagePresenter != nullptr)
        {
            m_gpuStagePresenter->release();
            m_gpuStagePresenter.reset();
        }
        m_gpuStageActive = false;
        if (m_gpuStageFailureForTesting)
        {
            return;
        }
        QWidget *annotationWindow = window();
        if (annotationWindow == nullptr || annotationWindow->screen() == nullptr)
        {
            failGpuStage();
            return;
        }
        const QRect screenGeometry = annotationWindow->screen()->geometry();
        const qreal dpr           = annotationWindow->devicePixelRatioF();
        auto        presenter     = std::make_unique<StageGpuPresenter>();
        if (!presenter->prepare(screenGeometry, dpr, *annotationWindow))
        {
            failGpuStage();
            return;
        }
        m_gpuStagePresenter   = std::move(presenter);
        m_gpuStageActive      = true;
        m_gpuAnnotationsDirty = true;
        // 先交一帧再谈 show：窗口已经可见时 GPU 窗立刻贴到标注窗下面
        if (!refreshGpuStageFrame(m_stageDimSelection, true))
        {
            // 失败时 refresh 已经收掉 GPU 层；这里只负责不再 show 一扇没有内容的窗
            return;
        }
        if (annotationWindow->isVisible() && !m_gpuStagePresenter->show())
        {
            failGpuStage();
        }
    }

    bool AnnotationView::refreshGpuStageFrame(const QRect &globalSelection, const bool rebuildAnnotations)
    {
        if (m_gpuStagePresenter == nullptr || !m_gpuStageActive)
        {
            return false;
        }
        qreal dpr = devicePixelRatioF();
        if (!std::isfinite(dpr) || dpr <= 0.0)
        {
            dpr = 1.0;
        }
        // 屏切换/窗口搬家后倍比会变：纹理按物理像素建，倍比不对就得换图，否则图形会糊
        const bool dprChanged = m_gpuAnnotations.isNull() || std::abs(m_gpuAnnotations.devicePixelRatio() - dpr) > 0.001;
        // 整建只有三种来由：画布/引擎内容变了（m_gpuAnnotationsDirty）、倍比变了、或调用方明确要求
        if (rebuildAnnotations || m_gpuAnnotationsDirty || dprChanged)
        {
            rebuildGpuAnnotations();
        }
        const QRect localSelection = globalSelection.translated(-m_stageScreenOrigin);
        // dim 为空在 GPU 侧表示「整窗压暗」，这里绝不能让空选框把整块屏幕压黑
        const QRect localBounds{QPoint{0, 0}, m_frozenLogicalSize};
        QRect       localDim = localSelection.intersected(localBounds);
        if (localDim.isEmpty())
        {
            localDim = localBounds;
        }
        Platform::Windows::GpuStageFrame frame;
        frame.frozen = m_frozenImage;
        frame.annotations = m_gpuAnnotations;
        frame.annotationsRevision = m_gpuAnnotationsRevision;
        frame.annotationsDirtyPixels = m_gpuAnnotationsPendingDirtyPixels;
        // 纹理画在画布局部坐标里，原点单独递：拖边框时原点钉住，图形才不会跟着边框滑
        frame.canvasOrigin  = canvasDisplayRect().topLeft();
        frame.selection     = localSelection;
        frame.dim           = localDim;
        frame.gripsVisible  = m_canvasGripsVisible;
        frame.maskColor     = kCaptureMaskColor;
        frame.accentColor   = kAccentColor;
        frame.gripFillColor = kCaptureHintBackgroundColor;
        frame.cornerRadius  = m_captureCornerRadius;
        if (!m_gpuStagePresenter->updateFrame(frame))
        {
            failGpuStage();
            return false;
        }
        // 这一版的改动已经交给 GPU；下一版再从空并集开始记
        m_gpuAnnotationsPendingDirtyPixels = {};
        return true;
    }

    void AnnotationView::rebuildGpuAnnotations()
    {
        qreal dpr = devicePixelRatioF();
        if (!std::isfinite(dpr) || dpr <= 0.0)
        {
            dpr = 1.0;
        }
        // 纹理只包画布不包整屏：选框移动/缩放只改 canvasOrigin，不必把整屏标注重烘一遍
        const QSize canvasLogicalSize = m_engine.canvas().logicalSize;
        const QSize logicalSize       = canvasLogicalSize.isEmpty() ? size() : canvasLogicalSize;
        const QSize physicalSize{std::max(1, qRound(logicalSize.width() * dpr)), std::max(1, qRound(logicalSize.height() * dpr))};
        QImage      image{physicalSize, QImage::Format_ARGB32_Premultiplied};
        image.setDevicePixelRatio(dpr);
        image.fill(Qt::transparent);
        if (!image.isNull())
        {
            // 只画引擎内容：冻屏、压暗、圆角与选框边框都由 GPU 窗负责，两边各画一半才会叠色。
            // dim 传空：圆角压暗交给 GPU 的 cornerRadius，纹理里不能再压第二层
            QPainter painter{&image};
            paintEngineContent(painter, QRect{QPoint{0, 0}, logicalSize}, QRect{});
        }
        // 每次换新图：GPU 窗按 QImage::cacheKey 判断要不要重传纹理
        m_gpuAnnotations = image;
        ++m_gpuAnnotationsRevision;
        m_gpuAnnotationsPendingDirtyPixels = {};
        m_gpuAnnotationsDirty = false;
        ++m_gpuAnnotationsBuildCount;
    }

    void AnnotationView::repaintGpuAnnotations(const QRect &engineRect)
    {
        qreal dpr = devicePixelRatioF();
        if (!std::isfinite(dpr) || dpr <= 0.0)
        {
            dpr = 1.0;
        }
        const QSize canvasLogicalSize = m_engine.canvas().logicalSize;
        const QSize logicalSize       = canvasLogicalSize.isEmpty() ? size() : canvasLogicalSize;
        const QSize physicalSize{std::max(1, qRound(logicalSize.width() * dpr)), std::max(1, qRound(logicalSize.height() * dpr))};
        // 尺寸/倍比与常驻缓冲对不上时局部坐标已经失效，只能整建；空白缓冲也从整建开始
        if (m_gpuAnnotations.isNull() || m_gpuAnnotations.size() != physicalSize || std::abs(m_gpuAnnotations.devicePixelRatio() - dpr) > 0.001)
        {
            rebuildGpuAnnotations();
            return;
        }
        const QRect logicalBounds{QPoint{0, 0}, logicalSize};
        const QRect dirtyLogical = (engineRect.isEmpty() ? logicalBounds : engineRect.normalized()).intersected(logicalBounds);
        if (dirtyLogical.isEmpty())
        {
            return;
        }
        // 物理脏区取外扩的 floor/ceil：QPainter 按矩阵裁到设备像素，记的块必须把那圈边全包住
        const int left   = static_cast<int>(std::floor(dirtyLogical.left() * dpr));
        const int top    = static_cast<int>(std::floor(dirtyLogical.top() * dpr));
        const int right  = static_cast<int>(std::ceil((dirtyLogical.left() + dirtyLogical.width()) * dpr));
        const int bottom = static_cast<int>(std::ceil((dirtyLogical.top() + dirtyLogical.height()) * dpr));
        const QRect dirtyPixels = QRect{QPoint{left, top}, QPoint{right - 1, bottom - 1}}.intersected(QRect{QPoint{0, 0}, physicalSize});
        if (dirtyPixels.isEmpty())
        {
            return;
        }
        {
            // 只把那块清透明再按原绘制顺序重画（所有图形都走 paintShapes，裁剪让 raster 只碰脏区）：
            // 区域外保留上一版像素，结果与整张重建逐像素一致
            QPainter painter{&m_gpuAnnotations};
            painter.setClipRect(dirtyLogical);
            painter.setCompositionMode(QPainter::CompositionMode_Source);
            painter.fillRect(dirtyLogical, Qt::transparent);
            painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
            paintEngineContent(painter, logicalBounds, QRect{});
        }
        ++m_gpuAnnotationsRevision;
        m_gpuAnnotationsPendingDirtyPixels = m_gpuAnnotationsPendingDirtyPixels.united(dirtyPixels);
        ++m_gpuAnnotationsPartialRepaintCount;
        m_gpuAnnotationsRepaintedPixels += static_cast<quint64>(dirtyPixels.width()) * static_cast<quint64>(dirtyPixels.height());
    }

    void AnnotationView::applyPendingGpuStrokeMove()
    {
        m_hasPendingStrokeMove = false;
        if (!m_stroking || m_gpuStagePresenter == nullptr || !m_gpuStageActive)
        {
            stopDragUpdateTimerIfIdle();
            return;
        }
        const QPoint point = m_pendingStrokePoint;
        const auto   before = m_engine.pendingStrokeBounds();
        m_engine.moveStroke(point);
        m_lastCanvasPoint = point;
        const auto after      = m_engine.pendingStrokeBounds();
        const auto canvasRect = canvasDisplayRect();
        const auto canvasSize = m_engine.canvas().logicalSize;
        QRect      dirty;
        if (before)
        {
            dirty = toWidgetRect(*before, canvasRect, canvasSize);
        }
        if (after)
        {
            dirty = dirty.united(toWidgetRect(*after, canvasRect, canvasSize));
        }
        if (dirty.isEmpty())
        {
            update();
        } else
        {
            update(dirty);
        }
        // 只重绘并上传上一帧画过的预览与这次新旧包围盒的并集；落定图形与画布其余部分原样留在常驻纹理里
        QRect preview = m_gpuPreviewPaintedBounds;
        if (before)
        {
            preview = preview.united(*before);
        }
        if (after)
        {
            preview = preview.united(*after);
        }
        m_gpuPreviewPaintedBounds = after.value_or(QRect{});
        repaintGpuAnnotations(preview);
        if (m_gpuStagePresenter != nullptr && m_gpuStageActive)
        {
            static_cast<void>(refreshGpuStageFrame(m_stageDimSelection, false));
        }
        stopDragUpdateTimerIfIdle();
    }

    void AnnotationView::refreshGpuPendingStrokePreview(const QRect &previousPreview, const quint64 revisionBefore)
    {
        if (m_gpuStagePresenter == nullptr || !m_gpuStageActive)
        {
            return;
        }
        if (m_gpuAnnotationsRevision != revisionBefore)
        {
            // 收笔成功时 canvasChanged 已同步整建并交帧，这里不能再用旧预览区多画一遍
            return;
        }
        QRect dirty = previousPreview;
        const auto after = m_engine.pendingStrokeBounds();
        if (after)
        {
            dirty = dirty.united(*after);
        }
        m_gpuPreviewPaintedBounds = after.value_or(QRect{});
        if (dirty.isEmpty())
        {
            return;
        }
        // 退化被拒/取消/折线又续一个折点都不发 canvasChanged：旧预览必须在这里擦掉或重画
        repaintGpuAnnotations(dirty);
        if (m_gpuStagePresenter != nullptr && m_gpuStageActive)
        {
            static_cast<void>(refreshGpuStageFrame(m_stageDimSelection, false));
        }
    }

    void AnnotationView::failGpuStage()
    {
        if (m_gpuStagePresenter != nullptr)
        {
            m_gpuStagePresenter->release();
            m_gpuStagePresenter.reset();
        }
        m_gpuStageActive      = false;
        m_gpuAnnotations      = {};
        m_gpuAnnotationsDirty = true;
        m_gpuAnnotationsRevision = 0;
        m_gpuAnnotationsPendingDirtyPixels = {};
        m_hasPendingStrokeMove = false;
        if (!m_gpuStageWarned)
        {
            m_gpuStageWarned = true;
            Base::Logger::warning("GPU 单表面不可用或上屏失败，回退到 Qt 阶段层");
        }
        update();
    }
#endif

    void AnnotationView::stopDragUpdateTimerIfIdle()
    {
        // 拖拽/合帧还有任一待落帧（含在途笔迹的最后一处位置）就继续走，全部落完才停表
        bool pending = m_hasPendingCropGeometry || m_hasPendingPanOffset || m_hasPendingStageSelectionDrag;
#ifdef Q_OS_WIN
        pending = pending || m_hasPendingStrokeMove;
        // 在途笔迹靠这拍把后续移动合帧：笔没抬/没取消之前表不能停，否则每个 move 都会立刻落帧
        pending = pending || (m_stroking && m_gpuStageActive);
#endif
        if (!pending)
        {
            m_dragUpdateTimer.stop();
        }
    }

    void AnnotationView::syncStageBorderOverlay(const QRect &globalSelection)
    {
        if (!m_frozenStageActive)
        {
            return;
        }
#ifdef Q_OS_WIN
        if (m_gpuStagePresenter != nullptr && m_gpuStageActive)
        {
            // GPU 层自己画边框与压暗：拖动途中只换几何，标注纹理只在内容真的变了时重建
            static_cast<void>(refreshGpuStageFrame(globalSelection, m_gpuAnnotationsDirty));
            if (m_gpuStagePresenter != nullptr && m_gpuStageActive)
            {
                // 原生窗与子控件都只待命：GPU 层是唯一上屏路径
                if (m_stageBorderWindow != nullptr)
                {
                    m_stageBorderWindow->hide();
                }
                if (m_stageBorderOverlay != nullptr)
                {
                    m_stageBorderOverlay->setGeometry(rect());
                    m_stageBorderOverlay->setSelection(globalSelection.translated(-m_stageScreenOrigin), m_canvasGripsVisible);
                    m_stageBorderOverlay->hide();
                }
                return;
            }
        }
#endif
        // 原生窗是唯一真上屏的路径：明确可用且选框已上屏，回退子控件才退场
        bool nativeShown = false;
        if (m_stageBorderWindow != nullptr)
        {
            if (m_stageBorderWindow->setSelection(globalSelection, m_canvasGripsVisible))
            {
                nativeShown = m_stageBorderWindow->isVisible();
            } else
            {
                // 不可用或上屏失败：收掉原生窗，本轮改由子控件绘制
                warnStageBorderFallback();
                m_stageBorderWindow->hide();
            }
        }
        // 子控件即使藏着也跟着同步：原生窗不可用时它就是回退路径，自擦用例也直接 render 它
        if (m_stageBorderOverlay != nullptr)
        {
            m_stageBorderOverlay->setGeometry(rect());
            m_stageBorderOverlay->setSelection(globalSelection.translated(-m_stageScreenOrigin), m_canvasGripsVisible);
            if (nativeShown)
            {
                m_stageBorderOverlay->hide();
            } else
            {
                m_stageBorderOverlay->show();
                m_stageBorderOverlay->raise();
            }
        }
    }

    void AnnotationView::setSpacePanActive(const bool active)
    {
        m_spacePanActive = active;
    }

    void AnnotationView::clampPanOffset()
    {
        const auto canvasSize = m_engine.canvas().logicalSize;
        // 换了一张画布就从左上角看起：上一张滚到哪里与这一张无关
        if (canvasSize != m_panCanvasSize)
        {
            m_panCanvasSize = canvasSize;
            m_panOffset     = {};
        }
        // 可动范围是画布比视口大出来的那一段：画布更小的轴没有可动范围，固定为零
        m_panOffset.setX(std::clamp(m_panOffset.x(), 0, std::max(0, canvasSize.width() - width())));
        m_panOffset.setY(std::clamp(m_panOffset.y(), 0, std::max(0, canvasSize.height() - height())));
    }

    QPoint AnnotationView::panOffsetForTesting() const noexcept
    {
        return m_panOffset;
    }

    bool AnnotationView::canvasGripsVisibleForTesting() const noexcept
    {
        return m_canvasGripsVisible;
    }

    QRect AnnotationView::canvasDisplayRectForTesting() const
    {
        return currentDisplayRect();
    }

    void AnnotationView::setCaptureCornerRadius(const int logicalRadius)
    {
        const int clamped = std::max(0, logicalRadius);
        if (clamped == m_captureCornerRadius)
        {
            return;
        }
        m_captureCornerRadius = clamped;
        update();
    }

    void AnnotationView::setMagnifierView(const Core::MagnifierView view)
    {
        m_magnifierView = view;
        update();
    }

    QRect AnnotationView::cropMagnifierRectForTesting() const
    {
        return cropMagnifierGeometry().view;
    }

    QRect AnnotationView::cropMagnifierReadoutRectForTesting() const
    {
        return cropMagnifierGeometry().readout;
    }

    QString AnnotationView::cropReadoutTextForTesting() const
    {
        return cropReadoutText();
    }

    QString AnnotationView::cropReadoutText() const
    {
        // 读数报的是「这一块新范围」而不是画布：拖边时用户核对的就是边框落点与成品尺寸。
        // 宽高与原点都取自这一趟裁剪当前的窗口矩形——窗口跟手一起挪，view 自身的 width()/height() 与
        // 鼠标位置都不再是落点。
        const QRect current = m_localCropCurrentGeometry.isValid()
                                      ? m_localCropCurrentGeometry
                                      : QRect{mapToGlobal(QPoint{0, 0}), size()};
        return QStringLiteral("%1×%2  (%3, %4)").arg(current.width()).arg(current.height()).arg(current.x()).arg(current.y());
    }

    AnnotationView::CropMagnifierGeometry AnnotationView::cropMagnifierGeometry() const
    {
        CropMagnifierGeometry geometry;
        // 只有拖抓点时才摆：整体移动时鼠标在图内，放大镜挡住的正是用户要对齐的画面
        if (!m_localCropping || m_localCropGrip == Core::SelectionGrip::None || window() == nullptr)
        {
            return geometry;
        }

        const auto viewOrigin = mapToGlobal(QPoint{0, 0});
        const auto windowRect = window()->geometry();
        const auto bounds     = windowRect.isValid() && !windowRect.isEmpty() ? windowRect : QRect{viewOrigin, size()};
        // 取样源就是当前画布：它铺在窗口左上，边界随裁剪一起收，放大镜看到的都是画布里有的像素
        const auto canvasRect     = currentDisplayRect();
        const auto samplingBounds = QRect{mapToGlobal(canvasRect.topLeft()), canvasRect.size()};
        const auto sampleEdge     = Core::magnifierSampleEdgeFor(m_magnifierView);
        // 窗口比默认的 180 格还小时按短边缩一档：照原尺寸画会被裁成半张，格子就看不清了
        const int  viewEdge = std::max(Core::kMagnifierSampleEdge, std::min({Core::kMagnifierViewEdge, width(), height()}));
        const auto layout   = Core::magnifierLayoutFor(mapToGlobal(m_mousePointWidget), samplingBounds, bounds, sampleEdge > 0 ? sampleEdge : Core::kMagnifierSampleEdge, viewEdge);

        QRect viewRect = layout.viewRect.translated(-viewOrigin);
        // 窗口小于放大镜本身时夹回控件内：夹过之后仍按原取样范围放大，读数与落点不受影响
        viewRect.moveLeft(std::clamp(viewRect.left(), 0, std::max(0, width() - viewRect.width())));
        viewRect.moveTop(std::clamp(viewRect.top(), 0, std::max(0, height() - viewRect.height())));

        // 读数条按文字实际宽度撑开，但不许出控件；下方放不下就翻到插图上方
        QFont readoutFont = font();
        readoutFont.setPointSizeF(std::max<qreal>(GyanisScribe::Gui::kHintFontSize, font().pointSizeF()));
        readoutFont = tabularFont(readoutFont, TextScript::Mixed);
        const QFontMetrics metrics{readoutFont};
        const int          stripWidth = std::clamp(metrics.horizontalAdvance(cropReadoutText()) + 2 * GyanisScribe::Gui::kHintPadding, 1, std::max(1, width()));
        const int          stripLeft  = std::clamp(viewRect.left(), 0, std::max(0, width() - stripWidth));
        int                stripTop   = viewRect.bottom() + kMagnifierPenWidth;
        if (stripTop + kMagnifierStripHeight > height())
        {
            stripTop = std::max(0, viewRect.top() - kMagnifierPenWidth - kMagnifierStripHeight);
        }

        geometry.readout    = QRect{stripLeft, stripTop, stripWidth, kMagnifierStripHeight};
        geometry.source     = layout.sourceRect;
        geometry.sampleEdge = sampleEdge > 0 ? sampleEdge : Core::kMagnifierSampleEdge;
        geometry.cellSize   = layout.cellSize;
        // 「不显示」只收像素插图；读数条照旧留在原位，与截图遮罩那一档同一口径
        if (m_magnifierView != Core::MagnifierView::Off && !m_engine.canvas().image.isNull())
        {
            geometry.view = viewRect;
        }
        return geometry;
    }

    void AnnotationView::paintCropMagnifier(QPainter &painter)
    {
        const auto geometry = cropMagnifierGeometry();
        if (geometry.readout.isEmpty())
        {
            return;
        }

        if (!geometry.view.isEmpty())
        {
            const auto &canvas     = m_engine.canvas();
            const auto  canvasRect = currentDisplayRect();
            const auto  frameRect  = QRect{mapToGlobal(canvasRect.topLeft()), canvasRect.size()};
            const qreal dpr        = canvas.logicalSize.isEmpty() ? 1.0 : static_cast<qreal>(canvas.image.width()) / static_cast<qreal>(canvas.logicalSize.width());
            const auto  cropOrigin = Core::framePixelFor(geometry.source.topLeft(), frameRect, dpr, canvas.image.size());
            const auto  cropSpan   = static_cast<int>(std::lround(geometry.sampleEdge * dpr));
            const auto  cropSize   = QSize{std::clamp(cropSpan, 1, canvas.image.width() - cropOrigin.x()), std::clamp(cropSpan, 1, canvas.image.height() - cropOrigin.y())};

            // 像素格用最近邻放大：Smooth 会把格子糊成一片，放大镜就没有存在的意义了
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing, false);
            painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
            painter.setPen(Qt::NoPen);
            painter.setBrush(Qt::NoBrush);
            painter.drawImage(geometry.view, canvas.image.copy(QRect{cropOrigin, cropSize}));

            painter.setPen(QPen{GyanisScribe::Gui::kAccentColor, kMagnifierPenWidth});
            painter.drawRect(geometry.view);
            painter.setPen(QPen{GyanisScribe::Gui::kCrosshairColor, 1});
            for (auto step = 1; step < geometry.sampleEdge; ++step)
            {
                const auto offset = step * geometry.cellSize;
                painter.drawLine(geometry.view.left() + offset, geometry.view.top(), geometry.view.left() + offset, geometry.view.bottom());
                painter.drawLine(geometry.view.left(), geometry.view.top() + offset, geometry.view.right(), geometry.view.top() + offset);
            }
            painter.restore();
        }

        QFont readoutFont = font();
        readoutFont.setPointSizeF(std::max<qreal>(GyanisScribe::Gui::kHintFontSize, font().pointSizeF()));
        readoutFont = tabularFont(readoutFont, TextScript::Mixed);

        painter.save();
        painter.setPen(Qt::NoPen);
        painter.setBrush(GyanisScribe::Gui::kCaptureHintBackgroundColor);
        painter.drawRect(geometry.readout);
        painter.setFont(readoutFont);
        painter.setPen(GyanisScribe::Gui::kCaptureHintTextColor);
        painter.drawText(geometry.readout.adjusted(GyanisScribe::Gui::kHintPadding, 0, -GyanisScribe::Gui::kHintPadding, 0), Qt::AlignVCenter | Qt::AlignLeft, cropReadoutText());
        painter.restore();
    }

    void AnnotationView::wheelEvent(QWheelEvent *event)
    {
        const auto angle = event->angleDelta();
        const bool shifted = event->modifiers().testFlag(Qt::ShiftModifier);
        // 带 Ctrl/Alt/Meta 的滚轮留给别的意图（贴图缩放/旋转一类），只有不带修饰键的纵向滚轮才调线宽
        const bool plainWheel = event->modifiers() == Qt::NoModifier;
        // 指针必须落在画布上：全屏静止层里视图铺满整屏，压暗区上的裸滚轮不该改线宽
        const bool overCanvas = !m_engine.canvas().logicalSize.isEmpty() && canvasDisplayRect().contains(event->position().toPoint());
        // 滚轮优先级：Shift+纵向始终是横滚平移（看得更细，线宽另有入口）；当前工具吃线宽且指针在画布上时
        // 无修饰键的纵向滚轮改调线宽，不足一格或已到两端也由视图吃掉不平移，免得调宽连带滚动画布；其余情况才平移。
        if (overCanvas && angle.y() != 0 && plainWheel && Core::toolUsesLineWidth(m_engine.activeTool()))
        {
            // 高精度滚轮（触控板）一格可能远小于 120：余量留到下一拍，攒满一格才走一档
            m_widthWheelRemainder += angle.y();
            const int notches = m_widthWheelRemainder / 120;
            if (notches != 0)
            {
                m_widthWheelRemainder -= notches * 120;
                emit widthStepRequested(notches);
            }
            event->accept();
            return;
        }
        m_widthWheelRemainder = 0;
        auto delta = angle;
        // Shift 把纵向滚轮切成横滚：与多数看图工具同一套键位
        if (delta.x() == 0 && shifted)
        {
            delta = QPoint{delta.y(), 0};
        }
        if (delta.isNull())
        {
            QWidget::wheelEvent(event);
            return;
        }

        // 往下滚是往下看：内容跟着滚轮方向走，偏移往反方向加
        const auto steps = QPointF{delta} / 120.0;
        m_panOffset -= QPoint{qRound(steps.x() * kWheelPanStep), qRound(steps.y() * kWheelPanStep)};
        clampPanOffset();
        update();
        event->accept();
    }

    void AnnotationView::resizeEvent(QResizeEvent *event)
    {
        // 视口变了可动范围也跟着变：夹一次，免得停在越界的偏移上
        clampPanOffset();
        // 视口大小决定画布还整不整块看得见，抓点的悬停判定要按新尺寸重算
        refreshCanvasGripHover();
        if (m_stageBorderOverlay != nullptr)
        {
            m_stageBorderOverlay->setGeometry(rect());
        }
        // 原生窗不随视口重建：syncStageBorderOverlay 会按当前选框再对齐一次，失败就回退到子控件
        syncStageBorderOverlay();
        QWidget::resizeEvent(event);
    }

    void AnnotationView::hideEvent(QHideEvent *event)
    {
        QWidget::hideEvent(event);
        // 整个标注窗收起时边框不能留在桌面上；原生窗留着状态，重新显示再摆出来
#ifdef Q_OS_WIN
        // GPU 窗是独立置顶窗：不跟着隐藏就会在桌面上留一帧冻屏
        if (m_gpuStagePresenter != nullptr)
        {
            static_cast<void>(m_gpuStagePresenter->hide());
        }
#endif
        if (m_stageBorderWindow != nullptr)
        {
            m_stageBorderWindow->hide();
        }
        if (m_stageBorderOverlay != nullptr)
        {
            m_stageBorderOverlay->hide();
        }
    }

    void AnnotationView::showEvent(QShowEvent *event)
    {
        QWidget::showEvent(event);
        if (!m_frozenStageActive)
        {
            return;
        }
#ifdef Q_OS_WIN
        if (m_gpuStagePresenter != nullptr && m_gpuStageActive)
        {
            // GPU 窗在顶层窗口露面之前不 show：先露脸再压回标注窗正下方，最后补一帧把内容顶上去。
            // 只有帧真的 Present 成功才报首帧；失败在这里回退，Qt 路径的 paintEvent 负责再报
            if (m_gpuStagePresenter->show() && refreshGpuStageFrame(m_stageDimSelection, m_gpuAnnotationsDirty))
            {
                syncStageBorderOverlay();
                if (!m_firstFramePainted)
                {
                    m_firstFramePainted = true;
                    emit firstFramePainted();
                }
                return;
            }
            failGpuStage();
        }
#endif
        // 原生窗可能在顶层窗口露面之前就 show 过：属主显示后要再 show 一次并重新对齐。
        // show 失败会把自己标成不可用，紧接着的 sync 会回退到子控件
        if (m_stageBorderWindow != nullptr && !m_stageBorderWindow->show())
        {
            warnStageBorderFallback();
        }
        syncStageBorderOverlay();
    }

    void AnnotationView::enterEvent(QEnterEvent *event)
    {
        // 指针进来了才允许判抓点：窗口正好开在光标底下时，先到的是这一声
        m_pointerInside = true;
        refreshCanvasGripHover();
        QWidget::enterEvent(event);
    }

    void AnnotationView::leaveEvent(QEvent *event)
    {
        // 光标走了，「离哪条边最近」不再有意义：按「不在视图内」收起来，之后任何重绘都不会把抓点亮回来
        resetCanvasGripHover();
        QWidget::leaveEvent(event);
    }

    void AnnotationView::mousePressEvent(QMouseEvent *event)
    {
        // 按得着就说明指针在视图里：单击不带移动时也要把悬停判定放行
        m_pointerInside = true;
        // 中键或空格加左键是临时抓手：任何工具档下都只平移画布，不落笔、不清选中、不挪窗口
        if (event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && m_spacePanActive))
        {
            m_panDragging        = true;
            m_panDragMoved       = false;
            m_panButton          = event->button();
            m_panDragStartGlobal = event->globalPosition().toPoint();
            m_panDragStartOffset = m_panOffset;
            event->accept();
            return;
        }

        if (event->button() != Qt::LeftButton)
        {
            QWidget::mousePressEvent(event);
            return;
        }

        const auto rect   = currentDisplayRect();
        const auto point  = toCanvasPoint(event->pos(), rect, m_engine.canvas().logicalSize);
        m_lastCanvasPoint = point;

        // 手柄先于裁剪抓点：图形手柄可能正落在画布边缘的抓点带里，那一点用户要拉的是图形
        if (const auto handle = handleAt(event->pos()); handle != Core::SelectionHandle::None)
        {
            if (auto begun = m_engine.beginSelectionDrag(handle, point); begun)
            {
                m_handleDragging = true;
            } else
            {
                Base::Logger::warning(std::format("手柄拖动没开场：{}", begun.error().message));
            }
            event->accept();
            return;
        }

        // 再问命中：点中已有图形就选中并准备拖动，点空白才起笔画新的
        if (const auto hit = m_engine.selectionAt(point); hit)
        {
            const auto modifiers = event->modifiers();
            // Ctrl 反选、Shift 加选：都是「改选中集」的意思，不再进拖动
            if (modifiers.testFlag(Qt::ControlModifier) || modifiers.testFlag(Qt::ShiftModifier))
            {
                const auto changed = modifiers.testFlag(Qt::ControlModifier) ? m_engine.toggleSelection(*hit) : m_engine.addToSelection(*hit);
                if (!changed)
                {
                    Base::Logger::warning(std::format("多选没改成：{}", changed.error().message));
                }
                event->accept();
                return;
            }
            // 已经选中着的再按住：保持整组选中并进入拖动——多选之后拖其中任意一条都是整组挪，
            // 塌缩成单选的时机是「按在没选中的图形上」
            const bool alreadySelected = std::any_of(m_engine.selections().begin(), m_engine.selections().end(),
                                                     [hit](const Core::AnnotationSelection &item) { return item.tool == hit->tool && item.shapeIndex == hit->shapeIndex; });
            if (!alreadySelected)
            {
                if (auto selected = m_engine.select(*hit); !selected)
                {
                    Base::Logger::warning(std::format("命中测试给出的图形没能选中：{}", selected.error().message));
                    return;
                }
            }
            // 这一按是一趟新拖动的起点：与上一趟之间要断开撤销合并
            m_engine.beginMoveGesture();
            m_dragging = true;
            update();
            event->accept();
            return;
        }

        // 命中图形之后才轮到画布边界：贴着画布边缘的图形仍可先选中。
        // 只有画布整块看得见时才给抓点；长图与超屏只平移，不裁剪。全屏层的边框走下一条仲裁路。
        if (!m_frozenStageActive && m_engine.activeTool() == Core::ToolKind::Select && canvasFullyVisible() && window() != nullptr)
        {
            const auto grip = Core::gripAt(currentDisplayRect(), event->pos(), Core::kSelectionGripTolerance);
            if (grip != Core::SelectionGrip::None && grip != Core::SelectionGrip::Inside)
            {
                m_localCropping             = true;
                m_localCropGrip             = grip;
                m_localCropStartGlobal      = event->globalPosition().toPoint();
                m_localCropOriginalGeometry = window()->geometry();
                m_localCropCurrentGeometry  = m_localCropOriginalGeometry;
                m_mousePointWidget          = event->pos();
                setCursor(Core::cursorForGrip(grip));
                // 按下就亮出放大镜：拖边最需要读数的是「压住边框那一刻」，不必等第一次移动
                update();
                event->accept();
                return;
            }
        }

        // 全屏层输入仲裁：图形手柄与图形命中之后是选框边框（任意工具），再是框内，最后压暗区吞掉
        if (m_frozenStageActive)
        {
            const auto grip = Core::gripAt(currentDisplayRect(), event->pos(), Core::kSelectionGripTolerance);
            if (grip != Core::SelectionGrip::None && grip != Core::SelectionGrip::Inside)
            {
                m_engine.clearSelection();
                m_hasPendingStageSelectionDrag = false;
                m_pendingStageSelectionDrag    = QPoint{};
                m_stageResizingSelection    = true;
                m_stageResizeGrip           = grip;
                m_stageResizeStartGlobal    = event->globalPosition().toPoint();
                m_stageResizeStartSelection = m_stageSelection;
                setCursor(Core::cursorForGrip(grip));
                event->accept();
                return;
            }
            if (grip == Core::SelectionGrip::Inside)
            {
                if (m_engine.activeTool() == Core::ToolKind::Select)
                {
                    // 选中状态先留着：这一按可能是拖动选框（换底图后选中与历史都要还在）；
                    // 没挪动的单击才在松手时清掉，与以前一致。
                    m_mousePointWidget        = event->pos();
                    m_hasPendingStageSelectionDrag = false;
                    m_pendingStageSelectionDrag    = QPoint{};
                    m_stageMovingSelection    = true;
                    m_stageMoveMoved          = false;
                    m_stageMoveStartGlobal    = event->globalPosition().toPoint();
                    m_stageMoveStartSelection = m_stageSelection;
                    setCursor(Qt::ClosedHandCursor);
                    event->accept();
                    return;
                }
                // 绘图工具在框内：落到下面的通用起笔路，不是裁剪也不是搬窗
            } else
            {
                // 压暗区：不落笔、不挪选框、不搬窗口
                event->accept();
                return;
            }
        }

        // 点空白：先清掉选中再起笔——选框不该留着指向「刚才那条」
        m_engine.clearSelection();
        if (m_engine.activeTool() == Core::ToolKind::Select)
        {
            m_mousePointWidget = event->pos();
            const auto canvasSize = m_engine.canvas().logicalSize;
            if (canvasSize.width() > width() || canvasSize.height() > height())
            {
                // 画布比视口长时窗口本身就是整屏大：这时拖空白是在长图上找位置，改成平移
                m_panDragging        = true;
                m_panDragMoved       = false;
                m_panButton          = Qt::LeftButton;
                m_panDragStartGlobal = event->globalPosition().toPoint();
                m_panDragStartOffset = m_panOffset;
            } else
            {
                // 画布整块看得见：拖空白是搬窗口；没挪过手抖阈值仍按单击清选中
                m_windowMovePending     = true;
                m_windowMoving          = false;
                m_windowMoveStartGlobal = event->globalPosition().toPoint();
            }
            event->accept();
            return;
        }
        m_engine.beginStroke(point);
        m_stroking = true;
#ifdef Q_OS_WIN
        // 折线续折点不发 canvasChanged：这一段预览也要补进常驻纹理，旧尾巴不能留
        if (m_gpuStagePresenter != nullptr && m_gpuStageActive)
        {
            const quint64 revisionBefore = m_gpuAnnotationsRevision;
            refreshGpuPendingStrokePreview(m_gpuPreviewPaintedBounds, revisionBefore);
        }
#endif

        // 文字工具的图形要有内容才算成立，所以起笔之后立刻摆输入框，由输入框提交而不是抬笔提交
        if (m_engine.activeTool() == Core::ToolKind::Text)
        {
            m_awaitingText = true;
            openTextEditor(point, QString{}, false);
        }
        event->accept();
    }

    void AnnotationView::mouseMoveEvent(QMouseEvent *event)
    {
        // 收得到移动就说明指针在视图里：抓点的悬停判定从这一帧起才有意义
        m_pointerInside    = true;
        m_mousePointWidget = event->pos();
        refreshCanvasGripHover();

        if (m_panDragging)
        {
            const auto delta = event->globalPosition().toPoint() - m_panDragStartGlobal;
            if (!m_panDragMoved)
            {
                // 几像素的手抖不算拖：按一下中键不该把画布挪走
                if (std::abs(delta.x()) + std::abs(delta.y()) <= kCaptureMoveSlop)
                {
                    event->accept();
                    return;
                }
                m_panDragMoved = true;
            }
            // 光标往哪儿拖，画面就跟着往哪儿走：偏移与拖动方向相反
            requestPanOffset(m_panDragStartOffset - delta);
            event->accept();
            return;
        }

        const auto rect  = currentDisplayRect();
        const auto point = toCanvasPoint(event->pos(), rect, m_engine.canvas().logicalSize);

        if (m_stageResizingSelection || m_stageMovingSelection)
        {
            // 鼠标事件频率可以远高于 60Hz：这里只记最新位置，由 16ms 节拍统一落帧
            requestStageSelectionDrag(event->globalPosition().toPoint());
            event->accept();
            return;
        }

        if (m_localCropping)
        {
            const auto delta = event->globalPosition().toPoint() - m_localCropStartGlobal;
            // 只接受向内收缩：limit 就是原画布矩形，向外拖时就地夹回同一个矩形
            const auto moved = Core::dragRegionByGrip(m_localCropOriginalGeometry, m_localCropGrip, delta, m_localCropOriginalGeometry);
            requestCropGeometry(clampToMinimumCrop(moved, m_localCropOriginalGeometry, m_localCropGrip));
            event->accept();
            return;
        }

        // 左键按着才算搬窗：悬停只换光标，不搬窗口
        if ((m_windowMovePending || m_windowMoving) && event->buttons().testFlag(Qt::LeftButton))
        {
            const auto global = event->globalPosition().toPoint();
            if (!m_windowMoving)
            {
                // 几像素的手抖仍是单击：清掉选中是原本的行为，不能顺手把窗口挪走
                if (std::abs(global.x() - m_windowMoveStartGlobal.x()) + std::abs(global.y() - m_windowMoveStartGlobal.y()) <= kCaptureMoveSlop)
                {
                    event->accept();
                    return;
                }
                m_windowMoving = true;
                setCursor(Qt::SizeAllCursor);
                emit windowMoveStarted(m_windowMoveStartGlobal);
            }
            emit windowMoveRequested(global);
            event->accept();
            return;
        }

        if (m_frozenStageActive)
        {
            // 全屏层：边框抓点任意工具都认；框内选择档给移动光标，绘图工具给十字，压暗区回到箭头
            const auto grip = Core::gripAt(rect, event->pos(), Core::kSelectionGripTolerance);
            if (grip != Core::SelectionGrip::None && grip != Core::SelectionGrip::Inside)
            {
                setCursor(Core::cursorForGrip(grip));
            } else if (m_engine.activeTool() == Core::ToolKind::Select)
            {
                setCursor(grip == Core::SelectionGrip::Inside ? Qt::SizeAllCursor : Qt::ArrowCursor);
            } else
            {
                setCursor(grip == Core::SelectionGrip::Inside ? Qt::CrossCursor : Qt::ArrowCursor);
            }
        } else if (m_engine.activeTool() == Core::ToolKind::Select)
        {
            // 画布整块看得见时边界上给抓点；长图溢出时左拖是平移，光标提示成抓手
            setCursor(canvasFullyVisible() ? Core::cursorForGrip(Core::gripAt(rect, event->pos(), Core::kSelectionGripTolerance)) : Qt::OpenHandCursor);
        } else
        {
            setCursor(Qt::CrossCursor);
        }

        if (m_stroking)
        {
            // 只重画笔迹扫过的那一块：在途图形不进 contentBounds，整窗重绘在 4K 画布上每移动一次几毫秒
            const auto before = m_engine.pendingStrokeBounds();
#ifdef Q_OS_WIN
            if (m_gpuStagePresenter != nullptr && m_gpuStageActive)
            {
                // 鼠标移动按 16ms 节拍合帧：只留最后一处位置；第一帧立即落，用户马上看得见笔尖
                m_pendingStrokePoint   = point;
                m_hasPendingStrokeMove = true;
                if (!m_dragUpdateTimer.isActive())
                {
                    m_dragUpdateTimer.start();
                    applyPendingGpuStrokeMove();
                }
                event->accept();
                return;
            }
#endif
            m_engine.moveStroke(point);
            m_lastCanvasPoint = point;
            const auto after = m_engine.pendingStrokeBounds();
            // 画笔是按 canvasRect 摆的（冻屏层里画布原点和屏幕上不同），换算要用同一块，别用鼠标事件那个 rect
            const auto canvasRect = canvasDisplayRect();
            const auto canvasSize = m_engine.canvas().logicalSize;
            QRect      dirty;
            if (before)
            {
                dirty = toWidgetRect(*before, canvasRect, canvasSize);
            }
            if (after)
            {
                dirty = dirty.united(toWidgetRect(*after, canvasRect, canvasSize));
            }
            // 并成一块矩形就够：前后两次包围盒本来就叠在一起
            if (dirty.isEmpty())
            {
                update();
            } else
            {
                update(dirty);
            }
            event->accept();
            return;
        }
        if (m_handleDragging)
        {
            // 每次都从开场那份几何重算，失败（那条被撤没了）就安静跳过：拖动途中的报错只会刷屏
            if (auto dragged = m_engine.updateSelectionDrag(point, selectionDragModifiersOf(event->modifiers())); dragged)
            {
                update();
            }
            m_lastCanvasPoint = point;
            event->accept();
            return;
        }
        if (m_dragging)
        {
            if (auto moved = m_engine.moveSelectionBy(point - m_lastCanvasPoint); moved)
            {
                m_lastCanvasPoint = point;
                update();
            }
            event->accept();
            return;
        }
        QWidget::mouseMoveEvent(event);
    }

    void AnnotationView::cancelWindowMove()
    {
        if (!m_windowMovePending && !m_windowMoving)
        {
            return;
        }
        m_windowMovePending = false;
        m_windowMoving      = false;
        setCursor(Qt::ArrowCursor);
    }

    void AnnotationView::cancelInterruptedDrags()
    {
        if (m_stageResizingSelection || m_stageMovingSelection)
        {
            // 失活时收不到抬起：先把最后一个待落帧落下来，再按当前落点提交
            if (m_hasPendingStageSelectionDrag)
            {
                applyPendingStageSelectionDrag();
            }
            stopDragUpdateTimerIfIdle();
            m_stageDimSelection = m_stageSelection;
        }
        if (m_panDragging)
        {
            m_panDragging = false;
            // 与松手同一条收口：拖着的一半偏移也要落下，画布停在用户最后看到的位置
            flushPendingPanOffset();
        }
        if (m_localCropping)
        {
            // 与松手同一条收口：按当前矩形提交，失败时内部退回原几何
            commitLocalCrop();
        }
        if (m_stageResizingSelection)
        {
            // 失活时收不到抬起：缩放按当前落点提交，别把标志留给下一轮
            m_stageResizingSelection = false;
            setCursor(Qt::ArrowCursor);
            if (m_stageSelection != m_stageResizeStartSelection)
            {
                commitStageSelectionResize();
            }
        }
        if (m_stageMovingSelection)
        {
            // 失活时收不到抬起：滑到一半的选框按当前落点提交，别把标志留给下一轮
            m_stageMovingSelection = false;
            const bool moved       = m_stageMoveMoved;
            m_stageMoveMoved       = false;
            setCursor(Qt::ArrowCursor);
            if (moved)
            {
                commitStageSelectionMove();
            }
        }
        if (m_handleDragging)
        {
            // 与松手同一条收口：缩放/旋转停在这里，别把标志留给下一轮指针
            m_engine.endSelectionDrag();
            m_handleDragging = false;
        }
        if (m_dragging)
        {
            // 拖动选中项同样按松手收口：这一趟算一步撤销，回来再划不会接着挪
            m_engine.endMoveGesture();
            m_dragging = false;
        }
        if (m_stroking)
        {
            // 输入框开着时与失焦同一条收口：已经敲进去的字不该因为切走就丢掉
            if (m_textEditor != nullptr)
            {
                commitTextEditor();
            } else
            {
                // 笔停在半路：按松手收口，那一笔落在用户最后看到的位置
                const quint64 revisionBefore = m_gpuAnnotationsRevision;
                const QRect   previewBefore  = m_gpuPreviewPaintedBounds;
                if (auto settled = m_engine.endStroke(); !settled)
                {
                    Base::Logger::info(std::format("这一笔没有落成图形：{}", settled.error().message));
                }
                m_stroking = false;
                refreshGpuPendingStrokePreview(previewBefore, revisionBefore);
                stopDragUpdateTimerIfIdle();
            }
        }
    }

    void AnnotationView::mouseReleaseEvent(QMouseEvent *event)
    {
        if (m_panDragging && event->button() == m_panButton)
        {
            m_panDragging = false;
            // 松手落在两个节拍之间时最后一帧还没落：先冲刷，停下来的才是光标停下的那个位置
            flushPendingPanOffset();
            event->accept();
            return;
        }

        if (m_stageResizingSelection)
        {
            // 先按抬起点落最后一帧，再清标志：提交的必须是光标停下的那个选框
            flushPendingStageSelectionDrag(event->globalPosition().toPoint());
            m_stageResizingSelection = false;
            setCursor(Qt::ArrowCursor);
            if (m_stageSelection != m_stageResizeStartSelection)
            {
                commitStageSelectionResize();
            } else
            {
                update(currentDisplayRect());
            }
            event->accept();
            return;
        }

        if (m_stageMovingSelection)
        {
            flushPendingStageSelectionDrag(event->globalPosition().toPoint());
            m_stageMovingSelection = false;
            setCursor(Qt::ArrowCursor);
            if (m_stageMoveMoved)
            {
                m_stageMoveMoved = false;
                commitStageSelectionMove();
            } else
            {
                // 按在选框里没挪动：仍是单击清选中
                m_engine.clearSelection();
                update(currentDisplayRect());
            }
            event->accept();
            return;
        }

        if (event->button() != Qt::LeftButton)
        {
            QWidget::mouseReleaseEvent(event);
            return;
        }

        if (m_localCropping)
        {
            commitLocalCrop();
            event->accept();
            return;
        }

        if (m_windowMovePending || m_windowMoving)
        {
            const bool moved    = m_windowMoving;
            m_windowMovePending = false;
            m_windowMoving      = false;
            if (moved)
            {
                setCursor(Qt::ArrowCursor);
                emit windowMoveFinished();
            }
            event->accept();
            return;
        }

        if (m_handleDragging)
        {
            m_engine.endSelectionDrag();
            m_handleDragging = false;
            event->accept();
            return;
        }

        if (m_dragging)
        {
            // 这一趟拖动到此为止：松手之后的微调与下一趟拖动各自另算一步撤销
            m_engine.endMoveGesture();
            m_dragging = false;
        }
        if (m_ignoreNextRelease)
        {
            // 上一条事件是「双击收笔」：这一下松手不再走 endStroke（在途图形已经落定了）
            m_ignoreNextRelease = false;
            return;
        }
        if (m_stroking)
        {
            // 抬笔点也要当成一次行进：有的拖拽最后一跳只发 release 不发 move，少这一步图形就会停在半路
            const auto released = toCanvasPoint(event->pos(), currentDisplayRect(), m_engine.canvas().logicalSize);
#ifdef Q_OS_WIN
            if (m_gpuStagePresenter != nullptr && m_gpuStageActive && !m_awaitingText)
            {
                // GPU 在途预览：先把节拍里还没落的中间位置收掉（抬笔点就是要落的那一帧），
                // 再只重画旧预览与最终范围；收笔成功由 canvasChanged 整建，不会多烘一遍
                const auto    before         = m_engine.pendingStrokeBounds();
                const quint64 revisionBefore = m_gpuAnnotationsRevision;
                m_hasPendingStrokeMove = false;
                m_engine.moveStroke(released);
                m_lastCanvasPoint = released;
                m_stroking        = false;
                const auto settled     = m_engine.endStroke();
                if (!settled)
                {
                    Base::Logger::info(std::format("这一笔没有落成图形：{}", settled.error().message));
                }
                if (m_gpuAnnotationsRevision == revisionBefore)
                {
                    refreshGpuPendingStrokePreview(m_gpuPreviewPaintedBounds.united(before.value_or(QRect{})), revisionBefore);
                }
                stopDragUpdateTimerIfIdle();
                event->accept();
                return;
            }
#endif
            // 抬笔点若还在节拍里没落，笔迹以这里为准直接补到最后
            m_hasPendingStrokeMove = false;
            m_engine.moveStroke(released);
            m_lastCanvasPoint = released;
            // 文字那一条由输入框收笔，这里收会把还没填内容的图形塞进撤销栈
            if (!m_awaitingText)
            {
                // 画完不自动选中：新图形带虚线框和手柄会压在身上，跟用户还没动手时的样子一样
                if (auto settled = m_engine.endStroke(); !settled)
                {
                    // 退化图形（点一下没拖动）不是错误，报一条 Info 让用户知道为什么没留下东西
                    Base::Logger::info(std::format("这一笔没有落成图形：{}", settled.error().message));
                }
            }
            m_stroking = false;
        }
        event->accept();
    }

    void AnnotationView::openTextEditor(const QPoint &canvasPoint, const QString &initial, const bool reEditing)
    {
        const auto rect   = currentDisplayRect();
        const auto widget = toWidgetPoint(canvasPoint, rect, m_engine.canvas().logicalSize);

        if (m_textEditor != nullptr)
        {
            m_textEditor->deleteLater();
        }

        m_reEditingText = reEditing;
        m_textEditor    = new Gui::TextEdit{Core::CornerRole::Control, this};
        // 样式表按这个名字给它输入类那一档的样子：不挂名字就会落到识别结果区那条宽内边距的规则上
        m_textEditor->setObjectName(QStringLiteral("annotationTextEditor"));
        m_textEditor->setAcceptRichText(false);
        // 只在回车处断行（不软换行）：屏上看到的断行就是成品里的断行，不会多出几处凭空折的行
        m_textEditor->setLineWrapMode(QTextEdit::NoWrap);
        m_textEditor->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_textEditor->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        // Tab 交回界面（与单行时代同解）：在标注里插个制表符没有意义
        m_textEditor->setTabChangesFocus(true);
        m_textEditor->setPlaceholderText(GyanisScribe::Base::uiText("输入文字，按回车键换行，按 Ctrl+回车提交"));
        // 字体与成品同一处拼出：字号、字体族、粗斜体在输入时与提交后才会一致
        const QFont editorFont = m_engine.textInputFont();
        m_textEditor->setFont(editorFont);
        m_textEditor->setPlainText(initial);
        // 重编时光标落到文末，不摆全选：全选之下按个回车就把原文整段替成一个换行，
        // 而多行编辑里「接着往下写一行」才是重开这一格的正事；要整段换掉按 Ctrl+A 自选
        m_textEditor->moveCursor(QTextCursor::End);
        // 宽度夹在显示区内：贴着右边缘点下的文字框不该跑到画布外面去
        const auto width = std::min(kTextEditorWidth, std::max(40, rect.right() - widget.x()));
        // 按下点是首行基线；输入框上沿要退一个 ascent 再加文档边距与边框，提交时文字才不会往上跳
        const QFontMetricsF editorMetrics{editorFont};
        const auto          editorTop =
                widget.y() - static_cast<int>(std::ceil(editorMetrics.ascent() + m_textEditor->document()->documentMargin() + static_cast<qreal>(m_textEditor->frameWidth())));
        m_textEditor->setGeometry(widget.x(), editorTop, width, kTextEditorMinimumHeight);
        m_textEditor->show();
        m_textEditor->setFocus();
        resizeTextEditorToContent();

        QObject::connect(m_textEditor, &QTextEdit::textChanged, this, [this] { resizeTextEditorToContent(); });
        // Esc、Ctrl+回车与失焦由本视图的事件过滤器接：QTextEdit 三者都没有对应的信号
        m_textEditor->installEventFilter(this);
    }

    void AnnotationView::resizeTextEditorToContent()
    {
        if (m_textEditor == nullptr)
        {
            return;
        }

        // 按段落数乘行距自己算内容高度：QTextDocument::size() 要等版面算完才准，
        // 而这里刚 setPlainText 完、也还没进事件循环，自己算不会量到一个半成品的值。
        // 只补文档内边距与边框，不计样式表的上下内边距——#annotationTextEditor 那条规则里上下是 0
        const QFontMetricsF editorMetrics{m_textEditor->font()};
        const auto          margin        = m_textEditor->document()->documentMargin();
        const auto          contentHeight = static_cast<int>(std::ceil(editorMetrics.lineSpacing() * static_cast<qreal>(m_textEditor->document()->blockCount()))) +
                                            static_cast<int>(2 * margin) + 2 * m_textEditor->frameWidth() + kTextEditorHeightPad;
        const auto          maximum       = std::max(kTextEditorMinimumHeight, currentDisplayRect().height());
        m_textEditor->resize(m_textEditor->width(), std::clamp(contentHeight, kTextEditorMinimumHeight, maximum));
    }

    void AnnotationView::commitTextEditor()
    {
        if (m_textEditor == nullptr)
        {
            return;
        }

        const QString text      = textWithoutTrailingBlankLines(m_textEditor->toPlainText());
        const bool    reEditing = m_reEditingText;
        closeTextEditor();

        if (reEditing)
        {
            // 改已放下的那一条：走撤销栈，界面不碰图形本体
            if (auto applied = m_engine.setTextOfSelection(text); !applied)
            {
                Base::Logger::warning(std::format("这条文字没能改成：{}", applied.error().message));
            }
            m_reEditingText = false;
            update();
            return;
        }

        // 提交路径：先填内容再收笔，收笔会把这条图形放进撤销栈
        const quint64 revisionBefore = m_gpuAnnotationsRevision;
        const QRect   previewBefore  = m_gpuPreviewPaintedBounds;
        if (auto filled = m_engine.setPendingText(text); !filled)
        {
            Base::Logger::warning(std::format("文字标注没能落定：{}", filled.error().message));
        }
        if (auto settled = m_engine.endStroke(); !settled)
        {
            Base::Logger::info(std::format("这条文字标注是空的，没有留下图形"));
        }
        m_stroking     = false;
        m_awaitingText = false;
        refreshGpuPendingStrokePreview(previewBefore, revisionBefore);
        stopDragUpdateTimerIfIdle();
    }

    void AnnotationView::cancelTextEditor()
    {
        // 重编那一格的 Esc 是「不改了」：原内容一个字都没动，不该去收笔也不该压撤销
        if (m_reEditingText)
        {
            m_reEditingText = false;
            closeTextEditor();
            return;
        }

        // 取消这一条：文本没提交过，引擎会把这条退化图形拒掉——拒掉正是「取消成功」的样子
        const quint64 revisionBefore = m_gpuAnnotationsRevision;
        const QRect   previewBefore  = m_gpuPreviewPaintedBounds;
        if (auto cancelled = m_engine.endStroke(); cancelled)
        {
            Base::Logger::warning("按 Esc 取消文字标注，但引擎仍然收下了一条图形：这条不该走到这里");
        }
        m_stroking     = false;
        m_awaitingText = false;
        refreshGpuPendingStrokePreview(previewBefore, revisionBefore);
        stopDragUpdateTimerIfIdle();
        closeTextEditor();
    }

    void AnnotationView::closeTextEditor()
    {
        if (m_textEditor == nullptr)
        {
            return;
        }

        m_textEditor->deleteLater();
        m_textEditor = nullptr;
    }

    void AnnotationView::abandonStrokeForToolSwitch()
    {
        // 引擎切工具时已撤掉旧工具的在途图形；视图这边若还留着 m_stroking，
        // 下一次移动就会把旧起点喂给新工具，松手还会提交一条谁也没画过的图形。
        closeTextEditor();
        m_stroking             = false;
        m_awaitingText         = false;
        m_reEditingText        = false;
        m_hasPendingStrokeMove = false;
        m_ignoreNextRelease    = false;
        refreshGpuPendingStrokePreview(m_gpuPreviewPaintedBounds, m_gpuAnnotationsRevision);
        stopDragUpdateTimerIfIdle();
        update();
    }

    void AnnotationView::mouseDoubleClickEvent(QMouseEvent *event)
    {
        if (event->button() != Qt::LeftButton)
        {
            QWidget::mouseDoubleClickEvent(event);
            return;
        }

        const auto rect  = currentDisplayRect();
        const auto point = toCanvasPoint(event->pos(), rect, m_engine.canvas().logicalSize);
        const auto hit   = m_engine.selectionAt(point);
        // 有在途笔画或输入框开着时不抢这条双击：那一次按下属于正在输入的那一条
        const bool busy = m_stroking || m_awaitingText || m_textEditor != nullptr;

        // 折线：双击就是「就到这里」。收笔之后还要吞掉随后那一次松手——
        // 那一下在 Qt 的事件序里跟在双击后面，收过笔的在途图形已经不在了，再收一次会报「没有落定」
        if (!busy && m_engine.activeTool() == Core::ToolKind::Polyline)
        {
            if (const auto finished = m_engine.finishPendingStroke(); finished)
            {
                if (auto selected = m_engine.select(*finished); !selected)
                {
                    Base::Logger::warning(std::format("刚收笔的折线没能选中：{}", selected.error().message));
                }
                m_ignoreNextRelease = true;
            } else
            {
                Base::Logger::info(std::format("这次双击没有可收笔的折线：{}", finished.error().message));
            }
            event->accept();
            return;
        }

        if (hit && hit->tool == Core::ToolKind::Text && !busy)
        {
            if (auto selected = m_engine.select(*hit); selected)
            {
                openTextEditor(point, m_engine.textOfSelection().value_or(QString{}), true);
            } else
            {
                Base::Logger::warning(std::format("双击要改的那条文字没能选中：{}", selected.error().message));
            }
            event->accept();
            return;
        }

        QWidget::mouseDoubleClickEvent(event);
    }

    bool AnnotationView::eventFilter(QObject *watched, QEvent *event)
    {
        // 属主窗口失活/激活时同步边框窗：切到别的应用不该把框留在桌面上，切回来要接着摆
        if (watched == window())
        {
            if (event->type() == QEvent::WindowDeactivate)
            {
#ifdef Q_OS_WIN
                // GPU 窗独立置顶：切到别的应用必须收，否则整屏冻屏会盖在别人脸上；
                // 切到自己的工具栏/信息面板不算别的应用，保持展示
                const HWND annotationHwnd = window() != nullptr ? reinterpret_cast<HWND>(window()->winId()) : nullptr;
                if (m_gpuStagePresenter != nullptr && m_gpuStageActive && !stageForegroundBelongsToAnnotation(annotationHwnd))
                {
                    static_cast<void>(m_gpuStagePresenter->hide());
                }
#endif
                if (m_stageBorderWindow != nullptr)
                {
                    m_stageBorderWindow->hide();
                }
                if (m_stageBorderOverlay != nullptr)
                {
                    m_stageBorderOverlay->hide();
                }
            } else if (event->type() == QEvent::WindowActivate && m_frozenStageActive)
            {
#ifdef Q_OS_WIN
                if (m_gpuStagePresenter != nullptr && m_gpuStageActive)
                {
                    // 失活时若切去了别的应用，GPU 窗已经收掉，这里重新露出并压回标注窗下面；
                    // 原生边框窗在 GPU 接管时保持隐藏，别再 show 一下让它闪出来
                    if (m_gpuStagePresenter->show())
                    {
                        syncStageBorderOverlay();
                        return QWidget::eventFilter(watched, event);
                    }
                    failGpuStage();
                }
#endif
                // 回到这一屏先把原生窗摆出去；不可用或显示失败都由 sync 回退到子控件
                if (m_stageBorderWindow != nullptr && !m_stageBorderWindow->show())
                {
                    warnStageBorderFallback();
                }
                syncStageBorderOverlay();
            }
            return QWidget::eventFilter(watched, event);
        }

        if (watched != m_textEditor)
        {
            return QWidget::eventFilter(watched, event);
        }

        if (event->type() == QEvent::KeyPress)
        {
            const auto *key = dynamic_cast<QKeyEvent *>(event);
            if (key->key() == Qt::Key_Escape)
            {
                cancelTextEditor();
                return true;
            }
            // 多行输入里回车只负责换行，提交改由 Ctrl+回车承担；这一格得在 QTextEdit 自己处理之前接，
            // 按晚了换行就先插进去了，提交下来图形尾巴上会多一行空白
            if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) && key->modifiers().testFlag(Qt::ControlModifier))
            {
                commitTextEditor();
                return true;
            }
        }

        // 点到别处（画布、工具栏、别的窗口）就是「就这些字」：与单行时代 QLineEdit 的 editingFinished 同解
        if (event->type() == QEvent::FocusOut)
        {
            commitTextEditor();
        }

        return QWidget::eventFilter(watched, event);
    }

    QPointF AnnotationView::rotateHandlePointWidget(const std::array<QPointF, 8> &frame, const QRect &displayRect) const
    {
        const auto toWidget = [this, &displayRect](const QPointF &canvasPoint)
        { return QPointF{toWidgetPoint(QPoint{qRound(canvasPoint.x()), qRound(canvasPoint.y())}, displayRect, m_engine.canvas().logicalSize)}; };

        // 次序见 Core::SelectionHandle：索引 1 是上边中点、索引 5 是下边中点
        const QPointF topMiddle    = toWidget(frame[1]);
        const QPointF bottomMiddle = toWidget(frame[5]);
        QPointF       direction    = topMiddle - bottomMiddle;
        const qreal   length       = std::hypot(direction.x(), direction.y());
        direction                  = length > 0.0 ? direction / length : QPointF{0.0, -1.0};

        const QPointF candidate = topMiddle + direction * kRotateHandleOffsetWidget;
        if (!QRectF{displayRect}.contains(candidate))
        {
            // 图形贴着上边缘时柄会跑到窗口外：翻到下边，用户还抓得着
            const QPointF flipped = bottomMiddle - direction * kRotateHandleOffsetWidget;
            if (QRectF{displayRect}.contains(flipped))
            {
                return flipped;
            }
        }
        return candidate;
    }

    Core::SelectionHandle AnnotationView::handleAt(const QPoint &widgetPoint) const
    {
        const auto frame = m_engine.selectionFrame();
        if (!frame)
        {
            return Core::SelectionHandle::None;
        }

        const auto            rect         = canvasDisplayRect();
        Core::SelectionHandle best         = Core::SelectionHandle::None;
        qreal                 bestDistance = kHandleHitRadiusWidget;

        const auto consider = [&](const QPointF &candidate, const Core::SelectionHandle handle)
        {
            const qreal distance = std::hypot(candidate.x() - widgetPoint.x(), candidate.y() - widgetPoint.y());
            if (distance <= bestDistance)
            {
                best         = handle;
                bestDistance = distance;
            }
        };

        // 八枚手柄点按 Enum 的次序逐位对应（TopLeft=1 … Left=8）
        for (int node = 0; node < 8; ++node)
        {
            const QPoint widget = toWidgetPoint(QPoint{qRound((*frame)[node].x()), qRound((*frame)[node].y())}, rect, m_engine.canvas().logicalSize);
            consider(QPointF{widget}, static_cast<Core::SelectionHandle>(node + 1));
        }
        consider(rotateHandlePointWidget(*frame, rect), Core::SelectionHandle::Rotate);
        return best;
    }

} // namespace GyanisScribe::Gui
