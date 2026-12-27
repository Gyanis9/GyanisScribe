#include "App/UpdateCheck.h"

#include "Base/Logger.h"
#include "Base/Paths.h"
#include "Base/Text.h"

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QUuid>
#include <QUrl>
#include <QVersionNumber>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <limits>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

namespace GyanisScribe::App
{
    namespace
    {
        /// 用同目录的一次替换保存安装包：失败时旧包原样保留，新包也还在临时路径
        [[nodiscard]] std::error_code replaceInstaller(const std::filesystem::path &source, const std::filesystem::path &target)
        {
#if defined(Q_OS_WIN)
            if (::MoveFileExW(source.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE)
            {
                return {};
            }
            return std::error_code{static_cast<int>(::GetLastError()), std::system_category()};
#else
            std::error_code error;
            std::filesystem::rename(source, target, error);
            return error;
#endif
        }

        /// 替换失败的新包另存到一个不会被后续重试截断的名字；同目录改名，保留 exe 后缀供直接运行
        [[nodiscard]] std::filesystem::path separateRetainedInstaller(const std::filesystem::path &finalPath)
        {
            const auto unique = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdWString();
            return finalPath.parent_path() / std::filesystem::path{finalPath.stem().wstring() + L".verified-" + unique + finalPath.extension().wstring()};
        }

        /// 把网络错误枚举换成可读名：文案里塞一个数字用户没法照做
        [[nodiscard]] QString errorStringOf(const QNetworkReply::NetworkError error)
        {
            switch (error)
            {
                case QNetworkReply::TimeoutError:
                    return QString::fromUtf8(Base::uiTextUtf8("超时"));
                case QNetworkReply::HostNotFoundError:
                    return QString::fromUtf8(Base::uiTextUtf8("域名解析失败"));
                case QNetworkReply::ConnectionRefusedError:
                    return QString::fromUtf8(Base::uiTextUtf8("连接被拒绝"));
                case QNetworkReply::TemporaryNetworkFailureError:
                case QNetworkReply::NetworkSessionFailedError:
                case QNetworkReply::RemoteHostClosedError:
                    return QString::fromUtf8(Base::uiTextUtf8("连接中断"));
                default:
                    return QString::fromUtf8(Base::uiTextUtf8("网络错误"));
            }
        }

        /// 版本号前那个 v 是标签的写法，比较前要去掉（大小写都认，GitHub 上两种都见过）
        [[nodiscard]] QString versionTextOf(const QString &tag)
        {
            auto text = tag.trimmed();
            if (text.startsWith(QLatin1Char('v')) || text.startsWith(QLatin1Char('V')))
            {
                text.remove(0, 1);
            }
            return text;
        }

        /// 摘要只认 sha256:<64 位十六进制>；合格的存成不带前缀的小写十六进制，其余一律判不合格
        [[nodiscard]] std::optional<QString> sha256Of(const QJsonValue &digest)
        {
            if (!digest.isString())
            {
                return std::nullopt;
            }
            const auto text = digest.toString();
            constexpr auto kPrefix = std::string_view{"sha256:"};
            if (text.size() != static_cast<qsizetype>(kPrefix.size()) + 64 || !text.startsWith(QString::fromLatin1(kPrefix.data(), static_cast<qsizetype>(kPrefix.size()))))
            {
                return std::nullopt;
            }
            const auto hex = text.mid(static_cast<qsizetype>(kPrefix.size()));
            for (const auto character: hex)
            {
                const auto lower = character.toLower();
                if (!((lower >= QLatin1Char('0') && lower <= QLatin1Char('9')) || (lower >= QLatin1Char('a') && lower <= QLatin1Char('f'))))
                {
                    return std::nullopt;
                }
            }
            return hex.toLower();
        }

        /// 从 latest 回应的 assets 里挑出与标签同名、地址/大小/摘要都合格的安装包；任何一项不对都只当没有
        [[nodiscard]] std::optional<UpdateAsset> installerOf(const QJsonObject &release, const QString &tagName)
        {
            const auto assets = release.value(QStringLiteral("assets"));
            if (!assets.isArray())
            {
                return std::nullopt;
            }
            const auto expectedName = QStringLiteral("GyanisScribe-") + versionTextOf(tagName) + QStringLiteral("-win64.exe");
            for (const auto &entry: assets.toArray())
            {
                const auto asset = entry.toObject();
                if (asset.value(QStringLiteral("name")).toString() != expectedName)
                {
                    continue;
                }
                const auto urlText = asset.value(QStringLiteral("browser_download_url"));
                if (!urlText.isString())
                {
                    return std::nullopt;
                }
                const QUrl url{urlText.toString()};
                if (!url.isValid() || url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0 || url.host().isEmpty())
                {
                    return std::nullopt;
                }
                const auto sizeValue = asset.value(QStringLiteral("size"));
                const auto size      = sizeValue.toDouble(-1.0);
                if (!sizeValue.isDouble() || !std::isfinite(size) || size <= 0.0 || size > static_cast<double>(std::numeric_limits<qint64>::max())
                    || std::trunc(size) != size)
                {
                    return std::nullopt;
                }
                const auto digest = sha256Of(asset.value(QStringLiteral("digest")));
                if (!digest)
                {
                    return std::nullopt;
                }
                return UpdateAsset{expectedName, url.toString(), static_cast<qint64>(size), *digest};
            }
            return std::nullopt;
        }
    } // namespace

    Base::Expected<UpdateRelease> parseLatestRelease(const QByteArray &payload)
    {
        const auto document = QJsonDocument::fromJson(payload);
        if (!document.isObject())
        {
            return std::unexpected(
                    Base::Error{Base::ErrorCode::InvalidArgument, Base::uiTextUtf8("检查更新的响应不是有效的发布信息（不是 JSON 对象）：可能是网络请求被拦截，请稍后重试")});
        }

        const auto object = document.object();
        const auto tag    = object.value(QStringLiteral("tag_name"));
        if (!tag.isString() || tag.toString().trimmed().isEmpty())
        {
            return std::unexpected(Base::Error{Base::ErrorCode::InvalidArgument, Base::uiTextUtf8("发布信息中缺少版本标签：请前往发布页查看是否有新版本")});
        }

        const auto page = object.value(QStringLiteral("html_url"));
        if (!page.isString() || page.toString().trimmed().isEmpty())
        {
            return std::unexpected(Base::Error{Base::ErrorCode::InvalidArgument, Base::uiTextUtf8("发布信息中缺少发布页地址：请前往发布页查看是否有新版本")});
        }

        const auto tagName = tag.toString().trimmed();
        return UpdateRelease{.tagName = tagName, .pageUrl = page.toString().trimmed(), .installer = installerOf(object, tagName)};
    }

    QString failureMessageFor(const QNetworkReply::NetworkError error, const int httpStatus)
    {
        switch (error)
        {
            case QNetworkReply::ContentNotFoundError:
                // 私有仓库与「还没有发布过正式版」在未鉴权的接口上是同一个 404，两种都只能这么提示
                return QString::fromUtf8(Base::uiTextUtf8("无法获取发布信息（404）：仓库尚未公开，或尚未发布正式版。请前往发布页查看"));
            case QNetworkReply::AuthenticationRequiredError:
            case QNetworkReply::ContentAccessDenied:
                return QString::fromUtf8(
                        Base::uiFormat(Base::uiTextUtf8("GitHub 拒绝了本次请求（HTTP {}）：可能是请求过于频繁，或网络请求被拦截。请稍后重试，或直接访问发布页"), httpStatus)
                                .c_str());
            case QNetworkReply::TimeoutError:
            case QNetworkReply::HostNotFoundError:
            case QNetworkReply::ConnectionRefusedError:
            case QNetworkReply::TemporaryNetworkFailureError:
            case QNetworkReply::NetworkSessionFailedError:
            case QNetworkReply::RemoteHostClosedError:
                return QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("无法连接 GitHub（{}）：请检查网络或代理后重试，或直接访问发布页"), errorStringOf(error).toStdString()).c_str());
            default:
                return QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("检查更新失败（{}）：请稍后重试，或直接访问发布页"), errorStringOf(error).toStdString()).c_str());
        }
    }

    UpdateVerdict failureVerdictFor(const QNetworkReply::NetworkError error, const int httpStatus)
    {
        return UpdateVerdict{false, failureMessageFor(error, httpStatus), QString::fromLatin1(kReleasePageUrl.data(), static_cast<qsizetype>(kReleasePageUrl.size()))};
    }

    UpdateVerdict verdictFor(const QString &runningVersion, const UpdateRelease &release)
    {
        const auto running = QVersionNumber::fromString(versionTextOf(runningVersion));
        if (running.isNull())
        {
            return UpdateVerdict{
                    false,
                    QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("无法读取本机版本号「{}」，无法与最新版本比较。请前往发布页查看"), runningVersion.toStdString()).c_str()),
                    QString{}};
        }

        const auto latestText = versionTextOf(release.tagName);
        const auto latest     = QVersionNumber::fromString(latestText);
        if (latest.isNull())
        {
            return UpdateVerdict{false,
                                 QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("无法读取发布页上的版本标签「{}」，无法与本机版本比较"), release.tagName.toStdString()).c_str()),
                                 QString{}};
        }

        if (QVersionNumber::compare(latest, running) > 0)
        {
            if (release.installer.has_value())
            {
                return UpdateVerdict{
                        true,
                        QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("有新版本 {}（本机 {}）：可以直接在软件里下载并安装。"), latestText.toStdString(), runningVersion.toStdString()).c_str()),
                        release.pageUrl,
                        release.installer};
            }
            return UpdateVerdict{
                    true,
                    QString::fromUtf8(
                            Base::uiFormat(Base::uiTextUtf8("有新版本 {}（本机 {}）：点击该行打开下载页"), latestText.toStdString(), runningVersion.toStdString()).c_str()),
                    release.pageUrl};
        }
        return UpdateVerdict{false, QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("已是最新（{}）"), runningVersion.toStdString()).c_str()), QString{}};
    }

    UpdateChecker::UpdateChecker(QObject *parent) : QObject(parent), m_network(new QNetworkAccessManager(this))
    {
    }

    UpdateChecker::UpdateChecker(QNetworkAccessManager *network, QObject *parent) : QObject(parent), m_network(network)
    {
    }

    UpdateChecker::~UpdateChecker()
    {
        if (m_reply != nullptr)
        {
            // 析构时把还在飞的那条掐掉：让它把结果投回一个半死的对象，比这次检查没做完糟得多
            m_reply->abort();
        }
    }

    bool UpdateChecker::isRunning() const noexcept
    {
        return m_reply != nullptr;
    }

    void UpdateChecker::check()
    {
        if (m_reply != nullptr)
        {
            // 上一次还在飞：直接忽略这一按，不排队也不并发
            return;
        }

        QNetworkRequest request{QUrl{QString::fromLatin1(kReleaseApiUrl.data(), static_cast<qsizetype>(kReleaseApiUrl.size()))}};
        // GitHub 对没有 UA 的请求直接回 403；Accept 指明要 v3 的 JSON
        request.setRawHeader("User-Agent", QByteArrayLiteral("GyanisScribe-Updater/") + QCoreApplication::applicationVersion().toUtf8());
        request.setRawHeader("Accept", "application/vnd.github+json");
        request.setTransferTimeout(15000);
        // HTTP/2 默认开启时整个进程共用一条连接，单流吞吐会被服务端或中间设备压到几十 KB/s：
        // 显式钉住 HTTP/1.1；重定向沿用原请求属性，跳到资产域名后仍然是 HTTP/1.1
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);

        m_reply              = m_network->get(request);
        QNetworkReply *reply = m_reply.data();
        QObject::connect(reply, &QNetworkReply::finished, this,
                         [this, reply]
                         {
                             // 先摘下再通知：槽里 isRunning() 要看这一条已经收场，当场再点一次 check()
                             // 也不能被还在飞的那一份旧值挡回去。槽里可能已经发出了下一条新的请求，
                             // 所以 m_reply 只在这里清一次，emit 之后不再回头碰它
                             m_reply = nullptr;
                             if (reply->error() != QNetworkReply::NoError)
                             {
                                 // 英文原文只进日志：界面上那行要给中文原因与下一步做法
                                 const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                                 Base::Logger::warning(std::format("检查更新失败：{}（HTTP {}）", reply->errorString().toStdString(), status));
                                 emit finished(failureVerdictFor(reply->error(), status));
                                 reply->deleteLater();
                                 return;
                             }

                             const auto parsed = parseLatestRelease(reply->readAll());
                             if (!parsed)
                             {
                                 Base::Logger::warning(std::format("检查更新的回应读不出来：{}", parsed.error().message));
                                 emit finished(UpdateVerdict{false, QString::fromStdString(parsed.error().message),
                                                             QString::fromLatin1(kReleasePageUrl.data(), static_cast<qsizetype>(kReleasePageUrl.size()))});
                                 reply->deleteLater();
                                 return;
                             }

                             emit finished(verdictFor(QCoreApplication::applicationVersion(), *parsed));
                             reply->deleteLater();
                         });
    }

    bool launchUpdateInstaller(const QString &installerPath)
    {
        return QProcess::startDetached(installerPath, {QStringLiteral("/S"), QStringLiteral("/UPDATE")});
    }

    UpdateDownloader::UpdateDownloader(QNetworkAccessManager *network, QObject *parent) : QObject(parent), m_network(network)
    {
    }

    UpdateDownloader::UpdateDownloader(QNetworkAccessManager *network, std::filesystem::path directory, QObject *parent) :
        QObject(parent), m_network(network), m_directory(std::move(directory))
    {
    }

    UpdateDownloader::~UpdateDownloader()
    {
        if (m_reply != nullptr)
        {
            // 析构时不再接任何回应信号：abort() 可能同步发 finished，槽里不能再回碰半死的对象
            const QPointer<QNetworkReply> reply = m_reply;
            m_reply                             = nullptr;
            QObject::disconnect(reply, nullptr, this, nullptr);
            reply->abort();
            if (reply != nullptr)
            {
                reply->deleteLater();
            }
        }
        discardPartial();
        // 当前有效副本是替换失败时明确留给用户手动运行的成品；只有被取代的旧副本由析构尽力回收
        removeObsoleteRetainedInstallers();
    }

    bool UpdateDownloader::isRunning() const noexcept
    {
        return m_reply != nullptr;
    }

    bool UpdateDownloader::isTrackedRetainedPath(const std::filesystem::path &path) const
    {
        if (!m_retainedPath.empty() && m_retainedPath == path)
        {
            return true;
        }
        for (const auto &candidate: m_obsoleteRetainedPaths)
        {
            if (candidate == path)
            {
                return true;
            }
        }
        return false;
    }

    void UpdateDownloader::removeObsoleteRetainedInstallers() noexcept
    {
        for (auto next = m_obsoleteRetainedPaths.begin(); next != m_obsoleteRetainedPaths.end();)
        {
            std::error_code error;
            std::filesystem::remove(*next, error);
            if (error)
            {
                try
                {
                    Base::Logger::warning(std::format("更新保留包暂时删不掉：{}（{}）；文件仍在该路径，关闭占用后再试或手动删除", Base::Paths::toDisplayText(*next).toStdString(), error.message()));
                } catch (...)
                {
                    // 日志也只是告知路径，失败不能让它从析构或网络回调里逃出
                }
                ++next;
                continue;
            }
            next = m_obsoleteRetainedPaths.erase(next);
        }
    }

    void UpdateDownloader::start(const UpdateAsset &asset)
    {
        if (m_reply != nullptr)
        {
            return;
        }
        // 上次成功替换后没能清掉的副本在这里再试；仍有效的新包不在此列，网络失败或取消不能把它丢掉
        removeObsoleteRetainedInstallers();
        const auto directory = m_directory.empty() ? Base::Paths::cacheDirectory() / "Updates" : m_directory;
        if (const auto ensured = Base::Paths::ensureDirectory(directory); !ensured)
        {
            // ensureDirectory 的正文已带目录与原因，这里只补一句「这是下载更新要用的目录」
            emit failed(QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("无法准备更新下载目录：{}"), ensured.error().message).c_str()));
            return;
        }
        m_finalPath = directory / std::filesystem::path{asset.name.toStdWString()};
        m_partPath  = std::filesystem::path{m_finalPath.wstring() + L".part"};
        if (isTrackedRetainedPath(m_partPath))
        {
            // 另存失败时只保住了原 .part；它或待清理的旧份仍占着这个名字，本次下载改用独立临时名
            m_partPath = std::filesystem::path{m_finalPath.wstring() + L"." + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdWString() + L".part"};
        }
        m_asset     = asset;
        m_received  = 0;
        m_hash      = std::make_unique<QCryptographicHash>(QCryptographicHash::Sha256);
        m_file      = std::make_unique<QFile>(QString::fromStdWString(m_partPath.wstring()));
        if (!m_file->open(QIODevice::WriteOnly | QIODevice::Truncate))
        {
            const auto reason = m_file->errorString();
            discardPartial();
            emit failed(QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("无法写入更新文件（{}）：请检查缓存目录是否可写，然后重试"), reason.toStdString()).c_str()));
            return;
        }

        QNetworkRequest request{QUrl{asset.url}};
        request.setTransferTimeout(15000);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        // 与检查更新同一原因：不让安装包下载落到 HTTP/2 的单条连接与单条流上
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        m_reply              = m_network->get(request);
        QNetworkReply *reply = m_reply.data();
        QObject::connect(reply, &QNetworkReply::readyRead, this,
                         [this, reply]
                         {
                             if (m_reply != reply)
                             {
                                 return;
                             }
                             appendData(reply->readAll());
                         });
        QObject::connect(reply, &QNetworkReply::finished, this,
                         [this, reply]
                         {
                             // 取消与析构先把 m_reply 摘掉再 abort：旧回应迟到的 finished 只能自己清掉
                             if (m_reply != reply)
                             {
                                 reply->deleteLater();
                                 return;
                             }
                             finishReply(reply);
                         });
        emit progress(0, asset.size);
    }

    void UpdateDownloader::appendData(const QByteArray &data)
    {
        if (data.isEmpty() || m_reply == nullptr || !m_asset.has_value() || m_file == nullptr)
        {
            return;
        }
        if (m_file->write(data) != data.size())
        {
            QPointer<QNetworkReply> reply = m_reply;
            m_reply                       = nullptr;
            if (reply != nullptr)
            {
                reply->abort();
                reply->deleteLater();
            }
            discardPartial();
            emit failed(QString::fromUtf8(Base::uiTextUtf8("写入更新文件失败：磁盘空间不足或缓存目录不可写，请清理后重试").c_str()));
            return;
        }
        // flush 返回假或设备置错都说明数据没能安全落到临时文件：不能把没写下去的字节算进进度与哈希
        if (!m_file->flush() || m_file->error() != QFileDevice::NoError)
        {
            const QString reason = m_file->errorString();
            QPointer<QNetworkReply> reply = m_reply;
            m_reply = nullptr;
            if (reply != nullptr)
            {
                reply->abort();
                reply->deleteLater();
            }
            discardPartial();
            emit failed(QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("写入更新文件失败（{}）：磁盘空间不足或缓存目录不可写，请清理后重试"), reason.toStdString()).c_str()));
            return;
        }
        m_hash->addData(data);
        m_received += data.size();
        emit progress(m_received, m_asset->size);
    }

    void UpdateDownloader::finishReply(QNetworkReply *reply)
    {
        const auto error = reply->error();
        if (error != QNetworkReply::NoError)
        {
            const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            Base::Logger::warning(std::format("下载更新失败：{}（HTTP {}）", reply->errorString().toStdString(), status));
            m_reply = nullptr;
            discardPartial();
            reply->deleteLater();
            emit failed(QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("下载更新失败：{}，请重试"), errorStringOf(error).toStdString()).c_str()));
            return;
        }

        appendData(reply->readAll());
        if (m_reply != reply)
        {
            // appendData 写盘失败时已经收场并通知过了
            reply->deleteLater();
            return;
        }

        if (m_file == nullptr || !m_asset.has_value() || !m_hash)
        {
            m_reply = nullptr;
            discardPartial();
            reply->deleteLater();
            return;
        }
        const auto asset = *m_asset;
        const auto failOnDiskWrite = [this, reply](const QString &reason)
        {
            m_reply = nullptr;
            discardPartial();
            reply->deleteLater();
            emit failed(QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("写入更新文件失败（{}）：磁盘空间不足或缓存目录不可写，请清理后重试"), reason.toStdString()).c_str()));
        };
        // close() 会冲刷缓冲；返回 void，所以错误只能从 flush() 的返回与设备 error() 判读
        if (!m_file->flush() || m_file->error() != QFileDevice::NoError)
        {
            failOnDiskWrite(m_file->errorString());
            return;
        }
        m_file->close();
        if (m_file->error() != QFileDevice::NoError)
        {
            failOnDiskWrite(m_file->errorString());
            return;
        }
        if (m_received != asset.size)
        {
            m_reply = nullptr;
            discardPartial();
            reply->deleteLater();
            emit failed(QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("更新包大小不符（应为 {} 字节，实际 {} 字节）：请重试下载"), asset.size, m_received).c_str()));
            return;
        }
        // 增量哈希只覆盖「交给 QFile 的数据」。flush/close 静默丢字节时它仍会通过，所以关文件后再从磁盘回读一遍
        if (!m_file->open(QIODevice::ReadOnly))
        {
            const QString reason = m_file->errorString();
            m_reply = nullptr;
            discardPartial();
            reply->deleteLater();
            emit failed(QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("无法回读更新包以完成校验（{}）：请检查缓存目录后重试下载"), reason.toStdString()).c_str()));
            return;
        }
        QCryptographicHash diskHash{QCryptographicHash::Sha256};
        qint64 onDisk = 0;
        while (!m_file->atEnd())
        {
            const auto chunk = m_file->read(1024 * 1024);
            if (chunk.isEmpty())
            {
                break;
            }
            diskHash.addData(chunk);
            onDisk += chunk.size();
        }
        const bool diskReadFailed = m_file->error() != QFileDevice::NoError;
        const QString diskReadError = m_file->errorString();
        m_file->close();
        if (diskReadFailed)
        {
            m_reply = nullptr;
            discardPartial();
            reply->deleteLater();
            emit failed(QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("无法回读更新包以完成校验（{}）：请检查缓存目录后重试下载"), diskReadError.toStdString()).c_str()));
            return;
        }
        if (onDisk != asset.size)
        {
            m_reply = nullptr;
            discardPartial();
            reply->deleteLater();
            emit failed(QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("更新包写入不完整（应为 {} 字节，实际落盘 {} 字节）：请重试下载"), asset.size, onDisk).c_str()));
            return;
        }
        const auto actualDigest = QString::fromLatin1(diskHash.result().toHex());
        if (actualDigest != asset.sha256)
        {
            m_reply = nullptr;
            discardPartial();
            reply->deleteLater();
            emit failed(QString::fromUtf8(Base::uiTextUtf8("更新包校验失败（SHA-256 不一致）：请重试下载").c_str()));
            return;
        }

        const auto finalPath = m_finalPath;
        const auto partPath  = m_partPath;
        const auto replaceError = replaceInstaller(partPath, finalPath);
        if (replaceError)
        {
            m_reply = nullptr;
            // 旧包可能正被占用或没有替换权限：先保住刚校验的新包，再把它前面的保留份转为待清理
            const auto candidatePath = separateRetainedInstaller(finalPath);
            std::error_code keepError;
            std::filesystem::rename(partPath, candidatePath, keepError);
            const auto retainedPath = keepError ? partPath : candidatePath;
            const auto previousRetained = std::exchange(m_retainedPath, retainedPath);
            if (!previousRetained.empty() && previousRetained != retainedPath)
            {
                m_obsoleteRetainedPaths.push_back(previousRetained);
            }
            discardPartial(true);
            removeObsoleteRetainedInstallers();
            reply->deleteLater();
            emit failed(QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("无法保存更新包（{}）：旧安装包未改动，新包已保留在 {}。请重试，或手动运行保留的安装包"), replaceError.message(), Base::Paths::toDisplayText(retainedPath).toStdString()).c_str()));
            return;
        }
        // 先清在飞标记与临时态再发信号：槽里 isRunning() 为假，也可以立刻重试或再次 start()
        m_reply = nullptr;
        discardPartial();
        // 最终包已是新的校验成品，此前保留的各份都只待清理；没删掉的本下载器仍追踪，下次操作或析构再试
        if (!m_retainedPath.empty())
        {
            m_obsoleteRetainedPaths.push_back(m_retainedPath);
            m_retainedPath.clear();
        }
        removeObsoleteRetainedInstallers();
        reply->deleteLater();
        emit progress(asset.size, asset.size);
        emit finished(Base::Paths::toDisplayText(finalPath));
    }

    void UpdateDownloader::cancel()
    {
        if (m_reply == nullptr)
        {
            return;
        }
        QPointer<QNetworkReply> reply = m_reply;
        m_reply                       = nullptr;
        reply->abort();
        discardPartial();
        reply->deleteLater();
        emit cancelled();
    }

    void UpdateDownloader::discardPartial(const bool keepVerifiedPart)
    {
        if (m_file != nullptr)
        {
            if (m_file->isOpen())
            {
                m_file->close();
            }
            m_file.reset();
        }
        m_hash.reset();
        // 已验证并另存的成品由保留清单管理；这里不碰它，下载失败或取消只清当前临时文件
        if (!keepVerifiedPart && !m_partPath.empty() && !isTrackedRetainedPath(m_partPath))
        {
            std::error_code ignored;
            std::filesystem::remove(m_partPath, ignored);
        }
        m_partPath.clear();
        m_finalPath.clear();
        m_asset.reset();
        m_received = 0;
    }

} // namespace GyanisScribe::App
