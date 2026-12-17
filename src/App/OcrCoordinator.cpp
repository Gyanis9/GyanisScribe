#include "App/OcrCoordinator.h"

#include "Base/Logger.h"
#include "Base/Paths.h"
#include "Base/Text.h"
#include "Core/Image/ImageLoading.h"
#include "Core/Ocr/IOcrEngine.h"
#include "Core/Ocr/OcrLanguage.h"
#include "Core/Ocr/OcrTypes.h"
#include "Core/Ocr/RecognitionRunner.h"
#include "Core/Settings/ISettingsStore.h"
#include "Core/Settings/NamingRules.h"
#include "Core/Settings/SettingsKeys.h"
#include "Gui/Ocr/OcrResultWindow.h"
#include "Gui/Resources/IconProvider.h"
#include "Gui/Theme/ThemeManager.h"
#include "Platform/IPlatformIntegration.h"
#include "Plugins/OcrEngines/OcrEngineFactory.h"

#include <QDir>
#include <QFileDialog>

#include <format>

namespace
{
    /**
     * @brief 把语言标签归一到后端词表里的规范写法
     * @param language 用户或配置给的标签，大小写可能不规范，例如 ZH-HANS
     * @return 词表里与它只差大小写的那个规范标签；词表里没有就原样返回
     * @details 后端按大小写不敏感接受了同一个语言，写回设置与下拉查找都得用规范串，
     *          否则设置里留下的写法与下拉里的 itemData 对不上，界面会选不中。
     */
    QString canonicalOcrLanguage(const QString &language)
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
} // namespace

namespace GyanisScribe::App
{
    OcrCoordinator::OcrCoordinator(GyanisScribe::Core::ISettingsStore &settings, GyanisScribe::Platform::IPlatformIntegration &integration, GyanisScribe::Gui::IconProvider &icons,
                                   GyanisScribe::Gui::ThemeManager &theme, QObject *parent) : QObject(parent), m_settings(settings), m_icons(icons), m_theme(theme)
    {
        m_ocr = GyanisScribe::Plugins::createOcrEngine(m_settings, integration);
        initializeRunner();
    }

    OcrCoordinator::OcrCoordinator(GyanisScribe::Core::ISettingsStore &settings, std::unique_ptr<GyanisScribe::Core::IOcrEngine> engine, GyanisScribe::Gui::IconProvider &icons,
                                   GyanisScribe::Gui::ThemeManager &theme, QObject *parent) : QObject(parent), m_settings(settings), m_icons(icons), m_theme(theme), m_ocr(std::move(engine))
    {
        initializeRunner();
    }

    void OcrCoordinator::initializeRunner()
    {
        if (m_ocr == nullptr)
        {
            return;
        }
        // Runner 拿着引擎的引用，它的析构必须排在引擎之前：成员的析构按声明反序，头文件里那份声明就排在 m_ocr 后面
        m_runner = std::make_unique<GyanisScribe::Core::RecognitionRunner>(*m_ocr);

        // 接带编号的两条：旧代次的完成不能回写设置与窗口，靠的就是这里的编号对账
        QObject::connect(m_runner.get(), &GyanisScribe::Core::RecognitionRunner::succeededForRequest, this, &OcrCoordinator::handleSucceeded);
        QObject::connect(m_runner.get(), &GyanisScribe::Core::RecognitionRunner::failedForRequest, this, &OcrCoordinator::handleFailed);
    }

    OcrCoordinator::~OcrCoordinator() = default;

    void OcrCoordinator::requestRecognition(const QImage &image)
    {
        m_requestImage = image;
        // 语言取上一次的选择：换过一次就该记住，而不是每轮都退回默认档
        recognizeWithLanguage(m_settings.stringValue(GyanisScribe::Core::kOcrLanguage, QString::fromUtf8(GyanisScribe::Core::kDefaultOcrLanguage)));
    }

    void OcrCoordinator::recognizeFile(const std::filesystem::path &filePath)
    {
        auto image = GyanisScribe::Core::loadImageFile(filePath);
        if (!image)
        {
            emit messageForUser(QString::fromUtf8(image.error().message.c_str()), GyanisScribe::Gui::ToastKind::Danger);
            return;
        }
        requestRecognition(*image);
    }

    void OcrCoordinator::pickImageFileAndRecognize()
    {
        // 没有窗口可当父对象（托盘动作发生时主窗口多半是藏起来的），对话框按应用级模态开
        const auto picked = QFileDialog::getOpenFileName(nullptr, GyanisScribe::Base::uiText("识别图片文件"), QDir::homePath(),
                                                         GyanisScribe::Base::uiText("图片文件 (*.png *.jpg *.jpeg *.bmp *.webp *.gif)"));
        if (picked.isEmpty())
        {
            // 取消不是失败：一句都不多说，也不落日志
            return;
        }
        recognizeFile(GyanisScribe::Base::Paths::fromDisplayText(picked));
    }

    void OcrCoordinator::recognizeWithLanguage(const QString &language)
    {
        startRecognition(m_requestImage, language, false);
    }

    void OcrCoordinator::handleRecognizeRequested(const QImage &image, const QString &language)
    {
        // 窗口要重认的是它自己显示的那张图：期间另一条请求换掉了 m_requestImage，不能拿那张去顶
        startRecognition(image, language, true);
    }

    void OcrCoordinator::startRecognition(const QImage &image, const QString &language, const bool fromWindow)
    {
        if (m_ocr == nullptr || m_runner == nullptr)
        {
            emit messageForUser(GyanisScribe::Base::uiText("文字识别后端没有就绪：请重新启动程序后再试。"), GyanisScribe::Gui::ToastKind::Danger);
            return;
        }

        if (!m_ocr->isAvailable())
        {
            const auto reason = m_ocr->unavailableReason();
            GyanisScribe::Base::Logger::error(std::format("文字识别没能开始：{}", reason.toStdString()));
            emit messageForUser(reason, GyanisScribe::Gui::ToastKind::Danger);
            return;
        }

        if (image.isNull())
        {
            emit messageForUser(GyanisScribe::Base::uiText("没有可识别的图像：请先按 Ctrl+Alt+A 框选屏幕区域。"), GyanisScribe::Gui::ToastKind::Information);
            return;
        }

        // 一次识别要跑几十到上千毫秒，放在这条线程上整个程序就停在那儿：交出去之前先说一句，
        // 否则结果回来之前界面看着像「点了没反应」
        emit messageForUser(GyanisScribe::Base::uiText("正在识别该图片…"), GyanisScribe::Gui::ToastKind::Information);
        m_activeFromWindow = fromWindow;
        // 编号由搬运工单调发出：只有最新这一条回来时才写设置、换窗口内容
        m_activeRequestId = m_runner->request(image, canonicalOcrLanguage(language));
    }

    void OcrCoordinator::handleSucceeded(const GyanisScribe::Core::OcrRequestId requestId, const QImage &image, const QString &language,
                                         const GyanisScribe::Core::OcrResult &result)
    {
        if (requestId != m_activeRequestId)
        {
            // 旧代次：用户已经换了语言或重新截了图，这一份成品不该回写设置，也不该顶掉窗口里的内容
            return;
        }

        const QString canonicalLanguage = canonicalOcrLanguage(language);
        // 认出多少算多少：空结果也要开窗，摘要里那句「这一张没认出文字」比一条三秒就消失的提示有用
        if (auto stored = m_settings.setValue(GyanisScribe::Core::kOcrLanguage, canonicalLanguage); !stored)
        {
            GyanisScribe::Base::Logger::warning(std::format("识别语言没能记住：{}", stored.error().message));
        }

        // 底图用发出请求时那一张：期间用户可能又截了新图，而方框是按送去认的那一张算的，换了图就整体错位
        if (m_window == nullptr)
        {
            m_window = new GyanisScribe::Gui::OcrResultWindow{image, result, m_icons, m_theme, GyanisScribe::Core::nameTemplateOrDefault(m_settings)};
            // 关掉就自毁，协调器只持 QPointer：下一次识别会重新建一个，不会往已析构的对象里塞结果
            m_window->setAttribute(Qt::WA_DeleteOnClose);
            QObject::connect(m_window, &GyanisScribe::Gui::OcrResultWindow::recognizeRequested, this, &OcrCoordinator::handleRecognizeRequested);
            QObject::connect(m_window, &GyanisScribe::Gui::OcrResultWindow::messageForUser, this, &OcrCoordinator::messageForUser);
        } else
        {
            m_window->setResult(image, result);
        }

        m_window->show();
        m_window->raise();
        m_window->activateWindow();
        GyanisScribe::Base::Logger::info(std::format("文字识别完成：{} 行，语言 {}", result.lines.size(), canonicalLanguage.toStdString()));
    }

    void OcrCoordinator::handleFailed(const GyanisScribe::Core::OcrRequestId requestId, const GyanisScribe::Base::Error &error)
    {
        if (requestId != m_activeRequestId)
        {
            // 被取代的那一条失败了也不算数：用户要的是后来那一条，这条的失败提示会误导
            return;
        }

        const auto message =
                QString::fromUtf8(GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("文字识别失败：{}。请重试，或更换识别语言。"), error.message).c_str());
        GyanisScribe::Base::Logger::error(message.toStdString());
        emit messageForUser(message, GyanisScribe::Gui::ToastKind::Danger);
        if (m_activeFromWindow && m_window != nullptr)
        {
            // 窗口自己发起的重认失败了：旧结果必须让位，否则屏上留着的是上一门语言认出来的字
            m_window->setRecognitionFailed(message);
        }
    }

} // namespace GyanisScribe::App
