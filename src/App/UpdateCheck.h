/**
 * @file UpdateCheck.h
 * @brief 检查有没有新版本：数据源是本仓的 GitHub Releases
 * @author Gyanis
 * @date 2026-10-11
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Types.h"

#include <QByteArray>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QString>

#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

class QNetworkAccessManager;
class QCryptographicHash;
class QFile;

namespace GyanisScribe::App
{

    /// 数据源：本仓的 GitHub Releases。仓址一搬家，这两条要成对改（一个问、一个给用户点）
    inline constexpr std::string_view kReleaseApiUrl  = "https://api.github.com/repos/Gyanis9/GyanisScribe/releases/latest";
    inline constexpr std::string_view kReleasePageUrl = "https://github.com/Gyanis9/GyanisScribe/releases";

    /**
     * @brief 最新正式版里可供软件内下载安装的 Windows 安装包
     * @details 只有名称、地址、大小与摘要四项都通过校验的资产才会出现在这里；
     *          任何一项不满足都当作「没有可用的安装包」，让界面退回打开下载页的旧路径。
     */
    struct UpdateAsset
    {
        QString name;     ///< 资产文件名，同时也是缓存目录里的落盘文件名
        QString url;      ///< browser_download_url，https 且带主机名
        qint64  size = 0; ///< 资产字节数，必须为正
        QString sha256;   ///< GitHub digest 去掉前缀后的 64 位小写十六进制 SHA-256
    };

    /**
     * @brief 最新一个正式版的摘要
     * @details 草稿与预发布由 releases/latest 自己排除，这里不再判一次：本仓只发正式版，
     *          多一道判会让「发了预发布之后检查忽然失效」这种问题多一个可能的原因。
     */
    struct UpdateRelease
    {
        QString tagName; ///< 形如 v0.0.2 的标签
        QString pageUrl; ///< 发布页地址，点一下去下载
        std::optional<UpdateAsset> installer; ///< 清单里名称、地址、大小与摘要都合格的安装包；没有时为空
    };

    /**
     * @brief 解析 GitHub Releases 的 latest 响应
     * @param payload 响应正文（JSON）
     * @return 成功返回标签、发布页与合格的安装包（没有就为空）；不是对象、缺字段或字段不是字符串时返回 InvalidArgument 并点名缺了什么
     */
    [[nodiscard]] Base::Expected<UpdateRelease> parseLatestRelease(const QByteArray &payload);

    /**
     * @brief 这一次检查该怎么告诉用户
     * @details 三件事分开装：有没有新版、要说的一句、以及要不要给一个能点的链接。
     *          检查失败也走这里（message 写原因、link 留发布页），于是界面只需一套展示逻辑。
     */
    struct UpdateVerdict
    {
        bool    hasNewer = false; ///< 有没有比本机版本新的正式版
        QString message;          ///< 一行中文状态
        QString link;             ///< 要给用户点的时候给发布页：有新版本或检查失败；其余情况为空
        std::optional<UpdateAsset> installer; ///< 有新版本且清单里有合格安装包时带上它，供软件内下载
    };

    /**
     * @brief 拿本机版本与最新版比一比，拼出要说给用户的那一句
     * @param runningVersion 本机版本（QApplication::applicationVersion()）
     * @param release 最新正式版
     * @return 判定与文案；两边版本号有任一个解析不出来时按「没法比」处理，并把原因写进文案
     */
    [[nodiscard]] UpdateVerdict verdictFor(const QString &runningVersion, const UpdateRelease &release);

    /**
     * @brief 把一次失败的检查翻成用户能照做的一句话
     * @param error Qt 报的网络错误
     * @param httpStatus HTTP 状态码，没走到响应时为 0
     * @return 中文原因（大类名与 HTTP 状态码）+ 替代做法；不放 Qt 的英文原句
     * @details 分三档写：404（仓库没公开或还没发布）、403（限流或被拦）、连不上（网络/代理）。
     *          其余归到一档通用文案里并带上中文原因名，不把 Qt 的英文原句直接摆给用户。
     */
    [[nodiscard]] QString failureMessageFor(QNetworkReply::NetworkError error, int httpStatus);

    /**
     * @brief 把一次失败的检查拼成交回界面的判定
     * @param error Qt 报的网络错误
     * @param httpStatus HTTP 状态码，没走到响应时为 0
     * @return 没有新版、正文走 failureMessageFor、链接给发布页
     * @details 产出路径与用例共用这一处：只让用例叫 failureMessageFor 的话，
     *          真正给用户看的那句话仍会退回 Qt 的英文原句。
     */
    [[nodiscard]] UpdateVerdict failureVerdictFor(QNetworkReply::NetworkError error, int httpStatus);

    /**
     * @brief 去 GitHub 问一次最新正式版
     * @details 只做「查」：有新版本且清单里有合格安装包时，判定里会带上它供 UpdateDownloader 下载；
     *          没有合格安装包就退回发布页让用户自己去点。
     *          失败不重试也不弹窗，原因同时进日志与回调——检查更新失败不该打断任何正事。
     */
    class UpdateChecker : public QObject
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造检查器
         * @param parent Qt 父对象
         */
        explicit UpdateChecker(QObject *parent = nullptr);

        /**
         * @brief 用给定的网络入口构造检查器，供用例换上一只离线替身
         * @param network 网络入口，所有权仍归使用方，寿命必须盖过本对象
         * @param parent Qt 父对象
         */
        explicit UpdateChecker(QNetworkAccessManager *network, QObject *parent = nullptr);

        /// 析构：把还在飞的请求收掉
        ~UpdateChecker() override;

        /// 发起一次检查；上一次还没回来时忽略这一次，不排队也不并发
        void check();

        /**
         * @brief 上一次检查还在飞吗
         * @return true 表示请求已发出、结果还没回来
         * @details 界面按它决定按钮还该不该灰着：只凭 check() 里的重入守卫，界面会以为按过了
         */
        [[nodiscard]] bool isRunning() const noexcept;

    signals:
        /// 有结果了：成功与失败都走这一条
        void finished(const GyanisScribe::App::UpdateVerdict &verdict);

    private:
        QNetworkAccessManager  *m_network = nullptr; ///< 网络入口；默认构造里归本对象，注入构造里不拥有
        QPointer<QNetworkReply> m_reply;             ///< 正在飞的那一条，重入与析构都要看它
    };

    /**
     * @brief 把已经下载并校验通过的安装包交给系统启动，参数固定为静默更新模式
     * @param installerPath 安装包路径（通常是缓存目录下那个 exe）
     * @return QProcess::startDetached 是否成功把进程交出去
     */
    [[nodiscard]] bool launchUpdateInstaller(const QString &installerPath);

    /**
     * @brief 把清单里的安装包下到本地并校验大小与 SHA-256
     * @details 目标目录是 Base::Paths::cacheDirectory() / "Updates"；下载先写 <name>.part，
     *          校验通过才改名为最终文件。网络错误、校验失败、取消与析构都会清掉 .part；
     *          失败或取消之后可以再次 start() 重试。替换失败时，已验证的新包放在本下载器唯一的有效保留槽；
     *          再次替换失败只更新该槽并清理被取代的副本。网络失败、取消、重试与析构保留有效副本供手动运行；
     *          替换成功后清理它及此前被取代的副本，清理失败则保留追踪，后续 start()、替换与析构继续重试。
     *          网络入口只借用，不拥有。
     */
    class UpdateDownloader : public QObject
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造下载器，落盘目录取生产缓存目录
         * @param network 网络入口，所有权仍归使用方，寿命必须盖过本对象
         * @param parent Qt 父对象
         */
        explicit UpdateDownloader(QNetworkAccessManager *network, QObject *parent = nullptr);

        /**
         * @brief 用指定目录构造下载器，供用例把落盘位置换到临时目录
         * @param network 网络入口，所有权仍归使用方
         * @param directory 落盘目录；为空时退回 Base::Paths::cacheDirectory() / "Updates"
         * @param parent Qt 父对象
         */
        UpdateDownloader(QNetworkAccessManager *network, std::filesystem::path directory, QObject *parent = nullptr);

        /// 析构：掐掉还在飞的请求，清理未完成的临时文件；尽力清理被取代的旧副本，保留当前已验证副本供手动运行
        ~UpdateDownloader() override;

        /**
         * @brief 开始下载一份安装包
         * @param asset 已通过清单校验的资产
         * @details 下载中忽略再次调用；一开始就发 progress(0, size)；失败或取消后可再次调用重试。
         */
        void start(const UpdateAsset &asset);

        /// 取消当前下载：中止请求、删掉 .part、发 cancelled()；没有在下载时什么也不做
        void cancel();

        /**
         * @brief 当前是否有下载在飞
         * @return true 表示请求已发出、尚未收场
         */
        [[nodiscard]] bool isRunning() const noexcept;

    signals:
        /// 收到更多字节：received 为累计已写盘字节数，total 为清单里的大小
        void progress(qint64 received, qint64 total);

        /// 下载、大小与 SHA-256 全部通过并原子替换最终文件之后发出
        void finished(const QString &installerPath);

        /// 下载、校验或替换失败：正文是中文原因与下一步做法；替换失败时保留或更新本下载器的已验证新包
        void failed(const QString &message);

        /// 用户取消或析构中止了下载：.part 已清理
        void cancelled();

    private:
        /// 把刚读到的字节写盘并计入哈希，同时发出累计进度；写盘失败时中止并清理
        void appendData(const QByteArray &data);
        /// 回应结束：读尾、校验、替换或清理失败，再通知界面
        void finishReply(QNetworkReply *reply);
        /// 当前路径是否仍是本下载器追踪的保留副本
        [[nodiscard]] bool isTrackedRetainedPath(const std::filesystem::path &path) const;
        /// 尝试删除被取代的保留副本；删除失败的路径继续追踪并写日志，供后续操作或析构重试
        void removeObsoleteRetainedInstallers() noexcept;
        /// 关文件、清哈希、清空在飞的下载状态；未保留时删掉临时文件
        void discardPartial(bool keepVerifiedPart = false);

        QNetworkAccessManager        *m_network = nullptr; ///< 网络入口；不拥有
        QPointer<QNetworkReply>       m_reply;            ///< 正在飞的那一条
        std::optional<UpdateAsset>    m_asset;            ///< 当前下载的资产
        std::filesystem::path         m_directory;        ///< 用例指定的落盘目录；空表示默认缓存目录
        std::filesystem::path         m_partPath;         ///< 正在写的 .part 路径
        std::filesystem::path         m_finalPath;        ///< 校验通过后要改名到的最终路径
        std::filesystem::path         m_retainedPath;     ///< 唯一仍有效的已验证新包；重试或取消不得删改
        std::vector<std::filesystem::path> m_obsoleteRetainedPaths; ///< 已被新保留包或最终成品取代、等待清理的副本
        std::unique_ptr<QFile>        m_file;             ///< 正在写的临时文件
        std::unique_ptr<QCryptographicHash> m_hash;       ///< 增量 SHA-256
        qint64                        m_received = 0;     ///< 已写盘的累计字节数
    };

} // namespace GyanisScribe::App
