#include "Core/Ocr/RecognitionRunner.h"

#include "Core/Ocr/IOcrEngine.h"

#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/qexception.h>

#include <exception>
#include <utility>

namespace GyanisScribe::Core
{
    RecognitionRunner::RecognitionRunner(IOcrEngine &engine, QObject *parent) : QObject(parent), m_engine(engine)
    {
        QObject::connect(&m_watcher, &QFutureWatcher<OcrOutcome>::finished, this, [this] { deliver(); });
    }

    RecognitionRunner::~RecognitionRunner()
    {
        // 先拆回接的线再等：等待期间结果落地的话，finished 会打在正在析构的对象上
        QObject::disconnect(&m_watcher, nullptr, this, nullptr);
        try
        {
            m_watcher.waitForFinished();
        } catch (const QUnhandledException &)
        {
            // Qt 的 waitForFinished 会把工作线程留下的异常重抛一次；结果已在 deliver() 收过，析构里只等它跑完
        } catch (...)
        {
        }
    }

    OcrRequestId RecognitionRunner::request(const QImage &image, const QString &language)
    {
        const OcrRequestId id = ++m_lastRequestId;
        if (m_watcher.isRunning())
        {
            m_pending = PendingRequest{id, image, language};
            return id;
        }
        m_runningRequestId = id;
        start(image, language);
        return id;
    }

    void RecognitionRunner::start(const QImage &image, const QString &language)
    {
        m_runningImage    = image;
        m_runningLanguage = language;
        // 引擎指针进闭包：recognize() 的整个调用都发生在线程池那一边，界面线程一份 QImage 都不碰
        m_watcher.setFuture(QtConcurrent::run([engine = &m_engine, image, language] { return engine->recognize(image, language); }));
    }

    void RecognitionRunner::deliver()
    {
        // 工作线程或 QtConcurrent 自己抛出的异常会存在 future 里：界面线程绝不能让它从 m_watcher.result() 重抛出去
        // ponytail: 兜底只保证不 terminate 并把失败送上 failed 通道；引擎实现自身的异常边界仍在引擎内
        auto outcome = OcrOutcome(std::unexpected(Base::Error{Base::ErrorCode::InternalError, "OCR engine failed with an unexpected exception."}));
        try
        {
            outcome = m_watcher.result();
        } catch (const QUnhandledException &wrapped)
        {
            // QtConcurrent 会把工作线程里的 std::exception 包一层 QUnhandledException 再交出；剥开才能拿到原始说明
            try
            {
                if (wrapped.exception())
                {
                    std::rethrow_exception(wrapped.exception());
                }
            } catch (const std::exception &failure)
            {
                outcome = std::unexpected(Base::Error{Base::ErrorCode::InternalError, std::string("OCR engine failed with an unexpected exception: ") + failure.what()});
            } catch (...)
            {
            }
        } catch (const std::exception &failure)
        {
            outcome = std::unexpected(Base::Error{Base::ErrorCode::InternalError, std::string("OCR engine failed with an unexpected exception: ") + failure.what()});
        } catch (...)
        {
        }
        if (outcome)
        {
            emit succeeded(m_runningImage, m_runningLanguage, *outcome);
            emit succeededForRequest(m_runningRequestId, m_runningImage, m_runningLanguage, *outcome);
        } else
        {
            emit failed(outcome.error());
            emit failedForRequest(m_runningRequestId, outcome.error());
        }

        // 攒着的那一条排在结果之后：界面先看到这一次的成品，再被下一次的结果换掉
        if (m_pending)
        {
            const PendingRequest pending = *std::move(m_pending);
            m_pending.reset();
            m_runningRequestId = pending.id;
            start(pending.image, pending.language);
        }
    }

} // namespace GyanisScribe::Core
