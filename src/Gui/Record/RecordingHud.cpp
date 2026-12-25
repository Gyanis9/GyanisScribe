#include "Gui/Record/RecordingHud.h"

#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/DesignTokens.h"

#include "Base/Text.h"
#include "Gui/Controls/Button.h"
#include "Gui/Resources/IconProvider.h"

#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace
{
    using GyanisScribe::Core::RecordingState;

    /// 一分钟的秒数
    constexpr int kSecondsPerMinute = 60;

    /// 一小时的秒数
    constexpr int kSecondsPerHour = 3600;

    /// 倒计时大字的字号，逻辑点：需求写的是「居中大字」，小到要凑近看就失去了意义
    constexpr int kCountdownFontPointSize = 34;

    /// 贴边时认为「已经靠边」的容差，逻辑像素
    constexpr int kEdgeSnapTolerance = 24;
} // namespace

namespace GyanisScribe::Gui
{
    QString formatDuration(const int seconds)
    {
        const auto total  = std::max(0, seconds);
        const auto hour   = total / kSecondsPerHour;
        const auto minute = (total % kSecondsPerHour) / kSecondsPerMinute;
        const auto second = total % kSecondsPerMinute;

        if (hour > 0)
        {
            return QString::asprintf("%d:%02d:%02d", hour, minute, second);
        }
        return QString::asprintf("%02d:%02d", minute, second);
    }

    std::optional<QString> countdownTextFor(const int remainingSeconds)
    {
        if (remainingSeconds <= 0)
        {
            return {};
        }
        return QString::number(remainingSeconds);
    }

    QString hudStatusText(const Core::RecordingState state, const int recordedSeconds)
    {
        switch (state)
        {
            case Core::RecordingState::Idle:
                return GyanisScribe::Base::uiText("未在录制");
            case Core::RecordingState::Countdown:
                return GyanisScribe::Base::uiText("准备开始");
            case Core::RecordingState::Recording:
                return GyanisScribe::Base::uiText("录制中");
            case Core::RecordingState::Paused:
                return GyanisScribe::Base::uiText("已暂停（时长不计）");
            case Core::RecordingState::Done:
                return GyanisScribe::Base::uiText("已录 %1").arg(formatDuration(recordedSeconds));
            case Core::RecordingState::Failed:
                return GyanisScribe::Base::uiText("已中止");
        }
        return GyanisScribe::Base::uiText("未在录制");
    }

    QRect snapHudRect(const QRect &draggedRect, const QRect &available)
    {
        if (available.isEmpty() || draggedRect.isEmpty())
        {
            return draggedRect;
        }

        // 先把整块夹进可用区：拖出屏幕的控制条会让用户再也停不下录制
        const auto maxX = std::max(available.left(), available.right() - draggedRect.width() + 1);
        const auto maxY = std::max(available.top(), available.bottom() - draggedRect.height() + 1);
        auto       left = std::clamp(draggedRect.left(), available.left(), maxX);
        auto       top  = std::clamp(draggedRect.top(), available.top(), maxY);

        // 挨着哪条边就贴哪条；上下左右都算，中间区域保持用户放的位置
        auto rect = QRect{left, top, draggedRect.width(), draggedRect.height()};
        if (std::abs(rect.left() - available.left()) <= kEdgeSnapTolerance)
        {
            rect.moveLeft(available.left() + kHudEdgeGap);
        } else if (std::abs(available.right() - rect.right() + 1) <= kEdgeSnapTolerance)
        {
            rect.moveLeft(available.right() - rect.width() - kHudEdgeGap + 1);
        }
        if (std::abs(rect.top() - available.top()) <= kEdgeSnapTolerance)
        {
            rect.moveTop(available.top() + kHudEdgeGap);
        } else if (std::abs(available.bottom() - rect.bottom() + 1) <= kEdgeSnapTolerance)
        {
            rect.moveTop(available.bottom() - rect.height() - kHudEdgeGap + 1);
        }
        return rect;
    }

    RecordingHud::RecordingHud(const Gui::IconProvider &icons, const QRect &screenAvailable, QWidget *parent) :
        QWidget(parent), m_icons(icons), m_available(screenAvailable.isEmpty() ? QRect{0, 0, 1920, 1080} : screenAvailable)
    {
        // 工具窗：不进任务栏、不抢焦点，录制区里出现一个任务栏按钮会污染成品
        setWindowTitle(GyanisScribe::Base::uiText("录屏控制条"));
        setAccessibleName(GyanisScribe::Base::uiText("录屏控制条"));
        setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
        // 工具窗没有系统标题栏，圆角外不能落系统底色：面板由 paintEvent 画，
        // 窗口本身透明，桌面上看到的才是连续曲率的四角
        setObjectName(QStringLiteral("hudRoot"));
        setAttribute(Qt::WA_TranslucentBackground);
        setAutoFillBackground(false);
        // 收起即销毁（控制器那一头写的是「一轮一个」）：控制器拿的是 QPointer，收起后它当场变空；
        // 少了这一档，每一轮录屏都会在桌上留一个藏着不用的控制条
        setAttribute(Qt::WA_DeleteOnClose);

        auto *root = new QVBoxLayout{this};
        root->setContentsMargins(GyanisScribe::Gui::kSpacingSmall, GyanisScribe::Gui::kSpacingTiny, GyanisScribe::Gui::kSpacingSmall, GyanisScribe::Gui::kSpacingTiny);
        root->setSpacing(GyanisScribe::Gui::kSpacingTiny);

        auto *line = new QHBoxLayout;
        line->setSpacing(GyanisScribe::Gui::kSpacingSmall);
        root->addLayout(line);

        auto *dot = new QLabel{QStringLiteral("●"), this};
        dot->setObjectName(QStringLiteral("recordingDot"));
        dot->setAccessibleName(GyanisScribe::Base::uiText("录制指示"));
        line->addWidget(dot);

        m_status = new QLabel{hudStatusText(Core::RecordingState::Idle, 0), this};
        m_status->setAccessibleName(GyanisScribe::Base::uiText("录制状态"));
        GyanisScribe::Gui::applyTextRole(*m_status, GyanisScribe::Gui::TextRole::Body);
        line->addWidget(m_status);

        m_elapsed = new QLabel{formatDuration(0), this};
        m_elapsed->setObjectName(QStringLiteral("metricValue"));
        m_elapsed->setAccessibleName(GyanisScribe::Base::uiText("已录时长"));
        m_elapsed->setToolTip(GyanisScribe::Base::uiText("已录制时长。达到设置中的「最长录制时长」后会自动停止并保存（默认 10 分钟）。"));
        // 等宽数字：一秒一跳时这一列的宽度不能变，否则整条控制条每秒钟抖一次。
        // 时长是纯 ASCII 读数，暗色档可换可变字族并降 40
        GyanisScribe::Gui::applyTextRole(*m_elapsed, GyanisScribe::Gui::TextRole::Metric, GyanisScribe::Gui::TextScript::AsciiOnly);
        line->addWidget(m_elapsed);

        // 取消排在最左：它与「停止并保存」之间隔着暂停键，误点一格不会把录好的那段丢掉
        auto *cancelButton = new Gui::Button{GyanisScribe::Base::uiText("取消"), this};
        m_icons.applyIcon(*cancelButton, "Close");
        cancelButton->setToolTip(GyanisScribe::Base::uiText("放弃本次录制，不保存输出文件"));
        cancelButton->setAccessibleName(GyanisScribe::Base::uiText("取消录屏"));
        m_pauseButton = new Gui::Button{GyanisScribe::Base::uiText("暂停"), this};
        m_icons.applyIcon(*m_pauseButton, "RecordPause");
        m_pauseButton->setAccessibleName(GyanisScribe::Base::uiText("暂停"));
        auto *stopButton = new Gui::Button{GyanisScribe::Base::uiText("停止"), this};
        m_icons.applyIcon(*stopButton, "RecordStop");
        stopButton->setToolTip(GyanisScribe::Base::uiText("停止并保存输出文件"));
        stopButton->setAccessibleName(GyanisScribe::Base::uiText("停止并保存"));
        auto *minimizeButton = new Gui::Button{this};
        m_icons.applyIcon(*minimizeButton, "Tray");
        minimizeButton->setToolTip(GyanisScribe::Base::uiText("最小化到托盘"));
        minimizeButton->setAccessibleName(GyanisScribe::Base::uiText("最小化到托盘"));

        line->addWidget(cancelButton);
        line->addWidget(m_pauseButton);
        line->addWidget(stopButton);
        line->addWidget(minimizeButton);

        m_countdown = new QLabel{this};
        m_countdown->setAccessibleName(GyanisScribe::Base::uiText("倒计时"));
        m_countdown->setAlignment(Qt::AlignCenter);
        // 倒计时大字只在构造时建一次基准字体：先落字号，再交给 applyTabularFigures 记下原始字族与字重。
        // 之后每次 applyState 只改文本与显隐；若每拍都从当前字体重算，暗色档的降重会一拍掉 40
        auto countdownFont = m_countdown->font();
        countdownFont.setPointSize(kCountdownFontPointSize);
        m_countdown->setFont(countdownFont);
        GyanisScribe::Gui::applyTabularFigures(*m_countdown, GyanisScribe::Gui::TextScript::AsciiOnly);
        m_countdown->hide();
        root->addWidget(m_countdown);

        QObject::connect(m_pauseButton, &QPushButton::clicked, this,
                         [this]
                         {
                             // 暂停与继续共用一个键：发哪个请求看当前状态，看按钮文本会随语言漂移
                             if (m_state == Core::RecordingState::Paused)
                             {
                                 emit resumeRequested();
                                 return;
                             }
                             emit pauseRequested();
                         });
        QObject::connect(cancelButton, &QPushButton::clicked, this, &RecordingHud::cancelRequested);
        QObject::connect(stopButton, &QPushButton::clicked, this, &RecordingHud::stopRequested);
        QObject::connect(minimizeButton, &QPushButton::clicked, this,
                         [this]
                         {
                             emit minimized();
                             hide();
                         });

        const auto size = sizeHint().isValid() ? sizeHint() : QSize{260, 44};
        setGeometry(snapHudRect(QRect{m_available.center().x() - size.width() / 2, m_available.bottom() - size.height() - kHudEdgeGap, size.width(), size.height()}, m_available));
    }

    void RecordingHud::applyState(const Core::RecordingState state, const int countdownRemaining, const int recordedSeconds)
    {
        m_state = state;
        m_status->setText(hudStatusText(state, recordedSeconds));
        m_elapsed->setText(formatDuration(recordedSeconds));

        // The controller samples the remaining seconds on its own clock. Only the countdown state owns that overlay;
        // a stale last digit must not stay on top of a recording that has already started.
        const auto countdown = state == Core::RecordingState::Countdown ? countdownTextFor(countdownRemaining) : std::optional<QString>{};
        if (countdown)
        {
            m_countdown->setText(*countdown);
            m_countdown->show();
            m_countdown->raise();
        } else
        {
            m_countdown->hide();
        }
        reflectPauseAction();
    }

    QString RecordingHud::statusText() const
    {
        return m_status == nullptr ? QString{} : m_status->text();
    }

    QString RecordingHud::elapsedText() const
    {
        return m_elapsed == nullptr ? QString{} : m_elapsed->text();
    }

    bool RecordingHud::isCountdownVisible() const
    {
        return m_countdown != nullptr && m_countdown->isVisibleTo(const_cast<RecordingHud *>(this));
    }

    QString RecordingHud::countdownText() const
    {
        return m_countdown == nullptr ? QString{} : m_countdown->text();
    }

    void RecordingHud::refreshThemeIcons()
    {
        m_icons.refreshIcons(*this);
    }

    void RecordingHud::reflectPauseAction()
    {
        // 按钮跟着状态改口：暂停中显示「继续」，否则用户会以为按下去是再暂停一次
        const auto label = m_state == Core::RecordingState::Paused ? GyanisScribe::Base::uiText("继续") : GyanisScribe::Base::uiText("暂停");
        m_pauseButton->setText(label);
        m_pauseButton->setAccessibleName(label);
        m_icons.applyIcon(*m_pauseButton, m_state == Core::RecordingState::Paused ? "RecordStart" : "RecordPause");

        // 会话只认录制中与已暂停这两态的暂停/继续，倒计时里按下去是什么都不做的：
        // 这一格按状态关掉，控制条上才不留一个按了没反应的按钮
        m_pauseButton->setEnabled(m_state == Core::RecordingState::Recording || m_state == Core::RecordingState::Paused);
    }

    void RecordingHud::mousePressEvent(QMouseEvent *event)
    {
        if (event->button() == Qt::LeftButton)
        {
            m_dragOffset = event->position().toPoint();
        }
        QWidget::mousePressEvent(event);
    }

    void RecordingHud::mouseMoveEvent(QMouseEvent *event)
    {
        if ((event->buttons() & Qt::LeftButton) == 0)
        {
            return;
        }
        // 无边框窗没有系统标题栏，拖动只能自己接：位置按全局坐标减掉指针在窗内的偏移
        move(event->globalPosition().toPoint() - m_dragOffset);
    }

    void RecordingHud::mouseReleaseEvent(QMouseEvent *event)
    {
        if (event->button() == Qt::LeftButton)
        {
            setGeometry(snapHudRect(geometry(), m_available));
        }
        QWidget::mouseReleaseEvent(event);
    }

    void RecordingHud::paintEvent(QPaintEvent *)
    {
        QPainter painter{this};
        Core::paintContinuousCorner(painter, QRectF{rect()}, Core::cornerShapeFor(Core::CornerRole::Panel), activePalette().surface,
                                    QPen{activePalette().borderStrong, static_cast<qreal>(themeBorderWidth(activeThemeKind()))});
    }

} // namespace GyanisScribe::Gui
