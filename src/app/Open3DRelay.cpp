#include "app/Open3DRelay.h"

#include "model/Mesh3D.h"

#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>

namespace Open3DRelay {

QString serverName()
{
    // Tests run their windows on a pipe of their own.
    const QString forced = qEnvironmentVariable("CHARONOS_OPEN3D_PIPE");
    if (!forced.isEmpty()) return forced;
    QString user = qEnvironmentVariable("USERNAME", qEnvironmentVariable("USER", QStringLiteral("user"))).toLower();
    user.replace(QRegularExpression(QStringLiteral("[^a-z0-9_-]")), QStringLiteral("_"));
    return QStringLiteral("charonos-open3d-") + user;
}

QString takeOpen3DArg(QStringList& args)
{
    for (qsizetype i = 0; i < args.size(); ++i) {
        if (args[i] != QLatin1String("--open-3d")) continue;
        QString path;
        if (i + 1 < args.size()) path = args[i + 1];
        args.remove(i, std::min<qsizetype>(2, args.size() - i));
        return path;
    }
    return {};
}

bool forward(const QString& path, int timeoutMs)
{
    QLocalSocket socket;
    socket.connectToServer(serverName());
    if (!socket.waitForConnected(timeoutMs)) return false;
    socket.write(QFileInfo(path).absoluteFilePath().toUtf8() + '\n');
    if (!socket.waitForBytesWritten(timeoutMs)) return false;
    QByteArray reply;
    while (!reply.contains('\n')) {
        if (!socket.waitForReadyRead(timeoutMs)) break;
        reply += socket.readAll();
    }
    socket.disconnectFromServer();
    return reply.startsWith("OK");
}

}  // namespace Open3DRelay

Open3DServer::Open3DServer(QObject* parent) : QObject(parent) {}

bool Open3DServer::listen()
{
    if (m_server && m_server->isListening()) return true;
    if (!m_server) {
        m_server = new QLocalServer(this);
        m_server->setSocketOptions(QLocalServer::UserAccessOption);
        m_server->setMaxPendingConnections(4);
        connect(m_server, &QLocalServer::newConnection, this, &Open3DServer::onNewConnection);
    }
    const QString name = Open3DRelay::serverName();
    if (m_server->listen(name)) return true;
    // A stale pipe from a crashed instance: only reclaim it when nobody answers on it.
    QLocalSocket probe;
    probe.connectToServer(name);
    if (probe.waitForConnected(300)) return false;  // another CHARONOS owns it
    QLocalServer::removeServer(name);
    return m_server->listen(name);
}

bool Open3DServer::isListening() const { return m_server && m_server->isListening(); }

void Open3DServer::onNewConnection()
{
    while (QLocalSocket* socket = m_server->nextPendingConnection()) {
        QPointer<QLocalSocket> guard(socket);
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        QTimer::singleShot(5000, socket, [guard] { if (guard) guard->abort(); });
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
            if (socket->bytesAvailable() > 8192) {  // a path, nothing more
                socket->abort();
                return;
            }
            if (!socket->canReadLine()) return;
            const QString path = QString::fromUtf8(socket->readLine()).trimmed();
            const QFileInfo fi(path);
            const bool ok = fi.isAbsolute() && fi.isFile() && Mesh3D::isSupportedExtension(path);
            socket->write(ok ? "OK\n" : "REFUSED\n");
            socket->flush();
            socket->disconnectFromServer();
            if (ok) emit openRequested(fi.absoluteFilePath());
        });
    }
}
