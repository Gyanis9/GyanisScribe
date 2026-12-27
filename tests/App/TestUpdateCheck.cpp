// 检查更新的判据既落在纯函数上（解析 GitHub 的 latest 回应、拿本机版本与它比），
// 也落在 UpdateChecker 的收场时序上：网络入口换成离线替身，CI 不依赖 GitHub 的可用性与限额。

#include "App/UpdateCheck.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QCryptographicHash>
#include <QCoreApplication>
#include <QFile>
#include <QIODevice>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QString>
#include <QTemporaryDir>
#include <QUrl>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using GyanisScribe::App::failureMessageFor;
using GyanisScribe::App::failureVerdictFor;
using GyanisScribe::App::parseLatestRelease;
using GyanisScribe::App::UpdateAsset;
using GyanisScribe::App::UpdateDownloader;
using GyanisScribe::App::UpdateRelease;
using GyanisScribe::App::UpdateChecker;
using GyanisScribe::App::UpdateVerdict;
using GyanisScribe::App::verdictFor;

namespace
{
    /**
     * @brief 离线回应替身：给什么字节、报什么错、HTTP 几号都由用例在放行前摆好
     * @details 只覆写 QNetworkReply 的读与取消两处虚函数；结束时按 Qt 的规矩先 setFinished(true)
     *          再发 finished，这样接在上面的检查器走的是与真回应完全同一条路。
     */
    class FakeReply final : public QNetworkReply
    {
    public:
        explicit FakeReply(const QByteArray &payload = {}, QNetworkReply::NetworkError error = QNetworkReply::NoError, int httpStatus = 200, QObject *parent = nullptr) :
            QNetworkReply(parent), m_payload(payload), m_available(0)
        {
            setAttribute(QNetworkRequest::HttpStatusCodeAttribute, httpStatus);
            open(ReadOnly | Unbuffered);
            if (error != QNetworkReply::NoError)
            {
                setError(error, QStringLiteral("替身报的错"));
            }
        }

        void abort() override
        {
            if (isFinished())
            {
                return;
            }
            m_aborted = true;
            setError(QNetworkReply::OperationCanceledError, QStringLiteral("替身：回应被取消"));
            setFinished(true);
            emit finished();
        }

        [[nodiscard]] qint64 bytesAvailable() const override
        {
            return (m_available - m_offset) + QNetworkReply::bytesAvailable();
        }

        [[nodiscard]] bool isSequential() const override
        {
            return true;
        }

        /// 把这一条回应按真实回应的次序收场
        void finish()
        {
            if (isFinished())
            {
                return;
            }
            m_available = static_cast<qint64>(m_payload.size());
            if (m_available > m_offset)
            {
                emit readyRead();
            }
            setFinished(true);
            emit finished();
        }

        /// 让回应只交出接下来的一小段：模拟分块到达，readyRead 只覆盖已经到达的字节
        void deliver(const qint64 count)
        {
            if (isFinished() || count <= 0)
            {
                return;
            }
            m_available = std::min<qint64>(static_cast<qint64>(m_payload.size()), m_available + count);
            if (m_available > m_offset)
            {
                emit readyRead();
            }
        }

        [[nodiscard]] bool aborted() const noexcept
        {
            return m_aborted;
        }

    protected:
        [[nodiscard]] qint64 readData(char *data, const qint64 maxSize) override
        {
            const qint64 left = m_available - m_offset;
            const qint64 take = std::min(left, maxSize);
            if (take <= 0)
            {
                return -1;
            }
            std::copy_n(m_payload.constData() + m_offset, take, data);
            m_offset += take;
            return take;
        }

    private:
        QByteArray m_payload;
        qint64     m_offset  = 0;
        qint64     m_available = 0;
        bool       m_aborted = false;
    };

    /**
     * @brief 离线网络入口：不碰真网卡，每次 get() 摆一条现成的回应并记下请求头
     */
    class FakeNetwork final : public QNetworkAccessManager
    {
    public:
        void queueReply(const QByteArray &payload = {}, QNetworkReply::NetworkError error = QNetworkReply::NoError, int httpStatus = 200)
        {
            m_queued.push_back(std::tuple{payload, error, httpStatus});
        }

        /// 当前还挂在管理器里、尚未析构的回应数
        [[nodiscard]] int aliveReplies() const
        {
            return static_cast<int>(findChildren<QNetworkReply *>().size());
        }

        [[nodiscard]] const QNetworkRequest &lastRequest() const noexcept
        {
            return m_lastRequest;
        }

    protected:
        QNetworkReply *createRequest(Operation, const QNetworkRequest &request, QIODevice *) override
        {
            m_lastRequest = request;
            if (m_queued.empty())
            {
                ADD_FAILURE() << "检查器发了一次用例没摆好回应的请求";
                return new FakeReply({}, QNetworkReply::UnknownNetworkError, 0, this);
            }
            const auto [payload, error, status] = m_queued.front();
            m_queued.pop_front();
            auto *reply = new FakeReply(payload, error, status, this);
            m_replies.push_back(reply);
            return reply;
        }

    public:
        std::vector<FakeReply *> replies() const
        {
            return m_replies;
        }

    private:
        std::deque<std::tuple<QByteArray, QNetworkReply::NetworkError, int>> m_queued;
        std::vector<FakeReply *>                                                m_replies;
        QNetworkRequest                                                         m_lastRequest;
    };

    /// 一个进程只能有一个 QCoreApplication：整套离线检查器用例共用一个
    class UpdateCheckerFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestUpdateCheck";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QCoreApplication>(argumentCount, arguments);
            // 给本机一个读得出来的版本号：否则每个回应的判定都落在「无法读取本机版本号」那档
            QCoreApplication::setApplicationVersion(QStringLiteral("0.0.1"));
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }

        static std::unique_ptr<QCoreApplication> application;
    };

    std::unique_ptr<QCoreApplication> UpdateCheckerFixture::application;
} // namespace

/**
 * @brief 钉住能从 latest 回应里取出标签与发布页
 */
TEST(UpdateReleaseParsing, ReadsTagAndPageFromTheLatestPayload)
{
    const auto payload = QByteArray{R"({"tag_name":"v0.0.2","html_url":"https://github.com/Gyanis9/GyanisScribe/releases/tag/v0.0.2","name":"0.0.2"})"};

    const auto parsed = parseLatestRelease(payload);
    ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
    EXPECT_EQ(parsed->tagName, QStringLiteral("v0.0.2"));
    EXPECT_EQ(parsed->pageUrl, QStringLiteral("https://github.com/Gyanis9/GyanisScribe/releases/tag/v0.0.2"));
}

/**
 * @brief 钉住四种读不出来的回应各自给一句可操作的话
 * @details 中间被代理换成登录页、仓库还没有发布、响应缺字段——这三种在用户那儿长得一样
 *          （都是「点了没反应」），所以拒因要分得开，且都说清下一步去哪看。
 */
TEST(UpdateReleaseParsing, RejectsPayloadsWithoutTagOrPage)
{
    EXPECT_FALSE(parseLatestRelease(QByteArray{"[]"}).has_value()) << "数组不是一份发布信息";
    EXPECT_FALSE(parseLatestRelease(QByteArray{"<html>被中间设备换成了登录页</html>"}).has_value()) << "不是 JSON 要当场拒";

    const auto noTag = parseLatestRelease(QByteArray{R"({"html_url":"https://example.invalid"})"});
    ASSERT_FALSE(noTag.has_value());
    EXPECT_NE(noTag.error().message.find("版本标签"), std::string::npos) << "要说清缺的是哪一项";

    const auto noPage = parseLatestRelease(QByteArray{R"({"tag_name":"v1.0.0"})"});
    ASSERT_FALSE(noPage.has_value());
    EXPECT_NE(noPage.error().message.find("发布页"), std::string::npos);
}

/**
 * @brief 钉住「有新版本」给链接、「一样或更新」不给
 * @details 本机比远端新是开发中的构建常有的形状，那种不该提示用户去升级。
 */
TEST(UpdateVerdict, NewerTagTurnsIntoALinkWhileSameOrOlderDoNot)
{
    const UpdateRelease newer{.tagName = QStringLiteral("v0.0.2"), .pageUrl = QStringLiteral("https://github.com/Gyanis9/GyanisScribe/releases/tag/v0.0.2")};

    const auto fresh = verdictFor(QStringLiteral("0.0.1"), newer);
    EXPECT_TRUE(fresh.hasNewer);
    EXPECT_EQ(fresh.link, newer.pageUrl) << "有新版本时要给出能点的地址";
    EXPECT_NE(fresh.message.indexOf(QStringLiteral("0.0.2")), -1) << "文案里要写清是哪一个版本";

    const auto same = verdictFor(QStringLiteral("0.0.2"), newer);
    EXPECT_FALSE(same.hasNewer);
    EXPECT_TRUE(same.link.isEmpty()) << "已经是最新时不该再摆一个下载链接";

    const auto ahead = verdictFor(QStringLiteral("0.1.0"), newer);
    EXPECT_FALSE(ahead.hasNewer) << "本机版本比远端新（开发构建）不该提示升级";
}

/**
 * @brief 钉住版本号读不出来时「不比」而不是猜一个结果
 * @details 标签写法在 GitHub 上不止一种：前面带 v、带空白都要认；认不出的就说认不出。
 */
TEST(UpdateVerdict, UnreadableVersionsSaySoInsteadOfGuessing)
{
    const auto badRunning = verdictFor(QStringLiteral("dev-build"), UpdateRelease{.tagName = QStringLiteral("v1.0.0"), .pageUrl = QStringLiteral("https://example.invalid")});
    EXPECT_FALSE(badRunning.hasNewer);
    EXPECT_NE(badRunning.message.indexOf(QStringLiteral("无法读取")), -1);

    const auto badTag = verdictFor(QStringLiteral("0.0.1"), UpdateRelease{.tagName = QStringLiteral("发布二号"), .pageUrl = QStringLiteral("https://example.invalid")});
    EXPECT_FALSE(badTag.hasNewer);
    EXPECT_NE(badTag.message.indexOf(QStringLiteral("无法读取")), -1);

    const auto tolerant = verdictFor(QStringLiteral("0.0.1"), UpdateRelease{.tagName = QStringLiteral(" V0.0.2 "), .pageUrl = QStringLiteral("https://example.invalid")});
    EXPECT_TRUE(tolerant.hasNewer) << "大写 V 与首尾空白都是常见写法，该认";
}

/**
 * @brief 钉住三条常见失败各给一句能照做的话，且不把 Qt 的英文原句摆给用户
 * @details 私有仓库与「还没发布过正式版」在未鉴权的接口上是同一个 404，文案要把两种都说上，
 *          并给出「去发布页看」这条替代做法。
 */
TEST(UpdateFailureText, NamesTheCommonCasesAndStaysChinese)
{
    const auto notFound = failureMessageFor(QNetworkReply::ContentNotFoundError, 404);
    EXPECT_NE(notFound.indexOf(QStringLiteral("404")), -1);
    EXPECT_NE(notFound.indexOf(QStringLiteral("发布页")), -1) << "要说清下一步去哪看";

    const auto denied = failureMessageFor(QNetworkReply::ContentAccessDenied, 403);
    EXPECT_NE(denied.indexOf(QStringLiteral("403")), -1) << "限流那一档要带上状态码，便于用户自己和 GitHub 的记录对上";

    const auto offline = failureMessageFor(QNetworkReply::HostNotFoundError, 0);
    EXPECT_NE(offline.indexOf(QStringLiteral("域名解析失败")), -1) << "网络类要给可读的原因名，而不是一个枚举数字";

    for (const auto &message: {notFound, denied, offline})
    {
        EXPECT_EQ(message.indexOf(QStringLiteral("Error")), -1) << "把 Qt 的英文原句交出去：" << message.toStdString();
    }
}

/**
 * @brief 钉住网络失败这一路交回的是中文判定与发布页
 * @details 产出路径原来直接用 Qt 的英文 errorString 拼给用户的话，failureMessageFor
 *          只被用例叫过。这里钉住两者共用的那个纯函数：正文能照做，链接指向发布页，
 *          状态码原样带进文案。
 */
TEST(UpdateFailureText, FailureVerdictUsesTheChineseMessageAndReleasePage)
{
    const auto offline = failureVerdictFor(QNetworkReply::HostNotFoundError, 0);
    EXPECT_FALSE(offline.hasNewer);
    EXPECT_NE(offline.message.indexOf(QStringLiteral("域名解析失败")), -1) << offline.message.toStdString();
    EXPECT_FALSE(offline.link.isEmpty()) << "失败时也要给出发布页，用户才有替代做法";
    EXPECT_TRUE(offline.link.startsWith(QStringLiteral("https://"))) << offline.link.toStdString();

    const auto denied = failureVerdictFor(QNetworkReply::ContentAccessDenied, 403);
    EXPECT_NE(denied.message.indexOf(QStringLiteral("403")), -1) << denied.message.toStdString();

    for (const auto error: {QNetworkReply::TimeoutError, QNetworkReply::HostNotFoundError, QNetworkReply::ConnectionRefusedError, QNetworkReply::RemoteHostClosedError})
    {
        const auto verdict = failureVerdictFor(error, 0);
        EXPECT_NE(verdict.message.indexOf(QStringLiteral("发布页")), -1) << "没说下一步去哪看：" << verdict.message.toStdString();
        EXPECT_EQ(verdict.message.indexOf(QStringLiteral("Error")), -1) << "把 Qt 的英文原句交给用户：" << verdict.message.toStdString();
    }
}

/**
 * @brief 钉住检查更新收场时先摘下在飞标记再通知界面，槽里能当场知道已结束
 * @details 界面的 finished 槽会把按钮恢复可点；若此时 isRunning() 仍为真，
 *          用户看到可点的按钮，check() 里的重入守卫却把这一按吞掉。
 */
TEST_F(UpdateCheckerFixture, FinishedSlotSeesCheckerNoLongerRunning)
{
    FakeNetwork   network;
    UpdateChecker checker{&network};

    bool  calledWhileRunning = true;
    int   notifications      = 0;
    QObject::connect(&checker, &UpdateChecker::finished, &checker, [&](const UpdateVerdict &)
                     {
                         ++notifications;
                         calledWhileRunning = checker.isRunning();
                     });

    network.queueReply(QByteArray{R"({"tag_name":"v0.0.1","html_url":"https://example.invalid"})"});
    checker.check();
    ASSERT_EQ(network.replies().size(), 1u);
    EXPECT_TRUE(checker.isRunning());
    network.replies().front()->finish();
    EXPECT_EQ(notifications, 1);
    EXPECT_FALSE(calledWhileRunning) << "finished 发出时 isRunning() 还是真，界面按了没反应";
    EXPECT_FALSE(checker.isRunning());
}

/**
 * @brief 钉住 finished 槽里当场再点一次 check() 能发出新请求，旧回应随后清理
 * @details 旧回应在发 finished 之前已被摘下；若 emit 之后才清 m_reply，
 *          槽里重入的 check() 会被旧值挡住，或更糟——被 emit 后的清理抹掉新请求的标记。
 */
TEST_F(UpdateCheckerFixture, RecheckFromFinishedSlotStartsANewRequestAndOldReplyIsReleased)
{
    FakeNetwork   network;
    UpdateChecker checker{&network};

    bool rechecked = false;
    QObject::connect(&checker, &UpdateChecker::finished, &checker, [&](const UpdateVerdict &)
                     {
                         if (rechecked)
                         {
                             return;
                         }
                         rechecked = true;
                         checker.check();
                     });

    network.queueReply(QByteArray{"not json"});
    network.queueReply(QByteArray{"not json"});
    checker.check();
    ASSERT_EQ(network.replies().size(), 1u);
    network.replies().front()->finish();
    EXPECT_TRUE(rechecked);
    EXPECT_EQ(network.replies().size(), 2u) << "槽里重入的 check() 被重入守卫吞掉了";
    EXPECT_TRUE(checker.isRunning()) << "emit 之后的旧清理把新请求的标记抹了";
    EXPECT_EQ(network.aliveReplies(), 2) << "旧回应应在事件循环里被 deleteLater 收走前还挂着";
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(network.aliveReplies(), 1) << "旧回应没有被 deleteLater 释放";
    network.replies().back()->finish();
    EXPECT_FALSE(checker.isRunning());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(network.aliveReplies(), 0);
}

/**
 * @brief 钉住三条收场路径都先清在飞标记：网络错误、解析失败、成功
 * @details 只修成功路径的话，出错后界面仍会看到按钮灰着，重试也点不动。
 */
TEST_F(UpdateCheckerFixture, EveryOutcomeClearsRunningBeforeFinished)
{
    FakeNetwork network;
    {
        UpdateChecker checker{&network};
        bool          stillRunning = true;
        QObject::connect(&checker, &UpdateChecker::finished, &checker, [&](const UpdateVerdict &) { stillRunning = checker.isRunning(); });

        network.queueReply(QByteArray{}, QNetworkReply::HostNotFoundError, 0);
        checker.check();
        network.replies().front()->finish();
        EXPECT_FALSE(stillRunning) << "网络错误分支没有在 finished 前清 m_reply";
        EXPECT_FALSE(checker.isRunning());

        network.queueReply(QByteArray{"not json"});
        checker.check();
        network.replies().back()->finish();
        EXPECT_FALSE(stillRunning) << "解析失败分支没有在 finished 前清 m_reply";
        EXPECT_FALSE(checker.isRunning());

        network.queueReply(QByteArray{R"({"tag_name":"v0.0.1","html_url":"https://example.invalid"})"});
        checker.check();
        network.replies().back()->finish();
        EXPECT_FALSE(stillRunning) << "成功分支没有在 finished 前清 m_reply";
        EXPECT_FALSE(checker.isRunning());
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(network.aliveReplies(), 0) << "三条路径的回应都要 deleteLater 掉";
}

/**
 * @brief 钉住注入的网络入口只发一次请求、带正确请求头，且检查器不接管它的所有权
 * @details 测试替身由用例持有；检查器析构不能把替身一并删掉。
 */
TEST_F(UpdateCheckerFixture, InjectedNetworkIsUsedButNotOwned)
{
    auto          network = std::make_unique<FakeNetwork>();
    FakeNetwork  *borrowed = network.get();
    UpdateVerdict got;
    {
        UpdateChecker checker{borrowed};
        QObject::connect(&checker, &UpdateChecker::finished, &checker, [&](const UpdateVerdict &verdict) { got = verdict; });
        network->queueReply(QByteArray{R"({"tag_name":"v999.0.0","html_url":"https://example.invalid/release"})"});
        checker.check();
        ASSERT_EQ(network->replies().size(), 1u);
        EXPECT_EQ(network->lastRequest().url().toString(), QStringLiteral("https://api.github.com/repos/Gyanis9/GyanisScribe/releases/latest"));
        EXPECT_EQ(network->lastRequest().rawHeader("Accept"), QByteArrayLiteral("application/vnd.github+json"));
        EXPECT_TRUE(network->lastRequest().rawHeader("User-Agent").startsWith("GyanisScribe-Updater/"));
        const QVariant http2Allowed = network->lastRequest().attribute(QNetworkRequest::Http2AllowedAttribute);
        EXPECT_TRUE(http2Allowed.isValid()) << "检查更新要显式钉住协议，不能吃 Qt 的 HTTP/2 默认值";
        EXPECT_FALSE(http2Allowed.toBool()) << "单条 HTTP/2 流会被服务端与中间设备压到几十 KB/s，检查更新走 HTTP/1.1";
        network->replies().front()->finish();
    }
    EXPECT_TRUE(got.hasNewer) << got.message.toStdString();
    EXPECT_EQ(got.link, QStringLiteral("https://example.invalid/release"));
    // 检查器析构后替身仍归用例：还能接着用自己、也没有跟着被删
    EXPECT_EQ(borrowed->replies().size(), 1u);
}

namespace
{
    constexpr auto kReleasePage = "https://github.com/Gyanis9/GyanisScribe/releases/tag/v0.0.2";
    constexpr auto kAssetHex    = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    [[nodiscard]] QByteArray releasePayloadWithAssets(const QString &assetsJson)
    {
        return QStringLiteral(R"({"tag_name":"v0.0.2","html_url":"%1","assets":%2})").arg(QString::fromLatin1(kReleasePage), assetsJson).toUtf8();
    }

    [[nodiscard]] QString assetJson(const QString &name, const QString &url, const QString &sizeJson, const QString &digestJson)
    {
        return QStringLiteral(R"({"name":"%1","browser_download_url":"%2","size":%3,"digest":%4})").arg(name, url, sizeJson, digestJson);
    }

    [[nodiscard]] QString quotedDigest(const QString &hex = QString::fromLatin1(kAssetHex))
    {
        return QStringLiteral("\"sha256:%1\"").arg(hex);
    }
} // namespace

/**
 * @brief 钉住能从 latest 回应的 assets 里认出属于本标签的 Windows 安装包
 * @details 名字必须精确是 GyanisScribe-<去掉前导 v 的标签>-win64.exe：带 v 的、别的后缀都不能算；
 *          摘要统一存小写 hex；JSON 数字一律按 double 解析，写成 268435456.0 的整数大小也要认。
 */
TEST(UpdateReleaseParsing, ReadsTheMatchingInstallerAssetFromTheLatestRelease)
{
    const QString url = QStringLiteral("https://github.com/Gyanis9/GyanisScribe/releases/download/v0.0.2/GyanisScribe-0.0.2-win64.exe");
    const QString assets = QStringLiteral("[%1,%2]").arg(
        assetJson(QStringLiteral("GyanisScribe-0.0.2-win64.exe.sig"), QStringLiteral("https://example.invalid/sig"), QStringLiteral("10"), quotedDigest()),
        assetJson(QStringLiteral("GyanisScribe-0.0.2-win64.exe"), url, QStringLiteral("268435456"), quotedDigest(QString::fromLatin1(kAssetHex).toUpper())));

    const auto parsed = parseLatestRelease(releasePayloadWithAssets(assets));
    ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
    ASSERT_TRUE(parsed->installer.has_value()) << "合格的安装包资产没被认出来";
    EXPECT_EQ(parsed->installer->name, QStringLiteral("GyanisScribe-0.0.2-win64.exe"));
    EXPECT_EQ(parsed->installer->url, url);
    EXPECT_EQ(parsed->installer->size, 268435456);
    EXPECT_EQ(parsed->installer->sha256, QString::fromLatin1(kAssetHex)) << "sha256 统一存小写 hex";

    const auto integral = parseLatestRelease(releasePayloadWithAssets(QStringLiteral("[%1]").arg(assetJson(QStringLiteral("GyanisScribe-0.0.2-win64.exe"), url, QStringLiteral("268435456.0"), quotedDigest()))));
    ASSERT_TRUE(integral.has_value()) << integral.error().message;
    ASSERT_TRUE(integral->installer.has_value()) << "JSON 的整数读出来是 double，取整数值也要认";
    EXPECT_EQ(integral->installer->size, 268435456);

    const QString tagWithoutV = QStringLiteral("0.0.2");
    const auto    plainTag    = parseLatestRelease(QStringLiteral(R"({"tag_name":"%1","html_url":"%2","assets":[%3]})").arg(tagWithoutV, QString::fromLatin1(kReleasePage), assetJson(QStringLiteral("GyanisScribe-0.0.2-win64.exe"), url, QStringLiteral("268435456"), quotedDigest())).toUtf8());
    ASSERT_TRUE(plainTag.has_value()) << plainTag.error().message;
    EXPECT_TRUE(plainTag->installer.has_value()) << "标签不带 v 时，资产名里的版本同样不带 v";
}

/**
 * @brief 钉住任何一项不满足的资产都只是「没得在软件里更新」，不会连发布信息一起判坏
 * @details 解析失败会把整次检查降成一句错误；资产不合格只该退回旧做法：提示有新版本并给发布页链接。
 */
TEST(UpdateReleaseParsing, UnusableInstallersAreLeftOutWithoutFailingTheRelease)
{
    const QString name   = QStringLiteral("GyanisScribe-0.0.2-win64.exe");
    const QString url    = QStringLiteral("https://example.invalid/dl/GyanisScribe-0.0.2-win64.exe");
    const QString hex    = QString::fromLatin1(kAssetHex);
    const QString digest = quotedDigest();

    std::vector<std::pair<QString, QByteArray>> cases;
    const auto addAsset = [&](const QString &label, const QString &asset)
    {
        cases.emplace_back(label, releasePayloadWithAssets(QStringLiteral("[%1]").arg(asset)));
    };
    const auto addRaw = [&](const QString &label, const QByteArray &payload)
    {
        cases.emplace_back(label, payload);
    };

    addAsset(QStringLiteral("版本对不上的文件名"), assetJson(QStringLiteral("GyanisScribe-0.0.3-win64.exe"), url, QStringLiteral("100"), digest));
    addAsset(QStringLiteral("文件名带着 v"), assetJson(QStringLiteral("GyanisScribe-v0.0.2-win64.exe"), url, QStringLiteral("100"), digest));
    addAsset(QStringLiteral("别的后缀"), assetJson(QStringLiteral("GyanisScribe-0.0.2-win64.zip"), url, QStringLiteral("100"), digest));
    addRaw(QStringLiteral("缺 digest 字段"), releasePayloadWithAssets(QStringLiteral("[%1]").arg(QStringLiteral(R"({"name":"%1","browser_download_url":"%2","size":100})").arg(name, url))));
    addAsset(QStringLiteral("digest 没有算法前缀"), assetJson(name, url, QStringLiteral("100"), QStringLiteral("\"%1\"").arg(hex)));
    addAsset(QStringLiteral("digest 少一位"), assetJson(name, url, QStringLiteral("100"), quotedDigest(hex.left(63))));
    addAsset(QStringLiteral("digest 带非 hex 字符"), assetJson(name, url, QStringLiteral("100"), quotedDigest(hex.left(63) + QStringLiteral("g"))));
    addAsset(QStringLiteral("digest 用了别的算法"), assetJson(name, url, QStringLiteral("100"), QStringLiteral("\"md5:%1\"").arg(hex)));
    addAsset(QStringLiteral("digest 不是字符串"), assetJson(name, url, QStringLiteral("100"), QStringLiteral("123")));
    addRaw(QStringLiteral("缺 size 字段"), releasePayloadWithAssets(QStringLiteral("[%1]").arg(QStringLiteral(R"({"name":"%1","browser_download_url":"%2","digest":%3})").arg(name, url, digest))));
    addAsset(QStringLiteral("size 为 0"), assetJson(name, url, QStringLiteral("0"), digest));
    addAsset(QStringLiteral("size 为负"), assetJson(name, url, QStringLiteral("-1"), digest));
    addAsset(QStringLiteral("size 不是数字"), assetJson(name, url, QStringLiteral("\"100\""), digest));
    addAsset(QStringLiteral("size 带小数"), assetJson(name, url, QStringLiteral("100.5"), digest));
    addAsset(QStringLiteral("下载地址是 http"), assetJson(name, QStringLiteral("http://example.invalid/dl/GyanisScribe-0.0.2-win64.exe"), QStringLiteral("100"), digest));
    addAsset(QStringLiteral("下载地址没有主机名"), assetJson(name, QStringLiteral("https:///GyanisScribe-0.0.2-win64.exe"), QStringLiteral("100"), digest));
    addRaw(QStringLiteral("下载地址不是字符串"), releasePayloadWithAssets(QStringLiteral("[%1]").arg(QStringLiteral(R"({"name":"%1","browser_download_url":7,"size":100,"digest":%2})").arg(name, digest))));
    addRaw(QStringLiteral("assets 不是数组"), releasePayloadWithAssets(QStringLiteral("{}")));
    addRaw(QStringLiteral("assets 是空数组"), releasePayloadWithAssets(QStringLiteral("[]")));
    addRaw(QStringLiteral("没有 assets 字段"), QStringLiteral(R"({"tag_name":"v0.0.2","html_url":"%1"})").arg(QString::fromLatin1(kReleasePage)).toUtf8());

    for (const auto &[label, payload]: cases)
    {
        const auto parsed = parseLatestRelease(payload);
        ASSERT_TRUE(parsed.has_value()) << label.toStdString() << ": " << parsed.error().message;
        EXPECT_FALSE(parsed->installer.has_value()) << label.toStdString();
        EXPECT_EQ(parsed->tagName, QStringLiteral("v0.0.2")) << label.toStdString();
        EXPECT_EQ(parsed->pageUrl, QString::fromLatin1(kReleasePage)) << label.toStdString();

        const auto verdict = verdictFor(QStringLiteral("0.0.1"), *parsed);
        EXPECT_TRUE(verdict.hasNewer) << label.toStdString();
        EXPECT_FALSE(verdict.installer.has_value()) << label.toStdString();
        EXPECT_EQ(verdict.link, parsed->pageUrl) << label.toStdString() << "：没有可用的安装包时应回到发布页";
        EXPECT_NE(verdict.message.indexOf(QStringLiteral("点击该行打开下载页")), -1) << label.toStdString() << ": " << verdict.message.toStdString();
    }
}

/**
 * @brief 钉住有新版本且带合格安装包时给出「可直接在软件里下载并安装」的判定
 * @details 判定要带上安装包本身；已是最新时即便发布里挂了安装包也不能给出；
 *          有新版但没有合格安装包时仍走旧的发布页链接那一档。
 */
TEST(UpdateVerdict, NewerReleaseWithAVerifiedInstallerOffersInPlaceInstall)
{
    const UpdateAsset asset{QStringLiteral("GyanisScribe-0.0.2-win64.exe"), QStringLiteral("https://example.invalid/dl/GyanisScribe-0.0.2-win64.exe"), 268435456, QString::fromLatin1(kAssetHex)};
    const UpdateRelease newer{.tagName = QStringLiteral("v0.0.2"), .pageUrl = QString::fromLatin1(kReleasePage), .installer = asset};

    const auto fresh = verdictFor(QStringLiteral("0.0.1"), newer);
    EXPECT_TRUE(fresh.hasNewer);
    ASSERT_TRUE(fresh.installer.has_value()) << "有新版且有合格安装包时判定里必须带上它";
    EXPECT_EQ(fresh.installer->name, asset.name);
    EXPECT_EQ(fresh.installer->url, asset.url);
    EXPECT_EQ(fresh.installer->size, asset.size);
    EXPECT_EQ(fresh.installer->sha256, asset.sha256);
    EXPECT_EQ(fresh.link, newer.pageUrl) << "发布页链接仍保留";
    EXPECT_NE(fresh.message.indexOf(QStringLiteral("可以直接在软件里下载并安装")), -1) << fresh.message.toStdString();
    EXPECT_NE(fresh.message.indexOf(QStringLiteral("0.0.2")), -1);
    EXPECT_NE(fresh.message.indexOf(QStringLiteral("0.0.1")), -1);

    const auto same = verdictFor(QStringLiteral("0.0.2"), newer);
    EXPECT_FALSE(same.hasNewer);
    EXPECT_FALSE(same.installer.has_value()) << "已是最新时不该给出安装包";

    const UpdateRelease withoutInstaller{.tagName = QStringLiteral("v0.0.2"), .pageUrl = QString::fromLatin1(kReleasePage)};
    const auto          oldWay = verdictFor(QStringLiteral("0.0.1"), withoutInstaller);
    EXPECT_TRUE(oldWay.hasNewer);
    EXPECT_FALSE(oldWay.installer.has_value());
    EXPECT_NE(oldWay.message.indexOf(QStringLiteral("点击该行打开下载页")), -1) << oldWay.message.toStdString();
    EXPECT_EQ(oldWay.link, withoutInstaller.pageUrl);
}



namespace
{
    [[nodiscard]] UpdateAsset downloadAsset(const QByteArray &payload, const QString &name = QStringLiteral("GyanisScribe-0.0.2-win64.exe"))
    {
        return UpdateAsset{name, QStringLiteral("https://example.invalid/dl/") + name, static_cast<qint64>(payload.size()), QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex())};
    }

    [[nodiscard]] std::filesystem::path pathOf(const QTemporaryDir &directory)
    {
        return std::filesystem::path{directory.path().toStdWString()};
    }

    [[nodiscard]] std::filesystem::path partPathOf(const std::filesystem::path &finalPath)
    {
        std::filesystem::path part = finalPath;
        part += L".part";
        return part;
    }

    [[nodiscard]] QString displayPath(const std::filesystem::path &path)
    {
        return QString::fromStdWString(path.wstring());
    }

    [[nodiscard]] std::filesystem::path retainedPathFromMessage(const QString &message)
    {
        const QString marker = QStringLiteral("新包已保留在 ");
        const QString suffix = QStringLiteral("。请重试");
        const int begin = message.indexOf(marker);
        if (begin < 0)
        {
            return {};
        }
        const int start = begin + marker.size();
        const int end = message.indexOf(suffix, start);
        if (end < 0)
        {
            return {};
        }
        return std::filesystem::path{message.mid(start, end - start).toStdWString()};
    }

    [[nodiscard]] std::vector<std::filesystem::path> entriesIn(const std::filesystem::path &directory)
    {
        std::vector<std::filesystem::path> entries;
        for (const auto &entry: std::filesystem::directory_iterator{directory})
        {
            entries.push_back(entry.path());
        }
        std::sort(entries.begin(), entries.end());
        return entries;
    }

    /// 只用于回收测试：占住一个已经生成的保留包，令后续删除得到系统错误
    class OccupiedRetainedFile
    {
    public:
        explicit OccupiedRetainedFile(const std::filesystem::path &path)
        {
#if defined(Q_OS_WIN)
            m_handle = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
            m_stream.open(path, std::ios::binary | std::ios::in);
#endif
        }

        ~OccupiedRetainedFile()
        {
#if defined(Q_OS_WIN)
            if (m_handle != INVALID_HANDLE_VALUE)
            {
                ::CloseHandle(m_handle);
            }
#else
            if (m_stream.is_open())
            {
                m_stream.close();
            }
#endif
        }

        OccupiedRetainedFile(const OccupiedRetainedFile &) = delete;
        OccupiedRetainedFile &operator=(const OccupiedRetainedFile &) = delete;
        OccupiedRetainedFile(OccupiedRetainedFile &&) = delete;
        OccupiedRetainedFile &operator=(OccupiedRetainedFile &&) = delete;

        [[nodiscard]] bool isHolding() const noexcept
        {
#if defined(Q_OS_WIN)
            return m_handle != INVALID_HANDLE_VALUE;
#else
            return m_stream.is_open();
#endif
        }

    private:
#if defined(Q_OS_WIN)
        HANDLE m_handle = INVALID_HANDLE_VALUE;
#else
        std::ifstream m_stream;
#endif
    };

    void expectFileBytes(const std::filesystem::path &path, const QByteArray &bytes)
    {
        ASSERT_TRUE(std::filesystem::is_regular_file(path)) << displayPath(path).toStdString();
        QFile file{displayPath(path)};
        ASSERT_TRUE(file.open(QIODevice::ReadOnly)) << displayPath(path).toStdString();
        EXPECT_EQ(file.readAll(), bytes) << displayPath(path).toStdString();
    }

    void writeFileBytes(const std::filesystem::path &path, const QByteArray &bytes)
    {
        QFile file{displayPath(path)};
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate)) << displayPath(path).toStdString();
        ASSERT_EQ(file.write(bytes), bytes.size()) << displayPath(path).toStdString();
        ASSERT_TRUE(file.flush()) << displayPath(path).toStdString();
    }
} // namespace

/**
 * @brief 钉住下载成功的完整形状：分块进度、校验后落盘、先报满进度再发 finished
 * @details 替身按真实回应的次序先 readyRead 再 finished；同名旧安装包要先被替换掉；
 *          收场时 isRunning() 已经为假，.part 不留在缓存目录里，请求地址就是资产给的地址。
 */
TEST_F(UpdateCheckerFixture, DownloaderWritesVerifiedInstallerAndReportsProgress)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const std::filesystem::path target    = pathOf(directory);
    const std::filesystem::path finalPath = target / L"GyanisScribe-0.0.2-win64.exe";
    const std::filesystem::path partPath  = partPathOf(finalPath);

    // 上一次留下的同名旧包：成功路径要先删旧再换新
    {
        QFile stale{displayPath(finalPath)};
        ASSERT_TRUE(stale.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_EQ(stale.write("old installer"), 13);
    }

    FakeNetwork      network;
    UpdateDownloader downloader{&network, target};
    const QByteArray payload{"MZ fake installer payload bytes"};
    const UpdateAsset asset = downloadAsset(payload);

    std::vector<std::pair<qint64, qint64>> progresses;
    QString                                finishedPath;
    QString                                failedMessage;
    int                                    cancelledCount     = 0;
    bool                                   runningInFinished  = true;
    bool                                   runningInProgress  = true;
    QObject::connect(&downloader, &UpdateDownloader::progress, &downloader, [&](const qint64 received, const qint64 total)
                     {
                         progresses.emplace_back(received, total);
                         if (received > 0)
                         {
                             runningInProgress = downloader.isRunning();
                         }
                     });
    QObject::connect(&downloader, &UpdateDownloader::finished, &downloader, [&](const QString &path)
                     {
                         finishedPath      = path;
                         runningInFinished = downloader.isRunning();
                     });
    QObject::connect(&downloader, &UpdateDownloader::failed, &downloader, [&](const QString &message) { failedMessage = message; });
    QObject::connect(&downloader, &UpdateDownloader::cancelled, &downloader, [&]() { ++cancelledCount; });

    network.queueReply(payload);
    downloader.start(asset);
    EXPECT_TRUE(downloader.isRunning());
    ASSERT_EQ(network.replies().size(), 1u);
    EXPECT_EQ(network.lastRequest().url().toString(), asset.url);
    EXPECT_EQ(network.lastRequest().attribute(QNetworkRequest::RedirectPolicyAttribute).value<QNetworkRequest::RedirectPolicy>(), QNetworkRequest::NoLessSafeRedirectPolicy);
    const QVariant http2Allowed = network.lastRequest().attribute(QNetworkRequest::Http2AllowedAttribute);
    EXPECT_TRUE(http2Allowed.isValid()) << "安装包下载要显式钉住协议，不能吃 Qt 的 HTTP/2 默认值";
    EXPECT_FALSE(http2Allowed.toBool()) << "单条 HTTP/2 流会被服务端与中间设备压到几十 KB/s，安装包下载走 HTTP/1.1";
    ASSERT_FALSE(progresses.empty()) << "start 要立即报一次 0 进度";
    EXPECT_EQ(progresses.front(), (std::pair<qint64, qint64>{0, static_cast<qint64>(payload.size())}));

    FakeReply *reply = network.replies().front();
    reply->deliver(8);
    ASSERT_GE(progresses.size(), 2u);
    EXPECT_EQ(progresses.back(), (std::pair<qint64, qint64>{8, static_cast<qint64>(payload.size())})) << "分块到达时进度应增量更新";
    EXPECT_TRUE(std::filesystem::exists(partPath)) << "下载中应写在 .part 里";
    {
        // 校验通过前不能动最终路径：同名旧安装包先原样留着，新包验完才替换
        QFile old{displayPath(finalPath)};
        ASSERT_TRUE(old.open(QIODevice::ReadOnly));
        EXPECT_EQ(old.readAll(), QByteArray("old installer"));
    }

    EXPECT_TRUE(finishedPath.isEmpty());
    EXPECT_TRUE(failedMessage.isEmpty());

    reply->deliver(payload.size());
    EXPECT_EQ(progresses.back(), (std::pair<qint64, qint64>{static_cast<qint64>(payload.size()), static_cast<qint64>(payload.size())}));
    EXPECT_TRUE(finishedPath.isEmpty()) << "响应还没收场，不能提前宣布下载完成";
    EXPECT_TRUE(runningInProgress) << "进度回调里下载器应仍在运行";

    reply->finish();
    EXPECT_FALSE(downloader.isRunning()) << "finished 发出前就要清掉在飞状态";
    EXPECT_FALSE(runningInFinished);
    EXPECT_TRUE(failedMessage.isEmpty()) << failedMessage.toStdString();
    EXPECT_EQ(cancelledCount, 0);
    EXPECT_EQ(finishedPath, displayPath(finalPath));
    EXPECT_EQ(progresses.back(), (std::pair<qint64, qint64>{static_cast<qint64>(payload.size()), static_cast<qint64>(payload.size())})) << "收场前要报满进度";
    EXPECT_FALSE(std::filesystem::exists(partPath)) << ".part 要改名成最终文件";
    ASSERT_TRUE(std::filesystem::exists(finalPath));
    QFile saved{displayPath(finalPath)};
    ASSERT_TRUE(saved.open(QIODevice::ReadOnly));
    EXPECT_EQ(saved.readAll(), payload) << "最终文件的内容必须与响应字节一致";
    saved.close();

    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(network.aliveReplies(), 0) << "成功收场后回应要 deleteLater 掉";
}

/**
 * @brief 钉住替换被占用/拒绝时旧安装包与已校验的新包都还在，释放占用后同一实例能重试成功
 * @details 旧实现先删最终文件再改名，随后又清掉 .part，rename 失败会让两份都消失。
 */
TEST_F(UpdateCheckerFixture, DownloaderKeepsOldInstallerAndVerifiedPartWhenReplaceFails)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const std::filesystem::path target    = pathOf(directory);
    const std::filesystem::path finalPath = target / L"GyanisScribe-0.0.2-win64.exe";
    const std::filesystem::path partPath  = partPathOf(finalPath);
    {
        QFile stale{displayPath(finalPath)};
        ASSERT_TRUE(stale.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_EQ(stale.write("old installer"), 13);
    }

    const QByteArray payload{"MZ verified replacement payload"};
    const UpdateAsset asset = downloadAsset(payload);
    FakeNetwork      network;
    UpdateDownloader downloader{&network, target};
    QString failedMessage;
    QString finishedPath;
    QObject::connect(&downloader, &UpdateDownloader::failed, &downloader, [&](const QString &message) { failedMessage = message; });
    QObject::connect(&downloader, &UpdateDownloader::finished, &downloader, [&](const QString &path) { finishedPath = path; });

#if defined(Q_OS_WIN)
    // 另一个程序只读打开旧包且不允许删除/写入：系统拒绝替换，而不是下载器自己先删掉旧包
    HANDLE occupant = ::CreateFileW(finalPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(occupant, INVALID_HANDLE_VALUE);
#endif
    network.queueReply(payload);
    downloader.start(asset);
    network.replies().front()->finish();
#if defined(Q_OS_WIN)
    ::CloseHandle(occupant);
#endif

    EXPECT_FALSE(downloader.isRunning());
    EXPECT_FALSE(failedMessage.isEmpty());
    EXPECT_TRUE(finishedPath.isEmpty());
    EXPECT_EQ(failedMessage.contains(QStringLiteral("旧安装包未改动")), true) << failedMessage.toStdString();
    {
        QFile old{displayPath(finalPath)};
        ASSERT_TRUE(old.open(QIODevice::ReadOnly));
        EXPECT_EQ(old.readAll(), QByteArray("old installer"));
    }
    const int retainedPosition = failedMessage.indexOf(QStringLiteral("新包已保留在 ")) + 7;
    ASSERT_NE(retainedPosition, 6) << failedMessage.toStdString();
    const QString retainedText = failedMessage.mid(retainedPosition, failedMessage.indexOf(QStringLiteral("。请重试"), retainedPosition) - retainedPosition);
    ASSERT_TRUE(std::filesystem::exists(std::filesystem::path{retainedText.toStdWString()})) << "置换失败不应清掉已校验的新包";
    {
        QFile kept{retainedText};
        ASSERT_TRUE(kept.open(QIODevice::ReadOnly));
        EXPECT_EQ(kept.readAll(), payload);
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // 占用消失后同一下载器可以重试：新包替换旧包，成功后临时文件才消失
    failedMessage.clear();
    network.queueReply(payload);
    downloader.start(asset);
    network.replies().back()->finish();
    EXPECT_TRUE(failedMessage.isEmpty()) << failedMessage.toStdString();
    EXPECT_EQ(finishedPath, displayPath(finalPath));
    EXPECT_FALSE(std::filesystem::exists(partPath));
    QFile replaced{displayPath(finalPath)};
    ASSERT_TRUE(replaced.open(QIODevice::ReadOnly));
    EXPECT_EQ(replaced.readAll(), payload);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

/**
 * @brief 钉住替换失败后保留的新包不再与重试共用临时路径：之后下载失败或取消都不动它
 * @details 保留路径从失败文案里读，模拟用户照提示运行或重试。旧实现以 Truncate 打开同名 .part，
 *          一次失败的重试就把已经校验过的新包清空。
 */
TEST_F(UpdateCheckerFixture, DownloaderRetainsVerifiedInstallerAcrossFailedAndCancelledRetries)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const std::filesystem::path target    = pathOf(directory);
    const std::filesystem::path finalPath = target / L"GyanisScribe-0.0.2-win64.exe";
    const QByteArray           payload{"MZ verified replacement payload"};
    const UpdateAsset          asset = downloadAsset(payload);
    FakeNetwork                network;
    UpdateDownloader           downloader{&network, target};
    QString                    failedMessage;
    QObject::connect(&downloader, &UpdateDownloader::failed, &downloader, [&](const QString &message) { failedMessage = message; });

#if defined(Q_OS_WIN)
    QFile stale{displayPath(finalPath)};
    ASSERT_TRUE(stale.open(QIODevice::WriteOnly | QIODevice::Truncate));
    ASSERT_EQ(stale.write("old installer"), 13);
    stale.close();
    // 只读且不共享删除：让先前的目标保留，模拟系统拒绝替换
    HANDLE occupant = ::CreateFileW(finalPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(occupant, INVALID_HANDLE_VALUE);
#endif
    network.queueReply(payload);
    downloader.start(asset);
    network.replies().back()->finish();
#if defined(Q_OS_WIN)
    ::CloseHandle(occupant);
#endif
    ASSERT_NE(failedMessage.indexOf(QStringLiteral("新包已保留在 ")), -1) << failedMessage.toStdString();
    const int       prefix = failedMessage.indexOf(QStringLiteral("新包已保留在 ")) + 7;
    const QString   retainedText = failedMessage.mid(prefix, failedMessage.indexOf(QStringLiteral("。请重试"), prefix) - prefix);
    const std::filesystem::path retainedPath{retainedText.toStdWString()};
    ASSERT_NE(retainedPath, partPathOf(finalPath)) << "保留包不能还在重试会截断的临时路径上";
    ASSERT_EQ(retainedPath.extension(), L".exe");
    const auto verifyRetained = [&]
    {
        QFile kept{retainedText};
        ASSERT_TRUE(kept.open(QIODevice::ReadOnly));
        EXPECT_EQ(kept.readAll(), payload);
    };
    verifyRetained();
    EXPECT_FALSE(std::filesystem::exists(partPathOf(finalPath)));

    // 一次网络失败的重试不能碰保留的新包
    network.queueReply({}, QNetworkReply::HostNotFoundError, 0);
    downloader.start(asset);
    ASSERT_EQ(network.replies().size(), 2u);
    network.replies().back()->finish();
    EXPECT_FALSE(failedMessage.isEmpty());
    verifyRetained();

    // 下载中途取消也一样；成功替换旧包之后，上一份另存副本才由成功收场清理
    network.queueReply(payload);
    downloader.start(asset);
    ASSERT_EQ(network.replies().size(), 3u);
    network.replies().back()->deliver(payload.size() / 2);
    downloader.cancel();
    verifyRetained();
    network.queueReply(payload);
    downloader.start(asset);
    ASSERT_EQ(network.replies().size(), 4u);
    network.replies().back()->finish();
    EXPECT_EQ(std::filesystem::file_size(finalPath), payload.size());
    EXPECT_FALSE(std::filesystem::exists(retainedPath)) << "成功替换后，上一份另存副本可以清理";
    // 新一次替换失败仍应留下当时的新包，而且路径不能与先前那份重名
    const QByteArray newer{"MZ newer verified replacement payload"};
    const UpdateAsset newerAsset = downloadAsset(newer);
    failedMessage.clear();
#if defined(Q_OS_WIN)
    HANDLE second = ::CreateFileW(finalPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(second, INVALID_HANDLE_VALUE);
#endif
    network.queueReply(newer);
    downloader.start(newerAsset);
    network.replies().back()->finish();
#if defined(Q_OS_WIN)
    ::CloseHandle(second);
#endif
    ASSERT_NE(failedMessage.indexOf(QStringLiteral("新包已保留在 ")), -1) << failedMessage.toStdString();
    const int     nextPrefix = failedMessage.indexOf(QStringLiteral("新包已保留在 ")) + 7;
    const QString nextText = failedMessage.mid(nextPrefix, failedMessage.indexOf(QStringLiteral("。请重试"), nextPrefix) - nextPrefix);
    const std::filesystem::path nextPath{nextText.toStdWString()};
    EXPECT_NE(nextPath, retainedPath);
    QFile keptNew{nextText};
    ASSERT_TRUE(keptNew.open(QIODevice::ReadOnly));
    EXPECT_EQ(keptNew.readAll(), newer);
}

/**
 * @brief 钉住连续多次替换失败只有最后一份有效副本：被取代的副本可回收，用户的旧包与无关文件不动
 * @details 成功替换后才回收此前所有本下载器生成的副本；这些清理失败会保留追踪，后续重试不截断有效包。
 */
TEST_F(UpdateCheckerFixture, DownloaderRecoversAllReplacedCopiesWithoutTouchingUnrelatedFiles)
{
#if !defined(Q_OS_WIN)
    GTEST_SKIP() << "保留副本的占用注入使用 Windows 文件共享语义";
#else
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const std::filesystem::path target = pathOf(directory);
    const std::filesystem::path finalPath = target / L"GyanisScribe-0.0.2-win64.exe";
    const std::filesystem::path unrelated = target / L"GyanisScribe-0.0.2-win64.verified-user.exe";
    const std::filesystem::path unrelatedPart = target / L"GyanisScribe-0.0.2-win64.verified-user.exe.part";
    const QByteArray oldInstaller{"old installer must never be deleted"};
    const QByteArray userVerified{"another user file with a verified-like name"};
    const QByteArray userPart{"user part"};
    writeFileBytes(finalPath, oldInstaller);
    writeFileBytes(unrelated, userVerified);
    writeFileBytes(unrelatedPart, userPart);

    FakeNetwork network;
    UpdateDownloader downloader{&network, target};
    QString failedMessage;
    std::vector<QString> finishedPaths;
    QObject::connect(&downloader, &UpdateDownloader::failed, &downloader, [&](const QString &message) { failedMessage = message; });
    QObject::connect(&downloader, &UpdateDownloader::finished, &downloader, [&](const QString &path) { finishedPaths.push_back(path); });

    std::vector<std::filesystem::path> retainedPaths;
    for (int round = 0; round < 3; ++round)
    {
        const QByteArray nextPayload = QByteArray{"MZ verified replacement round "} + QByteArray::number(round);
        const UpdateAsset asset = downloadAsset(nextPayload);
        HANDLE occupant = ::CreateFileW(finalPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(occupant, INVALID_HANDLE_VALUE);
        failedMessage.clear();
        network.queueReply(nextPayload);
        downloader.start(asset);
        network.replies().back()->finish();
        ::CloseHandle(occupant);

        const auto retainedPath = retainedPathFromMessage(failedMessage);
        ASSERT_FALSE(retainedPath.empty()) << failedMessage.toStdString();
        ASSERT_TRUE(std::filesystem::exists(retainedPath));
        ASSERT_FALSE(std::filesystem::exists(partPathOf(finalPath))) << "重试不能还落在会截断保留包的 .part 上";
        for (const auto &older: retainedPaths)
        {
            EXPECT_FALSE(std::filesystem::exists(older)) << "上一次被取代的保留包不能成为孤儿";
        }
        retainedPaths.push_back(retainedPath);
        expectFileBytes(retainedPath, nextPayload);
        expectFileBytes(finalPath, oldInstaller);
        expectFileBytes(unrelated, userVerified);
        expectFileBytes(unrelatedPart, userPart);
    }

    // 保留当前有效副本时，网络失败、取消与释放都不能把明确提示给用户的成品删掉
    {
        const QByteArray current = QByteArray{"MZ verified replacement round 2"};
        const auto &currentPath = retainedPaths.back();
        failedMessage.clear();
        network.queueReply({}, QNetworkReply::HostNotFoundError, 0);
        downloader.start(downloadAsset(current));
        network.replies().back()->finish();
        EXPECT_FALSE(failedMessage.isEmpty());
        expectFileBytes(currentPath, current);
        network.queueReply(current);
        downloader.start(downloadAsset(current));
        network.replies().back()->deliver(4);
        downloader.cancel();
        expectFileBytes(currentPath, current);
    }
    {
        const QByteArray current = QByteArray{"MZ verified replacement round 2"};
        UpdateDownloader second{&network, target};
        network.queueReply({}, QNetworkReply::HostNotFoundError, 0);
        second.start(downloadAsset(current));
        network.replies().back()->finish();
        expectFileBytes(retainedPaths.back(), current);
    }

    // 释放占用后成功替换：最终包是新字节，之前所有保留副本由同一个下载器回收
    const QByteArray latest{"MZ latest verified final installer"};
    failedMessage.clear();
    finishedPaths.clear();
    network.queueReply(latest);
    downloader.start(downloadAsset(latest));
    network.replies().back()->finish();
    EXPECT_TRUE(failedMessage.isEmpty()) << failedMessage.toStdString();
    ASSERT_EQ(finishedPaths.size(), 1u);
    EXPECT_EQ(finishedPaths.front(), displayPath(finalPath));
    expectFileBytes(finalPath, latest);
    expectFileBytes(unrelated, userVerified);
    expectFileBytes(unrelatedPart, userPart);
    std::vector<std::filesystem::path> expected{finalPath, unrelated, unrelatedPart};
    std::sort(expected.begin(), expected.end());
    EXPECT_EQ(entriesIn(target), expected) << "只清理本下载器被取代的副本，不能留孤儿或碰用户文件";
#endif
}

/**
 * @brief 钉住回收失败的追踪：成功替换后留在目录里的旧副本，下一次 start() 会补删，失败不能截断它
 * @details 用只读、不共享删除的句柄只占住被取代的副本；当前有效副本和最终成品都不受影响。
 */
TEST_F(UpdateCheckerFixture, DownloaderRetriesFailedCleanupAndNeverTruncatesTrackedCopy)
{
#if !defined(Q_OS_WIN)
    GTEST_SKIP() << "回收失败的占用注入使用 Windows 文件共享语义";
#else
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const std::filesystem::path target = pathOf(directory);
    const std::filesystem::path finalPath = target / L"GyanisScribe-0.0.2-win64.exe";
    const QByteArray oldInstaller{"old installer bytes"};
    writeFileBytes(finalPath, oldInstaller);

    FakeNetwork network;
    UpdateDownloader downloader{&network, target};
    QString failedMessage;
    int finishedCount = 0;
    QObject::connect(&downloader, &UpdateDownloader::failed, &downloader, [&](const QString &message) { failedMessage = message; });
    QObject::connect(&downloader, &UpdateDownloader::finished, &downloader, [&](const QString &) { ++finishedCount; });

    const QByteArray first{"MZ verified first copy"};
    {
        HANDLE occupant = ::CreateFileW(finalPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(occupant, INVALID_HANDLE_VALUE);
        network.queueReply(first);
        downloader.start(downloadAsset(first));
        network.replies().back()->finish();
        ::CloseHandle(occupant);
    }
    const auto firstRetained = retainedPathFromMessage(failedMessage);
    ASSERT_FALSE(firstRetained.empty()) << failedMessage.toStdString();
    expectFileBytes(firstRetained, first);

    // 第二次替换也失败：旧保留包被占住，删不掉也得留在追踪里
    const QByteArray second{"MZ verified second copy"};
    auto secondOccupant = std::make_unique<OccupiedRetainedFile>(firstRetained);
    ASSERT_TRUE(secondOccupant->isHolding());
    {
        HANDLE occupant = ::CreateFileW(finalPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(occupant, INVALID_HANDLE_VALUE);
        failedMessage.clear();
        network.queueReply(second);
        downloader.start(downloadAsset(second));
        network.replies().back()->finish();
        ::CloseHandle(occupant);
    }
    const auto secondRetained = retainedPathFromMessage(failedMessage);
    ASSERT_FALSE(secondRetained.empty()) << failedMessage.toStdString();
    ASSERT_NE(firstRetained, secondRetained);
    expectFileBytes(firstRetained, first);
    expectFileBytes(secondRetained, second);
    expectFileBytes(finalPath, oldInstaller);
    secondOccupant.reset();

    // 下一次替换成功时再清此前被取代的副本；当前保留副本此前被截断或遗漏都会在这里暴露
    const QByteArray latest{"MZ replacement after cleanup retry"};
    finishedCount = 0;
    network.queueReply(latest);
    downloader.start(downloadAsset(latest));
    network.replies().back()->finish();
    EXPECT_EQ(finishedCount, 1);
    expectFileBytes(finalPath, latest);
    EXPECT_FALSE(std::filesystem::exists(firstRetained)) << "老副本解除占用后不能还留在目录里";
    EXPECT_FALSE(std::filesystem::exists(secondRetained)) << "第二个副本是已过时的保留份，也要回收";
    EXPECT_EQ(entriesIn(target), (std::vector<std::filesystem::path>{finalPath}));

    // 成功替换后的清理失败要保留追踪；只截断会被 remove 删掉的旧副本，再让下一次操作补删
    const QByteArray beforeCleanup{"MZ verified copy whose cleanup is blocked"};
    {
        HANDLE occupant = ::CreateFileW(finalPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(occupant, INVALID_HANDLE_VALUE);
        network.queueReply(beforeCleanup);
        downloader.start(downloadAsset(beforeCleanup));
        network.replies().back()->finish();
        ::CloseHandle(occupant);
    }
    const auto blockedRetained = retainedPathFromMessage(failedMessage);
    ASSERT_FALSE(blockedRetained.empty()) << failedMessage.toStdString();
    ASSERT_TRUE(std::filesystem::exists(blockedRetained));
    {
        const auto blocker = std::make_unique<OccupiedRetainedFile>(blockedRetained);
        ASSERT_TRUE(blocker->isHolding());
        const QByteArray finishedWhileBlocked{"MZ verified installer finished while old cleanup blocked"};
        finishedCount = 0;
        network.queueReply(finishedWhileBlocked);
        downloader.start(downloadAsset(finishedWhileBlocked));
        network.replies().back()->finish();
        EXPECT_EQ(finishedCount, 1);
        expectFileBytes(finalPath, finishedWhileBlocked);
        expectFileBytes(blockedRetained, beforeCleanup);
    }

    // 占用的只是保留包，不是 .part；下一次 start() 一开始就再次回收，网络失败不能把它再清丢
    const QByteArray retryAfterCleanupFailure{"MZ another download attempt"};
    network.queueReply({}, QNetworkReply::HostNotFoundError, 0);
    downloader.start(downloadAsset(retryAfterCleanupFailure));
    EXPECT_FALSE(std::filesystem::exists(blockedRetained)) << "下一次操作必须补删已过时的保留包";
    network.replies().back()->finish();
    expectFileBytes(finalPath, QByteArray("MZ verified installer finished while old cleanup blocked"));

    // 同一次 downloader 保留的副本若一直删不掉直到析构，也不应截断新下载或碰最终包
    const QByteArray beforeDestructor{"MZ verified copy kept until destructor"};
    {
        HANDLE occupant = ::CreateFileW(finalPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(occupant, INVALID_HANDLE_VALUE);
        network.queueReply(beforeDestructor);
        downloader.start(downloadAsset(beforeDestructor));
        network.replies().back()->finish();
        ::CloseHandle(occupant);
    }
    const auto destructorRetained = retainedPathFromMessage(failedMessage);
    ASSERT_FALSE(destructorRetained.empty()) << failedMessage.toStdString();
    expectFileBytes(destructorRetained, beforeDestructor);
    expectFileBytes(finalPath, QByteArray("MZ verified installer finished while old cleanup blocked"));
#endif
}

/**
 * @brief 钉住析构回收：已过时的旧副本负责清掉，当前有效副本保住供用户手动运行，最终包不动
 */
TEST_F(UpdateCheckerFixture, DownloaderDestructorCleansObsoleteCopyAndKeepsCurrentVerifiedCopy)
{
#if !defined(Q_OS_WIN)
    GTEST_SKIP() << "回收失败的占用注入使用 Windows 文件共享语义";
#else
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const std::filesystem::path target = pathOf(directory);
    const std::filesystem::path finalPath = target / L"GyanisScribe-0.0.2-win64.exe";
    const QByteArray oldInstaller{"old installer stays until replacement succeeds"};
    const QByteArray first{"MZ verified first copy kept until destructor"};
    const QByteArray second{"MZ verified current copy kept for manual run"};
    writeFileBytes(finalPath, oldInstaller);

    FakeNetwork network;
    std::filesystem::path firstRetained;
    std::filesystem::path secondRetained;
    {
        UpdateDownloader downloader{&network, target};
        QString failedMessage;
        QObject::connect(&downloader, &UpdateDownloader::failed, &downloader, [&](const QString &message) { failedMessage = message; });
        {
            HANDLE occupant = ::CreateFileW(finalPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            ASSERT_NE(occupant, INVALID_HANDLE_VALUE);
            network.queueReply(first);
            downloader.start(downloadAsset(first));
            network.replies().back()->finish();
            ::CloseHandle(occupant);
        }
        firstRetained = retainedPathFromMessage(failedMessage);
        ASSERT_FALSE(firstRetained.empty()) << failedMessage.toStdString();
        {
            const auto blocker = std::make_unique<OccupiedRetainedFile>(firstRetained);
            ASSERT_TRUE(blocker->isHolding());
            HANDLE occupant = ::CreateFileW(finalPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            ASSERT_NE(occupant, INVALID_HANDLE_VALUE);
            failedMessage.clear();
            network.queueReply(second);
            downloader.start(downloadAsset(second));
            network.replies().back()->finish();
            ::CloseHandle(occupant);
            secondRetained = retainedPathFromMessage(failedMessage);
            ASSERT_FALSE(secondRetained.empty()) << failedMessage.toStdString();
            ASSERT_NE(firstRetained, secondRetained);
            // GC 对象仍被占用，这一次尝试只能保留追踪
            expectFileBytes(firstRetained, first);
            expectFileBytes(secondRetained, second);
        }
        // 占用在析构前解除，但不再调用 start() 或再次替换；此处只有析构能把旧副本补删
        expectFileBytes(firstRetained, first);
    }

    EXPECT_FALSE(std::filesystem::exists(firstRetained)) << "析构要重试回收已过时的旧副本";
    // 当前有效副本是给用户手动运行的，析构不能删；替换从未成功，旧最终包不能动
    expectFileBytes(secondRetained, second);
    expectFileBytes(finalPath, oldInstaller);
    EXPECT_EQ(entriesIn(target), (std::vector<std::filesystem::path>{finalPath, secondRetained})) << "目录只应留下最终包和当前有效保留副本";
#endif
}

/**
 * @brief 钉住大小不符时删 .part、报中文原因、保持可重试，且重试仍能成功
 * @details 大小是下载完整性的第一道闸；坏包绝不能改名成最终文件，也不能把下载器卡在 running。
 */
TEST_F(UpdateCheckerFixture, DownloaderRejectsSizeMismatchAndAllowsRetry)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const std::filesystem::path target    = pathOf(directory);
    const QByteArray           payload{"short body"};
    const UpdateAsset          good      = downloadAsset(payload);
    const std::filesystem::path finalPath = target / good.name.toStdWString();
    const std::filesystem::path partPath  = partPathOf(finalPath);

    FakeNetwork      network;
    UpdateDownloader downloader{&network, target};
    QString          finishedPath;
    QString          failedMessage;
    QObject::connect(&downloader, &UpdateDownloader::finished, &downloader, [&](const QString &path) { finishedPath = path; });
    QObject::connect(&downloader, &UpdateDownloader::failed, &downloader, [&](const QString &message) { failedMessage = message; });

    UpdateAsset oversized = good;
    oversized.size        = good.size + 5;
    network.queueReply(payload);
    downloader.start(oversized);
    ASSERT_EQ(network.replies().size(), 1u);
    network.replies().front()->deliver(3);
    ASSERT_TRUE(std::filesystem::exists(partPath));
    network.replies().front()->finish();

    EXPECT_FALSE(downloader.isRunning());
    EXPECT_TRUE(finishedPath.isEmpty()) << "大小不符不能报成功";
    EXPECT_NE(failedMessage.indexOf(QStringLiteral("大小不符")), -1) << failedMessage.toStdString();
    EXPECT_NE(failedMessage.indexOf(QStringLiteral("字节")), -1) << failedMessage.toStdString();
    EXPECT_NE(failedMessage.indexOf(QStringLiteral("重试")), -1) << failedMessage.toStdString();
    EXPECT_FALSE(std::filesystem::exists(partPath)) << "大小不符要删掉 .part";
    EXPECT_FALSE(std::filesystem::exists(finalPath)) << "大小不符不能留下最终文件";

    failedMessage.clear();
    network.queueReply(payload);
    downloader.start(good);
    ASSERT_EQ(network.replies().size(), 2u) << "失败后应允许再次 start";
    EXPECT_TRUE(downloader.isRunning());
    network.replies().back()->finish();
    EXPECT_EQ(failedMessage, QString());
    EXPECT_EQ(finishedPath, displayPath(finalPath));
    EXPECT_TRUE(std::filesystem::exists(finalPath));
}

/**
 * @brief 钉住哈希不符时删 .part、报中文原因、保持可重试，且重试仍能成功
 * @details 大小一样但内容被换掉的包只能靠 SHA-256 拦住；残留的 .part 既占空间也可能被误用。
 */
TEST_F(UpdateCheckerFixture, DownloaderRejectsHashMismatchRemovesPartAndRetries)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const std::filesystem::path target    = pathOf(directory);
    const QByteArray           payload{"installer bytes"};
    UpdateAsset                tampered  = downloadAsset(payload);
    tampered.sha256                       = QString(64, QLatin1Char('0'));
    ASSERT_NE(tampered.sha256, downloadAsset(payload).sha256);
    const std::filesystem::path finalPath = target / tampered.name.toStdWString();
    const std::filesystem::path partPath  = partPathOf(finalPath);

    FakeNetwork      network;
    UpdateDownloader downloader{&network, target};
    QString          finishedPath;
    QString          failedMessage;
    QObject::connect(&downloader, &UpdateDownloader::finished, &downloader, [&](const QString &path) { finishedPath = path; });
    QObject::connect(&downloader, &UpdateDownloader::failed, &downloader, [&](const QString &message) { failedMessage = message; });

    network.queueReply(payload);
    downloader.start(tampered);
    ASSERT_EQ(network.replies().size(), 1u);
    network.replies().front()->deliver(4);
    ASSERT_TRUE(std::filesystem::exists(partPath));
    network.replies().front()->finish();

    EXPECT_FALSE(downloader.isRunning());
    EXPECT_TRUE(finishedPath.isEmpty()) << "哈希不符不能报成功";
    EXPECT_NE(failedMessage.indexOf(QStringLiteral("校验失败")), -1) << failedMessage.toStdString();
    EXPECT_NE(failedMessage.indexOf(QStringLiteral("SHA-256")), -1) << failedMessage.toStdString();
    EXPECT_FALSE(std::filesystem::exists(partPath)) << "哈希不符要删掉 .part";
    EXPECT_FALSE(std::filesystem::exists(finalPath)) << "哈希不符不能留下最终文件";

    failedMessage.clear();
    UpdateAsset corrected = tampered;
    corrected.sha256      = downloadAsset(payload).sha256;
    network.queueReply(payload);
    downloader.start(corrected);
    ASSERT_EQ(network.replies().size(), 2u) << "失败后应允许再次 start";
    network.replies().back()->finish();
    EXPECT_EQ(failedMessage, QString()) << failedMessage.toStdString();
    EXPECT_EQ(finishedPath, displayPath(finalPath));
    ASSERT_TRUE(std::filesystem::exists(finalPath));
    QFile saved{displayPath(finalPath)};
    ASSERT_TRUE(saved.open(QIODevice::ReadOnly));
    EXPECT_EQ(saved.readAll(), payload);
}

/**
 * @brief 钉住网络失败走中文原因、删掉半截文件且可重试
 * @details 网络层报错时不能把 Qt 的英文 errorString 直接摆给用户，也不能悄悄把半截包装成成品。
 */
TEST_F(UpdateCheckerFixture, DownloaderReportsNetworkFailureInChineseAndCanRetry)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const std::filesystem::path target    = pathOf(directory);
    const QByteArray           payload{"installer bytes"};
    const UpdateAsset          asset     = downloadAsset(payload);
    const std::filesystem::path finalPath = target / asset.name.toStdWString();
    const std::filesystem::path partPath  = partPathOf(finalPath);

    FakeNetwork      network;
    UpdateDownloader downloader{&network, target};
    QString          finishedPath;
    QString          failedMessage;
    QObject::connect(&downloader, &UpdateDownloader::finished, &downloader, [&](const QString &path) { finishedPath = path; });
    QObject::connect(&downloader, &UpdateDownloader::failed, &downloader, [&](const QString &message) { failedMessage = message; });

    network.queueReply(QByteArray{}, QNetworkReply::HostNotFoundError, 0);
    downloader.start(asset);
    ASSERT_EQ(network.replies().size(), 1u);
    network.replies().front()->finish();

    EXPECT_FALSE(downloader.isRunning());
    EXPECT_TRUE(finishedPath.isEmpty());
    EXPECT_NE(failedMessage.indexOf(QStringLiteral("下载更新失败")), -1) << failedMessage.toStdString();
    EXPECT_NE(failedMessage.indexOf(QStringLiteral("域名解析失败")), -1) << failedMessage.toStdString();
    EXPECT_NE(failedMessage.indexOf(QStringLiteral("重试")), -1) << failedMessage.toStdString();
    EXPECT_EQ(failedMessage.indexOf(QStringLiteral("Error")), -1) << "不该把 Qt 的英文原句交给用户：" << failedMessage.toStdString();
    EXPECT_FALSE(std::filesystem::exists(partPath));
    EXPECT_FALSE(std::filesystem::exists(finalPath));

    failedMessage.clear();
    network.queueReply(payload);
    downloader.start(asset);
    ASSERT_EQ(network.replies().size(), 2u);
    network.replies().back()->finish();
    EXPECT_EQ(failedMessage, QString()) << failedMessage.toStdString();
    EXPECT_EQ(finishedPath, displayPath(finalPath));
    ASSERT_TRUE(std::filesystem::exists(finalPath));
}

/**
 * @brief 钉住 cancel() 立即中止回应、删 .part、只发一次 cancelled，且之后还能重新下载
 * @details 取消走的是 abort 路径，不能再冒出一个 failed 或 finished 把界面文案盖掉。
 */
TEST_F(UpdateCheckerFixture, DownloaderCancelAbortsRemovesPartAndAllowsRestart)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const std::filesystem::path target    = pathOf(directory);
    const QByteArray           payload{"installer bytes to cancel"};
    const UpdateAsset          asset     = downloadAsset(payload);
    const std::filesystem::path finalPath = target / asset.name.toStdWString();
    const std::filesystem::path partPath  = partPathOf(finalPath);

    FakeNetwork      network;
    UpdateDownloader downloader{&network, target};
    QString          finishedPath;
    QString          failedMessage;
    int              cancelledCount = 0;
    QObject::connect(&downloader, &UpdateDownloader::finished, &downloader, [&](const QString &path) { finishedPath = path; });
    QObject::connect(&downloader, &UpdateDownloader::failed, &downloader, [&](const QString &message) { failedMessage = message; });
    QObject::connect(&downloader, &UpdateDownloader::cancelled, &downloader, [&]() { ++cancelledCount; });

    network.queueReply(payload);
    downloader.start(asset);
    ASSERT_EQ(network.replies().size(), 1u);
    FakeReply *reply = network.replies().front();
    reply->deliver(5);
    ASSERT_TRUE(std::filesystem::exists(partPath));

    downloader.cancel();
    EXPECT_FALSE(downloader.isRunning());
    EXPECT_TRUE(reply->aborted()) << "取消要真的 abort 回应";
    EXPECT_EQ(cancelledCount, 1);
    EXPECT_TRUE(finishedPath.isEmpty()) << "取消不能当成下载完成";
    EXPECT_TRUE(failedMessage.isEmpty()) << "取消不该报错：" << failedMessage.toStdString();
    EXPECT_FALSE(std::filesystem::exists(partPath)) << "取消要删掉 .part";
    EXPECT_FALSE(std::filesystem::exists(finalPath));

    downloader.cancel();
    EXPECT_EQ(cancelledCount, 1) << "没在下载时再取消不应重复通知";
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(network.aliveReplies(), 0) << "被取消的回应要释放";

    network.queueReply(payload);
    downloader.start(asset);
    ASSERT_EQ(network.replies().size(), 2u) << "取消后应允许重新下载";
    EXPECT_TRUE(downloader.isRunning());
    network.replies().back()->finish();
    EXPECT_EQ(failedMessage, QString()) << failedMessage.toStdString();
    EXPECT_EQ(finishedPath, displayPath(finalPath));
    ASSERT_TRUE(std::filesystem::exists(finalPath));
}

/**
 * @brief 钉住运行中重复 start 被忽略，不能起第二个请求把第一份 .part 盖掉
 */
TEST_F(UpdateCheckerFixture, DownloaderIgnoresStartWhileRunning)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const std::filesystem::path target = pathOf(directory);
    const QByteArray           payload{"one installer"};
    const UpdateAsset          asset   = downloadAsset(payload);
    const UpdateAsset          another = downloadAsset(payload, QStringLiteral("GyanisScribe-9.9.9-win64.exe"));

    FakeNetwork      network;
    UpdateDownloader downloader{&network, target};
    int              zeroProgress = 0;
    QObject::connect(&downloader, &UpdateDownloader::progress, &downloader, [&](const qint64 received, qint64) {
        if (received == 0)
        {
            ++zeroProgress;
        }
    });

    network.queueReply(payload);
    downloader.start(asset);
    ASSERT_EQ(network.replies().size(), 1u);
    downloader.start(another);
    EXPECT_EQ(network.replies().size(), 1u) << "运行中的 start 不能发第二个请求";
    EXPECT_EQ(zeroProgress, 1);
    EXPECT_TRUE(downloader.isRunning());
    EXPECT_EQ(network.lastRequest().url().toString(), asset.url) << "请求地址应仍是第一次的资产";

    QString finishedPath;
    QObject::connect(&downloader, &UpdateDownloader::finished, &downloader, [&](const QString &path) { finishedPath = path; });
    network.replies().front()->finish();
    EXPECT_EQ(finishedPath, displayPath(target / asset.name.toStdWString()));
    EXPECT_FALSE(std::filesystem::exists(target / another.name.toStdWString()));
}

/**
 * @brief 钉住目录建不起来时当场失败、不发请求、不进入运行态，同时仍可再次尝试
 * @details 缓存目录被一个同名文件占住时，应先报「无法准备更新下载目录」，而不是让请求发出去再莫名失败。
 */
TEST_F(UpdateCheckerFixture, DownloaderReportsUnusableDirectoryWithoutIssuingRequest)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const std::filesystem::path blocker = pathOf(directory) / L"NotADirectory";
    {
        QFile file{displayPath(blocker)};
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_EQ(file.write("x"), 1);
    }

    FakeNetwork      network;
    UpdateDownloader downloader{&network, blocker};
    QString          failedMessage;
    QString          finishedPath;
    QObject::connect(&downloader, &UpdateDownloader::finished, &downloader, [&](const QString &path) { finishedPath = path; });
    QObject::connect(&downloader, &UpdateDownloader::failed, &downloader, [&](const QString &message) { failedMessage = message; });

    const QByteArray payload{"installer bytes"};
    downloader.start(downloadAsset(payload));
    EXPECT_FALSE(downloader.isRunning());
    EXPECT_TRUE(finishedPath.isEmpty());
    EXPECT_NE(failedMessage.indexOf(QStringLiteral("无法准备更新下载目录")), -1) << failedMessage.toStdString();
    EXPECT_EQ(network.replies().size(), 0u) << "目录都没准备好就不该发请求";
}

/**
 * @brief 钉住析构时中止在飞回应、删 .part，且不接管注入网络的所有权
 * @details 窗口关闭或重建时下载器可能正在写半截文件；析构后既不能留垃圾，也不能让回调打到已析构对象。
 */
TEST_F(UpdateCheckerFixture, DownloaderDestructorAbortsRemovesPartialAndKeepsNetworkAlive)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const std::filesystem::path target    = pathOf(directory);
    const QByteArray           payload{"installer bytes in flight"};
    const UpdateAsset          asset     = downloadAsset(payload);
    const std::filesystem::path finalPath = target / asset.name.toStdWString();
    const std::filesystem::path partPath  = partPathOf(finalPath);

    auto        network  = std::make_unique<FakeNetwork>();
    FakeNetwork *borrowed = network.get();
    {
        UpdateDownloader downloader{borrowed, target};
        borrowed->queueReply(payload);
        downloader.start(asset);
        ASSERT_EQ(borrowed->replies().size(), 1u);
        borrowed->replies().front()->deliver(6);
        ASSERT_TRUE(std::filesystem::exists(partPath));
    }
    EXPECT_FALSE(std::filesystem::exists(partPath)) << "析构要删掉未完成的临时文件";
    EXPECT_FALSE(std::filesystem::exists(finalPath)) << "析构不能留下最终文件";
    EXPECT_TRUE(borrowed->replies().front()->aborted()) << "析构要先 abort 在飞回应";
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(borrowed->aliveReplies(), 0) << "被中止的回应要 deleteLater 释放";

    // 注入的网络仍归用例：能继续用，也没有跟着下载器一起析构
    borrowed->queueReply(payload);
    UpdateDownloader second{borrowed, target};
    QString          finishedPath;
    QObject::connect(&second, &UpdateDownloader::finished, &second, [&](const QString &path) { finishedPath = path; });
    second.start(asset);
    ASSERT_EQ(borrowed->replies().size(), 2u);
    borrowed->replies().back()->finish();
    EXPECT_EQ(finishedPath, displayPath(finalPath));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(borrowed->aliveReplies(), 0) << "被取消的与成功的回应都要释放";
}
