#include "App/DeliveryCoordinator.h"

#include "App/HistoryCoordinator.h"
#include "Base/ExternalCommand.h"
#include "Base/Logger.h"
#include "Base/Paths.h"
#include "Base/Text.h"
#include "Core/Capture/ScreenUtils.h"
#include "Core/Image/ImageFormat.h"
#include "Core/Image/OutputDecoration.h"
#include "Core/Settings/ISettingsStore.h"
#include "Core/Settings/NamingRules.h"
#include "Core/Settings/OutputStyleRules.h"
#include "Core/Settings/SettingsKeys.h"
#include "Gui/Pin/PinManager.h"

#include <QDateTime>
#include <QFileInfo>

#include <format>

namespace GyanisScribe::App
{
    DeliveryCoordinator::DeliveryCoordinator(GyanisScribe::Core::ISettingsStore &settings, GyanisScribe::App::HistoryCoordinator &history, QObject *parent) :
        QObject(parent), m_settings(settings), m_history(history)
    {
    }

    GyanisScribe::Base::Expected<QString> DeliveryCoordinator::saveToDisk(const QImage &image)
    {
        // 失败一律带上「没能存下图片」这句头：三条调用路共用一处出口，用户看到的措辞才不会三处各说各的
        const auto fail = [](const GyanisScribe::Base::Error &reason)
        {
            const auto message = GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("无法存下图片：{}"), reason.message);
            GyanisScribe::Base::Logger::error(message);
            return std::unexpected(GyanisScribe::Base::Error{reason.code, message});
        };

        const auto                  configured = m_settings.stringValue(GyanisScribe::Core::kPathScreenshot, QString{});
        const std::filesystem::path directory =
                configured.isEmpty() ? GyanisScribe::Base::Paths::defaultScreenshotDirectory() : GyanisScribe::Base::Paths::fromDisplayText(configured);
        if (const auto ensured = GyanisScribe::Base::Paths::ensureDirectory(directory); !ensured)
        {
            return fail(ensured.error());
        }

        const auto storedFormat = m_settings.stringValue(GyanisScribe::Core::kSaveImageFormat, QStringLiteral("Png"));
        const auto format       = GyanisScribe::Core::parseImageFormat(storedFormat);
        if (!format)
        {
            // 不猜一档：猜错就是把成品按另一种压缩写出去，事后无从找回原样
            return fail(format.error());
        }
        const auto quality = m_settings.intValue(GyanisScribe::Core::kSaveImageQuality, GyanisScribe::Core::kDefaultImageQuality);
        if (const auto checked = GyanisScribe::Core::parseImageQuality(quality); !checked)
        {
            return fail(checked.error());
        }
        if (!GyanisScribe::Core::isImageFormatWritable(*format))
        {
            // 这一档的编码器没装：说清是格式的问题，别让用户去查目录权限
            return fail(GyanisScribe::Base::Error{
                    GyanisScribe::Base::ErrorCode::PlatformUnsupported,
                    GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("当前环境无法写入「{}」格式。请在设置的「截图」页中选择其他格式。"), storedFormat.toStdString())});
        }

        // 装饰按目标端要不要透明通道来定：JPG 垫白，PNG/WebP 保持透明（写出去不丢那一层）
        const auto decorated = decorate(image, !GyanisScribe::Core::imageFormatHasAlpha(*format));

        // 名字规则来自设置里那一格（留空即默认档）；起好名再让一次位：模板里去掉 %ms% 之后
        // 同一秒连拍会撞名，直接写就是把前一张悄悄盖掉。上下文三格取自本轮来源：
        // 应用名按去扩展名后的主名进名字，标题与屏幕名按模板拼上
        const GyanisScribe::Base::NameTemplateContext context{
                QFileInfo{m_sourceInfo.processName}.completeBaseName(),
                m_sourceInfo.windowTitle,
                m_sourceInfo.screenName,
        };
        auto       fileName = GyanisScribe::Base::Paths::imageFileName(QDateTime::currentDateTime(), GyanisScribe::Core::imageFormatExtension(*format),
                                                                       GyanisScribe::Core::nameTemplateOrDefault(m_settings), context);
        const auto filePath = GyanisScribe::Base::Paths::uniqueFilePath(directory, fileName);
        // 格式不单独传给 Qt：它按后缀挑编码器，再传一次格式名就是第二个出处
        if (!decorated.save(GyanisScribe::Base::Paths::toDisplayText(filePath), nullptr, quality))
        {
            return fail(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::FileWriteFailed,
                                                  GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("无法写入「{}」。请检查输出目录是否可写。"),
                                                                               GyanisScribe::Base::Paths::toDisplayText(filePath).toStdString())});
        }
        GyanisScribe::Base::Logger::info(std::format("成品已保存：{}", GyanisScribe::Base::Paths::toDisplayText(filePath).toStdString()));
        // 历史记的是盘上那份的尺寸：开着装饰时成品比原图大一围，记小了缩略图会裁边
        m_lastSaveHistoryStored = m_history.record(filePath, GyanisScribe::Core::HistoryKind::Screenshot, decorated.size(), m_sourceInfo).has_value();
        // 路径留在成员上，三条落盘路（存文件/快速保存/自动保存）与命令行的交付共用这一处读数：
        // 外部命令的 %file% 与命令行打到标准输出的都是它，两处各算一次就会在装饰开关上分家
        m_writtenFilePath = GyanisScribe::Base::Paths::toDisplayText(filePath);
        return fileName;
    }

    void DeliveryCoordinator::saveAndReport(const QImage &image)
    {
        const auto saved = saveToDisk(image);
        if (!saved)
        {
            emit messageForUser(QString::fromStdString(saved.error().message), GyanisScribe::Gui::ToastKind::Danger);
            return;
        }
        if (!m_lastSaveHistoryStored)
        {
            // 历史那条警告刚发过，别再补一条成功把它顶掉
            return;
        }
        emit messageForUser(QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("已保存为 {}"), saved->toStdString()).c_str()),
                            GyanisScribe::Gui::ToastKind::Success);
    }

    QImage DeliveryCoordinator::applyAnnotationCornerShape(const QImage &image) const
    {
        if (!m_settings.boolValue(GyanisScribe::Core::kCaptureRoundCorners, GyanisScribe::Core::kDefaultCaptureRoundCorners))
        {
            return image;
        }
        // 坏值不拦住交付：记一条原因之后按默认半径切，用户看到的仍是圆角成品
        const auto stored = m_settings.intValue(GyanisScribe::Core::kCaptureCornerRadius, GyanisScribe::Core::kCaptureCornerRadiusDefault);
        const auto parsed = GyanisScribe::Core::parseCaptureCornerRadius(stored);
        if (!parsed)
        {
            GyanisScribe::Base::Logger::warning(parsed.error().message);
        }
        return GyanisScribe::Core::applyCaptureCornerShape(image, parsed.value_or(GyanisScribe::Core::kCaptureCornerRadiusDefault));
    }

    QImage DeliveryCoordinator::decorate(const QImage &image, const bool fillBackground) const
    {
        const auto border = m_settings.boolValue(GyanisScribe::Core::kOutputBorder, false);
        const auto shadow = m_settings.boolValue(GyanisScribe::Core::kOutputShadow, false);
        // 宽与色是一份参数、一处读出来：画布尺寸与绘制拿到同一份，才不会出现「框按新值、尺寸按旧值」的错位
        return GyanisScribe::Core::decorateForOutput(image, border, shadow, fillBackground, GyanisScribe::Core::readOutputDecorationStyle(m_settings));
    }

    void DeliveryCoordinator::beginRound(const GyanisScribe::Core::CaptureSourceInfo &source)
    {
        // 本轮真落了盘再由 saveToDisk 写上；没落盘时留着上一张的路径，%file% 就会拿到过期文件
        m_writtenFilePath.clear();
        // 来源同理：这一轮没落盘时它也用不上，但绝不能把上一轮的来源留给下一张成品
        m_sourceInfo = source;
    }

    GyanisScribe::Base::Expected<void> DeliveryCoordinator::runAfterCaptureCommand(const QString &commandLineOverride)
    {
        // 命令行给了 --exec 就只跑那一条：与设置里那一格叠着跑会跑出两份副作用，而脚本要的是「这一次照我说的做」
        const auto commandLine = commandLineOverride.isEmpty() ? m_settings.stringValue(GyanisScribe::Core::kCaptureExecCommand, QString{}) : commandLineOverride;
        if (commandLine.trimmed().isEmpty())
        {
            return {};
        }

        const auto planned = GyanisScribe::Base::planExternalCommand(commandLine, m_writtenFilePath);
        if (!planned)
        {
            GyanisScribe::Base::Logger::error(std::format("截图后的外部命令没拆开：{}", planned.error().message));
            return std::unexpected(planned.error());
        }
        const auto started = GyanisScribe::Base::startExternalCommand(*planned);
        if (!started)
        {
            GyanisScribe::Base::Logger::error(std::format("截图后的外部命令没起跑：{}", started.error().message));
            return std::unexpected(started.error());
        }
        GyanisScribe::Base::Logger::info(std::format("截图后已交外部程序起跑：{}", planned->program.toStdString()));
        return {};
    }

    void DeliveryCoordinator::reportBatchSave(const GyanisScribe::Gui::PinBatchSaveReport &report)
    {
        // 三档收尾各一句：全写成要说「去哪儿看」，成了一半要点名还有几张没成，一张都没成时原因就是主角
        if (report.saved == 0)
        {
            const auto reason = report.reason.isEmpty() ? QString::fromUtf8(GyanisScribe::Base::uiTextUtf8("原因详见日志")) : report.reason;
            emit       messageForUser(QString::fromUtf8(GyanisScribe::Base::uiTextUtf8("未能保存任何贴图：")) + reason, GyanisScribe::Gui::ToastKind::Danger);
            return;
        }
        if (report.failed == 0)
        {
            emit messageForUser(
                    QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("已将 {} 张贴图保存为文件，位置为设置中的截图输出目录"), report.saved).c_str()),
                    GyanisScribe::Gui::ToastKind::Success);
            return;
        }
        const auto reason = report.reason.isEmpty() ? QString::fromUtf8(GyanisScribe::Base::uiTextUtf8("原因详见日志")) : report.reason;
        emit       messageForUser(
                QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("已保存 {} 张贴图，另有 {} 张保存失败："), report.saved, report.failed).c_str()) +
                        reason,
                GyanisScribe::Gui::ToastKind::Danger);
    }

    const QString &DeliveryCoordinator::writtenFilePath() const noexcept
    {
        return m_writtenFilePath;
    }

    bool DeliveryCoordinator::lastSaveWasRecordedInHistory() const noexcept
    {
        return m_lastSaveHistoryStored;
    }

} // namespace GyanisScribe::App
