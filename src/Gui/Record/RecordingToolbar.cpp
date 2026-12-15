/**
 * @file RecordingToolbar.cpp
 * @brief 录屏浮动工具栏的实现：搭控件、跑置灰规则、把用户的改动报出去
 * @author Gyanis
 * @date 2026-11-22
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#include "Gui/Record/RecordingToolbar.h"

#include "Core/Geometry/ContinuousCorner.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/DesignTokens.h"

#include "Base/Text.h"
#include "Gui/Controls/Button.h"
#include "Gui/Controls/CheckBox.h"
#include "Gui/Controls/ComboBox.h"
#include "Gui/Controls/SpinBox.h"
#include "Gui/Resources/IconProvider.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QPainter>
#include <QPen>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSize>
#include <QSpinBox>
#include <QToolButton>

namespace
{
    using GyanisScribe::Base::uiText;

    /// 格式在控件里存的是 Core 那一份 token，取回来才认得出是哪一档
    [[nodiscard]] QString formatToken(const GyanisScribe::Core::OutputFormat format)
    {
        for (const auto &choice: GyanisScribe::Core::kRecordFormatChoices)
        {
            if (choice.format == format)
            {
                return QString::fromUtf8(choice.token.data());
            }
        }
        return {};
    }

    /// 一格里点不动的理由：GIF 不带声音优先，其次才是设备没配
    [[nodiscard]] QString audioToolTipFor(const bool carriesAudio, const bool deviceConfigured, const QString &readyText)
    {
        if (!carriesAudio)
        {
            return uiText("GIF 动图带不了声音；要留声请把格式换成 MP4");
        }
        if (!deviceConfigured)
        {
            return uiText("还没有选择设备，请到 设置 → 录屏 里先选一个");
        }
        return readyText;
    }

} // namespace

namespace GyanisScribe::Gui
{

    RecordingToolbar::RecordingToolbar(const Gui::IconProvider &icons, const RecordingToolbarOptions &initial, const bool microphoneConfigured, const bool systemSoundConfigured,
                                       QWidget *parent) :
        QWidget{parent}, m_icons{icons}, m_microphoneConfigured{microphoneConfigured}, m_systemSoundConfigured{systemSoundConfigured}, m_options{initial}
    {
        setWindowTitle(uiText("录屏工具栏"));
        setAccessibleName(uiText("录屏工具栏"));
        // 不接焦点：Esc 只由遮罩处理，工具栏一旦能被激活，用户碰一下它上面的格子，
        // 键盘就落过去，层从此收不掉
        setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setObjectName(QStringLiteral("recordingToolbarRoot"));
        setAttribute(Qt::WA_TranslucentBackground);
        setAutoFillBackground(false);

        auto *root = new QHBoxLayout{this};
        root->setContentsMargins(kSpacingSmall, kSpacingTiny, kSpacingSmall, kSpacingTiny);
        root->setSpacing(kSpacingTiny);

        // 模式两格互斥交给 QButtonGroup：和 AnnotationToolbar 一样，点两个按钮走同一套状态
        const auto iconSize       = QSize{static_cast<int>(IconSize::Medium), static_cast<int>(IconSize::Medium)};
        auto       makeModeButton = [this, iconSize](const std::string_view iconName, const QString &label)
        {
            auto *button = new Gui::ToolButton{this};
            m_icons.applyIcon(*button, iconName);
            button->setIconSize(iconSize);
            button->setToolTip(label);
            button->setAccessibleName(label);
            button->setCheckable(true);
            button->setAutoRaise(true);
            return button;
        };
        m_regionButton     = makeModeButton("RecordRegion", uiText("录屏选区"));
        m_fullScreenButton = makeModeButton("RecordFullScreen", uiText("录屏整屏"));
        auto *modeGroup    = new QButtonGroup{this};
        modeGroup->setExclusive(true);
        modeGroup->addButton(m_regionButton);
        modeGroup->addButton(m_fullScreenButton);
        root->addWidget(m_regionButton);
        root->addWidget(m_fullScreenButton);

        m_frameRate = new Gui::SpinBox{this};
        m_frameRate->setRange(1, Core::kMaximumFrameRate);
        m_frameRate->setSuffix(uiText(" 帧/秒"));
        m_frameRate->setAccessibleName(uiText("帧率"));
        root->addWidget(m_frameRate);

        m_format = new Gui::ComboBox{this};
        for (const auto &choice: Core::kRecordFormatChoices)
        {
            m_format->addItem(uiText(choice.label), QString::fromUtf8(choice.token.data()));
        }
        m_format->setAccessibleName(uiText("输出格式"));
        m_format->setToolTip(uiText("GIF 使用两遍调色板，帧率上限为 %1 帧/秒，低于 MP4；MP4 适合较长片段。").arg(Core::kMaximumGifFrameRate));
        root->addWidget(m_format);

        m_countdown = new Gui::SpinBox{this};
        m_countdown->setRange(0, Core::kMaximumCountdownSeconds);
        m_countdown->setSuffix(uiText(" 秒"));
        m_countdown->setAccessibleName(uiText("录制倒计时"));
        m_countdown->setToolTip(uiText("开始录制前倒数几秒；0 表示不倒数。"));
        root->addWidget(m_countdown);

        const auto makeCheck = [this](const std::string_view iconName, const QString &label)
        {
            auto *check = new Gui::CheckBox{this};
            m_icons.applyIcon(*check, iconName);
            check->setText(label);
            check->setAccessibleName(label);
            return check;
        };
        // 两路声音的提示语由 applyGating 写：GIF 或设备没配时那两句要盖掉这里的「能录」说法
        m_microphone      = makeCheck("Microphone", uiText("麦克风"));
        m_systemSound     = makeCheck("SystemAudio", uiText("系统声音"));
        m_cursorHighlight = makeCheck("CursorHighlight", uiText("光标高亮"));
        m_cursorHighlight->setToolTip(uiText("录屏时高亮光标位置，方便看清点在哪里。"));
        root->addWidget(m_microphone);
        root->addWidget(m_systemSound);
        root->addWidget(m_cursorHighlight);

        m_startButton = new Gui::Button{uiText("开始录制"), this};
        m_icons.applyIcon(*m_startButton, "RecordStart");
        m_startButton->setToolTip(uiText("按当前的挑法开始这一轮录屏。"));
        m_startButton->setAccessibleName(uiText("开始录制"));
        root->addWidget(m_startButton);

        m_cancelButton = new Gui::Button{uiText("取消"), this};
        m_icons.applyIcon(*m_cancelButton, "Close");
        m_cancelButton->setToolTip(uiText("关掉工具栏，这一轮不录了。"));
        m_cancelButton->setAccessibleName(uiText("取消"));
        root->addWidget(m_cancelButton);

        applyOptionsToControls();
        applyGating();

        // 用户的每一格改动都走同一个槽：读回值、重跑置灰、发 optionsChanged
        QObject::connect(m_regionButton, &QToolButton::clicked, this, &RecordingToolbar::onControlChanged);
        QObject::connect(m_fullScreenButton, &QToolButton::clicked, this, &RecordingToolbar::onControlChanged);
        QObject::connect(m_frameRate, &QSpinBox::valueChanged, this, &RecordingToolbar::onFrameRateEdited);
        QObject::connect(m_countdown, &QSpinBox::valueChanged, this, &RecordingToolbar::onControlChanged);
        QObject::connect(m_format, &QComboBox::currentIndexChanged, this, &RecordingToolbar::onControlChanged);
        QObject::connect(m_microphone, &QCheckBox::toggled, this, &RecordingToolbar::onControlChanged);
        QObject::connect(m_systemSound, &QCheckBox::toggled, this, &RecordingToolbar::onControlChanged);
        QObject::connect(m_cursorHighlight, &QCheckBox::toggled, this, &RecordingToolbar::onControlChanged);
        QObject::connect(m_startButton, &QPushButton::clicked, this, &RecordingToolbar::startRequested);
        QObject::connect(m_cancelButton, &QPushButton::clicked, this, &RecordingToolbar::cancelRequested);
    }

    RecordingToolbarOptions RecordingToolbar::options() const
    {
        return optionsFromControls();
    }

    void RecordingToolbar::refreshThemeIcons()
    {
        m_icons.refreshIcons(*this);
    }

    int RecordingToolbar::preferredFrameRate() const noexcept
    {
        // 夹取前记下的意图优先；没被夹过就照缓存说
        return m_frameRateIntent > 0 ? m_frameRateIntent : m_options.frameRate;
    }

    void RecordingToolbar::setOptions(const RecordingToolbarOptions &options)
    {
        // 调用方整套换值、且帧率和当前显示的不一样，那一套就是最新事实：夹取时记下的旧快照到此过期。
        // 反过来，把刚读到的值（GIF 下是夹断后的 24）原样送回来不算改主意——
        // 否则「读出来、换格式、送回去」这一圈会把用户挑的 30 丢掉
        if (options.frameRate != m_frameRate->value())
        {
            m_frameRateIntent = 0;
        }
        m_options = options;
        applyOptionsToControls();
        // 换完整套要立刻重跑置灰：从 MP4 换到 GIF 时，两个声音开关必须当场点不动
        applyGating();
    }

    void RecordingToolbar::setRegionAvailable(const bool available)
    {
        m_regionAvailable = available;
        applyGating();
    }

    void RecordingToolbar::paintEvent(QPaintEvent *)
    {
        QPainter painter{this};
        Core::paintContinuousCorner(painter, QRectF{rect()}, Core::cornerShapeFor(Core::CornerRole::Panel), activePalette().surface,
                                    QPen{activePalette().borderStrong, static_cast<qreal>(themeBorderWidth(activeThemeKind()))});
    }

    RecordingToolbarOptions RecordingToolbar::optionsFromControls() const
    {
        RecordingToolbarOptions options;
        options.mode               = currentMode();
        options.frameRate          = m_frameRate->value();
        options.format             = currentFormat();
        options.countdownSeconds   = m_countdown->value();
        options.microphoneEnabled  = m_microphone->isChecked();
        options.systemSoundEnabled = m_systemSound->isChecked();
        options.cursorHighlight    = m_cursorHighlight->isChecked();
        return options;
    }

    void RecordingToolbar::applyOptionsToControls()
    {
        // 铺值不是用户的改动：每格都屏蔽信号，免得铺到一半就被当成「值变了」报出去
        const QSignalBlocker blockRegion{m_regionButton};
        const QSignalBlocker blockFullScreen{m_fullScreenButton};
        const QSignalBlocker blockFrameRate{m_frameRate};
        const QSignalBlocker blockFormat{m_format};
        const QSignalBlocker blockCountdown{m_countdown};
        const QSignalBlocker blockMicrophone{m_microphone};
        const QSignalBlocker blockSystemSound{m_systemSound};
        const QSignalBlocker blockCursor{m_cursorHighlight};

        m_regionButton->setChecked(m_options.mode != Core::RecordMode::FullScreen);
        m_fullScreenButton->setChecked(m_options.mode == Core::RecordMode::FullScreen);

        // 先放开上限再填值：上一档可能是 GIF 留下的 24，不放开的话 30 会被夹掉
        m_frameRate->setMaximum(Core::kMaximumFrameRate);
        m_frameRate->setValue(m_options.frameRate);

        if (const int index = m_format->findData(formatToken(m_options.format)); index >= 0)
        {
            m_format->setCurrentIndex(index);
        }

        m_countdown->setValue(m_options.countdownSeconds);
        m_microphone->setChecked(m_options.microphoneEnabled);
        m_systemSound->setChecked(m_options.systemSoundEnabled);
        m_cursorHighlight->setChecked(m_options.cursorHighlight);
    }

    void RecordingToolbar::applyGating()
    {
        const bool carriesAudio = Core::outputFormatCarriesAudio(currentFormat());

        {
            const QSignalBlocker blocker{m_frameRate};
            const int            maximum = carriesAudio ? Core::kMaximumFrameRate : Core::kMaximumGifFrameRate;

            // 上限压到当前值以下只是「这一档显示不了」，不是用户改了主意：
            // 夹之前把真实挑法记下来，切回 MP4 再还回去（对齐 MainWindow.cpp:1630 的同一句承诺）
            if (carriesAudio)
            {
                if (m_frameRateIntent != 0)
                {
                    m_frameRate->setMaximum(Core::kMaximumFrameRate); // 先放开，否则 30 填不进 GIF 留下的 24
                    m_frameRate->setValue(m_frameRateIntent);
                    m_frameRateIntent = 0;
                }
            } else if (m_frameRateIntent == 0 && m_frameRate->value() > maximum)
            {
                m_frameRateIntent = m_frameRate->value();
            }

            m_frameRate->setMaximum(maximum);
            m_frameRate->setToolTip(carriesAudio ? uiText("录屏的目标帧率。")
                                                 : uiText("GIF 最高 %1 帧/秒；更高帧率肉眼难以分辨，还会显著增加调色板处理量。").arg(Core::kMaximumGifFrameRate));
        }

        // 置灰不改勾选：设备没配只是这一轮录不了，用户补完设备回来还得是这个勾
        m_microphone->setEnabled(carriesAudio && m_microphoneConfigured);
        m_systemSound->setEnabled(carriesAudio && m_systemSoundConfigured);
        m_microphone->setToolTip(audioToolTipFor(carriesAudio, m_microphoneConfigured, uiText("录屏时把麦克风的声音一起录进去。")));
        m_systemSound->setToolTip(audioToolTipFor(carriesAudio, m_systemSoundConfigured, uiText("录屏时把系统发出的声音一起录进去。")));

        m_startButton->setEnabled(currentMode() != Core::RecordMode::Region || m_regionAvailable);

        // 缓存里留的是用户真挑的那一档（夹取前记下的 30），控件上显示的仍是这一档能用的 24：
        // 类内靠它把意图带到下一次还原，所以缓存不能被夹断的值盖掉。
        // 建会话的人读 options()（拿能用的值）；回写设置的人必须读 preferredFrameRate()——
        // GIF 下 options().frameRate 就是 24，拿它写设置会把长期偏好压成 24
        m_options           = optionsFromControls();
        m_options.frameRate = m_frameRateIntent != 0 ? m_frameRateIntent : m_options.frameRate;
    }

    Core::OutputFormat RecordingToolbar::currentFormat() const
    {
        if (const auto parsed = Core::parseRecordFormat(m_format->currentData().toString()); parsed)
        {
            return *parsed;
        }
        return m_options.format;
    }

    Core::RecordMode RecordingToolbar::currentMode() const
    {
        if (m_fullScreenButton->isChecked())
        {
            return Core::RecordMode::FullScreen;
        }
        if (m_regionButton->isChecked())
        {
            return Core::RecordMode::Region;
        }
        return m_options.mode;
    }

    void RecordingToolbar::onFrameRateEdited()
    {
        // 用户亲手拨了这一格，就是最新意图：夹取时记下的旧值就此作废，切回 MP4 也不许复活它
        m_frameRateIntent = 0;
        onControlChanged();
    }

    void RecordingToolbar::onControlChanged()
    {
        // 先跑置灰：GIF 会把帧率夹到 24，夹完再读回来，发出去的值才和用户看到的一致
        applyGating();
        emit optionsChanged();
    }

} // namespace GyanisScribe::Gui
