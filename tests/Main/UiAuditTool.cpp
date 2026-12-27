// 界面审查出图工具：离屏起真部件逐面拍 PNG，并把 sizeHint / minimumSizeHint / 实际几何打进 stdout。
// 证据的去向是仓外 GyanisScribe-Reports/ 里那份界面审查台账。
// 与 UiShotTool 并列而不合并：那一份服务 README 的十张文档图（产物要进 docs/images），
// 这一份服务审查台账（产物只进临时目录）；两份拍摄清单会各自长，共用一份配置反而互相牵制。
// 与 CrashProbe / UiShotTool 同一条理由不是产品的一部分：不进安装包、不挂产品入口。
// 跑法：UiAuditTool <输出目录>；stdout 每行是「图名: 实际尺寸 sizeHint minimumSizeHint」。

#include "App/TrayController.h"
#include "Base/Text.h"
#include "Core/Annotation/AnnotationPalette.h"
#include "Core/Capture/SourceInfo.h"
#include "Gui/Annotation/AnnotationToolbar.h"
#include "Gui/Annotation/AnnotationToolbarGeometry.h"
#include "Core/BugReport/BugReport.h"
#include "Core/Privacy/PiiTypes.h"
#include "Gui/BugReport/BugReportDialog.h"
#include "Gui/Color/ColorDialog.h"
#include "Main/MainWindow.h"
#include "Core/History/HistoryRules.h"
#include "Core/History/HistoryStore.h"
#include "Core/History/HistoryTypes.h"
#include "Core/Memory/MemoryIndex.h"
#include "Core/Ocr/OcrTypes.h"
#include "Core/Pick/RecentColors.h"
#include "Core/Record/RecordingSession.h"
#include "Gui/Capture/CaptureOverlay.h"
#include "Gui/Controls/ComboBox.h"
#include "Gui/Controls/MessageDialog.h"
#include "Gui/Controls/Toast.h"
#include "Gui/Memory/MemoryExcludeDialog.h"
#include "Gui/Ocr/OcrResultWindow.h"
#include "Gui/Pin/PinGroupManagerWindow.h"
#include "Gui/Pin/PinManager.h"
#include "Gui/Privacy/PrivacyReviewDialog.h"
#include "Gui/Pin/PinWindow.h"
#include "Gui/Record/RecordingHud.h"
#include "Gui/Share/ShareDialog.h"
#include "Platform/IPlatformIntegration.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/Resources/IconProvider.h"
#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/SquircleStyle.h"
#include "Gui/Theme/ThemeManager.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QFont>
#include <QFontDatabase>
#include <QFormLayout>
#include <QAbstractItemView>
#include <QHBoxLayout>
#include <QToolButton>
#include <QImage>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QSystemTrayIcon>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include <QScreen>
#include <QStackedWidget>
#include <QString>
#include <QTextEdit>
#include <QThread>
#include <QWidget>

#include <array>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
    /**
     * @brief 抓一张图并把尺寸读数打进 stdout
     * @param widget 已经 show 过的控件（隐藏的窗口上布局不给子控件算位置）
     * @param outputDirectory 出图目录
     * @param name 图名（也是读数行里的标签）
     */
    void shoot(QWidget &widget, const std::filesystem::path &outputDirectory, const char *name)
    {
        // 换肤/换档之后样式是整片重抛的：多泵几轮事件并强制重绘一次，
        // 免得抓到半新半旧的帧（实测只泵一次会拍到底部一条旧底的带子）
        for (int round = 0; round < 3; ++round)
        {
            QCoreApplication::processEvents();
        }
        widget.repaint();
        QCoreApplication::processEvents();
        const auto pixmap   = widget.grab();
        const auto filePath = outputDirectory / std::format("{}.png", name);
        pixmap.save(QString::fromUtf8(filePath.string().c_str()));
        const auto hint    = widget.sizeHint();
        const auto minimum = widget.minimumSizeHint();
        std::printf("%s: actual=%dx%d sizeHint=%dx%d minimumSizeHint=%dx%d\n", name, widget.width(), widget.height(), hint.width(), hint.height(), minimum.width(),
                    minimum.height());
    }

    /// 16 格满配色板：按色相环均匀取，每一格彼此分得开，量宽度时不受同色观感影响
    std::vector<QColor> fullPalette()
    {
        std::vector<QColor> palette;
        const auto          step = 360 / static_cast<int>(GyanisScribe::Core::kPaletteCapacity);
        for (int index = 0; index < static_cast<int>(GyanisScribe::Core::kPaletteCapacity); ++index)
        {
            palette.push_back(QColor::fromHsv((index * step) % 360, 200, 220));
        }
        return palette;
    }

    /// 6 格最近使用色：与色板区分开的一组深色
    std::vector<QColor> fullRecentColors()
    {
        std::vector<QColor> recent;
        for (int index = 0; index < static_cast<int>(GyanisScribe::Core::kRecentColorCapacity); ++index)
        {
            recent.push_back(QColor::fromHsv(210 - index * 12, 160 + index * 8, 120 + index * 16));
        }
        return recent;
    }

    /// 一张「像屏幕」的假帧：深底 + 三块面板 + 两行字，遮罩读数与放大镜看得到内容
    QImage syntheticScreen(const QSize &size)
    {
        QImage   image{size, QImage::Format_ARGB32_Premultiplied};
        QPainter painter{&image};
        painter.fillRect(image.rect(), QColor(32, 38, 46));
        painter.fillRect(QRect{48, 72, 360, 200}, QColor(52, 60, 70));
        painter.fillRect(QRect{456, 300, 480, 260}, QColor(70, 80, 92));
        painter.fillRect(QRect{640, 96, 300, 120}, QColor(45, 52, 61));
        painter.setPen(QColor(226, 232, 240));
        painter.drawText(QRect{48, 72, 360, 200}, Qt::AlignCenter, QStringLiteral("preview · 窗口区"));
        painter.drawText(QRect{456, 300, 480, 260}, Qt::AlignCenter, QStringLiteral("panel 420×260"));
        return image;
    }

    /// Toast 的气泡是顶层窗（无障碍名「提示」）：显示之后按名字找到它再抓图
    QWidget *toastBubble()
    {
        for (auto *widget: QApplication::topLevelWidgets())
        {
            if (widget->accessibleName() == GyanisScribe::Base::uiText("提示"))
            {
                return widget;
            }
        }
        return nullptr;
    }

    /**
     * @brief 浮窗族逐面出图：遮罩（默认/放大镜）、贴图窗（默认/悬停）、OCR 结果窗、录屏控制条（四态）、Toast（三类）
     * @param prefix 文件名前缀（主题档接在名字前，三趟互不覆盖）
     * @details 构造与生产同路：真 settings / 真图标 / 先按档 applyFromSettings 再建控件；离屏 show + processEvents 后 grab。
     *          每趟自成一批、控件随作用域销毁——跨档复用一批控件会把上一档的样式残留带进来。
     */
    void shootFloatingFaces(GyanisScribe::Core::SettingsStore &settings, GyanisScribe::Gui::IconProvider &icons, const GyanisScribe::Gui::ThemeManager &theme,
                            GyanisScribe::Platform::IPlatformIntegration &integration, const std::filesystem::path &outputDirectory, const std::string &prefix)
    {
        const QRect screen{0, 0, 1280, 720};

        // 截屏遮罩：默认态 + 放大镜态（放大镜要收到第一次鼠标移动才现身）+ 拖出选区态（2px 框与八角抓点的形状看得清）
        {
            GyanisScribe::Gui::CaptureOverlay overlay{syntheticScreen(screen.size()), screen, 1.0, settings};
            overlay.show();
            shoot(overlay, outputDirectory, (prefix + "overlay-default").c_str());
            QMouseEvent moved{QEvent::MouseMove, QPointF{640, 360}, QPointF{640, 360}, Qt::NoButton, Qt::NoButton, Qt::KeyboardModifiers{}};
            QApplication::sendEvent(&overlay, &moved);
            shoot(overlay, outputDirectory, (prefix + "overlay-magnifier").c_str());

            const QPointF pressPoint{200, 150};
            const QPointF dragPoint{900, 560};
            QMouseEvent   pressed{QEvent::MouseButtonPress, pressPoint, pressPoint, Qt::LeftButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
            QApplication::sendEvent(&overlay, &pressed);
            QMouseEvent dragged{QEvent::MouseMove, dragPoint, dragPoint, Qt::NoButton, Qt::LeftButton, Qt::KeyboardModifiers{}};
            QApplication::sendEvent(&overlay, &dragged);
            QMouseEvent released{QEvent::MouseButtonRelease, dragPoint, dragPoint, Qt::LeftButton, Qt::NoButton, Qt::KeyboardModifiers{}};
            QApplication::sendEvent(&overlay, &released);
            shoot(overlay, outputDirectory, (prefix + "overlay-selection").c_str());
        }

        // 贴图窗：默认 + 悬停（悬停出边框）
        {
            GyanisScribe::Gui::PinWindow pin{syntheticScreen({480, 320}), settings, integration};
            pin.show();
            shoot(pin, outputDirectory, (prefix + "pin-window").c_str());
            QEvent entered{QEvent::Enter};
            QApplication::sendEvent(&pin, &entered);
            shoot(pin, outputDirectory, (prefix + "pin-window-hover").c_str());
        }

        // 贴图组管理窗
        {
            GyanisScribe::Gui::PinManager            pins{settings, integration};
            GyanisScribe::Gui::PinGroupManagerWindow groups{pins};
            groups.show();
            shoot(groups, outputDirectory, (prefix + "pin-group-manager").c_str());
        }

        // 工具栏摆放三景（复合图）：正常选区（下方）/ 选区贴底（翻上方）/ 极小贴底（两侧都紧）
        {
            const auto shootPlacement = [&](const QRect &selection, const char *name)
            {
                const auto placed = GyanisScribe::Gui::placeToolbar(screen, QSize{1356, 51}, selection);
                if (!placed)
                {
                    std::fprintf(stderr, "placement failed: %s\n", placed.error().message.c_str());
                    return;
                }
                GyanisScribe::Gui::CaptureOverlay overlay{syntheticScreen(screen.size()), screen, 1.0, settings};
                overlay.show();
                QMouseEvent moved{QEvent::MouseMove, QPointF{640, 360}, QPointF{640, 360}, Qt::NoButton, Qt::NoButton, Qt::KeyboardModifiers{}};
                QApplication::sendEvent(&overlay, &moved);
                QCoreApplication::processEvents();
                QImage composite = overlay.grab().toImage();
                {
                    GyanisScribe::Gui::AnnotationToolbar toolbar{settings, icons, nullptr};
                    toolbar.show();
                    QCoreApplication::processEvents();
                    QPainter painter{&composite};
                    painter.setPen(QPen{QColor(35, 109, 233), 2});
                    painter.drawRect(selection);
                    painter.drawPixmap(placed->frame.topLeft(), toolbar.grab());
                }
                composite.save(QString::fromUtf8((outputDirectory / std::format("{}{}.png", prefix, name)).string().c_str()));
                std::printf("%s%s: frame=%d,%d %dx%d side=%d（选区 %d,%d %dx%d）\n", prefix.c_str(), name, placed->frame.x(), placed->frame.y(), placed->frame.width(),
                            placed->frame.height(), static_cast<int>(placed->side), selection.x(), selection.y(), selection.width(), selection.height());
            };
            // 拖拽没真实鼠标可重放：用合成选区 + 真摆放函数，蓝框把选区画在复合图上当参照。
            // 三景各打一条分支：正常放得下（下方）/ 贴底（翻上方）/ 上下都放不下（挑空隙大的一侧贴边）
            shootPlacement(QRect{200, 120, 900, 400}, "placement-below");
            shootPlacement(QRect{200, 560, 900, 130}, "placement-above");
            shootPlacement(QRect{200, 20, 900, 660}, "placement-cramped");
        }

        // OCR 结果窗：两行带词框的结果 + 平均置信度
        {
            GyanisScribe::Core::OcrResult result;
            result.language          = QStringLiteral("zh-Hans");
            result.averageConfidence = 0.93;
            const auto addLine       = [&result](const QString &text, const QRect &box)
            {
                GyanisScribe::Core::OcrLine line;
                line.boundingBox = box;
                line.words.push_back({text, box});
                result.lines.push_back(line);
            };
            addLine(QStringLiteral("已保存到截图目录"), QRect{24, 28, 360, 34});
            addLine(QStringLiteral("Saved to the screenshot folder"), QRect{24, 74, 420, 30});
            GyanisScribe::Gui::OcrResultWindow window{syntheticScreen({720, 480}), result, icons, theme};
            window.show();
            shoot(window, outputDirectory, (prefix + "ocr-result-window").c_str());
        }

        // 录屏控制条：倒计时 / 在录（9 秒与 605 秒两档看秒数抖不抖宽）/ 暂停
        {
            GyanisScribe::Gui::RecordingHud hud{icons, screen};
            hud.show();
            hud.applyState(GyanisScribe::Core::RecordingState::Countdown, 3, 0);
            shoot(hud, outputDirectory, (prefix + "hud-countdown").c_str());
            hud.applyState(GyanisScribe::Core::RecordingState::Recording, 0, 9);
            shoot(hud, outputDirectory, (prefix + "hud-recording-9s").c_str());
            hud.applyState(GyanisScribe::Core::RecordingState::Recording, 0, 605);
            shoot(hud, outputDirectory, (prefix + "hud-recording-605s").c_str());
            hud.applyState(GyanisScribe::Core::RecordingState::Paused, 0, 605);
            shoot(hud, outputDirectory, (prefix + "hud-paused").c_str());
        }

        // Toast：三类各拍一张气泡本体
        {
            GyanisScribe::Gui::Toast toast{icons, theme};
            const auto               shootToast = [&](const GyanisScribe::Gui::ToastKind kind, const char *name, const QString &text)
            {
                toast.show(text, kind);
                if (auto *bubble = toastBubble(); bubble != nullptr)
                {
                    shoot(*bubble, outputDirectory, (prefix + "toast-" + name).c_str());
                }
            };
            shootToast(GyanisScribe::Gui::ToastKind::Information, "information", QStringLiteral("正在识别这一张…"));
            shootToast(GyanisScribe::Gui::ToastKind::Success, "success", QStringLiteral("已保存到截图目录"));
            shootToast(GyanisScribe::Gui::ToastKind::Danger, "danger", QStringLiteral("截图失败：屏幕已不在"));
        }
    }

    /**
     * @brief 拍一档报告窗状态：默认视图一张、预览滚到底再一张
     * @param dialog 已经 show 过的报告窗
     * @param outputDirectory 出图目录
     * @param name 图名（滚到底那张追加 -tail）
     * @details 截图那一行在报告末尾，默认视图只露开头：判「预览有没有带图片链接」得看滚到底那张。
     */
    void shootBugReportState(QWidget &dialog, const std::filesystem::path &outputDirectory, const std::string &name)
    {
        shoot(dialog, outputDirectory, name.c_str());
        if (auto *preview = dialog.findChild<QTextEdit *>(QStringLiteral("bugReportPreview")); preview != nullptr)
        {
            preview->verticalScrollBar()->setValue(preview->verticalScrollBar()->maximum());
        }
        shoot(dialog, outputDirectory, (name + "-tail").c_str());
    }

    /**
     * @brief 拍报告窗的四档状态：检查中 / 已打码 / 未检出 / 不可用
     * @param outputDirectory 出图目录
     * @param dialogSize 拍之前显式给的逻辑尺寸：出图要看的是版面本身，不该被离屏屏的尺寸带偏
     * @param prefix 图名前缀（主题档用）
     * @details 明暗两轮各拍一遍；100%/150%/200% 缩放档由外部 QT_SCALE_FACTOR 分三次跑。
     */
    void shootBugReportFaces(const std::filesystem::path &outputDirectory, const QSize &dialogSize, const std::string &prefix)
    {
        using GyanisScribe::Core::BugReport::BugReportEnvironment;
        using GyanisScribe::Core::Privacy::PiiItem;
        using GyanisScribe::Core::Privacy::PiiKind;

        const QImage         image = syntheticScreen(QSize{800, 500});
        BugReportEnvironment environment;
        environment.appName          = QStringLiteral("智录");
        environment.appVersion       = QStringLiteral("0.0.1");
        environment.osName           = QStringLiteral("Windows 11 Version 23H2");
        environment.osVersion        = QStringLiteral("10.0.26100");
        environment.architecture     = QStringLiteral("x86_64");
        environment.qtVersion        = QStringLiteral("6.12.0");
        environment.screenName       = QStringLiteral("DISPLAY2");
        environment.logicalSize      = QSize{800, 500};
        environment.physicalSize     = image.size();
        environment.devicePixelRatio = 1.0;
        environment.capturedAt       = QDateTime::currentDateTime();
        environment.windowTitle      = QStringLiteral("无标题 - 记事本");
        environment.processName      = QStringLiteral("notepad.exe");

        const auto suggested = std::filesystem::path{std::wstring{L"C:/Users/Public/bug-report.md"}};

        {
            GyanisScribe::Gui::BugReportDialog dialog{image, environment, suggested};
            dialog.resize(dialogSize);
            dialog.show();
            shootBugReportState(dialog, outputDirectory, prefix + "bug-report-pending");
        }
        {
            GyanisScribe::Gui::BugReportDialog dialog{image, environment, suggested};
            dialog.resize(dialogSize);
            dialog.show();
            dialog.setScanResult({PiiItem{PiiKind::Phone, QRect{120, 90, 180, 26}, QStringLiteral("138****8000")},
                                  PiiItem{PiiKind::Email, QRect{120, 150, 220, 26}, QStringLiteral("a***@example.com")}});
            shootBugReportState(dialog, outputDirectory, prefix + "bug-report-masked");
        }
        {
            GyanisScribe::Gui::BugReportDialog dialog{image, environment, suggested};
            dialog.resize(dialogSize);
            dialog.show();
            dialog.setScanResult({});
            shootBugReportState(dialog, outputDirectory, prefix + "bug-report-nohits");
        }
        {
            GyanisScribe::Gui::BugReportDialog dialog{image, environment, suggested};
            dialog.resize(dialogSize);
            dialog.show();
            dialog.setScanUnavailable(GyanisScribe::Base::uiText("本机没有可用的文字识别后端"));
            shootBugReportState(dialog, outputDirectory, prefix + "bug-report-unavailable");
        }
    }

    /**
     * @brief 拍两个多选清单对话框：隐私审核与排除应用
     * @param outputDirectory 出图目录
     * @param prefix 图名前缀（主题档用）
     * @details 两扇窗都用 Gui::ListWidget 装可勾选行；四角透出的是对话框底还是列表底，
     *          只看代码分不清，必须按当前主题各拍一张。
     */
    void shootMultiSelectFaces(const std::filesystem::path &outputDirectory, const std::string &prefix)
    {
        GyanisScribe::Gui::PrivacyReviewDialog privacy{std::vector<GyanisScribe::Core::Privacy::PiiItem>{
                {GyanisScribe::Core::Privacy::PiiKind::Phone, QRect{10, 10, 80, 20}, QStringLiteral("138****8000")},
                {GyanisScribe::Core::Privacy::PiiKind::Email, QRect{10, 40, 100, 20}, QStringLiteral("a***@example.com")},
                {GyanisScribe::Core::Privacy::PiiKind::Barcode, QRect{10, 70, 80, 80}, QStringLiteral("二维码样例")},
        }};
        privacy.resize(560, 420);
        privacy.show();
        shoot(privacy, outputDirectory, (prefix + "privacy-review").c_str());

        GyanisScribe::Gui::MemoryExcludeDialog exclude{std::vector<GyanisScribe::Core::MemoryAppCount>{
                                                               {QStringLiteral("code.exe"), 12},
                                                               {QStringLiteral("browser.exe"), 3},
                                                               {QStringLiteral("notepad.exe"), 1},
                                                       },
                                                       QStringList{QStringLiteral("notepad.exe")}};
        exclude.resize(520, 420);
        exclude.show();
        shoot(exclude, outputDirectory, (prefix + "memory-exclude").c_str());
    }

    /**
     * @brief 拍取色对话框：默认色一张、色板填满一张
     * @param settings 配置存储（色板与最近使用都从这里读）
     * @param outputDirectory 出图目录
     * @param prefix 图名前缀（主题档用）
     * @details 两档色板看的是「常用色」与「最近使用」两个区在色格稀疏与填满时的摆位；
     *          自绘色域与自绘色格在浅色、深色、高对比度三档下都要能看出边界。
     */
    void shootColorFaces(GyanisScribe::Core::SettingsStore &settings, const std::filesystem::path &outputDirectory, const std::string &prefix)
    {
        // 先把色板填满，再清空：同一份对话框拍两态，免得色格松紧两档各拍一扇窗
        std::vector<QColor> full;
        for (int index = 0; index < GyanisScribe::Core::kPaletteCapacity; ++index)
        {
            full.push_back(QColor::fromHsv(index * 22, 210, 220));
        }
        static_cast<void>(settings.setValue(GyanisScribe::Core::kAnnotationPalette, GyanisScribe::Core::paletteToTokens(full)));

        GyanisScribe::Gui::ColorDialog dialog{settings, QColor{35, 109, 233}};
        dialog.show();
        shoot(dialog, outputDirectory, (prefix + "color-dialog").c_str());

        static_cast<void>(settings.setValue(GyanisScribe::Core::kAnnotationPalette, GyanisScribe::Core::paletteToTokens(GyanisScribe::Core::defaultAnnotationPalette())));
    }

    /**
     * @brief 拍确认框：破坏性动作一张、普通动作一张、记忆授权一张、告知一张
     * @param outputDirectory 出图目录
     * @param prefix 图名前缀（主题档用）
     * @details 三档主题都要能看出「默认落在取消上、危险按钮铺的是 danger 而不是主色」；
     *          按钮文案只来自这里，原生 Yes/No 不该再出现在任何一档里。
     *          告知那张只有一枚「知道了」：它对应 QMessageBox::information / warning 的位置。
     */
    void shootMessageDialogFaces(const std::filesystem::path &outputDirectory, const std::string &prefix)
    {
        {
            GyanisScribe::Gui::MessageDialog dialog{GyanisScribe::Gui::MessageDialogRequest{
                    .title       = GyanisScribe::Base::uiText("放弃步骤记录"),
                    .body        = GyanisScribe::Base::uiText("确定放弃这次记录的 12 步吗？临时截图会被删除，操作无法撤销。"),
                    .confirmText = GyanisScribe::Base::uiText("放弃记录"),
                    .cancelText  = GyanisScribe::Base::uiText("取消"),
                    .destructive = true}};
            dialog.show();
            shoot(dialog, outputDirectory, (prefix + "message-dialog-destructive").c_str());
        }
        {
            GyanisScribe::Gui::MessageDialog dialog{GyanisScribe::Gui::MessageDialogRequest{
                    .title       = GyanisScribe::Base::uiText("启用回溯缓冲"),
                    .body        = GyanisScribe::Base::uiText("开启后，最近这段时间的屏幕画面会留在内存里，方便回溯。"),
                    .confirmText = GyanisScribe::Base::uiText("启用"),
                    .cancelText  = GyanisScribe::Base::uiText("取消"),
                    .destructive = false}};
            dialog.show();
            shoot(dialog, outputDirectory, (prefix + "message-dialog-plain").c_str());
        }
        {
            GyanisScribe::Gui::MessageDialog dialog{GyanisScribe::Gui::MessageDialogRequest{
                    .title       = GyanisScribe::Base::uiText("开启截图记忆？"),
                    .body        = QStringList{GyanisScribe::Base::uiText("仅索引主动截取的图像"), GyanisScribe::Base::uiText("只在本机"),
                                                GyanisScribe::Base::uiText("不上传、不录屏"), GyanisScribe::Base::uiText("可随时关闭并清空")}
                                       .join(QChar{u'\n'}),
                    .confirmText = GyanisScribe::Base::uiText("开启记忆"),
                    .cancelText  = GyanisScribe::Base::uiText("暂不")}};
            dialog.show();
            shoot(dialog, outputDirectory, (prefix + "message-dialog-consent").c_str());
        }
        {
            GyanisScribe::Gui::MessageDialog dialog{GyanisScribe::Gui::MessageDialogRequest{
                    .title = GyanisScribe::Base::uiText("自定义贴图尺寸"),
                    .body  = GyanisScribe::Base::uiText(
                        "无法读取该尺寸：请按「宽x高」格式输入（例如 640x360），或输入倍率（例如 2x、50%）。"),
                    .confirmText = GyanisScribe::Base::uiText("知道了")}};
            dialog.show();
            shoot(dialog, outputDirectory, (prefix + "message-dialog-inform").c_str());
        }
    }

    /**
     * @brief 拍分享窗：当前模板一张，其余内置模板各一张
     * @param settings 配置存储（分享窗构造要从这里读自定义模板与上次选择）
     * @param outputDirectory 出图目录
     * @param dialogSize 拍之前显式给的逻辑尺寸：出图看的是版面，不该被离屏屏的尺寸带偏
     * @param prefix 图名前缀（主题档用）
     * @details 模板切换入口是窗内的下拉（对象名 shareTemplateCombo），按数据 id 逐档切换各拍一张。
     *          预览是 50 毫秒防抖渲染的，换档后必须 flushPreviewForTesting，否则抓到的是上一档的预览。
     */
    void shootShareFaces(GyanisScribe::Core::SettingsStore &settings, const std::filesystem::path &outputDirectory, const QSize &dialogSize, const std::string &prefix)
    {
        GyanisScribe::Core::CaptureSourceInfo source;
        source.processName = QStringLiteral("notepad.exe");
        source.windowTitle = QStringLiteral("无标题 - 记事本");
        source.screenName  = QStringLiteral("DISPLAY2");
        source.capturedAt  = QDateTime::currentDateTime();

        // 拍之前先显式回到默认模板：上次选择会从设置里恢复，第二档主题不该接着上一轮最后切到的模板
        static_cast<void>(settings.setValue(GyanisScribe::Core::kShareLastTemplate, QStringLiteral("light")));

        const auto image = syntheticScreen(QSize{800, 500});
        GyanisScribe::Gui::ShareDialog dialog{image, source, settings};
        dialog.resize(dialogSize);
        dialog.show();

        auto *combo = dialog.findChild<QComboBox *>(QStringLiteral("shareTemplateCombo"));
        if (combo == nullptr)
        {
            std::fprintf(stderr, "the share dialog has no template combo\n");
            return;
        }

        const auto shootCurrent = [&](const std::string &name)
        {
            dialog.flushPreviewForTesting();
            shoot(dialog, outputDirectory, (prefix + name).c_str());
            const auto preview = dialog.previewImageForTesting();
            std::printf("share template: %s preview=%dx%d\n", dialog.selectedTemplateId().toStdString().c_str(), preview.width(), preview.height());
        };

        shootCurrent("share-default");
        // 其余内置模板：换档走下拉的 currentIndexChanged，与用户手点同一路
        for (int index = 0; index < combo->count(); ++index)
        {
            const auto id = combo->itemData(index).toString();
            if (id == QLatin1StringView{"light"})
            {
                continue;
            }
            combo->setCurrentIndex(index);
            shootCurrent(std::format("share-{}", id.toStdString()));
        }
    }
} // namespace

int main(int argc, char *argv[])
{
    // 离屏平台要排在 QApplication 之前：出图不该在用户的桌面上闪一串窗口。
    // 托盘菜单那一面是唯一的例外：离屏没有系统托盘，只能显式要它时换真平台
    const bool liveTray = qEnvironmentVariableIsSet("GYANISSCRIBE_UI_AUDIT_LIVE_TRAY");
    const bool liveCompose = qEnvironmentVariableIsSet("GYANISSCRIBE_UI_AUDIT_LIVE_COMPOSE");
    if (!liveTray && !liveCompose)
    {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }

    QApplication application(argc, argv);
    // 与真实程序一致：样式表落下去之前先装好自绘代理样式，菜单与弹层的面板、行高才走自绘路径
    GyanisScribe::Gui::SquircleStyle::install();
    QCoreApplication::setOrganizationName(QStringLiteral("Gyanis"));
    QCoreApplication::setApplicationName(QStringLiteral("GyanisScribe-Audit"));

    // 与 UiShotTool 同一份理由：离屏平台上 Qt 找不到系统字体，中文会渲染成方框。
    // 装不上就当场失败，不出一摞方框图冒充界面图
    const int fontId = QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/msyh.ttc"));
    if (fontId == -1)
    {
        std::fprintf(stderr, "failed to register a UI font: text would render as tofu\n");
        return 1;
    }
    QApplication::setFont(QFont(QFontDatabase::applicationFontFamilies(fontId).front(), GyanisScribe::Gui::kTextRolePointSizeBody));

    const auto      outputDirectory = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::current_path() / "audit-shots";
    std::error_code ignored;
    std::filesystem::create_directories(outputDirectory, ignored);

    // 配置与历史都落在临时目录：审查出图不该碰到这台机器上真实的那两份
    const auto dataDirectory = std::filesystem::temp_directory_path() / "GyanisScribe-Audit";
    std::filesystem::remove_all(dataDirectory, ignored);
    std::filesystem::create_directories(dataDirectory, ignored);

    GyanisScribe::Core::SettingsStore settings(dataDirectory / "settings.ini");
    GyanisScribe::Gui::IconProvider   icons;
    QApplication::setWindowIcon(icons.brandIcon());
    GyanisScribe::Gui::ThemeManager theme(settings);
    // 样式表要落一次：真实程序里这一步在 AppController 构造里做，这里没有控制器
    theme.applyFromSettings();

    // 图标清册：同一批字形按深浅两档底色各出一张，16/20/24 三档并排摆。
    // 评审看的是「在真底色上是否还认得出、笔画是否糊」，不是 SVG 文件名。
    {
        const auto names = GyanisScribe::Gui::IconProvider::availableIconNames();
        constexpr int kColumns = 6;
        constexpr int kCellWidth = 190;
        constexpr int kCellHeight = 104;
        const int rows = (names.size() + kColumns - 1) / kColumns;
        for (const auto [kind, fileSuffix]: {std::pair{GyanisScribe::Gui::ThemeKind::Light, std::string_view{"light"}},
                                            std::pair{GyanisScribe::Gui::ThemeKind::Dark, std::string_view{"dark"}}})
        {
            const auto &palette = GyanisScribe::Gui::paletteFor(kind);
            QImage      sheet(kColumns * kCellWidth, rows * kCellHeight, QImage::Format_ARGB32_Premultiplied);
            sheet.fill(palette.surface);
            QPainter painter{&sheet};
            QFont    labelFont = QApplication::font();
            labelFont.setPointSize(8);
            painter.setFont(labelFont);
            painter.setPen(palette.text);
            GyanisScribe::Gui::IconProvider sheetIcons;
            sheetIcons.setTintColor(palette.icon);
            for (qsizetype index = 0; index < names.size(); ++index)
            {
                const int column = static_cast<int>(index) % kColumns;
                const int row    = static_cast<int>(index) / kColumns;
                const int left   = column * kCellWidth;
                const int top    = row * kCellHeight;
                const auto name  = names[index].toStdString();
                // 大图用 2× 副本铺进 48 逻辑像素，下一格的 24/20/16 三档并排看比例
                painter.drawPixmap(QRect{left + 8, top + 8, 48, 48}, sheetIcons.pixmap(name, GyanisScribe::Gui::IconSize::Large, 2.0));
                painter.drawPixmap(QPoint{left + 66, top + 18}, sheetIcons.pixmap(name, GyanisScribe::Gui::IconSize::Large));
                painter.drawPixmap(QPoint{left + 96, top + 22}, sheetIcons.pixmap(name, GyanisScribe::Gui::IconSize::Medium));
                painter.drawPixmap(QPoint{left + 122, top + 26}, sheetIcons.pixmap(name, GyanisScribe::Gui::IconSize::Small));
                painter.drawText(QPoint{left + 8, top + 82}, names[index]);
                painter.setPen(palette.secondaryText);
                painter.drawText(QPoint{left + 8, top + 96}, QStringLiteral("24 / 20 / 16"));
                painter.setPen(palette.text);
            }
            const auto path = outputDirectory / std::format("icons-sheet-{}.png", fileSuffix);
            sheet.save(QString::fromStdWString(path.wstring()));
        }
    }

    // 面 0（只在显式要真托盘时跑）：托盘右键菜单的真渲染。菜单本体是 QMenu，真平台下按真图标、
    // 真主题、真字体排出来；取 contextMenu() 直接抓，不经过系统托盘的鼠标动作
    if (liveTray)
    {
        auto                              integration = GyanisScribe::Platform::createPlatformIntegration();
        GyanisScribe::App::TrayController tray{icons, theme, settings, *integration};
        if (!tray.install())
        {
            std::fprintf(stderr, "live tray requested but this shell has no system tray\n");
            return 1;
        }
        auto *icon = tray.findChild<QSystemTrayIcon *>();
        auto *menu = icon != nullptr ? icon->contextMenu() : nullptr;
        if (menu == nullptr)
        {
            std::fprintf(stderr, "live tray requested but the context menu was not built\n");
            return 1;
        }
        // 三档主题各抓一张：亮色 / 深色 / 高对比的菜单绘制差异（描边、分隔线、禁用文字）
        // 不能只看默认亮色那一张，主题切换后 install() 会把菜单重建一遍，所以每次重新取 contextMenu()
        for (const auto &[themeKind, suffix]: {std::pair{GyanisScribe::Gui::ThemeKind::Light, "light"}, std::pair{GyanisScribe::Gui::ThemeKind::Dark, "dark"},
                                               std::pair{GyanisScribe::Gui::ThemeKind::HighContrast, "high-contrast"}})
        {
            if (const auto applied = theme.setTheme(themeKind); !applied)
            {
                std::fprintf(stderr, "failed to switch tray audit theme\n");
                return 1;
            }
            if (auto *liveIcon = tray.findChild<QSystemTrayIcon *>())
            {
                menu = liveIcon->contextMenu();
            }
            if (menu == nullptr)
            {
                std::fprintf(stderr, "live tray requested but the context menu was not rebuilt\n");
                return 1;
            }
            menu->ensurePolished();
            menu->adjustSize();
            const auto filePath = outputDirectory / std::format("tray-menu-live-{}.png", suffix);
            if (!menu->grab().save(QString::fromStdWString(filePath.wstring())))
            {
                std::fprintf(stderr, "failed to save the tray menu image\n");
                return 1;
            }
            std::printf("tray-menu[%s]: %dx%d\n", suffix, menu->width(), menu->height());
            if (themeKind == GyanisScribe::Gui::ThemeKind::Light)
            {
                for (auto *action: menu->actions())
                {
                    std::printf("tray-menu row: %s | icon=%d | enabled=%d | h=%d\n", action->text().toStdString().c_str(), action->isSeparator() ? 0 : !action->icon().isNull(),
                                static_cast<int>(action->isEnabled()), menu->actionGeometry(action).height());
                }
            }
        }
        return 0;
    }

    // 面 1：标注工具栏默认态（设置里没存过色板，= 全新安装那一份）
    {
        GyanisScribe::Gui::AnnotationToolbar toolbar{settings, icons, nullptr};
        toolbar.show();
        shoot(toolbar, outputDirectory, "annotation-toolbar-default");

        // 与摆放判据对表：常见屏宽下 frame 宽会小于工具栏最小宽的那些，右端按钮落在屏外。
        // 用纯函数算而不是 setGeometry：Qt 会把小于最小尺寸的几何静默保回最小宽，看不出被切
        const auto hint    = toolbar.sizeHint();
        const auto minimum = toolbar.minimumSizeHint();
        for (const int screenWidth: {2560, 2048, 1920, 1536, 1280})
        {
            const QRect available{0, 0, screenWidth, 1040};
            const auto  placed = GyanisScribe::Gui::placeToolbar(available, hint, QRect{200, 200, 900, 600});
            if (!placed)
            {
                std::printf("place @%d: failed (%s)\n", screenWidth, placed.error().message.c_str());
                continue;
            }
            // 判据是右端而不是宽度：溢出时宽度原样保留、左边让位，宽度比最小宽小这件事再也不会发生
            std::printf("place @%d: frame x=%d w=%d right=%d; available right=%d -> %s\n", screenWidth, placed->frame.left(), placed->frame.width(),
                        placed->frame.right(), available.right(), placed->frame.right() > available.right() ? "RIGHT SIDE CLIPPED" : "fits");
        }

        // 分组骨架的读数：按布局里的实际次序把竖线记作 |、按钮记作无障碍名称打出来，
        // 与同一主题的出图并排看，边界少一道还是错一位不必靠目测数像素
        if (const auto *toolbarLayout = qobject_cast<QHBoxLayout *>(toolbar.layout()); toolbarLayout != nullptr)
        {
            QStringList sequence;
            for (int index = 0; index < toolbarLayout->count(); ++index)
            {
                auto *widget = toolbarLayout->itemAt(index)->widget();
                if (widget == nullptr)
                {
                    sequence << QStringLiteral("stretch");
                    continue;
                }
                if (widget->objectName() == QStringLiteral("toolbarSeparator"))
                {
                    sequence << QStringLiteral("|");
                    continue;
                }
                const auto *button = qobject_cast<QToolButton *>(widget);
                sequence << (button != nullptr && !button->accessibleName().isEmpty() ? button->accessibleName() : widget->objectName());
            }
            std::printf("annotation-toolbar layout: %s\n", sequence.join(QStringLiteral(" ")).toStdString().c_str());
        }

        // 每种工具收放可见段之后的宽度：台账 B 条「收敛后最宽是哪一档」的读数与对照图
        for (std::size_t index = 0; index < GyanisScribe::Gui::kToolTable.size(); ++index)
        {
            toolbar.setActiveTool(std::get<0>(GyanisScribe::Gui::kToolTable[index]));
            QCoreApplication::processEvents();
            shoot(toolbar, outputDirectory, std::format("annotation-toolbar-{}", std::get<1>(GyanisScribe::Gui::kToolTable[index])).c_str());
        }

        // 文字工具的两个子档：描边开着多两枚（描边色/描边粗细）、底板开着多一枚（底板色）
        toolbar.setActiveTool(GyanisScribe::Core::ToolKind::Text);
        toolbar.setTextOutline(true);
        shoot(toolbar, outputDirectory, "annotation-toolbar-text-outline");
        toolbar.setTextBackground(true);
        shoot(toolbar, outputDirectory, "annotation-toolbar-text-outline-background");
    }

    // 面 2：颜色菜单满配态——16 格色板 + 6 格最近色，菜单能长到的最宽形状
    {
        const auto paletteSeeded = settings.setValue(GyanisScribe::Core::kAnnotationPalette, GyanisScribe::Core::paletteToTokens(fullPalette()));
        const auto recentSeeded  = settings.setValue(GyanisScribe::Core::kAnnotationRecentColors, GyanisScribe::Core::serializeRecentColors(fullRecentColors()));
        if (!paletteSeeded || !recentSeeded)
        {
            std::fprintf(stderr, "failed to seed the full palette\n");
            return 1;
        }
        GyanisScribe::Gui::AnnotationToolbar toolbar{settings, icons, nullptr};
        toolbar.show();
        if (auto *menu = toolbar.findChild<QMenu *>(QStringLiteral("annotationColorMenu")); menu != nullptr)
        {
            // 色块挂在 aboutToShow 上现建：不发这一下菜单是空的，抓出来只有一块白板
            QMetaObject::invokeMethod(menu, "aboutToShow", Qt::DirectConnection);
            menu->adjustSize();
            shoot(*menu, outputDirectory, "annotation-color-menu-full-palette");
        }
    }

    // 面 3：主窗口默认档与最小档（实际几何会被最小尺寸钳住，读数行会报真实值）
    {
        GyanisScribe::Core::HistoryStore history(dataDirectory / "history.json");
        // 记忆库页要一份索引：审查出图只读，落在这个临时目录里，不碰真实应用数据
        GyanisScribe::Core::MemoryIndex memory(dataDirectory / "memory.sqlite");
        static_cast<void>(memory.open());
        const auto                     integration = GyanisScribe::Platform::createPlatformIntegration();
        GyanisScribe::Main::MainWindow window(settings, theme, icons, history, memory, integration->capabilities(), *integration);
        // 这台机器有托盘：生产里动作条会被收起，审查图也要按用户实际看到的形状出
        window.setTrayMenuAvailable(true);
        window.resize(GyanisScribe::Gui::kSettingsWindowDefaultWidth, GyanisScribe::Gui::kSettingsWindowDefaultHeight);
        for (const auto page: {GyanisScribe::Main::MainWindowPage::General, GyanisScribe::Main::MainWindowPage::Capture})
        {
            window.open(page);
            shoot(window, outputDirectory, page == GyanisScribe::Main::MainWindowPage::General ? "main-general-default" : "main-capture-default");
        }
        // 最小档：横向滚动条是关着的，这一档是「再缩就裁内容」的边界
        window.resize(window.minimumWidth(), window.minimumHeight());
        for (const auto page: {GyanisScribe::Main::MainWindowPage::General, GyanisScribe::Main::MainWindowPage::Capture})
        {
            window.open(page);
            shoot(window, outputDirectory, page == GyanisScribe::Main::MainWindowPage::General ? "main-general-min" : "main-capture-min");
        }
        // 快捷键页整页：那一页比窗口高，分组标题行在折叠之下——抓滚动区里那张卡片（内容全高）才看得到
        window.open(GyanisScribe::Main::MainWindowPage::Hotkey);
        if (auto *stack = window.findChild<QStackedWidget *>(); stack != nullptr)
        {
            if (auto *scroll = qobject_cast<QScrollArea *>(stack->currentWidget()); scroll != nullptr && scroll->widget() != nullptr)
            {
                shoot(*scroll->widget(), outputDirectory, "page-hotkey-full");
            }
        }

        // 历史页两态：空态（还没记过任何一条）与有内容态（两条成品已落盘并记账）
        window.open(GyanisScribe::Main::MainWindowPage::History);
        shoot(window, outputDirectory, "history-empty");
        {
            const auto shotFile = dataDirectory / "history-shot.png";
            const auto clipFile = dataDirectory / "history-clip.mp4";
            syntheticScreen({320, 200}).save(QString::fromUtf8(shotFile.string().c_str()));
            {
                std::ofstream dummy{clipFile, std::ios::binary};
                dummy << "not a real video";
            }
            const auto policy = GyanisScribe::Core::policyFromSettings(settings);
            const auto now    = QDateTime::currentDateTime();
            static_cast<void>(history.append({now.addSecs(-3600), GyanisScribe::Core::HistoryKind::Screenshot, shotFile, QSize{2560, 1440}}, policy, now));
            static_cast<void>(history.append({now.addSecs(-120), GyanisScribe::Core::HistoryKind::Recording, clipFile, QSize{1920, 1080}}, policy, now));
            window.refreshHistory();
            shoot(window, outputDirectory, "history-filled");
        }

        // 记忆库页：三张卡片看两行卡片的字体、动作图标与统计行，再合并一次看组头字重
        window.resize(GyanisScribe::Gui::kSettingsWindowDefaultWidth, GyanisScribe::Gui::kSettingsWindowDefaultHeight);
        window.setMemoryEnabled(true);
        {
            const auto now   = QDateTime::currentDateTime();
            const auto seeds = std::array{
                    std::tuple{"memory-a.png", QStringLiteral("code"), QStringLiteral("本周项目进度：接口联调完成"), QStringLiteral("笔记")},
                    std::tuple{"memory-b.png", QStringLiteral("browser"), QStringLiteral("项目周报 第三版"), QStringLiteral("周报")},
                    std::tuple{"memory-c.png", QStringLiteral("notepad"), QStringLiteral("发布检查清单"), QStringLiteral("清单")},
            };
            int offset = 0;
            for (const auto &[fileName, processName, snippet, title]: seeds)
            {
                const auto image = syntheticScreen({320, 200});
                const auto path  = dataDirectory / fileName;
                image.save(QString::fromStdString(path.string()));
                const auto id = memory.upsertPending(GyanisScribe::Core::MemoryUpsert{
                        .filePath    = path,
                        .source      = GyanisScribe::Core::MemorySource::Capture,
                        .capturedAt  = now.addSecs(-600 * offset++),
                        .size        = image.size(),
                        .processName = processName,
                        .windowTitle = title,
                });
                if (id)
                {
                    static_cast<void>(memory.updateOcr(*id, snippet, QString{}, QStringLiteral("done"), QString{}, false));
                }
            }
        }
        if (auto *merge = window.findChild<QCheckBox *>(QStringLiteral("memoryMergeToggle")); merge != nullptr)
        {
            merge->setChecked(false);
        }
        window.refreshMemory();
        window.open(GyanisScribe::Main::MainWindowPage::Memory);
        shoot(window, outputDirectory, "memory-filled");
        if (auto *merge = window.findChild<QCheckBox *>(QStringLiteral("memoryMergeToggle")); merge != nullptr)
        {
            merge->setChecked(true);
            window.refreshMemory();
            shoot(window, outputDirectory, "memory-merged");
            merge->setChecked(false);
        }

        // 深色档同一页：输入框描边、卡片与正文的对比在这一档最容易糊成一片
        window.resize(GyanisScribe::Gui::kSettingsWindowDefaultWidth, GyanisScribe::Gui::kSettingsWindowDefaultHeight);
        static_cast<void>(theme.setTheme(GyanisScribe::Gui::ThemeKind::Dark));
        window.open(GyanisScribe::Main::MainWindowPage::General);
        shoot(window, outputDirectory, "main-general-dark");
        window.open(GyanisScribe::Main::MainWindowPage::Capture);
        shoot(window, outputDirectory, "main-capture-dark");
        window.open(GyanisScribe::Main::MainWindowPage::Memory);
        shoot(window, outputDirectory, "memory-filled-dark");
        static_cast<void>(theme.setTheme(GyanisScribe::Gui::ThemeKind::Light));
        window.open(GyanisScribe::Main::MainWindowPage::General);

        // 「更多」菜单：离屏尽力拍——拍不出可信的图就明说，不当成图（菜单实机可补拍）
        if (auto *moreMenu = window.findChild<QMenu *>(); moreMenu != nullptr)
        {
            moreMenu->ensurePolished();
            moreMenu->adjustSize();
            const auto menuShot = moreMenu->grab();
            if (!menuShot.isNull() && menuShot.width() > 0 && menuShot.height() > 0)
            {
                menuShot.save(QString::fromUtf8((outputDirectory / "menu-more.png").string().c_str()));
                std::printf("menu-more: actual=%dx%d（离屏直接 grab，未经 popup；观感结论以实机为准）\n", menuShot.width(), menuShot.height());
            } else
            {
                std::printf("menu-more: 离屏拍不出（未验，留给实机走查）\n");
            }
        }

        // 设置页滚动条出现态（UI-04 两态对照）：把窗口压矮到内容装不下
        window.resize(680, 420);
        window.open(GyanisScribe::Main::MainWindowPage::General);
        shoot(window, outputDirectory, "main-general-scrolled");

        // 文档档 1000×680 的对照（跨页量尺与动作栏判据的宽窗侧）
        window.resize(1000, 680);
        window.open(GyanisScribe::Main::MainWindowPage::General);
        shoot(window, outputDirectory, "main-general-wide");
        window.open(GyanisScribe::Main::MainWindowPage::Capture);
        shoot(window, outputDirectory, "main-capture-wide");

        // 面 6：表单行列几何（跨页对表：标签右缘 / 字段左缘 / 缝 / 行高，坐标一律映射到窗口）
        {
            for (const auto &shot: std::array<std::pair<GyanisScribe::Main::MainWindowPage, const char *>, 8>{{{GyanisScribe::Main::MainWindowPage::General, "general"},
                                                                                                               {GyanisScribe::Main::MainWindowPage::Capture, "capture"},
                                                                                                               {GyanisScribe::Main::MainWindowPage::Annotation, "annotation"},
                                                                                                               {GyanisScribe::Main::MainWindowPage::Pin, "pin"},
                                                                                                               {GyanisScribe::Main::MainWindowPage::Record, "record"},
                                                                                                               {GyanisScribe::Main::MainWindowPage::Ocr, "ocr"},
                                                                                                               {GyanisScribe::Main::MainWindowPage::Hotkey, "hotkey"},
                                                                                                               {GyanisScribe::Main::MainWindowPage::Theme, "theme"}}})
            {
                window.open(shot.first);
                QCoreApplication::processEvents();
                auto *stack = window.findChild<QStackedWidget *>();
                if (stack == nullptr)
                {
                    continue;
                }
                auto    *scroll = qobject_cast<QScrollArea *>(stack->currentWidget());
                QWidget *page   = scroll != nullptr && scroll->widget() != nullptr ? scroll->widget() : stack->currentWidget();
                for (auto *form: page->findChildren<QFormLayout *>())
                {
                    for (int row = 0; row < form->rowCount(); ++row)
                    {
                        auto *labelItem = form->itemAt(row, QFormLayout::LabelRole);
                        auto *fieldItem = form->itemAt(row, QFormLayout::FieldRole);
                        if (labelItem == nullptr || fieldItem == nullptr || labelItem->widget() == nullptr || fieldItem->widget() == nullptr)
                        {
                            continue;
                        }
                        auto      *label      = labelItem->widget();
                        auto      *field      = fieldItem->widget();
                        const auto labelRight = label->mapTo(&window, QPoint{label->width(), 0}).x();
                        const auto fieldLeft  = field->mapTo(&window, QPoint{0, 0}).x();
                        std::printf("form[%s] row=%d labelRight=%d fieldLeft=%d gap=%d rowH=%d\n", shot.second, row, labelRight, fieldLeft, fieldLeft - labelRight,
                                    field->height());
                    }
                }
            }
        }

        // 面 6b：三个带图标下拉（主题、录制范围、截图完成后）的取证——明暗两档各拍主题页、录屏页与识别页。
        // 图标是取色那一刻的快照，两档各取一次才看得出「换了档有没有跟着变色」
        for (const auto &[mode, name]: std::array<std::pair<const char *, const char *>, 2>{{{"Light", "light"}, {"Dark", "dark"}}})
        {
            if (const auto written = settings.setValue(GyanisScribe::Core::kThemeMode, QString::fromUtf8(mode)); !written)
            {
                std::fprintf(stderr, "failed to switch the theme\n");
                return 1;
            }
            theme.applyFromSettings();
            for (const auto &[page, pageName]:
                 std::array<std::pair<GyanisScribe::Main::MainWindowPage, const char *>, 3>{{{GyanisScribe::Main::MainWindowPage::Theme, "theme"},
                                                                                           {GyanisScribe::Main::MainWindowPage::Record, "record"},
                                                                                           {GyanisScribe::Main::MainWindowPage::Ocr, "ocr"}}})
            {
                window.open(page);
                shoot(window, outputDirectory, std::format("theme-{}-main-{}", name, pageName).c_str());
            }
        }
        // 拍完收回浅色：这一段之后那些对照图的起点与文件开头是同一档
        if (!settings.setValue(GyanisScribe::Core::kThemeMode, QStringLiteral("Light")))
        {
            std::fprintf(stderr, "failed to restore the light theme\n");
            return 1;
        }
        theme.applyFromSettings();
        shootMultiSelectFaces(outputDirectory, "theme-light-");

        // 面 4：深色与高对比度档的对应图（换肤观感核对；浅色已在前面出过）
        for (const auto &[mode, name]: std::array<std::pair<const char *, const char *>, 2>{{{"Dark", "dark"}, {"HighContrast", "hc"}}})
        {
            if (const auto written = settings.setValue(GyanisScribe::Core::kThemeMode, QString::fromUtf8(mode)); !written)
            {
                std::fprintf(stderr, "failed to switch the theme\n");
                return 1;
            }
            theme.applyFromSettings();
            window.open(GyanisScribe::Main::MainWindowPage::General);
            shoot(window, outputDirectory, std::format("theme-{}-general", name).c_str());
            // 截图页与快捷键页也要三档对照：说明文字的次要色、分组标题的层级只在这两页上看得出来
            window.open(GyanisScribe::Main::MainWindowPage::Capture);
            shoot(window, outputDirectory, std::format("theme-{}-capture", name).c_str());
            window.open(GyanisScribe::Main::MainWindowPage::Hotkey);
            if (auto *stack = window.findChild<QStackedWidget *>(); stack != nullptr)
            {
                if (auto *scroll = qobject_cast<QScrollArea *>(stack->currentWidget()); scroll != nullptr && scroll->widget() != nullptr)
                {
                    shoot(*scroll->widget(), outputDirectory, std::format("theme-{}-hotkey-full", name).c_str());
                }
            }
            GyanisScribe::Gui::AnnotationToolbar toolbar{settings, icons, nullptr};
            toolbar.show();
            shoot(toolbar, outputDirectory, std::format("theme-{}-toolbar", name).c_str());
            shootMultiSelectFaces(outputDirectory, std::format("theme-{}-", name));
        }

        // 面 5：浮窗族三档主题全过（P4 矩阵；浅色那一趟同时供 P2 判定用）
        for (const auto &[mode, name]: std::array<std::pair<const char *, const char *>, 3>{{{"Light", "light"}, {"Dark", "dark"}, {"HighContrast", "hc"}}})
        {
            if (const auto written = settings.setValue(GyanisScribe::Core::kThemeMode, QString::fromUtf8(mode)); !written)
            {
                std::fprintf(stderr, "failed to switch the theme\n");
                return 1;
            }
            theme.applyFromSettings();
            shootFloatingFaces(settings, icons, theme, *integration, outputDirectory, std::format("theme-{}-", name));
        }

        // 面 7：Bug 报告窗——左列摆位、尺寸夹取与预览/复制分文的观感取证。
        // 两档尺寸各拍一遍：1000×760 是目标版面，704×480 是 800×480 小屏夹出来的目标值；
        // 版面自身的最小尺寸比它大，实拍会停在那条线上（读数行里能看到实际值）
        for (const auto &[mode, name]: std::array<std::pair<const char *, const char *>, 2>{{{"Light", "light"}, {"Dark", "dark"}}})
        {
            if (const auto written = settings.setValue(GyanisScribe::Core::kThemeMode, QString::fromUtf8(mode)); !written)
            {
                std::fprintf(stderr, "failed to switch the theme\n");
                return 1;
            }
            theme.applyFromSettings();
            shootBugReportFaces(outputDirectory, QSize{1000, 760}, std::format("theme-{}-", name));
            shootBugReportFaces(outputDirectory, QSize{704, 480}, std::format("theme-{}-small-", name));
        }

        // 面 7b：取色对话框——自绘色域与色格在三档主题下的边界与摆位。
        for (const auto &[mode, name]: std::array<std::pair<const char *, const char *>, 3>{{{"Light", "light"}, {"Dark", "dark"}, {"HighContrast", "hc"}}})
        {
            if (const auto written = settings.setValue(GyanisScribe::Core::kThemeMode, QString::fromUtf8(mode)); !written)
            {
                std::fprintf(stderr, "failed to switch the theme\n");
                return 1;
            }
            theme.applyFromSettings();
            shootColorFaces(settings, outputDirectory, std::format("theme-{}-", name));
            shootMessageDialogFaces(outputDirectory, std::format("theme-{}-", name));
        }

        // 面 8：分享窗——模板预览在明暗两档主题下的观感取证。模板切换入口只有窗内的下拉，四套内置模板逐个切一遍
        for (const auto &[mode, name]: std::array<std::pair<const char *, const char *>, 2>{{{"Light", "light"}, {"Dark", "dark"}}})
        {
            if (const auto written = settings.setValue(GyanisScribe::Core::kThemeMode, QString::fromUtf8(mode)); !written)
            {
                std::fprintf(stderr, "failed to switch the theme\n");
                return 1;
            }
            theme.applyFromSettings();
            shootShareFaces(settings, outputDirectory, QSize{900, 700}, std::format("theme-{}-", name));
        }
    }

    // 面 8（只在显式要屏幕合成时跑）：离屏 grab 只能证明控件自己画对了，证明不了 DWM 合成后
    // 圆角外还剩什么。这里把窗口真摆到桌面上，逐扇从屏幕抓回含桌面底的合成结果，
    // 圆角黑缺口这类合成期缺陷只有这一路取证看得见
    if (liveCompose)
    {
        const auto composeShoot = [&](QWidget &widget, const char *name) {
            widget.show();
            QCoreApplication::processEvents();
            QThread::msleep(250);
            QCoreApplication::processEvents();
            auto *screen = QGuiApplication::primaryScreen();
            if (screen == nullptr)
            {
                std::fprintf(stderr, "no primary screen for compose shot %s\n", name);
                return;
            }
            // 抓整屏再裁窗口矩形：分层窗口用 grabWindow(winId) 取回时圆角外常是黑的，
            // 那是取图路径的假象；整屏截图才是用户眼睛看到的合成结果
            const auto full     = screen->grabWindow(0);
            const auto geometry = widget.frameGeometry();
            const auto shot     = full.copy(QRect{geometry.topLeft(), geometry.size()});
            const auto filePath = outputDirectory / std::format("compose-{}.png", name);
            if (!shot.save(QString::fromStdWString(filePath.wstring())))
            {
                std::fprintf(stderr, "failed to save compose shot %s\n", name);
            }
            std::printf("compose-%s: %dx%d\n", name, shot.width(), shot.height());
            widget.hide();
            QCoreApplication::processEvents();
        };
        for (const auto &[mode, name]: std::array<std::pair<const char *, const char *>, 2>{{{"Dark", "dark"}, {"Light", "light"}}})
        {
            if (const auto written = settings.setValue(GyanisScribe::Core::kThemeMode, QString::fromUtf8(mode)); !written)
            {
                std::fprintf(stderr, "failed to switch the theme for compose shots\n");
                return 1;
            }
            theme.applyFromSettings();
            GyanisScribe::Core::HistoryStore  history(dataDirectory / "history.json");
            GyanisScribe::Core::MemoryIndex   memory(dataDirectory / "memory.sqlite");
            static_cast<void>(memory.open());
            const auto                        integration = GyanisScribe::Platform::createPlatformIntegration();
            GyanisScribe::Main::MainWindow    window(settings, theme, icons, history, memory, integration->capabilities(), *integration);
            window.open(GyanisScribe::Main::MainWindowPage::General);
            composeShoot(window, std::format("main-{}", name).c_str());
            GyanisScribe::Gui::AnnotationToolbar toolbar{settings, icons, nullptr};
            composeShoot(toolbar, std::format("toolbar-{}", name).c_str());
            GyanisScribe::Gui::Toast toast{icons, theme};
            toast.show(GyanisScribe::Base::uiText("合成取证"), GyanisScribe::Gui::ToastKind::Information);
            QCoreApplication::processEvents();
            QThread::msleep(250);
            for (auto *top: QApplication::topLevelWidgets())
            {
                if (top->isVisible() && top->accessibleName() == GyanisScribe::Base::uiText("提示"))
                {
                    composeShoot(*top, std::format("toast-{}", name).c_str());
                }
            }
            if (auto *menu = toolbar.findChild<QMenu *>(QStringLiteral("annotationColorMenu")); menu != nullptr)
            {
                QMetaObject::invokeMethod(menu, "aboutToShow", Qt::DirectConnection);
                menu->adjustSize();
                composeShoot(*menu, std::format("colormenu-{}", name).c_str());
            }
            // 说明框与下拉弹层是用户报过黑角的两类窗：各摆一次，从屏幕抓合成结果
            QLabel tip{QStringLiteral("提示窗合成取证"), nullptr, Qt::ToolTip};
            tip.move(320, 240);
            tip.show();
            composeShoot(tip, std::format("tooltip-{}", name).c_str());
            GyanisScribe::Gui::ComboBox combo;
            combo.addItems({QStringLiteral("中文"), QStringLiteral("English"), QStringLiteral("日本語")});
            combo.move(320, 300);
            combo.show();
            QCoreApplication::processEvents();
            combo.showPopup();
            QCoreApplication::processEvents();
            QThread::msleep(250);
            if (auto *popup = combo.view() != nullptr ? combo.view()->window() : nullptr; popup != nullptr)
            {
                composeShoot(*popup, std::format("combopopup-{}", name).c_str());
            }
            combo.hidePopup();
            combo.hide();
        }
        if (!settings.setValue(GyanisScribe::Core::kThemeMode, QStringLiteral("Light")))
        {
            std::fprintf(stderr, "failed to restore the light theme after compose shots\n");
            return 1;
        }
        theme.applyFromSettings();
    }

    return 0;
}
