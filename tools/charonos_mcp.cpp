// charonos-mcp: stdio <-> CHARONOS MCP bridge for CHARONOS.
//
// AI clients (Claude Code, Claude Desktop, Codex, Gemini CLI, Cursor, VS Code, Cline, Zed, ...)
// start this program and talk MCP over its stdin / stdout, one JSON-RPC message per line.
//
// Two ways to reach the server:
//   * a running CHARONOS whose local named pipe is open (Tools > AI Assistant (CHARONOS MCP) >
//     Allow AI Assistants to Connect); the bridge relays to that pipe;
//   * otherwise `CHARONOS.exe --mcp-stdio`, which runs the whole application headlessly
//     (offscreen Qt platform) and serves CHARONOS MCP on its own stdin / stdout.
//
// If neither is reachable the client gets a JSON-RPC error instead of a silent hang or a dead
// process. Tools run on the UI thread, exactly like menu commands.
#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>

#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <io.h>
#include <iostream>
#include <string>

#include <windows.h>

namespace {

QString userTag()
{
    QString user = qEnvironmentVariable("USERNAME", QStringLiteral("user")).toLower();
    user.replace(QRegularExpression(QStringLiteral("[^a-z0-9_-]")), QStringLiteral("_"));
    return user;
}

// Current pipe name (the pre-1.3 CHARONOS name is the same, so older builds stay reachable).
QStringList pipeNames()
{
    return { QStringLiteral("charonos-mcp-") + userTag() };
}

QString appPath()
{
    // Allow a side-by-side install or a renamed build to point at its own executable.
    const QString override = qEnvironmentVariable("CHARONOS_APP");
    if (!override.isEmpty() && QFileInfo::exists(override)) return QDir::cleanPath(QFileInfo(override).absoluteFilePath());
    return QCoreApplication::applicationDirPath() + QStringLiteral("/CHARONOS.exe");
}

void writeLine(const QByteArray& line)
{
    std::fwrite(line.constData(), 1, size_t(line.size()), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

class Relay : public QObject {
public:
    explicit Relay(bool launch)
        : m_launch(launch)
    {
        connect(&m_socket, &QLocalSocket::readyRead, this, [this] {
            m_in.append(m_socket.readAll());
            for (qsizetype nl; (nl = m_in.indexOf('\n')) >= 0;) {
                const QByteArray line = m_in.left(nl).trimmed();
                m_in.remove(0, nl + 1);
                if (line.isEmpty()) continue;
                // This is CHARONOS answering a request: hand it to the MCP client on stdout.
                // (Echoing it back into the socket makes the server treat its own answer as a new
                // request and loop forever.)
                const QJsonObject parsed = QJsonDocument::fromJson(line).object();
                if (parsed.contains("id") && !parsed.contains("method") && m_outstanding > 0) --m_outstanding;
                writeLine(line);
            }
            finishIfDone();
        });
        connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
            // CHARONOS closed (or its MCP server was switched off): the next request reconnects.
            std::fprintf(stderr, "charonos-mcp: CHARONOS disconnected\n");
            m_in.clear();
            m_outstanding = 0;
            finishIfDone();
        });
    }

    bool isPipeMode() const { return m_socket.state() == QLocalSocket::ConnectedState; }

    // stdin closed (pipe mode): keep serving outstanding replies for a grace period, then leave.
    void clientClosed()
    {
        m_closing = true;
        if (!m_transportEverEstablished) {
            std::fprintf(stderr,
                         "charonos-mcp: stdin closed before any request; CHARONOS was never reached. "
                         "Start CHARONOS and turn on Tools > AI Assistant (CHARONOS MCP) > "
                         "Allow AI Assistants to Connect.\n");
        }
        QTimer::singleShot(30000, qApp, [] { QCoreApplication::quit(); });
        finishIfDone();
    }

    void fromClient(const QByteArray& line)
    {
        if (line.trimmed().isEmpty()) return;
        const QJsonObject parsed = QJsonDocument::fromJson(line).object();
        const bool request = parsed.contains("id") && parsed.contains("method");
        if (m_socket.state() != QLocalSocket::ConnectedState) {
            // CHARONOS may have restarted (or MCP was switched off and on again): retry the
            // pipe before telling the client there is no transport.
            tryConnect(500);
        }
        if (m_socket.state() != QLocalSocket::ConnectedState) {
            const QJsonValue id = parsed.value("id");
            if (!id.isNull()) {
                writeLine(QJsonDocument(QJsonObject{
                                                { "jsonrpc", "2.0" }, { "id", id },
                                                { "error", QJsonObject{ { "code", -32000 },
                                                                        { "message", QStringLiteral(
                                                                                "CHARONOS is not reachable. Start CHARONOS and turn on "
                                                                                "Tools > AI Assistant (CHARONOS MCP) > Allow AI Assistants to Connect, or "
                                                                                "run CHARONOS.exe --mcp-stdio.") } } } })
                                  .toJson(QJsonDocument::Compact));
            }
            std::fprintf(stderr, "charonos-mcp: no transport available for a request\n");
            return;
        }
        if (request) ++m_outstanding;
        m_socket.write(line);
        m_socket.write("\n");
        m_socket.flush();
    }

    // Start a headless CHARONOS.exe --mcp-stdio that inherits this bridge's stdin/stdout/stderr,
    // so the AI client talks to CHARONOS directly. The bridge only supervises the child and
    // quits when it exits.
    bool startChildInherited()
    {
        const QString app = appPath();
        STARTUPINFOW si = { sizeof(si) };
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        // The MCP client's std handles are usually inheritable, but not guaranteed: make sure the
        // child gets valid stdin/stdout or the whole headless session would be silent.
        for (const HANDLE h : { si.hStdInput, si.hStdOutput, si.hStdError })
            if (h && h != INVALID_HANDLE_VALUE) SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        PROCESS_INFORMATION pi = {};
        QString cmd = QStringLiteral("\"") + app + QStringLiteral("\" --mcp-stdio");
        std::wstring cmdw = cmd.toStdWString();
        // CREATE_NO_WINDOW: the headless app needs no console; without it a console window pops up
        // when the bridge itself was started by a GUI MCP client.
        if (!CreateProcessW(nullptr, cmdw.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            std::fprintf(stderr, "charonos-mcp: can't start %s\n", qPrintable(QDir::toNativeSeparators(app)));
            std::fflush(stderr);
            return false;
        }
        CloseHandle(pi.hThread);
        // Supervise on a thread: when CHARONOS exits, the bridge quits too.
        QThread::create([pi] {
            WaitForSingleObject(pi.hProcess, INFINITE);
            DWORD code = 0;
            GetExitCodeProcess(pi.hProcess, &code);
            std::fprintf(stderr, "charonos-mcp: CHARONOS exited (%lu)\n", code);
            std::fflush(stderr);
            CloseHandle(pi.hProcess);
            QMetaObject::invokeMethod(qApp, [] { QCoreApplication::quit(); }, Qt::QueuedConnection);
        })->start();
        std::fprintf(stderr, "charonos-mcp: started CHARONOS headlessly\n");
        std::fflush(stderr);
        return true;
    }

    // Try a running CHARONOS's pipe. Returns true when connected.
    bool tryConnect(int ms)
    {
        if (m_socket.state() == QLocalSocket::ConnectedState) return true;
        m_socket.abort();
        m_in.clear();
        for (const QString& name : pipeNames()) {
            m_socket.connectToServer(name);
            if (m_socket.waitForConnected(ms)) {
                m_transportEverEstablished = true;
                return true;
            }
            m_socket.abort();
        }
        return false;
    }

public:
    bool m_launch = true;

private:
    QLocalSocket m_socket;
    QProcess* m_child = nullptr;
    QByteArray m_in;
    bool m_closing = false;
    bool m_transportEverEstablished = false;
    int m_outstanding = 0;

    void finishIfDone()
    {
        if (m_closing && m_outstanding == 0) QCoreApplication::quit();
    }
};

} // namespace

int main(int argc, char* argv[])
{
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments();
    if (args.contains("--help") || args.contains("-h")) {
        std::fprintf(stderr,
                     "charonos-mcp [--no-launch]\n"
                     "CHARONOS MCP stdio bridge for CHARONOS (pipes %s).\n"
                     "Add this program as a stdio MCP server named \"charonos\" in any MCP client.\n"
                     "If no CHARONOS is reachable, CHARONOS.exe --mcp-stdio is started headlessly.\n",
                     qPrintable(pipeNames().join(QStringLiteral(", "))));
        return 0;
    }
    Relay relay(!args.contains("--no-launch"));

    // Try a running CHARONOS's pipe first; otherwise supervise a headless child that inherits
    // our stdin/stdout and speaks MCP directly to the client.
    if (!relay.tryConnect(300)) {
        if (!relay.m_launch) {
            std::fprintf(stderr, "charonos-mcp: no CHARONOS reachable and launch is disabled\n");
            return 1;
        }
        if (!relay.startChildInherited()) {
            return 1;
        }
        // Child mode: the inherited stdio connects the client to CHARONOS directly; the bridge
        // only stays alive while the child runs.
        return app.exec();
    }

    // Pipe mode: relay stdin to the CHARONOS pipe.
    QThread* reader = QThread::create([&relay] {
        std::string line;
        while (std::getline(std::cin, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const QByteArray bytes = QByteArray::fromStdString(line);
            QMetaObject::invokeMethod(&relay, [&relay, bytes] { relay.fromClient(bytes); }, Qt::QueuedConnection);
        }
        QMetaObject::invokeMethod(&relay, [&relay] { relay.clientClosed(); }, Qt::QueuedConnection);
    });
    reader->start();
    const int code = app.exec();
    reader->wait(500);
    std::fflush(stdout);
    std::_Exit(code);
}