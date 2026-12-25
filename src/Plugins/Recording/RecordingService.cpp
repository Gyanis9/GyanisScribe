#include "Plugins/Recording/RecordingService.h"

#include "Core/Capture/ScreenUtils.h"
#include "Base/Logger.h"
#include "Base/Paths.h"
#include "Base/Text.h"
#include "Core/Record/CursorHighlight.h"
#include "Plugins/Recording/FfmpegCommand.h"

#include <QCursor>
#include <QDateTime>
#include <QProcess>
#include <QScreen>

#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/qexception.h>

#include <algorithm>
#include <chrono>
#include <exception>
#include <format>
#include <optional>
#include <thread>
#include <utility>

namespace
{
    /// 等 ffmpeg 起来的最长时间：设备被占用时它几乎立刻就退，等满只为防机器卡住
    constexpr int kAudioStartTimeoutMs = 3000;

    /// 发了收尾的 q 之后最多再等多久：ffmpeg 关掉容器是毫秒级的事
    constexpr int kAudioStopTimeoutMs = 5000;

    /// wav 的头是 44 字节，只有头的文件等于没录到任何采样
    constexpr auto kWavHeaderBytes = static_cast<std::uintmax_t>(44);

    /**
     * @brief 这一块屏左上角在全局逻辑坐标里的位置
     * @param screenName 帧的来源屏幕名
     * @return 全局原点；屏找不到时返回空
     * @details 光标读数是整个虚拟桌面的全局坐标，而一帧只覆盖一块屏（或屏上一块选区），
     *          减掉这一块的原点才知道它落在帧里的第几格。找不到屏就不画：
     *          把圈画到别的位置比不画更误导人。
     */
    std::optional<QPoint> screenGlobalOrigin(const QString &screenName)
    {
        const auto *screen = GyanisScribe::Core::screenByName(screenName);
        if (screen == nullptr)
        {
            return {};
        }
        return screen->geometry().topLeft();
    }

    using RawEncodeOutcome = std::expected<std::filesystem::path, GyanisScribe::Base::Error>;

    /// 编码在工作线程抛出的异常由 QFuture 保存：回接处必须收下，转为编码失败而不是重抛到界面线程
    RawEncodeOutcome takeEncodeOutcome(QFuture<RawEncodeOutcome> future)
    {
        try
        {
            return future.result();
        } catch (const QUnhandledException &wrapped)
        {
            std::string detail = GyanisScribe::Base::uiTextUtf8("未提供原因");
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
            return std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::InternalError,
                                                            GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("生成录屏文件时编码意外失败：{}。请重试；若仍失败，请保留日志供排查"), detail)});
        } catch (const std::exception &failure)
        {
            return std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::InternalError,
                                                            GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("生成录屏文件时编码意外失败：{}。请重试；若仍失败，请保留日志供排查"), failure.what())});
        } catch (...)
        {
            return std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::InternalError,
                                                            GyanisScribe::Base::uiTextUtf8("生成录屏文件时编码意外失败。请重试；若仍失败，请保留日志供排查")});
        }
    }

    /// 成品已经生成才删输入：先音轨后目录，删不掉只记日志，不改写这次编码的结果
    void removeEncodeInputs(const std::filesystem::path &frameDirectory, const std::filesystem::path &audioWav)
    {
        if (!audioWav.empty())
        {
            std::error_code wavCleanup;
            std::filesystem::remove(audioWav, wavCleanup);
        }

        std::error_code cleanupError;
        std::filesystem::remove_all(frameDirectory, cleanupError);
        if (cleanupError)
        {
            GyanisScribe::Base::Logger::warning(std::format("临时帧目录没清干净：{}（{}）", GyanisScribe::Base::Paths::toDisplayText(frameDirectory).toStdString(), cleanupError.message()));
        }
    }
} // namespace

namespace GyanisScribe::Plugins
{
    std::optional<QPoint> windowFrameOrigin(const std::vector<Platform::ScreenWindow> &windows, const quintptr handle)
    {
        if (handle == 0)
        {
            return std::nullopt;
        }

        // 只认客户区那一份：抓下来的那一帧就是客户区的像素，整窗读数带着标题栏，用它当帧原点会把圈画歪
        for (const auto &window: windows)
        {
            if (window.handle == handle)
            {
                if (window.clientLogicalGlobal.isNull())
                {
                    return std::nullopt;
                }
                return window.clientLogicalGlobal.topLeft();
            }
        }
        return std::nullopt;
    }

    int recordingTimerIntervalMs(const int frameRate) noexcept
    {
        // 帧率读成 0 或负数时按 1 算：间隔至少 1 毫秒，既不除零也不会把定时器排成 0
        return std::max(1, 1000 / std::max(1, frameRate));
    }

    RecordingService::RecordingService(Core::IScreenCaptureSource &source, std::shared_ptr<Core::IRecordingEncoder> encoder, Platform::IPlatformIntegration &integration,
                                       QObject *parent, const int encodeShutdownWaitMs, AudioProgramLocator locateAudioProgram,
                                       AudioArgumentsBuilder buildAudioArguments) :
        QObject(parent), m_source(source), m_encoder(std::move(encoder)), m_integration(integration), m_locateAudioProgram(std::move(locateAudioProgram)),
        m_buildAudioArguments(std::move(buildAudioArguments))
    {
        // 编码那一步是这一轮录屏的唯一出口：没接上时后续每一处都只是空转，当场在开发档点出来
        Q_ASSERT(m_encoder != nullptr);
        m_encodeShutdownWaitMs = encodeShutdownWaitMs;
        m_timer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&m_timer, &QTimer::timeout, this, &RecordingService::onTick);
    }

    RecordingService::~RecordingService()
    {
        m_timer.stop();
        // 先拆回接的线再等：等待期间结果落地的话，finished 会打在正在析构的对象上（与 RecognitionRunner 同一条理由）。
        // watcher 挂在本对象名下，随后随析构一起没；成功编码的输入改由这里处置
        for (auto &running: m_runningEncodes)
        {
            QObject::disconnect(running.watcher, nullptr, this, nullptr);
        }

        // 未交编码的这一轮本来就不会有成品：连同取声进程与分段音频一起收掉。
        // Done 的帧与音轨已经交给编码线程，不能在这里提前删除。
        if (m_session != nullptr && m_session->state() != Core::RecordingState::Done)
        {
            abortRound();
        } else if (m_audio != nullptr)
        {
            m_audio->kill();
            m_audio->waitForFinished(1000);
        }

        // 还在编的那几份要等：工作线程按值持有编码器与输入快照，本对象析构不会打断它。
        // 等待必须有上限，否则编码卡住会让程序退不出去；到点仍未完成的输入不能删，留给工作线程读完。
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(m_encodeShutdownWaitMs);
        for (auto &running: m_runningEncodes)
        {
            while (!running.future.isFinished() && std::chrono::steady_clock::now() < deadline)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds{2});
            }
            if (!running.future.isFinished())
            {
                Base::Logger::warning(std::format("退出时编码仍未结束，临时帧保留在 {}；工作线程会在预算外继续运行",
                                                   Base::Paths::toDisplayText(running.frameDirectory).toStdString()));
                continue;
            }
            const auto outcome = takeEncodeOutcome(running.future);
            if (!outcome)
            {
                // 与界面线程的回接同一条规则：编码失败保留可重编码的输入
                Base::Logger::warning(std::format("退出时编码失败（{}），临时帧保留在 {} 以便重编码", outcome.error().message,
                                                   Base::Paths::toDisplayText(running.frameDirectory).toStdString()));
                continue;
            }
            removeEncodeInputs(running.frameDirectory, running.audioWav);
        }
        m_runningEncodes.clear();
    }

    Base::Expected<void> RecordingService::start(const Core::RecorderConfig &config, const int countdownSeconds)
    {
        if (m_session != nullptr && m_session->state() != Core::RecordingState::Done && m_session->state() != Core::RecordingState::Failed)
        {
            return std::unexpected(Base::Error{Base::ErrorCode::Busy, GyanisScribe::Base::uiTextUtf8("上一轮录屏还没收尾。请先停止它，再开始新的一轮")});
        }

        if (auto valid = Core::validateRecorderConfig(config); !valid)
        {
            return valid;
        }

        // 成品目录在这一步就建出来：编码落在几十秒之后，那时才发现写不进去，这一轮录下的帧就白丢了
        if (auto ensured = Base::Paths::ensureDirectory(config.outputDirectory); !ensured)
        {
            return std::unexpected(ensured.error());
        }

        // 临时帧目录带时间戳：两轮录屏不会写进同一个目录，编码器也就不会把上一轮的残帧算进来
        const auto directory =
                Base::Paths::cacheDirectory() / std::format("Recording/{}", QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz")).toStdString());
        if (auto ensured = Base::Paths::ensureDirectory(directory); !ensured)
        {
            return std::unexpected(ensured.error());
        }

        m_config         = config;
        m_frameDirectory = directory;
        // 尺寸按轮清：上一轮那一帧的读数不属于这一轮，一张帧都没落时它就该是空，历史那格据此不写尺寸
        m_frameSize = {};
        // 每一轮重新开始报：上一轮报过的原因（比如屏被拔掉）不代表这一轮也成立
        m_cursorHighlightWarned = false;
        m_sink                  = std::make_unique<Core::PngSequenceSink>(directory);

        // 取声的资格在这里定，进程要等会话真正进入录制档才起：倒计时里不得占着声卡（隐私），
        // 暂停中也不得继续取声；每段起点按同一只单调时钟记，导出时再按录制虚拟时间对齐
        const bool hasAudioDevices = !config.microphoneDevice.isEmpty() || !config.systemSoundDevice.isEmpty();
        m_audioRequested           = hasAudioDevices && Core::outputFormatCarriesAudio(config.format);
        m_audioOutcome             = AudioCaptureOutcome::NotRequested;
        m_audioWav.clear();
        m_audioSegmentWav.clear();
        m_audioSegments.clear();
        m_audioSegmentCount    = 0;
        m_audioSegmentOffsetMs = 0;
        if (hasAudioDevices && !m_audioRequested)
        {
            Base::Logger::info("录屏取声跳过：GIF 容器带不了声音。要留声就把输出格式改成 MP4");
        }
        // 节拍从这一刻起算：会话拿到的所有时间都是同一个单调时钟的读数
        m_clock.start();
        m_session = std::make_unique<Core::RecordingSession>(config, *m_sink, m_clock.elapsed(), countdownSeconds);

        // 间隔按理论节拍排：多出来的跳由会话的闸门控制，只抓不算
        m_timer.start(recordingTimerIntervalMs(config.frameRate));
        // 倒计时为 0 就是已经开始录：取声现在起；起不动就整轮拒绝开始，不交安静的成品
        if (m_session->state() == Core::RecordingState::Recording && m_audioRequested)
        {
            if (const auto audio = startAudioCapture(); !audio)
            {
                const auto failure = audio.error();
                abortRound();
                return std::unexpected(failure);
            }
        }
        Base::Logger::info(
                std::format("录屏开始：帧率 {}，上限 {} 秒，临时帧目录 {}", config.frameRate, config.maximumDurationSeconds, Base::Paths::toDisplayText(directory).toStdString()));
        return {};
    }

    void RecordingService::pause()
    {
        if (m_session == nullptr)
        {
            return;
        }
        m_session->pause(m_clock.elapsed());
        // 会话真进了暂停档才停表：倒计时里按暂停是空操作，停了表倒计时就永远走不完
        if (m_session->state() == Core::RecordingState::Paused)
        {
            m_timer.stop();
            // 暂停就是不取声：把当前这段正常收尾，进程退出、声卡释放，恢复时再起下一段
            stopAudioSegment();
        }
    }

    void RecordingService::resume()
    {
        if (m_session == nullptr)
        {
            return;
        }
        const bool wasPaused = m_session->state() == Core::RecordingState::Paused;
        m_session->resume(m_clock.elapsed());
        // 只认会话真回到录制档：不在暂停里的那次 resume 是空操作，这时起表会白白照抓整屏
        if (m_session->state() == Core::RecordingState::Recording)
        {
            m_timer.start(recordingTimerIntervalMs(m_config.frameRate));
            // 只有从暂停恢复才起新的一段取声；录制中的重复 resume 不能多起一个 ffmpeg
            if (wasPaused && m_audioRequested && m_audio == nullptr && m_audioOutcome != AudioCaptureOutcome::Failed)
            {
                if (const auto audio = startAudioCapture(); !audio)
                {
                    const auto reason = audio.error().message;
                    abortRound();
                    emit failed(QString::fromUtf8(reason.c_str()));
                }
            }
        }
    }

    Base::Expected<void> RecordingService::stop()
    {
        if (m_session == nullptr)
        {
            return std::unexpected(Base::Error{Base::ErrorCode::InvalidArgument, GyanisScribe::Base::uiTextUtf8("当前没有正在进行的录屏")});
        }
        if (m_session->state() == Core::RecordingState::Done)
        {
            // 这一轮已经收过尾、编码正在跑：再停一次会在同一帧目录上起第二轮编码，
            // 两轮互相删对方还在读的输入
            return std::unexpected(Base::Error{Base::ErrorCode::InvalidArgument, GyanisScribe::Base::uiTextUtf8("这一轮录屏已经停止并正在编码，不能重复停止")});
        }

        m_timer.stop();
        const auto now    = m_clock.elapsed();
        const auto frames = m_session->storedFrames();
        // 时长取的是「录了多久」而不是墙钟：暂停那一段没写帧，交出去也要按同一口径，否则达成帧率会被自己算低
        const auto recordedMs = m_session->recordedDurationMs(now);
        auto       sealed     = m_session->finish(now);
        if (!sealed)
        {
            // 封盘失败这一轮就不会有成品：临时帧与中间音频都要收掉，状态也要交回 Idle，否则下一轮开不了
            const auto failure = sealed.error();
            abortRound();
            emit failed(QString::fromUtf8(failure.message.c_str()));
            return std::unexpected(failure);
        }

        // 收尾这一串里只有编码要几秒到几十秒，所以只把那一段搬走：帧序列已经写完、取声进程也已经收尸，
        // 剩下的「编成成品 + 处置中间文件」由 deliverEncoding 在界面线程上接着做
        startEncoding(m_config, m_frameDirectory, frames, recordedMs, finishAudioCapture(recordedMs), m_frameSize);
        return {};
    }

    Base::Expected<void> RecordingService::cancel()
    {
        const auto state = m_session == nullptr ? Core::RecordingState::Idle : m_session->state();
        // 只对「还在要帧」的那三档动手：stop() 之后的那一轮正在后台读帧目录编成品，
        // 这时候删等于把它的输入抽走，用户拿到的将是「编码失败」而不是「我取消了」
        if (state != Core::RecordingState::Countdown && state != Core::RecordingState::Recording && state != Core::RecordingState::Paused)
        {
            return std::unexpected(Base::Error{Base::ErrorCode::InvalidArgument,
                                               state == Core::RecordingState::Idle
                                                       ? GyanisScribe::Base::uiTextUtf8("当前没有正在进行的录屏")
                                                       : GyanisScribe::Base::uiTextUtf8("本轮录制已停止并正在编码：取消仅对正在录制的片段有效；如不需要输出文件，请等待编码完成后再删除。")});
        }

        m_timer.stop();
        // 取声的进程照常收尸、各段与中间 wav 一并删掉：留着一个还在写盘的 ffmpeg，删掉的文件会被它重新造出来
        discardAudioCapture();
        std::error_code ignored;
        std::filesystem::remove_all(m_frameDirectory, ignored);
        m_frameDirectory.clear();
        // 会话先走、去处再走：会话拿着那一份的引用。两者都交回去之后 state() 回到 Idle，
        // 控制条与托盘的读数才不说谎，下一轮也不会被「上一轮还没收尾」拦住
        m_session.reset();
        m_sink.reset();
        Base::Logger::info("录屏已取消：临时帧与中间音频都删掉了，这一轮不出成品");
        emit aborted();
        return {};
    }

    void RecordingService::startEncoding(const Core::RecorderConfig &config, const std::filesystem::path &frameDirectory, const int frames, const qint64 recordedDurationMs,
                                         const std::filesystem::path &audioWav, const QSize &frameSize)
    {
        // 编码线程按值拿住 shared_ptr：服务先析构时那一份仍然有效
        const auto encoder = m_encoder;
        // 参数与目录都按快照带过去：期间用户重新开一轮会覆盖成员那两份，而这一次编码认的是叫它出来的那一轮
        auto future = QtConcurrent::run([encoder, config, frameDirectory, frames, recordedDurationMs, audioWav]
                                        { return encoder->encode(config, frameDirectory, frames, recordedDurationMs, audioWav); });

        // 回接走 QFutureWatcher：它随本对象一起析构，接收者没了连接由 Qt 自己断。
        // 这里原来是 future.then(this, ...)——那条续接在跑到时才检查 context 还在不在，
        // 而 Qt 6.4 检查的方式是 Q_ASSERT(context)：服务先析构、线程池后跑到这一步，容器 Debug 档当场把进程弄没
        // （实测：录制停止后立刻销毁服务，日志停在 "[ OK ]" 之后接一句 ASSERT: "context" qfuture_impl.h:596）
        auto *watcher = new QFutureWatcher<EncodeOutcome>(this);
        QObject::connect(watcher, &QFutureWatcher<EncodeOutcome>::finished, this,
                         [this, watcher, frameDirectory, audioWav, frameSize]
                         {
                             const auto outcome = takeEncodeOutcome(watcher->future());
                             // 先从账上摘掉再收尾：这一份的活已经干完，析构不应再等它或重复清理它的输入
                             std::erase_if(m_runningEncodes, [watcher](const RunningEncode &running) { return running.watcher == watcher; });
                             watcher->deleteLater();
                             deliverEncoding(outcome, frameDirectory, audioWav, frameSize);
                         });
        watcher->setFuture(future);
        // 还没回接到界面线程的都留在账上（包括已跑完但 finished 仍排队的那几份）
        m_runningEncodes.push_back(RunningEncode{future, watcher, frameDirectory, audioWav});
    }

    void RecordingService::deliverEncoding(const EncodeOutcome &outcome, const std::filesystem::path &frameDirectory, const std::filesystem::path &audioWav, const QSize &frameSize)
    {
        if (!outcome)
        {
            // 保留临时帧：这已经是录完的内容，删掉就等于让用户白录一次
            Base::Logger::warning(std::format("录屏编码失败，临时帧保留在 {} 以便重编码", Base::Paths::toDisplayText(frameDirectory).toStdString()));
            emit failed(QString::fromUtf8(outcome.error().message.c_str()));
            return;
        }

        // 成品已含音轨，中间 wav 与帧目录都按原规则清，失败时两者都留着好重编码
        removeEncodeInputs(frameDirectory, audioWav);
        emit finished(Base::Paths::toDisplayText(*outcome), frameSize);
    }

    Core::RecordingState RecordingService::state() const noexcept
    {
        return m_session == nullptr ? Core::RecordingState::Idle : m_session->state();
    }

    int RecordingService::recordedSeconds() const
    {
        if (m_session == nullptr)
        {
            return 0;
        }
        return static_cast<int>(m_session->recordedDurationMs(m_clock.elapsed()) / 1000);
    }

    Base::Expected<Base::CapturedImage> RecordingService::grabFrame()
    {
        if (m_config.mode == Core::RecordMode::Window)
        {
            auto grabbed = m_source.grabWindow(m_config.windowHandle);
            if (!grabbed)
            {
                return std::unexpected(grabbed.error());
            }

            if (m_config.cursorHighlight)
            {
                // 每帧现问一次：窗口会被拖走，缓存上一帧的位置就是把圈画到它已经不在的那个地方
                const auto windows = m_integration.screenWindows();
                const auto origin  = windows ? windowFrameOrigin(*windows, m_config.windowHandle) : std::optional<QPoint>{};
                if (origin)
                {
                    overlayCursorHighlight(*grabbed, *origin);
                } else if (!m_cursorHighlightWarned)
                {
                    m_cursorHighlightWarned = true;
                    Base::Logger::warning("窗口录屏圈不出光标：平台这一帧没给得出那扇窗的客户区位置（窗口没在清单里、或本平台不枚举窗口）。请改用整屏或选区录屏");
                }
            }
            return grabbed;
        }

        auto grabbed = m_source.grabScreen(m_config.screenName);
        if (!grabbed)
        {
            return std::unexpected(grabbed.error());
        }

        if (m_config.mode == Core::RecordMode::FullScreen)
        {
            // 认不出这块屏就跳过画圈：把圈画到别的位置比不画更误导人
            if (const auto origin = screenGlobalOrigin(grabbed->screenName); origin)
            {
                overlayCursorHighlight(*grabbed, *origin);
            }
            return grabbed;
        }

        // 选区模式在整屏帧上裁：抓屏接口只给整屏与窗口两种，逐区抓屏要等平台上的 WGC 接入才有
        auto cropped = Core::cropToLogicalRect(*grabbed, m_config.region);
        if (cropped)
        {
            // 裁出来的这一帧离全局原点的距离 = 屏的原点 + 选区在屏内的位置，两段都要算进去
            if (const auto origin = screenGlobalOrigin(grabbed->screenName); origin)
            {
                overlayCursorHighlight(*cropped, *origin + m_config.region.topLeft());
            }
        }
        return cropped;
    }

    void RecordingService::overlayCursorHighlight(Base::CapturedImage &frame, const QPoint &frameGlobalOriginLogical)
    {
        if (!m_config.cursorHighlight)
        {
            return;
        }

        const auto painted = Core::paintCursorHighlight(frame.image, cursorGlobalPosition(), frameGlobalOriginLogical, frame.devicePixelRatio);
        if (!painted && !m_cursorHighlightWarned)
        {
            m_cursorHighlightWarned = true;
            Base::Logger::warning(std::format("光标高亮没画出来：{}", painted.error().message));
        }
    }

    QPoint RecordingService::cursorGlobalPosition() const
    {
        return QCursor::pos();
    }

    void RecordingService::onTick()
    {
        if (m_session == nullptr)
        {
            m_timer.stop();
            return;
        }

        const auto stateBefore = m_session->state();
        const auto now         = m_clock.elapsed();
        QImage frame;
        // 倒计时与暂停期间不取屏：没有帧要写，取回来的像素只会扔掉
        if (m_session->needsFrame(now))
        {
            const auto grabbed = grabFrame();
            if (!grabbed)
            {
                // 抓不到帧通常是屏幕没了：这种情况直接收，别录一份一直空转的成品
                const auto reason = grabbed.error().message;
                Base::Logger::error(std::format("录屏抓帧失败，这一轮中止：{}", reason));
                abortRound();
                emit failed(QString::fromUtf8(reason.c_str()));
                return;
            }
            frame = grabbed->image;
        }

        const auto tick = m_session->tick(now, frame);
        // 倒计时结束这一跳画面才开始落帧，取声也只在此时才起：倒计时里进程与声卡都不该被占用
        if (stateBefore == Core::RecordingState::Countdown && tick.state == Core::RecordingState::Recording && m_audioRequested)
        {
            if (const auto audio = startAudioCapture(); !audio)
            {
                const auto reason = audio.error().message;
                abortRound();
                emit failed(QString::fromUtf8(reason.c_str()));
                return;
            }
        }
        if (tick.countdownRemainingSeconds > 0)
        {
            emit countdownChanged(tick.countdownRemainingSeconds);
        }
        if (tick.frameStored)
        {
            // 第一张落下的帧定下这一轮成品的尺寸：三种模式各自裁到哪儿只有真落下来的像素说得准，
            // 从配置里的录屏区反推会在整屏与窗口两种模式上推出 0×0
            if (m_frameSize.isEmpty())
            {
                m_frameSize = frame.size();
            }
            emit frameStored(m_session->storedFrames() - 1);
        }
        if (tick.state == Core::RecordingState::Failed)
        {
            // 会话判了失败：写盘那一路已经停了，帧目录与取声进程也要跟着收掉，状态交回 Idle
            const auto reason = m_session->failure().message;
            abortRound();
            emit failed(QString::fromUtf8(reason.c_str()));
            return;
        }
        if (tick.durationReached)
        {
            // 触到上限自动收尾：用户可能根本没看着屏幕，继续录只是把磁盘写满
            m_timer.stop();
            if (const auto stopped = stop(); !stopped)
            {
                // stop() 自己已经发过 failed，这里不再补第二条
                return;
            }
            emit autoStopStarted();
        }
    }

    void RecordingService::abortRound()
    {
        m_timer.stop();
        // 取声进程先收尸、各段与中间 wav 一并删掉：留着一个还在写盘的 ffmpeg，刚删掉的 wav 会被它重新造出来
        discardAudioCapture();

        std::error_code frameError;
        std::filesystem::remove_all(m_frameDirectory, frameError);
        if (frameError)
        {
            Base::Logger::warning(std::format("中止录屏时临时帧目录没清干净：{}（{}）", Base::Paths::toDisplayText(m_frameDirectory).toStdString(), frameError.message()));
        }
        m_frameDirectory.clear();
        m_frameSize = {};
        // 会话先走、去处再走：会话拿着那一份的引用。两者都交回去之后 state() 回到 Idle，
        // 控制条与托盘的读数才不会停在录制中，下一轮也不会被「上一轮还没收尾」拦住
        m_session.reset();
        m_sink.reset();
        Base::Logger::info("录屏这一轮已中止：临时帧与中间音频都删掉了，这一轮不出成品");
    }

    Base::Expected<void> RecordingService::startAudioCapture()
    {
        if (!m_audioRequested)
        {
            return {};
        }

        const auto program = m_locateAudioProgram ? m_locateAudioProgram() : locateFfmpeg();
        if (!program)
        {
            return std::unexpected(program.error());
        }

        // 每段各写一份 wav：暂停时把当前段收尾，恢复后再起下一段，导出时按段起点合并
        const auto segmentWav = m_frameDirectory / std::format("audio_{}.wav", m_audioSegmentCount);
        const auto arguments  = m_buildAudioArguments ? m_buildAudioArguments(m_config, segmentWav)
                                                       : audioCaptureArguments(m_config.microphoneDevice, m_config.systemSoundDevice, segmentWav);
        if (!arguments)
        {
            return std::unexpected(arguments.error());
        }

        auto process = std::make_unique<QProcess>();
        process->setProcessChannelMode(QProcess::MergedChannels);
        process->start(*program, *arguments);
        if (!process->waitForStarted(kAudioStartTimeoutMs))
        {
            return std::unexpected(Base::Error{
                    Base::ErrorCode::DependencyMissing,
                    GyanisScribe::Base::uiTextUtf8("音频采集进程无法启动。设备可能正被其他程序占用；请关闭占用程序后重试，或在设置中关闭音频采集。"),
            });
        }
        m_audioSegmentWav      = segmentWav;
        // 段起点取录制虚拟时间（不含倒计时与暂停）：暂停被折叠成零长度后，恢复的这一段正好接在暂停前那一格
        m_audioSegmentOffsetMs = m_session != nullptr ? std::max<qint64>(0, m_session->recordedDurationMs(m_clock.elapsed())) : 0;
        ++m_audioSegmentCount;
        m_audio                = std::move(process);
        m_audioOutcome = AudioCaptureOutcome::Captured;
        Base::Logger::info(std::format("录屏开始取声：麦克风 {}，系统声音 {}", m_config.microphoneDevice.isEmpty() ? "未选" : m_config.microphoneDevice.toStdString(),
                                       m_config.systemSoundDevice.isEmpty() ? "未选" : m_config.systemSoundDevice.toStdString()));
        return {};
    }

    void RecordingService::stopAudioSegment()
    {
        if (m_audio == nullptr)
        {
            return;
        }

        // 一个 q 走 stdin 就是 ffmpeg 自己的「收尾退出」：它会正常关掉 wav 的长度头，强杀留下的文件读不出时长
        bool timedOut = false;
        if (m_audio->state() != QProcess::NotRunning)
        {
            m_audio->write(ffmpegStopCommand());
            m_audio->waitForBytesWritten(1000);
            if (!m_audio->waitForFinished(kAudioStopTimeoutMs))
            {
                m_audio->kill();
                m_audio->waitForFinished(1000);
                timedOut = true;
            }
        }

        // 退出码与退出状态都要看：假程序/坏设备可能在写上几十 KB 之后非零退掉，那种残余 wav 不是声音
        const auto exitStatus = m_audio->exitStatus();
        const auto exitCode   = m_audio->exitCode();
        std::error_code sizeError;
        const auto      bytes         = std::filesystem::file_size(m_audioSegmentWav, sizeError);
        const auto      hasSamples    = !sizeError && bytes > kWavHeaderBytes;
        const auto      exitedCleanly = !timedOut && exitStatus == QProcess::NormalExit && exitCode == 0;
        const auto      segmentWav    = m_audioSegmentWav;
        m_audio.reset();
        m_audioSegmentWav.clear();
        if (!exitedCleanly || !hasSamples)
        {
            Base::Logger::warning(std::format("取声这一段没成功（退出码 {}，{}，{}）：成品按无声交回", exitCode,
                                               timedOut ? "收尾超时被强制结束" : (exitStatus == QProcess::NormalExit ? "正常退出" : "异常终止"),
                                               sizeError ? std::string{"wav 不存在"} : std::format("{} 字节", bytes)));
            m_audioOutcome = AudioCaptureOutcome::Failed;
            std::error_code ignored;
            if (!segmentWav.empty())
            {
                std::filesystem::remove(segmentWav, ignored);
            }
            return;
        }
        m_audioSegments.push_back(Core::AudioSegment{segmentWav, m_audioSegmentOffsetMs});
    }

    std::filesystem::path RecordingService::finishAudioCapture(const qint64 recordedDurationMs)
    {
        stopAudioSegment();
        if (!m_audioRequested)
        {
            return {};
        }
        // 任何一段失败就整轮按无声交回：只并成功的那几段会让人以为没丢声，起点也说不清
        if (m_audioOutcome == AudioCaptureOutcome::Failed || recordedDurationMs <= 0 || m_audioSegments.empty())
        {
            if (recordedDurationMs <= 0 || m_audioSegments.empty())
            {
                Base::Logger::warning("没有可交的取声段：成品按无声交回");
            }
            m_audioOutcome = AudioCaptureOutcome::Failed;
            removeAudioSegments();
            return {};
        }

        // 合并成与录制虚拟时间等长的一条 wav：段间空档补静音、段尾按下一段起点/总长裁齐，
        // 视频那一半按同样的 recordedDurationMs 铺帧率，暂停折叠后音画仍对齐
        const auto alignedWav = m_frameDirectory / "audio.wav";
        if (const auto merged = Core::writeAlignedAudio(m_audioSegments, recordedDurationMs, alignedWav); !merged)
        {
            Base::Logger::warning(std::format("取声对齐合并失败：{}。成品按无声交回", merged.error().message));
            m_audioOutcome = AudioCaptureOutcome::Failed;
            removeAudioSegments();
            std::error_code ignored;
            std::filesystem::remove(alignedWav, ignored);
            return {};
        }
        removeAudioSegments();
        m_audioWav     = alignedWav;
        m_audioOutcome = AudioCaptureOutcome::Captured;
        return m_audioWav;
    }

    void RecordingService::discardAudioCapture()
    {
        if (m_audio != nullptr)
        {
            if (m_audio->state() != QProcess::NotRunning)
            {
                m_audio->kill();
                m_audio->waitForFinished(1000);
            }
            m_audio.reset();
        }
        std::error_code ignored;
        if (!m_audioSegmentWav.empty())
        {
            std::filesystem::remove(m_audioSegmentWav, ignored);
        }
        m_audioSegmentWav.clear();
        removeAudioSegments();
        if (!m_audioWav.empty())
        {
            std::filesystem::remove(m_audioWav, ignored);
        }
        m_audioWav.clear();
        m_audioSegmentCount    = 0;
        m_audioSegmentOffsetMs = 0;
        m_audioRequested       = false;
        m_audioOutcome         = AudioCaptureOutcome::NotRequested;
    }

    void RecordingService::removeAudioSegments()
    {
        for (const auto &segment: m_audioSegments)
        {
            std::error_code ignored;
            std::filesystem::remove(segment.wavFile, ignored);
        }
        m_audioSegments.clear();
    }

    AudioCaptureOutcome RecordingService::audioOutcome() const noexcept
    {
        return m_audioOutcome;
    }

    bool RecordingService::isEncoding() const
    {
        // 回接还排着的也算忙：编码可能已经返回，但 watcher 的 finished 还在事件队列里，
        // 这时 state() 已到 Done，只按「还有没跑完的编码」判会让界面以为能开新一轮，
        // 而旧的那次回接随后会收掉新控制条，并把取声结果读成新一轮的
        // 每份编码连同排队中的成品回接只记一笔：回调收尾前都算忙，跑完但回调未到也不能提前开下一轮
        return !m_runningEncodes.empty();
    }

} // namespace GyanisScribe::Plugins
