// RecordingService 的直测。抓屏与真编码留给桌面会话，这里钉的是这一层自己的几个决定：
// 哪种输出该跳过取声（音频档位）、stop() 之后编码是不是真的不在界面线程上等（线程交接）、
// 临时帧的处置（编码失败留着好重编码，取消则整棵删掉且一次编码都不叫）、
// 暂停之后还抓不抓整屏、排帧间隔是不是理论节拍，以及析构等编码的预算。
// 假编码器把 encode() 停在门闩上，「调用已返回而活还没干完」因此成了可断言的事。

#include "Core/Capture/IScreenCaptureSource.h"
#include "Base/Paths.h"
#include "Platform/IPlatformIntegration.h"
#include "Base/Types.h"
#include "Plugins/Recording/FfmpegCommand.h"
#include "Plugins/Recording/FfmpegRecordingEncoder.h"
#include "Core/Record/RecorderConfig.h"
#include "Plugins/Recording/RecordingService.h"

#include <QApplication>
#include <QColor>
#include <QPoint>
#include <QRect>
#include <QEventLoop>
#include <QFileInfo>
#include <QImage>
#include <QStringList>
#include <QSize>
#include <QString>
#include <QStandardPaths>
#include <QThreadPool>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <semaphore>
#include <string>
#include <algorithm>
#include <ranges>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

using GyanisScribe::Base::CapturedImage;
using GyanisScribe::Base::Error;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Base::Expected;
using GyanisScribe::Core::IRecordingEncoder;
using GyanisScribe::Core::IScreenCaptureSource;
using GyanisScribe::Core::OutputFormat;
using GyanisScribe::Core::RecorderConfig;
using GyanisScribe::Core::RecordingState;
using GyanisScribe::Core::RecordMode;
using GyanisScribe::Plugins::AudioCaptureOutcome;
using GyanisScribe::Plugins::locateFfmpeg;
using GyanisScribe::Plugins::RecordingService;

namespace
{
    // argv 的缓冲要活过应用对象的整个生命期，所以放在文件作用域
    char  applicationArgument[]  = "TestRecordingService";
    char *applicationArguments[] = {applicationArgument, nullptr};

    std::unique_ptr<QApplication> application;

    /// 用例放开门闩之前，假编码器最多停这么久：同步实现也能在有限时间内把控制权交回用例
    constexpr std::chrono::milliseconds kGatePatience{2000};

    /// 等条件成立的上限：这一档只是「卡住了要能在有限时间内报出来」的兜底，不是快慢判据。
    /// 线程池的排班由这台机器上当时刻多忙决定，把预算掐在 2 秒会把「机器正忙」写成用例失败
    /// （实测：并行跑别的构建时，一次编码在 2 秒内没被排上，断言就红了）
    constexpr std::chrono::milliseconds kWaitPatience{10000};

    /// 攒帧的最低条数：一帧太少不足以区分「落下过帧」与「刚好赶上一次跳表」，三帧够 stop() 收尾有内容可编
    constexpr int kMinimumFrames = 3;

    /**
     * @brief 按进程分开的临时目录名
     * @param stem 这一组用例的名字前缀
     * @return temp 下带进程号后缀的一条路径
     * @details ctest -j 把每条用例当独立进程起，同一台机器上两棵检出树并行时，固定名字会让
     *          一边把另一边正在用的那份目录删掉（实测：本用例的「先确认目录不存在」在三个进程
     *          同跑时翻红）。名字唯一之后不需要跨进程锁。
     */
    [[nodiscard]] std::filesystem::path processScratchRoot(const std::string_view stem)
    {
        return std::filesystem::temp_directory_path() / (std::string{stem} + '-' + std::to_string(static_cast<long long>(QCoreApplication::applicationPid())));
    }

    /// 底色取中性灰：高亮圈是蓝系主色，只有它会让蓝色分量压过红色
    const QColor kFrameBackground{32, 32, 32};

    /**
     * @brief 读回帧目录里第一份文件的像素
     * @return 读回来的图；一份都没有时返回空图
     * @details 落盘的帧就是「这一帧用户会看到什么」的唯一凭据，光标高亮的判据只能落在它上面。
     */
    [[nodiscard]] QImage readFirstFrame()
    {
        const auto      root = GyanisScribe::Base::Paths::cacheDirectory() / "Recording";
        std::error_code ignored;
        if (!std::filesystem::exists(root, ignored))
        {
            return {};
        }

        std::vector<std::filesystem::path> files;
        for (const auto &directory: std::filesystem::directory_iterator{root})
        {
            if (!directory.is_directory())
            {
                continue;
            }
            for (const auto &entry: std::filesystem::directory_iterator{directory.path()})
            {
                if (entry.is_regular_file())
                {
                    files.push_back(entry.path());
                }
            }
        }
        std::ranges::sort(files);
        if (files.empty())
        {
            return {};
        }
        return QImage{QString::fromStdWString(files.front().wstring())};
    }

    /// 改动像素的统计：个数与质心。质心就是「圈心落在第几格」的读数，环形对称因此抗抗锯齿的毛边
    struct PaintedArea
    {
        int    count        = 0;     ///< 与底色不同的像素个数
        double centroidX    = 0.0;   ///< 横向质心，物理像素
        double centroidY    = 0.0;   ///< 纵向质心，物理像素
        bool   hasAccentHue = false; ///< 是否出现「蓝压过红」的一格，即主色那一圈
    };

    /// 扫一遍帧，把与底色不同的像素计进 PaintedArea
    [[nodiscard]] PaintedArea scanFrame(const QImage &image)
    {
        PaintedArea stats;
        double      sumX = 0.0;
        double      sumY = 0.0;
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                const QRgb pixel = image.pixel(x, y);
                if (qRed(pixel) == kFrameBackground.red() && qGreen(pixel) == kFrameBackground.green() && qBlue(pixel) == kFrameBackground.blue())
                {
                    continue;
                }
                ++stats.count;
                sumX += x;
                sumY += y;
                if (qBlue(pixel) > qRed(pixel) && qBlue(pixel) > qGreen(pixel))
                {
                    stats.hasAccentHue = true;
                }
            }
        }
        if (stats.count > 0)
        {
            stats.centroidX = sumX / static_cast<double>(stats.count);
            stats.centroidY = sumY / static_cast<double>(stats.count);
        }
        return stats;
    }

    /**
     * @brief 只演「屏上有这几扇窗」的替身
     * @details 替身纪律与热键那一份相同：能力位的 windowEnumeration 与 screenWindows() 的交回必须同解，
     *          否则「说不行却递出一个句柄」这种自相矛盾的形状会在用例里被当成正常输入。
     */
    class StubPlatformIntegration final : public GyanisScribe::Platform::IPlatformIntegration
    {
    public:
        /**
         * @brief 建替身
         * @param windows 要交出去的窗口清单
         * @param enumerates true 表示能力表里 windowEnumeration 置位；为假时一律回绝
         */
        explicit StubPlatformIntegration(std::vector<GyanisScribe::Platform::ScreenWindow> windows = {}, const bool enumerates = true) :
            m_windows(std::move(windows)), m_enumerates(enumerates)
        {
        }

        [[nodiscard]] GyanisScribe::Platform::PlatformCapabilities capabilities() const noexcept override
        {
            GyanisScribe::Platform::PlatformCapabilities table;
            table.windowEnumeration = m_enumerates;
            return table;
        }

        [[nodiscard]] QString displayName() const override
        {
            return QStringLiteral("窗口清单替身");
        }

        [[nodiscard]] std::unique_ptr<GyanisScribe::Platform::IHotkeyBackend> createHotkeyBackend() override
        {
            return nullptr;
        }

        [[nodiscard]] Expected<GyanisScribe::Platform::ForegroundWindow> foregroundWindow() const override
        {
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "替身不演取前台窗口这一项"});
        }

        [[nodiscard]] Expected<bool> autostartEnabled() const override
        {
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "替身不演开机启动这一项"});
        }

        [[nodiscard]] Expected<void> setAutostart(const bool enabled) override
        {
            static_cast<void>(enabled);

            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "替身不演开机启动这一项"});
        }

        [[nodiscard]] Expected<std::vector<GyanisScribe::Platform::ScreenWindow>> screenWindows() const override
        {
            if (!m_enumerates)
            {
                return std::unexpected(Error{ErrorCode::PlatformUnsupported, "本平台列不出窗口"});
            }
            return m_windows;
        }

        /// @brief 界面元素链：这份替身不演这一项
        /// @param globalLogicalPoint 不使用
        /// @param excludeWindowHandles 不使用
        /// @return PlatformUnsupported
        /// @note 与 capabilities() 里 uiElements 保持为假同解
        [[nodiscard]] Expected<std::vector<QRect>> elementChainAtPoint(const QPoint &globalLogicalPoint, const std::vector<quintptr> &excludeWindowHandles) const override
        {
            static_cast<void>(globalLogicalPoint);
            static_cast<void>(excludeWindowHandles);

            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "替身不演界面元素这一项"});
        }

    private:
        std::vector<GyanisScribe::Platform::ScreenWindow> m_windows;           ///< 摆好的那份清单
        bool                                              m_enumerates = true; ///< 能力位与交回内容要同解
    };

    /**
     * @brief 给一张 80×60 纯色帧的来源
     * @details 高亮圈半径 16，原来那张 8×8 放不下整个圈，判据就没法落在像素位置上。
     */
    class BlankFrameSource final : public IScreenCaptureSource
    {
    public:
        [[nodiscard]] Expected<CapturedImage> grabScreen(const QString &screenName) const override
        {
            return frame(screenName);
        }

        [[nodiscard]] Expected<CapturedImage> grabWindow(const quintptr) const override
        {
            return frame(QStringLiteral("screen0"));
        }

    private:
        [[nodiscard]] static CapturedImage frame(const QString &screenName)
        {
            QImage image{QSize{80, 60}, QImage::Format_ARGB32_Premultiplied};
            image.fill(kFrameBackground);
            return CapturedImage{image, QSize{80, 60}, 1.0, screenName};
        }
    };

    /**
     * @brief 把光标钉在已知点上的服务
     * @details 真实鼠标随时会动，「圈该落在帧里的第几格」这条判据因此需要一个不会动的光标。
     */
    class FixedCursorRecordingService final : public RecordingService
    {
    public:
        FixedCursorRecordingService(IScreenCaptureSource &source, std::shared_ptr<IRecordingEncoder> encoder, GyanisScribe::Platform::IPlatformIntegration &integration,
                                    const QPoint &cursor) : RecordingService(source, std::move(encoder), integration), m_cursor(cursor)
        {
        }

    protected:
        [[nodiscard]] QPoint cursorGlobalPosition() const override
        {
            return m_cursor;
        }

    private:
        QPoint m_cursor; ///< 钉住的光标全局逻辑位置
    };

    /// 不真抓屏的来源：只给一张纯色帧，够会话落盘
    class StubCaptureSource final : public IScreenCaptureSource
    {
    public:
        [[nodiscard]] Expected<CapturedImage> grabScreen(const QString &screenName) const override
        {
            return CapturedImage{QImage{QSize{8, 8}, QImage::Format_ARGB32_Premultiplied}, QSize{8, 8}, 1.0, screenName};
        }

        [[nodiscard]] Expected<CapturedImage> grabWindow(const quintptr) const override
        {
            return CapturedImage{QImage{QSize{8, 8}, QImage::Format_ARGB32_Premultiplied}, QSize{8, 8}, 1.0, QStringLiteral("screen0")};
        }
    };

    /**
     * @brief 数得清被抓了几次屏的来源
     * @details 暂停那条判据是「来源的调用数不再增长」而不是「帧没落」：会话在暂停档本来就不收帧，
     *          但整屏抓取与叠高亮仍然每次照做，用户按下暂停要停的正是这一段。
     */
    class CountingCaptureSource final : public IScreenCaptureSource
    {
    public:
        [[nodiscard]] Expected<CapturedImage> grabScreen(const QString &screenName) const override
        {
            m_grabs.fetch_add(1, std::memory_order_relaxed);
            return CapturedImage{QImage{QSize{8, 8}, QImage::Format_ARGB32_Premultiplied}, QSize{8, 8}, 1.0, screenName};
        }

        [[nodiscard]] Expected<CapturedImage> grabWindow(const quintptr) const override
        {
            m_grabs.fetch_add(1, std::memory_order_relaxed);
            return CapturedImage{QImage{QSize{8, 8}, QImage::Format_ARGB32_Premultiplied}, QSize{8, 8}, 1.0, QStringLiteral("screen0")};
        }

        /// 已经抓了几次屏
        [[nodiscard]] int grabCount() const
        {
            return m_grabs.load(std::memory_order_relaxed);
        }

    private:
        mutable std::atomic<int> m_grabs{0}; ///< 抓屏调用次数
    };

    /// 中途坏掉的抓屏来源：前几帧照常给，之后按选定的方式失败
    enum class GrabFailureMode
    {
        Error,     ///< 抓屏直接返回错误（屏被拔掉那种）
        NullFrame, ///< 抓屏成功但交回空图，写盘那一层会拒收
    };

    /**
     * @brief 录到一半就坏掉的来源
     * @details 两条失败路径要分开演：抓屏报错走服务自己的收口，空图走会话的写盘失败收口，
     *          两条都该把这一轮完整收掉，而不是留下一个还在写的帧目录。
     */
    class FailingCaptureSource final : public IScreenCaptureSource
    {
    public:
        /**
         * @brief 建来源
         * @param goodGrabs 前几次抓屏照常给帧
         * @param mode 之后按哪种方式失败
         */
        FailingCaptureSource(const int goodGrabs, const GrabFailureMode mode) : m_goodGrabs(goodGrabs), m_mode(mode)
        {
        }

        [[nodiscard]] Expected<CapturedImage> grabScreen(const QString &screenName) const override
        {
            if (m_grabs++ < m_goodGrabs)
            {
                return CapturedImage{QImage{QSize{8, 8}, QImage::Format_ARGB32_Premultiplied}, QSize{8, 8}, 1.0, screenName};
            }
            if (m_mode == GrabFailureMode::Error)
            {
                return std::unexpected(Error{ErrorCode::ScreenUnavailable, "这块屏没了"});
            }
            return CapturedImage{QImage{}, QSize{8, 8}, 1.0, screenName};
        }

        [[nodiscard]] Expected<CapturedImage> grabWindow(const quintptr) const override
        {
            return grabScreen(QStringLiteral("screen0"));
        }

        /// 之后的抓屏重新给帧：用来验一轮中止之后下一轮真的还能接着录
        void heal()
        {
            m_goodGrabs = 1'000'000;
        }

    private:
        int             m_goodGrabs = 0; ///< 前几次照常给帧
        GrabFailureMode m_mode;          ///< 之后怎么坏
        mutable int     m_grabs = 0;     ///< 已经抓了几次
    };

    /// 一次编码调用的现场
    struct EncodeCall
    {
        std::thread::id       thread;                 ///< 编发生在哪条线程
        std::filesystem::path frameDirectory;         ///< 交给它的那一份帧目录（快照，不是服务的成员）
        int                   frameCount         = 0; ///< 交过去的帧数
        qint64                recordedDurationMs = 0; ///< 交过去的这一轮时长，毫秒（成品时长就按它与帧数铺开）
        std::filesystem::path audioWav;               ///< 交过去的那一条对齐后的音轨；没声时为空
    };

    /**
     * @brief 停在门闩上的假编码器
     * @details 观测点只有原子量与加锁快照：测试线程与工作线程各读各的，不靠调度先后。
     */
    class GatedRecordingEncoder final : public IRecordingEncoder
    {
    public:
        [[nodiscard]] Expected<std::filesystem::path> encode(const RecorderConfig &, const std::filesystem::path &frameDirectory, const int frameCount,
                                                             const qint64 recordedDurationMs, const std::filesystem::path &audioWav) override
        {
            {
                const std::lock_guard guard{m_mutex};
                m_calls.push_back(EncodeCall{std::this_thread::get_id(), frameDirectory, frameCount, recordedDurationMs, audioWav});
            }

            const auto released = m_gate.try_acquire_for(kGatePatience);
            m_finished          = true;

            if (!released)
            {
                return std::unexpected(Error{ErrorCode::Busy, "假编码器等门闩等到超时"});
            }
            if (m_failsNext)
            {
                return std::unexpected(Error{ErrorCode::InternalError, "假编码器说编不动"});
            }
            if (m_throwsNext)
            {
                throw std::runtime_error("假编码器故意抛出意外异常");
            }
            return frameDirectory / "product.mp4";
        }

        /// 放开一次门闩，让一次编码走完
        void release()
        {
            m_gate.release();
        }

        /// 让下一次编码走失败那一路
        void failNext()
        {
            m_failsNext = true;
        }

        /// Let the next encode throw from the worker thread instead of returning a failure
        void throwNext()
        {
            m_throwsNext = true;
        }

        /// 已经进来的调用次数
        [[nodiscard]] int callCount() const
        {
            const std::lock_guard guard{m_mutex};
            return static_cast<int>(m_calls.size());
        }

        /// 第 index 次调用的现场
        [[nodiscard]] EncodeCall callAt(const int index) const
        {
            const std::lock_guard guard{m_mutex};
            return m_calls[static_cast<size_t>(index)];
        }

        /// 最近一次 encode() 有没有返回
        [[nodiscard]] bool isFinished() const
        {
            return m_finished;
        }

    private:
        mutable std::mutex         m_mutex;             ///< 保护 m_calls
        std::vector<EncodeCall>    m_calls;             ///< 按调用顺序记下的现场
        std::counting_semaphore<8> m_gate{0};           ///< 门闩：放开一次放行一次编码
        std::atomic<bool>          m_finished{false};   ///< 最近一次编码是否已返回
        bool                       m_failsNext = false; ///< 下一次编码该走失败出口
        bool                       m_throwsNext = false; ///< 下一次编码从工作线程抛意外异常
    };

    /**
     * @brief 有界轮询等条件成立，其间把界面循环转起来
     * @param predicate 要等的条件
     * @return 成立返回 true；到上限仍不成立返回 false（用例据此判红而不是挂住）
     */
    template<typename Predicate>
    bool spinUntil(const Predicate &predicate)
    {
        const auto deadline = std::chrono::steady_clock::now() + kWaitPatience;
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (predicate())
            {
                return true;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        return predicate();
    }

    /**
     * @brief 把界面循环转够一段观察窗口
     * @param milliseconds 要转的毫秒数
     */
    void spinFor(const qint64 milliseconds)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{milliseconds};
        while (std::chrono::steady_clock::now() < deadline)
        {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    }

    /**
     * @brief 转界面循环直到这一轮真的落下几帧
     * @param service 正在录的那一份
     * @return 帧数达标返回 true；到兜底上限仍未达标返回 false
     * @details 判据是「帧到了没有」而不是「转够 1.3 秒没有」：后者把这台机器当刻多忙写成用例失败——
     *          实测三棵构建树并行时节拍定时器在 1.3 秒里一跳没发生，六条用例一起报
     *          「这一轮一帧都没有存下来」，红的是环境不是实现。
     */
    bool spinFramesIn(RecordingService &service)
    {
        int stored = 0;
        // 连接必须在返回前断掉：lambda 抓的是栈上的计数，而发送方（服务）比这个助手活得久，
        // 不断就会让下一次 frameStored 摸到已销毁的引用
        const auto connection = QObject::connect(&service, &RecordingService::frameStored, [&stored](int) { ++stored; });
        const auto enough     = spinUntil([&] { return stored >= kMinimumFrames; });
        QObject::disconnect(connection);
        return enough;
    }

    /**
     * @brief 这一轮落在缓存里的帧目录
     * @return 唯一的子目录路径；一个都没有时返回空路径
     * @details 整组用例按 RESOURCE_LOCK 串行（Recording 那棵树是共用的），因此「恰好一个」这条前提成立。
     */
    [[nodiscard]] std::filesystem::path onlyFrameDirectory()
    {
        const auto root = GyanisScribe::Base::Paths::cacheDirectory() / "Recording";
        // 环里带条件才返回：无条件 return 的循环会让 MSVC 在 Debug 档把循环之后那句当成不可达代码（C4702），
        // 而 /W4 /WX 把那条警告直接变成构建失败
        for (const auto &entry: std::filesystem::directory_iterator{root})
        {
            if (entry.is_directory())
            {
                return entry.path();
            }
        }
        return {};
    }

    /// 目录里有几份文件：取消该把整棵树带走，一帧都不留
    [[nodiscard]] std::size_t countFilesIn(const std::filesystem::path &directory)
    {
        std::error_code ignored;
        if (directory.empty() || !std::filesystem::exists(directory, ignored))
        {
            return 0;
        }
        std::size_t count = 0;
        for (const auto &entry: std::filesystem::directory_iterator{directory})
        {
            count += entry.is_regular_file() ? 1U : 0U;
        }
        return count;
    }

    /**
     * @brief 一份能通过校验的配置
     * @param format 输出格式
     * @param withAudio true 表示把取声那一格填上——没有 ffmpeg 的现场那一轮会直接开不了
     * @return 交给 start() 的参数
     */
    RecorderConfig serviceConfig(const OutputFormat format, const bool withAudio)
    {
        auto config                   = RecorderConfig{};
        config.format                 = format;
        config.screenName             = QStringLiteral("screen0");
        config.frameRate              = 15;
        config.maximumDurationSeconds = 60;
        config.outputDirectory        = std::filesystem::temp_directory_path();
        if (withAudio)
        {
            config.microphoneDevice = QStringLiteral("@device_pnp_mock_mic");
        }
        return config;
    }

    class RecordingServiceFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            int argumentCount = 1;
            // 帧目录挂在「按应用名分开的缓存目录」下面，而应用名默认取自 exe 名：同一台机器上另一棵
            // 检出树跑同一份用例时，两边写进同一个目录，一方的删会撞进另一方正在写的那一层（实测：并行
            // 跑两棵树的 ctest 时，取消之后帧目录还在——服务里的 remove_all 报了sharing violation 又被
            // 吞掉）。按进程号把名字分开，谁也不必等谁；RESOURCE_LOCK 只在一次 ctest 里管用，跨不了进程。
            QCoreApplication::setApplicationName(QStringLiteral("TestRecordingService-%1").arg(QCoreApplication::applicationPid()));
            application = std::make_unique<QApplication>(argumentCount, applicationArguments);
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }

        void TearDown() override
        {
            // 开始一轮就在缓存里建一个带时间戳的帧目录，不等它收尾会一层层攒下来
            std::error_code ignored;
            std::filesystem::remove_all(GyanisScribe::Base::Paths::cacheDirectory() / "Recording", ignored);
        }
    };

    /**
     * @brief 钉住 GIF 那一档不为一声音起进程
     * @details 去掉服务里的格式判断，这条在两种现场都会红：这台机器没有 ffmpeg 时，取声那一步会把整轮录屏拦住；
     *          装了 ffmpeg 的机器上，它会真起一个进程去取一份没人读的声音。
     */
    TEST_F(RecordingServiceFixture, GifWithAudioRequestedStartsWithoutTakingSound)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        const auto started = service.start(serviceConfig(OutputFormat::Gif, true), 0);
        ASSERT_TRUE(static_cast<bool>(started)) << started.error().message;
        EXPECT_EQ(service.audioOutcome(), AudioCaptureOutcome::NotRequested) << "GIF 带不了声音，这一轮不该把取声算成在跑";
    }

    /**
     * @brief 配对的那一条：MP4 选了取声仍然真的要去起 ffmpeg
     * @details 上一那条容易被写成「什么格式都跳过取声」——那种做法会把 MP4 的音轨一起关掉。
     *          这里在没有 ffmpeg 的现场断「起不动就拒绝开始」，跳过用在了对的档位上才算得住。
     *          前置条件要按产品自己那条查找顺序判（程序目录里随包那份 → PATH），
     *          只看 PATH 会漏掉「可执行体旁边就躺着一份」这种现场——随包分发之后那是常态。
     */
    TEST_F(RecordingServiceFixture, Mp4WithAudioRequestedStillWantsFfmpeg)
    {
        if (locateFfmpeg())
        {
            GTEST_SKIP() << "这份现场找得到 ffmpeg，这一条要的是「没有它」的那一种情况";
        }

        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        const auto started = service.start(serviceConfig(OutputFormat::Mp4, true), 0);
        ASSERT_FALSE(static_cast<bool>(started)) << "MP4 也要跳过取声了：音轨这一档整个没了";
        EXPECT_NE(started.error().message.find("ffmpeg"), std::string::npos) << started.error().message;
    }

    /**
     * @brief 钉住「stop 返回时编码还在跑」
     * @details 这是这次改动的全部理由：编码要几秒到几十秒，同步等就是把界面停在那儿。
     */
    TEST_F(RecordingServiceFixture, StopReturnsWhileTheEncodeIsStillRunning)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";
        EXPECT_FALSE(service.isEncoding()) << "还没按停止就说后台在编码";

        QString         finishedPath;
        QSize           finishedSize;
        std::thread::id deliveryThread;
        QObject::connect(&service, &RecordingService::finished,
                         [&finishedPath, &finishedSize, &deliveryThread](const QString &path, const QSize &frameSize)
                         {
                             finishedPath   = path;
                             finishedSize   = frameSize;
                             deliveryThread = std::this_thread::get_id();
                         });

        const auto stopped = service.stop();
        ASSERT_TRUE(static_cast<bool>(stopped)) << stopped.error().message;
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; })) << "stop 之后一次编码都没开始";
        EXPECT_TRUE(service.isEncoding()) << "编码还堵在门闩上，isEncoding 却说没有：界面会以为可以立刻开下一轮";
        EXPECT_FALSE(encoder->isFinished()) << "stop() 返回时编码已经跑完：它还堵在界面线程上";
        EXPECT_NE(encoder->callAt(0).thread, std::this_thread::get_id()) << "encode() 跑在界面线程上";
        EXPECT_GT(encoder->callAt(0).frameCount, 0) << "交给编码的帧数是 0，说明这一轮根本没落帧";
        EXPECT_TRUE(finishedPath.isEmpty()) << "成品信号在编码跑完之前就发了";

        encoder->release();
        ASSERT_TRUE(spinUntil([&] { return !finishedPath.isEmpty(); })) << "放开门闩之后成品一直没送回来";
        EXPECT_TRUE(finishedPath.contains(QStringLiteral("product.mp4"))) << finishedPath.toStdString();
        // 尺寸随这一轮一起交回来：假来源每帧 8×8，成品读数就得是它，而不是从配置里的录屏区反推的那份。
        // 这里用 QSize(8, 8) 而不是 QSize{8, 8}：花括号不替宏挡逗号，EXPECT_EQ 会被拆成三个实参
        EXPECT_EQ(finishedSize, QSize(8, 8)) << "成品没带上这一轮实际落帧的尺寸，整屏与窗口两种模式会把它记成 0×0";
        EXPECT_EQ(deliveryThread, std::this_thread::get_id()) << "成品不在界面线程上送，处置目录与发信号就都落在别的线程上了";
        EXPECT_FALSE(service.isEncoding()) << "成品已经交回，isEncoding 还说在编：下一轮会被无谓挡住";
    }

    /**
     * @brief 钉住暂停之后不再按帧率抓整屏
     * @details 会话在暂停档不乱写帧，但定时器还在跳就会继续抓整屏、叠高亮：用户按下暂停要停的正是这一段。
     *          这里数来源的调用次数而不是数写下的帧，后者在暂停档本来就该是零。
     */
    TEST_F(RecordingServiceFixture, PauseStopsGrabbingFrames)
    {
        CountingCaptureSource   source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";

        service.pause();
        EXPECT_EQ(service.state(), RecordingState::Paused);
        // 暂停前已经排进事件队列的那一跳还会抓一次；先把它放掉再清点，否则那一次会把判据打红
        spinFor(100);
        const auto grabsWhilePaused = source.grabCount();
        spinFor(200);
        EXPECT_EQ(source.grabCount(), grabsWhilePaused) << "暂停了还在按帧率抓整屏";

        service.resume();
        ASSERT_TRUE(spinUntil([&] { return service.state() == RecordingState::Recording; })) << "恢复没有生效";
        ASSERT_TRUE(spinFramesIn(service)) << "恢复之后节拍没接着落帧";
    }

    /**
     * @brief 钉住倒计时里按暂停是空操作：表不能停，倒计时得自己走完
     * @details 会话在 Countdown 档本来就不收 pause()，服务若照着「按过暂停」把表停了，
     *          这一轮就永远到不了录制档，用户看到的是卡在倒计时上的控制条。
     */
    TEST_F(RecordingServiceFixture, PauseDuringCountdownKeepsTheCountdownRunning)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 1)));
        ASSERT_EQ(service.state(), RecordingState::Countdown);

        service.pause();
        EXPECT_EQ(service.state(), RecordingState::Countdown) << "倒计时里按暂停被当成了真暂停";

        // 表若被停掉，这一段会等到 spinFramesIn 的上限才判红
        ASSERT_TRUE(spinFramesIn(service)) << "倒计时没有走完：暂停把抓帧表停死了";
        EXPECT_EQ(service.state(), RecordingState::Recording);

        ASSERT_TRUE(static_cast<bool>(service.cancel()));
    }

    /// 倒计时无帧可取时不应抓屏；到点的首帧抓一次，进入录制后继续按节拍抓屏
    TEST_F(RecordingServiceFixture, CountdownDoesNotGrabFramesBeforeTheFirstDueFrame)
    {
        CountingCaptureSource   source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        int                     grabAtFirstFrame = 0;
        int                     stored           = 0;
        RecordingService        service{source, encoder, platform};
        const auto              connection = QObject::connect(&service, &RecordingService::frameStored,
                                                              [&](int)
                                                              {
                                                                  if (stored++ == 0)
                                                                  {
                                                                      grabAtFirstFrame = source.grabCount();
                                                                  }
                                                              });

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 1)));
        ASSERT_EQ(service.state(), RecordingState::Countdown);
        EXPECT_EQ(source.grabCount(), 0) << "只开始倒计时，还没到取帧时机";
        ASSERT_TRUE(spinUntil([&] { return stored >= 1; })) << "倒计时结束后首帧没有落下";
        EXPECT_EQ(grabAtFirstFrame, 1) << "倒计时期间取过屏，或首帧前有重复抓取";
        EXPECT_EQ(service.state(), RecordingState::Recording);
        ASSERT_TRUE(spinFramesIn(service)) << "进入录制档后没有继续按节拍落帧";
        EXPECT_GT(source.grabCount(), 1);

        QObject::disconnect(connection);
        ASSERT_TRUE(static_cast<bool>(service.cancel()));
    }

    /**
     * @brief 钉住连按两次暂停、再连按两次恢复之后仍在录制，而且表是转着的
     * @details 第二次 pause 是空操作，第二次 resume 也只该把表重新排一次；两次恢复之后
     *          表若没起来，用户看到的是「已恢复」而画面不再更新。
     */
    TEST_F(RecordingServiceFixture, DoublePauseAndResumeStayInRecordingWithTheTimerRunning)
    {
        CountingCaptureSource   source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";

        service.pause();
        service.pause();
        EXPECT_EQ(service.state(), RecordingState::Paused);

        service.resume();
        service.resume();
        ASSERT_EQ(service.state(), RecordingState::Recording) << "两次恢复之后没回到录制档";

        const auto grabsBefore = source.grabCount();
        spinFor(200);
        EXPECT_GT(source.grabCount(), grabsBefore) << "两次恢复之后抓帧表没转起来：录屏停在恢复那一刻";

        ASSERT_TRUE(static_cast<bool>(service.cancel()));
    }

    /**
     * @brief 钉住排帧间隔就是理论节拍
     * @details 定时器多要 4 毫秒余量会把 60 帧压到五十帧以下（1000/(16+4)）；15/30/60 三档的整数结果同时钉住取整方向。
     */
    TEST(RecordingTimerInterval, MatchesTheTheoreticalFrameRate)
    {
        EXPECT_EQ(GyanisScribe::Plugins::recordingTimerIntervalMs(15), 66);
        EXPECT_EQ(GyanisScribe::Plugins::recordingTimerIntervalMs(30), 33);
        EXPECT_EQ(GyanisScribe::Plugins::recordingTimerIntervalMs(60), 16);
        EXPECT_EQ(GyanisScribe::Plugins::recordingTimerIntervalMs(0), 1000) << "帧率读成 0 时按 1 算，间隔就是 1000";
    }

    /**
     * @brief 钉住「编码已返回、成品还没交回」这一段也算在忙
     * @details stop() 之后回接要等界面线程转起事件循环；这段窗口里 state() 已经到 Done。
     *          如果 isEncoding 只看还没返回的编码，界面就会以为可以开新一轮，
     *          而旧的那次回接随后会收掉新控制条，把取声结果也读成新一轮的。
     */
    TEST_F(RecordingServiceFixture, PendingDeliveryKeepsTheServiceBusy)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";
        ASSERT_TRUE(static_cast<bool>(service.stop()));
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; })) << "stop 之后一次编码都没开始";

        QString product;
        QObject::connect(&service, &RecordingService::finished, [&product](const QString &path, const QSize &) { product = path; });

        encoder->release();
        // 等编码线程真的跑完这一次，但不转界面循环：watcher 的 finished 还排在事件队列里，
        // 停的正是「编码已返回、成品还没交回」那一格；转一次循环这一格就过去了
        ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(static_cast<int>(kWaitPatience.count()))) << "门闩放开之后编码没收尾";
        ASSERT_TRUE(encoder->isFinished()) << "编码线程已经空了，假编码器却说还在跑";
        EXPECT_EQ(service.state(), RecordingState::Done) << "编码都跑完了，状态却没到 Done";
        EXPECT_TRUE(service.isEncoding()) << "编码已返回但成品还在队列里，isEncoding 却说没有：这期间开新一轮会被旧的收尾收掉控制条";

        ASSERT_TRUE(spinUntil([&] { return !product.isEmpty(); })) << "转起界面循环之后成品一直没送回来";
        EXPECT_FALSE(service.isEncoding()) << "成品已经交回，isEncoding 还说在忙：下一轮会被无谓挡住";
    }

    /**
     * @brief 钉住到达最长时长后服务自己收尾并进入 Done
     * @details 定时器那一跳发现到上限就调 stop()，不需要用户按停止。界面靠 Done 与 isEncoding
     *          决定收起控制条、说明正在编码；这里钉住状态与编码确实起步。
     */
    TEST_F(RecordingServiceFixture, DurationCapStopsAndStartsTheEncodeOnItsOwn)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;

        int              autoStopCount = 0;
        int              failedCount   = 0;
        RecordingService service{source, encoder, platform};

        QObject::connect(&service, &RecordingService::autoStopStarted, [&autoStopCount] { ++autoStopCount; });
        QObject::connect(&service, &RecordingService::failed, [&failedCount](const QString &) { ++failedCount; });

        auto config                   = serviceConfig(OutputFormat::Mp4, false);
        config.maximumDurationSeconds = 1;

        QString product;
        QObject::connect(&service, &RecordingService::finished, [&product](const QString &path, const QSize &) { product = path; });

        ASSERT_TRUE(static_cast<bool>(service.start(config, 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";
        ASSERT_TRUE(spinUntil([&] { return service.state() == RecordingState::Done; })) << "到了最长时长还没自己收尾";
        // 自动收尾成功要给界面一个当场可用的说明出口；失败那一路的信号也不该跟着来
        EXPECT_EQ(autoStopCount, 1) << "自动收尾没有发出 autoStopStarted，界面只能等下一次每秒节拍";
        EXPECT_EQ(failedCount, 0) << "自动收尾成功了却报了失败";
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; })) << "自动收尾没有开始编码";
        EXPECT_TRUE(service.isEncoding()) << "自动收尾之后编码没在跑";

        encoder->release();
        ASSERT_TRUE(spinUntil([&] { return !product.isEmpty(); })) << "放开门闩之后成品一直没送回来";
        EXPECT_FALSE(service.isEncoding());
    }

    /**
     * @brief 钉住编码失败那一路：报 failed，且临时帧留着
     * @details 失败时删帧目录等于把用户已经录下的内容抹掉，连换参数重编码的余地都没了。
     */
    TEST_F(RecordingServiceFixture, EncodeFailureKeepsTheFramesAndReports)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        encoder->failNext();
        RecordingService service{source, encoder, platform};

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";

        QString failure;
        QObject::connect(&service, &RecordingService::failed, [&failure](const QString &reason) { failure = reason; });

        ASSERT_TRUE(static_cast<bool>(service.stop()));
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; }));
        const auto frameDirectory = encoder->callAt(0).frameDirectory;
        ASSERT_TRUE(std::filesystem::exists(frameDirectory));

        encoder->release();
        ASSERT_TRUE(spinUntil([&] { return !failure.isEmpty(); })) << "编码失败了却没报出来";
        EXPECT_NE(failure.toStdString().find("编不动"), std::string::npos) << failure.toStdString();
        EXPECT_TRUE(std::filesystem::exists(frameDirectory)) << "编码失败却把临时帧删了，用户连重编码的余地都没有";
    }

    /**
     * @brief 钉住「上一轮还在编码时开下一轮」用的是各自的帧目录
     * @details 成员那份 m_frameDirectory 会被下一轮覆盖，编码与收尾处置必须认快照那一份；
     *          认错了就会拿第二轮的目录去做第一轮该删的事。
     */
    TEST_F(RecordingServiceFixture, SecondRecordingGetsItsOwnFrameDirectoryWhileTheFirstEncodes)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";
        ASSERT_TRUE(static_cast<bool>(service.stop()));
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; }));
        const auto firstDirectory = encoder->callAt(0).frameDirectory;
        EXPECT_TRUE(std::filesystem::exists(firstDirectory)) << "第一轮还在编，它的目录就已经被人删了";

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";
        ASSERT_TRUE(static_cast<bool>(service.stop()));
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 2; })) << "上一轮还在编时开不了新一轮";
        const auto secondDirectory = encoder->callAt(1).frameDirectory;
        EXPECT_NE(firstDirectory, secondDirectory) << "两轮录屏写进了同一个帧目录";

        int finishedCount = 0;
        QObject::connect(&service, &RecordingService::finished, [&finishedCount](const QString &, const QSize &) { ++finishedCount; });

        encoder->release();
        encoder->release();
        ASSERT_TRUE(spinUntil([&] { return finishedCount == 2; })) << "两轮编码没收齐成品";
        EXPECT_FALSE(std::filesystem::exists(firstDirectory)) << "第一轮编完该删的是它自己那一份目录";
        EXPECT_FALSE(std::filesystem::exists(secondDirectory)) << "第二轮编完该删的是它自己那一份目录";
    }

    /**
     * @brief 钉住析构会在预算内等到手上的编码收尾
     * @details 编码器在 50 毫秒后自行返回：析构若不等，它返回时 isFinished 还是假。
     */
    TEST_F(RecordingServiceFixture, DestructionWaitsWithinBudget)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        auto                    service = std::make_unique<RecordingService>(source, encoder, platform, nullptr, 5000);

        ASSERT_TRUE(static_cast<bool>(service->start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(*service)) << "节拍一直没落下帧";
        ASSERT_TRUE(static_cast<bool>(service->stop()));
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; }));
        ASSERT_FALSE(encoder->isFinished()) << "前提没造出来：这次编码在析构之前就返回了";
        const auto encodedDirectory = encoder->callAt(0).frameDirectory;
        ASSERT_TRUE(std::filesystem::exists(encodedDirectory));

        // 50 毫秒后放行：析构要在这段等待里把编码等到收尾，而不是拿到一个还在跑的线程
        std::thread releaser(
                [&encoder]
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds{50});
                    encoder->release();
                });
        service.reset();
        EXPECT_TRUE(encoder->isFinished()) << "析构没等这一次编码收尾";
        EXPECT_FALSE(std::filesystem::exists(encodedDirectory)) << "析构等到了成品，却把已经编完的临时帧留了下来";
        releaser.join();
    }

    /**
     * @brief 钉住编码一直不回时析构也不会无限等
     * @details 预算 100 毫秒；编码堵在门闩上。析构返回之后放行门闩，让工作线程自己收尾，不把线程留到进程退出。
     */
    TEST_F(RecordingServiceFixture, DestructionReturnsAfterTheShutdownBudget)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        auto                    service = std::make_unique<RecordingService>(source, encoder, platform, nullptr, 100);

        ASSERT_TRUE(static_cast<bool>(service->start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(*service)) << "节拍一直没落下帧";
        ASSERT_TRUE(static_cast<bool>(service->stop()));
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; }));
        ASSERT_FALSE(encoder->isFinished()) << "前提没造出来：编码在析构之前就返回了";
        const auto encodedDirectory = encoder->callAt(0).frameDirectory;

        const auto started = std::chrono::steady_clock::now();
        service.reset();
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
        EXPECT_LT(elapsed, std::chrono::milliseconds{1000}) << "析构等了 " << elapsed.count() << " 毫秒：编码挂住时预算没生效";
        EXPECT_TRUE(std::filesystem::exists(encodedDirectory)) << "编码还在读输入，预算到点却把它删了";

        // 放开替身门闩并等它收尾：预算到点后编码线程仍拿着服务交出去的 shared_ptr，不能把它留到进程退出
        encoder->release();
        ASSERT_TRUE(spinUntil([&] { return encoder->isFinished(); })) << "放开门闩之后编码没收尾";
        ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(static_cast<int>(kWaitPatience.count()))) << "编码线程没收尾";
        EXPECT_TRUE(std::filesystem::exists(encodedDirectory)) << "超预算的编码没有被当成仍在使用输入的那一份";
    }

    TEST_F(RecordingServiceFixture, DestructionOfAnActiveRoundRemovesItsUnsubmittedFrames)
    {
        StubCaptureSource       source;
        StubPlatformIntegration platform;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        auto                    service = std::make_unique<RecordingService>(source, encoder, platform);
        ASSERT_TRUE(static_cast<bool>(service->start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(*service));
        const auto directory = onlyFrameDirectory();
        ASSERT_TRUE(std::filesystem::exists(directory));

        service.reset();
        EXPECT_FALSE(std::filesystem::exists(directory)) << "退出时没清掉这一轮还没交给编码的临时帧";
        EXPECT_EQ(encoder->callCount(), 0);
    }

    TEST_F(RecordingServiceFixture, DestructionKeepsFramesWhenTheFinishedEncodeFailed)
    {
        StubCaptureSource       source;
        StubPlatformIntegration platform;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        encoder->failNext();
        auto service = std::make_unique<RecordingService>(source, encoder, platform);
        ASSERT_TRUE(static_cast<bool>(service->start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(*service));
        ASSERT_TRUE(static_cast<bool>(service->stop()));
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; }));
        const auto directory = encoder->callAt(0).frameDirectory;

        // Release on the worker while this thread is blocked in the destructor: the failure is ready,
        // but its queued GUI callback must not run after the watcher has been disconnected.
        std::thread releaser([&encoder] { encoder->release(); });
        service.reset();
        releaser.join();
        ASSERT_TRUE(encoder->isFinished());
        EXPECT_TRUE(std::filesystem::exists(directory)) << "退出时把编码失败的输入删了，用户没机会重编码";
    }

    TEST_F(RecordingServiceFixture, EncoderExceptionBecomesAFailureAndKeepsTheFrames)
    {
        StubCaptureSource       source;
        StubPlatformIntegration platform;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        encoder->throwNext();
        RecordingService service{source, encoder, platform};
        QString          failure;
        QObject::connect(&service, &RecordingService::failed, [&failure](const QString &reason) { failure = reason; });
        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service));
        ASSERT_TRUE(static_cast<bool>(service.stop()));
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; }));
        const auto directory = encoder->callAt(0).frameDirectory;
        encoder->release();
        ASSERT_TRUE(spinUntil([&] { return !failure.isEmpty(); })) << "工作线程抛异常后成品回接没有收成失败";
        EXPECT_NE(failure.toStdString().find("假编码器故意抛出意外异常"), std::string::npos) << failure.toStdString();
        EXPECT_TRUE(std::filesystem::exists(directory)) << "编码异常路径删掉了本来可重试的输入";
        ASSERT_TRUE(spinUntil([&] { return !service.isEncoding(); }));
    }

    /**
     * @brief 钉住服务析构后编码线程仍按值拿着编码器
     * @details 析构预算到点时编码还堵在门闩上；这时用例自己那一份 shared_ptr 也丢掉，
     *          只剩工作线程按值捕获的那一份。它若没被按值拿住，编码线程会摸到已销毁的对象；
     *          拿住了，弱引用就还能锁上，直到编码真的收尾才失效。
     */
    TEST_F(RecordingServiceFixture, WorkerKeepsTheEncoderAliveAfterTheServiceIsGone)
    {
        StubCaptureSource source;
        auto              encoder = std::make_shared<GatedRecordingEncoder>();
        const std::weak_ptr<GatedRecordingEncoder> witness = encoder;
        StubPlatformIntegration                    platform;
        auto                                       service = std::make_unique<RecordingService>(source, encoder, platform, nullptr, 100);

        ASSERT_TRUE(static_cast<bool>(service->start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(*service)) << "节拍一直没落下帧";
        ASSERT_TRUE(static_cast<bool>(service->stop()));
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; }));
        ASSERT_FALSE(encoder->isFinished()) << "前提没造出来：编码在析构之前就返回了";

        service.reset();
        auto *const gate = encoder.get();
        encoder.reset();
        // 用例这一份也丢了：还能锁上就说明工作线程手里确实有一份
        EXPECT_NE(witness.lock(), nullptr) << "服务析构后工作线程没按值拿着编码器";

        gate->release();
        ASSERT_TRUE(spinUntil([&] { return witness.expired(); })) << "编码收尾之后仍有人拿着编码器";
        ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(static_cast<int>(kWaitPatience.count()))) << "编码线程没收尾";
    }

    /**
     * @brief 钉住「取消」既不出成品也不留帧，而且把服务放回能开下一轮的位置
     * @details 取消的理由是「这一段白录了」：把 cancel() 做成 stop() 的别名，这三条都会反过来——
     *          编码照跑、成品照出、下一轮还会被 Busy 拦住。
     */
    TEST_F(RecordingServiceFixture, CancelDropsTheFramesAndNeverAsksTheEncoder)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";
        const auto frameDirectory = onlyFrameDirectory();
        ASSERT_GT(countFilesIn(frameDirectory), 0U) << "这一轮一帧都没落，取消就没有可删的东西";

        int  abortedCount = 0;
        bool gotFinished  = false;
        QObject::connect(&service, &RecordingService::aborted, [&abortedCount] { ++abortedCount; });
        QObject::connect(&service, &RecordingService::finished, [&gotFinished](const QString &, const QSize &) { gotFinished = true; });

        const auto cancelled = service.cancel();
        ASSERT_TRUE(static_cast<bool>(cancelled)) << cancelled.error().message;
        EXPECT_EQ(abortedCount, 1) << "没发 aborted：控制条与托盘会停在「正在录制」那句假话上";
        EXPECT_FALSE(gotFinished) << "取消还送出了成品";
        EXPECT_EQ(encoder->callCount(), 0) << "取消还去叫了编码器：扔掉的一段不该再花一次 CPU";
        EXPECT_FALSE(std::filesystem::exists(frameDirectory)) << "帧目录还留着，取消与停止并保存在磁盘上就没分别了";
        EXPECT_EQ(service.state(), RecordingState::Idle) << "状态没归位，下一轮会被「上一轮还没收尾」拦住";

        EXPECT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0))) << "取消之后开不了新一轮";
    }

    /**
     * @brief 拒绝面：没在录的时候取消要报清楚，也不许发 aborted
     * @details 空操作静默通过的话，用户按下取消而什么都没发生，只会以为「取消过了」。
     */
    TEST_F(RecordingServiceFixture, CancelWithoutAnActiveRoundIsRefused)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        int abortedCount = 0;
        QObject::connect(&service, &RecordingService::aborted, [&abortedCount] { ++abortedCount; });

        const auto cancelled = service.cancel();
        ASSERT_FALSE(static_cast<bool>(cancelled)) << "没在录也报了取消成功";
        EXPECT_NE(cancelled.error().message.find("没有正在进行的录屏"), std::string::npos) << cancelled.error().message;
        EXPECT_EQ(abortedCount, 0) << "拒掉了却还是发了 aborted";
    }

    /**
     * @brief 钉住「stop 之后再取消」被拒，而且不动后台编码正在读的那一份帧
     * @details 取消删的目录正是那一次编码的输入：放进那一档等于把一轮「已经要出成品」的录屏做成编码失败。
     */
    TEST_F(RecordingServiceFixture, CancelAfterStopIsRefusedAndLeavesTheEncodeInputAlone)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";
        ASSERT_TRUE(static_cast<bool>(service.stop()));
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; }));
        const auto frameDirectory = encoder->callAt(0).frameDirectory;
        ASSERT_TRUE(std::filesystem::exists(frameDirectory));

        int abortedCount = 0;
        QObject::connect(&service, &RecordingService::aborted, [&abortedCount] { ++abortedCount; });

        const auto cancelled = service.cancel();
        ASSERT_FALSE(static_cast<bool>(cancelled)) << "取消接了正在编的那一轮：成品会以「编码失败」的面目回来";
        EXPECT_NE(cancelled.error().message.find("已停止并正在编码"), std::string::npos) << cancelled.error().message;
        EXPECT_TRUE(std::filesystem::exists(frameDirectory)) << "目录被取消删掉了，那正是后台编码在读的输入";
        EXPECT_EQ(abortedCount, 0) << "拒了却还是发了 aborted";

        QString product;
        QObject::connect(&service, &RecordingService::finished, [&product](const QString &path) { product = path; });
        encoder->release();
        EXPECT_TRUE(spinUntil([&] { return !product.isEmpty(); })) << "取消被拒之后这一轮该照常出成品";
    }

    /**
     * @brief 钉住「已经收过尾」的第二次 stop() 被拒，不另起第二轮编码
     * @details 第一轮停止后 state() 已是 Done，会话的 finish() 对 Done 返回成功；
     *          不拦的话会在同一帧目录上再起一次编码，两轮互相删对方还在读的输入。
     */
    TEST_F(RecordingServiceFixture, StopAfterStopIsRefusedAndDoesNotStartASecondEncode)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";
        ASSERT_TRUE(static_cast<bool>(service.stop()));
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; }));

        const auto second = service.stop();
        ASSERT_FALSE(static_cast<bool>(second)) << "重复 stop() 被当成成功，又起了一轮编码";
        EXPECT_EQ(second.error().code, ErrorCode::InvalidArgument);
        EXPECT_EQ(encoder->callCount(), 1) << "重复 stop() 后又叫了一次编码器";

        QString product;
        QObject::connect(&service, &RecordingService::finished, [&product](const QString &path) { product = path; });
        encoder->release();
        EXPECT_TRUE(spinUntil([&] { return !product.isEmpty(); })) << "拒绝重复 stop() 后第一轮该照常出成品";
    }

    /**
     * @brief 钉住抓帧失败时把这一轮完整收掉
     * @details 只停定时器的话，取声的 ffmpeg 还在写 wav、临时帧目录留着，state() 停在录制中，
     *          下一轮会被「上一轮还没收尾」拦住。判据落在三处：状态回空闲、帧目录没了、下一轮能开。
     */
    TEST_F(RecordingServiceFixture, GrabFailureAbortsTheWholeRoundSoTheNextOneCanStart)
    {
        FailingCaptureSource    source{6, GrabFailureMode::Error};
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        QString failure;
        QObject::connect(&service, &RecordingService::failed, [&failure](const QString &reason) { failure = reason; });

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";
        const auto frameDirectory = onlyFrameDirectory();
        ASSERT_GT(countFilesIn(frameDirectory), 0U) << "这一轮一帧都没落，清理就没有可删的东西";

        ASSERT_TRUE(spinUntil([&] { return !failure.isEmpty(); })) << "抓帧失败了却没报出来";
        EXPECT_NE(failure.toStdString().find("这块屏没了"), std::string::npos) << failure.toStdString();
        EXPECT_EQ(service.state(), RecordingState::Idle) << "中止之后状态没归位，下一轮会被「上一轮还没收尾」拦住";
        EXPECT_FALSE(std::filesystem::exists(frameDirectory)) << "中止了这一轮却把临时帧留在盘上";
        EXPECT_EQ(encoder->callCount(), 0) << "抓帧失败不该再去叫编码";

        source.heal();
        const auto restarted = service.start(serviceConfig(OutputFormat::Mp4, false), 0);
        ASSERT_TRUE(static_cast<bool>(restarted)) << "上一轮失败之后开不了新一轮：" << restarted.error().message;
        ASSERT_TRUE(spinFramesIn(service)) << "新一轮没落下帧";
        ASSERT_TRUE(static_cast<bool>(service.cancel()));
    }

    /**
     * @brief 钉住会话写盘失败时也走同一处收口
     * @details 空图会被 PNG 序列拒收，会话随即进入 Failed。这一档原来只停定时器，
     *          帧目录因此留着，而那一轮已经不会有成品。
     */
    TEST_F(RecordingServiceFixture, SessionWriteFailureAlsoDropsTheFrames)
    {
        FailingCaptureSource    source{6, GrabFailureMode::NullFrame};
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        QString failure;
        QObject::connect(&service, &RecordingService::failed, [&failure](const QString &reason) { failure = reason; });

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";
        const auto frameDirectory = onlyFrameDirectory();
        ASSERT_GT(countFilesIn(frameDirectory), 0U) << "这一轮一帧都没落，清理就没有可删的东西";

        ASSERT_TRUE(spinUntil([&] { return !failure.isEmpty(); })) << "写盘失败了却没报出来";
        EXPECT_NE(failure.toStdString().find("空图"), std::string::npos) << failure.toStdString();
        EXPECT_EQ(service.state(), RecordingState::Idle) << "中止之后状态没归位，下一轮会被「上一轮还没收尾」拦住";
        EXPECT_FALSE(std::filesystem::exists(frameDirectory)) << "写入失败的那一轮不会出成品，临时帧留着只是占盘";
        EXPECT_EQ(encoder->callCount(), 0) << "写盘失败不该再去叫编码";

        EXPECT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0))) << "上一轮失败之后开不了新一轮";
        ASSERT_TRUE(static_cast<bool>(service.cancel()));
    }

    /**
     * @brief 钉住收尾封盘失败时也把这一轮收干净
     * @details 倒计时里就按停止：一帧都没有，seal 会失败。这一档原来只报错不收尾，
     *          帧目录留着、state() 停在失败档，下一轮就被「上一轮还没收尾」挡住。
     */
    TEST_F(RecordingServiceFixture, StopBeforeAnyFrameAbortsTheRoundInsteadOfLeavingItHalfOpen)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        QString failure;
        QObject::connect(&service, &RecordingService::failed, [&failure](const QString &reason) { failure = reason; });

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 3)));
        const auto frameDirectory = onlyFrameDirectory();
        ASSERT_TRUE(std::filesystem::exists(frameDirectory));

        const auto stopped = service.stop();
        ASSERT_FALSE(static_cast<bool>(stopped)) << "一帧都没有却封盘成功";
        EXPECT_EQ(stopped.error().code, ErrorCode::InternalError);
        EXPECT_FALSE(failure.isEmpty()) << "封盘失败了却没报出来";
        EXPECT_EQ(service.state(), RecordingState::Idle) << "中止之后状态没归位，下一轮会被「上一轮还没收尾」拦住";
        EXPECT_FALSE(std::filesystem::exists(frameDirectory)) << "不会出成品的一轮把临时帧留在盘上";
        EXPECT_EQ(encoder->callCount(), 0) << "封盘失败不该再去叫编码";

        EXPECT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0))) << "上一轮失败之后开不了新一轮";
        ASSERT_TRUE(static_cast<bool>(service.cancel()));
    }

    /**
     * @brief 钉住「只认客户区读数」这条选择
     * @details 三种形状都要钉住：句柄对上就交回客户区左上角；只有整窗读数时交回空（不许拿整窗顶替）；
     *          清单里没有这扇窗也交回空。resolver 一旦「退而用整窗」，圈就会画到标题栏上而看起来正常。
     */
    TEST_F(RecordingServiceFixture, WindowFrameOriginAcceptsOnlyTheClientRect)
    {
        GyanisScribe::Platform::ScreenWindow withClient;
        withClient.handle              = 7;
        withClient.logicalGlobal       = QRect{10, 20, 90, 80};
        withClient.clientLogicalGlobal = QRect{30, 55, 80, 60};

        GyanisScribe::Platform::ScreenWindow withoutClient;
        withoutClient.handle        = 8;
        withoutClient.logicalGlobal = QRect{100, 100, 90, 80};

        const std::vector<GyanisScribe::Platform::ScreenWindow> windows{withClient, withoutClient};

        const auto origin = GyanisScribe::Plugins::windowFrameOrigin(windows, 7);
        ASSERT_TRUE(origin.has_value());
        EXPECT_EQ(*origin, QPoint(30, 55)) << "对上了句柄就要交回客户区的左上角";

        EXPECT_FALSE(GyanisScribe::Plugins::windowFrameOrigin(windows, 8).has_value()) << "只有整窗读数时不许拿它顶替客户区";
        EXPECT_FALSE(GyanisScribe::Plugins::windowFrameOrigin(windows, 9).has_value()) << "清单里没这扇窗却编出一个位置";
        EXPECT_FALSE(GyanisScribe::Plugins::windowFrameOrigin({}, 7).has_value());
        EXPECT_FALSE(GyanisScribe::Plugins::windowFrameOrigin(windows, 0).has_value()) << "句柄为 0 是「没指定窗口」，不该去匹配任何一条";
    }

    /**
     * @brief 钉住窗口模式真的按平台给的客户区位置画出高亮圈
     * @details 改之前这一档只会记一句「圈不出光标」。替身交的客户区左上角在 (100,50)，光标钉在
     *          (130,80) → 圈心必须落在帧内 (30,30)；拿整窗那份 (90,20) 算就会落到 (40,60)。
     */
    TEST_F(RecordingServiceFixture, WindowModePaintsHighlightWhereTheClientRectSays)
    {
        BlankFrameSource                     source;
        const auto                           encoder = std::make_shared<GatedRecordingEncoder>();
        GyanisScribe::Platform::ScreenWindow target;
        target.handle              = 7;
        target.logicalGlobal       = QRect{90, 20, 90, 80};
        target.clientLogicalGlobal = QRect{100, 50, 80, 60};
        StubPlatformIntegration     platform{{target}};
        FixedCursorRecordingService service{source, encoder, platform, QPoint{130, 80}};

        auto config            = serviceConfig(OutputFormat::Mp4, false);
        config.mode            = RecordMode::Window;
        config.windowHandle    = 7;
        config.cursorHighlight = true;
        ASSERT_TRUE(static_cast<bool>(service.start(config, 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";

        const auto painted = scanFrame(readFirstFrame());
        ASSERT_GT(painted.count, 0) << "帧里没有高亮圈：窗口模式没把平台给的客户区读数接上";
        EXPECT_TRUE(painted.hasAccentHue) << "改动里没有主色那一圈";
        EXPECT_NEAR(painted.centroidX, 30.0, 3.0) << "圈心横坐标不对，多半用错了窗口的哪一份读数";
        EXPECT_NEAR(painted.centroidY, 30.0, 3.0) << "圈心纵坐标不对，多半用错了窗口的哪一份读数";

        ASSERT_TRUE(static_cast<bool>(service.cancel()));
    }

    /**
     * @brief 钉住「平台给不出客户区读数」时窗口模式保持不画，而不是画个错位的
     * @details 这是唯一能钉住「宁可不画」那条注记的地方：替身只交整窗读数，实现若退去用它，
     *          帧里就会凭空多出一圈——判据正是「一个像素都不该变」。
     */
    TEST_F(RecordingServiceFixture, WindowModeLeavesFrameCleanWhenThePlatformGivesNoClientRect)
    {
        BlankFrameSource                     source;
        const auto                           encoder = std::make_shared<GatedRecordingEncoder>();
        GyanisScribe::Platform::ScreenWindow target;
        target.handle = 7;
        // 整窗那份刻意摆在「光标会落在帧内 (40,20)」的位置：实现一旦退去用它，那一圈就会凭空出现
        target.logicalGlobal = QRect{90, 60, 90, 80};
        StubPlatformIntegration     platform{{target}};
        FixedCursorRecordingService service{source, encoder, platform, QPoint{130, 80}};

        auto config            = serviceConfig(OutputFormat::Mp4, false);
        config.mode            = RecordMode::Window;
        config.windowHandle    = 7;
        config.cursorHighlight = true;
        ASSERT_TRUE(static_cast<bool>(service.start(config, 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";

        const auto painted = scanFrame(readFirstFrame());
        EXPECT_EQ(painted.count, 0) << "没有客户区读数却仍然画了圈：那就是把整窗左上角当成了帧原点";

        ASSERT_TRUE(static_cast<bool>(service.cancel()));
    }
    /**
     * @brief 钉住「开始那一刻就把成品目录建出来」
     * @details 成品目录由编码那一步写，而编码在几十秒之后：那时才报「写不进去」等于把整轮录制扔掉。
     *          RecorderConfig 的校验一律写在开始之前判，目录这一项也得在同一处判掉。
     */
    TEST_F(RecordingServiceFixture, StartCreatesTheOutputDirectorySoTheEncodeHasSomewhereToWrite)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        const auto      target = processScratchRoot("GyanisScribeFreshOutputDir");
        std::error_code ignored;
        std::filesystem::remove_all(target, ignored);
        ASSERT_FALSE(std::filesystem::exists(target));

        auto config            = serviceConfig(OutputFormat::Mp4, false);
        config.outputDirectory = target;

        const auto started = service.start(config, 0);
        ASSERT_TRUE(static_cast<bool>(started)) << started.error().message;
        EXPECT_TRUE(std::filesystem::exists(target)) << "开始录屏没建成品目录：几十秒后编码才会报写不进去，那一轮的帧白录了";

        ASSERT_TRUE(static_cast<bool>(service.cancel()));
        std::filesystem::remove_all(target, ignored);
    }

    /**
     * @brief 配对的那一条：成品路径被一个普通文件占住时，开始就地拒绝
     * @details 只补「建目录」不补拒绝，就会把这条路径当成可用而一路录到底；
     *          拒绝必须落在开始这一步，且不留下临时帧目录。
     */
    TEST_F(RecordingServiceFixture, StartRefusesWhenTheOutputPathIsNotADirectory)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        const auto      blocker = processScratchRoot("GyanisScribeOutputBlocker");
        std::error_code ignored;
        std::filesystem::remove(blocker, ignored);
        {
            std::ofstream file(blocker, std::ios::binary);
            file << "占位";
        }

        auto config            = serviceConfig(OutputFormat::Mp4, false);
        config.outputDirectory = blocker;

        const auto started = service.start(config, 0);
        ASSERT_FALSE(static_cast<bool>(started)) << "成品路径是个文件却仍然开始录：这一轮到最后一步才失败";
        EXPECT_EQ(started.error().code, GyanisScribe::Base::ErrorCode::FileWriteFailed);
        EXPECT_EQ(service.state(), RecordingState::Idle) << "拒绝之后状态没回到空闲，下一轮会被「上一轮还没收尾」拦住";

        std::filesystem::remove(blocker, ignored);
    }

    /**
     * @brief 钉住 stop() 把「这一轮的帧数与时长」成对交给编码器
     * @details 成品时长按帧数除以这个时长铺开：只交帧数、让编码按目标帧率铺，
     *          机器跟不上时就会把六秒编成两秒多（本机实测）。
     */
    TEST_F(RecordingServiceFixture, StopHandsTheEncoderThisRoundsFramesAndDuration)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform};

        QElapsedTimer wall;
        wall.start();
        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, false), 0)));
        ASSERT_TRUE(spinFramesIn(service)) << "节拍一直没落下帧";

        ASSERT_TRUE(static_cast<bool>(service.stop()));
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; }));

        const auto call = encoder->callAt(0);
        EXPECT_GT(call.frameCount, 0) << "一帧都没交出去，成品时长也就没有可对齐的分子";
        EXPECT_GT(call.recordedDurationMs, 0) << "时长没交出去：编码只能按目标帧率铺，短了的帧序列会被编成快放";
        // 这两条一起排掉了两种错接：拿配置里的时长上限（60 秒）或拿墙钟整段（含倒计时）当这一轮时长
        EXPECT_LE(call.recordedDurationMs, wall.elapsed()) << "交出去的时长比这一轮从开始到停止还长";

        encoder->release();
    }

    /// 合成一段 16 位 PCM 立体声 48k 的 RIFF/WAVE：真实取声的产物就是这种形状
    [[nodiscard]] std::vector<char> fakeWavBytes(const quint16 channels, const quint32 sampleRate, const std::size_t frames)
    {
        const auto blockAlign = static_cast<quint16>(channels * 2);
        const auto dataBytes  = static_cast<quint32>(frames * blockAlign);
        std::vector<char> bytes(44, 0);
        auto put16 = [&bytes](const std::size_t at, const quint32 value)
        {
            bytes[at]     = static_cast<char>(value & 0xFFu);
            bytes[at + 1] = static_cast<char>((value >> 8) & 0xFFu);
        };
        auto put32 = [&bytes](const std::size_t at, const quint32 value)
        {
            for (int i = 0; i < 4; ++i)
            {
                bytes[at + i] = static_cast<char>((value >> (8 * i)) & 0xFFu);
            }
        };
        std::memcpy(bytes.data(), "RIFF", 4);
        put32(4, 36u + dataBytes);
        std::memcpy(bytes.data() + 8, "WAVEfmt ", 8);
        put32(16, 16);
        put16(20, 1);
        put16(22, channels);
        put32(24, sampleRate);
        put32(28, sampleRate * blockAlign);
        put16(32, blockAlign);
        put16(34, 16);
        std::memcpy(bytes.data() + 36, "data", 4);
        put32(40, dataBytes);
        for (std::size_t i = 0; i < frames * blockAlign / 2; ++i)
        {
            bytes.push_back(static_cast<char>(0x34));
            bytes.push_back(static_cast<char>(0x12));
        }
        return bytes;
    }

    /// 真 ffmpeg 的位置：测试环境没给也没随包放，就跳过那几条要真进程的用例
    [[nodiscard]] QString findRealFfmpegForAudioTests()
    {
        if (const auto located = locateFfmpeg(); located)
        {
            return *located;
        }
        return {};
    }

    /**
     * @brief 钉住取声进程只在会话真正录制时才起：倒计时里不占声卡
     * @details 倒计时里起进程会让用户以为还没开始录，麦克风却已经被占着；这里从注入的参数装配口数进程被起过几次。
     *          进程用 robocopy 立即退出的假程序，只为了数调用；不需要真声卡。
     */
    TEST_F(RecordingServiceFixture, AudioStartsOnlyAfterTheCountdownReachesRecording)
    {
        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        std::atomic<int>        starts{0};
        std::mutex              seenMutex;
        QStringList             seenPrograms;
        const auto              builder = [&](const RecorderConfig &, const std::filesystem::path &wavFile) -> Expected<QStringList>
        {
            ++starts;
            const std::lock_guard guard{seenMutex};
            seenPrograms << QString::fromStdWString(wavFile.filename().wstring());
            return QStringList{QStringLiteral("does-not-matter"), QStringLiteral("/R:0"), QStringLiteral("/W:0")};
        };
        auto locator = []() -> Expected<QString> { return QStringLiteral("C:/Windows/System32/robocopy.exe"); };
        RecordingService service{source, encoder, platform, nullptr, 5000, locator, builder};

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, true), 1)));
        ASSERT_EQ(service.state(), RecordingState::Countdown);
        spinFor(250);
        EXPECT_EQ(service.state(), RecordingState::Countdown) << "倒计时应在 1 秒之后才走完";
        EXPECT_EQ(starts.load(), 0) << "倒计时里就把取声进程起了：声卡被提前占用";

        // 倒计时走到录制之后必须自己起第一段
        ASSERT_TRUE(spinUntil([&] { return starts.load() == 1; })) << "录制开始后一直没起取声进程";
        {
            const std::lock_guard guard{seenMutex};
            ASSERT_EQ(seenPrograms.size(), 1);
            EXPECT_EQ(seenPrograms.front(), QStringLiteral("audio_0.wav"));
        }
        service.pause();
        spinFor(150);
        EXPECT_EQ(starts.load(), 1) << "倒计时那一次不算，录制开始只该起一段";
        ASSERT_TRUE(static_cast<bool>(service.cancel()));
    }

    /**
     * @brief 钉住暂停停取、恢复续取：暂停时收掉当前段，恢复后另起下一段并继续同一个录制时间轴
     * @details 取声进程用真 ffmpeg 的测试信号源（无设备依赖、按实时速率写 wav），从注入的参数装配口喂进去；
     *          不需要真实声卡。检查段名与合并后的音轨长度同录制时长对齐（暂停不占时长）。
     */
    TEST_F(RecordingServiceFixture, PauseStopsAudioAndResumeStartsTheNextSegmentAligned)
    {
        const auto ffmpeg = findRealFfmpegForAudioTests();
        if (ffmpeg.isEmpty())
        {
            GTEST_SKIP() << "找不到 ffmpeg：这一条要按实时速率写 wav 的真进程";
        }

        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        std::atomic<int>        starts{0};
        std::mutex              seenMutex;
        QStringList             seenPrograms;
        const auto              builder = [&](const RecorderConfig &, const std::filesystem::path &wavFile) -> Expected<QStringList>
        {
            ++starts;
            {
                const std::lock_guard guard{seenMutex};
                seenPrograms << QString::fromStdWString(wavFile.filename().wstring());
            }
            return QStringList{QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-y"),
                               QStringLiteral("-re"), QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("anullsrc=r=48000:cl=stereo"),
                               QStringLiteral("-acodec"), QStringLiteral("pcm_s16le"), QStringLiteral("-ar"), QStringLiteral("48000"), QStringLiteral("-ac"), QStringLiteral("2"),
                               QString::fromStdWString(wavFile.wstring())};
        };
        auto             locator = [ffmpeg]() -> Expected<QString> { return ffmpeg; };
        RecordingService service{source, encoder, platform, nullptr, 5000, locator, builder};

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, true), 0)));
        ASSERT_TRUE(spinUntil([&] { return starts.load() == 1; })) << "录制一开始没起第一段取声";
        // 给真进程一点时间按实时速率写出可读的 wav 头与数据
        spinFor(450);
        service.pause();
        EXPECT_EQ(service.state(), RecordingState::Paused);
        spinFor(150);
        // 暂停中不应再起新的取声进程
        EXPECT_EQ(starts.load(), 1) << "暂停之后又多起了一段取声";

        spinFor(350);
        service.resume();
        EXPECT_EQ(service.state(), RecordingState::Recording);
        ASSERT_TRUE(spinUntil([&] { return starts.load() == 2; })) << "恢复之后没起下一段取声";
        spinFor(450);
        ASSERT_TRUE(static_cast<bool>(service.stop()));

        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; }));
        const auto call = encoder->callAt(0);
        EXPECT_EQ(service.audioOutcome(), AudioCaptureOutcome::Captured) << "两段都正常收尾时导出应带着对齐后的音轨";
        ASSERT_FALSE(call.audioWav.empty()) << "编码器没拿到合并后的音轨";
        EXPECT_EQ(call.audioWav.filename(), std::filesystem::path{"audio.wav"});
        EXPECT_EQ(call.audioWav.parent_path(), call.frameDirectory) << "合并后的音轨要放进这一轮的帧目录，编码完按同一处清理";
        const auto alignedBytes = std::filesystem::file_size(call.audioWav);
        // 48k 立体声 16 位：每毫秒 192 字节；音轨长度必须按录制时长（不含暂停）铺，而不是墙钟
        const auto expectedAudioBytes = 44u + static_cast<std::uintmax_t>(call.recordedDurationMs) * 48000u / 1000u * 4u;
        EXPECT_NEAR(static_cast<double>(alignedBytes), static_cast<double>(expectedAudioBytes), 4.0)
                << "音轨长度与录制时长不一致：合并时没按单调时钟偏移对齐 recordedMs=" << call.recordedDurationMs;

        {
            const std::lock_guard guard{seenMutex};
            ASSERT_EQ(seenPrograms.size(), 2);
            EXPECT_EQ(seenPrograms.at(0), QStringLiteral("audio_0.wav"));
            EXPECT_EQ(seenPrograms.at(1), QStringLiteral("audio_1.wav"));
        }
        encoder->release();
    }

    /**
     * @brief 钉住「残余 wav 但进程非零退出」不能算取到了声
     * @details 坏设备或假程序会先写出几十 KB 合法形状的 wav 再非零退出；只按文件大小判会把杂音当声音，
     *          必须看 NormalExit 且退出码为 0。这里用 robocopy 把预置的一段 wav 复制到约定路径并以 1 退出。
     */
    TEST_F(RecordingServiceFixture, NonZeroExitWithLeftoverWavFailsTheAudioAndDropsTheSilentProduct)
    {
        const auto robocopy = QStringLiteral("C:/Windows/System32/robocopy.exe");
        if (!QFileInfo::exists(robocopy))
        {
            GTEST_SKIP() << "没有 robocopy.exe，跳过残余 wav 的假取声程序";
        }
        const auto      sourceDir = processScratchRoot("GyanisScribe-FakeAudioSource");
        std::error_code ignored;
        std::filesystem::remove_all(sourceDir, ignored);
        std::filesystem::create_directories(sourceDir);
        {
            const auto    bytes = fakeWavBytes(1, 1000, 100);
            std::ofstream out{sourceDir / "audio_0.wav", std::ios::binary | std::ios::trunc};
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }
        std::mutex            seenMutex;
        std::filesystem::path seenSegment;
        const auto            builder = [&](const RecorderConfig &, const std::filesystem::path &wavFile) -> Expected<QStringList>
        {
            {
                const std::lock_guard guard{seenMutex};
                seenSegment = wavFile;
            }
            // robocopy <源目录> <目标目录> <文件名>：复制到 wavFile 同名的目标后以 1 退出（robocopy 的「已复制」约定）
            return QStringList{QString::fromStdWString(sourceDir.wstring()), QString::fromStdWString(wavFile.parent_path().wstring()),
                               QString::fromStdWString(wavFile.filename().wstring()), QStringLiteral("/R:0"), QStringLiteral("/W:0"), QStringLiteral("/NJH"),
                               QStringLiteral("/NJS"), QStringLiteral("/NP"), QStringLiteral("/NS"), QStringLiteral("/NC")};
        };
        auto locator = [robocopy]() -> Expected<QString> { return robocopy; };

        StubCaptureSource       source;
        const auto              encoder = std::make_shared<GatedRecordingEncoder>();
        StubPlatformIntegration platform;
        RecordingService        service{source, encoder, platform, nullptr, 5000, locator, builder};

        ASSERT_TRUE(static_cast<bool>(service.start(serviceConfig(OutputFormat::Mp4, true), 0)));
        // 等假程序确实把残余 wav 写出来并退出（非零），再停：这才测到「有 wav 但退出码不对」
        ASSERT_TRUE(spinUntil([&]
                              {
                                  std::error_code error;
                                  std::lock_guard guard{seenMutex};
                                  return !seenSegment.empty() && std::filesystem::exists(seenSegment, error) &&
                                         std::filesystem::file_size(seenSegment, error) > 44 && !error;
                              }))
                << "假取声程序没留下残余 wav，这一条测不到目标路径";
        spinFor(150);

        ASSERT_TRUE(static_cast<bool>(service.stop()));
        ASSERT_TRUE(spinUntil([&] { return encoder->callCount() == 1; }));
        const auto call = encoder->callAt(0);
        EXPECT_EQ(service.audioOutcome(), AudioCaptureOutcome::Failed) << "非零退出留下的残余 wav 被当成了取到的声";
        EXPECT_TRUE(call.audioWav.empty()) << "失败时不应交一条音轨给编码器";
        EXPECT_GT(call.frameCount, 0) << "取声失败不该把画面也丢了，成品按无声交回";
        {
            std::error_code       error;
            const std::lock_guard guard{seenMutex};
            EXPECT_FALSE(std::filesystem::exists(seenSegment, error)) << "残余的段 wav 应当被清掉";
            EXPECT_FALSE(std::filesystem::exists(call.frameDirectory / "audio.wav", error)) << "失败时不应留下合并后的音轨";
        }
        std::filesystem::remove_all(sourceDir, ignored);
        encoder->release();
    }

} // namespace
