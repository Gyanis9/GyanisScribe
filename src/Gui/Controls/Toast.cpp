#include "Gui/Controls/Toast.h"

#include "Base/Logger.h"
#include "Base/Text.h"
#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Controls/Button.h"
#include "Gui/Resources/IconProvider.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/Motion.h"
#include "Gui/Theme/ThemeManager.h"

#include <QAccessible>
#include <QAccessibleAnnouncementEvent>
#include <QCursor>
#include <QEasingCurve>
#include <QEvent>
#include <QFontInfo>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QParallelAnimationGroup>
#include <QPen>
#include <QPixmap>
#include <QPropertyAnimation>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>
#include <functional>
#include <string_view>
#include <utility>

namespace
{
    /// 气泡的最小宽度，逻辑像素：两个字的提示也不该缩成一条竖着的胶囊
    constexpr int kToastMinimumWidth = 180;

    /// 气泡的最大宽度，逻辑像素：超过这个宽度一行字就太长，读起来要转头
    constexpr int kToastMaximumWidth = 420;

    /// 图标与文字之间的间距，取 4/8/12/16 阶梯里的 8
    constexpr int kToastIconSpacing = 8;

    /// 入场时从目标位置下方上移的像素
    constexpr int kToastEnterRise = 8;

    /// 入场时长，毫秒
    constexpr int kToastEnterMs = 160;

    /// 出场时向下移动的像素
    constexpr int kToastExitDrop = 4;

    /// 出场时长，毫秒：约为入场的六成
    constexpr int kToastExitMs = 100;

    /// 某个种类对应的图标名
    [[nodiscard]] std::string_view iconNameFor(const GyanisScribe::Gui::ToastKind kind) noexcept
    {
        using GyanisScribe::Gui::ToastKind;
        return kind == ToastKind::Success ? std::string_view{"Check"} : (kind == ToastKind::Danger ? std::string_view{"Warning"} : std::string_view{"Info"});
    }
} // namespace

namespace GyanisScribe::Gui
{
    QColor toastColorFor(const ToastKind kind, const ThemePalette &palette)
    {
        switch (kind)
        {
            case ToastKind::Success:
                return palette.success;
            case ToastKind::Danger:
                return palette.danger;
            case ToastKind::Information:
                break;
        }
        // 中性信息用次要文本色：它不该抢操作区的注意力，但又要读得出
        return palette.secondaryText;
    }

    QPoint toastPositionFor(const QRect &screenAvailable, const QSize &toastSize)
    {
        if (screenAvailable.isEmpty() || toastSize.isEmpty())
        {
            return {};
        }

        // 右下角留边距；尺寸超过可用区时夹到屏幕内，露一半的气泡比不出现更难读
        const auto x = std::max(screenAvailable.left(), screenAvailable.right() - toastSize.width() - kToastMargin + 1);
        const auto y = std::max(screenAvailable.top(), screenAvailable.bottom() - toastSize.height() - kToastMargin + 1);
        return {x, y};
    }

    int iconTextTopPad(const int iconHeight, const int ascent, const int emHeight, const int iconMargin) noexcept
    {
        return std::max(0, qRound(iconMargin + iconHeight - ascent - 0.125 * emHeight));
    }

    namespace
    {
        /**
         * @brief 气泡左侧的种类图标
         * @details 四周留出 6px，高 DPI 副本只影响清晰度，不改变布局。
         */
        class SpringIcon final : public QWidget
        {
        public:
            /// 图标四周的留白，逻辑像素
            static constexpr int kMargin = 6;

            /**
             * @brief 构造图标控件
             * @param parent Qt 父控件
             */
            explicit SpringIcon(QWidget *parent = nullptr) : QWidget{parent}
            {
                setObjectName(QStringLiteral("toastIcon"));
                setAttribute(Qt::WA_TransparentForMouseEvents);
                setFocusPolicy(Qt::NoFocus);
            }

            /**
             * @brief 换一枚图标
             * @param pixmap 已按语义色光栅化的位图
             * @details 尺寸随位图逻辑尺寸加两侧留白固定下来，布局不会因为换图标而跳。
             */
            void setPixmap(const QPixmap &pixmap)
            {
                m_icon = pixmap;
                setFixedSize(sizeHint());
                update();
            }

            /**
             * @brief 图标控件的建议尺寸
             * @return 位图的逻辑尺寸加两侧留白；位图为空时为零
             */
            [[nodiscard]] QSize sizeHint() const override
            {
                if (m_icon.isNull())
                {
                    return {};
                }
                const auto logical = m_icon.deviceIndependentSize().toSize();
                return logical + QSize{2 * kMargin, 2 * kMargin};
            }

        protected:
            /**
             * @brief 居中画图标
             * @details 目标矩形按位图的逻辑尺寸算，高 DPI 副本不会被按物理像素放大一圈。
             */
            void paintEvent(QPaintEvent *) override
            {
                if (m_icon.isNull())
                {
                    return;
                }
                QPainter painter{this};
                painter.setRenderHint(QPainter::SmoothPixmapTransform);
                const QSizeF logical = m_icon.deviceIndependentSize();
                const QRectF target{(width() - logical.width()) / 2.0, (height() - logical.height()) / 2.0, logical.width(), logical.height()};
                painter.drawPixmap(target, m_icon, QRectF{QPointF(0.0, 0.0), QSizeF(m_icon.size())});
            }

        private:
            QPixmap m_icon; ///< 按语义色光栅化的图标
        };
    } // namespace

    /// 气泡本体：一个无边框、不抢焦点的顶层小窗
    class Toast::Bubble : public QWidget
    {
    public:
        explicit Bubble(IconProvider &icons) : QWidget(nullptr, Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus), m_icons(icons)
        {
            setAttribute(Qt::WA_ShowWithoutActivating);
            // 圆角卡只画在路径内：窗口不铺系统底色，四角才能真的透出底下的内容
            setAttribute(Qt::WA_TranslucentBackground);
            setAutoFillBackground(false);
            // 名称是给读屏与自动化测试的：一个没有名字的顶层窗在辅助技术里就是一块空白
            setAccessibleName(GyanisScribe::Base::uiText("提示"));

            auto *layout = new QHBoxLayout{this};
            // 视觉内边距 16/12：图标自带 6px 留白，外边距与间距里扣掉，图标与文字之间仍是 8px
            layout->setContentsMargins(16 - SpringIcon::kMargin, 12 - SpringIcon::kMargin, 16, 12);
            layout->setSpacing(kToastIconSpacing - SpringIcon::kMargin);

            m_icon = new SpringIcon{this};

            auto *textColumn   = new QWidget{this};
            auto *columnLayout = new QVBoxLayout{textColumn};
            m_columnLayout     = columnLayout;
            // 卡片底色与描边只画在气泡上，文字列保持透明
            textColumn->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
            columnLayout->setSpacing(0);

            m_titleRow = new QWidget{textColumn};
            auto *titleLayout = new QHBoxLayout{m_titleRow};
            titleLayout->setContentsMargins(0, 0, 0, 4);
            titleLayout->setSpacing(8);
            m_title = new QLabel{m_titleRow};
            m_title->setObjectName(QStringLiteral("toastTitle"));
            m_title->setWordWrap(true);
            m_title->setAlignment(Qt::AlignLeft | Qt::AlignTop);
            m_close = new ToolButton{m_titleRow};
            m_close->setObjectName(QStringLiteral("toastClose"));
            m_close->setFixedSize(24, 24);
            m_close->setIconSize(QSize{16, 16});
            m_close->setFocusPolicy(Qt::NoFocus);
            m_close->setAccessibleName(GyanisScribe::Base::uiText("关闭提示"));
            m_icons.applyIcon(*m_close, "Close");
            titleLayout->addWidget(m_title, 1);
            titleLayout->addWidget(m_close, 0, Qt::AlignTop);
            m_titleRow->setVisible(false);

            m_body = new QLabel{textColumn};
            m_body->setObjectName(QStringLiteral("toastBody"));
            m_body->setWordWrap(true);
            m_body->setTextInteractionFlags(Qt::TextSelectableByMouse);
            m_body->setAlignment(Qt::AlignLeft | Qt::AlignTop);

            m_footer = new QLabel{textColumn};
            m_footer->setObjectName(QStringLiteral("pageHint"));
            m_footer->setWordWrap(true);
            m_footer->setTextInteractionFlags(Qt::TextSelectableByMouse);
            m_footer->setAlignment(Qt::AlignLeft | Qt::AlignTop);
            m_footer->setContentsMargins(0, 8, 0, 0);
            m_footer->setVisible(false);

            columnLayout->addWidget(m_titleRow);
            columnLayout->addWidget(m_body);
            columnLayout->addWidget(m_footer);
            refreshIconTextPad();

            layout->addWidget(m_icon, 0, Qt::AlignTop);
            layout->addWidget(textColumn, 1);
        }

        /**
         * @brief 换内容、种类与图标
         * @param card 有值时走卡片布局；空走紧凑布局
         * @param text 紧凑布局的正文；card 有值时忽略
         * @param kind 提示种类，决定语义色与图标
         * @param devicePixelRatio 目标屏幕的缩放比
         * @details 图标按目标屏幕的倍比取图，不能读气泡自己的 devicePixelRatioF：气泡在设内容
         *          时还没显示、也还没定屏，混合 DPI 的副屏会拿到主屏的比例而糊掉。
         *          尺寸仍按位图的逻辑尺寸算，高 DPI 只影响清晰度，不改变布局。
         */
        void setContent(const std::optional<ToastCard> &card, const QString &text, const ToastKind kind, const qreal devicePixelRatio)
        {
            m_kind                 = kind;
            m_iconDevicePixelRatio = devicePixelRatio;

            const bool isCard = card.has_value();
            // 空标题整行（含关闭按钮）都不画：它们挂在标题行里，见 ToastCard 的契约
            const bool hasTitle = isCard && !card->title.isEmpty();
            m_titleRow->setVisible(hasTitle);
            m_title->setText(hasTitle ? card->title : QString{});
            m_body->setText(isCard ? card->lines.join(QChar{u'\n'}) : text);
            m_body->setVisible(isCard ? !card->lines.isEmpty() : !text.isEmpty());
            m_footer->setText(isCard ? card->footer : QString{});
            m_footer->setVisible(isCard && !card->footer.isEmpty());
            m_close->setVisible(hasTitle);

            // 图标跟着种类换：颜色一样时，认图形比认文字快
            refreshIcon();
            refreshIconTextPad();
            setAccessibleDescription(currentText());
        }

        /// 按当前主题重取图标；气泡可见时切主题也走这一处
        void refreshIcon()
        {
            const auto accent = toastColorFor(m_kind, m_currentPalette);
            m_iconTint        = accent;
            m_icon->setPixmap(m_icons.pixmap(iconNameFor(m_kind), IconSize::Medium, m_iconDevicePixelRatio, accent));
            // 关闭按钮也是图标按钮：换内容或换主题时一并重取，别让浅底深字的叉留在深底上
            m_close->setIcon(QIcon{m_icons.pixmap("Close", IconSize::Small, m_iconDevicePixelRatio, m_currentPalette.icon)});
        }

        /// 交给 Toast 一个悬停变化回调；空回调表示不关心
        void setHoverHandler(std::function<void(bool)> handler)
        {
            m_hoverHandler = std::move(handler);
        }

        /**
         * @brief 播放入场：从下方 8px 滑到目标位置并淡入
         * @param target 气泡最终的左上角
         */
        void playEnter(const QPoint &target)
        {
            stopMotion();
            m_exiting = false;
            setHovered(false);
            if (!animationsEnabled())
            {
                move(target);
                setWindowOpacity(1.0);
                syncHoverFromCursor();
                return;
            }

            const QPoint start = target + QPoint(0, kToastEnterRise);
            move(start);
            setWindowOpacity(0.0);

            auto *group = new QParallelAnimationGroup{this};
            auto *slide = new QPropertyAnimation{this, "pos", group};
            slide->setStartValue(start);
            slide->setEndValue(target);
            slide->setDuration(kToastEnterMs);
            slide->setEasingCurve(QEasingCurve::OutCubic);

            auto *fade = new QPropertyAnimation{this, "windowOpacity", group};
            fade->setStartValue(0.0);
            fade->setEndValue(1.0);
            fade->setDuration(kToastEnterMs);
            fade->setEasingCurve(QEasingCurve::OutCubic);

            group->addAnimation(slide);
            group->addAnimation(fade);
            m_motion = group;
            // 气泡滑入时可能从静止的光标下方经过：只在入场动画的每一帧核对一次光标，不轮询
            QObject::connect(slide, &QPropertyAnimation::valueChanged, this,
                             [this](const QVariant &)
                             {
                                 syncHoverFromCursor();
                             });
            group->start();
        }

        /**
         * @brief 播放出场：向下 4px 并淡出，播完隐藏
         */
        void playExit()
        {
            stopMotion();
            // 出场后不再把悬停变化报给 Toast：否则恢复悬停会重新武装已到期的隐藏定时器
            m_exiting = true;
            setHovered(false);
            if (!animationsEnabled())
            {
                hide();
                return;
            }

            const QPoint start = pos();
            const QPoint end   = start + QPoint(0, kToastExitDrop);

            auto *group = new QParallelAnimationGroup{this};
            auto *slide = new QPropertyAnimation{this, "pos", group};
            slide->setStartValue(start);
            slide->setEndValue(end);
            slide->setDuration(kToastExitMs);
            slide->setEasingCurve(QEasingCurve::InCubic);

            auto *fade = new QPropertyAnimation{this, "windowOpacity", group};
            fade->setStartValue(1.0);
            fade->setEndValue(0.0);
            fade->setDuration(kToastExitMs);
            fade->setEasingCurve(QEasingCurve::InCubic);

            group->addAnimation(slide);
            group->addAnimation(fade);
            QObject::connect(group, &QParallelAnimationGroup::finished, this,
                             [this]
                             {
                                 hide();
                                 setWindowOpacity(1.0);
                             });
            m_motion = group;
            group->start();
        }

        void setPalette(const ThemePalette &palette)
        {
            m_currentPalette = palette;
            // 底色与描边由 paintEvent 现画：这里只记色板并重绘，不写样式表
            update();
        }

        /// 按此刻正文标签的字体重算文字列上边距：主题换字体后图标与首行基线不能错位
        void refreshIconTextPad()
        {
            const QFont font = m_body->font();
            // em 高取真实像素字号；QFontMetrics::height() 是行距，会把 -0.125em 的契约撑大
            m_iconTextPad = iconTextTopPad(static_cast<int>(IconSize::Medium), QFontMetrics{font}.ascent(), QFontInfo{font}.pixelSize(), SpringIcon::kMargin);
            if (m_columnLayout != nullptr)
            {
                m_columnLayout->setContentsMargins(0, m_iconTextPad, 0, 0);
            }
        }

        [[nodiscard]] QString currentText() const
        {
            QStringList parts;
            if (!m_title->text().isEmpty())
            {
                parts << m_title->text();
            }
            if (!m_body->text().isEmpty())
            {
                parts << m_body->text();
            }
            if (!m_footer->text().isEmpty())
            {
                parts << m_footer->text();
            }
            return parts.join(QChar{u'\n'});
        }

        [[nodiscard]] QAbstractButton *closeButton() const noexcept
        {
            return m_close;
        }

        [[nodiscard]] QColor currentIconTint() const
        {
            return m_iconTint;
        }

        [[nodiscard]] int currentIconTextPad() const
        {
            return m_iconTextPad;
        }

    protected:
        /**
         * @brief 事件驱动悬停：进入置为悬停，离开时若光标仍在子控件上就保持悬停
         * @details 子控件与关闭按钮都算在气泡矩形内；离开到子控件会先收到 Leave，
         *          再用光标位置确认是否真的移出了整个气泡。
         */
        bool event(QEvent *event) override
        {
            if (event->type() == QEvent::Enter)
            {
                setHovered(true);
            } else if (event->type() == QEvent::Leave)
            {
                syncHoverFromCursor();
            }
            return QWidget::event(event);
        }

        void showEvent(QShowEvent *event) override
        {
            QWidget::showEvent(event);
            syncHoverFromCursor();
        }

        void hideEvent(QHideEvent *event) override
        {
            setHovered(false);
            QWidget::hideEvent(event);
        }

        /**
         * @brief 按当前色板画卡片底与描边
         * @details 底色走面板色、描边走浮层微边缘那一档：气泡是浮层，不铺投影，
         *          靠这一圈细边与底下的内容分开。形状取 Panel 档的连续曲率圆角。
         */
        void paintEvent(QPaintEvent *) override
        {
            QPainter painter{this};
            Core::paintContinuousCorner(painter, QRectF{rect()}, Core::cornerShapeFor(Core::CornerRole::Panel), m_currentPalette.surface,
                                        QPen{m_currentPalette.borderStrong, static_cast<qreal>(themeBorderWidth(activeThemeKind()))});
        }

    private:
        /// 更新悬停态并只在变化时通知 Toast 暂停/恢复倒计时
        void setHovered(const bool hovered)
        {
            if (m_hovered == hovered)
            {
                return;
            }
            m_hovered = hovered;
            if (!m_exiting && m_hoverHandler)
            {
                m_hoverHandler(hovered);
            }
        }

        /// 按当前全局光标位置核对悬停：入场滑动中经过光标、或在子控件与气泡之间移动时都靠它
        void syncHoverFromCursor()
        {
            if (!isVisible())
            {
                return;
            }
            setHovered(rect().contains(mapFromGlobal(QCursor::pos())));
        }

        /// 停掉正在跑的入场/出场并回到可再次入场的不透明态
        void stopMotion()
        {
            if (m_motion != nullptr)
            {
                m_motion->stop();
                m_motion->deleteLater();
                m_motion = nullptr;
            }
            setWindowOpacity(1.0);
        }

        IconProvider              &m_icons;                    ///< 图标出口，不拥有
        SpringIcon                *m_icon     = nullptr;       ///< 种类图标
        QWidget                   *m_titleRow = nullptr;       ///< 标题行：标题 + 关闭按钮
        QLabel                    *m_title    = nullptr;       ///< 卡片标题
        QLabel                    *m_body     = nullptr;       ///< 提示正文
        QLabel                    *m_footer   = nullptr;       ///< 卡片脚注
        ToolButton                *m_close    = nullptr;       ///< 卡片关闭按钮
        QVBoxLayout               *m_columnLayout = nullptr;   ///< 图标右侧的文字列布局，上边距随字体重算
        ToastKind                  m_kind     = ToastKind::Information; ///< 当前提示的种类
        QColor                     m_iconTint;                        ///< 当前图标的描边色，等于该条提示的语义色
        qreal                      m_iconDevicePixelRatio = 1.0;      ///< 图标位图的目标倍比
        int                        m_iconTextPad = 0;                 ///< 文字列的上边距，按标签真实字体算出
        ThemePalette               m_currentPalette{};                ///< 当前主题的语义色，由 Toast 在显示前灌进来
        std::function<void(bool)>  m_hoverHandler;                    ///< 悬停变化回调，由 Toast 注入
        bool                       m_hovered = false;                 ///< 光标此刻是否在气泡内
        bool                       m_exiting = false;                 ///< 正在出场：悬停变化不再通知 Toast
        QParallelAnimationGroup   *m_motion  = nullptr;               ///< 入场/出场动画组
    };

    Toast::Toast(IconProvider &icons, const ThemeManager &theme, QObject *parent) : QObject(parent), m_icons(icons), m_theme(theme)
    {
        // 一个成员定时器服务所有提示：每条 show 都重启它，第一条的期限因此推不掉第二条。
        // 逐条 singleShot 时，旧提示到点仍会按自己的闭包把新气泡藏掉
        m_hideTimer.setSingleShot(true);
        QObject::connect(&m_hideTimer, &QTimer::timeout, this,
                         [this]
                         {
                             if (m_bubble != nullptr)
                             {
                                 m_bubble->playExit();
                             }
                         });
        // 可见气泡也要跟主题走：等下一轮提示再换色，用户会看到一块旧白板挂在新主题上
        QObject::connect(&m_theme, &ThemeManager::themeChanged, this,
                         [this]
                         {
                             if (m_bubble != nullptr && m_bubble->isVisible())
                             {
                                 m_bubble->setPalette(m_theme.palette());
                                 m_bubble->refreshIcon();
                                 m_bubble->refreshIconTextPad();
                             }
                         });
    }

    Toast::~Toast()
    {
        // 气泡是没有父控件的顶层窗口：提示器销毁时它不会自己跟着走
        delete m_bubble;
    }

    void Toast::show(const QString &text, const ToastKind kind, const QRect &screenAvailable)
    {
        showInternal(std::nullopt, text, kind, screenAvailable);
    }

    void Toast::showCard(const ToastCard &card, const ToastKind kind, const QRect &screenAvailable)
    {
        showInternal(card, QString{}, kind, screenAvailable);
    }

    void Toast::showInternal(const std::optional<ToastCard> &card, const QString &text, const ToastKind kind, const QRect &screenAvailable)
    {
        if (m_bubble == nullptr)
        {
            m_bubble = new Bubble{m_icons};
            m_bubble->setHoverHandler([this](const bool hovered) { setHoverPaused(hovered); });
            QObject::connect(m_bubble->closeButton(), &QAbstractButton::clicked, this,
                             [this]
                             {
                                 m_hideTimer.stop();
                                 if (m_bubble != nullptr)
                                 {
                                     m_bubble->playExit();
                                 }
                             });
        }

        auto available = screenAvailable;
        if (available.isEmpty())
        {
            // 没指定屏幕就落主屏可用区：任务栏上方那块地方才是「不遮挡操作区」的位置
            if (const auto *screen = QGuiApplication::primaryScreen(); screen != nullptr)
            {
                available = screen->availableGeometry();
            }
        }

        // 每次显示都现取主题色：主题刚换过就冒出来的提示不能还穿着旧衣
        m_bubble->setPalette(m_theme.palette());
        // 图标按目标屏幕的倍比取图：气泡这时还没显示，devicePixelRatioF() 只会给主屏的比例，
        // 混合 DPI 的副屏上图标会被按逻辑像素放大糊掉
        qreal targetPixelRatio = 1.0;
        const QScreen *targetScreen = available.isEmpty() ? nullptr : QGuiApplication::screenAt(available.center());
        if (targetScreen == nullptr)
        {
            targetScreen = QGuiApplication::primaryScreen();
        }
        if (targetScreen != nullptr)
        {
            targetPixelRatio = targetScreen->devicePixelRatio();
        }
        m_bubble->setContent(card, text, kind, targetPixelRatio);
        // 先定宽，再按这个宽度问布局要高度：先用 sizeHint 的未换行宽度排版再改宽，会少算一行
        const int width          = std::clamp(m_bubble->sizeHint().width(), kToastMinimumWidth, kToastMaximumWidth);
        const int heightForWidth = m_bubble->heightForWidth(width);
        m_bubble->resize(width, heightForWidth > 0 ? heightForWidth : m_bubble->sizeHint().height());

        const int duration = m_testDurationOverride.value_or(card.has_value() ? kToastCardVisibleMs : kToastCompactVisibleMs);
        m_currentDurationMs = duration;
        m_remainingMs       = duration;
        m_hoverPaused       = false;
        m_visibleClock.start();

        m_bubble->playEnter(toastPositionFor(available, m_bubble->size()));
        m_bubble->show();
        m_bubble->raise();

        const QString announcement = m_bubble->currentText();
        if (!announcement.isEmpty())
        {
            QAccessibleAnnouncementEvent event(m_bubble, announcement);
            event.setPoliteness(kind == ToastKind::Danger ? QAccessible::AnnouncementPoliteness::Assertive : QAccessible::AnnouncementPoliteness::Polite);
            QAccessible::updateAccessibility(&event);
        }

        // 新提示顶掉旧的气泡，同时重启隐藏期限：排队会让几秒前的操作看起来像刚发生
        m_hideTimer.start(duration);
    }

    QString Toast::currentText() const
    {
        return m_bubble == nullptr ? QString{} : m_bubble->currentText();
    }

    QColor Toast::currentIconTint() const
    {
        return m_bubble == nullptr ? QColor{} : m_bubble->currentIconTint();
    }

    int Toast::currentIconTextPad() const
    {
        return m_bubble == nullptr ? 0 : m_bubble->currentIconTextPad();
    }

    Core::CornerRole Toast::cornerRoleForTesting() const noexcept
    {
        return Core::CornerRole::Panel;
    }

    int Toast::currentDurationForTesting() const noexcept
    {
        return m_currentDurationMs;
    }

    void Toast::setHoverPaused(const bool paused)
    {
        if (m_hoverPaused == paused)
        {
            return;
        }
        m_hoverPaused = paused;
        if (m_bubble == nullptr)
        {
            return;
        }
        if (paused)
        {
            if (m_hideTimer.isActive())
            {
                m_remainingMs = std::max(1, m_remainingMs - static_cast<int>(m_visibleClock.elapsed()));
                m_hideTimer.stop();
            }
            return;
        }
        m_visibleClock.restart();
        m_hideTimer.start(std::max(1, m_remainingMs));
    }

    void Toast::setHoverPausedForTesting(const bool paused)
    {
        setHoverPaused(paused);
    }

    void Toast::setVisibleDurationForTesting(const int milliseconds)
    {
        m_testDurationOverride = std::max(1, milliseconds);
    }

} // namespace GyanisScribe::Gui
