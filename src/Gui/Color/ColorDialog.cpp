#include "Gui/Color/ColorDialog.h"

#include "Base/Logger.h"
#include "Base/Text.h"
#include "Core/Annotation/AnnotationPalette.h"
#include "Core/Capture/ScreenUtils.h"
#include "Core/Geometry/ContinuousCorner.h"
#include "Core/Pick/ColorFormat.h"
#include "Core/Pick/PickGeometry.h"
#include "Core/Pick/RecentColors.h"
#include "Core/Settings/ISettingsStore.h"
#include "Core/Settings/SettingsKeys.h"
#include "Gui/Color/ColorField.h"
#include "Gui/Color/ColorSwatchGrid.h"
#include "Gui/Controls/Button.h"
#include "Gui/Controls/LineEdit.h"
#include "Gui/Controls/MessageDialog.h"
#include "Gui/Controls/SpinBox.h"
#include "Gui/Pick/ColorPickerOverlay.h"
#include "Gui/Theme/CornerStyle.h"
#include "Gui/Theme/DesignTokens.h"

#include <QCursor>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QScreen>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <format>

namespace
{
    using GyanisScribe::Base::uiText;
    using GyanisScribe::Gui::kSpacingLarge;
    using GyanisScribe::Gui::kSpacingMedium;
    using GyanisScribe::Gui::kSpacingSmall;

    /// 数值框的宽度，逻辑像素：三个数字加步进按钮正好放得下
    constexpr int kNumericWidth = 72;

    /// 当前色的圆形预览边长，逻辑像素
    constexpr int kPreviewEdge = 20;

    /// 造一枚 0..maximum 的数值框
    GyanisScribe::Gui::SpinBox *makeSpin(const int maximum, const QString &name)
    {
        auto *spin = new GyanisScribe::Gui::SpinBox;
        spin->setRange(0, maximum);
        spin->setFixedWidth(kNumericWidth);
        spin->setAccessibleName(name);
        return spin;
    }

    /// 造一段带标签的区
    QVBoxLayout *makeSection(const QString &title, QWidget *host, GyanisScribe::Gui::Button *extra)
    {
        auto *section = new QVBoxLayout;
        section->setSpacing(kSpacingSmall);
        auto *row = new QHBoxLayout;
        row->setSpacing(kSpacingSmall);
        auto *label = new QLabel{title, host};
        row->addWidget(label);
        if (extra != nullptr)
        {
            row->addWidget(extra);
        }
        row->addStretch(1);
        section->addLayout(row);
        return section;
    }
} // namespace

namespace GyanisScribe::Gui
{
    ColorDialog::ColorDialog(Core::ISettingsStore &settings, const QColor &initial, QWidget *parent) : QDialog(parent), m_settings(settings), m_color(initial)
    {
        setObjectName(QStringLiteral("dialogSurface"));
        setWindowTitle(uiText("选择标注颜色"));
        // 顶层窗口要自己铺底：QSS 只给 #appRoot 与 #dialogSurface 上底，少了这句圆角外会露系统灰
        setAttribute(Qt::WA_StyledBackground, true);
        // 色板读配置里那一份；读坏了记一条警告再回落，与标注工具栏同一口径
        if (const auto resolved = Core::annotationPalette(m_settings); resolved)
        {
            m_palette = *resolved;
        } else
        {
            Base::Logger::warning(std::format("自定义色板读不出：{}，本次按内置那八格摆", resolved.error().message));
            m_palette = Core::defaultAnnotationPalette();
        }
        const auto recentLabel    = uiText("最近使用颜色").toStdString();
        const auto recentRecovery = uiText("删除配置中的 %1 可恢复默认设置").arg(QString::fromUtf8(Core::kAnnotationRecentColors)).toStdString();
        if (const auto parsed = Core::parseRecentColors(m_settings.stringListValue(Core::kAnnotationRecentColors, {}), recentLabel, recentRecovery); parsed)
        {
            m_recent = *parsed;
        } else
        {
            Base::Logger::warning(std::format("最近使用颜色读不出：{}，本次从空清单开始", parsed.error().message));
        }

        const int hue = m_color.hue();
        m_hue         = hue >= 0 ? hue : 0;
        buildUi();
        setColor(m_color.isValid() ? m_color : QColor{Qt::red}, m_hue);
    }

    QColor ColorDialog::selectedColor() const
    {
        return m_color;
    }

    void ColorDialog::buildUi()
    {
        auto *root = new QVBoxLayout{this};
        root->setContentsMargins(kSpacingLarge, kSpacingLarge, kSpacingLarge, kSpacingLarge);
        root->setSpacing(kSpacingMedium);

        auto *mainRow = new QHBoxLayout;
        mainRow->setSpacing(kSpacingLarge);
        root->addLayout(mainRow);

        m_field = new ColorField{this};
        m_field->setFixedSize(m_field->sizeHint());
        mainRow->addWidget(m_field, 0, Qt::AlignTop);

        // 右半边：HSV 与 RGB 各一列三行，下面再一行十六进制；排成两列是为了别比色域高出一截
        auto *numbers = new QVBoxLayout;
        numbers->setSpacing(kSpacingSmall);
        mainRow->addLayout(numbers, 1);

        auto *numericRow = new QHBoxLayout;
        numericRow->setSpacing(kSpacingMedium);
        numbers->addLayout(numericRow);

        // 不给 parent：给了就是把它装到对话框上，再加进 numericRow 会报「已经有布局了」
        const auto makeForm = []
        {
            auto *form = new QFormLayout;
            form->setContentsMargins(0, 0, 0, 0);
            form->setHorizontalSpacing(kSpacingSmall);
            form->setVerticalSpacing(kSpacingSmall);
            form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
            return form;
        };

        auto *hsvForm = makeForm();
        m_hueSpin     = makeSpin(359, uiText("色相"));
        m_saturationSpin = makeSpin(255, uiText("饱和度"));
        m_valueSpin   = makeSpin(255, uiText("明度"));
        hsvForm->addRow(uiText("色相"), m_hueSpin);
        hsvForm->addRow(uiText("饱和度"), m_saturationSpin);
        hsvForm->addRow(uiText("明度"), m_valueSpin);
        numericRow->addLayout(hsvForm);

        auto *rgbForm = makeForm();
        m_redSpin     = makeSpin(255, uiText("红"));
        m_greenSpin   = makeSpin(255, uiText("绿"));
        m_blueSpin    = makeSpin(255, uiText("蓝"));
        rgbForm->addRow(uiText("红"), m_redSpin);
        rgbForm->addRow(uiText("绿"), m_greenSpin);
        rgbForm->addRow(uiText("蓝"), m_blueSpin);
        numericRow->addLayout(rgbForm);
        numericRow->addStretch(1);

        auto *hexRow = new QHBoxLayout;
        hexRow->setSpacing(kSpacingSmall);
        numbers->addLayout(hexRow);
        hexRow->addWidget(new QLabel{uiText("十六进制"), this});
        m_hexEdit = new LineEdit{this};
        m_hexEdit->setObjectName(QStringLiteral("colorHexEdit"));
        m_hexEdit->setAccessibleName(uiText("十六进制"));
        m_hexEdit->setMaximumWidth(kNumericWidth * 2 + kSpacingSmall);
        hexRow->addWidget(m_hexEdit);
        hexRow->addStretch(1);
        numbers->addStretch(1);

        // 色板：常用色在上（配置里那份），最近使用在下（工具栏取过的那几个）
        m_addPaletteButton = new Button{uiText("加入色板"), this};
        m_addPaletteButton->setObjectName(QStringLiteral("colorAddToPalette"));
        m_addPaletteButton->setOutlineVisible(true);
        auto *paletteSection = makeSection(uiText("常用色"), this, m_addPaletteButton);
        m_paletteGrid        = new ColorSwatchGrid{this};
        m_paletteGrid->setObjectName(QStringLiteral("colorPaletteGrid"));
        m_paletteGrid->setAccessibleName(uiText("常用色"));
        m_paletteGrid->setColors(m_palette);
        paletteSection->addWidget(m_paletteGrid);
        root->addLayout(paletteSection);

        auto *recentSection = makeSection(uiText("最近使用"), this, nullptr);
        m_recentGrid        = new ColorSwatchGrid{this};
        m_recentGrid->setObjectName(QStringLiteral("colorRecentGrid"));
        m_recentGrid->setAccessibleName(uiText("最近使用"));
        m_recentGrid->setColors(m_recent);
        recentSection->addWidget(m_recentGrid);
        root->addLayout(recentSection);

        auto *buttons = new QHBoxLayout;
        buttons->setSpacing(kSpacingSmall);
        root->addLayout(buttons);
        auto *screenButton = new Button{uiText("屏幕取色"), this};
        screenButton->setObjectName(QStringLiteral("colorPickFromScreen"));
        screenButton->setOutlineVisible(true);
        buttons->addWidget(screenButton);
        buttons->addStretch(1);
        auto *cancel = new Button{uiText("取消"), this};
        cancel->setObjectName(QStringLiteral("colorCancel"));
        cancel->setOutlineVisible(true);
        auto *confirm = new Button{uiText("确定"), this};
        confirm->setObjectName(QStringLiteral("colorConfirm"));
        confirm->setDefault(true);
        confirm->setOutlineVisible(true);
        buttons->addWidget(cancel);
        buttons->addWidget(confirm);

        // 控件之间的接线：所有改动都汇到 setColor 一处，控件互相之间不直连，免得绕成环
        QObject::connect(m_field, &ColorField::colorChanged, this, [this](const QColor &color) { setColor(color, m_field->hue()); });
        QObject::connect(m_hueSpin, &QSpinBox::valueChanged, this, [this](int) { setColor(QColor::fromHsv(m_hueSpin->value(), m_saturationSpin->value(), m_valueSpin->value()), m_hueSpin->value()); });
        QObject::connect(m_saturationSpin, &QSpinBox::valueChanged, this,
                         [this](int) { setColor(QColor::fromHsv(m_hue, m_saturationSpin->value(), m_valueSpin->value()), m_hue); });
        QObject::connect(m_valueSpin, &QSpinBox::valueChanged, this, [this](int) { setColor(QColor::fromHsv(m_hue, m_saturationSpin->value(), m_valueSpin->value()), m_hue); });
        QObject::connect(m_redSpin, &QSpinBox::valueChanged, this,
                         [this](int) { setColor(QColor{m_redSpin->value(), m_greenSpin->value(), m_blueSpin->value()}, -1); });
        QObject::connect(m_greenSpin, &QSpinBox::valueChanged, this,
                         [this](int) { setColor(QColor{m_redSpin->value(), m_greenSpin->value(), m_blueSpin->value()}, -1); });
        QObject::connect(m_blueSpin, &QSpinBox::valueChanged, this,
                         [this](int) { setColor(QColor{m_redSpin->value(), m_greenSpin->value(), m_blueSpin->value()}, -1); });
        // 十六进制只在回车或离焦时认一次：边打边解析的话「#」刚敲下去就被判无效
        QObject::connect(m_hexEdit, &QLineEdit::editingFinished, this,
                         [this]
                         {
                             const QColor typed = QColor::fromString(m_hexEdit->text().trimmed());
                             if (typed.isValid())
                             {
                                 setColor(typed, -1);
                             } else
                             {
                                 // 认不出就退回当前色的写法，不留一段错的文本在框里
                                 QSignalBlocker blocker{m_hexEdit};
                                 m_hexEdit->setText(hexText());
                             }
                         });
        QObject::connect(m_paletteGrid, &ColorSwatchGrid::colorActivated, this, [this](const QColor &color) { setColor(color, -1); });
        QObject::connect(m_recentGrid, &ColorSwatchGrid::colorActivated, this, [this](const QColor &color) { setColor(color, -1); });
        QObject::connect(m_addPaletteButton, &QPushButton::clicked, this, &ColorDialog::addToPalette);
        QObject::connect(screenButton, &QPushButton::clicked, this, &ColorDialog::pickFromScreen);
        QObject::connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        QObject::connect(confirm, &QPushButton::clicked, this, &QDialog::accept);
    }

    QString ColorDialog::hexText() const
    {
        return Core::formatColor(m_color, Core::ColorFormat::Hex, Core::HexCasing::Uppercase);
    }

    void ColorDialog::setColor(const QColor &color, const int hueHint)
    {
        if (!color.isValid())
        {
            return;
        }
        m_color = color;
        if (hueHint >= 0)
        {
            m_hue = hueHint;
        } else if (const int derived = color.hue(); derived >= 0)
        {
            m_hue = derived;
        }
        syncControls();
    }

    void ColorDialog::syncControls()
    {
        // 写控件时一律屏蔽信号：它们自己的 valueChanged 又回到 setColor，会绕成环
        const QSignalBlocker field{m_field};
        const QSignalBlocker hue{m_hueSpin};
        const QSignalBlocker saturation{m_saturationSpin};
        const QSignalBlocker value{m_valueSpin};
        const QSignalBlocker red{m_redSpin};
        const QSignalBlocker green{m_greenSpin};
        const QSignalBlocker blue{m_blueSpin};
        const QSignalBlocker hex{m_hexEdit};

        m_field->setColor(QColor::fromHsv(m_hue, m_color.saturation(), m_color.value()));
        m_hueSpin->setValue(m_hue);
        m_saturationSpin->setValue(m_color.saturation());
        m_valueSpin->setValue(m_color.value());
        m_redSpin->setValue(m_color.red());
        m_greenSpin->setValue(m_color.green());
        m_blueSpin->setValue(m_color.blue());
        m_hexEdit->setText(hexText());
        m_paletteGrid->setCurrentColor(m_color);
        m_recentGrid->setCurrentColor(m_color);
        // 色板满 16 格就没什么可加的：按钮置灰，比点下去什么都不发生更直白
        m_addPaletteButton->setEnabled(m_palette.size() < Core::kPaletteCapacity);
        update();
    }

    void ColorDialog::addToPalette()
    {
        const auto grown = Core::addPaletteColor(m_palette, m_color);
        if (grown.size() == m_palette.size())
        {
            // 同值或满格：按钮已禁用，这里只是兜底
            return;
        }
        m_palette = grown;
        if (auto written = m_settings.setValue(Core::kAnnotationPalette, Core::paletteToTokens(m_palette)); !written)
        {
            // 存不上只记日志：这一轮对话框里色板照用，下次打开才回到旧表
            Base::Logger::warning(std::format("色板没能保存：{}", written.error().message));
        }
        m_paletteGrid->setColors(m_palette);
        m_paletteGrid->setCurrentColor(m_color);
        m_addPaletteButton->setEnabled(m_palette.size() < Core::kPaletteCapacity);
    }

    void ColorDialog::pickFromScreen()
    {
        // 不嵌事件循环等结果：仓内没有这个先例，遮罩又自带 Esc 与点击两条出口
        if (m_picker)
        {
            m_picker->raise();
            m_picker->activateWindow();
            return;
        }
        QScreen *screen = Core::screenAtGlobalPoint(QCursor::pos());
        if (screen == nullptr)
        {
            screen = QGuiApplication::primaryScreen();
        }
        if (screen == nullptr)
        {
            MessageDialog::inform(this, {.title = uiText("选择标注颜色"), .body = uiText("这台机器上没有可用的屏幕，取色没法开始"), .confirmText = uiText("知道了")});
            return;
        }
        const QImage grabbed = screen->grabWindow(0).toImage();
        if (grabbed.isNull())
        {
            Base::Logger::warning("屏幕取色拿到了空图：本平台可能不允许直接抓取屏幕");
            MessageDialog::inform(this,
                                  {.title = uiText("选择标注颜色"),
                                   .body = uiText("这一屏抓不下来：{}。请重试一次").arg(uiText("屏幕取色拿到了空图：本平台可能不允许直接抓取屏幕")),
                                   .confirmText = uiText("知道了")});
            return;
        }
        // 与热键/托盘那条取色同一套设置：写法、字母档、放大镜视野现读配置，读坏了按默认档继续
        std::string complaint;
        const auto  format = Core::colorFormatOrDefault(m_settings.stringValue(Core::kPickFormat, QStringLiteral("Hex")).toStdString(), complaint);
        if (!complaint.empty())
        {
            Base::Logger::warning(std::format("取色写法读不出，按默认继续：{}", complaint));
        }
        std::string magnifierComplaint;
        const auto  magnifierView =
                Core::magnifierViewOrDefault(m_settings.stringValue(Core::kCaptureMagnifierView, QStringLiteral("narrow")).toStdString(), magnifierComplaint);
        if (!magnifierComplaint.empty())
        {
            Base::Logger::warning(std::format("放大镜视野读不出，按默认继续：{}", magnifierComplaint));
        }
        // parent 传对话框：遮罩成了 exec() 的 application-modal 对话框的 transient child，Qt 才不会把它的
        // 鼠标与键盘拦在模态锁外面（遮罩本身在构造里固定为 Qt::Window 顶层窗）
        auto *overlay = new ColorPickerOverlay{Core::frameFromGrabbedImage(grabbed, screen, screen->geometry().size()), screen->geometry(), format,
                                               Core::hexCasingOf(m_settings.boolValue(Core::kPickHexUppercase, true)), magnifierView, activePalette(), this};
        m_picker = overlay;
        overlay->setRecentColors(m_recent);
        QObject::connect(overlay, &ColorPickerOverlay::colorPicked, this,
                         [this](const QColor &color, const QString &)
                         {
                             // 遮罩盖在对话框上，取完还回到对话框继续调，不直接收场
                             setColor(color, -1);
                         });
        // 遮罩收起（取完色、Esc/右键取消或连遮罩一起销毁）之后把焦点还给对话框，继续调色或确定/取消
        QObject::connect(overlay, &QObject::destroyed, this,
                         [this]
                         {
                             if (isVisible())
                             {
                                 raise();
                                 activateWindow();
                             }
                         });
        overlay->showFullScreen();
        overlay->raise();
        overlay->activateWindow();
    }
} // namespace GyanisScribe::Gui
