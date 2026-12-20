// 真机 DXGI 抓帧：普通读数只报 p50/p95/p99；回溯抓帧的 16ms p99 门禁单独一条，
// 要 GYANISSCRIBE_REWIND_GATE=1 才跑。读数不断言时间（仓库惯例），但每一帧都必须真的抓到；
// 门禁在被启用时必须能红。首帧的重复接口与暂存纹理初始化放在预热里丢掉，不进样本。

#include "Plugins/CaptureSources/DxgiCaptureSource.h"

#ifdef Q_OS_WIN
#include <QApplication>
#include <QColor>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QScreen>
#include <QThread>
#include <QWidget>

#include <gtest/gtest.h>

#include <Windows.h>

#include <algorithm>
#include <iostream>
#include <memory>
#include <vector>

using GyanisScribe::Plugins::DxgiCaptureSource;

namespace
{
    /// 门禁默认采样 30 秒：给一档能一次跑完的时长，长跑读数留给发布前的全量门禁
    constexpr int kDefaultGateSeconds = 30;

    /// 门禁的 p99 上限：1440p 下 GUI 线程单次抓帧超过它就该改用专用抓帧线程
    constexpr qint64 kGateP99LimitUs = 16000;

    /// 普通读数的样本量：至少 200 帧，p99 才不是拿几个点凑出来的
    constexpr int kReadoutSampleCount = 200;

    std::unique_ptr<QApplication> application;

    /**
     * @brief 最近秩百分位
     * @param sortedSamples 升序排好的样本，不得为空
     * @param percentile 0–100 的百分位
     * @return 第 ceil(percentile/100 × n) 个样本；空样本交回 0
     */
    qint64 percentileUs(const std::vector<qint64> &sortedSamples, const int percentile)
    {
        if (sortedSamples.empty())
        {
            return 0;
        }
        const std::size_t rank = (static_cast<std::size_t>(percentile) * sortedSamples.size() + 99) / 100;
        return sortedSamples[rank == 0 ? 0 : rank - 1];
    }

    /// 打一行读数；样本必须已经升序
    void printPercentiles(const char *label, const std::vector<qint64> &sortedSamples)
    {
        std::cout << label << " samples=" << sortedSamples.size() << " p50=" << percentileUs(sortedSamples, 50) << " p95=" << percentileUs(sortedSamples, 95)
                  << " p99=" << percentileUs(sortedSamples, 99) << '\n';
    }

    class DxgiCaptureSourceFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestDxgiCaptureSource";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }
    };

    class RewindCaptureGate : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestDxgiCaptureSource";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }
    };

    /// 一块实心色置顶窗：用来验证「被捕获/未被捕获」，像素颜色就是判据
    class SolidWindow final : public QWidget
    {
    public:
        explicit SolidWindow(const QColor &color) : m_color(color)
        {
            setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
            setAttribute(Qt::WA_OpaquePaintEvent);
        }

        void setColor(const QColor &color)
        {
            m_color = color;
            update();
        }

    protected:
        void paintEvent(QPaintEvent *) override
        {
            QPainter painter{this};
            painter.fillRect(rect(), m_color);
        }

    private:
        QColor m_color;
    };

    /**
     * @brief 制造一次桌面变化并用 0 超时入口等到一张真正来自 DXGI 新帧的图
     * @details 桌面静止且桌面重复刚打开时，0 超时入口按契约允许交回「首帧未就绪」并回落 Qt，
     *          这不是 DXGI 坏掉。先让一块最上层的小窗打开并反复换色，给已经打开的重复接口
     *          送去真实的新画面，再核对 0 超时入口交回的这张图确实推进了 framesFromDxgi()。
     * @param source 已确认 isUsable() 的抓帧来源
     * @param screen 要取帧的屏
     * @param image 收到新帧时写入这一张图
     * @return 真的从 DXGI 新帧拿到图返回真；反复换色仍拿不到返回假
     */
    bool grabFreshDxgiFrameWithZeroTimeout(const DxgiCaptureSource &source, QScreen *screen, QImage &image)
    {
        SolidWindow window{QColor(20, 180, 40)};
        window.setWindowFlags(Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
        const QRect area = screen->geometry();
        window.setGeometry(QRect(area.topLeft(), QSize(qMin(320, area.width()), qMin(240, area.height()))));
        window.show();
        window.raise();
        QApplication::processEvents();
        QThread::msleep(100);
        QApplication::processEvents();

        // 第一次取帧让重复接口打开；静态桌面这一刻可能还没有新帧，允许它按契约回落
        (void)source.tryGrabScreen(screen->name());
        for (int attempt = 0; attempt < 60; ++attempt)
        {
            window.setColor(attempt % 2 == 0 ? QColor(180, 40, 20) : QColor(20, 180, 40));
            QApplication::processEvents();
            QThread::msleep(30);
            const int before = source.framesFromDxgi();
            const auto frame = source.tryGrabScreen(screen->name());
            if (frame && source.framesFromDxgi() > before)
            {
                image = frame->image;
                window.hide();
                QApplication::processEvents();
                return true;
            }
        }
        window.hide();
        QApplication::processEvents();
        return false;
    }

    /**
     * @brief 钉住帧计数的口径：只有把新画面拷进暂存纹理并映射成图才推进，缓存帧不推进
     * @details grabScreenImpl 每次都把抓到的图 convertToFormat 成一份新 QImage，所以不能靠 constBits 指针
     *          判断缓存命中，这里按像素内容比较。observe() 约定：图像内容与上一张相同——桌面静止、
     *          等待超时或仅指针更新交回的都是上一张——读数必须原地不动；内容变了就是一次新帧，读数恰好 +1。
     *          旧实现在 grab() 成功分支无条件 ++m_dxgiFrames，缓存命中也会推进，内容相同时的断言判红。
     *          真机若在取样期间被别的进程刷新了桌面，内容变了按新帧记账（契约不看时间），不当作缓存。
     *          Qt 回落帧不进这条计数：实时取景入口从不由 Qt 回落，另由 TryGrabScreenReturnsAFrame 核对读数 > 0。
     */
    TEST_F(DxgiCaptureSourceFixture, FramesFromDxgiCountsOnlyNewMappedFrames)
    {
        if (QGuiApplication::screens().isEmpty())
        {
            GTEST_SKIP() << "这个环境没有屏幕可抓";
        }
        const auto *screen = QGuiApplication::primaryScreen();
        ASSERT_NE(screen, nullptr);
        const DxgiCaptureSource source;
        if (!source.isUsable())
        {
            GTEST_SKIP() << "本机建不起 DXGI 抓帧来源";
        }

        // 铺满整块屏的不透明窗有两个作用：给桌面制造一次真实变化，保证预热那一帧不会是全黑回落；
        // 把背后可能一直在动的画面盖住，让取样期间桌面确实静止（动态壁纸之类的桌面靠 240×160 的小窗盖不住）
        SolidWindow window{QColor(0, 255, 0)};
        window.setWindowFlags(Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
        window.setGeometry(screen->geometry());
        window.show();
        window.raise();
        QApplication::processEvents();
        QThread::msleep(2000);
        QApplication::processEvents();

        // 桌面重复刚打开偶发首帧全黑：不回落 Qt 的实时取景入口会按约定拒收这种帧，这里沿用读数量法，
        // 先用可回落的阻塞入口预热一次，再让后续取样全部走不回落 Qt 的实时取景入口
        const auto warmup = source.tryGrabScreen(screen->name());
        ASSERT_TRUE(warmup.has_value()) << "这块屏拿不到第一帧 DXGI 画面：" << warmup.error().message;
        ASSERT_FALSE(warmup->image.isNull());
        ASSERT_GT(source.framesFromDxgi(), 0) << "预热帧不是从 DXGI 新帧来的，计数测试无从量起";

        // 预热若是全黑帧回落来的 Qt 画面，它会种回缓存；之后第一张真正的 DXGI 新帧像素内容
        // 与它相同，却会推进计数。因此不能把「非空的第一张实时取景画面」当基线：必须先换掉
        // 窗口颜色逼出一张内容不同的画面，并等到 framesFromDxgi() 真的推进后再定基线。
        const int countedAfterWarmup = source.framesFromDxgi();
        window.setColor(QColor(0, 0, 255));
        QApplication::processEvents();
        QImage baseline;
        for (int attempt = 0; attempt < 60 && baseline.isNull(); ++attempt)
        {
            const auto first = source.tryGrabScreenNonBlocking(screen->name());
            if (first && source.framesFromDxgi() > countedAfterWarmup)
            {
                baseline = first->image;
                break;
            }
            QThread::msleep(50);
            QApplication::processEvents();
        }
        ASSERT_FALSE(baseline.isNull()) << "换成蓝色后 60 次实时取景取样都没有一张真正来自 DXGI 新帧的画面";
        int expected = source.framesFromDxgi();
        /// 一次取样最多推进一次计数；计数没动时必须还是上一张内容（缓存路），计数动了才算新帧。
        /// 反过来不成立：桌面重复可以交回一张像素内容与上一张相同的「新帧」（例如系统只重排了合成层），
        /// 所以内容相同不能证明走了缓存，只能由「计数没动」证明。判定缓存路径要看读数，不看像素。
        /// 返回这一次取样是否推进了计数。
        const auto observe = [&source, &baseline, &expected](const QImage &image)
        {
            const int count = source.framesFromDxgi();
            EXPECT_GE(count, expected);
            EXPECT_LE(count, expected + 1) << "一次取样推进了不止一次计数";
            if (count == expected)
            {
                EXPECT_EQ(image, baseline) << "读数没动却换了一张画面：新帧没有记账";
                return false;
            }
            baseline = image;
            expected = count;
            return true;
        };

        // 不赌宿主桌面静止（动态壁纸、光标闪烁或系统动画都会不断送出新帧）：每一轮先取走当前帧，
        // 紧接着不做任何等待、也不让事件循环插进来再取一次。后一次离前一次只隔几条指令，桌面还没来得及出新画面，
        // 等到的就是等待超时或仅指针更新的缓存路——交回同一张图，读数必须原地不动。
        bool sawCachedSample = false;
        for (int index = 0; index < 200 && !sawCachedSample; ++index)
        {
            const auto frame = source.tryGrabScreenNonBlocking(screen->name());
            ASSERT_TRUE(frame.has_value()) << frame.error().message;
            observe(frame->image);
            const auto immediate = source.tryGrabScreenNonBlocking(screen->name());
            ASSERT_TRUE(immediate.has_value()) << immediate.error().message;
            sawCachedSample = !observe(immediate->image);
        }
        EXPECT_TRUE(sawCachedSample) << "连续背靠背取样 200 轮都没有拿回与上一张相同的画面，测不到缓存路径是否误计数";

        // 换色强制一次新画面：读数恰好 +1，证明修完不是干脆不计数了
        const QRect screenGeometry = screen->geometry();
        const qreal dpr            = screen->devicePixelRatio();
        window.setColor(QColor(255, 0, 0));
        QApplication::processEvents();
        const QPoint localCenter = window.mapToGlobal(window.rect().center()) - screenGeometry.topLeft();
        const QPoint pixel{qRound(localCenter.x() * dpr), qRound(localCenter.y() * dpr)};
        const auto isRed = [&pixel](const QImage &image)
        {
            return image.rect().contains(pixel) && image.pixelColor(pixel) == QColor(255, 0, 0);
        };
        bool sawNewFrame = false;
        for (int attempt = 0; attempt < 40 && !sawNewFrame; ++attempt)
        {
            const auto frame = source.tryGrabScreenNonBlocking(screen->name());
            ASSERT_TRUE(frame.has_value()) << frame.error().message;
            const bool changed = observe(frame->image);
            if (isRed(frame->image))
            {
                EXPECT_TRUE(changed) << "色块窗已经换成红色，读数却没把它当新帧推进";
                sawNewFrame = true;
                break;
            }
            QThread::msleep(50);
            QApplication::processEvents();
        }
        EXPECT_TRUE(sawNewFrame) << "换色后 40 次取样都没拿到红色画面，测不到新帧计数";
        window.hide();
        QApplication::processEvents();
    }
} // namespace

/**
 * @brief 钉住 0 超时路径真能从 DXGI 抓到一帧
 * @details 抓帧失败不再当成结构化错误放过：isUsable() 为真就要求真出帧；
 *          拿到的是 Qt 回落帧时 framesFromDxgi() 停在 0，同样判红。
 */
TEST_F(DxgiCaptureSourceFixture, TryGrabScreenReturnsAFrame)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可抓";
    }

    const DxgiCaptureSource source;
    if (!source.isUsable())
    {
        GTEST_SKIP() << "本机建不起 DXGI 抓帧来源";
    }

    QImage image;
    ASSERT_TRUE(grabFreshDxgiFrameWithZeroTimeout(source, QGuiApplication::primaryScreen(), image))
            << "反复制造桌面变化后，0 超时入口仍没拿到过 DXGI 新帧";
    EXPECT_FALSE(image.isNull());
    EXPECT_GT(image.width(), 0);
    EXPECT_GT(image.height(), 0);
    EXPECT_GT(source.framesFromDxgi(), 0) << "这一帧是从 Qt 回落路径拿到的，DXGI 没有真正取到帧";
}

/**
 * @brief 量 0 超时路径的单次抓帧耗时（读数用例，不断言时间）
 * @details 预热一帧并丢弃：开桌面重复、建暂存纹理与偶发的首帧全黑回落都只该发生一次。
 *          预热之后每一帧都必须成功，失败按 ASSERT 判红而不是跳过。
 */
TEST_F(DxgiCaptureSourceFixture, TryGrabScreenReadout)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可抓";
    }

    const DxgiCaptureSource source;
    if (!source.isUsable())
    {
        GTEST_SKIP() << "本机建不起 DXGI 抓帧来源";
    }

    QImage warmup;
    ASSERT_TRUE(grabFreshDxgiFrameWithZeroTimeout(source, QGuiApplication::primaryScreen(), warmup))
            << "反复制造桌面变化后，预热帧仍不是从 DXGI 新帧来的";
    ASSERT_FALSE(warmup.isNull());
    ASSERT_GT(source.framesFromDxgi(), 0) << "预热帧来自 Qt 回落，DXGI 读数无从量起";

    std::vector<qint64> elapsedUs;
    elapsedUs.reserve(kReadoutSampleCount);
    for (int index = 0; index < kReadoutSampleCount; ++index)
    {
        QElapsedTimer timer;
        timer.start();
        const auto frame = source.tryGrabScreen(QString{});
        elapsedUs.push_back(timer.nsecsElapsed() / 1000);
        ASSERT_TRUE(frame.has_value()) << "第 " << index << " 帧没抓到：" << frame.error().message;
        ASSERT_FALSE(frame->image.isNull());
    }

    std::ranges::sort(elapsedUs);
    printPercentiles("Rewind capture readout us", elapsedUs);
}

/**
 * @brief 回溯抓帧的 p99 门禁：1440p 下 GUI 线程单次抓帧不得超过 16ms
 * @details 默认不跑（普通 CI 只跑读数），GYANISSCRIBE_REWIND_GATE=1 才量；
 *          GYANISSCRIBE_REWIND_GATE_SECONDS 控制采样时长，默认 30 秒。启用后 p99 超线就判红。
 */
TEST_F(RewindCaptureGate, P99Under16Ms)
{
    if (qEnvironmentVariable("GYANISSCRIBE_REWIND_GATE") != "1")
    {
        GTEST_SKIP() << "门禁默认不跑：设 GYANISSCRIBE_REWIND_GATE=1 才量 p99";
    }
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可抓";
    }

    const DxgiCaptureSource source;
    if (!source.isUsable())
    {
        GTEST_SKIP() << "本机建不起 DXGI 抓帧来源";
    }

    const auto warmup = source.tryGrabScreen(QString{});
    ASSERT_TRUE(warmup.has_value()) << "预热这一帧就没抓到：" << warmup.error().message;
    ASSERT_GT(source.framesFromDxgi(), 0) << "预热帧来自 Qt 回落，门禁量不到 DXGI";

    bool durationOk = false;
    int  seconds    = qEnvironmentVariableIntValue("GYANISSCRIBE_REWIND_GATE_SECONDS", &durationOk);
    if (!durationOk || seconds <= 0)
    {
        seconds = kDefaultGateSeconds;
    }
    const qint64 durationMs = static_cast<qint64>(seconds) * 1000;

    std::vector<qint64> elapsedUs;
    QElapsedTimer       total;
    total.start();
    while (total.elapsed() < durationMs)
    {
        QElapsedTimer timer;
        timer.start();
        const auto frame = source.tryGrabScreen(QString{});
        elapsedUs.push_back(timer.nsecsElapsed() / 1000);
        ASSERT_TRUE(frame.has_value()) << "门禁期间第 " << elapsedUs.size() << " 帧没抓到：" << frame.error().message;
    }

    std::ranges::sort(elapsedUs);
    printPercentiles("Rewind capture gate us", elapsedUs);
    EXPECT_LE(percentileUs(elapsedUs, 99), kGateP99LimitUs) << "1440p 下 GUI 线程单次抓帧 p99 超过 16ms，要改用专用抓帧线程";
}

/**
 * @brief 钉住 WDA_EXCLUDEFROMCAPTURE 在 DXGI 抓帧里的效果
 * @details 先不排除：置顶的品红窗必须出现在帧里（对照组，证明探针抓的是当前桌面）；
 *          再排除它、把另一块置顶窗从青改成黄强制出一帧：品红必须从帧里消失。
 *          两次取样都走实时取景那条不回落 Qt 的入口：grabScreen 在 DXGI 失败或全黑时会改用
 *          Qt/GDI 抓帧，那样的帧即便有信号色也只能证明 GDI 的行为，证不了 DXGI 是否会拍进遮罩。
 *          抓不到新帧就判失败：那种环境证不了排除与否，不能把「没验到」当「通过」。
 */
TEST_F(DxgiCaptureSourceFixture, ExcludedTopMostWindowIsMissingFromDxgiCapture)
{
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可抓";
    }
    auto *screen = QGuiApplication::primaryScreen();
    ASSERT_NE(screen, nullptr);
    DxgiCaptureSource source;
    if (!source.isUsable())
    {
        GTEST_SKIP() << "本机建不起 DXGI 抓帧来源";
    }

    const auto  screenGeometry = screen->geometry();
    const qreal dpr            = screen->devicePixelRatio();
    const QRect probeLogical{screenGeometry.topLeft() + QPoint{160, 160}, QSize{220, 140}};
    const QRect signalLogical{screenGeometry.topLeft() + QPoint{440, 160}, QSize{220, 140}};

    // 预热一帧并丢弃：桌面重复刚开起来时那一帧偶发全黑，源会改用 Qt 抓一次，
    // 那一次的图当对照组就是拿 GDI 的读数证明 DXGI 的行为，对照组等于没立起来
    const auto warmup = source.grabScreen(screen->name());
    ASSERT_TRUE(warmup.has_value()) << warmup.error().message;

    SolidWindow probe{QColor(255, 0, 255)};
    probe.setGeometry(probeLogical);
    probe.show();
    SolidWindow signal{QColor(0, 255, 255)};
    signal.setGeometry(signalLogical);
    signal.show();
    probe.raise();
    signal.raise();
    QApplication::processEvents();
    QThread::msleep(120);

    const auto physical = [dpr, screenGeometry](const QRect &logical)
    {
        // 原点与尺寸都要按缩放放大：窗口摆在逻辑坐标上，而帧是物理像素的整屏图（dpr 已被归一成 1），
        // 只放大尺寸会让 200% 缩放下的矩形整体偏出窗口，用例假红成「环境证不了排除」
        const auto local = logical.translated(-screenGeometry.topLeft());
        return QRect{QPoint{qRound(local.x() * dpr), qRound(local.y() * dpr)}, QSize{qRound(local.width() * dpr), qRound(local.height() * dpr)}};
    };
    const auto probeRect  = physical(probeLogical);
    const auto signalRect = physical(signalLogical);
    const auto hasColor   = [](const QImage &image, const QRect &rect, const QColor &color)
    {
        const auto clipped = rect.intersected(image.rect());
        for (int y = clipped.top(); y <= clipped.bottom(); y += 4)
        {
            for (int x = clipped.left(); x <= clipped.right(); x += 4)
            {
                if (image.pixelColor(x, y) == color)
                {
                    return true;
                }
            }
        }
        return false;
    };
    const auto captureWhenSignalIs = [&](const QColor &color, QImage &out)
    {
        for (int attempt = 0; attempt < 40; ++attempt)
        {
            // 实时取景入口取不到 DXGI 时只报失败、不回落 Qt：能拿到帧就一定是 DXGI 拍的
            const auto frame = source.tryGrabScreenNonBlocking(screen->name());
            if (!frame)
            {
                return false;
            }
            if (hasColor(frame->image, signalRect, color))
            {
                out = frame->image;
                return true;
            }
            QThread::msleep(50);
            QApplication::processEvents();
        }
        return false;
    };

    QImage control;
    ASSERT_TRUE(captureWhenSignalIs(QColor(0, 255, 255), control)) << "没能抓到包含探针窗口的新帧，本环境证不了排除";
    EXPECT_TRUE(hasColor(control, probeRect, QColor(255, 0, 255))) << "对照组：未排除的置顶窗没出现在 DXGI 帧里，探针无效";

    ASSERT_TRUE(SetWindowDisplayAffinity(reinterpret_cast<HWND>(probe.winId()), WDA_EXCLUDEFROMCAPTURE)) << "SetWindowDisplayAffinity 失败";
    signal.setColor(QColor(255, 255, 0));
    QApplication::processEvents();

    QImage excluded;
    ASSERT_TRUE(captureWhenSignalIs(QColor(255, 255, 0), excluded)) << "排除后没能强制出一帧新画面";
    EXPECT_FALSE(hasColor(excluded, probeRect, QColor(255, 0, 255))) << "WDA_EXCLUDEFROMCAPTURE 没有把置顶遮罩窗从 DXGI 帧里排除";

    probe.hide();
    signal.hide();
    QApplication::processEvents();
}
#endif
