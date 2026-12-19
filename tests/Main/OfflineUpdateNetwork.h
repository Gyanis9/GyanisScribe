/**
 * @file OfflineUpdateNetwork.h
 * @brief 更新检查用例共用的离线回应：让关于页走真实网络流程，但不发真实请求。
 * @author Gyanis
 * @date 2026-12-19
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QString>

#include <algorithm>
#include <deque>
#include <vector>

namespace GyanisScribe::TestSupport
{
    /// 离线回应替身：由调用方放行后，才把预先摆好的状态、正文与错误按真实次序交回。
    class OfflineUpdateReply final : public QNetworkReply
    {
    public:
        explicit OfflineUpdateReply(const QByteArray &payload = {}, const QNetworkReply::NetworkError error = QNetworkReply::NoError,
                                    const int httpStatus = 200, QObject *parent = nullptr) :
            QNetworkReply(parent), m_payload(payload)
        {
            setAttribute(QNetworkRequest::HttpStatusCodeAttribute, httpStatus);
            open(ReadOnly | Unbuffered);
            if (error != QNetworkReply::NoError)
            {
                setError(error, QStringLiteral("离线回应指定的错误"));
            }
        }

        void abort() override
        {
            // 与真回应一致：取消会让请求以 OperationCanceledError 收场一次；已经结束的回应不再重复发
            if (isFinished())
            {
                return;
            }
            setError(QNetworkReply::OperationCanceledError, QStringLiteral("离线回应被取消"));
            setFinished(true);
            emit finished();
        }

        [[nodiscard]] qint64 bytesAvailable() const override
        {
            return (m_payload.size() - m_offset) + QNetworkReply::bytesAvailable();
        }

        [[nodiscard]] bool isSequential() const override
        {
            return true;
        }

        /// 按测试或出图脚本指定的结果结束这次请求。
        void finish()
        {
            // 真回应先把已到的正文通过 readyRead 交出去，再把 finished 发出来；下载器靠这两步读完并校验
            if (isFinished())
            {
                return;
            }
            if (m_payload.size() > m_offset)
            {
                emit readyRead();
            }
            setFinished(true);
            emit finished();
        }

    protected:
        [[nodiscard]] qint64 readData(char *data, const qint64 maxSize) override
        {
            const qint64 take = std::min(m_payload.size() - m_offset, maxSize);
            if (take <= 0)
            {
                return -1;
            }
            std::copy_n(m_payload.constData() + m_offset, take, data);
            m_offset += take;
            return take;
        }

    private:
        QByteArray m_payload; ///< 回应正文，由调用方预先准备
        qint64     m_offset = 0; ///< 已经读走的字节数
    };

    /// 离线更新入口：没有排好回应就不提供成功结果，避免用例或出图脚本访问真实网络。
    class OfflineUpdateNetwork final : public QNetworkAccessManager
    {
    public:
        /// 排入下一次更新检查的回应；按先进先出取用。
        void queueReply(const QByteArray &payload = {}, const QNetworkReply::NetworkError error = QNetworkReply::NoError,
                        const int httpStatus = 200)
        {
            m_queued.push_back(QueuedReply{payload, error, httpStatus});
        }

        /// 所有已经创建的回应，供用例核对请求次数并决定何时放行。
        [[nodiscard]] const std::vector<OfflineUpdateReply *> &replies() const noexcept
        {
            return m_replies;
        }

        /// 排好的回应已经用完后仍收到的请求数；非零说明有未预期的检查，由调用方断言。
        [[nodiscard]] int unexpectedRequests() const noexcept
        {
            return m_unexpected;
        }

    protected:
        QNetworkReply *createRequest(Operation, const QNetworkRequest &, QIODevice *) override
        {
            if (m_queued.empty())
            {
                ++m_unexpected;
                auto *reply = new OfflineUpdateReply({}, QNetworkReply::UnknownNetworkError, 0, this);
                m_replies.push_back(reply);
                return reply;
            }
            const QueuedReply queued = m_queued.front();
            m_queued.pop_front();
            auto *reply = new OfflineUpdateReply(queued.payload, queued.error, queued.httpStatus, this);
            m_replies.push_back(reply);
            return reply;
        }

    private:
        /// 每次更新检查待返回的结果。
        struct QueuedReply
        {
            QByteArray payload; ///< 回应正文
            QNetworkReply::NetworkError error = QNetworkReply::NoError; ///< 请求错误
            int httpStatus = 200; ///< HTTP 状态码
        };

        std::deque<QueuedReply> m_queued; ///< 尚未取用的离线回应
        std::vector<OfflineUpdateReply *> m_replies; ///< 已创建的回应用例可见列表
        int m_unexpected = 0; ///< 没有预排回应的请求数
    };
} // namespace GyanisScribe::TestSupport
