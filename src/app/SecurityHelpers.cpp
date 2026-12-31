#include "SecurityHelpers.h"

#include <QCryptographicHash>
#include <QFileInfo>
#include <QHostAddress>
#include <QHostInfo>
#include <QIODevice>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSettings>

namespace {

bool isPrivateV4(quint32 ip)
{
    auto in = [ip](quint32 net, int bits) {
        const quint32 mask = bits == 0 ? 0u : (0xffffffffu << (32 - bits));
        return (ip & mask) == net;
    };
    return in(0x00000000u, 8)    // "this" network
        || in(0x0a000000u, 8)    // 10/8
        || in(0x64400000u, 10)   // 100.64/10 CGNAT
        || in(0x7f000000u, 8)    // loopback
        || in(0xa9fe0000u, 16)   // link-local / cloud metadata
        || in(0xac100000u, 12)   // 172.16/12
        || in(0xc0a80000u, 16)   // 192.168/16
        || in(0xc0000000u, 24)   // 192.0.0/24
        || in(0xc0000200u, 24)   // 192.0.2/24 documentation
        || in(0xc6336400u, 24)   // 198.51.100/24 documentation
        || in(0xcb007100u, 24)   // 203.0.113/24 documentation
        || in(0xe0000000u, 4)    // multicast
        || in(0xf0000000u, 4);   // reserved
}

bool isPrivateAddress(const QHostAddress& address)
{
    if (address.isNull() || address.isLoopback() || address.isLinkLocal() || address.isMulticast()) return true;
    if (address.protocol() == QAbstractSocket::IPv4Protocol) {
        bool ok = false;
        const quint32 ip = address.toIPv4Address(&ok);
        return !ok || isPrivateV4(ip);
    }
    if (address.protocol() == QAbstractSocket::IPv6Protocol) {
        if (!address.isGlobal()) return true;  // includes ::, ::1, fc00::/7, fe80::/10, ff00::/8
        const Q_IPV6ADDR v6 = address.toIPv6Address();
        if ((v6[0] & 0xfe) == 0xfc) return true;  // unique-local
        if (v6[0] == 0x20 && v6[1] == 0x01 && v6[2] == 0x0d && v6[3] == 0xb8) return true;  // 2001:db8::/32
        // IPv4-mapped ::ffff:a.b.c.d
        if (v6[0] == 0 && v6[1] == 0 && v6[2] == 0 && v6[3] == 0 && v6[4] == 0 && v6[5] == 0 && v6[6] == 0
            && v6[7] == 0 && v6[8] == 0 && v6[9] == 0 && v6[10] == 0xff && v6[11] == 0xff) {
            const quint32 ip = (quint32(v6[12]) << 24) | (quint32(v6[13]) << 16) | (quint32(v6[14]) << 8) | v6[15];
            return isPrivateV4(ip);
        }
    }
    return false;
}

bool isBlockedHostName(const QString& host)
{
    const QString h = host.toLower();
    return h == QStringLiteral("localhost") || h.endsWith(QStringLiteral(".localhost"))
        || h == QStringLiteral("localhost.localdomain") || h == QStringLiteral("metadata")
        || h == QStringLiteral("metadata.google.internal") || h == QStringLiteral("instance-data");
}

} // namespace

namespace SecurityHelpers {

bool resolveSafeDownloadUrl(const QString& text, QHostAddress* address)
{
    if (address) address->clear();
    const QString t = text.trimmed();
    if (t.isEmpty() || t.startsWith(QLatin1Char('-'))) return false;
    for (const QChar c : t)
        if (c.unicode() < 0x20 || c.unicode() == 0x7F) return false;
    const QUrl u(t);
    if (!(u.isValid() && (u.scheme() == QLatin1String("http") || u.scheme() == QLatin1String("https"))
          && !u.host().isEmpty() && u.userInfo().isEmpty()))
        return false;

    const QString host = u.host();
    if (isBlockedHostName(host)) return false;

    // Literal address: check it directly.
    QHostAddress literal;
    if (literal.setAddress(host)) {
        if (isPrivateAddress(literal)) return false;
        if (address) *address = literal;
        return true;
    }

    // Hostname: resolve every address and reject private/loopback/link-local/metadata targets.
    // A failed lookup fails closed: we cannot prove the destination is public.
    const QHostInfo info = QHostInfo::fromName(host);
    if (info.error() != QHostInfo::NoError || info.addresses().isEmpty()) return false;
    for (const QHostAddress& a : info.addresses())
        if (isPrivateAddress(a)) return false;
    if (address) {
        *address = info.addresses().first();
        for (const QHostAddress& a : info.addresses())  // IPv4 first: the pinned request has no fallback
            if (a.protocol() == QAbstractSocket::IPv4Protocol) { *address = a; break; }
    }
    return true;
}

bool isSafeDownloadUrl(const QString& text)
{
    return resolveSafeDownloadUrl(text, nullptr);
}

QNetworkRequest pinnedRequest(const QUrl& url, const QHostAddress& address)
{
    QNetworkRequest request{url};
    QHostAddress literal;
    if (url.scheme() != QLatin1String("http") || address.isNull() || literal.setAddress(url.host())) return request;
    // Plain http: connect to the address that was checked, so a second DNS answer (rebinding)
    // cannot point the request somewhere else. The name still goes in the Host header.
    QUrl pinned = url;
    pinned.setHost(address.toString());
    request.setUrl(pinned);
    QByteArray host = url.host(QUrl::FullyEncoded).toLatin1();
    if (url.port() != -1) host += ':' + QByteArray::number(url.port());
    request.setRawHeader("Host", host);
    return request;
}

QNetworkReply* startGuarded(QNetworkAccessManager& net, QNetworkRequest request, qint64 maxBytes,
                            const std::function<bool(const QUrl&)>& allow)
{
    // UserVerifiedRedirectPolicy: Qt sends nothing to a redirect target until redirectAllowed()
    // is emitted. With the automatic policies the follow-up request is already on its way when
    // redirected() fires, so aborting there still let a 302 reach 127.0.0.1 / 169.254.169.254.
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    request.setMaximumRedirectsAllowed(5);
    // The buffer limit only throttles reading; it must exceed the cap or an oversized body would
    // stall at exactly maxBytes instead of being refused by the checks below.
    request.setAttribute(QNetworkRequest::MaximumDownloadBufferSizeAttribute, maxBytes + qint64(64) * 1024);
    request.setTransferTimeout(30000);
    QNetworkReply* reply = net.get(request);
    QObject::connect(reply, &QNetworkReply::metaDataChanged, reply, [reply, maxBytes] {
        bool ok = false;
        const qint64 declared = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong(&ok);
        if (ok && declared > maxBytes) reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::readyRead, reply, [reply, maxBytes] {
        if (reply->bytesAvailable() > maxBytes) reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::redirected, reply, [reply, allow](const QUrl& target) {
        const bool downgrade = reply->url().scheme() == QLatin1String("https") && target.scheme() != QLatin1String("https");
        if (!downgrade && allow(target)) emit reply->redirectAllowed();
        else reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::downloadProgress, reply, [reply, maxBytes](qint64 received, qint64 total) {
        if (received > maxBytes || total > maxBytes) reply->abort();
    });
    return reply;
}

QNetworkReply* getGuarded(QNetworkAccessManager& net, const QUrl& url, qint64 maxBytes,
                          const std::function<bool(const QUrl&)>& allow)
{
    if (!allow(url)) return nullptr;
    return startGuarded(net, QNetworkRequest{url}, maxBytes, allow);
}

QNetworkReply* getUntrusted(QNetworkAccessManager& net, const QString& url, qint64 maxBytes)
{
    QHostAddress address;
    if (!resolveSafeDownloadUrl(url, &address)) return nullptr;
    // DNS rebinding: https needs no pinning -- a rebound name fails certificate validation before
    // any request is sent. Plain http is pinned to the checked address (pinnedRequest). Qt follows
    // a redirect by name without our pinning, so an http redirect is only followed to a checked
    // literal address; https redirect targets are checked by name like the first URL.
    const auto allowRedirect = [](const QUrl& target) {
        if (target.scheme() == QLatin1String("http") && QHostAddress(target.host()).isNull()) return false;
        return isSafeDownloadUrl(target.toString());
    };
    return startGuarded(net, pinnedRequest(QUrl(url.trimmed()), address), maxBytes, allowRedirect);
}

bool hasMcpConsent()
{
    const QSettings s;
    return s.value(QStringLiteral("ai/mcpConsent"), false).toBool()
        && s.value(QStringLiteral("ai/mcpEnabled"), false).toBool();
}

bool deviceMatchesSha256(QIODevice& device, const QString& expectedHex)
{
    static const QRegularExpression digest(QStringLiteral("^[0-9a-fA-F]{64}$"));
    if (expectedHex.size() != 64 || !digest.match(expectedHex).hasMatch()) return false;
    if (!device.isReadable()) return false;
    if (!device.isSequential() && !device.seek(0)) return false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&device)) return false;
    return QString::fromLatin1(hash.result().toHex()).compare(expectedHex, Qt::CaseInsensitive) == 0;
}

bool parseSha256Sums(const QByteArray& sums, const QString& assetName, QString* hex)
{
    if (hex) hex->clear();
    if (assetName.isEmpty()) return false;
    static const QRegularExpression digest(QStringLiteral("^[0-9a-fA-F]{64}$"));
    const QStringList lines = QString::fromUtf8(sums).split(QLatin1Char('\n'));
    for (const QString& raw : lines) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
        const QStringList cols = line.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
        if (cols.size() < 2) continue;
        // Both the classic "hash  file" and binary-mode "hash *file" forms are accepted, as is
        // a directory prefix before the file name.
        QString file = cols.last().trimmed();
        while (file.startsWith(QLatin1Char('*'))) file.remove(0, 1);
        if (QFileInfo(file).fileName().compare(assetName, Qt::CaseInsensitive) != 0) continue;
        const QString h = cols.first().trimmed();
        if (h.size() != 64 || !digest.match(h).hasMatch()) return false;
        if (hex) *hex = h.toLower();
        return true;
    }
    return false;
}

bool isAllowedUpdateHost(const QUrl& url)
{
    if (url.scheme() != QLatin1String("https")) return false;
    static const QStringList hosts{
        QStringLiteral("github.com"),
        QStringLiteral("api.github.com"),
        QStringLiteral("objects.githubusercontent.com"),
        QStringLiteral("github-releases.githubusercontent.com"),
        QStringLiteral("release-assets.githubusercontent.com")
    };
    return hosts.contains(url.host(), Qt::CaseInsensitive);
}

} // namespace SecurityHelpers
