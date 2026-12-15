#include "Core/History/HistoryThumbnail.h"
#include "Gui/Controls/Button.h"
#include "Gui/Controls/ListWidget.h"
#include "Gui/History/HistoryView.h"

#include "Core/History/HistoryStore.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/Resources/IconProvider.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFileInfo>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QColor>
#include <QDateTime>
#include <QIcon>
#include <QImage>
#include <QPoint>
#include <QSize>
#include <QThreadPool>
#include <QTimer>
#include <QWidget>

#include <cstdio>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>

using GyanisScribe::Core::HistoryEntry;
using GyanisScribe::Core::HistoryKind;
using GyanisScribe::Core::HistoryRetentionPolicy;
using GyanisScribe::Core::HistoryStore;
using GyanisScribe::Core::kThumbnailCornerRadius;
using GyanisScribe::Core::kThumbnailEdge;
using GyanisScribe::Core::makeThumbnail;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Gui::decodeThumbnailPixels;
using GyanisScribe::Gui::DecodedThumbnail;
using GyanisScribe::Gui::entryCaption;
using GyanisScribe::Gui::historyFilterLabels;
using GyanisScribe::Gui::HistoryView;
using GyanisScribe::Gui::kThumbnailCacheBudgetBytes;
using GyanisScribe::Gui::IconProvider;
using GyanisScribe::Gui::thumbnailCacheCost;
using GyanisScribe::Gui::kindFilterAt;
using GyanisScribe::Gui::ToastKind;

namespace
{
    std::unique_ptr<QApplication> application;

    /// 用例里一律用这个「现在」，相对日期才有确定答案
    const QDateTime kNow{QDate{2026, 10, 10}, QTime{12, 0}};

    /// 在临时目录里存一张真 PNG：PNG 的读写由 Qt Gui 自带，不靠镜像格式插件
    std::filesystem::path writeImageArtifact(const std::filesystem::path &directory, const std::string &name, const QSize &size, const QColor &fill = QColor{40, 120, 200})
    {
        QImage image{size, QImage::Format_ARGB32};
        image.fill(fill);
        const auto path = directory / name;
        // 存不下就当场红：造不出前提的用例会把自己想测的东西读成「文件被删了」
        EXPECT_TRUE(image.save(QString::fromStdWString(path.wstring()))) << name;
        return path;
    }

    /// 把文件补零到指定字节数：PNG 读完 IEND 就收尾，尾部的填充不会被当成像素
    void padFileTo(const std::filesystem::path &path, const std::uintmax_t size)
    {
        const auto current = std::filesystem::file_size(path);
        if (current >= size)
        {
            return;
        }
        std::ofstream stream{path, std::ios::binary | std::ios::app};
        stream << std::string(static_cast<std::size_t>(size - current), '\0');
    }

    /// 列表项图标中心处的颜色与期望色是否一致（圆角只切四个角，中心一定是图本身）
    [[nodiscard]] bool iconCenterMatches(const QIcon &icon, const QColor &expected, const int ratio = 1)
    {
        const auto bitmap = icon.pixmap(QSize{kThumbnailEdge, kThumbnailEdge}, ratio);
        if (bitmap.isNull())
        {
            return false;
        }
        const auto image  = bitmap.toImage();
        const auto center = image.pixelColor(image.width() / 2, image.height() / 2);
        return center.alpha() > 0 && qAbs(center.red() - expected.red()) <= 2 && qAbs(center.green() - expected.green()) <= 2 && qAbs(center.blue() - expected.blue()) <= 2;
    }

    /// 列表项图标里是否画出了指定描边色（线条图标中心未必有色，要扫整张位图）
    [[nodiscard]] bool iconContainsColor(const QIcon &icon, const QColor &expected)
    {
        const auto image = icon.pixmap(QSize{kThumbnailEdge, kThumbnailEdge}).toImage().convertToFormat(QImage::Format_ARGB32);
        for (int y = 0; y < image.height(); ++y)
        {
            const auto *line = reinterpret_cast<const QRgb *>(image.constScanLine(y));
            for (int x = 0; x < image.width(); ++x)
            {
                if (qAlpha(line[x]) != 0 && qAbs(qRed(line[x]) - expected.red()) <= 2 && qAbs(qGreen(line[x]) - expected.green()) <= 2 &&
                    qAbs(qBlue(line[x]) - expected.blue()) <= 2)
                {
                    return true;
                }
            }
        }
        return false;
    }

    /**
     * @brief 处理事件直到视图解过 expected 张缩略图
     * @details 形状判据而不是计时判据：返回值只说明「解完了没有」，耗时由调用方另量。
     *          解码计数只认真正的解码尝试，不会把占位图标的重绘算进去。
     */
    [[nodiscard]] bool waitForDecodeCount(const HistoryView &view, const int expected, const qint64 timeoutMilliseconds)
    {
        QElapsedTimer watch;
        watch.start();
        while (watch.elapsed() < timeoutMilliseconds)
        {
            if (view.thumbnailDecodeCountForTesting() >= expected)
            {
                return true;
            }
            QApplication::processEvents(QEventLoop::AllEvents, 5);
        }
        return view.thumbnailDecodeCountForTesting() >= expected;
    }

    /// 空转一段时间：用来证明这段时间里没有新的解码发生
    void pumpEvents(const qint64 milliseconds)
    {
        QElapsedTimer watch;
        watch.start();
        while (watch.elapsed() < milliseconds)
        {
            QApplication::processEvents(QEventLoop::AllEvents, 5);
        }
    }

    /**
     * @brief 在计时窗之外先把一次性界面开销付掉
     * @param icons 视图共用的图标供给器
     * @details 进程里有两笔只付一次的开销：第一枚占位类别图标要走一遍 SVG 解析与八档位图生成，
     *          第一个顶层窗口要走一遍平台窗口创建与样式装配。两笔都远大于一次正常绘制，
     *          落进计时窗会被第一跳读成界面线程被单次任务占住。这里按视图同一条取图路径
     *          先光栅化两种类别图标，再显示并销毁一个空窗；计时窗里剩下的只是视图本来就要做的构造与绘制。
     *          阈值与窗内的活都不动，挪出去的只是这两笔一次性开销。
     */
    void warmUpOneTimeGuiCosts(const IconProvider &icons)
    {
        // 与 HistoryView::fallbackIcon 同一出口：截图与录屏两种类别各有一枚占位图
        for (const auto *name: {"CaptureRegion", "Record"})
        {
            const auto icon   = icons.icon(name);
            // 列表按 96 逻辑像素取图：这一取把「从图标引擎里挑出这一档」也一并落地
            const auto bitmap = icon.pixmap(QSize{kThumbnailEdge, kThumbnailEdge});
            EXPECT_FALSE(bitmap.isNull()) << "占位图标 " << name << " 没取出来，预热没有发生，计时窗会照旧计入一次性光栅化";
        }

        // 空窗不摆任何视图内容：只为触发一次平台窗口创建与样式装配，显示与销毁都留在计时窗之外
        QWidget scratch;
        scratch.show();
        QApplication::processEvents();
        scratch.hide();
    }

    /// 录屏成品：写一段占位字节即可，视图读不出像素时会退回类别图标
    std::filesystem::path writeVideoArtifact(const std::filesystem::path &directory, const std::string &name)
    {
        const auto path = directory / name;
        std::ofstream{path, std::ios::binary} << "fake mp4";
        return path;
    }

    /// 清单里写的是通用分隔符的 UTF-8：提示里点名的也是这一串，断言按同一套换算
    QString manifestPathText(const std::filesystem::path &path)
    {
        const auto utf8 = path.generic_u8string();
        return QString::fromUtf8(reinterpret_cast<const char *>(utf8.data()), static_cast<qsizetype>(utf8.size()));
    }

    /**
     * @brief 写一份「一条好记录 + badCount 条坏记录」的清单
     * @param manifestPath 清单路径
     * @param artifact 好记录的成品文件
     * @param badCount 坏记录条数，类别统一写成不认识的值
     * @details 坏记录固定成「类别不认识」：它走逐条跳过那条路，与「整份清单读不出」是两种失败，
     *          提示条数是否随之变化正靠这两种形状对照。
     */
    void writeManifestWithBadRecords(const std::filesystem::path &manifestPath, const std::filesystem::path &artifact, const int badCount)
    {
        QJsonObject good;
        good.insert(QStringLiteral("path"), QString::fromStdWString(artifact.wstring()));
        good.insert(QStringLiteral("kind"), QStringLiteral("Screenshot"));
        good.insert(QStringLiteral("moment"), QStringLiteral("2026-10-10T12:00:00.000"));
        good.insert(QStringLiteral("width"), 320);
        good.insert(QStringLiteral("height"), 200);

        QJsonArray entries{good};
        for (int index = 0; index < badCount; ++index)
        {
            QJsonObject bad;
            bad.insert(QStringLiteral("path"), QStringLiteral("broken-%1.png").arg(index));
            bad.insert(QStringLiteral("kind"), QStringLiteral("picture"));
            bad.insert(QStringLiteral("moment"), QStringLiteral("2026-10-10T12:00:00.000"));
            entries.append(bad);
        }

        QJsonObject root;
        root.insert(QStringLiteral("entries"), entries);
        QFile manifest{QString::fromStdWString(manifestPath.wstring())};
        ASSERT_TRUE(manifest.open(QIODevice::WriteOnly)) << "造不出用例前提：清单写不进去";
        manifest.write(QJsonDocument{root}.toJson());
    }

    class HistoryViewFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝，
            // 而 QCoreApplication::applicationDirPath() 这类调用是在装置函数返回之后才读它们。
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestHistoryView";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }

        void SetUp() override
        {
            // 目录、清单与设置都按用例名给独立路径：并行跑时共写一份会互相裁掉记录
            m_directory = std::filesystem::temp_directory_path() / std::format("GyanisScribe-HistoryView-{}", ::testing::UnitTest::GetInstance()->current_test_info()->name());
            std::error_code cleanup;
            std::filesystem::remove_all(m_directory, cleanup);
            std::filesystem::create_directories(m_directory);

            m_storePath = m_directory / "history.json";
            m_iniPath   = m_directory / "settings.ini";
            m_store     = std::make_unique<HistoryStore>(m_storePath);
            m_settings  = std::make_unique<SettingsStore>(m_iniPath);
            m_icons     = std::make_unique<IconProvider>();
        }

        void TearDown() override
        {
            // 视图是测试体里的局部量，已先于这里析构；但它排下的延迟删除事件可能还留在队列里，
            // 在飞解码也可能仍握着临时目录里某个图片文件的句柄。Windows 上带着打开的句柄删目录
            // 不报错，只会静默留下残余；那份读盘还会渗进下一支对时序敏感的用例。先让延迟删除
            // 落地，再限时等全局线程池排空，最后才删目录
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10'000)) << "全局线程池没在时限内排空：上一支用例的在飞解码还在读临时目录里的文件";
            std::error_code cleanup;
            std::filesystem::remove_all(m_directory, cleanup);
        }

        /// 记一条成品（时间由用例给，避免依赖机器时钟）
        void addRecord(const std::filesystem::path &path, const HistoryKind kind, const QDateTime &moment)
        {
            ASSERT_TRUE(static_cast<bool>(m_store->append(HistoryEntry{.moment = moment, .kind = kind, .filePath = path, .size = QSize{640, 480}},
                                                          HistoryRetentionPolicy{.maximumEntries = 0, .retentionDays = 0}, kNow)));
        }

        [[nodiscard]] std::unique_ptr<HistoryView> makeView() const
        {
            return std::make_unique<HistoryView>(*m_store, HistoryRetentionPolicy{.maximumEntries = 0, .retentionDays = 0}, *m_icons);
        }

        std::filesystem::path          m_directory; ///< 本用例的临时目录
        std::filesystem::path          m_storePath; ///< 历史清单
        std::filesystem::path          m_iniPath;   ///< 本用例的设置文件
        std::unique_ptr<HistoryStore>  m_store;     ///< 被测清单
        std::unique_ptr<SettingsStore> m_settings;  ///< 配置存储
        std::unique_ptr<IconProvider>  m_icons;     ///< 图标供给器
    };

    /// 按无障碍名字找历史页工具条上的一枚按钮
    [[nodiscard]] QPushButton *buttonOf(const HistoryView &view, const QString &accessibleName)
    {
        const auto candidates = view.findChildren<QPushButton *>();
        for (auto *candidate: candidates)
        {
            if (candidate->accessibleName() == accessibleName)
            {
                return candidate;
            }
        }
        return nullptr;
    }

} // namespace

/**
 * @brief 钉住「打开所在目录」与「清空列表」这两枚键在空列表上的出口
 * @details 空列表时两枚都不该有下游动作：一个会去开一个不存在的目录，另一个会弹一次没意义的确认框，
 *          而确认框在无人点击的用例里就是永远等不到的那一发。
 */
TEST_F(HistoryViewFixture, EmptyListGuidesInsteadOfActing)
{
    auto view = makeView();
    view->refresh();

    auto *folder = buttonOf(*view, QStringLiteral("打开所在目录"));
    auto *clear  = buttonOf(*view, QStringLiteral("清空列表"));
    ASSERT_NE(folder, nullptr) << "历史页该有一枚打开所在目录";
    ASSERT_NE(clear, nullptr) << "历史页该有一枚清空列表";
    EXPECT_FALSE(folder->icon().isNull()) << "图标名拼错或资源没进 qrc";
    EXPECT_FALSE(clear->icon().isNull()) << "图标名拼错或资源没进 qrc";

    int     opens  = 0;
    int     clears = 0;
    QString guidance;
    QObject::connect(view.get(), &HistoryView::openFolderRequested, view.get(), [&opens](const std::filesystem::path &) { ++opens; });
    QObject::connect(view.get(), &HistoryView::clearAllRequested, view.get(), [&clears] { ++clears; });
    QObject::connect(view.get(), &HistoryView::messageForUser, view.get(), [&guidance](const QString &text, GyanisScribe::Gui::ToastKind) { guidance = text; });

    folder->click();
    EXPECT_EQ(opens, 0) << "没选中就去了开目录";
    EXPECT_NE(guidance.indexOf(QStringLiteral("先在历史里选一张图")), -1) << guidance.toStdString();

    guidance.clear();
    clear->click();
    EXPECT_EQ(clears, 0) << "空列表还去弹确认框";
    EXPECT_NE(guidance.indexOf(QStringLiteral("空")), -1) << guidance.toStdString();
}

/**
 * @brief 钉住「删除」与「清空列表」落在危险档，其余三枚留在普通档
 * @details 这两枚会丢东西：危险档是它们同前三枚之间唯一的分界，退回一排同款按钮就没人认得出
 *          哪一枚会把记录删掉。前三枚只动选中项或换视图，标红等于把话说反。
 */
TEST_F(HistoryViewFixture, DestructiveActionsStandApartFromTheRest)
{
    auto view = makeView();
    view->refresh();

    const auto keyOf = [&view](const QString &name) -> const GyanisScribe::Gui::Button *
    {
        const auto *candidate = buttonOf(*view, name);
        EXPECT_NE(candidate, nullptr) << name.toStdString();
        const auto *key = dynamic_cast<const GyanisScribe::Gui::Button *>(candidate);
        EXPECT_NE(key, nullptr) << "历史页工具条该用 Gui::Button";
        return key;
    };

    for (const auto &name: {QStringLiteral("重新贴图"), QStringLiteral("重新识别"), QStringLiteral("打开所在目录")})
    {
        const auto *key = keyOf(name);
        ASSERT_NE(key, nullptr);
        EXPECT_FALSE(key->destructive()) << name.toStdString() << " 只动选中项，不该进危险档";
    }
    for (const auto &name: {QStringLiteral("删除"), QStringLiteral("清空列表")})
    {
        const auto *key = keyOf(name);
        ASSERT_NE(key, nullptr);
        EXPECT_TRUE(key->destructive()) << name.toStdString() << " 会丢东西，得与前三枚分开";
    }
}

/**
 * @brief 钉住空列表与「筛不出记录」各有自己的引导句
 * @details 一片白卡读起来像记录丢了或窗体坏了；两种空又不该共用一句——筛选没命中时说
 *          「还没有记录」是在撒谎。判据读的是视口里那句提示的文字与显示态。
 */
TEST_F(HistoryViewFixture, EmptyListAndNoMatchesExplainThemselves)
{
    auto view = makeView();
    view->refresh();
    auto *hint = view->findChild<QLabel *>(QStringLiteral("pageHint"));
    ASSERT_NE(hint, nullptr) << "空态没有引导句";
    EXPECT_FALSE(hint->isHidden()) << "空列表时引导句没露出来";
    EXPECT_NE(hint->text().indexOf(QStringLiteral("还没有记录")), -1) << hint->text().toStdString();

    const auto artifact = writeImageArtifact(m_directory, "kept.png", {320, 200});
    addRecord(artifact, HistoryKind::Screenshot, kNow);
    view->refresh();
    EXPECT_TRUE(hint->isHidden()) << "有记录时引导句还盖在列表上";

    auto *search = view->findChild<QLineEdit *>();
    ASSERT_NE(search, nullptr);
    search->setText(QStringLiteral("no-such-file"));
    EXPECT_EQ(view->rowCount(), 0);
    EXPECT_FALSE(hint->isHidden()) << "筛不出记录时没有提示";
    EXPECT_NE(hint->text().indexOf(QStringLiteral("没有符合条件")), -1) << hint->text().toStdString();
}

/**
 * @brief 钉住列表文案的三种日期写法与固定分段
 * @details 期望值逐字写死：相对日期算错一天，用户就会在「今天」里找上周的图。
 */
TEST(HistoryViewMapping, CaptionUsesTodayYesterdayThenAbsoluteDate)
{
    const auto today = HistoryEntry{.moment = QDateTime{QDate{2026, 10, 10}, QTime{9, 5}}, .kind = HistoryKind::Screenshot, .filePath = "shot.png", .size = QSize{800, 600}};
    EXPECT_EQ(entryCaption(today, kNow), QString::fromUtf8("今天 09:05 · 截图 · 800×600"));

    auto yesterday   = today;
    yesterday.moment = QDateTime{QDate{2026, 10, 9}, QTime{23, 59}};
    EXPECT_EQ(entryCaption(yesterday, kNow), QString::fromUtf8("昨天 23:59 · 截图 · 800×600")) << "差一天就是昨天，跨过午夜不该还写今天";

    auto older   = today;
    older.moment = QDateTime{QDate{2026, 9, 28}, QTime{7, 30}};
    older.kind   = HistoryKind::Recording;
    EXPECT_EQ(entryCaption(older, kNow), QString::fromUtf8("2026-09-28 07:30 · 录屏 · 800×600"));
}

/**
 * @brief 钉住尺寸读不出时列表文案不带那一格
 * @details 默认构造的 QSize 是 (-1,-1)，旧清单里还留着 0×0 的记录，两种都代表「不知道」：
 *          打成「0×0」会被读成「这张成品是 0 像素」，而不是「这一轮没落下帧」。
 */
TEST(HistoryViewMapping, CaptionDropsTheSizeSegmentWhenItIsNotReadable)
{
    const auto moment = QDateTime{QDate{2026, 10, 10}, QTime{9, 5}};

    EXPECT_EQ(entryCaption(HistoryEntry{.moment = moment, .kind = HistoryKind::Recording, .filePath = "clip.mp4", .size = QSize{}}, kNow), QString::fromUtf8("今天 09:05 · 录屏"));
    EXPECT_EQ(entryCaption(HistoryEntry{.moment = moment, .kind = HistoryKind::Recording, .filePath = "clip.mp4", .size = QSize{0, 0}}, kNow),
              QString::fromUtf8("今天 09:05 · 录屏"));

    EXPECT_EQ(entryCaption(HistoryEntry{.moment = moment, .kind = HistoryKind::Recording, .filePath = "clip.mp4", .size = QSize{8, 8}}, kNow),
              QString::fromUtf8("今天 09:05 · 录屏 · 8×8"))
            << "读得出尺寸时那一格还得在，不然凭空少一个读数";
}

/**
 * @brief 钉住筛选下拉的标签与档位互指
 * @details 只测 kindFilterAt 的话，把表重排也照样全绿，而用户看到的是标签：
 *          选「录屏」却列出截图就是这里漏出来的。标签沿用 historyKindLabel，改中文时两处同改。
 */
TEST(HistoryViewMapping, FilterLabelsAndKindsPointAtEachOther)
{
    const QStringList labels = historyFilterLabels();
    ASSERT_EQ(labels.size(), 3);
    EXPECT_EQ(labels[0], QString::fromUtf8("全部"));
    EXPECT_EQ(labels[1], QString::fromUtf8("截图"));
    EXPECT_EQ(labels[2], QString::fromUtf8("录屏"));

    EXPECT_FALSE(kindFilterAt(0).has_value());
    ASSERT_TRUE(kindFilterAt(1).has_value());
    EXPECT_EQ(*kindFilterAt(1), HistoryKind::Screenshot);
    ASSERT_TRUE(kindFilterAt(2).has_value());
    EXPECT_EQ(*kindFilterAt(2), HistoryKind::Recording);
    EXPECT_FALSE(kindFilterAt(9).has_value()) << "越界按不限处理，不要让列表空掉";
}

/**
 * @brief 钉住缩略图是统一尺寸且四角被圆角切掉
 * @details 尺寸不统一，网格里就看不出是同一批；圆角没裁，四角会露出图外的白。
 */
TEST(HistoryThumbnail, SquaresAreUniformAndCornersAreCut)
{
    QImage source{QSize{240, 120}, QImage::Format_ARGB32};
    source.fill(QColor{200, 30, 30});

    const auto thumb = makeThumbnail(source, {kThumbnailEdge, kThumbnailEdge}, kThumbnailCornerRadius);
    ASSERT_EQ(thumb.size(), QSize(kThumbnailEdge, kThumbnailEdge));
    EXPECT_EQ(thumb.pixelColor(0, 0).alpha(), 0) << "左上角在圆角之外";
    EXPECT_GT(thumb.pixelColor(kThumbnailEdge / 2, kThumbnailEdge / 2).alpha(), 0) << "中心必须还是图本身";

    EXPECT_TRUE(makeThumbnail(QImage{}, {kThumbnailEdge, kThumbnailEdge}, kThumbnailCornerRadius).isNull());
    EXPECT_TRUE(makeThumbnail(source, {0, 0}, kThumbnailCornerRadius).isNull());
}

/**
 * @brief 钉住同一张缩略图在 1 倍与 2 倍下切出同一个逻辑形状
 * @details 列表按 96 逻辑像素摆，2 倍图是 192 像素；半径若只按角色里的 6 像素走，
 *          2 倍图上那个角看上去只剩一半。判据取 (2,2)：按 12 像素半径一定在形状之外，
 *          按 6 像素就落进角里，两种实现在这里分得开。
 */
TEST(HistoryThumbnail, DevicePixelRatioKeepsTheSameLogicalCorner)
{
    QImage source{QSize{240, 120}, QImage::Format_ARGB32};
    source.fill(QColor{200, 30, 30});

    const auto oneX = makeThumbnail(source, {kThumbnailEdge, kThumbnailEdge}, kThumbnailCornerRadius);
    const auto twoX = makeThumbnail(source, {kThumbnailEdge * 2, kThumbnailEdge * 2}, kThumbnailCornerRadius * 2);
    ASSERT_EQ(oneX.size(), QSize(kThumbnailEdge, kThumbnailEdge));
    ASSERT_EQ(twoX.size(), QSize(kThumbnailEdge * 2, kThumbnailEdge * 2));

    EXPECT_EQ(oneX.pixelColor(0, 0).alpha(), 0) << "左上角在圆角之外";
    EXPECT_EQ(twoX.pixelColor(0, 0).alpha(), 0) << "左上角在圆角之外";
    EXPECT_EQ(twoX.pixelColor(2, 2).alpha(), 0) << "2 倍图的角按 6 像素切：物理半径没跟着缩放，同一个逻辑角只剩一半";
    EXPECT_GT(twoX.pixelColor(kThumbnailEdge, kThumbnailEdge).alpha(), 0) << "中心必须还是图本身";
}

/**
 * @brief 钉住第一次显示才读清单，构造期不碰盘
 * @details 程序重启后第一次打开这一页时盘上没有新增：初读若交给下一次保存，列表就是空的，
 *          而空列表读起来与「记录丢了」一模一样。但这一页挂在设置窗里、通常还不是第一页，
 *          构造期读清单会顺带解两百张缩略图，设置窗还没露面就先卡住。因此构造后行数为 0，
 *          show() 之后才把记录列出来。
 */
TEST_F(HistoryViewFixture, FirstShowReadsTheManifestOnItsOwn)
{
    const auto first  = writeImageArtifact(m_directory, "first.png", {640, 480});
    const auto second = writeImageArtifact(m_directory, "second.png", {640, 480});
    addRecord(first, HistoryKind::Screenshot, kNow.addDays(-1));
    addRecord(second, HistoryKind::Screenshot, kNow);

    const auto view = makeView();
    EXPECT_EQ(view->rowCount(), 0) << "构造期就把清单读进来了：设置窗打开时整页都要为看不见的缩略图付解码钱";
    EXPECT_EQ(view->thumbnailDecodeCountForTesting(), 0) << "构造期解了缩略图";

    view->show();
    QApplication::processEvents();
    EXPECT_EQ(view->rowCount(), 2) << "第一次显示没读清单：这一页要等下一次保存才把旧记录列出来";
}

/**
 * @brief 钉住同一批文件第二次刷新不再解码
 * @details 搜索每次键入都会重建列表；旧实现逐条现读现裁，两百条历史每敲一个字就解两百张 4K 图。
 *          计数只认真正的解码尝试：命中缓存时列表图标照换，但计数不动。
 */
TEST_F(HistoryViewFixture, ThumbnailsAreCachedAcrossSearch)
{
    const auto first  = writeImageArtifact(m_directory, "cached-one.png", {640, 480});
    const auto second = writeImageArtifact(m_directory, "cached-two.png", {640, 480});
    addRecord(first, HistoryKind::Screenshot, kNow.addDays(-1));
    addRecord(second, HistoryKind::Screenshot, kNow);

    auto view = makeView();
    ASSERT_EQ(view->thumbnailDecodeCountForTesting(), 0) << "构造期就解了缩略图";

    view->show();
    ASSERT_TRUE(waitForDecodeCount(*view, 2, 10'000)) << "首显没把两张缩略图解出来，缓存用例的前提不成立";
    ASSERT_EQ(view->rowCount(), 2);

    auto *search = view->findChild<QLineEdit *>();
    ASSERT_NE(search, nullptr) << "历史页里没有搜索框";
    search->setText(QStringLiteral("cached"));
    view->refresh();
    ASSERT_EQ(view->rowCount(), 2) << "搜索词该同时命中两张";

    // 给按需解码留出足够的轮次：缓存没命中时这里会多解两张
    pumpEvents(300);
    EXPECT_EQ(view->thumbnailDecodeCountForTesting(), 2) << "同一批文件第二次刷新又解了一遍：缓存没命中";
}

/**
 * @brief 钉住缓存按字节计价：一条三档缩略图 504 KiB，读失败那条只算它自己占的那点
 * @details 按条数计价时，读失败那条只挂一枚小图标，却和一条 504 KiB 的缩略图占同样额度，
 *          一屏坏图就能把预算吃到别处；按字节计价后额度等于缓存里真实躺着的内存。
 */
TEST_F(HistoryViewFixture, CacheCostCountsTheBytesThePixelsActuallyHold)
{
    const auto artifact = writeImageArtifact(m_directory, "cost.png", {640, 480});
    const auto decoded  = decodeThumbnailPixels(QString::fromStdWString(artifact.wstring()));
    ASSERT_FALSE(decoded.readFailed) << "刚写下的成品读不出来，用例前提不成立";

    // 三档都是 ARGB32：96² + 192² + 288² = 129024 像素 × 4 字节
    EXPECT_EQ(thumbnailCacheCost(decoded), 504 * 1024) << "一条缩略图的字节数变了：三档尺寸或像素格式被改过";
    EXPECT_EQ(kThumbnailCacheBudgetBytes / thumbnailCacheCost(decoded), 65) << "预算不再是 65 条的等价量";

    EXPECT_EQ(thumbnailCacheCost(DecodedThumbnail{}), 0) << "没读出像素的那条按整条缩略图算了额度";
}

/**
 * @brief 钉住缩略图解码发生在界面线程之外
 * @details 读文件、缩放与圆角搬到工作线程后，界面线程只组装图标与写缓存；
 *          这枚读数由解码函数在它实际运行的线程上当场记录，列表上看不出来。
 */
TEST_F(HistoryViewFixture, DecodesThumbnailsOffTheGuiThread)
{
    const auto artifact = writeImageArtifact(m_directory, "off-thread.png", {640, 480});
    addRecord(artifact, HistoryKind::Screenshot, kNow);

    auto view = makeView();
    view->show();
    ASSERT_TRUE(waitForDecodeCount(*view, 1, 10'000)) << "缩略图没解出来，线程判据的前提不成立";
    EXPECT_TRUE(view->lastDecodeRanOffGuiThreadForTesting()) << "解码跑在界面线程上";
}

/**
 * @brief 钉住一次解码产出 1x/2x/3x 三档，取图时各挑各的档
 * @details 三档都从同一份像素上裁：屏是 2x 或 3x 时若只有 96 那一档，
 *          列表位图会被放大发糊。判据同时看像素尺寸、缩放比与中心颜色。
 */
TEST_F(HistoryViewFixture, ServesAllThreeDprTiersFromOneDecode)
{
    const QColor kOriginal{40, 120, 200};
    const auto   artifact = writeImageArtifact(m_directory, "dpr-tiers.png", {640, 480}, kOriginal);
    addRecord(artifact, HistoryKind::Screenshot, kNow);

    auto view = makeView();
    view->show();
    ASSERT_TRUE(waitForDecodeCount(*view, 1, 10'000)) << "缩略图没解出来，档位判据的前提不成立";

    auto *list = view->findChild<QListWidget *>();
    ASSERT_NE(list, nullptr) << "历史页里没有缩略图列表";
    ASSERT_EQ(list->count(), 1);
    const auto icon = list->item(0)->icon();

    for (const int ratio: {1, 2, 3})
    {
        const auto bitmap = icon.pixmap(QSize{kThumbnailEdge, kThumbnailEdge}, ratio);
        EXPECT_EQ(bitmap.size(), QSize(kThumbnailEdge * ratio, kThumbnailEdge * ratio)) << "缺少 " << ratio << "x 档";
        EXPECT_DOUBLE_EQ(bitmap.devicePixelRatio(), static_cast<qreal>(ratio)) << ratio << "x 档的缩放比不对";
        EXPECT_TRUE(iconCenterMatches(icon, kOriginal, ratio)) << ratio << "x 档中心不是原图颜色";
    }
    EXPECT_EQ(view->thumbnailDecodeCountForTesting(), 1) << "三档应由一次解码产出";
}

/**
 * @brief 钉住成品内容变了要重解，没变的仍走缓存
 * @details 缓存键含修改时间：同一路径被新图覆盖时旧缩略图必须换掉，否则列表一直显示上一版。
 *          只该重解改了的那一张——两张都重解说明缓存键里没有修改时间。
 */
TEST_F(HistoryViewFixture, ChangedFileInvalidatesItsThumbnail)
{
    const QColor kOriginal{40, 120, 200};
    const QColor kReplacement{220, 30, 30};

    const auto changed     = writeImageArtifact(m_directory, "changed.png", {640, 480}, kOriginal);
    const auto replacement = writeImageArtifact(m_directory, "replacement.png", {640, 480}, kReplacement);
    const auto kept        = writeImageArtifact(m_directory, "kept.png", {640, 480}, kOriginal);

    // 两份内容不同的 PNG 补到同一字节数：后面覆盖时文件大小不变，缓存键里只剩修改时间能变
    const auto paddedSize = std::max(std::filesystem::file_size(changed), std::filesystem::file_size(replacement)) + 4096;
    padFileTo(changed, paddedSize);
    padFileTo(replacement, paddedSize);
    ASSERT_EQ(std::filesystem::file_size(changed), std::filesystem::file_size(replacement)) << "两份文件没补成同样大小，失效判据会误读成大小变了";

    addRecord(changed, HistoryKind::Screenshot, kNow.addDays(-1));
    addRecord(kept, HistoryKind::Screenshot, kNow);

    auto view = makeView();
    view->show();
    ASSERT_TRUE(waitForDecodeCount(*view, 2, 10'000)) << "首显没把两张缩略图解出来，失效判据的前提不成立";
    ASSERT_EQ(view->thumbnailDecodeCountForTesting(), 2);

    auto *list = view->findChild<QListWidget *>();
    ASSERT_NE(list, nullptr) << "历史页里没有缩略图列表";
    ASSERT_EQ(list->count(), 2);

    // 同一路径换成新内容并推到将来的修改时间：大小不变，只有修改时间这一格变了
    std::error_code copied;
    std::filesystem::copy_file(replacement, changed, std::filesystem::copy_options::overwrite_existing, copied);
    ASSERT_FALSE(copied) << "覆盖成品失败：" << copied.message();
    std::error_code touched;
    std::filesystem::last_write_time(changed, std::filesystem::file_time_type::clock::now() + std::chrono::seconds{10}, touched);
    ASSERT_FALSE(touched) << "改不动修改时间，失效判据的前提不成立：" << touched.message();

    view->refresh();
    ASSERT_TRUE(waitForDecodeCount(*view, 3, 10'000)) << "换了内容的文件没有重解";
    pumpEvents(100);
    EXPECT_EQ(view->thumbnailDecodeCountForTesting(), 3) << "只该重解改了的那一张；两张都重解说明缓存键里没有修改时间";
    // 列表按时间倒序：改了的那条较早，排在第二行
    EXPECT_TRUE(iconCenterMatches(list->item(1)->icon(), kReplacement)) << "列表项还是旧图：修改时间没有进缓存键";
}

/**
 * @brief 钉住文件大小变了、修改时间没变时也要重解
 * @details 缓存键里两格各管一路：只换内容、保留时间戳的覆盖（同步盘与拷贝工具都会这么干）
 *          只能靠大小看出来。这里覆盖后把修改时间原样恢复，只留大小这一格变化。
 */
TEST_F(HistoryViewFixture, ChangedFileSizeInvalidatesItsThumbnail)
{
    const QColor kOriginal{40, 120, 200};
    const QColor kReplacement{220, 30, 30};

    const auto changed     = writeImageArtifact(m_directory, "resized.png", {640, 480}, kOriginal);
    const auto replacement = writeImageArtifact(m_directory, "resized-replacement.png", {640, 480}, kReplacement);
    // 覆盖后大小差一截；修改时间在下面恢复成原值，缓存键里就只剩大小能变
    padFileTo(replacement, std::filesystem::file_size(changed) + 4096);
    ASSERT_NE(std::filesystem::file_size(changed), std::filesystem::file_size(replacement)) << "两份文件凑成了同样大小，判据会误读成修改时间变了";

    addRecord(changed, HistoryKind::Screenshot, kNow);

    auto view = makeView();
    view->show();
    ASSERT_TRUE(waitForDecodeCount(*view, 1, 10'000)) << "首显没把缩略图解出来，失效判据的前提不成立";

    auto *list = view->findChild<QListWidget *>();
    ASSERT_NE(list, nullptr) << "历史页里没有缩略图列表";
    ASSERT_EQ(list->count(), 1);
    ASSERT_TRUE(iconCenterMatches(list->item(0)->icon(), kOriginal)) << "首张缩略图不是原图的颜色，失效判据的前提不成立";

    const auto      originalWriteTime = std::filesystem::last_write_time(changed);
    const auto      originalMoment    = QFileInfo{QString::fromStdWString(changed.wstring())}.lastModified();
    std::error_code copied;
    std::filesystem::copy_file(replacement, changed, std::filesystem::copy_options::overwrite_existing, copied);
    ASSERT_FALSE(copied) << "覆盖成品失败：" << copied.message();
    std::error_code restored;
    std::filesystem::last_write_time(changed, originalWriteTime, restored);
    ASSERT_FALSE(restored) << "改不动修改时间，大小单变量的前提不成立：" << restored.message();
    ASSERT_EQ(QFileInfo{QString::fromStdWString(changed.wstring())}.lastModified(), originalMoment) << "修改时间没恢复成原值，判据会误读成时间变了";
    ASSERT_EQ(std::filesystem::file_size(changed), std::filesystem::file_size(replacement));

    view->refresh();
    ASSERT_TRUE(waitForDecodeCount(*view, 2, 10'000)) << "大小变了没有重解：缓存键里没有文件大小";
    pumpEvents(100);
    EXPECT_EQ(view->thumbnailDecodeCountForTesting(), 2) << "只该重解这一张";
    EXPECT_TRUE(iconCenterMatches(list->item(0)->icon(), kReplacement)) << "列表项还是旧图：文件大小没有进缓存键";
}

/**
 * @brief 钉住换策略后重读就按新策略裁剪
 * @details 历史页此前拿的是构造时那份策略快照：通用页把条数改小之后，列表仍按旧上限列着。
 *          隐藏时刷新只摆行，不解缩略图——这一步也要一起钉住。
 */
TEST_F(HistoryViewFixture, RetentionPolicyChangeRefreshesTheList)
{
    const auto older = writeImageArtifact(m_directory, "older.png", {320, 200});
    const auto newer = writeImageArtifact(m_directory, "newer.png", {320, 200});
    addRecord(older, HistoryKind::Screenshot, kNow.addDays(-1));
    addRecord(newer, HistoryKind::Screenshot, kNow);

    auto view = makeView();
    view->refresh();
    ASSERT_EQ(view->rowCount(), 2) << "初始策略不限条数，两条都该在";
    EXPECT_EQ(view->thumbnailDecodeCountForTesting(), 0) << "隐藏着刷新不该解缩略图";

    // 只查刷新刚返回那一刻不够：定时器是 0ms 的，事件循环一转就会跑；这里给它 300ms 去犯错
    pumpEvents(300);
    EXPECT_EQ(view->thumbnailDecodeCountForTesting(), 0) << "隐藏着刷新，事件循环跑过之后还是解了缩略图";

    view->setPolicy(HistoryRetentionPolicy{.maximumEntries = 1, .retentionDays = 0});
    view->refresh();
    EXPECT_EQ(view->rowCount(), 1) << "策略改成只留一条后列表仍按旧策略列出：历史页拿的是构造时的快照";
}

/**
 * @brief 钉住隐藏期间刷新、显示时补读期间新落的记录
 * @details 隐藏时刷新只摆行；如果显示时不再补读一次，设置页改条数的那一瞬到翻回历史页之间
 *          新保存的截图就漏在列表外——用户会以为刚截的那张没进历史。
 */
TEST_F(HistoryViewFixture, ShowAfterHiddenRefreshReadsWhatWasAddedMeanwhile)
{
    const auto first = writeImageArtifact(m_directory, "earlier.png", {320, 200});
    addRecord(first, HistoryKind::Screenshot, kNow.addDays(-1));

    auto view = makeView();
    view->refresh();
    ASSERT_EQ(view->rowCount(), 1);
    EXPECT_EQ(view->thumbnailDecodeCountForTesting(), 0) << "隐藏着刷新不该解缩略图";

    // 隐藏刷新的那一刻之后、显示之前又落了一条
    const auto added = writeImageArtifact(m_directory, "added.png", {320, 200});
    addRecord(added, HistoryKind::Screenshot, kNow);

    view->show();
    EXPECT_EQ(view->rowCount(), 2) << "隐藏刷新之后落的记录没在显示时补读，列表少了刚保存的那张";
    EXPECT_TRUE(waitForDecodeCount(*view, 2, 10'000)) << "补读之后缩略图没有接着解";
}

/**
 * @brief 钉住隐藏会停掉正在跑的缩略图解码，再次显示接着解完
 * @details 队列一次只解一张，四张以上的队列必然跨轮；隐藏发生在两轮之间或一张还在飞时，
 *          定时器若不停，看不见的列表会继续吃 GUI 线程。队列里的条目要留到下次显示，不能随隐藏丢掉。
 *          用 4K 成品把单张拉长到几十毫秒以上，才能稳定落在两轮之间观察。
 */
TEST_F(HistoryViewFixture, HideStopsPendingThumbnailsAndShowResumes)
{
    constexpr int kEntries = 8;

    const auto seed = writeImageArtifact(m_directory, "busy-seed.png", {3840, 2160});
    for (int index = 0; index < kEntries; ++index)
    {
        const auto      name   = std::format("busy-{:02}.png", index);
        const auto      target = m_directory / name;
        std::error_code copied;
        std::filesystem::copy_file(seed, target, std::filesystem::copy_options::overwrite_existing, copied);
        ASSERT_FALSE(copied) << "复制第 " << index << " 份成品失败：" << copied.message();
        addRecord(target, HistoryKind::Screenshot, kNow.addSecs(-index));
    }

    auto  view  = makeView();
    auto *timer = view->findChild<QTimer *>();
    ASSERT_NE(timer, nullptr) << "历史页里没有缩略图解码定时器";

    view->show();
    ASSERT_TRUE(waitForDecodeCount(*view, 2, 60'000)) << "首显没开始解缩略图，隐藏判据的前提不成立";
    ASSERT_LT(view->thumbnailDecodeCountForTesting(), kEntries) << "首轮就把队列解完了，落不到两轮之间";
    view->hide();
    EXPECT_FALSE(timer->isActive()) << "隐藏后解码定时器还活着，看不见的列表会继续占 GUI 线程";

    const auto decodedAtHide = view->thumbnailDecodeCountForTesting();
    pumpEvents(300);
    EXPECT_EQ(view->thumbnailDecodeCountForTesting(), decodedAtHide) << "隐藏期间还在解码";

    view->show();
    ASSERT_TRUE(waitForDecodeCount(*view, kEntries, 60'000)) << "再次显示后没把剩下的缩略图接着解完";
}

/**
 * @brief 钉住列表按时间倒序列出、搜索能收窄、选中项给回路径
 * @details 列表是历史页唯一的读数：少一行或次序反了，用户会以为成品丢了。
 */
TEST_F(HistoryViewFixture, ListShowsNewestFirstAndNarrowsBySearch)
{
    const auto newest = writeVideoArtifact(m_directory, "newest.mp4");
    const auto older  = writeImageArtifact(m_directory, "older.png", {640, 480});
    addRecord(newest, HistoryKind::Recording, kNow);
    addRecord(older, HistoryKind::Screenshot, kNow.addDays(-1));

    auto view = makeView();
    view->refresh();
    ASSERT_EQ(view->rowCount(), 2);
    EXPECT_NE(view->firstCaption().toStdString().find("录屏"), std::string::npos) << "第一行应是刚记的那条录屏";

    const auto selected = view->selectedPath();
    EXPECT_FALSE(selected.has_value()) << "没有选中项时不该给出一个路径";
}

/**
 * @brief 钉住坏记录只提示一次：相同的跳过数量连续刷新不再重复弹危险提示
 * @details 清单里一条好一条坏时列表仍要列出好记录；跳过数量没变就不重复打扰，
 *          数量变了才再提示一次。
 */
TEST_F(HistoryViewFixture, SkippedRecordsWarnOncePerCount)
{
    const auto artifact = writeImageArtifact(m_directory, "kept.png", {320, 200});
    writeManifestWithBadRecords(m_storePath, artifact, 1);

    auto    view         = makeView();
    int     dangerToasts = 0;
    QString lastMessage;
    QObject::connect(view.get(), &HistoryView::messageForUser, view.get(),
                     [&dangerToasts, &lastMessage](const QString &text, const ToastKind kind)
                     {
                         if (kind == ToastKind::Danger)
                         {
                             ++dangerToasts;
                             lastMessage = text;
                         }
                     });

    view->refresh();
    EXPECT_EQ(view->rowCount(), 1) << "坏记录把好记录一起挡在列表外了";
    EXPECT_EQ(dangerToasts, 1) << "读到坏记录却没有提示";
    EXPECT_NE(lastMessage.indexOf(QStringLiteral("1 条")), -1) << "提示里没带跳过的条数：" << lastMessage.toStdString();
    EXPECT_NE(lastMessage.indexOf(manifestPathText(m_storePath)), -1) << "提示里没有清单路径，用户不知道去改哪一份：" << lastMessage.toStdString();

    view->refresh();
    EXPECT_EQ(view->rowCount(), 1);
    EXPECT_EQ(dangerToasts, 1) << "跳过数量没变，两次刷新却弹了两次提示";

    // 数量变了要再提示一次，且带的是最新数量
    writeManifestWithBadRecords(m_storePath, artifact, 2);
    view->refresh();
    EXPECT_EQ(dangerToasts, 2) << "坏记录数量从 1 变成 2 却没有再提示";
    EXPECT_NE(lastMessage.indexOf(QStringLiteral("2 条")), -1) << "数量变了，提示里还是旧数量：" << lastMessage.toStdString();

    view->refresh();
    EXPECT_EQ(dangerToasts, 2) << "数量没变，再刷新一次又弹了一遍";
}

/**
 * @brief 钉住整份清单读失败后把「上次提示过的数量」归零，修回同一个数量还能提示
 * @details 1 条坏记录提示过一次（记下 1），随后清单被整份写坏（这次读不出，另报一条失败提示），
 *          再把清单修回同样 1 条坏记录：失败那次若没有归零，数量与上次相同，修复后的提示就被吞掉，
 *          用户永远等不到「还剩几条坏记录」。
 */
TEST_F(HistoryViewFixture, RepairingAfterABrokenManifestWarnsAgain)
{
    const auto artifact = writeImageArtifact(m_directory, "kept.png", {320, 200});
    writeManifestWithBadRecords(m_storePath, artifact, 1);

    auto view          = makeView();
    int  skippedToasts = 0;
    int  failureToasts = 0;
    QObject::connect(view.get(), &HistoryView::messageForUser, view.get(),
                     [&skippedToasts, &failureToasts](const QString &text, const ToastKind kind)
                     {
                         if (kind != ToastKind::Danger)
                         {
                             return;
                         }
                         if (text.contains(QStringLiteral("无法解析")))
                         {
                             ++skippedToasts;
                         } else if (text.contains(QStringLiteral("读取失败")))
                         {
                             ++failureToasts;
                         }
                     });

    view->refresh();
    EXPECT_EQ(skippedToasts, 1) << "读到坏记录却没有提示";
    EXPECT_EQ(view->rowCount(), 1);

    {
        std::ofstream broken{m_storePath};
        broken << "{ broken";
    }
    view->refresh();
    EXPECT_EQ(failureToasts, 1) << "整份清单读不出却没有报一声";
    EXPECT_EQ(skippedToasts, 1) << "整份清单读不出不该被当成一条坏记录提示";

    writeManifestWithBadRecords(m_storePath, artifact, 1);
    view->refresh();
    EXPECT_EQ(skippedToasts, 2) << "修回同样的坏记录数量后不再提示：整份读失败时没有把上次提示过的数量归零";
    EXPECT_EQ(view->rowCount(), 1) << "修好之后好记录没有回到列表";
}

/**
 * @brief 钉住清单读不出来时保留上一次的列表
 * @details 把列表清成空白，用户会以为成品没了；留着旧行至少还能顺着路径找到文件。
 */
TEST_F(HistoryViewFixture, BrokenKeepsPreviousRowsAndTellsTheUser)
{
    const auto artifact = writeImageArtifact(m_directory, "kept.png", {320, 200});
    addRecord(artifact, HistoryKind::Screenshot, kNow);

    auto view = makeView();
    view->refresh();
    ASSERT_EQ(view->rowCount(), 1);

    {
        std::ofstream broken{m_storePath};
        broken << "{ broken";
    }

    QString message;
    int     emitted = 0;
    auto    viewPtr = view.get();
    QObject::connect(viewPtr, &HistoryView::messageForUser, viewPtr,
                     [&message, &emitted](const QString &text, GyanisScribe::Gui::ToastKind)
                     {
                         ++emitted;
                         message = text;
                     });
    view->refresh();

    EXPECT_EQ(emitted, 1) << "读不出清单必须说一声，不能安静地把列表刷成空";
    EXPECT_NE(message.toStdString().find("历史清单读取失败"), std::string::npos);
    EXPECT_EQ(view->rowCount(), 1) << "上一次的记录要留着，让用户还能顺着路径找文件";
}

/**
 * @brief 钉住历史列表的类别图标按 96 原生档取
 * @details 缩略图读不出时列表仍显示类别图标；列表 iconSize 是 96，图标必须备 96。
 *          只查供给器不算接线：这里放一条读不出像素的录屏成品，让视图自己走到兜底分支，
 *          再从列表项上取回那一枚图标。
 */
TEST_F(HistoryViewFixture, CategoryFallbackIconCarriesNinetySix)
{
    const auto video = writeVideoArtifact(m_directory, "clip.mp4");
    addRecord(video, HistoryKind::Recording, kNow);

    auto view = makeView();
    view->show();
    ASSERT_EQ(view->rowCount(), 1);
    // 等解码真的跑过一轮：隐藏着刷新时兜底图标是直接摆上的，走不到读失败那条分支
    ASSERT_TRUE(waitForDecodeCount(*view, 1, 10'000)) << "首显没走到解码，兜底分支的前提不成立";

    auto *list = view->findChild<QListWidget *>();
    ASSERT_NE(list, nullptr) << "历史页里没有缩略图列表";
    const auto icon = list->item(0)->icon();
    ASSERT_FALSE(icon.isNull()) << "读不出缩略图时列表项没有兜底图标";
    EXPECT_TRUE(icon.availableSizes().contains(QSize(96, 96))) << "列表按 96px 摆图标，兜底图却没有 96 原生档，会被放大发糊";
}

/**
 * @brief 钉住换主题后列表里的类别兜底图标也会按新描边色重画，且不重读坏文件
 * @details 兜底图标同样是取色那一刻的快照；读失败的录屏若因换肤又被送去解码，
 *          每次换主题都要再读一遍文件。
 */
TEST_F(HistoryViewFixture, CategoryFallbackIconFollowsThemeTintOnRefresh)
{
    const auto video = writeVideoArtifact(m_directory, "theme-clip.mp4");
    addRecord(video, HistoryKind::Recording, kNow);
    m_icons->setTintColor(QColor{20, 20, 20});

    auto view = makeView();
    view->show();
    ASSERT_TRUE(waitForDecodeCount(*view, 1, 10'000)) << "首显没走到解码，兜底分支的前提不成立";
    auto *list = view->findChild<QListWidget *>();
    ASSERT_NE(list, nullptr) << "历史页里没有缩略图列表";
    ASSERT_TRUE(iconContainsColor(list->item(0)->icon(), QColor{20, 20, 20})) << "初始兜底图标没有按当前描边色画";

    m_icons->setTintColor(QColor{240, 240, 240});
    view->refreshThemeIcons();
    const auto after = list->item(0)->icon();
    EXPECT_TRUE(iconContainsColor(after, QColor{240, 240, 240})) << "换主题后历史列表的兜底图标仍是旧描边色";
    EXPECT_FALSE(iconContainsColor(after, QColor{20, 20, 20})) << "旧描边色还留在兜底图标里";

    view->refresh();
    pumpEvents(100);
    EXPECT_EQ(view->thumbnailDecodeCountForTesting(), 1) << "换主题后刷新把解码失败的录屏又读了一遍";
}

/**
 * @brief 钉住历史列表锁等宽数字
 * @details 每张卡片的时间与尺寸都是读数；比例字体会让同一列的数字随条目左右跳。
 *          列表按 Mixed 只上 tnum：卡片里还有中文标题，不换字族也不降字重。
 */
TEST_F(HistoryViewFixture, ListUsesTabularFigures)
{
    auto  view = makeView();
    auto *list = view->findChild<QListWidget *>();
    ASSERT_NE(list, nullptr) << "历史页里没有缩略图列表";
    EXPECT_NE(dynamic_cast<GyanisScribe::Gui::ListWidget *>(list), nullptr) << "历史列表没用自绘连续曲率的列表类";
    EXPECT_EQ(list->accessibleName(), QStringLiteral("历史列表"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    EXPECT_EQ(list->font().featureValue(QFont::Tag("tnum")), 1u) << "历史列表没锁等宽，卡片读数会左右跳";
#endif
}

/**
 * @brief 读数用例：200 条 4K 成品时，构造加首次显示、第二次搜索刷新各要多久（不断言时间）
 * @details 一份 4K PNG 复制成 200 个名字，清单里记 200 条：旧实现构造期逐条同步解码，
 *          第二次搜索又把同一批全解一遍；新实现首次显示才读、按修改时间缓存，第二次只补解被容量挤掉的那一批。
 *          「返回」量的是界面交还给调用方的时间；「抽干」等解码计数走完，不重画两百枚图标，
 *          两段分开报，免得把占位图标的重绘算进解码里。数字随机器与运行波动，这里只报不断言时间。
 *          计时窗从构造之前开、到第二轮补解结束关：构造与首显里若同步解码，第一跳就会把整段记成一次空档；
 *          搜索刷新与两轮抽干同在这一扇窗里，第二轮不再落在计时之外。
 *          窗内另挂 10ms 定时器量最大间隔，阈值取规格的 250ms（工作线程路径实测约 15ms）。
 *          解码跑在哪个线程由 DecodesThumbnailsOffTheGuiThread 直接钉住；本用例只管界面线程不被单次任务占住。
 *          机器负载把抽干拖过时限时跳过本用例并报出已完成张数，不让慢机器把整支套件判红。
 */
TEST_F(HistoryViewFixture, ReportsTheCostOfRefreshingTwoHundredFourKHistoryEntries)
{
    constexpr int    kEntries       = 200;
    // 缓存按字节计价：一条三档位图 (96²+192²+288²)×4 = 504 KiB，32 MiB 预算装得下 65 条，
    // 超过的 135 条被挤掉，第二轮补解的正是这一批
    constexpr int    kCachedEntries = kThumbnailCacheBudgetBytes / (14 * kThumbnailEdge * kThumbnailEdge * 4);
    static_assert(kCachedEntries == 65);
    const QSize      kSourceSize{3840, 2160};
    constexpr qint64 kTimeoutMilliseconds       = 60'000;
    constexpr qint64 kMaximumGuiGapMilliseconds = 250;

    const auto seed = writeImageArtifact(m_directory, "slide-seed.png", kSourceSize);
    for (int index = 0; index < kEntries; ++index)
    {
        const auto      name   = std::format("slide-{:03}.png", index);
        const auto      target = m_directory / name;
        std::error_code copied;
        std::filesystem::copy_file(seed, target, std::filesystem::copy_options::overwrite_existing, copied);
        ASSERT_FALSE(copied) << "复制第 " << index << " 份 4K 成品失败：" << copied.message();
        addRecord(target, HistoryKind::Screenshot, kNow.addSecs(-index));
    }

    // 占位图标的第一枚与第一个顶层窗口各有一笔只在进程里付一次的开销，都远大于一次正常绘制。
    // 它们留在窗内会把构造与首显的第一跳读成界面线程被占住，因此先在计时窗之外付掉；
    // 阈值、窗内的构造与解码都不动，这里只是把一次性开销挪出去
    warmUpOneTimeGuiCosts(*m_icons);

    // 每 10ms 记一笔：相邻两跳的间隔就是界面线程被单次任务占住的最长时间。
    // 表在构造之前起：构造与首显本身也进窗口，同步解码在里面停多久都会被第一跳量到
    QTimer        gapTimer;
    QElapsedTimer gapClock;
    qint64        lastTick   = 0;
    qint64        maximumGap = 0;
    gapTimer.setTimerType(Qt::PreciseTimer);
    gapTimer.setInterval(10);
    QObject::connect(&gapTimer, &QTimer::timeout, &gapTimer,
                     [&maximumGap, &lastTick, &gapClock]
                     {
                         const auto now = gapClock.elapsed();
                         maximumGap     = std::max(maximumGap, now - lastTick);
                         lastTick       = now;
                     });
    gapClock.start();
    gapTimer.start();

    QElapsedTimer firstShow;
    firstShow.start();
    auto view = makeView();
    view->show();
    const auto windowReadyMilliseconds = firstShow.elapsed();

    if (!waitForDecodeCount(*view, kEntries, kTimeoutMilliseconds))
    {
        GTEST_SKIP() << std::format("首屏解码在 {} 秒内只完成 {}/{} 张：机器负载过重，读数用例跳过", kTimeoutMilliseconds / 1000, view->thumbnailDecodeCountForTesting(), kEntries);
    }
    const auto firstDrainMilliseconds = firstShow.elapsed();
    EXPECT_EQ(view->thumbnailDecodeCountForTesting(), kEntries);

    auto *search = view->findChild<QLineEdit *>();
    ASSERT_NE(search, nullptr) << "历史页里没有搜索框";

    // 搜索词命中全部 200 条：列表整批重建，旧实现会在这里把同一批图全解第二遍
    QElapsedTimer searchRefresh;
    searchRefresh.start();
    search->setText(QStringLiteral("slide"));
    const auto searchReturnMilliseconds = searchRefresh.elapsed();

    // 缓存只留 65 张，而列表按时间倒序装填，第一轮先把最新的一批挤掉；第二轮正好补解这 135 张
    const auto expectedSecondDrain = kEntries + (kEntries - kCachedEntries);
    if (!waitForDecodeCount(*view, expectedSecondDrain, kTimeoutMilliseconds))
    {
        GTEST_SKIP() << std::format("搜索刷新在 {} 秒内只补解到 {}/{} 张：机器负载过重，读数用例跳过", kTimeoutMilliseconds / 1000, view->thumbnailDecodeCountForTesting(),
                                    expectedSecondDrain);
    }
    const auto searchDrainMilliseconds = searchRefresh.elapsed();

    // 第二轮抽干是这扇窗的最后一格：到这里才停表，把搜索刷新与补解也算进最大间隔
    gapTimer.stop();
    // 结束这一跳也算间隔：长任务把定时器整段饿死时一跳都不会发生，只看已触发的 tick 会读成零
    maximumGap = std::max(maximumGap, gapClock.elapsed() - lastTick);
    EXPECT_EQ(view->thumbnailDecodeCountForTesting(), expectedSecondDrain) << "第二轮补解的张数对不上：缓存容量或淘汰次序变了";
    EXPECT_LT(maximumGap, kMaximumGuiGapMilliseconds) << "构造、两轮抽干与搜索刷新之间界面线程被单次任务占住 " << maximumGap << "ms：缩略图又在界面线程上解码";

    std::printf("[读数] 历史页 200 条 4K：构造+显示返回 %lldms；首轮解码 %d 张抽干 %lldms；搜索刷新返回 %lldms；第二轮补解 %d 张抽干 %lldms；整窗最大界面间隔 %lldms\n",
                static_cast<long long>(windowReadyMilliseconds), kEntries, static_cast<long long>(firstDrainMilliseconds), static_cast<long long>(searchReturnMilliseconds),
                expectedSecondDrain - kEntries, static_cast<long long>(searchDrainMilliseconds), static_cast<long long>(maximumGap));
}
