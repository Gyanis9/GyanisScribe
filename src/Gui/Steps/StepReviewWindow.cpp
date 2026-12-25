#include "Gui/Steps/StepReviewWindow.h"

#include "Base/Paths.h"
#include "Base/Text.h"
#include "Core/Settings/ISettingsStore.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Steps/StepHtmlBuilder.h"
#include "Core/Steps/StepImageMarker.h"
#include "Core/Steps/StepSession.h"
#include "Gui/Controls/Button.h"
#include "Gui/Controls/LineEdit.h"
#include "Gui/Controls/ListWidget.h"
#include "Gui/Controls/MessageDialog.h"
#include "Gui/Steps/StepPdfExporter.h"
#include "Gui/Theme/DesignTokens.h"

#include <QAbstractItemView>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDateTime>
#include <QEventLoop>
#include <QFileDialog>
#include <QFont>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPixmap>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QStringList>
#include <QVBoxLayout>
#include <QWidget>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <exception>
#include <type_traits>
#include <utility>

namespace GyanisScribe::Gui
{
    namespace
    {
        /// 步骤类型的中文标签
        [[nodiscard]] QString stepKindLabel(const Core::StepKind kind)
        {
            switch (kind)
            {
                case Core::StepKind::Click:
                    return Base::uiText("点击");
                case Core::StepKind::WindowChange:
                    return Base::uiText("切换窗口");
                case Core::StepKind::Manual:
                    return Core::manualStepDescription();
            }
            return QString();
        }

        /// 列表项的说明：空说明只写类型标签，不把元素名或窗口标题补回来
        [[nodiscard]] QString stepTitle(const Core::RecordedStep &step)
        {
            const QString description = step.description.trimmed();
            return description.isEmpty() ? stepKindLabel(step.kind) : description;
        }

        /// 列表行的「序号. 类型 · 说明」；说明为空或与类型标签相同时只写类型
        [[nodiscard]] QString stepRowText(const Core::RecordedStep &step, const int displayNumber)
        {
            const QString type        = stepKindLabel(step.kind);
            const QString description = step.description.trimmed();
            if (description.isEmpty() || description == type)
            {
                return Base::uiText("%1. %2").arg(displayNumber).arg(type);
            }
            return Base::uiText("%1. %2 · %3").arg(displayNumber).arg(type, description);
        }

        /// 文件对话框交回的名字没有后缀时补一个，用户只改了主名也不会导出成无后缀文件
        [[nodiscard]] std::filesystem::path withSuffix(const std::filesystem::path &path, const QString &extension)
        {
            if (path.extension().empty())
            {
                auto corrected = path;
                corrected += extension.toStdWString();
                return corrected;
            }
            return path;
        }

        /// 列表行的稳定身份：有缩略图时按图像身份（副本共享 cacheKey），否则按录制字段拼出；
        /// 不含会随调序变化的 index 与可随时改写的说明，删除或移动后仍能认出同一行
        [[nodiscard]] QString stepIdentity(const Core::RecordedStep &step)
        {
            if (!step.thumbnail.isNull())
            {
                return QStringLiteral("image:%1").arg(step.thumbnail.cacheKey());
            }
            const QString recordTime =
                    step.at.isValid() ? QString::number(step.at.toMSecsSinceEpoch()) : QStringLiteral("-");
            const QPoint   globalPoint = step.globalLogicalPoint;
            const QPoint   clickPoint  = step.clickPointInImage;
            const QStringList parts{QString::number(static_cast<int>(step.kind)),
                                    recordTime,
                                    QStringLiteral("%1,%2").arg(globalPoint.x()).arg(globalPoint.y()),
                                    QStringLiteral("%1,%2").arg(clickPoint.x()).arg(clickPoint.y()),
                                    QString::number(step.imageDevicePixelRatio),
                                    step.rightButton ? QStringLiteral("1") : QStringLiteral("0"),
                                    step.windowTitle,
                                    step.processName,
                                    step.elementName,
                                    step.controlType,
                                    step.imagePath,
                                    step.captureError};
            return QStringLiteral("fields:") + parts.join(QLatin1Char{'|'});
        }
    } // namespace

    StepReviewWindow::StepReviewWindow(Core::StepSession &session, Core::ISettingsStore &settings, std::function<Base::Expected<QImage>()> captureForManualStep, QWidget *parent) :
        QDialog(parent), m_session(session), m_settings(settings), m_captureForManualStep(std::move(captureForManualStep))
    {
        setWindowTitle(Base::uiText("步骤记录"));
        setObjectName(QStringLiteral("stepsReview"));
        setMinimumSize(920, 560);
        setSizeGripEnabled(true);

        buildUi();
        refresh();
    }

    StepReviewWindow::~StepReviewWindow()
    {
        waitForRunningExport();
    }

    void StepReviewWindow::buildUi()
    {
        // 顶层窗口的底色由 appRoot 那条样式表规则铺；本窗对象名留给调用方与用例定位
        auto *outer = new QVBoxLayout{this};
        outer->setContentsMargins(0, 0, 0, 0);
        outer->setSpacing(0);

        auto *panel = new QWidget{this};
        panel->setObjectName(QStringLiteral("appRoot"));
        outer->addWidget(panel);

        auto *root = new QVBoxLayout{panel};
        root->setContentsMargins(kSpacingLarge, kSpacingLarge, kSpacingLarge, kSpacingLarge);
        root->setSpacing(kSpacingMedium);

        auto *hint = new QLabel{Base::uiText("核对每一步的说明；可以补一步、调序或删除，确认后导出教程。"), panel};
        hint->setWordWrap(true);
        root->addWidget(hint);

        auto *content = new QHBoxLayout;
        content->setSpacing(kSpacingLarge);
        root->addLayout(content, 1);

        m_list = new ListWidget{panel};
        m_list->setObjectName(QStringLiteral("stepList"));
        m_list->setAccessibleName(Base::uiText("步骤列表"));
        m_list->setSelectionMode(QAbstractItemView::SingleSelection);
        m_list->setIconSize(QSize{Core::kStepThumbnailWidth, Core::kStepThumbnailWidth * 9 / 16});
        m_list->setTextElideMode(Qt::ElideRight);
        m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_list->setMinimumWidth(Core::kStepThumbnailWidth + 2 * kSpacingLarge);
        content->addWidget(m_list, 1);

        auto *editor = new QVBoxLayout;
        editor->setSpacing(kSpacingSmall);
        content->addLayout(editor, 1);

        auto *descriptionLabel = new QLabel{Base::uiText("步骤说明"), panel};
        editor->addWidget(descriptionLabel);

        m_description = new LineEdit{panel};
        m_description->setObjectName(QStringLiteral("stepDescription"));
        m_description->setAccessibleName(Base::uiText("步骤说明"));
        m_description->setMaxLength(Core::kMaximumStepDescriptionLength);
        m_description->setPlaceholderText(Base::uiText("用一句话说明这一步做了什么"));
        editor->addWidget(m_description);

        auto *orderRow = new QHBoxLayout;
        orderRow->setSpacing(kSpacingSmall);
        editor->addLayout(orderRow);

        m_delete = new Button{Base::uiText("删除"), panel};
        m_delete->setObjectName(QStringLiteral("stepDelete"));
        m_delete->setToolTip(Base::uiText("删除当前步骤；后面的序号会自动跟上。"));
        orderRow->addWidget(m_delete);

        m_moveUp = new Button{Base::uiText("上移"), panel};
        m_moveUp->setObjectName(QStringLiteral("stepMoveUp"));
        orderRow->addWidget(m_moveUp);

        m_moveDown = new Button{Base::uiText("下移"), panel};
        m_moveDown->setObjectName(QStringLiteral("stepMoveDown"));
        orderRow->addWidget(m_moveDown);
        orderRow->addStretch(1);

        m_addManual = new Button{Base::uiText("补充一步"), panel};
        m_addManual->setObjectName(QStringLiteral("stepAddManual"));
        m_addManual->setToolTip(Base::uiText("立即抓一张整屏画面，作为新的一步追加到末尾。"));
        editor->addWidget(m_addManual);
        editor->addStretch(1);

        m_exportHtml = new Button{Base::uiText("导出 HTML…"), panel};
        m_exportHtml->setObjectName(QStringLiteral("stepExportHtml"));
        m_exportHtml->setToolTip(Base::uiText("把步骤与截图写成单个 HTML 文件，图片内嵌其中。"));
        editor->addWidget(m_exportHtml);

        m_exportPdf = new Button{Base::uiText("导出 PDF…"), panel};
        m_exportPdf->setObjectName(QStringLiteral("stepExportPdf"));
        m_exportPdf->setToolTip(Base::uiText("把步骤与截图写成 A4 版式的 PDF。"));
        editor->addWidget(m_exportPdf);

        auto *bottom = new QHBoxLayout;
        bottom->setSpacing(kSpacingSmall);
        root->addLayout(bottom);

        m_status = new QLabel{panel};
        m_status->setObjectName(QStringLiteral("stepStatus"));
        m_status->setAccessibleName(Base::uiText("步骤状态"));
        m_status->setWordWrap(true);
        m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
        bottom->addWidget(m_status, 1);

        m_discard = new Button{Base::uiText("放弃记录"), panel};
        m_discard->setObjectName(QStringLiteral("stepDiscard"));
        m_discard->setToolTip(Base::uiText("删除本次记录与全部临时截图。"));
        bottom->addWidget(m_discard);

        QObject::connect(m_list, &QListWidget::currentRowChanged, this,
                         [this](int)
                         {
                             // 选中项换走时先把上一行尚未落库的编辑写回它自己那一行
                             if (m_editIndex)
                             {
                                 applyDescription();
                             }
                             loadSelectedDescription();
                             updateActions();
                         });
        QObject::connect(m_description, &QLineEdit::textEdited, this,
                         [this]
                         {
                             if (!m_editIndex)
                             {
                                 m_editIndex = selectedIndex();
                             }
                         });
        QObject::connect(m_description, &QLineEdit::editingFinished, this, &StepReviewWindow::applyDescription);
        QObject::connect(m_delete, &QPushButton::clicked, this, &StepReviewWindow::deleteSelected);
        QObject::connect(m_moveUp, &QPushButton::clicked, this, [this] { moveSelected(-1); });
        QObject::connect(m_moveDown, &QPushButton::clicked, this, [this] { moveSelected(1); });
        QObject::connect(m_addManual, &QPushButton::clicked, this, &StepReviewWindow::addManualStep);
        QObject::connect(m_exportHtml, &QPushButton::clicked, this, &StepReviewWindow::chooseAndExportHtml);
        QObject::connect(m_exportPdf, &QPushButton::clicked, this, &StepReviewWindow::chooseAndExportPdf);
        QObject::connect(m_discard, &QPushButton::clicked, this,
                         [this]
                         {
                             if (confirmDiscard())
                             {
                                 discardNow();
                             }
                         });
    }

    void StepReviewWindow::refresh()
    {
        const int preferredRow = m_list->currentRow();

        QHash<QString, QList<QListWidgetItem *>> reusable;
        for (int row = 0; row < m_list->count(); ++row)
        {
            QListWidgetItem *item = m_list->item(row);
            reusable[item->data(Qt::UserRole).toString()].append(item);
        }

        QList<QListWidgetItem *> ordered;
        QSet<QString>            liveIconKeys;
        ordered.reserve(static_cast<qsizetype>(m_session.count()));

        // 列表增删与调序都绕开当前行信号，等新列表就位后再统一恢复选中项，避免中途把编辑写回错行
        {
            const QSignalBlocker blocker{m_list};
            for (std::size_t position = 0; position < m_session.count(); ++position)
            {
                const Core::RecordedStep &step          = m_session.steps()[position];
                const int                 displayNumber = static_cast<int>(position) + 1;
                const QString             identity      = stepIdentity(step);

                QListWidgetItem *item = nullptr;
                if (auto bucket = reusable.find(identity); bucket != reusable.end() && !bucket->isEmpty())
                {
                    item = bucket->takeFirst();
                }
                else
                {
                    item = new QListWidgetItem;
                }
                ordered.append(item);

                item->setData(Qt::UserRole, identity);
                const QString text = stepRowText(step, displayNumber);
                if (item->text() != text)
                {
                    item->setText(text);
                }
                const QString tooltip =
                        step.windowTitle.isEmpty() ? stepTitle(step) : Base::uiText("窗口：%1").arg(step.windowTitle);
                if (item->toolTip() != tooltip)
                {
                    item->setToolTip(tooltip);
                }

                // 列表图标只用录制时留在内存里的缩略图：刷新不读盘、不现画标记；
                // 按缩略图身份缓存后，删除或调序只复用已有图标，只有新增或换了缩略图的那一步才重新缩放
                if (!step.thumbnail.isNull())
                {
                    liveIconKeys.insert(identity);
                    auto cached = m_icons.find(identity);
                    if (cached == m_icons.end())
                    {
                        const int width = std::min(Core::kStepThumbnailWidth, step.thumbnail.width());
                        const QImage thumbnail = step.thumbnail.scaledToWidth(width, Qt::SmoothTransformation);
                        cached                 = m_icons.insert(identity, QIcon{QPixmap::fromImage(thumbnail)});
                        ++m_iconBuildCount;
                    }
                    if (item->icon().cacheKey() != cached->cacheKey())
                    {
                        item->setIcon(*cached);
                    }
                }
                else if (!item->icon().isNull())
                {
                    item->setIcon(QIcon{});
                }
            }

            // 会话里已经没有的步骤：先摘下列表项再销毁，图标缓存按存活身份淘汰，避免累积旧缩略图
            for (auto bucket = reusable.begin(); bucket != reusable.end(); ++bucket)
            {
                for (QListWidgetItem *item : *bucket)
                {
                    delete m_list->takeItem(m_list->row(item));
                }
            }
            for (auto cached = m_icons.begin(); cached != m_icons.end();)
            {
                if (!liveIconKeys.contains(cached.key()))
                {
                    cached = m_icons.erase(cached);
                }
                else
                {
                    ++cached;
                }
            }

            // 只把位置不对的行挪到最终位置：已在正确位置的复用行留在原处，不重建也不重设图标
            for (int row = 0; row < static_cast<int>(ordered.size()); ++row)
            {
                QListWidgetItem *wanted  = ordered[row];
                const int        current = m_list->row(wanted);
                if (current == row)
                {
                    continue;
                }
                if (current < 0)
                {
                    m_list->insertItem(row, wanted);
                }
                else
                {
                    m_list->insertItem(row, m_list->takeItem(current));
                }
            }
        }

        if (m_list->count() > 0)
        {
            m_list->setCurrentRow(std::clamp(preferredRow, 0, m_list->count() - 1));
        }
        loadSelectedDescription();
        updateActions();
    }

    std::optional<std::size_t> StepReviewWindow::selectedIndex() const
    {
        const int row = m_list->currentRow();
        if (row < 0 || static_cast<std::size_t>(row) >= m_session.count())
        {
            return std::nullopt;
        }
        return static_cast<std::size_t>(row);
    }

    void StepReviewWindow::loadSelectedDescription()
    {
        const auto index = selectedIndex();
        if (!index)
        {
            m_description->clear();
            m_description->setEnabled(false);
            return;
        }

        m_description->setEnabled(!m_exporting);
        const QString &description = m_session.steps()[*index].description;
        if (m_description->text() != description)
        {
            m_description->setText(description);
        }
    }

    void StepReviewWindow::updateActions()
    {
        const auto index    = selectedIndex();
        const bool hasSteps = m_session.count() > 0;

        // 导出快照的是开始那一刻的步骤集合：运行中禁用所有会改动步骤或说明的控件，
        // 成功提示才始终对应当前内容；结束后按原规则恢复
        m_delete->setEnabled(index.has_value() && !m_exporting);
        m_moveUp->setEnabled(index.has_value() && *index > 0 && !m_exporting);
        m_moveDown->setEnabled(index.has_value() && *index + 1 < m_session.count() && !m_exporting);
        // 后台导出一次只跑一个：运行中禁用两个导出按钮，结束后按步骤数恢复
        m_exportHtml->setEnabled(hasSteps && !m_exporting);
        m_exportPdf->setEnabled(hasSteps && !m_exporting);
        m_addManual->setEnabled(m_session.count() < static_cast<std::size_t>(Core::kMaximumSteps) && !m_exporting);
        m_description->setEnabled(index.has_value() && !m_exporting);
    }

    void StepReviewWindow::applyDescription()
    {
        // 导出中快照已经固定：禁用控件之外再挡一次程序化调用与已投递信号，避免改到会话后与提示不一致
        if (m_exporting)
        {
            return;
        }
        // 写回开始编辑时记下的那一行：期间选中项换了，这段文字也不会落到别的步骤上
        const auto index = m_editIndex ? m_editIndex : selectedIndex();
        m_editIndex.reset();
        if (!index || *index >= m_session.count())
        {
            return;
        }

        const auto written = m_session.setDescription(*index, m_description->text());
        if (!written)
        {
            setStatus(QString::fromStdString(written.error().message), true);
            return;
        }

        const Core::RecordedStep &step = m_session.steps()[*index];
        if (auto *item = m_list->item(static_cast<int>(*index)))
        {
            item->setText(stepRowText(step, static_cast<int>(*index) + 1));
        }

        const auto current = selectedIndex();
        if (!current || *current != *index)
        {
            // 选中项已经换走：编辑框该回到新选中项的说明上，不能留着上一行的文字
            loadSelectedDescription();
            return;
        }
        if (m_description->text() != step.description)
        {
            m_description->setText(step.description);
        }
    }

    void StepReviewWindow::deleteSelected()
    {
        if (m_exporting)
        {
            return;
        }
        const auto index = selectedIndex();
        if (!index)
        {
            return;
        }
        // 删除会让 refresh 让后面的行换位：先在原行上把未落库的编辑写回，不然那一段文字可能落到别的步骤上
        if (m_editIndex)
        {
            applyDescription();
        }
        if (!m_session.remove(*index))
        {
            return;
        }
        refresh();
        setStatus(Base::uiText("已删除一步"), false);
    }

    void StepReviewWindow::moveSelected(const int offset)
    {
        if (m_exporting)
        {
            return;
        }
        const auto index = selectedIndex();
        if (!index)
        {
            return;
        }

        // 调序同样会走 refresh 让行换位：编辑框里那一段先写回它自己那一行
        if (m_editIndex)
        {
            applyDescription();
        }

        const bool moved = offset < 0 ? m_session.moveUp(*index) : m_session.moveDown(*index);
        if (!moved)
        {
            return;
        }

        const int targetRow = static_cast<int>(*index) + offset;
        refresh();
        m_list->setCurrentRow(targetRow);
    }

    void StepReviewWindow::addManualStep()
    {
        if (m_exporting)
        {
            return;
        }
        if (!m_captureForManualStep)
        {
            setStatus(Base::uiText("无法补充步骤：没有可用的抓屏回调"), true);
            return;
        }

        // 抓屏时审核窗必须离开屏幕：隐藏与恢复都由这里负责，注入的抓屏回调只管抓光标所在整屏
        const bool wasVisible = isVisible();
        if (wasVisible)
        {
            hide();
            // 让平台窗口真正收走，抓屏不会拍到刚隐藏的审核窗
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        }

        auto captured = m_captureForManualStep();

        if (wasVisible)
        {
            show();
        }

        if (!captured)
        {
            setStatus(QString::fromStdString(captured.error().message), true);
            return;
        }
        if (captured->isNull())
        {
            setStatus(Base::uiText("没有抓到画面，无法补充这一步"), true);
            return;
        }

        Core::RecordedStep step;
        step.kind        = Core::StepKind::Manual;
        step.at          = QDateTime::currentDateTime();
        step.description = Core::manualStepDescription();

        const auto appended = m_session.append(std::move(step));
        if (!appended)
        {
            setStatus(QString::fromStdString(appended.error().message), true);
            return;
        }

        const std::size_t index = m_session.count() - 1;
        if (const auto attached = m_session.attachImage(index, *captured); !attached)
        {
            setStatus(QString::fromStdString(attached.error().message), true);
            refresh();
            m_list->setCurrentRow(static_cast<int>(index));
            return;
        }

        refresh();
        m_list->setCurrentRow(static_cast<int>(index));
        setStatus(Base::uiText("已补充第 %1 步").arg(static_cast<int>(index) + 1), false);
    }

    void StepReviewWindow::addManualStepForTesting()
    {
        addManualStep();
    }

    void StepReviewWindow::exportHtml(const std::filesystem::path &filePath)
    {
        if (m_exporting)
        {
            return;
        }
        // 先提交尚未落库的说明编辑，保证导出的就是用户在界面上看到的文字；随后只在 GUI 线程
        // 按值快照步骤，读截图、画点击标记也都交给 worker，调用立即返回，不阻塞事件循环
        try
        {
            applyDescription();
            const std::vector<Core::RecordedStep> steps = m_session.steps();
            const QDateTime                       generatedAt = QDateTime::currentDateTime();
            startExport(ExportKind::Html, filePath, steps, generatedAt);
        } catch (const std::exception &error)
        {
            m_lastExportResult = std::unexpected(Base::Error{Base::ErrorCode::InternalError, Base::uiTextUtf8("写入失败") + ": " + error.what()});
            setStatus(QString::fromStdString(m_lastExportResult->error().message), true);
            updateActions();
        } catch (...)
        {
            m_lastExportResult = std::unexpected(Base::Error{Base::ErrorCode::InternalError, Base::uiTextUtf8("写入失败")});
            setStatus(QString::fromStdString(m_lastExportResult->error().message), true);
            updateActions();
        }
    }

    void StepReviewWindow::exportPdf(const std::filesystem::path &filePath)
    {
        if (m_exporting)
        {
            return;
        }
        try
        {
            applyDescription();
            const std::vector<Core::RecordedStep> steps = m_session.steps();
            const QDateTime                       generatedAt = QDateTime::currentDateTime();
            startExport(ExportKind::Pdf, filePath, steps, generatedAt);
        } catch (const std::exception &error)
        {
            m_lastExportResult = std::unexpected(Base::Error{Base::ErrorCode::InternalError, Base::uiTextUtf8("写入失败") + ": " + error.what()});
            setStatus(QString::fromStdString(m_lastExportResult->error().message), true);
            updateActions();
        } catch (...)
        {
            m_lastExportResult = std::unexpected(Base::Error{Base::ErrorCode::InternalError, Base::uiTextUtf8("写入失败")});
            setStatus(QString::fromStdString(m_lastExportResult->error().message), true);
            updateActions();
        }
    }

    // 入队返回后只剩不分配的移动；若 QFuture 的移动构造会抛，就不能在启动前提交活动标记。
    static_assert(std::is_nothrow_move_constructible_v<QFuture<Base::Expected<void>>>);

    void StepReviewWindow::startExport(const ExportKind kind,
                                       const std::filesystem::path &filePath,
                                       std::vector<Core::RecordedStep> steps,
                                       const QDateTime &generatedAt)
    {
        // worker 只拿到按值快照的步骤与路径，不捕获 this，不碰 QObject、QWidget、Session 或临时目录。
        // Qt 6.12 起 QPainter 可跨线程绘制 QImage，QFont/QFontMetricsF 会在线程本地的字体缓存中加载字形，
        // worker 线程的缓存不启动定时器、随线程退出释放；这里显式捕获 std::exception，避免异常被包进
        // QFuture 后在 result() 处意外逃逸
        std::function<void()>            hook = m_exportWorkerHookForTesting;
        std::function<void(std::size_t)> prepareHook = m_exportPrepareHookForTesting;
        // 钩子的拷贝和入队前的状态准备尚未拥有 worker；任何异常都只回滚活动标记，再交给导出入口报错。
        std::function<void()> launchHook = m_exportLaunchHookForTesting;
        std::function<void()> attachHook = m_exportAttachHookForTesting;
        bool hasWorker = false;
        try
        {
            m_exportFuture.reset();
            m_exporting = true;
            m_exportKind = kind;
            m_exportPath = filePath;
            m_lastExportResult.reset();
            setStatus(Base::uiText("正在导出…"), false);
            updateActions();
            if (launchHook)
            {
                launchHook();
            }
            QFuture<Base::Expected<void>> startedFuture = QtConcurrent::run([kind, filePath, steps = std::move(steps), generatedAt, hook = std::move(hook), prepareHook = std::move(prepareHook)]() -> Base::Expected<void> {
                try
                {
                    if (hook)
                    {
                        hook();
                    }
                    std::vector<QImage> images;
                    images.reserve(steps.size());
                    for (std::size_t position = 0; position < steps.size(); ++position)
                    {
                        if (prepareHook)
                        {
                            prepareHook(position);
                        }
                        images.push_back(Core::annotatedStepImage(steps[position], static_cast<int>(position) + 1));
                    }
                    if (kind == ExportKind::Html)
                    {
                        return Core::writeStepHtml(filePath, steps, generatedAt, images);
                    }
                    return writeStepPdf(filePath, steps, generatedAt, images);
                } catch (const std::exception &error)
                {
                    return std::unexpected(Base::Error{Base::ErrorCode::InternalError, Base::uiTextUtf8("写入失败") + ": " + error.what()});
                } catch (...)
                {
                    return std::unexpected(Base::Error{Base::ErrorCode::InternalError, Base::uiTextUtf8("写入失败")});
                }
            });
            // 入队返回后只做不分配的移动：从这里起任务所有权归窗口，随后即使回接失败也不能回滚活动标记。
            m_exportFuture.emplace(std::move(startedFuture));
            hasWorker = true;
        } catch (...)
        {
            if (!hasWorker)
            {
                m_exporting = false;
            }
            throw;
        }

        // 一次只允许一个 watcher 连接：被放弃或析构打断的导出不会再回接本窗。
        // 回接只负责尽早结算；失败时任务仍由 m_exportFuture 持有，直接等这次纯 IO 任务结束并结算它的结果，
        // 不能把回接错误当成导出失败上报，也不能覆盖仍在写盘的导出状态。回接失败很少见，
        // 这次同步等待换取窗口不放行第二个写者、不丢失原任务；正常路径不会走到这里。
        try
        {
            if (attachHook)
            {
                attachHook();
            }
            QObject::disconnect(&m_exportWatcher, nullptr, this, nullptr);
            QObject::connect(&m_exportWatcher, &QFutureWatcher<Base::Expected<void>>::finished, this, &StepReviewWindow::handleExportFinished);
            m_exportWatcher.setFuture(*m_exportFuture);
        } catch (...)
        {
            QObject::disconnect(&m_exportWatcher, nullptr, this, nullptr);
            waitForRunningExport();
        }
    }

    void StepReviewWindow::handleExportFinished()
    {
        // 结果只认窗口持有的原 future，不依赖回接是否成功。等待结算会先断连再同步收尾，
        // 但已投递的旧 finished 事件仍可能在之后才送达：当前任务未结束就不结算，避免提前放行第二个写者。
        if (!m_exporting || !m_exportFuture || !m_exportFuture->isFinished())
        {
            return;
        }
        finishExport();
    }

    void StepReviewWindow::finishExport()
    {
        if (!m_exporting || !m_exportFuture || !m_exportFuture->isFinished())
        {
            return;
        }
        // 先结束活动状态并释放成员里的任务所有权：即使下面的结果读取或后续界面更新抛异常，
        // 也不再占住导出状态或放行第二个写者。工人在入队前已捕获全部自身异常；这里兜住 QPromise
        // 记下的异常（包括 worker 的 catch 在构造错误文案时又分配失败）以及结果读取异常。
        m_exporting = false;
        std::optional<QFuture<Base::Expected<void>>> finishedFuture = std::move(m_exportFuture);
        m_exportFuture.reset();
        Base::Expected<void> result = std::unexpected(Base::Error{Base::ErrorCode::InternalError, Base::uiTextUtf8("写入失败")});
        try
        {
            result = finishedFuture->takeResult();
        } catch (const std::exception &error)
        {
            result = std::unexpected(Base::Error{Base::ErrorCode::InternalError, Base::uiTextUtf8("写入失败") + ": " + error.what()});
        } catch (...)
        {
        }
        settleExport(std::move(result));
    }

    void StepReviewWindow::settleExport(Base::Expected<void> result)
    {
        m_lastExportResult.emplace(std::move(result));
        if (!*m_lastExportResult)
        {
            setStatus(QString::fromStdString(m_lastExportResult->error().message), true);
            updateActions();
            return;
        }
        if (m_exportKind == ExportKind::Html)
        {
            setStatus(Base::uiText("已导出 HTML：%1").arg(Base::Paths::toDisplayText(m_exportPath)), false);
        }
        else
        {
            setStatus(Base::uiText("已导出 PDF：%1").arg(Base::Paths::toDisplayText(m_exportPath)), false);
        }
        updateActions();
    }

    bool StepReviewWindow::isExportingForTesting() const noexcept
    {
        return m_exporting;
    }

    std::optional<Base::Expected<void>> StepReviewWindow::lastExportResultForTesting() const
    {
        return m_lastExportResult;
    }

    void StepReviewWindow::setExportWorkerHookForTesting(std::function<void()> hook)
    {
        m_exportWorkerHookForTesting = std::move(hook);
    }

    void StepReviewWindow::setExportPrepareHookForTesting(std::function<void(std::size_t)> hook)
    {
        m_exportPrepareHookForTesting = std::move(hook);
    }

    void StepReviewWindow::setExportLaunchHookForTesting(std::function<void()> hook)
    {
        m_exportLaunchHookForTesting = std::move(hook);
    }

    void StepReviewWindow::setExportAttachHookForTesting(std::function<void()> hook)
    {
        m_exportAttachHookForTesting = std::move(hook);
    }

    void StepReviewWindow::waitForRunningExport()
    {
        // 先断开回接，不再让已结束导出向本窗投递调用；回接失败也直接等窗口持有的原任务。
        // 本地导出不可取消，只能等它的纯 IO 与排版走完
        QObject::disconnect(&m_exportWatcher, nullptr, this, nullptr);
        if (!m_exporting || !m_exportFuture)
        {
            return;
        }
        m_exportFuture->waitForFinished();
        // 等待期间 worker 可能刚要投递调用：断连会清掉投递，再结算一次结果让状态与按钮保持一致
        if (m_exporting && m_exportFuture)
        {
            finishExport();
        }
    }

    void StepReviewWindow::waitForExportForTesting()
    {
        waitForRunningExport();
    }

    void StepReviewWindow::chooseAndExportHtml()
    {
        const auto suggested = Base::Paths::toDisplayText(suggestedStepExportPath(m_settings, QDateTime::currentDateTime(), QStringLiteral("html")));
        const auto chosen    = QFileDialog::getSaveFileName(this, Base::uiText("导出 HTML 教程"), suggested, Base::uiText("HTML 文件 (*.html)"));
        if (chosen.isEmpty())
        {
            return;
        }
        const auto path = withSuffix(Base::Paths::fromDisplayText(chosen), QStringLiteral(".html"));
        (void) exportHtml(path);
    }

    void StepReviewWindow::chooseAndExportPdf()
    {
        const auto suggested = Base::Paths::toDisplayText(suggestedStepExportPath(m_settings, QDateTime::currentDateTime(), QStringLiteral("pdf")));
        const auto chosen    = QFileDialog::getSaveFileName(this, Base::uiText("导出 PDF 教程"), suggested, Base::uiText("PDF 文件 (*.pdf)"));
        if (chosen.isEmpty())
        {
            return;
        }
        const auto path = withSuffix(Base::Paths::fromDisplayText(chosen), QStringLiteral(".pdf"));
        (void) exportPdf(path);
    }

    QString StepReviewWindow::statusText() const
    {
        return m_status == nullptr ? QString{} : m_status->text();
    }

    int StepReviewWindow::iconBuildCountForTesting() const noexcept
    {
        return m_iconBuildCount;
    }

    int StepReviewWindow::iconCacheSizeForTesting() const noexcept
    {
        return m_icons.size();
    }

    bool StepReviewWindow::confirmDiscard()
    {
        // 一步都不剩时没有可确认的内容，直接清理临时目录，也不惊动注入的确认回调
        if (m_session.count() == 0)
        {
            return true;
        }

        const int stepCount = static_cast<int>(m_session.count());
        if (m_confirmDiscard)
        {
            return m_confirmDiscard(stepCount);
        }

        return MessageDialog::confirm(this, MessageDialogRequest{.title    = Base::uiText("放弃步骤记录"),
                                                                      .body     = Base::uiText("确定放弃这次记录的 %1 步吗？临时截图会被删除，操作无法撤销。").arg(stepCount),
                                                                      .confirmText = Base::uiText("放弃记录"),
                                                                      .cancelText  = Base::uiText("取消"),
                                                                      .destructive = true});
    }

    void StepReviewWindow::setDiscardConfirmation(std::function<bool(int)> confirmation)
    {
        m_confirmDiscard = std::move(confirmation);
    }

    void StepReviewWindow::discardNow()
    {
        // 放弃确认之后可能还有导出在读会话截图：等它走完再删临时目录，不留下悬空读取；
        // 这里先断开回接，导出结果不再改放弃后的状态行
        waitForRunningExport();
        m_session.cleanup();
        emit discardConfirmed();
        accept();
    }

    void StepReviewWindow::discardWithoutConfirmationForTesting()
    {
        discardNow();
    }

    void StepReviewWindow::closeEvent(QCloseEvent *event)
    {
        if (!confirmDiscard())
        {
            event->ignore();
            return;
        }

        discardNow();
        event->accept();
    }

    void StepReviewWindow::reject()
    {
        if (!confirmDiscard())
        {
            return;
        }
        discardNow();
    }

    void StepReviewWindow::setStatus(const QString &text, const bool error)
    {
        m_status->setText(text);
        m_status->setToolTip(text);
        // 出错时加粗：状态行在同一位置轮换成功与失败，字重是唯一不引入主题色的区分
        QFont statusFont = m_status->font();
        statusFont.setBold(error);
        m_status->setFont(statusFont);
    }

    std::filesystem::path suggestedStepExportPath(Core::ISettingsStore &settings, const QDateTime &moment, const QString &extension)
    {
        const auto configured = settings.stringValue(Core::kPathScreenshot, QString{});
        const auto directory  = configured.isEmpty() ? Base::Paths::defaultScreenshotDirectory() : Base::Paths::fromDisplayText(configured);
        const auto name       = Base::Paths::imageFileName(moment, extension.toStdString(), QStringLiteral("GyanisScribe_教程_%date%_%time%"));
        return Base::Paths::uniqueFilePath(directory, name);
    }

} // namespace GyanisScribe::Gui
