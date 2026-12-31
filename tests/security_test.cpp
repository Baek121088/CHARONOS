// Security regression tests for the CHARONOS 1.2.5 remediation.
//
// Covers: yt-dlp argument injection, MCP consent, checksum parsing, streamed
// hash verification and the update redirect allowlist. Everything runs inside
// a QTemporaryDir; no real user data is touched and no destructive payload is executed.

#include "app/SecurityHelpers.h"

#include <QCoreApplication>
#include <QFile>
#include <QHostAddress>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <QTcpSocket>
#include <QTcpServer>
#include <QNetworkReply>
#include <QNetworkAccessManager>
#include <QEventLoop>
#include <QUrl>

#include <cstdio>
#include <functional>

static int g_fail = 0;
#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_fail;                                                          \
        }                                                                      \
    } while (0)

static bool writeFile(const QString& path, const QByteArray& bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    return f.write(bytes) == bytes.size();
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    if (!dir.isValid()) return 2;

    // --- yt-dlp argument injection -----------------------------------------
    CHECK(SecurityHelpers::isSafeDownloadUrl(QStringLiteral("https://example.com/watch?v=1")));
    CHECK(SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://example.com/a")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("--exec=calc.exe")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("-o C:/temp/x")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("javascript:alert(1)")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("file:///C:/Windows/win.ini")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("https://")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("https://user:pass@example.com/")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("https://example.com/a\n--exec=calc")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QString()));

    // --- SSRF: internal / metadata / localhost / private addresses (EX-1) ----
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://169.254.169.254/latest/meta-data/")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://127.0.0.1:8080/")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://localhost/")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://localhost.localdomain/")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://[::1]/")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://10.0.0.1/")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://172.16.0.1/")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://192.168.1.1/")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://0.0.0.0/")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://[fe80::1]/")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://[fc00::1]/")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://[::ffff:127.0.0.1]/")));
    CHECK(!SecurityHelpers::isSafeDownloadUrl(QStringLiteral("http://metadata.google.internal/")));
    // A public hostname is accepted after DNS resolution; a private one is not.
    CHECK(SecurityHelpers::isSafeDownloadUrl(QStringLiteral("https://example.com/watch?v=1")));

    // --- T5: thumbnail-style fetches never reach a refused redirect target -----------------
    // Server A answers with a 302 to server B. Only A is allowed: B must not even see a
    // connection (Qt's automatic redirect policies send the request before redirected() fires).
    {
        QTcpServer a, b;
        CHECK(a.listen(QHostAddress::LocalHost));
        CHECK(b.listen(QHostAddress::LocalHost));
        int hitsB = 0;
        QByteArray bigBody;
        QObject::connect(&a, &QTcpServer::newConnection, &a, [&] {
            QTcpSocket* s = a.nextPendingConnection();
            QObject::connect(s, &QTcpSocket::readyRead, s, [s, &b, &bigBody] {
                const QByteArray req = s->readAll();
                if (req.startsWith("GET /big")) {
                    s->write("HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: "
                             + QByteArray::number(bigBody.size()) + "\r\n\r\n");
                    s->write(bigBody);
                } else {
                    s->write("HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:" + QByteArray::number(b.serverPort())
                             + "/latest/meta-data/\r\nContent-Length: 0\r\n\r\n");
                }
            });
        });
        QObject::connect(&b, &QTcpServer::newConnection, &b, [&] {
            ++hitsB;
            QTcpSocket* s = b.nextPendingConnection();
            QObject::connect(s, &QTcpSocket::readyRead, s, [s] {
                s->readAll();
                s->write("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
            });
        });
        QNetworkAccessManager net;
        auto fetch = [&](const QString& path, const std::function<bool(const QUrl&)>& allow, QByteArray* body) {
            QNetworkReply* reply = SecurityHelpers::getGuarded(
                net, QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(a.serverPort()).arg(path)), 1024 * 1024, allow);
            if (!reply) return QNetworkReply::ProtocolUnknownError;
            QEventLoop loop;
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            QTimer::singleShot(10000, &loop, &QEventLoop::quit);
            loop.exec();
            if (body) *body = reply->readAll();
            const QNetworkReply::NetworkError e = reply->error();
            reply->deleteLater();
            return e;
        };
        const auto onlyA = [&](const QUrl& u) { return u.port() == a.serverPort(); };
        CHECK(fetch(QStringLiteral("/thumb.jpg"), onlyA, nullptr) != QNetworkReply::NoError);
        CHECK(hitsB == 0);
        std::printf("T5 refused redirect: connections to target = %d\n", hitsB);
        QByteArray body;
        CHECK(fetch(QStringLiteral("/thumb.jpg"), [](const QUrl&) { return true; }, &body) == QNetworkReply::NoError);
        CHECK(hitsB == 1 && body == "ok");  // an allowed redirect is still followed
        bigBody = QByteArray(2 * 1024 * 1024, 'x');
        CHECK(fetch(QStringLiteral("/big"), onlyA, &body) != QNetworkReply::NoError);  // over the 1 MB cap
        CHECK(body.size() <= 1024 * 1024);
        // The public entry point refuses internal URLs before any request is made.
        CHECK(SecurityHelpers::getUntrusted(net, QStringLiteral("http://169.254.169.254/latest/meta-data/"), 1024) == nullptr);
        CHECK(SecurityHelpers::getUntrusted(net, QStringLiteral("http://127.0.0.1:%1/").arg(b.serverPort()), 1024) == nullptr);
        CHECK(hitsB == 1);
    }
    // --- Item #26: DNS rebinding -- plain http is pinned to the checked address -----------
    {
        const QHostAddress publicV4(QStringLiteral("93.184.215.14"));
        const QNetworkRequest r = SecurityHelpers::pinnedRequest(QUrl(QStringLiteral("http://img.example.com:8080/a.jpg?x=1")), publicV4);
        CHECK(r.url().toString() == QStringLiteral("http://93.184.215.14:8080/a.jpg?x=1"));
        CHECK(r.rawHeader("Host") == "img.example.com:8080");
        const QNetworkRequest tls = SecurityHelpers::pinnedRequest(QUrl(QStringLiteral("https://img.example.com/a.jpg")), publicV4);
        CHECK(tls.url().host() == QStringLiteral("img.example.com"));  // https: certificate check covers rebinding
        CHECK(!tls.hasRawHeader("Host"));
        const QNetworkRequest v6 = SecurityHelpers::pinnedRequest(QUrl(QStringLiteral("http://img.example.com/a.jpg")),
                                                                  QHostAddress(QStringLiteral("2606:2800:220:1::1")));
        CHECK(v6.url().host() == QStringLiteral("2606:2800:220:1::1"));
        CHECK(v6.rawHeader("Host") == "img.example.com");
        QHostAddress resolved;
        CHECK(SecurityHelpers::resolveSafeDownloadUrl(QStringLiteral("http://93.184.215.14/x"), &resolved));
        CHECK(resolved == publicV4);
        CHECK(!SecurityHelpers::resolveSafeDownloadUrl(QStringLiteral("http://127.0.0.1/x"), &resolved));
        CHECK(resolved.isNull());

        // End to end: a name that cannot be resolved still reaches the pinned address, i.e. no
        // second DNS lookup happens, and the server sees the original name in Host.
        QTcpServer server;
        CHECK(server.listen(QHostAddress::LocalHost));
        QByteArray seen;
        QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
            QTcpSocket* s = server.nextPendingConnection();
            QObject::connect(s, &QTcpSocket::readyRead, s, [s, &seen] {
                seen += s->readAll();
                s->write("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
            });
        });
        const QUrl named(QStringLiteral("http://rebind-check.invalid:%1/thumb.jpg").arg(server.serverPort()));
        QNetworkAccessManager pinNet;
        QNetworkReply* reply = SecurityHelpers::startGuarded(
            pinNet, SecurityHelpers::pinnedRequest(named, QHostAddress(QHostAddress::LocalHost)), 1024,
            [](const QUrl&) { return false; });
        QEventLoop loop;
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        loop.exec();
        CHECK(reply->error() == QNetworkReply::NoError);
        CHECK(reply->readAll() == "ok");
        CHECK(seen.contains("\r\nHost: rebind-check.invalid:" + QByteArray::number(server.serverPort()) + "\r\n"));
        std::printf("Item #26 pinned http: %s\n", reply->error() == QNetworkReply::NoError ? "reached pinned address" : "failed");
        reply->deleteLater();
    }

    // Encoded / disguised internal addresses (fail closed even when the resolver accepts them).
    for (const char* u : { "http://2852039166/", "http://0xA9FEA9FE/", "http://0251.0376.0251.0376/", "http://127.1/",
                           "http://0/", "http://localhost./", "http://LOCALHOST/", "http://[::]/", "http://[0:0:0:0:0:ffff:7f00:1]/",
                           "http://100.64.0.1/", "http://example.com@127.0.0.1/", "http://127.0.0.1#@example.com/",
                           "http://255.255.255.255/", "http://224.0.0.1/", "ftp://example.com/", "gopher://127.0.0.1:25/" }) {
        const bool safe = SecurityHelpers::isSafeDownloadUrl(QString::fromLatin1(u));
        if (safe) std::printf("T5 accepted: %s\n", u);
        CHECK(!safe);
    }

    // --- MCP consent --------------------------------------------------------
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
    {
        QSettings s;
        CHECK(!SecurityHelpers::hasMcpConsent());
        s.setValue(QStringLiteral("ai/mcpConsent"), true);
        s.sync();
        CHECK(!SecurityHelpers::hasMcpConsent());  // enabled flag still missing
        s.setValue(QStringLiteral("ai/mcpEnabled"), true);
        s.sync();
        CHECK(SecurityHelpers::hasMcpConsent());
        s.setValue(QStringLiteral("ai/mcpEnabled"), false);
        s.sync();
        CHECK(!SecurityHelpers::hasMcpConsent());  // user turned it off again
    }

    // --- checksum parsing (fail closed) ------------------------------------
    {
        const QString digest = QStringLiteral("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        QString got;
        CHECK(SecurityHelpers::parseSha256Sums((digest + QStringLiteral("  CHARONOS-Setup-x64.exe\n")).toUtf8(),
                                               QStringLiteral("CHARONOS-Setup-x64.exe"), &got));
        CHECK(got == digest);
        CHECK(!SecurityHelpers::parseSha256Sums((digest + QStringLiteral("  other.exe\n")).toUtf8(),
                                                QStringLiteral("CHARONOS-Setup-x64.exe"), &got));
        CHECK(!SecurityHelpers::parseSha256Sums((digest.left(63) + QStringLiteral("  CHARONOS-Setup-x64.exe\n")).toUtf8(),
                                                QStringLiteral("CHARONOS-Setup-x64.exe"), &got));
        CHECK(!SecurityHelpers::parseSha256Sums(QByteArray(), QStringLiteral("CHARONOS-Setup-x64.exe"), &got));
        CHECK(got.isEmpty());
        CHECK(SecurityHelpers::parseSha256Sums((digest + QStringLiteral(" *CHARONOS-Setup-x64.exe\n")).toUtf8(),
                                               QStringLiteral("CHARONOS-Setup-x64.exe"), &got));
        CHECK(got == digest); // binary-mode checksum form
    }

    // --- streamed hash verification (exact path used by downloadAndRun) -----
    {
        const QString d = QStringLiteral("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        const QString path = dir.filePath(QStringLiteral("hash.bin"));
        CHECK(writeFile(path, QByteArray("abc")));
        QFile readable(path);
        CHECK(readable.open(QIODevice::ReadWrite));  // the updater's open mode
        CHECK(SecurityHelpers::deviceMatchesSha256(readable, d));
        CHECK(!SecurityHelpers::deviceMatchesSha256(readable, QString(64, QLatin1Char('0'))));
        readable.close();
        QFile writeOnly(path);
        CHECK(writeOnly.open(QIODevice::WriteOnly));
        CHECK(!SecurityHelpers::deviceMatchesSha256(writeOnly, d));  // must fail closed
    }

    // --- redirect host allowlist -------------------------------------------
    CHECK(SecurityHelpers::isAllowedUpdateHost(QUrl(QStringLiteral("https://objects.githubusercontent.com/a"))));
    CHECK(!SecurityHelpers::isAllowedUpdateHost(QUrl(QStringLiteral("https://evil.example/a"))));
    CHECK(!SecurityHelpers::isAllowedUpdateHost(QUrl(QStringLiteral("http://github.com/a"))));

    std::printf("security_test: %s (%d failure(s))\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
