#include "App/StepsAutoRedactor.h"

#include "Base/Logger.h"
#include "Base/Text.h"
#include "Core/Ocr/IOcrEngine.h"
#include "Core/Ocr/OcrLanguage.h"
#include "Core/Privacy/PiiDetector.h"
#include "Core/Privacy/RedactImage.h"
#include "Core/Privacy/RedactionGeometry.h"
#include "Core/Settings/ISettingsStore.h"
#include "Core/Settings/SettingsKeys.h"
#include "Platform/IPlatformIntegration.h"
#include "Plugins/Barcode/BarcodeDecoder.h"
#include "Plugins/OcrEngines/OcrEngineFactory.h"

#include <QImage>
#include <QSaveFile>
#include <QSize>
#include <QString>
#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/qexception.h>

#include <cmath>
#include <exception>
#include <format>
#include <string>
#include <utility>

namespace GyanisScribe::App
{
    namespace
    {
        /**
         * @brief 从物理像素尺寸与所在屏缩放因子算出逻辑尺寸
         * @param physicalSize 图像自身的物理像素尺寸
         * @param devicePixelRatio 所在屏缩放因子；非有限或非正时按 1 处理
         * @return 逻辑像素尺寸（宽高各自四舍五入）
         */
        [[nodiscard]] QSize logicalSizeFor(const QSize &physicalSize, const qreal devicePixelRatio)
        {
            const qreal ratio = std::isfinite(devicePixelRatio) && devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
            return QSize{qRound(physicalSize.width() / ratio), qRound(physicalSize.height() / ratio)};
        }

        enum class StepRedaction
        {
            Unchanged, ///< 读出来了，但没检出敏感信息
            Redacted,  ///< 命中并已覆写原文件
            Failed,    ///< 读图、识别、打码或写盘失败，原文件未改
        };

        /// 后台线程里处理一张：识别、检测、打码与落盘都在这里，只读自己的引擎
        [[nodiscard]] StepRedaction redactStep(Core::IOcrEngine &engine, const StepsAutoRedactor::BarcodeReader &barcodeReader, const std::filesystem::path &path,
                                                 const qreal devicePixelRatio, const QString &language)
        {
            const QImage image{QString::fromStdWString(path.wstring())};
            if (image.isNull())
            {
                // 零字节或坏掉的 PNG 读出来是空图：记失败就够了，原文件一个字节都不碰
                Base::Logger::warning(std::format("步骤截图读不出来，原样保留：{}", QString::fromStdWString(path.wstring()).toStdString()));
                return StepRedaction::Failed;
            }

            const auto result = engine.recognize(image, language);
            if (!result)
            {
                Base::Logger::warning(std::format("步骤截图检查失败：{}", result.error().message));
                return StepRedaction::Failed;
            }

            // 图像本身是物理像素；码框扩边与马赛克块都按逻辑像素算，所以要用截图所在屏的缩放因子折出逻辑尺寸。
            const QSize           logicalSize = logicalSizeFor(image.size(), devicePixelRatio);
            std::vector<QRect>    boxes;
            const auto readings = barcodeReader ? barcodeReader(image) : Plugins::readBarcodes(image);
            if (readings)
            {
                boxes.reserve(readings->size());
                for (const auto &reading: *readings)
                {
                    const QRect box = reading.matrix ? reading.box.normalized().intersected(image.rect())
                                                     : Core::Privacy::expandBarcodeScanline(reading.box, image.size(), logicalSize);
                    if (!box.isEmpty())
                    {
                        boxes.push_back(box);
                    }
                }
            } else if (readings.error().code == Base::ErrorCode::DependencyMissing)
            {
                // 仅缺少可选的码识别后端时继续文本检测；其余失败不能当成「没有敏感信息」而放行整张图
                Base::Logger::warning(std::format("步骤截图里的二维码识别已跳过：{}", readings.error().message));
            } else
            {
                Base::Logger::warning(std::format("步骤截图里的二维码识别失败：{}", readings.error().message));
                return StepRedaction::Failed;
            }

            const auto items = Core::Privacy::detectPii(*result, boxes, image.size());
            if (items.empty())
            {
                return StepRedaction::Unchanged;
            }

            std::vector<QRect> physicalBoxes;
            physicalBoxes.reserve(items.size());
            for (const auto &item: items)
            {
                physicalBoxes.push_back(item.physicalBox);
            }
            const auto redacted = Core::Privacy::redactImage(image, physicalBoxes, Core::ToolKind::Mosaic, logicalSize, Core::kMosaicBlockSizes[Core::kDefaultMosaicBlockStep]);
            if (!redacted)
            {
                Base::Logger::warning(std::format("步骤截图打码失败，原样保留：{}", redacted.error().message));
                return StepRedaction::Failed;
            }

            // 覆写这一张就是它真正的去向：审核窗随后读的还是同一个路径，用户看到的已经是打过码的那份。
            // 写临时文件再改名，中途失败时原图仍在。
            QSaveFile file{QString::fromStdWString(path.wstring())};
            if (!file.open(QIODevice::WriteOnly) || !redacted->image.save(&file, "PNG") || !file.commit())
            {
                Base::Logger::warning(std::format("步骤截图打码后写不回去，原样保留：{}", QString::fromStdWString(path.wstring()).toStdString()));
                return StepRedaction::Failed;
            }
            return StepRedaction::Redacted;
        }

        /// 默认兜底：与之前经 PrivacyCoordinator 报出的原因一致
        [[nodiscard]] QString fallbackUnavailableReason()
        {
            return Base::uiText("本机没有可用的文字识别后端：请检查设置中的 OCR 模型目录，或重新安装本程序后重试");
        }
    } // namespace

    StepsAutoRedactor::StepsAutoRedactor(Core::ISettingsStore &settings, Platform::IPlatformIntegration &integration, QObject *parent) :
        QObject(parent), m_settings(settings), m_integration(&integration)
    {
        QObject::connect(&m_watcher, &QFutureWatcher<BatchOutcome>::finished, this, &StepsAutoRedactor::finishBatch);
    }

    StepsAutoRedactor::StepsAutoRedactor(Core::ISettingsStore &settings, std::unique_ptr<Core::IOcrEngine> engine, QObject *parent, BarcodeReader barcodeReader) :
        QObject(parent), m_settings(settings), m_engine(std::move(engine)), m_barcodeReader(std::move(barcodeReader))
    {
        QObject::connect(&m_watcher, &QFutureWatcher<BatchOutcome>::finished, this, &StepsAutoRedactor::finishBatch);
    }

    StepsAutoRedactor::~StepsAutoRedactor()
    {
        // 先拆回接的线再等：等待期间结果落地的话 finished 会打在正在析构的对象上。
        // 等完这一批，成员析构才会回收它用着的引擎。
        QObject::disconnect(&m_watcher, nullptr, this, nullptr);
        try
        {
            m_watcher.waitForFinished();
        } catch (const QUnhandledException &)
        {
            // 失败结果在 finishBatch 里收；析构只负责等它跑完
        } catch (...)
        {
        }
    }

    bool StepsAutoRedactor::isRunning() const noexcept
    {
        return m_running;
    }

    void StepsAutoRedactor::run(std::vector<StepImage> images, std::function<void(int, int, int, const std::vector<std::size_t> &)> done)
    {
        if (m_running)
        {
            // 一批没跑完不可能再停一次录制：真发生了就当场收尾，不让调用方永远等那扇开不出来的审核窗
            static const std::vector<std::size_t> noResults;
            if (done)
            {
                done(m_total, m_redacted, m_failed, noResults);
            }
            return;
        }

        m_total    = static_cast<int>(images.size());
        m_redacted = 0;
        m_failed   = 0;
        m_redactedIndices.clear();
        m_done     = std::move(done);
        if (images.empty())
        {
            const auto finished = std::move(m_done);
            m_done              = nullptr;
            if (finished)
            {
                finished(0, 0, 0, m_redactedIndices);
            }
            return;
        }

        if (!m_engine && m_integration != nullptr)
        {
            m_engine = Plugins::createOcrEngine(m_settings, *m_integration);
        }
        const bool available = m_engine != nullptr && m_engine->isAvailable();
        std::string unavailable;
        if (!available)
        {
            if (m_engine != nullptr)
            {
                const auto reason = m_engine->unavailableReason();
                unavailable       = reason.isEmpty() ? fallbackUnavailableReason().toStdString() : reason.toStdString();
            } else
            {
                unavailable = fallbackUnavailableReason().toStdString();
            }
        }
        const auto language = m_settings.stringValue(Core::kOcrLanguage, QString::fromUtf8(Core::kDefaultOcrLanguage));

        m_running = true;
        // 引擎与图片的所有权归本对象，析构会等完这一批再回收；工作线程不碰 this。
        // ponytail: 单飞整批；一批最多两百张小图，不拆并发、不排队
        m_watcher.setFuture(QtConcurrent::run([engine = m_engine.get(), barcodeReader = m_barcodeReader, available, unavailable, images = std::move(images), language]() -> BatchOutcome
        {
            BatchOutcome outcome;
            outcome.scanned = static_cast<int>(images.size());
            for (std::size_t index = 0; index < images.size(); ++index)
            {
                const auto &entry = images[index];
                try
                {
                    if (!available)
                    {
                        Base::Logger::warning(std::format("步骤截图检查失败：{}", unavailable));
                        ++outcome.failed;
                        continue;
                    }
                    const auto redaction = redactStep(*engine, barcodeReader, entry.path, entry.devicePixelRatio, language);
                    if (redaction == StepRedaction::Redacted)
                    {
                        ++outcome.redacted;
                        outcome.redactedIndices.push_back(index);
                    } else if (redaction == StepRedaction::Failed)
                    {
                        ++outcome.failed;
                    }
                } catch (const std::exception &failure)
                {
                    Base::Logger::warning(std::format("步骤截图检查失败：{}", failure.what()));
                    ++outcome.failed;
                } catch (...)
                {
                    Base::Logger::warning(std::format("步骤截图检查失败：{}", "unexpected exception"));
                    ++outcome.failed;
                }
            }
            return outcome;
        }));
    }

    void StepsAutoRedactor::finishBatch()
    {
        // future 里如果还带着工作线程的异常，result() 会重抛；界面线程不能让它逃出去
        m_running = false;
        try
        {
            const BatchOutcome outcome = m_watcher.result();
            m_total                    = outcome.scanned;
            m_redacted                 = outcome.redacted;
            m_failed                   = outcome.failed;
            m_redactedIndices          = outcome.redactedIndices;
        } catch (const QUnhandledException &wrapped)
        {
            std::string detail = "unexpected exception";
            try
            {
                if (wrapped.exception())
                {
                    std::rethrow_exception(wrapped.exception());
                }
            } catch (const std::exception &failure)
            {
                detail = failure.what();
            } catch (...)
            {
            }
            Base::Logger::warning(std::format("步骤截图检查失败：{}", detail));
            m_redacted = 0;
            m_failed   = m_total;
            m_redactedIndices.clear();
        } catch (const std::exception &failure)
        {
            Base::Logger::warning(std::format("步骤截图检查失败：{}", failure.what()));
            m_redacted = 0;
            m_failed   = m_total;
            m_redactedIndices.clear();
        } catch (...)
        {
            Base::Logger::warning(std::format("步骤截图检查失败：{}", "unexpected exception"));
            m_redacted = 0;
            m_failed   = m_total;
            m_redactedIndices.clear();
        }

        const auto finished = std::move(m_done);
        m_done              = nullptr;
        if (finished)
        {
            finished(m_total, m_redacted, m_failed, m_redactedIndices);
        }
    }
} // namespace GyanisScribe::App
