#include "Gui/Ocr/OcrResultWindow.h"

#include "Core/Content/CsvWriter.h"
#include "Core/Content/MarkdownBuilder.h"
#include "Core/Content/TableDetector.h"
#include "Core/Content/XlsxWriter.h"
#include "Core/Image/ImageFit.h"
#include "Base/Logger.h"
#include "Base/Paths.h"
#include "Base/Text.h"
#include "Plugins/OcrEngines/OcrEngineFactory.h"
#include "Core/Ocr/OcrLanguage.h"
#include "Core/Ocr/OcrTextExporter.h"
#include "Gui/Controls/Button.h"
#include "Gui/Controls/ComboBox.h"
#include "Gui/Controls/TextEdit.h"
#include "Gui/Resources/IconProvider.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/ThemeManager.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QFileDialog>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPen>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QTextEdit>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <string_view>
#include <cmath>
#include <format>
#include <utility>

namespace
{
    using GyanisScribe::Core::OcrResult;

    /// 预览区的建议起始尺寸，逻辑像素：再小就连行框都看不清了
    constexpr int kPreviewMinimumWidth  = 320;
    constexpr int kPreviewMinimumHeight = 240;

    /// 高亮框的线宽，逻辑像素
    constexpr int kHighlightPenWidth = 2;

    /// 置信度从小数换成百分数的倍率
    constexpr double kConfidencePercentScale = 100.0;

    /**
     * @brief 左侧原图预览：等比摆图，再把当前行的方框圈出来
     * @details 它不认识识别结果，只接一张图与一个方框；方框由外层用 Core 的换算算好递进来，
     *          摆图与画框因此必然同源，不会点着第 3 行圈住第 2 行。
     */
    class Preview : public QWidget
    {
    public:
        Preview()
        {
            setMinimumSize(kPreviewMinimumWidth, kPreviewMinimumHeight);
        }

        /// 要画的图；传空图就等于什么都不画
        void setImage(const QImage &image)
        {
            m_image = image;
            update();
        }

        /// 当前高亮方框（预览控件坐标）与颜色；空方框表示不圈任何行
        void setHighlight(const std::optional<QRect> &highlight, const QColor &color)
        {
            m_highlight = highlight;
            m_color     = color;
            update();
        }

    protected:
        void paintEvent(QPaintEvent *) override
        {
            QPainter painter{this};
            if (m_image.isNull())
            {
                return;
            }

            const auto display = GyanisScribe::Core::displayRectFor(size(), m_image.size());
            if (display.isEmpty())
            {
                return;
            }

            // 底图先画，行框后画：框是叠加在图上的说明，不该被图盖住
            painter.drawImage(display, m_image);
            if (!m_highlight)
            {
                return;
            }

            QPen pen{m_color};
            pen.setWidth(kHighlightPenWidth);
            painter.setPen(pen);
            painter.drawRect(*m_highlight);
        }

    private:
        QImage               m_image;            ///< 原图
        std::optional<QRect> m_highlight;        ///< 当前行的方框
        QColor               m_color{Qt::black}; ///< 方框颜色，由外层按主题给
    };

    /**
     * @brief 造一个带图标、tooltip 与无障碍名的工具按钮
     * @param icons 图标供给器
     * @param iconName 图标名，必须真的在资源里
     * @param label 中文动作名，同时用作 tooltip 与无障碍名
     * @return 归调用方所有的按钮
     */
    QToolButton *makeToolButton(GyanisScribe::Gui::IconProvider &icons, std::string_view iconName, const QString &label)
    {
        auto *button = new GyanisScribe::Gui::ToolButton;
        icons.applyIcon(*button, iconName);
        button->setToolTip(label);
        button->setAccessibleName(label);
        button->setAutoRaise(true);
        return button;
    }

    /**
     * @brief 把结果里带回来的语言标签对到词表里的规范写法
     * @param language 后端写进 OcrResult 的标签，大小写可能不规范，例如 ZH-HANS
     * @return 词表里只差大小写的那个规范标签；认不出的原样返回
     * @details 摘要翻译与下拉查找都按规范串走：后端即使交回大小写不同的写法，
     *          界面仍要选中对应语言、显示正式界面名，而不是露出裸标签或停在上一个语言上。
     */
    QString canonicalOcrTag(const QString &language)
    {
        for (const auto &tag: GyanisScribe::Core::supportedOcrLanguageTags())
        {
            if (tag.compare(language, Qt::CaseInsensitive) == 0)
            {
                return tag;
            }
        }
        return language;
    }

    /// 导出对话框的默认文件名：与成品图同一套名字规则，只在末尾换扩展名
    std::filesystem::path suggestedExportPath(const QString &extension, const QString &nameTemplate)
    {
        return GyanisScribe::Base::Paths::defaultScreenshotDirectory() /
               GyanisScribe::Base::Paths::fromDisplayText(GyanisScribe::Base::Paths::imageFileName(QDateTime::currentDateTime(), extension.toStdString(), nameTemplate));
    }
} // namespace

namespace GyanisScribe::Gui
{
    int lineIndexForBlock(const Core::OcrResult &result, const int blockIndex)
    {
        // 块序号可能多于结果行数（行文本本身带换行时就会多出一块），越界一律不圈
        if (blockIndex < 0 || blockIndex >= static_cast<int>(result.lines.size()))
        {
            return -1;
        }
        return blockIndex;
    }

    std::optional<QRect> highlightRectFor(const Core::OcrResult &result, const int lineIndex, const QSize &imageSize, const QSize &previewSize)
    {
        if (lineIndex < 0 || lineIndex >= static_cast<int>(result.lines.size()))
        {
            return {};
        }

        const auto lineRect = result.lines[lineIndex].boundingBox;
        if (lineRect.isEmpty())
        {
            return {};
        }

        const auto display = Core::displayRectFor(previewSize, imageSize);
        if (display.isEmpty())
        {
            return {};
        }
        return Core::imageRectToDisplay(lineRect, imageSize, display);
    }

    QString statusLineFor(const Core::OcrResult &result, const QSize &imageSize)
    {
        if (result.isEmpty())
        {
            // 空结果不是失败：把「这一张里没字」与「认不出」分开说，用户才知道下一步该换图还是换语言
            return QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("未识别到文字。可更换识别语言后重试，或重新截取更清晰的图像。")).c_str());
        }

        // 置信度按后端给不给得出分两种写法：给不出这一路读数就写「未提供」，
        // 打一个 0% 会被读成「这张图认得很差」，可它说的其实是「这个后端不报这个数」
        const std::string confidenceReadout = result.averageConfidence ? std::format("{}%", static_cast<int>(std::lround(*result.averageConfidence * kConfidencePercentScale)))
                                                                       : GyanisScribe::Base::uiTextUtf8("未提供");
        // 语言写界面名而不是标签：这一整行是给用户读的，标签只留在设置与导出里
        return QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("{} 行 · 平均置信度 {} · 图像 {}×{} · 语言 {}"), result.lines.size(),
                                                              confidenceReadout, imageSize.width(), imageSize.height(), Core::ocrLanguageLabel(canonicalOcrTag(result.language)).toStdString())
                                         .c_str());
    }

    OcrResultWindow::OcrResultWindow(QImage image, Core::OcrResult result, Gui::IconProvider &icons, const Gui::ThemeManager &theme, QString nameTemplate, QWidget *parent) :
        QWidget(parent), m_image(std::move(image)), m_result(std::move(result)), m_icons(icons), m_theme(theme), m_nameTemplate(std::move(nameTemplate))
    {
        setWindowTitle(GyanisScribe::Base::uiText("识别结果"));
        setWindowIcon(m_icons.brandIcon());
        // 顶层窗口自己铺底：样式表只给具名的根上底色
        setObjectName(QStringLiteral("appRoot"));
        setAttribute(Qt::WA_StyledBackground, true);
        // 图标是取色那一刻的快照：识别结果窗可能常开着，换主题后按名字重取；高亮框也要按新主色重画
        QObject::connect(&m_theme, &GyanisScribe::Gui::ThemeManager::themeChanged, this,
                         [this]
                         {
                             m_icons.refreshIcons(*this);
                             if (m_preview != nullptr)
                             {
                                 refreshPreview();
                             }
                         });

        auto *root = new QHBoxLayout{this};
        root->setContentsMargins(GyanisScribe::Gui::kSpacingLarge, GyanisScribe::Gui::kSpacingLarge, GyanisScribe::Gui::kSpacingLarge, GyanisScribe::Gui::kSpacingLarge);
        root->setSpacing(GyanisScribe::Gui::kSpacingMedium);
        m_preview = new Preview;
        m_preview->setObjectName(QStringLiteral("ocrPreview"));
        root->addWidget(m_preview, 3);

        auto *right = new QVBoxLayout;
        root->addLayout(right, 2);

        m_text = new Gui::TextEdit;
        m_text->setReadOnly(true);
        m_text->setAccessibleName(GyanisScribe::Base::uiText("识别文本"));
        right->addWidget(m_text);

        m_status = new QLabel{statusLineFor(m_result, m_image.size()), this};
        m_status->setAccessibleName(GyanisScribe::Base::uiText("识别摘要"));
        // 摘要含中文与计数：只上等宽数字，不降字重
        applyTabularFigures(*m_status, TextScript::Mixed);
        right->addWidget(m_status);

        // 内容动作单独成行：与底部的复制/导出/语言同排会挤成一团，读不出哪些动作跟当前内容走
        m_contentActions = new QWidget{this};
        m_contentActions->setObjectName(QStringLiteral("ocrContentActions"));
        auto *contentActions = new QHBoxLayout{m_contentActions};
        contentActions->setContentsMargins(0, 0, 0, 0);
        m_copyMarkdown = makeToolButton(m_icons, "OcrExport", GyanisScribe::Base::uiText("复制 Markdown"));
        m_copyMarkdown->setObjectName(QStringLiteral("ocrCopyMarkdown"));
        m_exportCsv = makeToolButton(m_icons, "OcrExport", GyanisScribe::Base::uiText("导出表格 CSV"));
        m_exportCsv->setObjectName(QStringLiteral("ocrExportCsv"));
        m_exportXlsx = makeToolButton(m_icons, "Export", GyanisScribe::Base::uiText("导出表格 XLSX"));
        m_exportXlsx->setObjectName(QStringLiteral("ocrExportXlsx"));
        contentActions->addWidget(m_copyMarkdown);
        contentActions->addWidget(m_exportCsv);
        contentActions->addWidget(m_exportXlsx);
        contentActions->addStretch(1);
        right->addWidget(m_contentActions);

        auto *buttons = new QHBoxLayout;
        right->addLayout(buttons);

        auto *copyAll     = makeToolButton(m_icons, "Copy", GyanisScribe::Base::uiText("复制全部"));
        auto *copyPart    = makeToolButton(m_icons, "OcrCopy", GyanisScribe::Base::uiText("复制选中"));
        auto *exportTxt   = makeToolButton(m_icons, "OcrExport", GyanisScribe::Base::uiText("导出 TXT"));
        auto *exportJson  = makeToolButton(m_icons, "Save", GyanisScribe::Base::uiText("导出 JSON"));
        auto *rerun       = makeToolButton(m_icons, "Refresh", GyanisScribe::Base::uiText("重新识别"));
        auto *closeButton = makeToolButton(m_icons, "Close", GyanisScribe::Base::uiText("关闭"));
        m_language = new Gui::ComboBox;
        // 下拉里摆的是语言名，itemData 里带的是标签：信号与摘要用的仍是后端认得的那一个
        for (const auto &tag: Core::supportedOcrLanguageTags())
        {
            m_language->addItem(Core::ocrLanguageLabel(tag), tag);
        }
        m_language->setAccessibleName(GyanisScribe::Base::uiText("识别语言"));

        buttons->addWidget(copyAll);
        buttons->addWidget(copyPart);
        buttons->addWidget(exportTxt);
        buttons->addWidget(exportJson);
        buttons->addWidget(m_language);
        buttons->addWidget(rerun);
        buttons->addWidget(closeButton);
        buttons->addStretch(1);

        setResult(m_image, m_result);

        QObject::connect(m_text, &QTextEdit::cursorPositionChanged, this,
                         [this]
                         {
                             // 光标落在哪一块就圈哪一行的方框；块序号对不上结果时不圈，而不是圈错行
                             m_lineIndex = lineIndexForBlock(m_result, m_text->textCursor().blockNumber());
                             refreshPreview();
                         });

        QObject::connect(copyAll, &QToolButton::clicked, this,
                         [this]
                         {
                             if (copyAllToClipboard().isEmpty())
                             {
                                 emit messageForUser(GyanisScribe::Base::uiText("未识别到可复制的文字"), Gui::ToastKind::Information);
                                 return;
                             }
                             emit messageForUser(GyanisScribe::Base::uiText("已复制全部文字"), Gui::ToastKind::Success);
                         });
        QObject::connect(copyPart, &QToolButton::clicked, this,
                         [this]
                         {
                             if (copySelectionToClipboard().isEmpty())
                             {
                                 emit messageForUser(GyanisScribe::Base::uiText("请先在右侧选中要复制的文字"), Gui::ToastKind::Information);
                                 return;
                             }
                             emit messageForUser(GyanisScribe::Base::uiText("已复制选中文字"), Gui::ToastKind::Success);
                         });
        // 重认一律带上本窗口显示的原图：协调器手里的最新一张可能是别的图，不能拿它来顶
        QObject::connect(rerun, &QToolButton::clicked, this, [this] { emit recognizeRequested(m_image, selectedLanguage()); });
        QObject::connect(m_language, &QComboBox::currentIndexChanged, this,
                         [this](int index)
                         {
                             // 换语言立刻重认：让用户选完还要再点一次是多余的第三步
                             emit recognizeRequested(m_image, m_language->itemData(index).toString());
                         });
        QObject::connect(exportTxt, &QToolButton::clicked, this, [this] { chooseAndExportTxt(); });
        QObject::connect(exportJson, &QToolButton::clicked, this, [this] { chooseAndExportJson(); });
        QObject::connect(m_copyMarkdown, &QToolButton::clicked, this,
                         [this]
                         {
                             if (copyMarkdownToClipboard().isEmpty())
                             {
                                 emit messageForUser(GyanisScribe::Base::uiText("未识别到可复制的文字"), Gui::ToastKind::Information);
                                 return;
                             }
                             emit messageForUser(GyanisScribe::Base::uiText("已复制 Markdown"), Gui::ToastKind::Success);
                         });
        QObject::connect(m_exportCsv, &QToolButton::clicked, this, [this] { chooseAndExportCsv(); });
        QObject::connect(m_exportXlsx, &QToolButton::clicked, this, [this] { chooseAndExportXlsx(); });
        QObject::connect(closeButton, &QToolButton::clicked, this, &QWidget::close);
    }

    void OcrResultWindow::setResult(const QImage &image, const Core::OcrResult &result)
    {
        m_image     = image;
        m_result    = result;
        m_lineIndex = -1;
        m_highlight = {};
        m_table     = Core::detectTable(m_result);
        m_text->setPlainText(result.text());

        // 摘要与语言下拉都要跟着结果走：换语言重认之后旧摘要留在屏上比报错更难查
        QString status = statusLineFor(m_result, m_image.size());
        if (m_table.found)
        {
            // 复杂表没有导出出口，但检测本身值得说一句；不写原因，用户只会以为表格没认出来
            status += QLatin1Char(' ') + (m_table.complex ? GyanisScribe::Base::uiText("· 检测到复杂表格，暂不支持导出 CSV") : GyanisScribe::Base::uiText("· 检测到表格，可导出 CSV"));
        }
        m_status->setText(status);
        // 动作行只按结果收放，不读控件当前是否可见：窗口还没显示时 isVisible 一律为假
        m_copyMarkdown->setVisible(hasMarkdownAction());
        m_exportCsv->setVisible(hasCsvAction());
        m_exportXlsx->setVisible(hasCsvAction());
        m_contentActions->setVisible(hasMarkdownAction() || hasCsvAction());
        // 后端交回的标签大小写可能不规范：按规范串找，否则下拉停在上一个语言上，摘要也成了裸标签
        if (const int index = m_language->findData(canonicalOcrTag(m_result.language)); index >= 0)
        {
            const QSignalBlocker blocker{m_language};
            m_language->setCurrentIndex(index);
        }
        refreshPreview();
    }

    void OcrResultWindow::setRecognitionFailed(const QString &message)
    {
        // 旧语言的文字不能留在屏上被复制或导出：结果清空、动作收起，只剩底图、选中的语言与失败原因
        m_result    = {};
        m_lineIndex = -1;
        m_highlight = {};
        m_table     = {};
        m_text->clear();
        m_status->setText(message);
        m_copyMarkdown->setVisible(false);
        m_exportCsv->setVisible(false);
        m_exportXlsx->setVisible(false);
        m_contentActions->setVisible(false);
        refreshPreview();
    }

    QString OcrResultWindow::selectedLanguage() const
    {
        return m_language->currentData().toString();
    }

    QString OcrResultWindow::copyAllToClipboard()
    {
        auto text = m_result.text();
        if (text.isEmpty())
        {
            return {};
        }
        QApplication::clipboard()->setText(text);
        return text;
    }

    QString OcrResultWindow::copySelectionToClipboard()
    {
        auto selected = m_text->textCursor().selectedText();
        if (selected.isEmpty())
        {
            return {};
        }
        // selectedText() 用段落分隔符与行分隔符表示换行；原样塞进剪贴板，粘到别的程序会多出异常字符
        selected.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
        selected.replace(QChar::LineSeparator, QLatin1Char('\n'));
        QApplication::clipboard()->setText(selected);
        return selected;
    }

    QString OcrResultWindow::copyMarkdownToClipboard()
    {
        const auto markdown = Core::buildMarkdown(m_result, m_table);
        if (markdown.isEmpty())
        {
            return {};
        }
        QGuiApplication::clipboard()->setText(markdown);
        return markdown;
    }

    Base::Expected<void> OcrResultWindow::exportTxt(const std::filesystem::path &filePath)
    {
        return Core::writeTextFile(filePath, Core::toTxt(m_result));
    }

    Base::Expected<void> OcrResultWindow::exportJson(const std::filesystem::path &filePath)
    {
        return Core::writeTextFile(filePath, Core::toJson(m_result, m_image.size()));
    }

    Base::Expected<void> OcrResultWindow::exportCsv(const std::filesystem::path &filePath)
    {
        return Core::writeCsvFile(filePath, m_table);
    }

    Base::Expected<void> OcrResultWindow::exportXlsx(const std::filesystem::path &filePath)
    {
        return Core::writeXlsxFile(filePath, m_table);
    }

    bool OcrResultWindow::hasMarkdownAction() const
    {
        return !m_result.text().trimmed().isEmpty();
    }

    bool OcrResultWindow::hasCsvAction() const
    {
        return m_table.found && !m_table.complex;
    }

    QString OcrResultWindow::statusText() const
    {
        return m_status == nullptr ? QString{} : m_status->text();
    }

    void OcrResultWindow::resizeEvent(QResizeEvent *event)
    {
        QWidget::resizeEvent(event);
        // 方框是按控件尺寸算的：窗口拖动之后必须重算，否则圈的位置整体偏移
        refreshPreview();
    }

    void OcrResultWindow::refreshPreview()
    {
        auto *preview = dynamic_cast<Preview *>(m_preview);
        preview->setImage(m_image);
        m_highlight = highlightRectFor(m_result, m_lineIndex, m_image.size(), m_preview->size());
        preview->setHighlight(m_highlight, m_theme.palette().accent);
    }

    void OcrResultWindow::chooseAndExportTxt()
    {
        const auto suggested = suggestedExportPath(QStringLiteral("txt"), m_nameTemplate);
        const auto chosen    = QFileDialog::getSaveFileName(this, GyanisScribe::Base::uiText("导出 TXT"), QString::fromStdWString(suggested.wstring()),
                                                            GyanisScribe::Base::uiText("文本文件 (*.txt)"));
        // 取消对话框不是失败：不提示、也不动已有结果
        if (chosen.isEmpty())
        {
            return;
        }
        const auto path = chosen.toStdWString();
        if (auto exported = exportTxt(path); !exported)
        {
            const auto message =
                    QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("导出 TXT 失败：{}。请更换输出目录后重试。"), exported.error().message).c_str());
            Base::Logger::warning(message.toStdString());
            emit messageForUser(message, Gui::ToastKind::Danger);
            return;
        }
        emit messageForUser(GyanisScribe::Base::uiText("已导出 TXT：") + chosen, Gui::ToastKind::Success);
    }

    void OcrResultWindow::chooseAndExportJson()
    {
        const auto suggested = suggestedExportPath(QStringLiteral("json"), m_nameTemplate);
        const auto chosen    = QFileDialog::getSaveFileName(this, GyanisScribe::Base::uiText("导出 JSON"), QString::fromStdWString(suggested.wstring()),
                                                            GyanisScribe::Base::uiText("JSON 文件 (*.json)"));
        if (chosen.isEmpty())
        {
            return;
        }
        const auto path = chosen.toStdWString();
        if (auto exported = exportJson(path); !exported)
        {
            const auto message =
                    QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("导出 JSON 失败：{}。请更换输出目录后重试。"), exported.error().message).c_str());
            Base::Logger::warning(message.toStdString());
            emit messageForUser(message, Gui::ToastKind::Danger);
            return;
        }
        emit messageForUser(GyanisScribe::Base::uiText("已导出 JSON：") + chosen, Gui::ToastKind::Success);
    }

    void OcrResultWindow::chooseAndExportCsv()
    {
        const auto suggested = suggestedExportPath(QStringLiteral("csv"), m_nameTemplate);
        const auto chosen    = QFileDialog::getSaveFileName(this, GyanisScribe::Base::uiText("导出表格 CSV"), QString::fromStdWString(suggested.wstring()),
                                                            GyanisScribe::Base::uiText("CSV 文件 (*.csv)"));
        if (chosen.isEmpty())
        {
            return;
        }
        const auto path = chosen.toStdWString();
        if (auto exported = exportCsv(path); !exported)
        {
            const auto message = QString::fromUtf8(
                    GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("导出表格 CSV 失败：{}。请更换输出目录后重试。"), exported.error().message).c_str());
            Base::Logger::warning(message.toStdString());
            emit messageForUser(message, Gui::ToastKind::Danger);
            return;
        }
        emit messageForUser(GyanisScribe::Base::uiText("已导出表格 CSV：") + chosen, Gui::ToastKind::Success);
    }

    void OcrResultWindow::chooseAndExportXlsx()
    {
        const auto suggested = suggestedExportPath(QStringLiteral("xlsx"), m_nameTemplate);
        const auto chosen    = QFileDialog::getSaveFileName(this, GyanisScribe::Base::uiText("导出表格 XLSX"), QString::fromStdWString(suggested.wstring()),
                                                            GyanisScribe::Base::uiText("Excel 工作簿 (*.xlsx)"));
        // 取消对话框不是失败：不提示、也不动已有结果
        if (chosen.isEmpty())
        {
            return;
        }
        const auto path = chosen.toStdWString();
        if (auto exported = exportXlsx(path); !exported)
        {
            const auto message = QString::fromUtf8(
                    GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("导出表格 XLSX 失败：{}。请更换输出目录后重试。"), exported.error().message).c_str());
            Base::Logger::warning(message.toStdString());
            emit messageForUser(message, Gui::ToastKind::Danger);
            return;
        }
        emit messageForUser(GyanisScribe::Base::uiText("已导出表格 XLSX：") + chosen, Gui::ToastKind::Success);
    }

} // namespace GyanisScribe::Gui
