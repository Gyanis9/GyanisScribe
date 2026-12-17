// 检查更新的判据既落在纯函数上（解析 GitHub 的 latest 回应、拿本机版本与它比），
// 也落在 UpdateChecker 的收场时序上：网络入口换成离线替身，CI 不依赖 GitHub 的可用性与限额。

#include "App/UpdateCheck.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QIODevice>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QString>
#include <QUrl>

#include <algorithm>
#include <deque>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

using GyanisScribe::App::failureMessageFor;
using GyanisScribe::App::failureVerdictFor;
using GyanisScribe::App::parseLatestRelease;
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
            QNetworkReply(parent), m_payload(payload)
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
            m_aborted = true;
        }

        [[nodiscard]] qint64 bytesAvailable() const override
        {
            return (m_payload.size() - m_offset) + QNetworkReply::bytesAvailable();
        }

        [[nodiscard]] bool isSequential() const override
        {
            return true;
        }

        /// 把这一条回应按真实回应的次序收场
        void finish()
        {
            setFinished(true);
            emit finished();
        }

        [[nodiscard]] bool aborted() const noexcept
        {
            return m_aborted;
        }

    protected:
        [[nodiscard]] qint64 readData(char *data, const qint64 maxSize) override
        {
            const qint64 left = m_payload.size() - m_offset;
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
        network->replies().front()->finish();
    }
    EXPECT_TRUE(got.hasNewer) << got.message.toStdString();
    EXPECT_EQ(got.link, QStringLiteral("https://example.invalid/release"));
    // 检查器析构后替身仍归用例：还能接着用自己、也没有跟着被删
    EXPECT_EQ(borrowed->replies().size(), 1u);
}