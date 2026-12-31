#pragma once

#include <QByteArray>
#include <QString>
#include <QNetworkRequest>
#include <QUrl>

#include <functional>

class QHostAddress;
class QIODevice;
class QNetworkAccessManager;
class QNetworkReply;

// Small, dependency-free helpers shared by the security-sensitive code paths. Keeping them in
// one place lets the console regression tests exercise the exact logic the application uses.
namespace SecurityHelpers {

// True only for a non-empty http/https URL with a host, no credentials and no control characters.
// A leading '-' is rejected so the value can never be parsed as an option by an external tool.
bool isSafeDownloadUrl(const QString& text);

// isSafeDownloadUrl() that also returns the checked address (a literal host, or the resolved
// address preferring IPv4) so the request can be pinned to it.
bool resolveSafeDownloadUrl(const QString& text, QHostAddress* address);

// For plain http only: the request goes to `address` with the original name in the Host header,
// so DNS rebinding between the check and the request cannot redirect it. https is unchanged.
QNetworkRequest pinnedRequest(const QUrl& url, const QHostAddress& address);

// Images named by untrusted metadata (video thumbnails) are capped at this size.
constexpr qint64 kMaxUntrustedImageBytes = qint64(8) * 1024 * 1024;

// GET an untrusted http(s) URL, e.g. a thumbnail named by video metadata. The URL and every
// redirect target must pass isSafeDownloadUrl() *before* a request is sent to it, an https URL
// may not redirect to http, and the body is capped at `maxBytes`. Returns nullptr when the URL is
// refused; a refused redirect or an oversized body finishes the reply with an error.
QNetworkReply* getUntrusted(QNetworkAccessManager& net, const QString& url, qint64 maxBytes);

// Starts a GET with the redirect, size and timeout guards of getUntrusted(); `allow` checks every
// redirect target before anything is sent to it.
QNetworkReply* startGuarded(QNetworkAccessManager& net, QNetworkRequest request, qint64 maxBytes,
                            const std::function<bool(const QUrl&)>& allow);

// getUntrusted() with the URL check supplied by the caller (tests use a loopback allowlist).
QNetworkReply* getGuarded(QNetworkAccessManager& net, const QUrl& url, qint64 maxBytes,
                          const std::function<bool(const QUrl&)>& allow);

// The user-facing MCP toggle (both the explicit consent and the enabled flag) must be set.
bool hasMcpConsent();

// SHA-256 of the bytes currently in `device`, compared to a hex digest. The device must be
// readable (a WriteOnly QFile cannot be hashed). Returns false on any error.
bool deviceMatchesSha256(QIODevice& device, const QString& expectedHex);

// Extracts the SHA-256 hex digest for `assetName` from a SHA256SUMS file. A malformed or missing
// entry fails closed: no digest is returned. Accepts the standard "hash  file" and "hash *file"
// forms, including a path prefix before the file name.
bool parseSha256Sums(const QByteArray& sums, const QString& assetName, QString* hex);

// Redirect target allowlist for the one-click updater (release API / asset hosts only).
bool isAllowedUpdateHost(const QUrl& url);

} // namespace SecurityHelpers
