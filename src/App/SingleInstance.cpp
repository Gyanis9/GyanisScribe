#include "App/SingleInstance.h"

#include "Base/Logger.h"

#include <QLocalServer>
#include <QLocalSocket>
#include <QCoreApplication>
#include <QElapsedTimer>

#include <format>

namespace
{
    /// 试探连接的等待上限，毫秒：连不上就说明没人持锁，等更久也只是把启动拖慢
    constexpr int kProbeTimeoutMs = 250;

    /// 通知已持锁那一份时的等待上限，毫秒
    constexpr int kNotifyTimeoutMs = 500;

    /// 主实例最多为一个连接攒多少字节的命令：超过就不可能是已知命令，不再跟着对方吃内存
    constexpr qsizetype kMaxCommandBytes = 1024;

} // namespace

namespace GyanisScribe::App
{
    QString instanceKey()
    {
        // 名字取应用标识：开发版与安装版的 applicationName 不同，同机共存时不该互相挡住启动
        const auto name = QCoreApplication::applicationName();
        return QStringLiteral("GyanisScribe-") + (name.isEmpty() ? QStringLiteral("unnamed") : name);
    }

    SingleInstance::~SingleInstance()
    {
        if (m_server != nullptr)
        {
            m_server->close();
            // 退出时把本机上的名字清掉，否则下一次启动会连到一个没人接的管道上
            QLocalServer::removeServer(instanceKey());
        }
    }

    bool SingleInstance::acquire()
    {
        if (m_server != nullptr)
        {
            return true;
        }

        {
            QLocalSocket probe;
            probe.connectToServer(instanceKey());
            if (probe.waitForConnected(kProbeTimeoutMs))
            {
                // 连上了：锁在别人手里，本次进程该退出去，而不是两个实例抢同一批全局热键
                probe.disconnectFromServer();
                return false;
            }
        }

        // 到这一步只有两种可能：没人持锁，或上一次崩溃留下了一个没人接的名字。清掉再监听
        QLocalServer::removeServer(instanceKey());

        m_server = new QLocalServer(this);
        QObject::connect(m_server, &QLocalServer::newConnection, this,
                         [this]
                         {
                             while (m_server != nullptr && m_server->hasPendingConnections())
                             {
                                 auto *socket = m_server->nextPendingConnection();
                                 if (socket == nullptr)
                                 {
                                     continue;
                                 }
                                 socket->setProperty("pendingCommand", QByteArray{});
                                 // 一次连接只认一条结论：收到完整命令就地判，没等到足够字节就等对方断开再判
                                 const auto finish = [this, socket]
                                 {
                                     if (socket->property("handled").toBool())
                                     {
                                         return;
                                     }
                                     socket->setProperty("handled", true);
                                     const QByteArray bytes = socket->property("pendingCommand").toByteArray() + socket->readAll();
                                     if (QString::fromUtf8(bytes).trimmed() == QStringLiteral("quit-for-update"))
                                     {
                                         emit quitForUpdateRequested();
                                     } else
                                     {
                                         // 0.1.3 的旧启动只敲门不发数据；空的或认不得的都仍按「第二次启动」处理
                                         emit secondLaunchRequested();
                                     }
                                     socket->deleteLater();
                                 };
                                 QObject::connect(socket, &QLocalSocket::readyRead, this,
                                                  [socket, finish]
                                                  {
                                                      QByteArray bytes = socket->property("pendingCommand").toByteArray();
                                                      bytes += socket->readAll();
                                                      socket->setProperty("pendingCommand", bytes);
                                                      if (QString::fromUtf8(bytes).trimmed() == QStringLiteral("quit-for-update") || bytes.size() > kMaxCommandBytes)
                                                      {
                                                          finish();
                                                      }
                                                  });
                                 QObject::connect(socket, &QLocalSocket::disconnected, this, finish);
                             }
                         });

        if (!m_server->listen(instanceKey()))
        {
            Base::Logger::warning(std::format("单实例检测没能建立监听（{}）：本次启动按「已有实例」退出，以免两份实例抢同一批全局热键", m_server->errorString().toStdString()));
            delete m_server;
            m_server = nullptr;
            return false;
        }
        return true;
    }

    bool SingleInstance::notifyExisting(const QString &command)
    {
        QLocalSocket socket;
        socket.connectToServer(instanceKey());
        if (!socket.waitForConnected(kNotifyTimeoutMs))
        {
            return false;
        }
        if (!command.isEmpty())
        {
            const QByteArray payload = command.toUtf8();
            if (socket.write(payload) != payload.size())
            {
                return false;
            }
            socket.flush();
            // Windows 管道的对端要等本线程处理事件时才收走字节；bytesToWrite() 里记着写操作完成后
            // 还没送出的事件（Qt qwindowspipewriter.cpp），只等 waitForBytesWritten 不会把它清掉。
            // 所以这里一边处理事件一边等缓冲清空；对端就是这个进程自己或另一个在跑的实例。
            QElapsedTimer timer;
            timer.start();
            while (socket.bytesToWrite() > 0 && timer.elapsed() < kNotifyTimeoutMs)
            {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            }
            if (socket.bytesToWrite() > 0)
            {
                return false;
            }
        }
        // 不带命令时「连上了」本身就是敲门；带命令时上面的字节已全部送出，断开即通知主实例收尾
        socket.disconnectFromServer();
        return true;
    }

} // namespace GyanisScribe::App
