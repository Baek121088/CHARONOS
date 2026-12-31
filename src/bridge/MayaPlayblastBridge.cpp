#include "bridge/MayaPlayblastBridge.h"

#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTcpSocket>
#include <QTimer>

namespace {

const QSet<QString>& allowedVideoExtensions()
{
    static const QSet<QString> exts = {
        QStringLiteral("mp4"),
        QStringLiteral("mov"),
        QStringLiteral("mkv"),
        QStringLiteral("avi"),
        QStringLiteral("webm"),
        QStringLiteral("m4v"),
        QStringLiteral("mxf"),
        QStringLiteral("wmv"),
        QStringLiteral("mpg"),
        QStringLiteral("mpeg"),
        QStringLiteral("gif"),
    };
    return exts;
}

}  // namespace

MayaPlayblastBridge::MayaPlayblastBridge(QObject* parent)
    : QObject(parent)
{
    connect(&m_server, &QTcpServer::newConnection, this, &MayaPlayblastBridge::onNewConnection);
}

MayaPlayblastBridge::~MayaPlayblastBridge()
{
    stop();
}

void MayaPlayblastBridge::setPort(quint16 port)
{
    if (port == 0 || port == m_port) return;
    const bool wasEnabled = isEnabled();
    if (wasEnabled) stop();
    m_port = port;
    if (wasEnabled) setEnabled(true);
}

bool MayaPlayblastBridge::isEnabled() const
{
    return m_server.isListening();
}

bool MayaPlayblastBridge::setEnabled(bool on, QString* error)
{
    if (!on) {
        stop();
        return true;
    }
    if (m_server.isListening()) return true;

    if (!m_server.listen(QHostAddress::LocalHost, m_port)) {
        if (error) *error = m_server.errorString();
        return false;
    }
    emit enabledChanged(true);
    return true;
}

void MayaPlayblastBridge::stop()
{
    const bool wasListening = m_server.isListening();
    if (wasListening)
        m_server.close();

    const QList<QTcpSocket*> active = m_clients.values();
    m_clients.clear();
    for (QTcpSocket* s : active) {
        if (!s) continue;
        s->abort();
        s->deleteLater();
    }

    if (wasListening)
        emit enabledChanged(false);
}

bool MayaPlayblastBridge::isAllowedVideoPath(const QString& path, QString* normalizedPath, QString* error)
{
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        if (error) *error = QStringLiteral("Missing 'path' field");
        return false;
    }
    if (trimmed.contains(QLatin1String("://"))) {
        if (error) *error = QStringLiteral("Only local file paths are allowed");
        return false;
    }
    QFileInfo fi(trimmed);
    if (!fi.isAbsolute()) {
        if (error) *error = QStringLiteral("Path must be an absolute local file path");
        return false;
    }
    if (!fi.exists() || !fi.isFile()) {
        if (error) *error = QStringLiteral("File does not exist or is not a regular file");
        return false;
    }
    const QString ext = fi.suffix().toLower();
    if (!allowedVideoExtensions().contains(ext)) {
        if (error) *error = QStringLiteral("Unsupported video file extension: .%1").arg(ext);
        return false;
    }
    if (normalizedPath) *normalizedPath = QDir::cleanPath(fi.absoluteFilePath());
    return true;
}

void MayaPlayblastBridge::onNewConnection()
{
    while (QTcpSocket* socket = m_server.nextPendingConnection()) {
        m_clients.insert(socket);
        auto buffer = std::make_shared<QByteArray>();
        auto finished = std::make_shared<bool>(false);

        auto* timeout = new QTimer(socket);
        timeout->setSingleShot(true);
        timeout->setInterval(kSocketTimeoutMs);
        connect(timeout, &QTimer::timeout, this, [this, socket, finished] {
            if (*finished) return;
            *finished = true;
            sendAckAndClose(socket, false, QStringLiteral("Request timed out"));
        });
        timeout->start();

        connect(socket, &QTcpSocket::readyRead, this, [this, socket, buffer, finished, timeout] {
            if (*finished) return;
            const QByteArray chunk = socket->read(kMaxPayloadBytes + 1 - buffer->size());
            buffer->append(chunk);

            const int nl = buffer->indexOf('\n');
            if (nl >= 0) {
                if (nl > kMaxPayloadBytes) {
                    *finished = true;
                    timeout->stop();
                    sendAckAndClose(socket, false, QStringLiteral("Payload exceeds 64KB limit"));
                    return;
                }
                *finished = true;
                timeout->stop();
                QByteArray line = buffer->left(nl);
                if (line.endsWith('\r')) line.chop(1);
                handleSocketLine(socket, line);
                return;
            }

            if (buffer->size() > kMaxPayloadBytes) {
                *finished = true;
                timeout->stop();
                sendAckAndClose(socket, false, QStringLiteral("Payload exceeds 64KB limit"));
            }
        });

        connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
            m_clients.remove(socket);
            socket->deleteLater();
        });
    }
}

void MayaPlayblastBridge::handleSocketLine(QTcpSocket* socket, const QByteArray& line)
{
    if (line.isEmpty()) {
        sendAckAndClose(socket, false, QStringLiteral("Empty request"));
        return;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        sendAckAndClose(socket, false, QStringLiteral("Invalid JSON payload"));
        return;
    }

    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("type")).toString() != QLatin1String("playblast")) {
        sendAckAndClose(socket, false, QStringLiteral("Unsupported message type"));
        return;
    }
    const QJsonValue verVal = obj.value(QStringLiteral("version"));
    if (!verVal.isDouble() || verVal.toInt(-1) != 1) {
        sendAckAndClose(socket, false, QStringLiteral("Unsupported protocol version"));
        return;
    }

    QString absPath;
    QString pathError;
    if (!isAllowedVideoPath(obj.value(QStringLiteral("path")).toString(), &absPath, &pathError)) {
        sendAckAndClose(socket, false, pathError);
        return;
    }

    QString name = obj.value(QStringLiteral("name")).toString().trimmed();
    if (name.isEmpty()) name = QFileInfo(absPath).completeBaseName();
    QString source = obj.value(QStringLiteral("source")).toString().trimmed();
    if (source.isEmpty()) source = QStringLiteral("Maya");

    // Flush ACK before emitting so the sender receives confirmation immediately
    // without waiting for video decoding/UI loading.
    sendAckAndClose(socket, true);
    emit playblastReceived(absPath, name, source);
}

void MayaPlayblastBridge::sendAckAndClose(QTcpSocket* socket, bool ok, const QString& error)
{
    if (!socket) return;
    QJsonObject ack;
    ack.insert(QStringLiteral("type"), QStringLiteral("ack"));
    ack.insert(QStringLiteral("ok"), ok);
    if (!ok && !error.isEmpty())
        ack.insert(QStringLiteral("error"), error);

    QByteArray payload = QJsonDocument(ack).toJson(QJsonDocument::Compact);
    payload.append('\n');
    socket->write(payload);
    socket->flush();
    socket->disconnectFromHost();
}
