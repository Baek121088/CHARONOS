#include "McpServer.h"

#include "Lang.h"
#include "app/SecurityHelpers.h"
#include "ui/MainWindow.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#endif

#ifdef Q_OS_WIN
#include <windows.h>
#include <vector>
#endif

namespace {

// Requests larger than this are refused (a frame image is sent the other way, not received).
constexpr qsizetype kMaxMessage = 8 << 20;

QString sanitizedUser()
{
    QString user = qEnvironmentVariable("USERNAME", QStringLiteral("user")).toLower();
    user.replace(QRegularExpression(QStringLiteral("[^a-z0-9_-]")), QStringLiteral("_"));
    return user;
}

QJsonObject prop(const char* type, const QString& description)
{
    return QJsonObject{ { "type", type }, { "description", description } };
}

QJsonObject enumProp(const QStringList& values, const QString& description)
{
    return QJsonObject{ { "type", "string" }, { "enum", QJsonArray::fromStringList(values) }, { "description", description } };
}

QJsonObject tool(const char* name, const QString& description, QJsonObject properties = {}, QStringList required = {},
                 bool readOnly = false)
{
    QJsonObject schema{ { "type", "object" }, { "properties", properties } };
    if (!required.isEmpty()) schema["required"] = QJsonArray::fromStringList(required);
    QJsonObject t{ { "name", name }, { "description", description }, { "inputSchema", schema } };
    t["annotations"] = QJsonObject{ { "readOnlyHint", readOnly } };
    return t;
}

QJsonObject rpcResult(const QJsonValue& id, const QJsonObject& result)
{
    return QJsonObject{ { "jsonrpc", "2.0" }, { "id", id }, { "result", result } };
}

QJsonObject rpcError(const QJsonValue& id, int code, const QString& message)
{
    return QJsonObject{ { "jsonrpc", "2.0" }, { "id", id }, { "error", QJsonObject{ { "code", code }, { "message", message } } } };
}

bool samePath(const QString& a, const QString& b)
{
    return QDir::cleanPath(QFileInfo(a).absoluteFilePath()).compare(QDir::cleanPath(QFileInfo(b).absoluteFilePath()),
                                                                    Qt::CaseInsensitive) == 0;
}

bool authorizedLocalClient(QLocalSocket* socket)
{
#ifdef Q_OS_WIN
    ULONG pid = 0;
    const HANDLE pipe = reinterpret_cast<HANDLE>(socket->socketDescriptor());
    if (!GetNamedPipeClientProcessId(pipe, &pid) || pid == 0) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    std::vector<wchar_t> image(32768);
    DWORD imageLength = DWORD(image.size());
    const bool gotImage = QueryFullProcessImageNameW(process, 0, image.data(), &imageLength) != FALSE;

    HANDLE clientToken = nullptr, currentToken = nullptr;
    bool sameUser = false;
    if (gotImage && OpenProcessToken(process, TOKEN_QUERY, &clientToken) && OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &currentToken)) {
        DWORD clientBytes = 0, currentBytes = 0;
        GetTokenInformation(clientToken, TokenUser, nullptr, 0, &clientBytes);
        GetTokenInformation(currentToken, TokenUser, nullptr, 0, &currentBytes);
        std::vector<unsigned char> clientUser(clientBytes), currentUser(currentBytes);
        if (clientBytes && currentBytes && GetTokenInformation(clientToken, TokenUser, clientUser.data(), clientBytes, &clientBytes) &&
            GetTokenInformation(currentToken, TokenUser, currentUser.data(), currentBytes, &currentBytes))
            sameUser = EqualSid(reinterpret_cast<TOKEN_USER*>(clientUser.data())->User.Sid,
                                reinterpret_cast<TOKEN_USER*>(currentUser.data())->User.Sid) != FALSE;
    }
    if (clientToken) CloseHandle(clientToken);
    if (currentToken) CloseHandle(currentToken);
    CloseHandle(process);
    if (!sameUser || !gotImage) return false;
    const QString actual = QString::fromWCharArray(image.data(), int(imageLength));
    return samePath(actual, McpServer::bridgePath()) || samePath(actual, McpServer::legacyBridgePath());
#else
    Q_UNUSED(socket);
    return false;
#endif
}

} // namespace

McpServer::McpServer(MainWindow* window)
    : QObject(window)
    , m_window(window)
{
}

McpServer::~McpServer() { stop(); }

QString McpServer::pipeName()
{
    // One pipe per Windows user; the socket ACL below keeps other users out as well.
    return QStringLiteral("charonos-mcp-") + sanitizedUser();
}

QString McpServer::legacyPipeName()
{
    return QStringLiteral("charonos-mcp-") + sanitizedUser();
}

QString McpServer::bridgePath()
{
    return QDir::toNativeSeparators(QCoreApplication::applicationDirPath() + QStringLiteral("/charonos-mcp.exe"));
}

QString McpServer::legacyBridgePath()
{
    return QDir::toNativeSeparators(QCoreApplication::applicationDirPath() + QStringLiteral("/charonos-mcp.exe"));
}

QString McpServer::setupCommand()
{
    // Every MCP client — Claude Code, Codex, Gemini CLI, Cursor, VS Code, Cline, Zed, a hand-rolled
    // agent — starts a stdio server by running one command. This is that command; no client-specific
    // syntax is baked in, so it works wherever a command can be configured.
    return QStringLiteral("\"%1\"").arg(bridgePath());
}

QString McpServer::configJson()
{
    const QJsonObject server{ { "command", QDir::fromNativeSeparators(bridgePath()) }, { "args", QJsonArray() } };
    const QJsonObject root{ { "mcpServers", QJsonObject{ { QString::fromLatin1(kServerName), server } } } };
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

QString McpServer::aboutHtml(bool listening)
{
    const QString command = setupCommand().toHtmlEscaped();
    const QString config = configJson().toHtmlEscaped();
    return L("<p><b>AI assistants can see and drive CHARONOS through CHARONOS MCP.</b></p>"
             "<p>Status: %1</p>"
             "<p><b>Any agent (Claude Code, Codex, Gemini CLI, Cursor, VS Code, Cline, Zed, …)</b><br>"
             "Add a stdio MCP server named <code>charonos</code> that runs:<br><code>%2</code></p>"
             "<p><b>Clients that take JSON</b> (Claude Desktop, Cursor, VS Code, Cline, …) — paste this into the "
             "client's MCP settings:<br><code>%3</code></p>"
             "<p>The assistant can read the project, look at frames, draw and erase, build a 2D animation frame by "
             "frame (add / delete / reorder frames), create and drive the layer stack, add notes and annotations, "
             "bookmark key poses, track points and read motion analysis. Only this Windows user can connect; turn it "
             "off with <i>Allow AI Assistants to Connect</i>.</p>",
             "<p><b>AI 어시스턴트가 CHARONOS MCP로 CHARONOS를 보고 조작할 수 있습니다.</b></p>"
             "<p>상태: %1</p>"
             "<p><b>모든 에이전트</b> (Claude Code, Codex, Gemini CLI, Cursor, VS Code, Cline, Zed 등)<br>"
             "<code>charonos</code> 이름의 stdio MCP 서버로 추가하세요:<br><code>%2</code></p>"
             "<p><b>JSON 설정을 지원하는 클라이언트</b> (Claude Desktop, Cursor, VS Code, Cline 등) — 아래를 해당 "
             "클라이언트의 MCP 설정에 붙여 넣으세요:<br><code>%3</code></p>"
             "<p>프로젝트 읽기, 프레임 이미지 보기, 그리기·지우기, 2D 애니메이션 만들기(프레임 추가·삭제·순서 변경), "
             "레이어 생성과 조작, 메모·주석 추가, 키 포즈 북마크, 점 추적과 모션 분석을 할 수 있습니다. "
             "현재 Windows 사용자만 연결할 수 있으며 <i>AI 어시스턴트 연결 허용</i>으로 끌 수 있습니다.</p>")
        .arg(listening ? L("listening", "대기 중") : L("off", "꺼짐"), command, config);
}

bool McpServer::start()
{
    if (isListening()) return true;
    // One authorization decision for both transports.
    if (!SecurityHelpers::hasMcpConsent()) return false;
    if (m_servers.isEmpty()) {
        for (const QString& name : { pipeName(), legacyPipeName() }) {
            auto* server = new QLocalServer(this);
            server->setSocketOptions(QLocalServer::UserAccessOption);
            server->setMaxPendingConnections(8);
            server->setProperty("pipeName", name);
            connect(server, &QLocalServer::newConnection, this, &McpServer::onNewConnection);
            m_servers.append(server);
        }
    }
    bool any = false;
    for (QLocalServer* server : m_servers) {
        if (server->isListening()) {
            any = true;
            continue;
        }
        // Another CHARONOS window already serves MCP for this user (on one or both names).
        if (server->listen(server->property("pipeName").toString())) {
            qInfo().noquote() << "MCP: listening on" << server->fullServerName();
            any = true;
        }
    }
    if (!any) qInfo().noquote() << "MCP: not listening, another CHARONOS instance serves it";
    return any;
}

void McpServer::stop()
{
    for (auto it = m_buffers.begin(); it != m_buffers.end(); ++it) {
        it.key()->disconnect(this);
        it.key()->abort();
        it.key()->deleteLater();
    }
    m_buffers.clear();
    for (QLocalServer* server : m_servers) server->close();
    m_stdio = false;
}

bool McpServer::isListening() const
{
    for (QLocalServer* server : m_servers)
        if (server->isListening()) return true;
    return false;
}

bool McpServer::startStdio()
{
    if (m_stdio) return true;
    // The stdio transport exposes the same tools as the named pipe, so it must honour the same
    // user-facing consent. Without this, the bridge's headless fallback bypasses the toggle.
    if (!SecurityHelpers::hasMcpConsent()) {
        std::fprintf(stderr, "CHARONOS: MCP access is disabled. Enable 'Allow AI Assistants to Connect' in CHARONOS first.\n");
        std::fflush(stderr);
        return false;
    }
#ifdef Q_OS_WIN
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    m_stdio = true;
    // stdin is a pipe: read it on a plain thread and marshal each line to the GUI thread, which
    // is where every tool runs.
    m_stdioReader = QThread::create([this] {
        // A heap buffer bounds each line before it is copied; std::getline into std::string
        // would allocate first and check the limit afterwards. Keep the 8 MiB buffer off the
        // thread stack, which is much smaller than that on Windows.
        std::vector<char> buf(size_t(kMaxMessage) + 2);
        for (;;) {
            std::cin.getline(buf.data(), std::streamsize(buf.size()));
            const std::streamsize n = std::cin.gcount();
            if (n > 0) {
                std::string line(buf.data(), size_t(n));
                if (!line.empty() && line.back() == '\r') line.pop_back();
                const QByteArray bytes = QByteArray::fromStdString(line);
                QMetaObject::invokeMethod(this, [this, bytes] { onStdioLine(bytes); }, Qt::QueuedConnection);
            }
            if (std::cin.eof()) break;
            if (std::cin.fail()) {
                std::fprintf(stderr, "CHARONOS: MCP message too large, closing stdin.\n");
                std::fflush(stderr);
                break;
            }
        }
        QMetaObject::invokeMethod(this, [this] { stopStdio(); }, Qt::QueuedConnection);
    });
    connect(m_stdioReader, &QThread::finished, m_stdioReader, &QObject::deleteLater);
    m_stdioReader->start();
    qInfo().noquote() << "MCP: serving on stdin/stdout (headless)";
    return true;
}

void McpServer::stopStdio()
{
    if (!m_stdio) return;
    m_stdio = false;
    // Let the replies that were queued before the end of stdin reach the client.
    QTimer::singleShot(250, qApp, [] { QCoreApplication::quit(); });
    // A 2D canvas or a decoder can leave a blocking teardown behind (deferred deletes after the
    // event loop returns). The client is gone, so a headless server must not linger: leave for
    // sure once the graceful path has had its chance.
    QThread::create([] {
        QThread::msleep(4000);
        std::fflush(stdout);
        std::_Exit(0);
    })->start();
}

void McpServer::onStdioLine(const QByteArray& line)
{
    if (line.trimmed().isEmpty()) return;
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &pe);
    QJsonObject response;
    if (!doc.isObject()) response = rpcError(QJsonValue::Null, -32700, QStringLiteral("Parse error: ") + pe.errorString());
    else response = handle(doc.object());
    if (response.isEmpty()) return;  // a notification
    writeStdioLine(QJsonDocument(response).toJson(QJsonDocument::Compact));
}

void McpServer::writeStdioLine(const QByteArray& line)
{
    std::lock_guard<std::mutex> lock(m_stdioMutex);
    std::fwrite(line.constData(), 1, size_t(line.size()), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

void McpServer::onNewConnection()
{
    for (QLocalServer* server : m_servers) {
        while (QLocalSocket* socket = server->nextPendingConnection()) {
            if (!authorizedLocalClient(socket)) {
                qWarning().noquote() << "MCP: rejected a client that is not the installed CHARONOS MCP bridge";
                socket->abort();
                socket->deleteLater();
                continue;
            }
            m_buffers.insert(socket, QByteArray());
            connect(socket, &QLocalSocket::readyRead, this, [this, socket] { onReadyRead(socket); });
            connect(socket, &QLocalSocket::disconnected, this, [this, socket] {
                m_buffers.remove(socket);
                socket->deleteLater();
            });
            qInfo().noquote() << "MCP: client connected";
        }
    }
}

void McpServer::onReadyRead(QLocalSocket* socket)
{
    auto it = m_buffers.find(socket);
    if (it == m_buffers.end()) return;
    // Read at most one byte past the limit: an unbounded readAll() could allocate arbitrarily
    // before the cap is checked.
    const qint64 remaining = qint64(kMaxMessage) + 1 - it->size();
    if (remaining <= 0) {
        qWarning().noquote() << "MCP: message too large, closing the connection";
        socket->abort();
        return;
    }
    it->append(socket->read(remaining));
    if (it->size() > kMaxMessage) {
        qWarning().noquote() << "MCP: message too large, closing the connection";
        socket->abort();
        return;
    }
    for (;;) {
        it = m_buffers.find(socket);  // a tool may have run an event loop meanwhile
        if (it == m_buffers.end()) return;
        const qsizetype nl = it->indexOf('\n');
        if (nl < 0) return;
        const QByteArray line = it->left(nl).trimmed();
        it->remove(0, nl + 1);
        if (line.isEmpty()) continue;

        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &pe);
        QJsonObject response;
        if (!doc.isObject()) response = rpcError(QJsonValue::Null, -32700, QStringLiteral("Parse error: ") + pe.errorString());
        else response = handle(doc.object());
        if (response.isEmpty()) continue;
        if (!m_buffers.contains(socket)) return;  // client went away during the call
        socket->write(QJsonDocument(response).toJson(QJsonDocument::Compact));
        socket->write("\n");
        socket->flush();
    }
}

QJsonObject McpServer::handle(const QJsonObject& msg)
{
    const QString method = msg.value("method").toString();
    const bool isRequest = msg.contains("id");
    const QJsonValue id = msg.value("id");
    if (msg.value("jsonrpc").toString() != QLatin1String("2.0") || method.isEmpty())
        return isRequest ? rpcError(id, -32600, QStringLiteral("Invalid request")) : QJsonObject();
    const QJsonObject params = msg.value("params").toObject();

    if (method == QLatin1String("initialize")) {
        static const QStringList supported{ "2025-06-18", "2025-03-26", "2024-11-05" };
        const QString asked = params.value("protocolVersion").toString();
        const QString version = supported.contains(asked) ? asked : QString::fromLatin1(kLatestProtocol);
        QJsonObject result{
            { "protocolVersion", version },
            { "capabilities", QJsonObject{ { "tools", QJsonObject{ { "listChanged", false } } } } },
            { "serverInfo", QJsonObject{ { "name", QString::fromLatin1(kServerName) }, { "title", QStringLiteral("CHARONOS MCP") },
                                         { "version", QStringLiteral(FRAMEREVIEW_VERSION) } } },
            { "instructions",
              "CHARONOS is a frame-accurate review and 2D animation tool. Frames are 0-based. `frame` arguments are "
              "positions on what the viewer is playing (the timeline, or one source when a single clip is viewed); "
              "`source_frame` is the frame inside a source file. Coordinates (x, y, w, h) are normalized 0..1 of the "
              "picture, origin top-left.\n"
              "Call get_state first. Use get_frame_image to look at a frame, motion_analysis after track_point to "
              "study spacing and timing.\n"
              "2D animation: create_animation makes a canvas, add_frame / delete_frame / reorder_frame edit its "
              "exposure, list_frames shows what each frame holds, and add_annotation (type=stroke) draws. Layers: "
              "list_layers, add_layer, set_layer, move_layer, delete_layer, duplicate_layer; pass layer_id (or a "
              "layer name, which is created on demand) to add_annotation and clear_frame." },
        };
        return rpcResult(id, result);
    }
    if (method == QLatin1String("ping")) return isRequest ? rpcResult(id, {}) : QJsonObject();
    if (method.startsWith(QLatin1String("notifications/"))) return {};
    if (method == QLatin1String("tools/list")) return rpcResult(id, QJsonObject{ { "tools", toolDefinitions() } });
    if (method == QLatin1String("tools/call")) {
        if (!params.value("name").isString()) return rpcError(id, -32602, QStringLiteral("Missing tool name"));
        return rpcResult(id, callTool(params));
    }
    if (method == QLatin1String("resources/list")) return rpcResult(id, QJsonObject{ { "resources", QJsonArray() } });
    if (method == QLatin1String("resources/templates/list"))
        return rpcResult(id, QJsonObject{ { "resourceTemplates", QJsonArray() } });
    if (method == QLatin1String("prompts/list")) return rpcResult(id, QJsonObject{ { "prompts", QJsonArray() } });
    // Optional MCP methods some clients send anyway: acknowledge them instead of failing.
    if (method == QLatin1String("logging/setLevel")) return isRequest ? rpcResult(id, {}) : QJsonObject();
    return isRequest ? rpcError(id, -32601, QStringLiteral("Method not found: ") + method) : QJsonObject();
}

QJsonObject McpServer::callTool(const QJsonObject& params)
{
    const QString name = params.value("name").toString();
    const QJsonObject args = params.value("arguments").toObject();
    QString error;
    QJsonValue value;
    bool known = false;
    for (const QJsonValue& t : toolDefinitions())
        if (t.toObject().value("name").toString() == name) known = true;
    if (!known) error = QStringLiteral("Unknown tool: ") + name;
    else value = m_window->runTool(name, args, &error);

    QJsonArray content;
    if (!error.isEmpty()) {
        content.append(QJsonObject{ { "type", "text" }, { "text", error } });
        return QJsonObject{ { "content", content }, { "isError", true } };
    }
    QJsonObject obj = value.toObject();
    if (obj.contains("image_png_base64")) {
        content.append(QJsonObject{ { "type", "image" }, { "data", obj.take("image_png_base64").toString() }, { "mimeType", "image/png" } });
    }
    const QJsonDocument doc = value.isObject() ? QJsonDocument(obj) : value.isArray() ? QJsonDocument(value.toArray())
                                                                                       : QJsonDocument(QJsonObject{ { "result", value } });
    content.append(QJsonObject{ { "type", "text" }, { "text", QString::fromUtf8(doc.toJson(QJsonDocument::Indented)) } });
    QJsonObject result{ { "content", content } };
    if (value.isObject()) result["structuredContent"] = obj;
    return result;
}

QJsonArray McpServer::toolDefinitions()
{
    static const QJsonArray tools = [] {
        const QJsonObject frame = prop("integer", "Frame on what the viewer plays (0-based). Default: the current frame.");
        const QJsonObject sourceId = prop("string", "Source id from list_sources. Default: the clip under the playhead.");
        const QJsonObject layerId = prop("string", "Layer id from list_layers. Default: the active layer.");
        QJsonArray t;
        t.append(tool("get_state", "Project, current frame / clip / time, playback, compare, onion skin, 2D animation and view settings.",
                      {}, {}, true));
        t.append(tool("set_source_adjust", "Set a source's own adjustments (fx): they apply to every clip of that source "
                                           "(before each clip's own) and to the source viewed alone. Same `adjust` object as timeline set. One undo step.",
                      { { "source_id", prop("string", "Source id from list_sources") },
                        { "adjust", prop("object", "Replaces the source's stack: {\"bypass\": false, \"stack\": [...]} ({} removes them)") },
                        { "adjust_bypass", prop("boolean", "Show the source without its adjustments (they are kept)") } },
                      { "source_id" }));
        t.append(tool("list_sources", "Every source in the project with size, fps, frame count, decoder, annotation keys, bookmarks, notes and tracks.",
                      {}, {}, true));
        t.append(tool("open_media", "Import video files, image sequences or folders and add them to the timeline.",
                      { { "paths", QJsonObject{ { "type", "array" }, { "items", QJsonObject{ { "type", "string" } } }, { "description", "Absolute file or folder paths" } } } },
                      { "paths" }));
        t.append(tool("go_to_frame", "Move the playhead. Give `frame`, or `source_id` + `source_frame` to land on a frame of one source.",
                      { { "frame", prop("integer", "Frame on the timeline / viewed clip") },
                        { "source_id", prop("string", "Source id from list_sources") },
                        { "source_frame", prop("integer", "Frame inside that source") } }));
        t.append(tool("step", "Step the playhead by a number of frames (negative = backwards).", { { "frames", prop("integer", "Frames to move") } }, { "frames" }));
        t.append(tool("playback", "Play, pause or toggle playback.", { { "action", enumProp({ "play", "pause", "toggle" }, "What to do") } }, { "action" }));
        t.append(tool("set_in_out", "Set the In / Out loop range, or clear it.",
                      { { "in", prop("integer", "In frame") }, { "out", prop("integer", "Out frame") },
                        { "loop", prop("boolean", "Loop playback inside the range (default true)") }, { "clear", prop("boolean", "Remove the range") } }));

        // ---------------------------------------------------------------- 2D animation
        t.append(tool("create_animation",
                      "Create a 2D animation canvas and open it: a blank frame source of `width` x `height`, `frames` frames at "
                      "`fps`, painted `background`. The canvas becomes the soloed source, so add_annotation, list_frames and the "
                      "layer tools operate on it.",
                      { { "name", prop("string", "Canvas name (default \"2D Animation\")") },
                        { "width", prop("integer", "Width in pixels (16-8192, default 1920)") },
                        { "height", prop("integer", "Height in pixels (16-8192, default 1080)") },
                        { "frames", prop("integer", "Number of frames (1-100000, default 24)") },
                        { "fps", prop("number", "Frames per second (1-240, default 24)") },
                        { "background", prop("string", "CSS colour, e.g. #ffffff (default white)") } }));
        t.append(tool("list_frames",
                      "Frames of a 2D animation canvas: frame number, whether it is an explicit drawing key, how many objects it "
                      "shows and which layers they belong to. Long canvases fall back to keys only unless `all` is true.",
                      { { "source_id", prop("string", "Canvas source id. Default: the soloed canvas") },
                        { "all", prop("boolean", "List every frame instead of every drawing key") } }, {}, true));
        t.append(tool("add_frame", "Extend a 2D animation by `count` frames at the end (the new frames show the held state).",
                      { { "source_id", prop("string", "Canvas source id. Default: the soloed canvas") },
                        { "count", prop("integer", "How many frames to add (1-1000, default 1)") } }));
        t.append(tool("delete_frame", "Delete a frame of a 2D animation and close the gap, keeping every other frame's picture.",
                      { { "source_id", prop("string", "Canvas source id. Default: the soloed canvas") },
                        { "frame", frame } }));
        t.append(tool("reorder_frame", "Move one frame of a 2D animation to another position; the frames in between shift.",
                      { { "source_id", prop("string", "Canvas source id. Default: the soloed canvas") },
                        { "from", prop("integer", "Frame to move") }, { "to", prop("integer", "New position of that frame") } },
                      { "from", "to" }));
        t.append(tool("set_animation", "2D animation options: drawing exposure (hold a drawing until the next key, or explicit keys "
                                      "only) and whether a new stroke joins the drawing on the current key.",
                      { { "exposure", enumProp({ "hold", "explicit" }, "\"hold\" keeps the last key, \"explicit\" shows only keyed frames") },
                        { "continue_drawing", prop("boolean", "New strokes join the drawing already on this key") },
                        { "onion", prop("boolean", "Onion skin (ghosts of the neighbouring drawings)") } }));

        // ---------------------------------------------------------------- layers
        t.append(tool("list_layers", "Layer stack of the active session, top first: id, name, visibility, lock, opacity and object count.",
                      {}, {}, true));
        t.append(tool("add_layer", "Create a layer. It lands on top of the stack and becomes the active layer (where new drawings go).",
                      { { "name", prop("string", "Layer name (default \"Layer N\")") },
                        { "duplicate_of", prop("string", "Copy this layer's objects into the new layer (layer id)") } }));
        t.append(tool("set_layer", "Change a layer: rename it, show / hide it, lock / unlock it, set its opacity, or make it active.",
                      { { "layer_id", layerId }, { "name", prop("string", "New name") },
                        { "visible", prop("boolean", "Show the layer") }, { "locked", prop("boolean", "Refuse edits on the layer") },
                        { "opacity", prop("number", "0-1") }, { "active", prop("boolean", "Make it the active layer") } }));
        t.append(tool("move_layer", "Reorder the layer stack (index 0 = top).",
                      { { "layer_id", layerId },
                        { "direction", enumProp({ "up", "down", "top", "bottom" }, "Where to move the layer") },
                        { "index", prop("integer", "Exact new index from the top (0 = top)") } }));
        t.append(tool("delete_layer", "Delete a layer. Its drawings are not destroyed: they fall to the layer below it.",
                      { { "layer_id", layerId } }));
        t.append(tool("duplicate_layer", "Copy a layer (and, by default, everything drawn on it) directly above it.",
                      { { "layer_id", layerId }, { "name", prop("string", "Name of the copy (default \"<name> copy\")") },
                        { "with_objects", prop("boolean", "Copy the layer's drawings too (default true)") } }));

        // ---------------------------------------------------------------- looking at frames
        t.append(tool("get_frame_image", "Look at a frame: returns a PNG of the picture with annotations and tracking trails burned in.",
                      { { "frame", frame }, { "max_size", prop("integer", "Longest side in pixels (64-2048, default 1024)") },
                        { "annotations", prop("boolean", "Draw annotations and tracks (default true)") } }, {}, true));
        t.append(tool("list_annotations", "Annotation keys of a source: frame, the drawn objects (type, colour, text, position) and their layer.",
                      { { "source_id", sourceId } }, {}, true));
        t.append(tool("add_annotation",
                      "Draw on a frame (creates an annotation key there). Coordinates are normalized 0..1. "
                      "`type=stroke` draws a freehand line through `points` ([[x,y], …]); `layer` / `layer_id` place it on a layer "
                      "(a `layer` name is created when it does not exist yet).",
                      { { "type", enumProp({ "text", "arrow", "line", "rect", "circle", "stroke" }, "Shape") }, { "frame", frame },
                        { "layer_id", layerId }, { "layer", prop("string", "Layer name; created on demand") },
                        { "x", prop("number", "text/rect: left; arrow/line: start x; circle: centre x") },
                        { "y", prop("number", "text/rect: top; arrow/line: start y; circle: centre y") },
                        { "x2", prop("number", "arrow/line end x") }, { "y2", prop("number", "arrow/line end y") },
                        { "w", prop("number", "rect/text width, circle radius x") }, { "h", prop("number", "rect height, circle radius y") },
                        { "points", QJsonObject{ { "type", "array" },
                                                 { "items", QJsonObject{ { "type", "array" }, { "items", prop("number", "x or y") } } },
                                                 { "description", "type=stroke: [[x,y], …] normalized 0..1" } } },
                        { "text", prop("string", "Text for type=text") }, { "color", prop("string", "CSS colour, e.g. #e5483e") },
                        { "size", prop("number", "Line width / pen size in media pixels") }, { "font_size", prop("number", "Text size in media pixels") },
                        { "opacity", prop("number", "0-1 (default 1)") }, { "pen", enumProp({ "pencil", "pen", "highlighter" }, "Stroke style") } },
                      { "type" }));
        t.append(tool("clear_frame", "Remove the annotations shown at a frame (adds an empty key there). With `layer_id` only that "
                                     "layer's objects go; every other layer keeps what it shows.",
                      { { "frame", frame }, { "layer_id", layerId }, { "source_id", sourceId } }));
        t.append(tool("bookmark", "Add, remove or toggle a bookmark, or list all bookmarks.",
                      { { "action", enumProp({ "add", "remove", "toggle", "list" }, "What to do") }, { "frame", frame } }, { "action" }));
        t.append(tool("notes", "Frame notes (review comments) of a source: list, set or delete.",
                      { { "action", enumProp({ "list", "set", "delete" }, "What to do") }, { "frame", frame },
                        { "text", prop("string", "Note text for action=set") }, { "source_id", prop("string", "For list: default all sources") } },
                      { "action" }));
        t.append(tool("track_point", "Place a tracking marker at (x, y) on a frame and track it forward or backward. Runs in the background; poll list_tracks / motion_analysis.",
                      { { "x", prop("number", "0..1") }, { "y", prop("number", "0..1") }, { "frame", frame },
                        { "direction", enumProp({ "forward", "backward", "none" }, "Default forward") }, { "name", prop("string", "Track name") } },
                      { "x", "y" }));
        t.append(tool("list_tracks", "Tracks of a source with their tracked frame ranges and whether tracking is running.",
                      { { "source_id", sourceId } }, {}, true));
        t.append(tool("motion_analysis", "Spacing and timing of a tracked point: speed per frame, path length, suggested key poses (stops and direction changes).",
                      { { "track_id", prop("string", "Default: selected / first track") }, { "include_samples", prop("boolean", "Per-frame x, y, speed (default false)") },
                        { "bookmark_keys", prop("boolean", "Also bookmark the suggested keys") } }, {}, false));
        t.append(tool("set_compare", "A/B compare: show another source next to the current one.",
                      { { "mode", enumProp({ "off", "wipe", "side_by_side", "top_bottom", "blend" }, "Layout") }, { "source_id", prop("string", "B source") } },
                      { "mode" }));
        t.append(tool("set_view", "Viewer options.",
                      { { "flip", prop("boolean", "Mirror left/right") }, { "grid", prop("boolean", "Grid") }, { "hud", prop("boolean", "Frame counter overlay") },
                        { "annotations", prop("boolean", "Show annotations") }, { "channel", enumProp({ "rgb", "red", "green", "blue" }, "Colour channel") },
                        { "fit", prop("boolean", "Fit to view") } }));
        t.append(tool("set_onion", "Onion skin settings.",
                      { { "enabled", prop("boolean", "On / off") }, { "mode", enumProp({ "keys", "frames" }, "Drawing ghosts by key or by frame distance") },
                        { "before", prop("integer", "Drawing ghosts before (0-8)") }, { "after", prop("integer", "Drawing ghosts after (0-8)") },
                        { "video_before", prop("integer", "Video ghosts before (0-8)") }, { "video_after", prop("integer", "Video ghosts after (0-8)") },
                        { "step", prop("integer", "Frames between ghosts (1-12)") }, { "tint", prop("boolean", "Colour ghosts (before warm, after cool)") },
                        { "opacity", prop("number", "Nearest ghost opacity 0.05-0.9") } }));
        t.append(tool("timeline",
                      "Edit the multi-track timeline. Clips sit at explicit frames on video tracks (V1 = 0, higher tracks draw on top) "
                      "and audio tracks (A1 = 0); gaps are allowed. list: clips and tracks. add: a source (with its linked sound) at "
                      "`frame` on `track` (default: the end of the timeline). remove / split / trim / move / place / set / close_gap / add_track. "
                      "`ripple` pushes or pulls the later clips (default: the timeline's ripple setting).",
                      { { "action", enumProp({ "list", "add", "remove", "split", "trim", "move", "place", "set", "close_gap", "add_track" }, "What to do") },
                        { "clip_uid", prop("string", "Clip from action=list") }, { "source_id", prop("string", "For add") },
                        { "frame", prop("integer", "add / place: timeline frame of the clip's first frame; split / close_gap: timeline frame (default the playhead)") },
                        { "track", prop("integer", "add / place / close_gap: track number from 0 (V1 / A1)") },
                        { "kind", enumProp({ "video", "audio" }, "close_gap / add_track: track kind (default video)") },
                        { "in", prop("integer", "For trim: first source frame") }, { "out", prop("integer", "For trim: last source frame (-1 = end)") },
                        { "index", prop("integer", "For move: new position among the clips of its track (they are packed back to back)") },
                        { "ripple", prop("boolean", "remove / trim / add: ripple edit (later clips follow)") },
                        { "opacity", prop("number", "set: 0-1 (video)") }, { "scale", prop("number", "set: zoom, 1 = fit (video)") },
                        { "x", prop("number", "set: horizontal offset in canvas widths (video)") }, { "y", prop("number", "set: vertical offset in canvas heights (video)") },
                        { "blend", enumProp({ "normal", "add", "screen", "multiply", "difference" }, "set: composite mode (video)") },
                        { "adjust", prop("object", "set: replace the clip's adjustments (fx, video), applied top to bottom: "
                                                   "{\"bypass\": false, \"stack\": [{\"kind\": \"brightnessContrast\", \"on\": true, \"amount\": 1, "
                                                   "\"brightness\": 0.1, \"contrast\": 0.2}]}. Kinds and values: exposure {stops -4..4}, "
                                                   "brightnessContrast {brightness, contrast -1..1}, saturation {saturation -1..1}, opacity {opacity 0..1}, "
                                                   "levels {inBlack, inWhite, outBlack, outWhite 0..1}, gamma {gamma 0.2..5}, hue {hue -180..180}, "
                                                   "colorBalance {red, green, blue -1..1}, invert, grayscale; layer styles drawn around the picture: "
                                                   "dropShadow {distance 0..400 px, angle -180..180, size 0..200 px, spread 0..1, color \"#rrggbb\"}, "
                                                   "outerGlow {size, spread, color}, stroke {size 1..100 px, color} (their amount = opacity); "
                                                   "amount 0..1; at most 8. The source's own fx (set_source_adjust) apply first. {} removes them") },
                        { "adjust_bypass", prop("boolean", "set: show the clip without its adjustments (they are kept)") },
                        { "gain_db", prop("number", "set: clip gain in dB (audio)") }, { "muted", prop("boolean", "set: mute the clip (audio)") },
                        { "enabled", prop("boolean", "set: clip on / off") } },
                      { "action" }));
        t.append(tool("annotation_clips",
                      "Annotations of a source seen as clips on annotation lanes (each drawing / text / shape group with a start, an end and a lane; "
                      "higher lanes draw on top). list, or move / trim / split / delete / duplicate / color one clip by `key`.",
                      { { "action", enumProp({ "list", "move", "trim", "split", "delete", "duplicate", "color" }, "What to do") },
                        { "source_id", sourceId }, { "key", prop("string", "Clip key from action=list") },
                        { "first", prop("integer", "move / trim / duplicate: first source frame") }, { "last", prop("integer", "trim: last source frame") },
                        { "lane", prop("integer", "move: annotation lane from 0") }, { "frame", prop("integer", "split: source frame where the second part starts") },
                        { "color", prop("string", "color: #RRGGBB label colour (empty = automatic)") } },
                      { "action" }));
        t.append(tool("set_filter",
                      "Analysis filter on the viewer (Filter menu): silhouette (by brightness), moving_silhouette (difference from the shot's "
                      "background plate), edges, value, notan, motion_highlight (change since the previous frame), or none.",
                      { { "mode", enumProp({ "none", "silhouette", "moving_silhouette", "edges", "value", "notan", "motion_highlight" }, "Filter") },
                        { "threshold", prop("number", "0-1 (turns automatic off for silhouette / notan)") }, { "auto", prop("boolean", "Automatic threshold (silhouette / notan)") },
                        { "invert", prop("boolean", "Bright subject on a dark background") }, { "show_original", prop("number", "0-1: picture behind the shape") },
                        { "levels", prop("integer", "Notan values: 2 or 3") } },
                      { "mode" }));
        t.append(tool("export_frame", "Save a frame with annotations as PNG / JPEG / TIFF.",
                      { { "path", prop("string", "Absolute output path (.png, .jpg or .tif)") }, { "frame", frame }, { "scale", prop("number", "0.1-4, default 1") },
                        { "overwrite", prop("boolean", "Replace an existing file (default false)") } },
                      { "path" }));
        t.append(tool("export_animation",
                      "Render the soloed source (typically a 2D animation) to a video file or an image sequence, with the visible layers "
                      "burned in. Runs until it finishes.",
                      { { "path", prop("string", "Absolute output path; .mp4 / .mov, or .png / .jpg / .tif for a numbered sequence") },
                        { "source_id", prop("string", "Source to render. Default: the soloed source") },
                        { "first", prop("integer", "First frame (default 0)") }, { "last", prop("integer", "Last frame (default: the end)") },
                        { "fps", prop("number", "Frame rate (default: the source's)") }, { "scale", prop("number", "0.1-4, default 1") },
                        { "annotations", prop("boolean", "Burn in annotations (default true)") },
                        { "overwrite", prop("boolean", "Replace an existing file (default false)") } },
                      { "path" }));
        t.append(tool("save_project", "Save the project (.frvm). Pass `path` the first time.",
                      { { "path", prop("string", "Absolute .frvm path") }, { "overwrite", prop("boolean", "Replace another existing file (default false)") } }));
        t.append(tool("open_project", "Open a .frvm project.",
                      { { "path", prop("string", "Absolute path") }, { "discard_changes", prop("boolean", "Drop unsaved changes in the current project") } },
                      { "path" }));
        t.append(tool("console", "Run a CHARONOS console command (help, status, frame N, play, pause, tool NAME, clear cache).",
                      { { "command", prop("string", "Command line") } }, { "command" }));
        return t;
    }();
    return tools;
}