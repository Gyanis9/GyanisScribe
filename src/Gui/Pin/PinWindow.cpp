#include "Gui/Pin/PinWindow.h"

#include "Core/Annotation/AnnotationEngine.h"
#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Annotation/AnnotationToolbar.h"
#include "Gui/Annotation/AnnotationToolbarBridge.h"
#include "Gui/Annotation/AnnotationToolbarGeometry.h"
#include "Gui/Annotation/AnnotationView.h"
#include "Gui/Annotation/AnnotationWindow.h"
#include "Core/Image/ImageFormat.h"
#include "Core/Image/ClipboardFile.h"
#include "Base/Logger.h"
#include "Core/Image/OutputDecoration.h"
#include "Base/Paths.h"
#include "Base/SizeText.h"
#include "Base/Text.h"
#include "Gui/Pin/ColorCard.h"
#include "Core/Pin/PinLayout.h"
#include "Core/Pin/PinViewFilter.h"
#include "Core/Pick/ColorFormat.h"
#include "Gui/Controls/AppShortcuts.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Resources/IconProvider.h"
#include "Gui/Controls/KeyStep.h"
#include "Gui/Controls/Menu.h"
#include "Gui/Controls/MessageDialog.h"
#include "Platform/IPlatformIntegration.h"
#include "Core/Settings/ISettingsStore.h"
#include "Core/Settings/NamingRules.h"
#include "Core/Settings/OutputStyleRules.h"
#include "Core/Settings/SettingsKeys.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QColorDialog>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QMenu>
#include <QMimeData>
#include <QMovie>
#include <QImageReader>
#include <QInputDialog>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QKeyEvent>

#include <QGuiApplication>
#include <QScreen>
#include <QUrl>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <format>

namespace GyanisScribe::Gui
{
    void applyPinBatchAction(PinWindow &pin, const PinBatchAction action, const bool value)
    {
        switch (action)
        {
            case PinBatchAction::AlwaysOnTop:
                pin.setAlwaysOnTop(value);
                break;
            case PinBatchAction::MouseThrough:
                if (const auto applied = pin.setMouseThrough(value); !applied)
                {
                    // 没能力的平台上穿透这一项在菜单里根本不出现；走到这里仍是能力表与菜单不一致的那条兜底
                    Base::Logger::error(applied.error().message);
                }
                break;
            case PinBatchAction::Thumbnail:
                pin.setThumbnailMode(value);
                break;
            case PinBatchAction::Grayscale:
                pin.setGrayscale(value);
                break;
            case PinBatchAction::Inverted:
                pin.setInverted(value);
                break;
            case PinBatchAction::FlipHorizontal:
                pin.setMirroredHorizontally(value);
                break;
            case PinBatchAction::FlipVertical:
                pin.setMirroredVertically(value);
                break;
        }
    }

    namespace
    {
        /// 手柄边长，逻辑像素
        constexpr double kHandleSize = 10.0;

        /// 边缘改大小的起笔带，逻辑像素：离窗口四边这一格以内都算「按住边」，
        /// 不必正落在那枚小手柄上——那枚方块只有 10 格，对着小图几乎按不中
        constexpr double kEdgeResizeBand = 6.0;

        /// 滚轮一格的缩放倍率
        constexpr double kWheelScaleStep = 1.1;

        /// 滚轮一格转过的角度
        constexpr double kWheelRotationStep = 5.0;

        /// 滚轮一格改变的透明度
        constexpr double kWheelOpacityStep = 0.05;

        /// 键盘一挡转过的角度：滚轮那 5° 是细调，按一次 `R` 要的是「转正一首」
        constexpr double kKeyboardRotationStride = 90.0;

        /**
         * @brief 贴图窗上可换键的那一档
         * @details 标识取自 Gui/Controls/AppShortcuts.h 那份清册：那颗键现在认给谁，设置页与按键上都是同一个读数。
         *          表里的顺序不参与判定——同一窗口里各档的默认那颗互不相同（这一判由 TestAppShortcuts 钉住）。
         */
        struct RebindablePinRow
        {
            std::string_view       token;                     ///< 清册里的标识
            RebindablePinKeyAction action;                    ///< 命中之后走哪个动作
            bool                   allowShiftVariant = false; ///< 认不认「同一颗键多按一个 Shift」那一挡
        };

        constexpr std::array<RebindablePinRow, 6> kRebindablePinRows = {
                RebindablePinRow{"Pin/Thumbnail", RebindablePinKeyAction::Thumbnail},
                RebindablePinRow{"Pin/Rotate", RebindablePinKeyAction::Rotate, true},
                RebindablePinRow{"Pin/FlipHorizontal", RebindablePinKeyAction::FlipHorizontal},
                RebindablePinRow{"Pin/FlipVertical", RebindablePinKeyAction::FlipVertical},
                RebindablePinRow{"Pin/Gray", RebindablePinKeyAction::Gray},
                RebindablePinRow{"Pin/Invert", RebindablePinKeyAction::Invert},
        };

        /// 方向键按住 `Shift` 时一次挪多少格：与标注窗那档粗调同值（一格太慢，几十格会跳过目标）
        constexpr int kKeyboardNudgeStride = 10;

        /// 选中边框与悬停边框的描边宽度
        constexpr int kBorderWidth = 1;

        /// 选进多选集时的边框宽，逻辑像素：比悬停那一圈粗一档，一眼分得出这一组是哪几张
        constexpr int kSelectedBorderWidth = 2;

        /// 贴图的最小边长，逻辑像素：再小就找不到也拖不动
        constexpr double kMinimumEdge = 8.0;

        /// 手柄档对哪一个光标形状：八个档只有三种形状，两条对角各一枚
        Qt::CursorShape resizeCursorFor(const Core::HandleKind handle) noexcept
        {
            switch (handle)
            {
                case Core::HandleKind::TopLeft:
                case Core::HandleKind::BottomRight:
                    return Qt::SizeFDiagCursor;
                case Core::HandleKind::TopRight:
                case Core::HandleKind::BottomLeft:
                    return Qt::SizeBDiagCursor;
                case Core::HandleKind::Top:
                case Core::HandleKind::Bottom:
                    return Qt::SizeVerCursor;
                case Core::HandleKind::Left:
                case Core::HandleKind::Right:
                    return Qt::SizeHorCursor;
            }
            return Qt::ArrowCursor; // 走到这里说明枚举加了新档没配形状
        }

        /// 改完大小之后窗口该摆在哪：抓哪条边就把对面那条钉住，没人抓的那一轴让中心原地不动
        QPoint anchoredTopLeft(const Core::HandleKind handle, const QRect &before, const QRect &after)
        {
            const bool grabsLeft   = handle == Core::HandleKind::Left || handle == Core::HandleKind::TopLeft || handle == Core::HandleKind::BottomLeft;
            const bool grabsRight  = handle == Core::HandleKind::Right || handle == Core::HandleKind::TopRight || handle == Core::HandleKind::BottomRight;
            const bool grabsTop    = handle == Core::HandleKind::Top || handle == Core::HandleKind::TopLeft || handle == Core::HandleKind::TopRight;
            const bool grabsBottom = handle == Core::HandleKind::Bottom || handle == Core::HandleKind::BottomLeft || handle == Core::HandleKind::BottomRight;

            // 横向：抓的是左边就让那一条线跟着走（对面即右边界钉住），抓右边则左边界钉住；
            // QRect 的右边界含最后一格，所以对面那条线在 right()+1 上
            const int left = grabsLeft ? before.right() + 1 - after.width() : grabsRight ? before.left() : (before.left() + before.right() + 1 - after.width()) / 2;
            const int top  = grabsTop ? before.bottom() + 1 - after.height() : grabsBottom ? before.top() : (before.top() + before.bottom() + 1 - after.height()) / 2;
            return {left, top};
        }

        /// 取色读数框：色块边长、字号、内边距与离光标的偏移，都是逻辑像素
        constexpr double kColorReadoutSwatchEdge    = 16.0;
        constexpr int    kColorReadoutFontPointSize = 8;
        constexpr double kColorReadoutPadding       = 4.0;
        constexpr double kColorReadoutOffset        = 14.0;

        /// 按住 Shift 时标注微调一次挪多少格：与标注窗那一档同值
        constexpr int kAnnotateCoarseNudgeStride = 10;

        /// 裁剪框的最小边长，像素：比这还小的框多半是手抖点了一下，不当裁剪
        constexpr int kMinimumCropEdge = 2;

        /// 裁剪模式压暗框外的透明度（0-255）：压太黑看不清框外该不该留，太淡又看不出框在哪
        constexpr int kCropDimAlpha = 120;

        /// 拖放的粗判据：带文件、图像或文本就值得收下再看（细判在落下那一刻做）
        bool dragPayloadIsPinnable(const QMimeData *mime)
        {
            return mime != nullptr && (mime->hasUrls() || mime->hasImage() || mime->hasText());
        }

        /**
         * @brief 取保存贴图与截图的目录：配置里填了就用它，否则用系统图片目录下的那一个
         * @param settings 配置来源
         * @return 可直接写文件的目录
         */
        std::filesystem::path screenshotDirectory(const Core::ISettingsStore &settings)
        {
            const auto configured = settings.stringValue(Core::kPathScreenshot, QString());
            if (!configured.trimmed().isEmpty())
            {
                return Base::Paths::fromDisplayText(configured);
            }
            return Base::Paths::defaultScreenshotDirectory();
        }

        /**
         * @brief 读设置里那一档保存格式与质量
         * @param settings 配置来源
         * @return 成功返回「档位 + 质量」；配置里存了词表外的取值或越界的质量时返回那一格的回绝原因
         * @details 不替用户猜一档：猜错就是把成品按另一种压缩写出去，事后无从找回原样。
         *          PNG 是无损的，质量那一格对它不起作用，交给 Qt 自己忽略。
         *          交回的是档位而不是后缀：装饰那一步要知道这一档带不带透明通道（JPG 垫白）。
         */
        [[nodiscard]] Base::Expected<std::pair<Core::ImageFormat, int>> imageSaveTarget(const Core::ISettingsStore &settings)
        {
            const auto stored = settings.stringValue(Core::kSaveImageFormat, QStringLiteral("Png"));
            const auto format = Core::parseImageFormat(stored);
            if (!format)
            {
                return std::unexpected(format.error());
            }

            const auto quality = settings.intValue(Core::kSaveImageQuality, Core::kDefaultImageQuality);
            if (const auto checked = Core::parseImageQuality(quality); !checked)
            {
                return std::unexpected(checked.error());
            }
            if (!Core::isImageFormatWritable(*format))
            {
                // 编码器没装这一档：说清是格式的问题，别让用户去查目录权限
                return std::unexpected(Base::Error{
                        Base::ErrorCode::PlatformUnsupported,
                        GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("当前环境无法写入「{}」格式。请在设置的「截图」页中改选其他格式。"), stored.toStdString())});
            }
            return std::pair{*format, quality};
        }
    } // namespace

    PinWindow::PinWindow(const QImage &image, Core::ISettingsStore &settings, const Platform::IPlatformIntegration &integration, QWidget *parent) :
        QWidget(parent), m_settings(settings), m_integration(integration)
    {
        // 无边框 + 置顶 + Tool：Tool 让它不进任务栏，贴图是浮在屏幕上的东西，不该占一个窗口条目
        setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
        // 关掉最后一张贴图不等于退出程序：托盘还在，用户只是不要这张图了
        setAttribute(Qt::WA_QuitOnClose, false);
        setMouseTracking(true); // 悬停要亮边框，不追踪就等不到进入事件
        // 阴影留边必须透出桌面：窗口一旦不透明，留边露出的就是浅色窗口底色，贴到桌面上就是一圈白边。
        // 内容与阴影都由 paintEvent 自己画，所以再把系统底色关掉，避免它在透明处补一块。
        setAttribute(Qt::WA_TranslucentBackground, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        // 收拖放：盘上的图片文件、链接与文本拖上来贴成新图（见 dragEnterEvent 与 dropEvent）
        setAcceptDrops(true);

        m_image       = image;
        m_logicalSize = QSizeF(image.width(), image.height());
        if (image.devicePixelRatio() > 1.0)
        {
            m_logicalSize = QSizeF(image.width() / image.devicePixelRatio(), image.height() / image.devicePixelRatio());
        }

        setWindowTitle(GyanisScribe::Base::uiText("智录贴图"));
        setAccessibleName(GyanisScribe::Base::uiText("贴图窗口"));

        // 起点不透明度取自配置。恢复布局那一条之后还会再覆盖一次，
        // 所以每张旧贴图各自的透明度不受这一条影响
        if (const auto parsed = Core::parseOpacityPercentSetting(m_settings.intValue(Core::kPinDefaultOpacity, Core::kDefaultOpacityPercent)); parsed)
        {
            m_opacity = *parsed;
        } else
        {
            Base::Logger::warning(std::format("贴图默认不透明度读不出：{}，本次按完全不透明开始", parsed.error().message));
        }

        applyGeometry();
        setWindowOpacity(m_opacity);
    }

    PinWindow::~PinWindow() = default;

    void PinWindow::setScale(double scale)
    {
        m_scale = Core::clampScale(scale);
        applyGeometry();
        update();
    }

    double PinWindow::scale() const noexcept
    {
        return m_scale;
    }

    void PinWindow::setExactSize(const QSize &size)
    {
        if (m_logicalSize.width() <= 0.0 || m_logicalSize.height() <= 0.0)
        {
            return;
        }

        // 保持长宽比、不拉伸：按宽算，宽没给才按高算。两维都超出缩放区间时由 setScale 夹住
        if (size.width() > 0)
        {
            setScale(size.width() / m_logicalSize.width());
        } else if (size.height() > 0)
        {
            setScale(size.height() / m_logicalSize.height());
        }
    }

    void PinWindow::setRotationDegrees(double degrees)
    {
        m_rotationDegrees = Core::normalizeDegrees(degrees);
        applyGeometry();
        update();
    }

    double PinWindow::rotationDegrees() const noexcept
    {
        return m_rotationDegrees;
    }

    void PinWindow::setMirroredHorizontally(const bool mirrored)
    {
        m_mirroredHorizontally = mirrored;
        update();
    }

    bool PinWindow::mirroredHorizontally() const noexcept
    {
        return m_mirroredHorizontally;
    }

    void PinWindow::setMirroredVertically(const bool mirrored)
    {
        m_mirroredVertically = mirrored;
        update();
    }

    bool PinWindow::mirroredVertically() const noexcept
    {
        return m_mirroredVertically;
    }

    void PinWindow::setGrayscale(const bool grayscale)
    {
        m_grayscale    = grayscale;
        m_viewFiltered = {};
        update();
    }

    bool PinWindow::grayscale() const noexcept
    {
        return m_grayscale;
    }

    void PinWindow::setInverted(const bool inverted)
    {
        m_inverted     = inverted;
        m_viewFiltered = {};
        update();
    }

    bool PinWindow::inverted() const noexcept
    {
        return m_inverted;
    }

    bool PinWindow::isSelected() const noexcept
    {
        return m_selected;
    }

    void PinWindow::setSelected(const bool selected)
    {
        m_selected = selected;
        update();
    }

    void PinWindow::setBackgroundColor(const QColor &color)
    {
        m_backgroundColor = color;
        update();
    }

    QColor PinWindow::backgroundColor() const
    {
        return m_backgroundColor;
    }

    bool PinWindow::isSolo() const noexcept
    {
        return m_soloState;
    }

    void PinWindow::setSoloState(const bool solo)
    {
        m_soloState = solo;
    }

    int PinWindow::selectionCount() const noexcept
    {
        return m_selectionCount;
    }

    void PinWindow::setSelectionCount(const int count)
    {
        m_selectionCount = count;
    }

    const QImage &PinWindow::displayImage() const
    {
        if (!m_grayscale && !m_inverted)
        {
            return m_image;
        }

        // 缓存按「哪一版像素」认：动图每换一帧都会换掉 m_image，cacheKey 跟着变，这里自然重算
        if (m_viewFiltered.isNull() || m_viewFilteredSourceKey != m_image.cacheKey())
        {
            m_viewFiltered          = Core::pinViewFiltered(m_image, m_grayscale, m_inverted);
            m_viewFilteredSourceKey = m_image.cacheKey();
        }
        return m_viewFiltered;
    }

    void PinWindow::setOpacityLevel(double opacity)
    {
        m_opacity = Core::clampOpacity(opacity);
        setWindowOpacity(m_opacity);
    }

    double PinWindow::opacityLevel() const noexcept
    {
        return m_opacity;
    }

    Base::Expected<void> PinWindow::setMouseThrough(bool through)
    {
        if (through && !m_integration.capabilities().clickThrough)
        {
            return std::unexpected(Base::Error{
                    Base::ErrorCode::PlatformUnsupported,
                    GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("{} 不支持鼠标穿透：该功能在当前平台尚未实现。请将贴图移至不影响操作的位置，或降低透明度后从其他位置点击。"),
                                                 m_integration.displayName().toStdString())});
        }

        // 穿透同时去掉焦点接受：吃不到鼠标却又抢走焦点，会让用户的键盘操作莫名失灵。
        // 改标志位后 Qt 要求重新映射窗口才生效，但只有原本在桌上的窗口才该重新 show：
        // 收着的（整桌收起或在别的组）只改标志，否则取消穿透会把隐藏的贴图摆回桌面
        const bool wasVisible = isVisible();
        const auto opaque     = windowFlags() & ~Qt::WindowFlags(Qt::WindowTransparentForInput) & ~Qt::WindowFlags(Qt::NoDropShadowWindowHint);
        setWindowFlags(through ? (opaque | Qt::WindowTransparentForInput) : opaque);
        setFocusPolicy(through ? Qt::NoFocus : Qt::StrongFocus);
        m_mouseThrough = through;
        if (wasVisible)
        {
            show();
        }
        return {};
    }

    bool PinWindow::isMouseThrough() const noexcept
    {
        return m_mouseThrough;
    }

    void PinWindow::setTransparentBackdrop(const Core::TransparentBackdrop mode)
    {
        if (mode == m_transparentBackdrop)
        {
            // 重复设同一档不重映射窗口：那会看得见地闪一下，而什么都没变
            return;
        }
        // 窗口始终是逐像素合成的：阴影留边必须透出桌面。这一档现在只决定内容里
        // 没有图、也没有白板/棋盘的地方画不画主题底色；不再改窗口属性，免得重映射闪一下。
        m_transparentBackdrop = mode;
        update();
    }

    Core::TransparentBackdrop PinWindow::transparentBackdrop() const noexcept
    {
        return m_transparentBackdrop;
    }

    void PinWindow::setAlwaysOnTop(bool pinned)
    {
        m_pinned            = pinned;
        const auto unpinned = windowFlags() & ~Qt::WindowFlags(Qt::WindowStaysOnTopHint);
        // 与穿透同一套写法：改标志要重新映射，但收着的窗口只改标志，别把它摆回桌面
        const bool wasVisible = isVisible();
        setWindowFlags(pinned ? (unpinned | Qt::WindowStaysOnTopHint) : unpinned);
        if (wasVisible)
        {
            show();
        }
    }

    bool PinWindow::isAlwaysOnTop() const noexcept
    {
        return m_pinned;
    }

    void PinWindow::setConcealed(const bool concealed)
    {
        if (concealed)
        {
            hide();
            return;
        }
        // 摆回时要 raise：不压回来的话它落在别的窗口后面，看起来就像没收回来
        show();
        raise();
    }

    bool PinWindow::isConcealed() const noexcept
    {
        return !isVisible();
    }

    Core::ScreenEdge PinWindow::edgeDock() const noexcept
    {
        return m_edgeDock;
    }

    void PinWindow::restoreDockState(const Core::ScreenEdge edge, const bool collapsed)
    {
        // 恢复出来的贴图不欠上一次指针离开时的收起
        m_dockCollapseDeferred = false;
        if (edge == Core::ScreenEdge::None)
        {
            // 不贴边就是没有贴边档：三个字段一起清干净，别留下一块旧屏的可用区
            m_edgeDock      = Core::ScreenEdge::None;
            m_dockCollapsed = false;
            m_dockArea      = {};
            return;
        }

        // 收起态的左上角在屏外，按保存时留下的那条边把露出矩形反推回来：
        // 四条边的换算与 Core::dockedRect 正好相反，条宽必须用同一个常量
        auto revealed = QRect(pos(), size());
        if (collapsed)
        {
            switch (edge)
            {
                case Core::ScreenEdge::Left:
                    revealed.moveLeft(revealed.left() + revealed.width() - Core::kEdgeStripWidth);
                    break;
                case Core::ScreenEdge::Right:
                    revealed.moveLeft(revealed.left() - revealed.width() + Core::kEdgeStripWidth);
                    break;
                case Core::ScreenEdge::Top:
                    revealed.moveTop(revealed.top() + revealed.height() - Core::kEdgeStripWidth);
                    break;
                case Core::ScreenEdge::Bottom:
                    revealed.moveTop(revealed.top() - revealed.height() + Core::kEdgeStripWidth);
                    break;
                case Core::ScreenEdge::None:
                    break;
            }
        }

        // 用露出矩形的中心找屏：收起之后窗口中心也落在屏外，拿它找不到那台显示器
        const QScreen *screen = QGuiApplication::screenAt(revealed.center());
        if (screen == nullptr)
        {
            screen = QGuiApplication::primaryScreen();
        }
        if (screen == nullptr)
        {
            return;
        }
        const QRect area = screen->availableGeometry();
        if (area.isEmpty())
        {
            // 没有可用区就算不出该往哪贴：位置与贴边档都不动，调用方保留保存的几何
            return;
        }

        // 保存的坐标可能来自一块已经不在的屏：自由轴夹回可用区，留下的那条边才点得到。
        // 窗口比可用区还大时上下界会反过来，此时取上界与左界，至少让起点落在屏内
        const int highestTop    = std::max(area.top(), area.bottom() - revealed.height() + 1);
        const int rightmostLeft = std::max(area.left(), area.right() - revealed.width() + 1);
        switch (edge)
        {
            case Core::ScreenEdge::Left:
            case Core::ScreenEdge::Right:
                revealed.moveTop(std::clamp(revealed.top(), area.top(), highestTop));
                break;
            case Core::ScreenEdge::Top:
            case Core::ScreenEdge::Bottom:
                revealed.moveLeft(std::clamp(revealed.left(), area.left(), rightmostLeft));
                break;
            case Core::ScreenEdge::None:
                return;
        }

        m_dockArea      = area;
        m_edgeDock      = edge;
        m_dockCollapsed = collapsed;
        // 恢复是启动时那一下：不摆一段从屏外滑回来的动画
        move(revealed.topLeft());
        applyDockGeometry(false);
    }

    void PinWindow::setEdgeDocked(const bool docked)
    {
        if (!docked)
        {
            // 取消贴边 = 摆回贴上那条边、整张露出来；之后的拖动照旧，拖离屏边就自动脱开
            if (m_edgeDock != Core::ScreenEdge::None)
            {
                m_dockCollapsed = false;
                applyDockGeometry();
            }
            m_edgeDock              = Core::ScreenEdge::None;
            m_dockCollapseDeferred  = false;
            update();
            return;
        }

        // 贴到离当前矩形最近的那条边：菜单那一项与拖着放上去走同一条落地路径
        const auto *screen = QGuiApplication::screenAt(QRectF(pos(), size()).center().toPoint());
        if (screen == nullptr)
        {
            return;
        }
        m_dockArea = screen->availableGeometry();

        const auto rect     = QRect(pos(), size());
        const auto toLeft   = std::abs(rect.left() - m_dockArea.left());
        const auto toRight  = std::abs(m_dockArea.right() - rect.right());
        const auto toTop    = std::abs(rect.top() - m_dockArea.top());
        const auto toBottom = std::abs(m_dockArea.bottom() - rect.bottom());
        auto       nearest  = Core::ScreenEdge::Left;
        auto       best     = toLeft;
        if (toRight < best)
        {
            nearest = Core::ScreenEdge::Right;
            best    = toRight;
        }
        if (toTop < best)
        {
            nearest = Core::ScreenEdge::Top;
            best    = toTop;
        }
        if (toBottom < best)
        {
            nearest = Core::ScreenEdge::Bottom;
        }

        m_edgeDock = nearest;
        // 菜单点「贴边隐藏」就当场收成一条：与拖着放上去的那一路不同——那一路松手时指针还在图上，先露着
        m_dockCollapsed        = true;
        m_dockCollapseDeferred = false;
        applyDockGeometry();
        update();
    }

    const QImage &PinWindow::image() const noexcept
    {
        return m_image;
    }

    void PinWindow::copyToClipboard()
    {
        // 剪贴板带得了透明通道：装饰按「不垫白」来（与标注窗那边同一条规矩）。
        // 这一路本来就静默：复制过没有从别处看得出来，不需要再补一句
        QApplication::clipboard()->setImage(decorateForOutput(m_image, false));
        Base::Logger::info(std::format("贴图已交剪贴板：{}×{} 像素", m_image.width(), m_image.height()));
    }

    void PinWindow::copyAsFileToClipboard()
    {
        // 落在缓存目录下一个专用子目录：这是给剪贴板用的中转文件，不往用户的图片目录里塞；
        // 正因为它只是一份缓存，才显式打开清理，只留最近一批
        if (const auto written = Core::copyImageAsFile(m_image, Base::Paths::cacheDirectory() / "Clipboard", true); !written)
        {
            Base::Logger::warning(std::format("复制为文件没成：{}", written.error().message));
            emit saveFailed(QString::fromStdString(written.error().message));
        }
    }

    QImage PinWindow::decorateForOutput(const QImage &image, const bool fillBackground) const
    {
        const auto border = m_settings.boolValue(Core::kOutputBorder, false);
        const auto shadow = m_settings.boolValue(Core::kOutputShadow, false);
        // 宽与色从同一处读出来的一份参数：贴图保存这一路与标注窗那一头必须拿到同一档，
        // 否则同一张图从两处出去会带出两种边框
        return Core::decorateForOutput(image, border, shadow, fillBackground, Core::readOutputDecorationStyle(m_settings));
    }

    Base::Expected<std::filesystem::path> PinWindow::saveWithDefaultName()
    {
        const auto target = imageSaveTarget(m_settings);
        if (!target)
        {
            // 格式或质量那一格存坏了：不写一个猜出来的文件，原因交回调用方
            return std::unexpected(target.error());
        }

        auto directory = screenshotDirectory(m_settings);
        // 起名按设置里那一格的模板（留空即默认档），撞名时让一次位；
        // 管理器成批写缓存那一路不走这里，那一路按设计就是要覆盖
        const auto fileName = Base::Paths::imageFileName(QDateTime::currentDateTime(), Core::imageFormatExtension(target->first), Core::nameTemplateOrDefault(m_settings));
        const auto unique   = Base::Paths::toDisplayText(Base::Paths::uniqueFilePath(directory, fileName).filename());
        // 右键「保存」是给用户拿走的成品：按外观设置装好饰再写。缓存与布局那一路走 saveToFile（原图），
        // 那些文件是给程序自己读回来的，装过饰下次恢复出来的贴图就多一圈边
        const auto decorated = decorateForOutput(m_image, !Core::imageFormatHasAlpha(target->first));
        if (const auto saved = writeFile(directory, unique, decorated, target->second); !saved)
        {
            return std::unexpected(saved.error());
        }
        return directory;
    }

    Base::Expected<QString> PinWindow::saveToFile(const std::filesystem::path &directory, const QString &fileName, const int quality)
    {
        return writeFile(directory, fileName, m_image, quality);
    }

    Base::Expected<QString> PinWindow::writeFile(const std::filesystem::path &directory, const QString &fileName, const QImage &contents, const int quality)
    {
        if (const auto ensured = Base::Paths::ensureDirectory(directory); !ensured)
        {
            return std::unexpected(ensured.error());
        }

        // 文件名归调用方：右键菜单那一路用 Base::Paths::imageFileName 起名（后缀按设置里那一档），
        // 布局那一路用序号。格式不单独传：Qt 按后缀挑编码器，再传一次格式名就是第二个出处
        const auto filePath = directory / Base::Paths::fromDisplayText(fileName);

        if (!contents.save(Base::Paths::toDisplayText(filePath), nullptr, quality))
        {
            return std::unexpected(Base::Error{Base::ErrorCode::FileWriteFailed,
                                               GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("贴图保存失败：{}。请检查输出目录是否可写，或先将该贴图复制到剪贴板。"),
                                                                            Base::Paths::toDisplayText(filePath).toStdString())});
        }

        Base::Logger::info(std::format("贴图已保存：{}", Base::Paths::toDisplayText(filePath).toStdString()));
        return Base::Paths::toDisplayText(filePath);
    }

    QRect PinWindow::globalRect() const
    {
        return {mapToGlobal(QPoint(0, 0)), size()};
    }

    QRect PinWindow::imageGlobalRect() const
    {
        // 与 applyGeometry 同一套算法：先按「图本身」算出窗口里居中的那块矩形，再换成全屏坐标。
        // 刻意不拿 globalRect() 去抓——那是旋转后的外接框（斜着时比图大一圈），照它抓会把邻居窗口的像素
        // 一起框进这张图；窗口为投影留的那一圈带子也不能算进来，那里面画的是桌面而不是内容
        const auto scaled = m_thumbnail ? QSizeF{m_thumbnailEdge, m_thumbnailEdge} : Core::windowSizeFor(m_logicalSize, m_scale);
        const auto width  = std::max(kMinimumEdge, scaled.width());
        const auto height = std::max(kMinimumEdge, scaled.height());

        const QPointF center = QRectF(QPointF(0.0, 0.0), QSizeF(size())).center();
        const QRectF  local{center - QPointF{width / 2.0, height / 2.0}, QSizeF{width, height}};
        const QRect   aligned = local.toAlignedRect();
        return {aligned.topLeft() + mapToGlobal(QPoint(0, 0)), aligned.size()};
    }

    void PinWindow::setTemporarilyHidden(const bool hidden)
    {
        if (hidden)
        {
            // 记下藏之前它在不在桌上：收着的那一张（整桌收起、或在别的组）本来就不可见，
            // 摆回那一步要是无条件 show()，就把用户刻意收起来的东西摆回了桌面
            m_hiddenForGrab = isVisible();
            hide();
            return;
        }
        if (m_hiddenForGrab)
        {
            show();
            m_hiddenForGrab = false;
        }
    }

    Core::PinState PinWindow::state() const
    {
        Core::PinState state;
        state.position            = globalRect().topLeft();
        state.logicalSize         = m_logicalSize;
        state.scale               = m_scale;
        state.rotationDegrees     = m_rotationDegrees;
        state.opacity             = m_opacity;
        state.group               = m_group;
        state.alwaysOnTop         = m_pinned;
        state.mouseThrough        = m_mouseThrough;
        state.transparentBackdrop = m_transparentBackdrop;
        state.sourceFile          = m_sourceFile;
        state.colorCardHex        = m_colorCardHex;
        state.edgeDock            = m_edgeDock;
        state.dockCollapsed       = m_dockCollapsed;
        return state;
    }


    std::vector<QRectF> PinWindow::handleRects() const
    {
        return Core::handleRects(contentRect(), kHandleSize);
    }

    std::optional<Core::HandleKind> PinWindow::edgeHandleAt(const QPointF &localPoint) const
    {
        // 带子夹到最短那一边的三分之一以内：图小的时候四边的带子会叠到一起，
        // 整张都成了「改大小」就再没有平移的地方
        const auto band       = std::min(kEdgeResizeBand, std::min(width(), height()) / 3.0);
        const bool nearLeft   = localPoint.x() <= band;
        const bool nearRight  = localPoint.x() >= static_cast<double>(width()) - band;
        const bool nearTop    = localPoint.y() <= band;
        const bool nearBottom = localPoint.y() >= static_cast<double>(height()) - band;

        // 角先判：同时贴着两条边的落点要的是「两个方向一起给」，按边判会把它降成一维
        if (nearLeft && nearTop)
        {
            return Core::HandleKind::TopLeft;
        }
        if (nearRight && nearTop)
        {
            return Core::HandleKind::TopRight;
        }
        if (nearRight && nearBottom)
        {
            return Core::HandleKind::BottomRight;
        }
        if (nearLeft && nearBottom)
        {
            return Core::HandleKind::BottomLeft;
        }
        if (nearTop)
        {
            return Core::HandleKind::Top;
        }
        if (nearRight)
        {
            return Core::HandleKind::Right;
        }
        if (nearBottom)
        {
            return Core::HandleKind::Bottom;
        }
        if (nearLeft)
        {
            return Core::HandleKind::Left;
        }
        return {};
    }

    int PinWindow::edgeSnapDistance() const
    {
        const auto stored = m_settings.intValue(GyanisScribe::Core::kPinEdgeSnapDistance, Core::kEdgeSnapTolerance);
        const auto parsed = Core::parseEdgeSnapDistance(stored);
        // 区间判据与设置页共用那一个校验函数。这里不记日志：这条路每帧鼠标移动都要走一次，
        // 同一句话会被刷成一片，把真正有用的现场埋掉；设置页那一格读到时会说一次
        return parsed ? *parsed : Core::kEdgeSnapTolerance;
    }

    std::optional<Core::HandleKind> PinWindow::resizeHandleAt(const QPointF &localPoint) const
    {
        // 设置里「不许拖边改大小」这一档关掉的是这一处：手柄与边带的命中、悬停光标、按下分派都从这条走，
        // 只在按下那一头拦会让光标仍显示「能改大小」而点下去没反应
        if (m_settings.boolValue(GyanisScribe::Core::kPinDisableFrameResize, false))
        {
            return std::nullopt;
        }

        const auto handles = handleRects();
        for (std::size_t index = 0; index < handles.size(); ++index)
        {
            if (handles[index].contains(localPoint))
            {
                return static_cast<Core::HandleKind>(index);
            }
        }
        return edgeHandleAt(localPoint);
    }

    void PinWindow::applyHoverCursor(const QPointF &localPoint)
    {
        // 取色那一档的十字归 setColorPickMode 自己管：抢过来会让光标说「要改大小」而点下去仍是一个色
        if (m_colorPickMode)
        {
            return;
        }

        const auto handle = resizeHandleAt(localPoint);
        if (!handle)
        {
            // 只在已经压过形状时才收回：每次悬停移动都 unsetCursor 会让光标闪一下
            if (cursor().shape() != Qt::ArrowCursor)
            {
                unsetCursor();
            }
            return;
        }
        const auto shape = resizeCursorFor(*handle);
        if (cursor().shape() != shape)
        {
            setCursor(shape);
        }
    }

    void PinWindow::setThumbnailMode(const bool enabled)
    {
        if (m_thumbnail == enabled)
        {
            return;
        }
        m_thumbnail = enabled;
        // 位置保持中心不动：缩一下不该让用户重新找它在哪
        applyGeometry();
        update();
    }

    bool PinWindow::isThumbnailMode() const noexcept
    {
        return m_thumbnail;
    }

    void PinWindow::setThumbnailEdge(const double edge)
    {
        const auto clamped = Core::clampThumbnailEdge(edge);
        if (clamped == m_thumbnailEdge)
        {
            return;
        }
        m_thumbnailEdge = clamped;
        // 只有缩着的时候这一格才看得见：正摊开的那张不该被方块的尺寸挪动分毫
        if (m_thumbnail)
        {
            applyGeometry();
        }
        update();
    }

    double PinWindow::thumbnailEdge() const noexcept
    {
        return m_thumbnailEdge;
    }

    void PinWindow::setGroup(const int group)
    {
        m_group = group < Core::kFirstPinGroup ? Core::kFirstPinGroup : group;
    }

    int PinWindow::group() const noexcept
    {
        return m_group;
    }

    void PinWindow::setGroupChoices(const QVector<int> &groups)
    {
        m_groupChoices = groups;
    }

    void PinWindow::setGroupNames(const QMap<int, QString> &names)
    {
        m_groupNames = names;
    }

    void PinWindow::setColorCard(const std::optional<QColor> &color)
    {
        m_colorCardHex = color.has_value() ? color->name(QColor::HexArgb) : QString{};
    }

    void PinWindow::editColorCard(const QColor &seed)
    {
        const auto chosen = QColorDialog::getColor(seed, this, GyanisScribe::Base::uiText("修改颜色"));
        if (!chosen.isValid())
        {
            return; // 取消是一种正常收场：什么都没发生，也什么都不用说
        }
        applyColorCardChange(chosen);
    }

    void PinWindow::applyColorCardChange(const QColor &color)
    {
        // 条上写的写法跟着设置里那一档走：与读数条、「已复制」那几处同一把尺子，改完不会多出一种写法
        const auto casing = Core::hexCasingOf(m_settings.boolValue(GyanisScribe::Core::kPickHexUppercase, true));
        setColorCard(color);
        replaceContent(Gui::renderColorCard(color, Core::formatColor(color, Core::ColorFormat::Hex, casing)));
    }

    std::optional<QColor> PinWindow::colorCardColor() const noexcept
    {
        if (m_colorCardHex.isEmpty())
        {
            return std::nullopt;
        }
        return QColor{m_colorCardHex};
    }

    void PinWindow::setAnimatedSource(const QString &file)
    {
        m_sourceFile.clear();

        QImageReader reader(file);
        if (file.isEmpty() || !reader.supportsAnimation() || reader.imageCount() < 2)
        {
            // 静图（或读不出）：什么都不做，窗口照旧显示构造时交进来的那一张
            return;
        }

        m_movie = new QMovie(file, QByteArray(), this);
        if (!m_movie->isValid())
        {
            delete m_movie;
            m_movie = nullptr;
            Base::Logger::warning(std::format("动图读不出，这张贴图按静图放着：{}", file.toStdString()));
            return;
        }

        m_sourceFile = file;
        // 帧换了就换手里那张图：绘制、复制与保存读的都是 m_image，一处换全处跟着走
        QObject::connect(m_movie, &QMovie::frameChanged, this,
                         [this]
                         {
                             if (m_movie != nullptr)
                             {
                                 m_image = m_movie->currentImage();
                                 update();
                             }
                         });
        // QMovie 建出来时手里还没有帧：先跳到第 0 帧把它读出来，否则 currentImage() 是空的
        const auto firstFrame = m_movie->jumpToFrame(0) ? m_movie->currentImage() : QImage();
        if (!firstFrame.isNull())
        {
            m_image = firstFrame;
        }
    }

    bool PinWindow::isAnimated() const noexcept
    {
        return m_movie != nullptr;
    }

    bool PinWindow::isAnnotating() const noexcept
    {
        return m_annotating;
    }

    void PinWindow::startAnnotation()
    {
        if (m_annotating || m_cropping)
        {
            return;
        }
        if (m_movie != nullptr)
        {
            // 标注画在一帧上，下一帧就把成品盖掉了：拒绝并说清出路，而不是收下这一轮注定丢掉的改动
            Base::Logger::info("动图不进直接标注：标注会被下一帧盖掉。请先保存成静态图再贴一张来标");
            return;
        }

        // 缩略图态先摆回整张、取色模式先退出：这两种模式下都没有可画的坐标面
        setThumbnailMode(false);
        setColorPickMode(false);

        // 旋转与翻转过的贴图先摆正：标注视图是轴对齐且不镜像的，斜着或翻着的画布铺不平；
        // 退出时两样都恢复。成品记的是图片自己的像素，摆回去之后批注自然跟着图一起转/翻
        m_rotationBeforeAnnotate           = m_rotationDegrees;
        m_mirrorHorizontallyBeforeAnnotate = m_mirroredHorizontally;
        m_mirrorVerticallyBeforeAnnotate   = m_mirroredVertically;
        m_dockCollapsedBeforeAnnotate      = m_dockCollapsed;
        m_dockCollapsed                    = false;
        m_dockCollapseDeferred             = false;
        setRotationDegrees(0.0);
        setMirroredHorizontally(false);
        setMirroredVertically(false);
        applyDockGeometry();

        if (m_annotateEngine == nullptr)
        {
            m_annotateEngine = std::make_unique<Core::AnnotationEngine>();
        }
        Base::CapturedImage canvas;
        canvas.image            = m_image;
        canvas.devicePixelRatio = m_image.devicePixelRatio();
        canvas.logicalSize      = m_logicalSize.toSize();
        canvas.screenName       = QString();
        m_annotateEngine->loadCanvas(std::move(canvas));

        if (m_annotateView == nullptr)
        {
            m_annotateView = new Gui::AnnotationView{*m_annotateEngine, this};
            // 画布上滚轮调线宽：工具栏在同一次 startAnnotation 里随后创建，回调到达时已存在
            connect(m_annotateView, &Gui::AnnotationView::widthStepRequested, this,
                    [this](const int steps)
                    {
                        if (m_annotating && m_annotateToolbar != nullptr)
                        {
                            m_annotateToolbar->stepWidth(steps);
                        }
                    });
        }
        // 视图铺满整窗：此时旋转已归零，窗口框就是画布框
        m_annotateView->setGeometry(contentRect().toRect());
        m_annotateView->show();
        m_annotateView->raise();

        if (m_annotateToolbar == nullptr)
        {
            if (m_icons == nullptr)
            {
                m_icons = std::make_unique<Gui::IconProvider>();
            }
            m_annotateToolbar = new Gui::AnnotationToolbar{m_settings, *m_icons, this};
            // 贴图的直接标注没有隐私审核与批量落笔的宿主：这枚动作按钮留着就是一按没反应的死控件，整枚收起
            m_annotateToolbar->setPrivacyAvailable(false);
            // 美化分享同理：贴图没有美化对话框的宿主，这枚动作按钮也整枚收起
            m_annotateToolbar->setShareAvailable(false);
            // Bug 报告没有报告宿主的接缝：贴图上的直接标注同样收起来
            m_annotateToolbar->setBugReportAvailable(false);
            // 与标注窗同一条摆法：工具栏是独立浮窗，摆在贴图旁边
            m_annotateToolbar->setParent(this, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
            // 与标注窗同一条：工具栏是顶层浮窗，焦点落在子控件后按键需要过滤器接回标注路由
            m_annotateToolbar->installEventFilter(this);
            for (QWidget *child: m_annotateToolbar->findChildren<QWidget *>())
            {
                child->installEventFilter(this);
            }
            m_annotateBridge = std::make_unique<Gui::AnnotationToolbarBridge>(*m_annotateToolbar, *m_annotateEngine, this);
            // 可见段收放让工具栏尺寸变了就重摆一次，钉子仍贴着贴图中心
            QObject::connect(m_annotateToolbar, &Gui::AnnotationToolbar::contextLayoutChanged, this, [this] { placeAnnotateToolbar(); });

            // 四个动作按钮都是「收工并做这件事」：与标注窗里「按下即交出去」同一条形状
            QObject::connect(m_annotateBridge.get(), &Gui::AnnotationToolbarBridge::copyRequested, this,
                             [this]
                             {
                                 finishAnnotation();
                                 copyToClipboard();
                             });
            QObject::connect(m_annotateBridge.get(), &Gui::AnnotationToolbarBridge::saveRequested, this,
                             [this]
                             {
                                 finishAnnotation();
                                 if (const auto saved = saveWithDefaultName(); !saved)
                                 {
                                     Base::Logger::error(saved.error().message);
                                     emit saveFailed(QString::fromStdString(saved.error().message));
                                 }
                             });
            QObject::connect(m_annotateBridge.get(), &Gui::AnnotationToolbarBridge::pinRequested, this,
                             [this]
                             {
                                 finishAnnotation();
                                 emit pinAnotherRequested(m_image);
                             });
            QObject::connect(m_annotateBridge.get(), &Gui::AnnotationToolbarBridge::ocrRequested, this,
                             [this]
                             {
                                 finishAnnotation();
                                 emit ocrRequested(m_image);
                             });
        }

        m_annotateToolbar->adjustSize();
        placeAnnotateToolbar();
        m_annotateToolbar->show();
        m_annotateToolbar->raise();

        m_annotating = true;
        update();
        Base::Logger::info(std::format("贴图进入直接标注：{}×{} 逻辑像素", m_logicalSize.width(), m_logicalSize.height()));
    }

    void PinWindow::placeAnnotateToolbar()
    {
        if (m_annotateToolbar == nullptr)
        {
            return;
        }
        const auto *screen    = QGuiApplication::screenAt(globalRect().center());
        const auto  available = screen != nullptr ? screen->availableGeometry() : QRect{};
        const auto  placed    = Gui::placeToolbar(available, m_annotateToolbar->sizeHint(), globalRect());
        if (placed)
        {
            m_annotateToolbar->setGeometry(placed->frame);
            return;
        }
        // 与标注窗同一条兜底：摆不出来时别让工具栏消失
        Base::Logger::warning(std::format("标注工具栏摆放失败，改用贴图下沿兜底：{}", placed.error().message));
        m_annotateToolbar->move(globalRect().left(), globalRect().bottom() + 1);
    }

    void PinWindow::finishAnnotation()
    {
        if (!m_annotating)
        {
            return;
        }
        m_annotating = false;

        // 收工即烘焙：成品走引擎的导出（与标注窗保存同一条路），画布尺寸不变、逻辑尺寸照旧
        if (m_annotateEngine != nullptr)
        {
            const QImage baked = m_annotateEngine->exportImage();
            if (!baked.isNull())
            {
                m_image = baked;
            }
        }
        if (m_annotateView != nullptr)
        {
            m_annotateView->hide();
        }
        if (m_annotateToolbar != nullptr)
        {
            m_annotateToolbar->hide();
        }
        if (m_annotateView != nullptr)
        {
            m_annotateView->setSpacePanActive(false);
        }

        // 恢复进标注前的那一档：旋转角、翻转与贴边收起态
        m_dockCollapsed = m_dockCollapsedBeforeAnnotate;
        setRotationDegrees(m_rotationBeforeAnnotate);
        setMirroredHorizontally(m_mirrorHorizontallyBeforeAnnotate);
        setMirroredVertically(m_mirrorVerticallyBeforeAnnotate);
        applyDockGeometry();
        update();
    }

    void PinWindow::refreshThemeIcons()
    {
        if (m_annotateToolbar != nullptr)
        {
            m_annotateToolbar->refreshThemeIcons();
        }
    }

    bool PinWindow::isCropping() const noexcept
    {
        return m_cropping;
    }

    std::optional<QRectF> PinWindow::cropRect() const
    {
        if (!m_cropAnchor.has_value() || !m_cropCurrent.has_value())
        {
            return std::nullopt;
        }
        return QRectF(*m_cropAnchor, *m_cropCurrent).normalized();
    }

    void PinWindow::startCropping()
    {
        if (m_cropping || isAnimated() || m_annotating)
        {
            return;
        }

        // 缩略图态先摆回整张、取色模式先退出：这两种模式下都没有可画的坐标面
        setThumbnailMode(false);
        setColorPickMode(false);

        // 裁剪框是轴对齐的：旋转与翻转先摆正（与进标注同一条规矩），退出时恢复
        m_rotationBeforeCrop           = m_rotationDegrees;
        m_mirrorHorizontallyBeforeCrop = m_mirroredHorizontally;
        m_mirrorVerticallyBeforeCrop   = m_mirroredVertically;
        setRotationDegrees(0.0);
        setMirroredHorizontally(false);
        setMirroredVertically(false);
        applyGeometry();

        m_cropping = true;
        m_cropAnchor.reset();
        m_cropCurrent.reset();
        setCursor(Qt::CrossCursor);
        update();
        Base::Logger::info(std::format("贴图进入裁剪：{}×{} 逻辑像素，拖一个框后回车裁到那一块", m_logicalSize.width(), m_logicalSize.height()));
    }

    void PinWindow::cancelInterruptedDrag()
    {
        // 失活或无按键移动：丢掉进行中的手势，但已完成的状态（缩放、位置、裁剪模式与已裁像素）不动
        if (m_annotateView != nullptr)
        {
            m_annotateView->setSpacePanActive(false);
            // 标注视图里的平移、挪窗、裁剪/选择拖拽与在途笔迹同样要收口，否则失活后指针一动会接着拖
            m_annotateView->cancelWindowMove();
            m_annotateView->cancelInterruptedDrags();
        }
        m_draggedHandle.reset();
        m_dragMoved = false;
        m_dragCandidates.clear();
        m_cropAnchor.reset();
        m_cropCurrent.reset();
        if (m_cropping)
        {
            // 裁剪模式保留，只是框作废；光标回到十字，供重新起框
            setCursor(Qt::CrossCursor);
        }
        update();
        settleDeferredDockCollapse();
    }

    void PinWindow::settleDeferredDockCollapse()
    {
        // 手势没结束时收起会让窗口滑走，打断正在做的裁剪/缩放/整窗拖动；
        // 手势在窗外结束后才补上那次收起。
        const bool busy = m_cropping || m_draggedHandle.has_value() || m_dragMoved;
        if (!m_dockCollapseDeferred || busy)
        {
            return;
        }
        m_dockCollapseDeferred = false;
        if (m_edgeDock != Core::ScreenEdge::None && !m_dockCollapsed && !m_annotating)
        {
            m_dockCollapsed = true;
            // 藏起来时不要另起一段弹簧：隐藏中没人推进它
            applyDockGeometry(isVisible());
            update();
        }
    }

    void PinWindow::changeEvent(QEvent *event)
    {
        if (event != nullptr && event->type() == QEvent::WindowDeactivate)
        {
            cancelInterruptedDrag();
        }
        QWidget::changeEvent(event);
    }

    void PinWindow::focusOutEvent(QFocusEvent *event)
    {
        cancelInterruptedDrag();
        QWidget::focusOutEvent(event);
    }

    void PinWindow::keyReleaseEvent(QKeyEvent *event)
    {
        if (m_annotating && event->key() == Qt::Key_Space && !event->isAutoRepeat() && m_annotateView != nullptr)
        {
            m_annotateView->setSpacePanActive(false);
        }
        QWidget::keyReleaseEvent(event);
    }

    bool PinWindow::eventFilter(QObject *watched, QEvent *event)
    {
        if (!m_annotating || m_annotateEngine == nullptr || m_annotateView == nullptr
            || (event->type() != QEvent::KeyPress && event->type() != QEvent::KeyRelease))
        {
            return QWidget::eventFilter(watched, event);
        }
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        const auto route = toolbarKeyRoute(watched, keyEvent, m_annotateEngine->activeTool(), m_settings);
        if (route == ToolbarKeyRoute::PassThrough)
        {
            return QWidget::eventFilter(watched, event);
        }
        QKeyEvent forwarded{event->type(), keyEvent->key(), keyEvent->modifiers(), keyEvent->text(), keyEvent->isAutoRepeat(), static_cast<quint16>(keyEvent->count())};
        if (route == ToolbarKeyRoute::ForwardRelease)
        {
            keyReleaseEvent(&forwarded);
        } else
        {
            keyPressEvent(&forwarded);
        }
        return true;
    }

    void PinWindow::finishCropping(const bool commit)
    {
        if (!m_cropping)
        {
            return;
        }

        const auto rect = cropRect();
        m_cropping      = false;
        m_cropAnchor.reset();
        m_cropCurrent.reset();
        unsetCursor();

        if (commit && rect.has_value())
        {
            if (const auto pixels = Core::imagePixelRect(*rect, contentRect(), m_image.size()); pixels.has_value())
            {
                if (pixels->width() >= kMinimumCropEdge && pixels->height() >= kMinimumCropEdge)
                {
                    m_image        = m_image.copy(*pixels);
                    m_logicalSize  = m_image.devicePixelRatio() > 0.0 ? QSizeF(m_image.width() / m_image.devicePixelRatio(), m_image.height() / m_image.devicePixelRatio())
                                                                      : QSizeF(m_image.size());
                    m_viewFiltered = {};
                    Base::Logger::info(std::format("贴图裁剪完成：留 {}×{} 像素", m_image.width(), m_image.height()));
                } else
                {
                    Base::Logger::info(std::format("这一框太小（{}×{} 像素），没有裁", pixels->width(), pixels->height()));
                }
            }
        }

        // 恢复进裁剪前的旋转与翻转：裁的是像素，摆回去之后用户看到的那一份还是他摆好的样子
        setRotationDegrees(m_rotationBeforeCrop);
        setMirroredHorizontally(m_mirrorHorizontallyBeforeCrop);
        setMirroredVertically(m_mirrorVerticallyBeforeCrop);
        applyGeometry();
        update();
        settleDeferredDockCollapse();
    }

    void PinWindow::replaceContent(const QImage &image)
    {
        // 空图原样留着：拿不到内容时该由调用方说清原因，而不是把这一张贴图刷成空白
        if (image.isNull())
        {
            return;
        }
        // 换底图前先把没做完的会话收掉：未提交的裁剪框属于旧图，留着会套到新图上；
        // 标注的成品先烘焙进旧图（随后会被新内容替换），不让标注工具栏悬在一张已被换掉的图上
        if (m_annotating)
        {
            finishAnnotation();
        }
        if (m_cropping)
        {
            finishCropping(false);
        }

        m_image       = image;
        m_logicalSize = image.devicePixelRatio() > 0.0 ? QSizeF(image.width() / image.devicePixelRatio(), image.height() / image.devicePixelRatio()) : QSizeF(image.size());
        // 视图滤镜作废：灰度/反色那份镜像是照旧图算出来的，留着就会把旧像素的镜像盖在新内容上
        m_viewFiltered = {};
        // 摆位与缩放倍率都不动：换的是「这张图」，不是「这张贴图摆在哪儿」
        applyGeometry();
        update();
    }

    void PinWindow::routeAnnotationKey(QKeyEvent *event)
    {
        if (event->key() == Qt::Key_Space && event->modifiers() == Qt::NoModifier)
        {
            if (!event->isAutoRepeat() && m_annotateView != nullptr)
            {
                m_annotateView->setSpacePanActive(true);
            }
            event->accept();
            return;
        }
        // 序号工具在用时的 `+`/`-`/`0`：与标注窗同一口径（改的是「下一个号」，不动画布）
        if (m_annotateEngine->activeTool() == Core::ToolKind::Number && event->modifiers() == Qt::NoModifier)
        {
            switch (event->key())
            {
                case Qt::Key_Plus:
                case Qt::Key_Equal:
                    if (const auto changed = m_annotateEngine->setNextNumber(m_annotateEngine->nextNumber() + 1); !changed)
                    {
                        Base::Logger::warning(std::format("改下一个序号没成：{}", changed.error().message));
                    }
                    return;
                case Qt::Key_Minus:
                    if (const auto changed = m_annotateEngine->setNextNumber(m_annotateEngine->nextNumber() - 1); !changed)
                    {
                        Base::Logger::warning(std::format("改下一个序号没成：{}", changed.error().message));
                    }
                    return;
                case Qt::Key_0:
                    m_annotateEngine->resetNumbering();
                    return;
                default:
                    break;
            }
        }

        const auto action = Gui::shortcutActionFor(event->key(), event->modifiers());
        switch (action)
        {
            case Gui::ShortcutAction::None:
                break; // 还可能是字母工具键，落到下面那张表
            case Gui::ShortcutAction::Close:
                // Esc 在这里是收工保留：贴图本来就存在，丢弃它不是一个可用的选择
                finishAnnotation();
                return;
            case Gui::ShortcutAction::Undo:
                if (auto undone = m_annotateEngine->undo(); !undone)
                {
                    Base::Logger::info(std::format("撤销没做成：{}", undone.error().message));
                }
                return;
            case Gui::ShortcutAction::Redo:
                if (auto redone = m_annotateEngine->redo(); !redone)
                {
                    Base::Logger::info(std::format("重做没做成：{}", redone.error().message));
                }
                return;
            case Gui::ShortcutAction::NudgeSelection:
            {
                const auto step = Gui::arrowStepFor(event->key());
                if (!step)
                {
                    return;
                }
                const auto stride = event->modifiers().testFlag(Qt::ShiftModifier) ? kAnnotateCoarseNudgeStride : 1;
                if (auto moved = m_annotateEngine->moveSelectionBy(*step * stride); !moved)
                {
                    Base::Logger::info(std::format("微调没做成：{}", moved.error().message));
                }
                return;
            }
            case Gui::ShortcutAction::DeleteSelection:
                if (auto removed = m_annotateEngine->removeSelection(); !removed)
                {
                    Base::Logger::info(std::format("删除没做成：{}", removed.error().message));
                }
                return;
            case Gui::ShortcutAction::CopyShape:
                if (m_annotateEngine->selections().empty())
                {
                    finishAnnotation();
                    copyToClipboard();
                    return;
                }
                if (auto copied = m_annotateEngine->copySelection(); !copied)
                {
                    Base::Logger::info(std::format("复制没做成：{}", copied.error().message));
                }
                return;
            case Gui::ShortcutAction::PasteShape:
                if (auto pasted = m_annotateEngine->pasteClipboard(); !pasted)
                {
                    Base::Logger::info(std::format("粘贴没做成：{}", pasted.error().message));
                }
                return;
            case Gui::ShortcutAction::RaiseSelection:
                if (auto raised = m_annotateEngine->raiseSelection(); !raised)
                {
                    Base::Logger::info(std::format("上移一层没做成：{}", raised.error().message));
                }
                return;
            case Gui::ShortcutAction::LowerSelection:
                if (auto lowered = m_annotateEngine->lowerSelection(); !lowered)
                {
                    Base::Logger::info(std::format("下移一层没做成：{}", lowered.error().message));
                }
                return;
            case Gui::ShortcutAction::BringToFront:
                if (auto fronted = m_annotateEngine->bringSelectionToFront(); !fronted)
                {
                    Base::Logger::info(std::format("置顶没做成：{}", fronted.error().message));
                }
                return;
            case Gui::ShortcutAction::SendToBack:
                if (auto backed = m_annotateEngine->sendSelectionToBack(); !backed)
                {
                    Base::Logger::info(std::format("置底没做成：{}", backed.error().message));
                }
                return;
            case Gui::ShortcutAction::Copy:
                // 与标注窗一致：回车=复制成品并收工；工具栏那个按钮走桥的 copyRequested，同一形状
                finishAnnotation();
                copyToClipboard();
                return;
            case Gui::ShortcutAction::Save:
                finishAnnotation();
                if (const auto saved = saveWithDefaultName(); !saved)
                {
                    Base::Logger::error(saved.error().message);
                    emit saveFailed(QString::fromStdString(saved.error().message));
                }
                return;
            case Gui::ShortcutAction::Pin:
                finishAnnotation();
                emit pinAnotherRequested(m_image);
                return;
            case Gui::ShortcutAction::Ocr:
                finishAnnotation();
                emit ocrRequested(m_image);
                return;
            case Gui::ShortcutAction::Print:
            case Gui::ShortcutAction::Refresh:
                // 贴图上不收这两键：打印没有落纸的去处（成品就是桌上这张），
                // F5 重抓会把正在标注的这张底图从脚下换掉——收工后回贴图本体，F5 走那条刷新路
                break;
        }

        // 字母键切工具：与标注窗读的是同一份键位清册，切完回灌按钮态
        if (const auto tool = Gui::toolShortcutFor(event->key(), event->modifiers(), m_settings); tool)
        {
            // 引擎、按钮态、默认画笔参数由桥一次收齐：只改前两处会让落笔用上一个工具的颜色
            if (auto switched = m_annotateBridge->activateTool(*tool); !switched)
            {
                Base::Logger::info(std::format("工具没换成：{}", switched.error().message));
            }
        }
    }

    void PinWindow::setColorPickMode(const bool enabled)
    {
        if (m_colorPickMode == enabled)
        {
            return;
        }
        m_colorPickMode = enabled;
        // 进来时把在拖的那一手松开：从手柄上按下时「改大小」与「读像素」两种语义会打架
        m_draggedHandle.reset();
        if (enabled)
        {
            setCursor(Qt::CrossCursor);
        } else
        {
            unsetCursor();
        }
        update();
    }

    bool PinWindow::isColorPickMode() const noexcept
    {
        return m_colorPickMode;
    }

    std::optional<QString> PinWindow::hoveredColorText() const
    {
        if (!m_colorPickMode)
        {
            return std::nullopt;
        }
        // 缩略图态不旋转、翻转照常：与绘制用的是同一个口径，不然读数会取到偏一格的颜色
        const auto pixel = Core::imagePixelAt(m_pickPoint, contentRect(), m_image.size(), m_thumbnail ? 0.0 : m_rotationDegrees, m_mirroredHorizontally, m_mirroredVertically);
        if (!pixel)
        {
            return std::nullopt;
        }

        std::string complaint;
        const auto  format = Core::colorFormatOrDefault(m_settings.stringValue(Core::kPickFormat, QStringLiteral("Hex")).toStdString(), complaint);
        if (!complaint.empty())
        {
            // 读数不因坏配置停摆：按 HEX 顶上，原因照旧只进日志（同一句在界面那次取色时会弹给用户）
            Base::Logger::warning(std::format("取色写法读不出：{}，贴图取色按 HEX 顶上", complaint));
        }
        // 读的是显示用的那一份：开了灰度/反色之后，用户看到的就是这个颜色。字母档现读配置，只管 HEX 那一形
        const auto casing = Core::hexCasingOf(m_settings.boolValue(Core::kPickHexUppercase, true));
        return Core::formatColor(displayImage().pixelColor(*pixel), format, casing);
    }

    void PinWindow::setShadowEnabled(const bool enabled)
    {
        if (m_shadowEnabled == enabled)
        {
            return;
        }
        m_shadowEnabled = enabled;
        applyGeometry();
        update();
    }

    bool PinWindow::shadowEnabled() const noexcept
    {
        return m_shadowEnabled;
    }

    void PinWindow::setSmoothScaleEnabled(const bool enabled)
    {
        // 只重画，不动几何：这一档改的是像素怎么铺大，不是这张贴图有多大、摆在哪儿
        if (m_smoothScaleEnabled == enabled)
        {
            return;
        }
        m_smoothScaleEnabled = enabled;
        update();
    }

    bool PinWindow::smoothScaleEnabled() const noexcept
    {
        return m_smoothScaleEnabled;
    }

    void PinWindow::setSnapCandidateProvider(std::function<std::vector<QRect>()> provider)
    {
        m_snapCandidates = std::move(provider);
    }

    void PinWindow::applyGeometry()
    {
        const auto scaled   = m_thumbnail ? QSizeF{m_thumbnailEdge, m_thumbnailEdge} : Core::windowSizeFor(m_logicalSize, m_scale);
        const auto rotation = m_thumbnail ? 0.0 : m_rotationDegrees;
        const auto width    = std::max(kMinimumEdge, scaled.width());
        const auto height   = std::max(kMinimumEdge, scaled.height());

        const QPointF center = QRectF(pos(), size()).center();
        const auto    box    = Core::rotatedBoundingBox(center, QSizeF(width, height), rotation);

        // 窗口阴影：窗口比外接框每边大一圈，投影画在带子里；内容在窗口里居中（见 contentRect），
        // 于是留边出现或消失时内容一个像素都不动。缩略图态不铺——那枚小方块是临时让位用的
        const bool   shadowOn = m_shadowEnabled && !m_thumbnail;
        const QRectF padded   = shadowOn ? box.adjusted(-Core::kShadowMargin, -Core::kShadowMargin, Core::kShadowMargin, Core::kShadowMargin) : box;

        // 尺寸取外接框（有阴影时再套上留边），绘制时按同样的角度转回去：命中、拖动与手柄都落在这个轴对齐框里算
        setGeometry(padded.toAlignedRect());

        // 贴边的那张尺寸变了（缩放、旋转、缩略图）还要按同一条边重排：不然它会被居中算法拉回屏里，
        // 变成一张「贴过边但已经不在边上」的图，收起与展开也没有了依据
        applyDockGeometry();
    }

    void PinWindow::applyDockGeometry(const bool animate)
    {
        if (m_edgeDock == Core::ScreenEdge::None || m_dockArea.isEmpty())
        {
            return;
        }

        // 露出时的目标矩形：按当前尺寸贴齐那条边，另一轴保持现在的中心
        auto revealed = QRect(pos(), size());
        switch (m_edgeDock)
        {
            case Core::ScreenEdge::Left:
                revealed.moveLeft(m_dockArea.left());
                break;
            case Core::ScreenEdge::Right:
                revealed.moveLeft(m_dockArea.right() - revealed.width() + 1);
                break;
            case Core::ScreenEdge::Top:
                revealed.moveTop(m_dockArea.top());
                break;
            case Core::ScreenEdge::Bottom:
                revealed.moveTop(m_dockArea.bottom() - revealed.height() + 1);
                break;
            case Core::ScreenEdge::None:
                return;
        }
        const QRect target = Core::dockedRect(revealed, m_dockArea, m_edgeDock, m_dockCollapsed);
        if (animate)
        {
            animateGeometryTo(target);
        } else
        {
            stopGeometryAnimation();
            setGeometry(target);
        }
    }

    void PinWindow::animateGeometryTo(const QRect &target)
    {
        // 减少动效或已经在目标：直接落位，不建一个立刻要推完的弹簧
        if (!animationsEnabled() || geometry() == target)
        {
            stopGeometryAnimation();
            setGeometry(target);
            return;
        }

        // 快速进出时上一段动画可能还在跑：停掉它并从当前几何重新起算，不从旧起点弹回去
        stopGeometryAnimation();
        m_geometryStart  = geometry();
        m_geometryTarget = target;
        m_geometrySpring = std::make_unique<SpringValue>(this);
        m_geometrySpring->setSpec(kSnapSpring);
        m_geometrySpring->setImmediate(0.0);
        QObject::connect(m_geometrySpring.get(), &SpringValue::valueChanged, this,
                         [this](const qreal progress)
                         {
                             // 四个分量按同一进度在起点与目标之间取整插值，位置与尺寸走同一条公式
                             const auto lerp = [progress](const int start, const int end) { return qRound(start + (end - start) * progress); };
                             setGeometry(QRect{QPoint{lerp(m_geometryStart.x(), m_geometryTarget.x()), lerp(m_geometryStart.y(), m_geometryTarget.y())},
                                               QSize{lerp(m_geometryStart.width(), m_geometryTarget.width()), lerp(m_geometryStart.height(), m_geometryTarget.height())}});
                         });
        m_geometrySpring->animateTo(1.0);
    }

    void PinWindow::stopGeometryAnimation()
    {
        if (m_geometrySpring != nullptr)
        {
            m_geometrySpring->stop();
            m_geometrySpring.reset();
        }
    }

    bool PinWindow::isGeometryAnimationRunning() const noexcept
    {
        return m_geometrySpring != nullptr && m_geometrySpring->isRunning();
    }

    void PinWindow::advanceGeometryAnimationForTesting(const int milliseconds)
    {
        if (m_geometrySpring != nullptr)
        {
            m_geometrySpring->advanceBy(milliseconds);
        }
    }

    int PinWindow::scaledCacheBuildCountForTesting() const noexcept
    {
        return m_scaledBuilds;
    }

    QRectF PinWindow::contentRect() const
    {
        const auto   scaled = m_thumbnail ? QSizeF{m_thumbnailEdge, m_thumbnailEdge} : Core::windowSizeFor(m_logicalSize, m_scale);
        const double width  = std::max(kMinimumEdge, scaled.width());
        const double height = std::max(kMinimumEdge, scaled.height());

        // 画布居中在窗口框里：窗口框是旋转后的外接框，两者中心重合时旋转才不会把图甩出窗口
        const QPointF windowCenter = QRectF(QPointF(0.0, 0.0), QSizeF(size())).center();
        return {windowCenter - QPointF(width / 2.0, height / 2.0), QSizeF(width, height)};
    }

    void PinWindow::paintEvent(QPaintEvent *event)
    {
        Q_UNUSED(event);

        QPainter painter(this);
        // 平滑缩放跟着这一张的档位走：关着时放大画的是硬边像素格，读截图里的小字要的就是这一档
        painter.setRenderHint(QPainter::SmoothPixmapTransform, m_smoothScaleEnabled);
        const bool decorated = underMouse() || m_draggedHandle.has_value() || m_selected;

        const auto content = contentRect();
        painter.translate(content.center());
        // 缩略图态不旋转：一枚小方块里转起来看不清是什么，退出后旋转照旧。翻转不改外框，照常生效
        painter.rotate(m_thumbnail ? 0.0 : m_rotationDegrees);
        // 翻转在旋转之前做：转的是翻好的那一份，与 Core::imagePixelAt 的反变换成对（先反旋转、后反翻转）
        painter.scale(m_mirroredHorizontally ? -1.0 : 1.0, m_mirroredVertically ? -1.0 : 1.0);
        painter.translate(-content.center());

        // 窗口阴影：几圈递减的描边叠出一圈暗晕，贴着内容四外画在留边带子里。排在白板与图像之前——
        // 它是「垫在底下」的那一层，跟着同一套转与翻走
        if (m_shadowEnabled && !m_thumbnail)
        {
            painter.setBrush(Qt::NoBrush);
            for (int layer = 1; layer <= Core::kShadowLayers; ++layer)
            {
                QColor shadow{0, 0, 0};
                // 贴着内容那一圈最深、往外一格格淡下去：常数越小越像「远处的一圈光晕」
                shadow.setAlpha(8 + 32 * (Core::kShadowLayers - layer) / Core::kShadowLayers);
                QPen pen{shadow};
                pen.setWidth(2);
                painter.setPen(pen);
                painter.drawRect(content.adjusted(-layer, -layer, layer, layer));
            }
        }
        // 白板：垫在图的后面，透明像素处露出来的就是它；画在同一个坐标系里，跟着转与翻
        if (m_backgroundColor.isValid())
        {
            painter.fillRect(content, m_backgroundColor);
        } else if (const auto checker = Core::checkerColorsFor(m_transparentBackdrop); checker)
        {
            // 透明区两档棋盘：画在底板之后、图之前，于是只有图上是透明的地方才看得见它
            painter.fillRect(content, QBrush{Core::checkerboardTile(checker->first, checker->second, Core::kCheckerCellPixels)});
        } else if (m_transparentBackdrop != Core::TransparentBackdrop::SeeThrough)
        {
            // 窗口本身透明了，默认档要靠这一块主题底色维持原来的观感：
            // 图的透明像素露主题底色，而不是直接透出桌面。
            painter.fillRect(content, palette().color(QPalette::Window));
        }
        // 显示图按目标像素尺寸先缩好一份挂住：动画只改窗口几何、不动内容尺寸，整段收展都复用它。
        // 键里的尺寸就是交给 scaled 的那一份尺寸，不用另一套逻辑尺寸：两处换算一旦分家，
        // 目标像素变了而键没变，缓存会把上一档的位图继续铺上去
        const QImage &source      = displayImage();
        const qreal   deviceRatio = devicePixelRatioF();
        // 逐维向上取整：内容尺寸带小数时，直接截断会少铺出不到一像素的一条边，
        // 画在整数对齐的 content.topLeft() 上就露出细缝
        const QSize targetPixels{qCeil(content.width() * deviceRatio), qCeil(content.height() * deviceRatio)};
        if (m_scaledContent.isNull() || m_scaledSourceKey != source.cacheKey() || m_scaledLogicalSize != targetPixels || m_scaledSmooth != m_smoothScaleEnabled ||
            m_scaledDpr != deviceRatio)
        {
            m_scaledContent = source.scaled(targetPixels, Qt::IgnoreAspectRatio, m_smoothScaleEnabled ? Qt::SmoothTransformation : Qt::FastTransformation);
            m_scaledContent.setDevicePixelRatio(deviceRatio);
            m_scaledSourceKey   = source.cacheKey();
            m_scaledLogicalSize = targetPixels;
            m_scaledSmooth      = m_smoothScaleEnabled;
            m_scaledDpr         = deviceRatio;
            ++m_scaledBuilds;
        }
        // 缓存已按目标像素尺寸与倍比铺好，这里不再让画家重采样
        painter.drawImage(content.topLeft(), m_scaledContent);

        // 内容四周常驻一圈 1px 主色细边：贴图压在桌面上时，这一条就是截图边界。
        // 选中的那一圈加粗一档；仍画在内容坐标系里，旋转/翻转时跟着图一起走。
        if (!m_thumbnail)
        {
            auto border = QPen(GyanisScribe::Gui::kAccentColor);
            border.setWidth(1);
            painter.setPen(border);
            painter.setBrush(Qt::NoBrush);
            // 常驻 1px；选中时向内容里再叠一圈，得到清晰的 2px 选中边
            const int rings = m_selected ? kSelectedBorderWidth : kBorderWidth;
            for (int inset = 0; inset < rings; ++inset)
            {
                painter.drawRect(content.adjusted(inset, inset, -1.0 - inset, -1.0 - inset));
            }
        }
        painter.resetTransform();

        // 悬停、拖手柄或选进多选集才画手柄；边框已由上面那条常驻细边负责
        if (decorated)
        {
            for (const auto &handle: handleRects())
            {
                painter.setBrush(QColor(255, 255, 255));
                painter.drawRect(handle);
            }
        }

        if (m_colorPickMode)
        {
            paintColorReadout(painter);
        }

        // 裁剪模式：框外压一层暗，留下的那一块亮着；框本身用虚线圈出来
        if (m_cropping)
        {
            const auto   box = cropRect();
            QPainterPath outside;
            outside.addRect(QRectF(rect()));
            if (box.has_value())
            {
                outside.addRect(*box);
            }
            // 两条矩形走奇偶填充：框内那一条被挖掉，压暗只落在框外
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(0, 0, 0, kCropDimAlpha));
            painter.drawPath(outside);

            if (box.has_value())
            {
                QPen cropPen(GyanisScribe::Gui::kAccentColor, 1.0, Qt::DashLine);
                cropPen.setCapStyle(Qt::FlatCap);
                painter.setPen(cropPen);
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(*box);
            }
        }
    }

    void PinWindow::paintColorReadout(QPainter &painter)
    {
        const auto text  = hoveredColorText();
        const auto pixel = Core::imagePixelAt(m_pickPoint, contentRect(), m_image.size(), m_thumbnail ? 0.0 : m_rotationDegrees, m_mirroredHorizontally, m_mirroredVertically);
        if (!text || !pixel)
        {
            return;
        }

        const QColor swatch = displayImage().pixelColor(*pixel);

        // 读数框：一块色块加那串写法。底色与字色固定成深底浅字——读数要压在任意内容上都看得清，
        // 跟着主题走会在浅色主题里与截图里的浅色糊在一起
        const int swatchEdge = kColorReadoutSwatchEdge;
        QFont     font       = painter.font();
        font.setPointSize(kColorReadoutFontPointSize);
        // 颜色读数是纯 ASCII：锁等宽，暗色档按 ASCII 档换可变字族并降重
        font = tabularFont(font, TextScript::AsciiOnly);
        const QFontMetrics metrics(font);
        const int          textWidth = metrics.horizontalAdvance(*text);

        QRectF box(m_pickPoint + QPointF(kColorReadoutOffset, kColorReadoutOffset),
                   QSizeF(kColorReadoutPadding * 2 + swatchEdge + kColorReadoutPadding + textWidth, kColorReadoutPadding * 2 + std::max(swatchEdge, metrics.height())));
        // 贴到窗口边上时把框翻到光标另一侧：读数不该被窗口边界裁掉一半
        if (box.right() > rect().right())
        {
            box.moveLeft(m_pickPoint.x() - kColorReadoutOffset - box.width());
        }
        if (box.bottom() > rect().bottom())
        {
            box.moveTop(m_pickPoint.y() - kColorReadoutOffset - box.height());
        }

        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, 200));
        // 读数框与色块同档：3px 名义半径、0.20 平滑度
        painter.drawPath(Core::continuousCornerPath(box, Core::cornerShapeFor(Core::CornerRole::ContentTiny)));

        const QRectF swatchRect(box.left() + kColorReadoutPadding, box.center().y() - swatchEdge / 2.0, swatchEdge, swatchEdge);
        painter.setBrush(swatch);
        painter.setPen(QPen(QColor(255, 255, 255, 120)));
        painter.drawRect(swatchRect);

        painter.setPen(QColor(255, 255, 255));
        painter.setFont(font);
        painter.drawText(QRectF(swatchRect.right() + kColorReadoutPadding, box.top(), textWidth, box.height()), Qt::AlignVCenter | Qt::AlignLeft, *text);
    }

    void PinWindow::mousePressEvent(QMouseEvent *event)
    {
        if (event->button() != Qt::LeftButton)
        {
            return;
        }

        // 抑制只服务取色那一串双击：新的普通按下说明那一串已经过去，不能让它一直挂着
        m_suppressDoubleClick = false;

        // 按下即停：这一下可能起拖或改大小，后续每一帧都由指针说了算，不能与几何弹簧抢窗口
        stopGeometryAnimation();

        // 标注模式：鼠标归标注视图（它铺满整窗收事件），窗口这一层什么都不做
        if (m_annotating)
        {
            return;
        }

        // 裁剪模式：左键起一笔新的裁剪框（进这一档时取色与缩略图都已经退出）
        if (m_cropping)
        {
            m_cropAnchor  = event->position();
            m_cropCurrent = event->position();
            update();
            return;
        }

        // Ctrl+左键：切进/切出多选集（不拖动）。选中集是管理器的账，这里只报意图
        if (event->modifiers().testFlag(Qt::ControlModifier))
        {
            emit selectionToggleRequested();
            return;
        }

        // 取色模式：点一下就把那一像素的颜色交出去，点完自己退出——与屏幕取色那边「点一下拿一个色」同一口径
        if (m_colorPickMode)
        {
            const auto pixel =
                    Core::imagePixelAt(event->position(), contentRect(), m_image.size(), m_thumbnail ? 0.0 : m_rotationDegrees, m_mirroredHorizontally, m_mirroredVertically);
            if (pixel)
            {
                // 交出去的是显示色：开了灰度/反色之后，用户挑中的就是屏上那一个
                emit colorPicked(displayImage().pixelColor(*pixel));
                setColorPickMode(false);
                // 这一击若来自双击，序列里还剩一次 doubleClick：吃掉它，免得取一次色顺手关掉这张图
                m_suppressDoubleClick = true;
            }
            return;
        }

        m_dragMoved = false;
        // 起笔时取一次参照快照：整趟拖动都用它，每帧重新枚举窗口会把鼠标移动拖慢
        m_dragCandidates = m_snapCandidates ? m_snapCandidates() : std::vector<QRect>{};

        const auto point = event->position();
        // 起笔点先认手柄与边带：碰上了就是改大小，没碰上才是整张平移
        if (const auto handle = resizeHandleAt(point); handle)
        {
            m_draggedHandle    = *handle;
            m_dragInitialScale = m_scale;
            m_dragInitialEdge  = m_thumbnailEdge;
            // 整趟手势只认这一个中心：锚边重排之后窗口中心已经移位，每帧现读会让倍率跟着跳。
            // 中心记全屏坐标、距离也按事件的全屏位置量：左/上边被抓住时窗口原点在动，
            // 同一个屏幕点每一帧换算出来的窗口内坐标都不一样
            m_dragInitialCenter   = mapToGlobal(QRectF(rect()).center());
            m_dragInitialDistance = std::hypot(event->globalPosition().x() - m_dragInitialCenter.x(), event->globalPosition().y() - m_dragInitialCenter.y());
            return;
        }

        m_dragOffset = event->globalPosition().toPoint() - pos();
    }

    void PinWindow::mouseMoveEvent(QMouseEvent *event)
    {
        if (m_annotating)
        {
            return;
        }

        // 裁剪模式：拖的是那一框（按下时已经起笔）；丢了松开事件后不能再跟着无按键移动画框
        if (m_cropping)
        {
            if (m_cropAnchor.has_value())
            {
                if (event->buttons().testFlag(Qt::LeftButton))
                {
                    m_cropCurrent = event->position();
                    update();
                } else
                {
                    cancelInterruptedDrag();
                }
            }
            return;
        }

        // 取色模式：鼠标只读像素，不拖窗也不缩图——读数框跟着光标走
        if (m_colorPickMode)
        {
            m_pickPoint = event->position();
            update();
            return;
        }

        if (const auto handle = m_draggedHandle)
        {
            // 没按住左键的移动不是缩放拖拽：丢了松开事件后不得继续改缩放
            if (!event->buttons().testFlag(Qt::LeftButton))
            {
                cancelInterruptedDrag();
                return;
            }
            const auto distance = std::hypot(event->globalPosition().x() - m_dragInitialCenter.x(), event->globalPosition().y() - m_dragInitialCenter.y());
            const auto before   = QRect(pos(), size());
            // 缩着的那一枚改的是方块边长，摊开的那张改的是缩放：同一只手感（按到中心的距离给倍率），落到各自的量上
            if (m_thumbnail)
            {
                setThumbnailEdge(Core::thumbnailEdgeFromDrag(m_dragInitialEdge, m_dragInitialDistance, distance));
            } else
            {
                setScale(Core::scaleFromDrag(m_dragInitialScale, m_dragInitialDistance, distance));
            }
            // applyGeometry 是按中心重算尺寸的；这里把对面那条边钉回原位——按住右边往外拖时
            // 左边不该一起跑，那看着像整张在漂而不是在改大小
            move(anchoredTopLeft(*handle, before, QRect(pos(), size())));
            return;
        }

        if (event->buttons().testFlag(Qt::LeftButton))
        {
            m_dragMoved = true;
            auto target = event->globalPosition().toPoint() - m_dragOffset;
            // 按住 Shift 拖动 = 把这一张对到桌上别的贴图或屏上窗口：差一格就松手也能齐，
            // 不按住时一律不吸——自由摆放的手感不能被参照抢走
            if (event->modifiers().testFlag(Qt::ShiftModifier) && !m_dragCandidates.empty())
            {
                target = Core::snapToCandidateEdges(QRect(target, size()), m_dragCandidates, edgeSnapDistance()).topLeft();
            }
            const QPoint delta = target - pos();
            move(target);
            // 选中集里其余几张按同一位移跟着挪：本张已经挪过，管理器只动其余的
            emit draggedWithSelection(delta);
        } else if (event->buttons() == Qt::NoButton)
        {
            // 没有按键的移动就是悬停：落点挨着哪一条边，光标就换成那一条边的改大小形状——
            // 不换光标没人知道这四条边是可以拖的，那八枚小手柄太细，对着小图基本按不中
            applyHoverCursor(event->position());
        }
    }

    void PinWindow::mouseReleaseEvent(QMouseEvent *event)
    {
        Q_UNUSED(event);
        if (m_annotating)
        {
            return;
        }

        // 这一趟拖动的参照到此为止：下一次起笔重新取快照，别拿上一趟的位置当参照
        m_dragCandidates.clear();

        if (m_cropping)
        {
            if (m_cropAnchor.has_value())
            {
                m_cropCurrent = event->position();
                update();
            }
            return;
        }
        if (m_draggedHandle)
        {
            m_draggedHandle.reset();
            update();
            settleDeferredDockCollapse();
            return;
        }

        // 只是点了一下（没拖动）不吸边：在屏边附近点一下就把图收起来是没人要过的行为。
        // 但按下时已经停掉了进行中的收展/吸附弹簧：这一下没拖动，几何要落回当前逻辑档，
        // 否则贴图会停在「露了一半」的中间位置，而没有任何事件会再把它推回终值
        if (!m_dragMoved)
        {
            if (m_edgeDock != Core::ScreenEdge::None)
            {
                applyDockGeometry(false);
            }
            update();
            settleDeferredDockCollapse();
            return;
        }

        // 拖完落在屏边附近就贴上去：贴边那一刻记下这块屏的可用区，之后的收起与展开都按它算，
        // 免得收起后再去问「窗口在哪块屏」——那时它大部分已经在屏外了
        const auto *screen = QGuiApplication::screenAt(QRectF(pos(), size()).center().toPoint());
        if (screen != nullptr)
        {
            const auto snapped = Core::snapToScreenEdges(QRect(pos(), size()), screen->availableGeometry(), edgeSnapDistance());
            if (snapped.edge != Core::ScreenEdge::None)
            {
                m_dockArea = screen->availableGeometry();
                m_edgeDock = snapped.edge;
                // 松手那一刻指针还在这张图上：先露着，等指针离开再收回去（见 leaveEvent）
                m_dockCollapsed          = false;
                m_dockCollapseDeferred   = false;
                animateGeometryTo(Core::dockedRect(snapped.rect, m_dockArea, m_edgeDock, false));
                m_dragMoved = false;
                update();
                return;
            }
            m_edgeDock              = Core::ScreenEdge::None;
            m_dockCollapsed         = false;
            m_dockCollapseDeferred  = false;
        }

        // 这一趟拖动到此结束：指针之后离开窗口时不能因为残留的「拖过」而把收起一直欠着
        m_dragMoved = false;
        update();
    }

    void PinWindow::enterEvent(QEnterEvent *event)
    {
        QWidget::enterEvent(event);
        // 悬停边框在 paint 里按 underMouse() 现算：这里不请求重绘，屏上要等下一次别的重绘才亮
        // （实机真鼠标进出八秒边框一次没出现的根因；grab() 会强制重绘，把这一处盖住了）
        update();
        if (m_edgeDock != Core::ScreenEdge::None)
        {
            // 指针回来就不欠那次收起了：等它下次离开再按当下手势判断
            m_dockCollapseDeferred = false;
        }
        // 贴边收着的时候悬停要露出来：收成一条之后能接到的交互只有那条边
        if (m_edgeDock != Core::ScreenEdge::None && m_dockCollapsed)
        {
            m_dockCollapsed = false;
            applyDockGeometry(true);
        }
    }

    void PinWindow::leaveEvent(QEvent *event)
    {
        QWidget::leaveEvent(event);
        // 与进入同一条：不请求重绘的话，离开后那圈边框会留在屏上
        update();
        // 悬停时压上的改大小形状跟着收回去：不然下次进来还没移动，第一眼仍是「这条边能拖」
        if (!m_colorPickMode)
        {
            unsetCursor();
        }
        // 指针走了就收回去：贴边这一档本来就是「别占着地方」；标注中不收——
        // 光标去点工具栏就是一次离开窗口，把贴图收走等于把正在画的这张纸抽掉
        if (m_edgeDock != Core::ScreenEdge::None && !m_dockCollapsed && !m_annotating)
        {
            // 裁剪、拖缩放手柄、整窗拖动还没松手：此刻收起会把窗口从指针底下挪走。先记下，手势结束再收
            if (m_cropping || m_draggedHandle.has_value() || m_dragMoved)
            {
                m_dockCollapseDeferred = true;
            } else
            {
                m_dockCollapsed = true;
                applyDockGeometry(true);
            }
        }
    }

    void PinWindow::showEvent(QShowEvent *event)
    {
        QWidget::showEvent(event);
        if (m_movie != nullptr)
        {
            m_movie->start();
        }
    }

    void PinWindow::hideEvent(QHideEvent *event)
    {
        // 藏之前先落回当前逻辑档：收起/展开的弹簧在隐藏时不跑，停在中途的几何会一直留着，
        // 下一次露面就是一张露了半截的贴图。先落位再让基类把窗口藏起来。
        stopGeometryAnimation();
        if (m_edgeDock != Core::ScreenEdge::None)
        {
            applyDockGeometry(false);
        }
        QWidget::hideEvent(event);
        // 收起或关闭发生在标注中途时先收工：已经画上的东西烘进图里，不留一个悬着的会话
        if (m_annotating)
        {
            finishAnnotation();
        }
        // 藏起来时裁剪与取色都是没做完的瞬态会话：丢掉未提交的裁剪框并恢复摆正形态，
        // 免得再露面时仍是半截裁剪态或十字光标（也不留下一个会吃鼠标的残留模式）
        if (m_cropping)
        {
            finishCropping(false);
        }
        if (m_colorPickMode)
        {
            setColorPickMode(false);
        }
        // 停而不是暂停：藏起来的贴图再过一会儿多半也不会被看到，让它一直记着帧反而是白烧 CPU
        if (m_movie != nullptr)
        {
            m_movie->stop();
        }
    }

    void PinWindow::wheelEvent(QWheelEvent *event)
    {
        // 标注模式：滚轮不缩不转——那两种手势会把视图铺着的坐标面改掉
        // 裁剪模式同理：裁剪框按摆正后的坐标面画，缩放/旋转/改透明度会让框与像素错位
        if (m_annotating || m_cropping)
        {
            return;
        }

        const auto steps = event->angleDelta().y() / 120.0; // 一格 120 度，允许半格（精密滚轮）
        if (steps == 0.0)
        {
            return;
        }

        if (event->modifiers().testFlag(Qt::ControlModifier))
        {
            setRotationDegrees(m_rotationDegrees + steps * kWheelRotationStep);
            return;
        }
        if (event->modifiers().testFlag(Qt::ShiftModifier))
        {
            setOpacityLevel(m_opacity + steps * kWheelOpacityStep);
            return;
        }

        // 不加修饰键就是缩放：按倍率乘除，滚轮一格 1.1 倍。选中集里其余几张按同一倍率跟着缩
        const double factor = steps > 0.0 ? kWheelScaleStep : 1.0 / kWheelScaleStep;
        setScale(m_scale * factor);
        emit scaledWithSelection(factor);
    }

    void PinWindow::keyPressEvent(QKeyEvent *event)
    {
        // 标注模式：键盘归标注那一套（与标注窗同一张表）；路由之后一律吞掉，
        // 不能漏到下面的贴图键上——按 T 把正在标的图缩成小方块不是任何人想要的
        if (m_annotating)
        {
            routeAnnotationKey(event);
            return;
        }

        // 裁剪模式：回车（或双击）裁到框里，Esc 原样退出；别的键一律不认——
        // 这时候按 T/R/字母都是手滑，不该改掉这张图的别的状态
        if (m_cropping)
        {
            if (event->key() == Qt::Key_Escape)
            {
                finishCropping(false);
            } else if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
            {
                finishCropping(true);
            }
            return;
        }

        if (event->key() == Qt::Key_Escape)
        {
            // 取色模式里 Esc 先退出取色：用户想反悔的那一下多半是「不取了」，
            // 而不是把这张贴图也关掉（那是撤销不回的动作）
            if (m_colorPickMode)
            {
                setColorPickMode(false);
                return;
            }
            // 多选里 Esc 先清选择（关闭是一组一起的动作，得再按一次才落）
            if (m_selected && m_selectionCount > 1)
            {
                emit clearSelectionRequested();
                return;
            }
            // 先自己收场再报出去：管理器收到之后会把这张（与选中集里其余几张）从册上摘掉、
            // 当场析构；反过来先报再收场，回调回来时 this 已经没了
            close();
            emit closedByUser();
            return;
        }

        // 可换键的那几档先过一遍：那颗键现在认给谁由 Gui/Controls/AppShortcuts.h 那份清册说了算，
        // 整颗组合相等才算命中；「转正」那一档还认多按一个 Shift 的反向挡
        if (const auto action = rebindableActionFor(event); action != RebindablePinKeyAction::None)
        {
            switch (action)
            {
                case RebindablePinKeyAction::Thumbnail:
                    // 与右键菜单那一项同一条路
                    setThumbnailMode(!m_thumbnail);
                    return;
                case RebindablePinKeyAction::Rotate:
                {
                    // 顺转一挡 / 逆转一挡：带 Ctrl 的同一个字母不认，那是另一类组合键的地盘
                    const auto stride = event->modifiers().testFlag(Qt::ShiftModifier) ? -kKeyboardRotationStride : kKeyboardRotationStride;
                    setRotationDegrees(m_rotationDegrees + stride);
                    return;
                }
                case RebindablePinKeyAction::FlipHorizontal:
                    setMirroredHorizontally(!m_mirroredHorizontally);
                    return;
                case RebindablePinKeyAction::FlipVertical:
                    setMirroredVertically(!m_mirroredVertically);
                    return;
                case RebindablePinKeyAction::Gray:
                    setGrayscale(!m_grayscale);
                    return;
                case RebindablePinKeyAction::Invert:
                    setInverted(!m_inverted);
                    return;
                case RebindablePinKeyAction::None:
                    break;
            }
        }

        if (event->key() == Qt::Key_0 && event->modifiers() == Qt::NoModifier)
        {
            resetScaleAndRotation();
            return;
        }

        // `Ctrl+A` 把桌上看得见的贴图一起选进多选集：谁在屏上是管理器的账，这一层只报意图
        if (event->key() == Qt::Key_A && event->modifiers() == Qt::ControlModifier)
        {
            emit selectAllRequested();
            return;
        }

        // `F5` 重抓这块屏幕：按住不放由键盘的自动重复连着报，于是能盯着实时画面挑一帧，松手定在最后那一帧
        if (event->key() == Qt::Key_F5 && event->modifiers() == Qt::NoModifier)
        {
            emit refreshRequested();
            return;
        }

        // `Ctrl+V` 拿剪贴板里那一份换掉这一张：裸 `V` 是上下翻转，两者共用一个字母，靠修饰键分开
        if (event->key() == Qt::Key_V && event->modifiers() == Qt::ControlModifier)
        {
            emit clipboardReplaceRequested();
            return;
        }

        // 方向键把这一张逐像素挪走：一格、`Shift` 十格，与遮罩和标注窗同一个口径——
        // 只靠鼠标拖的时候，贴着别的窗对边线差的那几格摸不出来
        if (event->modifiers() == Qt::NoModifier || event->modifiers() == Qt::ShiftModifier)
        {
            if (const auto step = Gui::arrowStepFor(event->key()); step)
            {
                const int    stride = event->modifiers().testFlag(Qt::ShiftModifier) ? kKeyboardNudgeStride : 1;
                const QPoint delta{step->x() * stride, step->y() * stride};
                move(pos() + delta);
                // 与鼠标拖动同一只信号：这一张已经挪过，选中的其余那几张由管理器按同一位移跟上
                emit draggedWithSelection(delta);
                return;
            }
        }

        // 翻转、灰度、反色那四档与「缩到小图」「转正」都在上面按清册判过了；
        // 再往下就是没绑定的键，交回 Qt（输入法与系统组合键因此还归它们自己）

        QWidget::keyPressEvent(event);
    }

    RebindablePinKeyAction PinWindow::rebindableActionFor(const QKeyEvent *event) const
    {
        for (const auto &row: kRebindablePinRows)
        {
            const auto *entry = GyanisScribe::Gui::appShortcutEntry(row.token);
            if (entry != nullptr && GyanisScribe::Gui::isAppShortcutHit(m_settings, *entry, event->key(), event->modifiers(), row.allowShiftVariant))
            {
                return row.action;
            }
        }
        return RebindablePinKeyAction::None;
    }

    void PinWindow::mouseDoubleClickEvent(QMouseEvent *event)
    {
        // 取色模式的首击已经取走颜色并退出模式：双击序列的第三段不该顺带关掉这张图
        if (m_suppressDoubleClick)
        {
            m_suppressDoubleClick = false;
            return;
        }

        // 取色模式还开着说明首击落在图像之外、什么都没取：这一下只是点偏，不该关掉这张图
        if (m_colorPickMode)
        {
            return;
        }

        if (event->button() != Qt::LeftButton)
        {
            QWidget::mouseDoubleClickEvent(event);
            return;
        }

        // 标注模式：双击归标注视图（重编文字那一路），窗口这一层不抢
        if (m_annotating)
        {
            return;
        }

        // 裁剪模式：双击就是「就这一框」——与回车同一条路
        if (m_cropping)
        {
            finishCropping(true);
            return;
        }

        // 左键双击＝关掉这一张：贴在桌上的图看完了，最顺手的一下就是让它消失
        close();
        emit closedByUser();
    }

    void PinWindow::resetScaleAndRotation()
    {
        // 透明度不在复位范围内：那是用户刻意调出来的一档，一起抹掉等于替他做了没要过的事
        setScale(1.0);
        setRotationDegrees(0.0);
    }

    QMenu *PinWindow::buildContextMenu()
    {
        auto *menu     = new GyanisScribe::Gui::Menu(this);
        auto  menuFont = menu->font();
        menuFont.setPointSize(GyanisScribe::Gui::kMenuTextPointSize);
        menu->setFont(menuFont);

        // 多选里的这一张：菜单头上一句读数，末尾一项取消选择；下面那些状态开关对整组生效
        const bool inMultiSelection = m_selected && m_selectionCount > 1;
        if (inMultiSelection)
        {
            auto *countLabel = menu->addAction(GyanisScribe::Base::uiText("已选中 %1 张").arg(m_selectionCount));
            countLabel->setEnabled(false);
            menu->addSeparator();
        }

        menu->addAction(GyanisScribe::Base::uiText("复制"), this, &PinWindow::copyToClipboard);
        // 复制为文件：剪贴板里放的是一条本地文件路径，粘进资源管理器/聊天窗口得到一份 .png
        // （与「复制」是两条出口：那一条粘进文档里是一张图）
        menu->addAction(GyanisScribe::Base::uiText("复制为文件"), this, &PinWindow::copyAsFileToClipboard);

        // 自定义尺寸：滚轮是一格一格缩，这一项要的是「正好 1280 宽」这种精确值，或「放大一半」这种倍率。
        // 对话框预填当前尺寸：两种写法各走一条解析（「宽x高」与截图选区那个输入框同一处，「倍率」单独一条）
        menu->addAction(GyanisScribe::Base::uiText("自定义尺寸…"), this,
                        [this]
                        {
                            const auto current  = QStringLiteral("%1x%2").arg(qRound(m_logicalSize.width())).arg(qRound(m_logicalSize.height()));
                            bool       accepted = false;
                            const auto text =
                                    QInputDialog::getText(this, GyanisScribe::Base::uiText("自定义贴图尺寸"),
                                                          GyanisScribe::Base::uiText("输入「宽x高」（例如 640x360）或倍率（例如 2x、50%）。"), QLineEdit::Normal, current, &accepted);
                            if (!accepted)
                            {
                                return; // 取消是一种正常收场：什么都没发生，也什么都不用说
                            }
                            if (const auto parsed = GyanisScribe::Base::parseSizeText(text); parsed)
                            {
                                setExactSize(*parsed);
                                return;
                            }
                            if (const auto ratio = GyanisScribe::Base::parseScaleRatio(text); ratio)
                            {
                                // 倍率按当前这份尺寸算：与滚轮缩放同一档口径，改的是这一张自己的大小
                                const auto scaled = Core::sizeScaledBy(QSize{qRound(m_logicalSize.width()), qRound(m_logicalSize.height())}, *ratio);
                                setExactSize(scaled);
                                return;
                            }
                            GyanisScribe::Gui::MessageDialog::inform(
                                this, {.title = GyanisScribe::Base::uiText("自定义贴图尺寸"),
                                       .body  = GyanisScribe::Base::uiText(
                                           "无法读取该尺寸：请按「宽x高」格式输入（例如 640x360），或输入倍率（例如 2x、50%）。"),
                                       .confirmText = GyanisScribe::Base::uiText("知道了")});
                        });

        // 保存与「在文件夹中查看」是同一条路：后者在存下之后再打开那个目录，
        // 两处各写一份起名与写盘的代码，将来改命名模板就会漏掉一处
        // 色卡还能改色：只在「这张是色卡」时出现（创建时记下了原本那个色），点开就是取色器，选完当场重画这张卡
        if (const auto seed = colorCardColor(); seed.has_value())
        {
            menu->addAction(GyanisScribe::Base::uiText("修改颜色…"), this, [this, seed] { editColorCard(*seed); });
        }

        menu->addAction(GyanisScribe::Base::uiText("保存"), this,
                        [this]
                        {
                            if (const auto saved = saveWithDefaultName(); !saved)
                            {
                                Base::Logger::error(saved.error().message);
                                emit saveFailed(QString::fromStdString(saved.error().message));
                            }
                        });
        menu->addAction(GyanisScribe::Base::uiText("在文件夹中查看"), this,
                        [this]
                        {
                            const auto directory = screenshotDirectory(m_settings);
                            // 贴图是内存里的像素，桌面上并没有一个「它所在的文件夹」：先按设置的目录与模板存一份，
                            // 再把那个目录打开——用户要的是「这张图在盘上的样子」
                            if (const auto saved = saveWithDefaultName(); !saved)
                            {
                                Base::Logger::error(saved.error().message);
                                emit saveFailed(QString::fromStdString(saved.error().message));
                                return;
                            }
                            const auto shown = Base::Paths::toDisplayText(directory);
                            if (!QDesktopServices::openUrl(QUrl::fromLocalFile(shown)))
                            {
                                Base::Logger::warning(std::format("文件夹打不开：{}", shown.toStdString()));
                                emit saveFailed(QString::fromStdString(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("文件夹打不开：{}，请检查该目录是否存在或可访问。"), shown.toStdString())));
                            }
                        });

        menu->addAction(GyanisScribe::Base::uiText("识别文字"), this, [this] { emit ocrRequested(m_image); });

        // 标注：在贴图上直接标注。动图不进这一档（标注会被下一帧盖掉），灰掉并写明出路，
        // 不把「点了没反应」留给用户猜
        auto *annotateAction = menu->addAction(GyanisScribe::Base::uiText("标注"), this, [this] { startAnnotation(); });
        if (isAnimated())
        {
            annotateAction->setEnabled(false);
            annotateAction->setToolTip(GyanisScribe::Base::uiText("动图不支持直接标注：标注内容会被下一帧覆盖。请先保存为静态图片，再贴出该图片进行标注。"));
        }

        // 取色：进模式之后鼠标只读像素，点一下把那一格的颜色交出去（见 mousePressEvent）
        auto *pickAction = menu->addAction(GyanisScribe::Base::uiText("取色"), this, [this] { setColorPickMode(!m_colorPickMode); });
        pickAction->setCheckable(true);
        pickAction->setChecked(m_colorPickMode);

        // 裁剪：拖一个框、回车裁到那一块。动图不进这一档（裁完会被下一帧盖回原尺寸），
        // 与「标注」同一条口径：灰掉并写明出路
        auto *cropAction = menu->addAction(GyanisScribe::Base::uiText("裁剪"), this, [this] { startCropping(); });
        if (isAnimated())
        {
            cropAction->setEnabled(false);
            cropAction->setToolTip(GyanisScribe::Base::uiText("动图不支持裁剪：裁剪结果会被下一帧覆盖，画面将恢复为原始尺寸。请先保存为静态图片，再贴出该图片进行裁剪。"));
        }

        // 刷新这一张：重抓图本身此刻盖住的那块屏幕。动图与缩到小图那两档都不进——
        // 前者会被下一帧盖回去，后者那块小方块的面积不是这张图的面积
        auto *refreshAction = menu->addAction(GyanisScribe::Base::uiText("刷新该贴图"), this, [this] { emit refreshRequested(); });
        refreshAction->setToolTip(GyanisScribe::Base::uiText("重新截取该区域的屏幕画面并替换当前内容，除标注外的设置保持不变；按住 `F5` 可连续刷新，松开后停留在最后截取的画面。"));
        if (isAnimated())
        {
            refreshAction->setEnabled(false);
            refreshAction->setToolTip(GyanisScribe::Base::uiText("动图不支持刷新：替换后的静态画面会被下一帧覆盖。如需观察实时画面，请先保存为静态图片后再贴出。"));
        }
        if (m_thumbnail)
        {
            refreshAction->setEnabled(false);
            refreshAction->setToolTip(GyanisScribe::Base::uiText("缩略图模式下不支持刷新：缩略图方块覆盖的屏幕区域与该贴图不对应。请按 `T` 恢复原始大小后再刷新。"));
        }

        auto *thumbnailAction = menu->addAction(GyanisScribe::Base::uiText("缩略图模式"), this,
                                                [this]
                                                {
                                                    const bool wanted = !m_thumbnail;
                                                    applyPinBatchAction(*this, PinBatchAction::Thumbnail, wanted);
                                                    emit batchActionRequested(PinBatchAction::Thumbnail, wanted);
                                                });
        thumbnailAction->setCheckable(true);
        thumbnailAction->setChecked(m_thumbnail);
        thumbnailAction->setToolTip(GyanisScribe::Base::uiText("将贴图缩为屏幕上的缩略图方块以让出空间；拖动方块的四边与四角可调整大小，缩放与旋转设置保持不变；再次点击可恢复原始大小。"));

        // 背景色（白板）：垫在图的后面，透明像素处露出来的就是它；「无背景」回到透出桌面那一档。
        // 四项预设各一项，外加一个开取色对话框的自定义
        auto      *backgroundMenu      = new GyanisScribe::Gui::Menu{GyanisScribe::Base::uiText("背景色"), menu};
        const auto addBackgroundChoice = [this, backgroundMenu](const QString &label, const QColor &color)
        {
            auto *item = backgroundMenu->addAction(label);
            item->setCheckable(true);
            item->setChecked(m_backgroundColor.isValid() && m_backgroundColor == color);
            QObject::connect(item, &QAction::triggered, this, [this, color] { setBackgroundColor(color); });
        };
        {
            // 窗口为阴影留边改成了逐像素合成；但内容里默认仍垫主题窗口底色，
            // 透明像素处露出来的是主题色，所以这一项的写法是「跟随主题」而不是「无背景」
            auto *none = backgroundMenu->addAction(GyanisScribe::Base::uiText("跟随主题"));
            none->setCheckable(true);
            none->setChecked(!m_backgroundColor.isValid());
            QObject::connect(none, &QAction::triggered, this, [this] { setBackgroundColor(QColor{}); });
        }
        addBackgroundChoice(GyanisScribe::Base::uiText("白色"), QColor(255, 255, 255));
        addBackgroundChoice(GyanisScribe::Base::uiText("黑色"), QColor(0, 0, 0));
        addBackgroundChoice(GyanisScribe::Base::uiText("灰色"), QColor(128, 128, 128));
        backgroundMenu->addSeparator();
        QObject::connect(backgroundMenu->addAction(GyanisScribe::Base::uiText("自定义…")), &QAction::triggered, this,
                         [this]
                         {
                             const QColor picked = QColorDialog::getColor(m_backgroundColor, this, GyanisScribe::Base::uiText("背景色"));
                             if (picked.isValid())
                             {
                                 setBackgroundColor(picked);
                             }
                         });
        menu->addMenu(backgroundMenu);

        // 透明区：带透明通道的图，那些像素底下画什么。四档各管一件事，所以把「露底色」与「让桌面透出来」摆在前面
        auto      *backdropMenu      = new GyanisScribe::Gui::Menu{GyanisScribe::Base::uiText("透明区"), menu};
        const auto addBackdropChoice = [this, backdropMenu](const QString &label, const Core::TransparentBackdrop mode, const QString &hint)
        {
            auto *item = backdropMenu->addAction(label);
            item->setCheckable(true);
            item->setChecked(m_transparentBackdrop == mode);
            item->setToolTip(hint);
            QObject::connect(item, &QAction::triggered, this, [this, mode] { setTransparentBackdrop(mode); });
        };
        addBackdropChoice(GyanisScribe::Base::uiText("跟随窗口底色"), Core::TransparentBackdrop::ThemeBase,
                          GyanisScribe::Base::uiText("透明像素显示窗口底色（默认）。"));
        addBackdropChoice(GyanisScribe::Base::uiText("桌面透出"), Core::TransparentBackdrop::SeeThrough,
                          GyanisScribe::Base::uiText("整个窗口按逐像素合成，透明区域可透出下方桌面。"));
        addBackdropChoice(GyanisScribe::Base::uiText("深色棋盘"), Core::TransparentBackdrop::DarkChecker,
                          GyanisScribe::Base::uiText("以深色棋盘格绘制透明区域，在白色文档上可清晰分辨边界。"));
        addBackdropChoice(GyanisScribe::Base::uiText("亮色棋盘"), Core::TransparentBackdrop::LightChecker,
                          GyanisScribe::Base::uiText("以亮色棋盘格绘制透明区域，在深色桌面上可清晰分辨边界。"));
        menu->addMenu(backdropMenu);

        // 只显示这一张：其余的收起来，屏幕腾给这一张；再点一下恢复按组的那套规则。
        // 与「标注」那两档不同，它对谁用都成立（动图也一样）
        auto *soloAction = menu->addAction(GyanisScribe::Base::uiText("仅显示该贴图"), this, [this] { emit soloRequested(!m_soloState); });
        soloAction->setCheckable(true);
        soloAction->setChecked(m_soloState);

        // 贴边隐藏：贴着屏边收成一条，悬停展开。拖着放到屏边也会进这一档（见 mouseReleaseEvent）
        auto *dockAction = menu->addAction(GyanisScribe::Base::uiText("贴边隐藏"), this, [this] { setEdgeDocked(m_edgeDock == Core::ScreenEdge::None); });
        dockAction->setCheckable(true);
        dockAction->setChecked(m_edgeDock != Core::ScreenEdge::None);

        // 移动到分组：列出管理器推过来的现有分组号，当前那一项带勾且灰掉（「现在就在这儿」），
        // 末尾一项按现有最大组号 +1 现建新组。移过去等于把它从当前这组暂时收起来，
        // 与实际改动都由管理器一处落账
        auto *groupMenu = new GyanisScribe::Gui::Menu{GyanisScribe::Base::uiText("移动到分组"), menu};
        for (const int group: m_groupChoices)
        {
            // 起过名字的组带出名字，没起过的还是「分组 N」：加一档命名不该把老账改写成另一种样子
            const auto name = m_groupNames.value(group);
            auto      *groupAction =
                    groupMenu->addAction(name.isEmpty() ? GyanisScribe::Base::uiText("分组 %1").arg(group) : GyanisScribe::Base::uiText("分组 %1：%2").arg(group).arg(name));
            groupAction->setCheckable(true);
            groupAction->setChecked(group == m_group);
            groupAction->setEnabled(group != m_group);
            QObject::connect(groupAction, &QAction::triggered, this, [this, group] { emit moveToGroupRequested(group); });
        }
        groupMenu->addSeparator();
        const auto nextGroup = m_groupChoices.isEmpty() ? Core::kFirstPinGroup : m_groupChoices.back() + 1;
        QObject::connect(groupMenu->addAction(GyanisScribe::Base::uiText("新建分组")), &QAction::triggered, this, [this, nextGroup] { emit moveToGroupRequested(nextGroup); });
        groupMenu->addSeparator();

        // 改名与删组都只管报出去：名字表与谁在哪一组是管理器的账，这一层收用户敲的那一串
        QObject::connect(groupMenu->addAction(GyanisScribe::Base::uiText("重命名分组…")), &QAction::triggered, this,
                         [this]
                         {
                             bool       accepted = false;
                             const auto text = QInputDialog::getText(this, GyanisScribe::Base::uiText("重命名分组"),
                                                                     GyanisScribe::Base::uiText("分组名称（留空则恢复为「分组 %1」）").arg(m_group), QLineEdit::Normal,
                                                                     m_groupNames.value(m_group), &accepted);
                             if (!accepted)
                             {
                                 return; // 取消是一种正常收场：什么都没发生，也什么都不用说
                             }
                             emit renameGroupRequested(m_group, text.trimmed());
                         });
        auto *deleteGroupAction = groupMenu->addAction(GyanisScribe::Base::uiText("删除分组"), this, [this] { emit deleteGroupRequested(m_group); });
        // 第一组是删别组时成员并回去的落点：把它删了就没有落点，这一项在这儿灰着并说明为什么
        deleteGroupAction->setEnabled(m_group != Core::kFirstPinGroup);
        if (m_group == Core::kFirstPinGroup)
        {
            deleteGroupAction->setToolTip(GyanisScribe::Base::uiText("第一组用于接收其他分组删除后并入的贴图，无法删除；如需移走该贴图，请使用上方的分组项。"));
        }
        menu->addMenu(groupMenu);

        menu->addSeparator();

        const auto capabilities = m_integration.capabilities();
        auto      *pinAction    = menu->addAction(GyanisScribe::Base::uiText("保持置顶"), this,
                                                  [this]
                                                  {
                                              const bool wanted = !m_pinned;
                                              applyPinBatchAction(*this, PinBatchAction::AlwaysOnTop, wanted);
                                              emit batchActionRequested(PinBatchAction::AlwaysOnTop, wanted);
                                                  });
        pinAction->setCheckable(true);
        pinAction->setChecked(m_pinned);

        auto *throughAction = menu->addAction(GyanisScribe::Base::uiText("鼠标穿透"), this,
                                              [this]
                                              {
                                                  const bool wanted = !m_mouseThrough;
                                                  applyPinBatchAction(*this, PinBatchAction::MouseThrough, wanted);
                                                  emit batchActionRequested(PinBatchAction::MouseThrough, wanted);
                                              });
        throughAction->setCheckable(true);
        throughAction->setChecked(m_mouseThrough);
        throughAction->setVisible(capabilities.clickThrough);
        throughAction->setToolTip(
                GyanisScribe::Base::uiText("滚轮缩放，Ctrl+滚轮旋转，Shift+滚轮调整透明度，R 每次旋转一档直至回正（Shift+R 反向），双击关闭该贴图；`0` 恢复原始比例，Esc 关闭。"));

        // 窗口阴影：窗口比内容每边大一圈、投影画在带子里，内容坐标不动（见 setShadowEnabled）。
        // 缩略图态不铺：那枚小方块是临时让位用的
        auto *shadowAction = menu->addAction(GyanisScribe::Base::uiText("窗口阴影"), this, [this] { setShadowEnabled(!m_shadowEnabled); });
        shadowAction->setCheckable(true);
        shadowAction->setChecked(m_shadowEnabled);
        shadowAction->setToolTip(GyanisScribe::Base::uiText("为贴图添加投影：窗口比内容大出一圈，内容坐标与吸附位置保持不变；缩略图模式（T）下不显示投影。"));

        // 平滑缩放：放大看截图里的小字时，插值会把笔画糊成一片灰——关掉就是硬边像素格。
        // 与窗口阴影同一档形状：只改「看」，复制、保存、标注与识别拿到的仍是原始像素
        auto *smoothAction = menu->addAction(GyanisScribe::Base::uiText("平滑缩放"), this, [this] { setSmoothScaleEnabled(!m_smoothScaleEnabled); });
        smoothAction->setCheckable(true);
        smoothAction->setChecked(m_smoothScaleEnabled);
        smoothAction->setToolTip(GyanisScribe::Base::uiText("放大时对像素做平滑处理；关闭该选项后，每个源像素显示为一块硬边方格，小字更清晰（仅影响显示，不影响输出图片）。"));

        // 视图变换四档：翻转与灰度/反色都只改「看」，复制、保存、标注拿到的仍是原始像素——
        // 与旋转同一条规矩。菜单项的勾选态就是当前读数，键位与它们同一条路（H/V/G/I）
        menu->addSeparator();
        auto *flipHorizontalAction = menu->addAction(GyanisScribe::Base::uiText("左右翻转"), this,
                                                     [this]
                                                     {
                                                         const bool wanted = !m_mirroredHorizontally;
                                                         applyPinBatchAction(*this, PinBatchAction::FlipHorizontal, wanted);
                                                         emit batchActionRequested(PinBatchAction::FlipHorizontal, wanted);
                                                     });
        flipHorizontalAction->setCheckable(true);
        flipHorizontalAction->setChecked(m_mirroredHorizontally);
        auto *flipVerticalAction = menu->addAction(GyanisScribe::Base::uiText("上下翻转"), this,
                                                   [this]
                                                   {
                                                       const bool wanted = !m_mirroredVertically;
                                                       applyPinBatchAction(*this, PinBatchAction::FlipVertical, wanted);
                                                       emit batchActionRequested(PinBatchAction::FlipVertical, wanted);
                                                   });
        flipVerticalAction->setCheckable(true);
        flipVerticalAction->setChecked(m_mirroredVertically);
        auto *grayscaleAction = menu->addAction(GyanisScribe::Base::uiText("灰度显示"), this,
                                                [this]
                                                {
                                                    const bool wanted = !m_grayscale;
                                                    applyPinBatchAction(*this, PinBatchAction::Grayscale, wanted);
                                                    emit batchActionRequested(PinBatchAction::Grayscale, wanted);
                                                });
        grayscaleAction->setCheckable(true);
        grayscaleAction->setChecked(m_grayscale);
        auto *invertAction = menu->addAction(GyanisScribe::Base::uiText("反色"), this,
                                             [this]
                                             {
                                                 const bool wanted = !m_inverted;
                                                 applyPinBatchAction(*this, PinBatchAction::Inverted, wanted);
                                                 emit batchActionRequested(PinBatchAction::Inverted, wanted);
                                             });
        invertAction->setCheckable(true);
        invertAction->setChecked(m_inverted);

        if (inMultiSelection)
        {
            menu->addSeparator();
            // 整组出口：一次把选中集里每一张都存一份。存哪、叫什么名是每张自己的账（都走同一个目录与命名模板），
            // 谁在选中集里是管理器的账，这一层只报「有人要批量存」
            menu->addAction(GyanisScribe::Base::uiText("批量保存（%1 张）").arg(m_selectionCount), this, [this] { emit batchSaveRequested(); });
            menu->addAction(GyanisScribe::Base::uiText("取消选择（%1 张）").arg(m_selectionCount), this, [this] { emit clearSelectionRequested(); });
        }

        menu->addSeparator();
        menu->addAction(GyanisScribe::Base::uiText("关闭"), this,
                        [this]
                        {
                            // 与 Esc 那条同一条次序：先自己收场再报出去（管理器收到后会现场析构这一张）
                            close();
                            emit closedByUser();
                        });
        // 销毁与关闭只差在「还能不能按回来」：这一张整组动作不参与（一次毁掉一桌太顺手了），
        // 也不进那份可恢复的册子
        auto *destroyAction = menu->addAction(GyanisScribe::Base::uiText("销毁该贴图"), this,
                                              [this]
                                              {
                                                  close();
                                                  emit destroyRequested();
                                              });
        destroyAction->setToolTip(GyanisScribe::Base::uiText("彻底关闭该贴图：它将不再出现在「重新贴出最近关掉的贴图」的最近五张中。如需暂时关闭，请使用「关闭」。"));
        return menu;
    }

    void PinWindow::contextMenuEvent(QContextMenuEvent *event)
    {
        // 标注模式：右键不出菜单——退出标注走 Esc，菜单里的动作会与正在画的这一张打架
        // 裁剪同理：菜单是嵌套事件循环，开在裁剪中会让刷新/批量/关闭等动作绕过裁剪态
        if (m_annotating || m_cropping)
        {
            return;
        }

        QMenu *menu = buildContextMenu();
        menu->exec(event->globalPos());
        delete menu;
    }

    void PinWindow::dragEnterEvent(QDragEnterEvent *event)
    {
        // 标注中不收拖放：这一阵子这张图是一张画布，往画布上丢文件不是任何人的意图
        // 裁剪中同理：新贴图/替换内容不能落在正在画框的这张图上
        if (m_annotating || m_cropping)
        {
            return;
        }

        // 只做粗判：带文件、图像或文本就收下。细判要在落下那一刻读文件，
        // 拖动途中读一遍纯属白费——具体的可用性与拒绝原因由内容渲染那一层回答
        if (dragPayloadIsPinnable(event->mimeData()))
        {
            event->acceptProposedAction();
        }
    }

    void PinWindow::dragMoveEvent(QDragMoveEvent *event)
    {
        // 与进入同一判据：拖动途中不逐格放行的话，这一拖根本落不下来
        if (m_annotating || m_cropping)
        {
            return;
        }
        if (dragPayloadIsPinnable(event->mimeData()))
        {
            event->acceptProposedAction();
        }
    }

    void PinWindow::dropEvent(QDropEvent *event)
    {
        if (m_annotating || m_cropping || event->mimeData() == nullptr)
        {
            return;
        }

        event->acceptProposedAction();
        // 只报「谁被拖到了哪」：渲染成什么、贴几张、失败怎么说，都是界面层的事；
        // 载荷指针只在本次事件处理期间有效，接收方要当场把它读掉
        emit dropRequested(event->mimeData(), mapToGlobal(event->position().toPoint()));
    }

} // namespace GyanisScribe::Gui
