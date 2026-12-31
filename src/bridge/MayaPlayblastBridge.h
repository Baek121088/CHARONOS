#pragma once

#include <QObject>
#include <QString>
#include <QTcpServer>
#include <QSet>

class QTcpSocket;

// Localhost-only TCP bridge receiving Playblast notifications from Autodesk Maya
// (e.g. MultiPlayBlast_v2_1).
//
// Protocol v1:
//   - Bind address: 127.0.0.1:47285 (loopback only, disabled by default)
//   - Request (UTF-8 JSON single line terminated by '\n', max 64 KB):
//       {"type":"playblast","version":1,"path":"<abs_path>","name":"<stem>","source":"MultiPlayBlast_v2_1"}\n
//   - Response (UTF-8 JSON single line terminated by '\n', sent within 5 s):
//       {"type":"ack","ok":true}\n
//       {"type":"ack","ok":false,"error":"<reason>"}\n
class MayaPlayblastBridge : public QObject
{
    Q_OBJECT
public:
    static constexpr quint16 kDefaultPort = 47285;
    static constexpr int kMaxPayloadBytes = 64 * 1024;
    static constexpr int kSocketTimeoutMs = 5000;

    explicit MayaPlayblastBridge(QObject* parent = nullptr);
    ~MayaPlayblastBridge() override;

    quint16 port() const { return m_port; }
    void setPort(quint16 port);

    bool isEnabled() const;
    bool setEnabled(bool on, QString* error = nullptr);
    void stop();

    static bool isAllowedVideoPath(const QString& path, QString* normalizedPath = nullptr, QString* error = nullptr);

signals:
    void enabledChanged(bool enabled);
    void playblastReceived(const QString& absolutePath, const QString& displayName, const QString& source);

private:
    void onNewConnection();
    void handleSocketLine(QTcpSocket* socket, const QByteArray& line);
    void sendAckAndClose(QTcpSocket* socket, bool ok, const QString& error = QString());

    QTcpServer m_server;
    quint16 m_port = kDefaultPort;
    QSet<QTcpSocket*> m_clients;
};
