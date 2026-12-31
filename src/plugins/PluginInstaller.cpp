#include "plugins/PluginInstaller.h"

#include "plugins/PluginManifest.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <QtZlib/zlib.h>

#include <algorithm>

namespace charonos::plugins {
namespace {

bool hasParentSegment(const QString& path)
{
    QString normalized = path;
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
    for (const QString& part : normalized.split(QLatin1Char('/'), Qt::SkipEmptyParts))
        if (part == QLatin1String("..")) return true;
    return false;
}

// Minimal, bounded ZIP reader for plugin archives. QZipReader is not used for extraction: it
// silently rewrites names (strips leading "../" and "/", so a traversal entry is relocated instead
// of refused) and fileData() trusts the header's uncompressed size, doubling its buffer until the
// real data fits -- a 1 MB archive whose header claims 1 KB can inflate to gigabytes before any
// size check runs. Here the central directory is read as-is, sizes are cross-checked, and each
// entry is inflated in chunks that stop as soon as it exceeds its declared size or the cap.
struct ZipEntry {
    QString name;  // raw name from the central directory
    quint16 madeBy = 0;
    quint16 flags = 0;
    quint16 method = 0;
    quint32 crc = 0;
    quint32 compressedSize = 0;
    quint32 size = 0;
    quint32 externalAttr = 0;
    quint32 localOffset = 0;
    bool isDir() const { return name.endsWith(QLatin1Char('/')) || name.endsWith(QLatin1Char('\\')); }
    bool isSymLink() const { return (madeBy >> 8) == 3 && ((externalAttr >> 16) & 0170000) == 0120000; }
};

quint16 le16(const char* p)
{
    const auto* u = reinterpret_cast<const uchar*>(p);
    return quint16(u[0] | (u[1] << 8));
}

quint32 le32(const char* p)
{
    const auto* u = reinterpret_cast<const uchar*>(p);
    return quint32(u[0]) | (quint32(u[1]) << 8) | (quint32(u[2]) << 16) | (quint32(u[3]) << 24);
}

class ZipArchive {
public:
    bool open(const QString& path, int maxEntries, QString* error)
    {
        auto fail = [error](const QString& m) {
            if (error) *error = m;
            return false;
        };
        m_file.setFileName(path);
        if (!m_file.open(QIODevice::ReadOnly)) return fail(QStringLiteral("Cannot read ZIP archive"));
        const qint64 fileSize = m_file.size();
        if (fileSize < 22) return fail(QStringLiteral("Cannot read ZIP archive"));
        // End of central directory: last 22 bytes + up to 64 KB comment.
        const qint64 tailSize = std::min<qint64>(fileSize, 22 + 0xFFFF);
        m_file.seek(fileSize - tailSize);
        const QByteArray tail = m_file.read(tailSize);
        qsizetype eocd = -1;
        for (qsizetype i = tail.size() - 22; i >= 0; --i)
            if (le32(tail.constData() + i) == 0x06054b50u) {
                eocd = i;
                break;
            }
        if (eocd < 0) return fail(QStringLiteral("Cannot read ZIP archive"));
        const char* e = tail.constData() + eocd;
        const quint16 disk = le16(e + 4), cdDisk = le16(e + 6), onDisk = le16(e + 8), total = le16(e + 10);
        const quint32 cdSize = le32(e + 12), cdOffset = le32(e + 16);
        if (total == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu)
            return fail(QStringLiteral("ZIP64 archives are not supported"));
        if (disk != 0 || cdDisk != 0 || onDisk != total) return fail(QStringLiteral("Multi-part ZIP archives are not supported"));
        if (total == 0) return fail(QStringLiteral("Archive is empty"));
        if (total > maxEntries) return fail(QStringLiteral("Too many ZIP entries"));
        m_cdEnd = fileSize - tailSize + eocd;
        if (qint64(cdOffset) + cdSize > m_cdEnd) return fail(QStringLiteral("Corrupt ZIP central directory"));
        m_file.seek(cdOffset);
        const QByteArray cd = m_file.read(cdSize);
        if (cd.size() != qsizetype(cdSize)) return fail(QStringLiteral("Corrupt ZIP central directory"));
        qsizetype pos = 0;
        for (int i = 0; i < total; ++i) {
            if (pos + 46 > cd.size() || le32(cd.constData() + pos) != 0x02014b50u)
                return fail(QStringLiteral("Corrupt ZIP central directory"));
            const char* c = cd.constData() + pos;
            ZipEntry entry;
            entry.madeBy = le16(c + 4);
            entry.flags = le16(c + 8);
            entry.method = le16(c + 10);
            entry.crc = le32(c + 16);
            entry.compressedSize = le32(c + 20);
            entry.size = le32(c + 24);
            const quint16 nameLen = le16(c + 28), extraLen = le16(c + 30), commentLen = le16(c + 32);
            entry.externalAttr = le32(c + 38);
            entry.localOffset = le32(c + 42);
            if (pos + 46 + nameLen + extraLen + commentLen > cd.size())
                return fail(QStringLiteral("Corrupt ZIP central directory"));
            if (entry.size == 0xFFFFFFFFu || entry.compressedSize == 0xFFFFFFFFu || entry.localOffset == 0xFFFFFFFFu)
                return fail(QStringLiteral("ZIP64 archives are not supported"));
            const QByteArray rawName(c + 46, nameLen);
            entry.name = (entry.flags & 0x0800) ? QString::fromUtf8(rawName) : QString::fromLatin1(rawName);
            m_entries.append(entry);
            pos += 46 + nameLen + extraLen + commentLen;
        }
        return true;
    }

    const QList<ZipEntry>& entries() const { return m_entries; }

    const ZipEntry* find(const QString& name) const
    {
        for (const ZipEntry& e : m_entries)
            if (e.name == name) return &e;
        return nullptr;
    }

    // Reads one entry, never producing more than min(declared size, cap) bytes.
    bool read(const ZipEntry& entry, qint64 cap, QByteArray* out, QString* error)
    {
        auto fail = [error](const QString& m) {
            if (error) *error = m;
            return false;
        };
        out->clear();
        if (entry.flags & 0x0001) return fail(QStringLiteral("Encrypted ZIP entries are not supported"));
        if (qint64(entry.size) > cap) return fail(QStringLiteral("ZIP entry is too large"));
        if (!m_file.seek(entry.localOffset)) return fail(QStringLiteral("Corrupt ZIP entry"));
        const QByteArray local = m_file.read(30);
        if (local.size() != 30 || le32(local.constData()) != 0x04034b50u) return fail(QStringLiteral("Corrupt ZIP entry"));
        const qint64 dataStart = qint64(entry.localOffset) + 30 + le16(local.constData() + 26) + le16(local.constData() + 28);
        if (dataStart + entry.compressedSize > m_cdEnd) return fail(QStringLiteral("Corrupt ZIP entry"));
        m_file.seek(dataStart);

        if (entry.method == 0) {  // stored
            if (entry.compressedSize != entry.size) return fail(QStringLiteral("Corrupt ZIP entry"));
            *out = m_file.read(entry.size);
            if (out->size() != qsizetype(entry.size)) return fail(QStringLiteral("Corrupt ZIP entry"));
        } else if (entry.method == 8) {  // deflate, streamed with a hard output bound
            z_stream zs{};
            if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return fail(QStringLiteral("Cannot inflate ZIP entry"));
            out->reserve(qsizetype(entry.size));
            qint64 remaining = entry.compressedSize;
            QByteArray inBuf;
            char outChunk[64 * 1024];
            int rc = Z_OK;
            bool tooBig = false;
            while (rc != Z_STREAM_END) {
                if (zs.avail_in == 0) {
                    if (remaining <= 0) break;
                    inBuf = m_file.read(std::min<qint64>(remaining, 64 * 1024));
                    if (inBuf.isEmpty()) break;
                    remaining -= inBuf.size();
                    zs.next_in = reinterpret_cast<Bytef*>(inBuf.data());
                    zs.avail_in = uInt(inBuf.size());
                }
                zs.next_out = reinterpret_cast<Bytef*>(outChunk);
                zs.avail_out = sizeof(outChunk);
                rc = inflate(&zs, Z_NO_FLUSH);
                if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) break;
                const qsizetype produced = qsizetype(sizeof(outChunk) - zs.avail_out);
                if (out->size() + produced > qsizetype(entry.size)) {
                    tooBig = true;  // more data than the header declared: refuse, don't keep inflating
                    break;
                }
                out->append(outChunk, produced);
                if (rc == Z_BUF_ERROR && zs.avail_in == 0 && remaining <= 0) break;
            }
            inflateEnd(&zs);
            if (tooBig) {
                out->clear();
                return fail(QStringLiteral("ZIP entry is larger than its header declares"));
            }
            if (rc != Z_STREAM_END || out->size() != qsizetype(entry.size)) {
                out->clear();
                return fail(QStringLiteral("Corrupt ZIP entry"));
            }
        } else {
            return fail(QStringLiteral("Unsupported ZIP compression method"));
        }
        const quint32 crc = quint32(crc32(0L, reinterpret_cast<const Bytef*>(out->constData()), uInt(out->size())));
        if (crc != entry.crc) {
            out->clear();
            return fail(QStringLiteral("ZIP entry checksum mismatch"));
        }
        return true;
    }

private:
    QFile m_file;
    QList<ZipEntry> m_entries;
    qint64 m_cdEnd = 0;
};

}  // namespace

PluginInstaller::PluginInstaller(Limits limits)
    : m_limits(limits)
{
}

bool PluginInstaller::safeRelativePath(const QString& name, QString* cleaned)
{
    if (name.isEmpty() || name.size() > 4096) return false;
    if (name.contains(QLatin1Char('\0'))) return false;
    if (name.startsWith(QLatin1String("\\\\")) || name.startsWith(QLatin1String("//"))) return false;
    if (QDir::isAbsolutePath(name)) return false;
    static const QRegularExpression drive(QStringLiteral("^[A-Za-z]:"));
    if (drive.match(name).hasMatch()) return false;
    QString normalized = name;
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (hasParentSegment(normalized)) return false;
    const QString clean = QDir::cleanPath(normalized);
    if (clean.isEmpty() || clean == QLatin1String(".") || clean == QLatin1String("..") ||
        clean.startsWith(QLatin1String("../")))
        return false;
    // Reject Windows reserved device names (CON, PRN, AUX, NUL, COM1-9, LPT1-9),
    // with or without an extension, case-insensitively. Such names cannot be
    // created as files and can be abused for path-confusion attacks.
    static const QStringList reservedDevices{
        QStringLiteral("CON"),  QStringLiteral("PRN"), QStringLiteral("AUX"), QStringLiteral("NUL"),
        QStringLiteral("COM1"), QStringLiteral("COM2"), QStringLiteral("COM3"), QStringLiteral("COM4"),
        QStringLiteral("COM5"), QStringLiteral("COM6"), QStringLiteral("COM7"), QStringLiteral("COM8"),
        QStringLiteral("COM9"), QStringLiteral("LPT1"), QStringLiteral("LPT2"), QStringLiteral("LPT3"),
        QStringLiteral("LPT4"), QStringLiteral("LPT5"), QStringLiteral("LPT6"), QStringLiteral("LPT7"),
        QStringLiteral("LPT8"), QStringLiteral("LPT9")
    };
    const QString base = clean.section(QLatin1Char('.'), 0, 0);
    if (reservedDevices.contains(base, Qt::CaseInsensitive)) return false;
    if (cleaned) *cleaned = clean;
    return true;
}

bool PluginInstaller::readManifest(const QString& archivePath, PluginManifest* manifest, QString* error)
{
    // Runs for every package in packages/ when the Plugin Manager opens (before any consent),
    // so it must be bounded: at most Limits{}.maxEntries entries and a 1 MB manifest.
    ZipArchive zip;
    if (!zip.open(archivePath, Limits{}.maxEntries, error)) return false;
    const ZipEntry* entry = zip.find(QStringLiteral("manifest.json"));
    if (!entry) {
        if (error) *error = QStringLiteral("manifest.json is missing");
        return false;
    }
    QByteArray data;
    if (!zip.read(*entry, 1 << 20, &data, error)) return false;
    if (data.isEmpty()) {
        if (error) *error = QStringLiteral("manifest.json is missing");
        return false;
    }
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(data, &parseError);
    if (!document.isObject()) {
        if (error) *error = parseError.errorString();
        return false;
    }
    QString manifestError;
    const PluginManifest parsed = PluginManifest::fromJson(document.object(), &manifestError);
    if (!parsed.id.isEmpty() && manifest) *manifest = parsed;
    if (error) *error = manifestError;
    return !parsed.id.isEmpty();
}
bool PluginInstaller::install(const QString& archivePath, const QString& userDir, QString* error,
                              bool replace, QString* installedId)
{
    auto fail = [error](const QString& message) {
        if (error) *error = message;
        return false;
    };
    QFileInfo archiveInfo(archivePath);
    if (!archiveInfo.isFile()) return fail(QStringLiteral("Archive not found"));
    QDir userRoot(userDir);
    if (!userRoot.exists() && !QDir().mkpath(userDir)) return fail(QStringLiteral("Cannot create plugin directory"));

    ZipArchive zip;
    QString zipError;
    if (!zip.open(archivePath, m_limits.maxEntries, &zipError)) return fail(zipError);
    const QList<ZipEntry>& entries = zip.entries();

    QSet<QString> names;
    qint64 total = 0;
    for (const ZipEntry& entry : entries) {
        QString clean;
        if (entry.isSymLink()) return fail(QStringLiteral("Symlink ZIP entries are not allowed"));
        // Raw names: a traversal entry is refused, never relocated.
        QString name = entry.name;
        if (entry.isDir()) name.chop(1);
        if (!safeRelativePath(name, &clean)) return fail(QStringLiteral("Unsafe ZIP path: ") + entry.name);
        if (names.contains(clean.toLower())) return fail(QStringLiteral("Duplicate ZIP entry: ") + clean);
        names.insert(clean.toLower());  // case-insensitive: "A.py" and "a.py" are one file on Windows
        const qint64 size = entry.size;
        if (size > m_limits.maxFileBytes) return fail(QStringLiteral("ZIP entry is too large"));
        total += size;
        if (total > m_limits.maxTotalBytes) return fail(QStringLiteral("Archive is too large"));
    }
    const ZipEntry* manifestEntry = zip.find(QStringLiteral("manifest.json"));
    if (!manifestEntry) return fail(QStringLiteral("manifest.json is missing at the archive root"));

    QByteArray manifestData;
    if (!zip.read(*manifestEntry, std::min<qint64>(m_limits.maxFileBytes, 1 << 20), &manifestData, &zipError))
        return fail(zipError);
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(manifestData, &parseError);
    if (!document.isObject())
        return fail(QStringLiteral("manifest.json is invalid: ") + parseError.errorString());
    QString manifestError;
    const PluginManifest manifest = PluginManifest::fromJson(document.object(), &manifestError);
    if (manifest.id.isEmpty()) return fail(QStringLiteral("Invalid manifest: ") + manifestError);

    const QString target = userRoot.filePath(manifest.id);
    const QFileInfo targetInfo(target);
    if (targetInfo.exists()) {
        QString existingError;
        const PluginManifest existing =
            PluginManifest::fromFile(QDir(target).filePath(QStringLiteral("manifest.json")), &existingError);
        if (existing.id.isEmpty() || existing.id != manifest.id)
            return fail(QStringLiteral("Plugin id already installed: ") + manifest.id);
        if (!replace) return fail(QStringLiteral("Plugin id already installed: ") + manifest.id);
    }

    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMddHHmmssZZZ"));
    const QString staging = userRoot.filePath(QStringLiteral(".staging-") + manifest.id + QStringLiteral("-") +
                                              QUuid::createUuid().toString(QUuid::WithoutBraces));
    const QString backup = userRoot.filePath(QStringLiteral(".backup-") + manifest.id + QStringLiteral("-") + stamp);
    QDir stagingDir(staging);
    if (!QDir().mkpath(staging)) return fail(QStringLiteral("Cannot create staging directory"));

    for (const ZipEntry& entry : entries) {
        QString clean;
        QString name = entry.name;
        if (entry.isDir()) name.chop(1);
        if (entry.isSymLink() || !safeRelativePath(name, &clean)) {
            QDir(staging).removeRecursively();
            return fail(QStringLiteral("Unsafe ZIP path: ") + entry.name);
        }
        const QString destination = stagingDir.filePath(clean);
        if (entry.isDir()) {
            if (!QDir().mkpath(destination)) {
                QDir(staging).removeRecursively();
                return fail(QStringLiteral("Cannot create directory"));
            }
            continue;
        }
        QByteArray data;
        if (!zip.read(entry, m_limits.maxFileBytes, &data, &zipError)) {
            QDir(staging).removeRecursively();
            return fail(zipError);
        }
        QFileInfo info(destination);
        if (!QDir().mkpath(info.absolutePath())) {
            QDir(staging).removeRecursively();
            return fail(QStringLiteral("Cannot create directory"));
        }
        QFile file(destination);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QDir(staging).removeRecursively();
            return fail(QStringLiteral("Cannot write extracted file"));
        }
        file.write(data);
        file.close();
    }

    QString stagedError;
    const PluginManifest staged = PluginManifest::fromFile(stagingDir.filePath(QStringLiteral("manifest.json")), &stagedError);
    if (staged.id.isEmpty() || staged.id != manifest.id || staged.version != manifest.version) {
        QDir(staging).removeRecursively();
        return fail(QStringLiteral("Staged manifest does not match: ") + stagedError);
    }

    bool moved = false;
    if (targetInfo.exists()) {
        QFile::remove(backup);
        if (!QDir().rename(target, backup)) {
            QDir(staging).removeRecursively();
            return fail(QStringLiteral("Cannot move the previous plugin aside"));
        }
        if (!QDir().rename(staging, target)) {
            QDir().rename(backup, target);
            QDir(staging).removeRecursively();
            return fail(QStringLiteral("Cannot install the new plugin; previous version restored"));
        }
        QDir(backup).removeRecursively();
        moved = true;
    } else {
        if (!QDir().rename(staging, target)) {
            QDir(staging).removeRecursively();
            return fail(QStringLiteral("Cannot install the plugin"));
        }
        moved = true;
    }
    if (!moved) QDir(staging).removeRecursively();
    if (installedId) *installedId = manifest.id;
    return true;
}

}  // namespace charonos::plugins