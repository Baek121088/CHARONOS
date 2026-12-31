#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>

#include <mutex>

class MainWindow;
class QLocalServer;
class QLocalSocket;
class QThread;

// CHARONOS MCP: the built-in Model Context Protocol server, so AI assistants (Claude Code, Claude
// Desktop, Codex, Gemini CLI, Cursor, VS Code, Zed, Cline, ...) can look at and drive CHARONOS:
// read project state, grab the current frame as an image, annotate, build 2D animations frame by
// frame, work the layer stack, bookmark, write frame notes, track points and read motion analysis.
//
// Two transports serve the same tools:
//   * a local named pipe, used by the stdio bridge `charonos-mcp.exe` when the GUI is running;
//   * stdin/stdout, used by `CHARONOS.exe --mcp-stdio`, which runs the whole application
//     headlessly (offscreen Qt platform) so an MCP client works on a machine with no desktop.
// Tools run on the UI thread, exactly like menu commands.
class McpServer : public QObject {
    Q_OBJECT
public:
    explicit McpServer(MainWindow* window);
    ~McpServer() override;

    bool start();
    void stop();
    bool isListening() const;
    int clientCount() const { return int(m_buffers.size()); }

    // Serve MCP on stdin/stdout instead of a pipe. Used by `CHARONOS.exe --mcp-stdio`.
    // Returns false when stdin/stdout are not usable.
    bool startStdio();
    bool isStdio() const { return m_stdio; }
    // Closes stdin: the client is gone, so leave once the queued replies have been written.
    void stopStdio();

    // Pipe the installed bridge connects to, and the bridge executable itself.
    static QString pipeName();
    static QString bridgePath();
    // Pre-1.3 name, still accepted so an older `charonos-mcp.exe` keeps working after an update.
    static QString legacyPipeName();
    static QString legacyBridgePath();
    // A command line every MCP client understands: the bridge is a plain stdio server.
    static QString setupCommand();
    static QString configJson();
    static QString aboutHtml(bool listening);
    static QJsonArray toolDefinitions();
    static constexpr const char* kLatestProtocol = "2025-06-18";
    // Server name used in `initialize` and in the JSON config.
    static constexpr const char* kServerName = "charonos";

    // One JSON-RPC message in, the response out (an empty object for notifications).
    QJsonObject handle(const QJsonObject& message);

private:
    void onNewConnection();
    void onReadyRead(QLocalSocket* socket);
    QJsonObject callTool(const QJsonObject& params);
    void onStdioLine(const QByteArray& line);
    void writeStdioLine(const QByteArray& line);

    MainWindow* m_window;
    QList<QLocalServer*> m_servers;  // CHARONOS MCP pipe, plus the legacy CHARONOS pipe
    QHash<QLocalSocket*, QByteArray> m_buffers;
    QThread* m_stdioReader = nullptr;
    bool m_stdio = false;
    int m_stdioOutstanding = 0;
    mutable std::mutex m_stdioMutex;
};