#pragma once

// "CHARONOS.exe --open-3d <file>" (Maya's Send to CHARONOS button): when a CHARONOS is already
// running for this Windows user, the file goes to it over a local pipe and the new process exits;
// otherwise the new process opens the file itself. The pipe accepts only this user, and only an
// existing 3D model file (the receiver just opens it in the 3D viewport).

#include <QObject>
#include <QString>
#include <QStringList>

class QLocalServer;

namespace Open3DRelay {

QString serverName();
// Removes "--open-3d <path>" from args and returns the path (empty when absent).
QString takeOpen3DArg(QStringList& args);
// Hands the path to a running CHARONOS; true once it acknowledged.
bool forward(const QString& path, int timeoutMs = 2500);

}  // namespace Open3DRelay

class Open3DServer : public QObject {
    Q_OBJECT
public:
    explicit Open3DServer(QObject* parent = nullptr);
    bool listen();
    bool isListening() const;

signals:
    void openRequested(const QString& path);

private:
    void onNewConnection();
    QLocalServer* m_server = nullptr;
};
