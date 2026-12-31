// Phase 1: safe ZIP installation, traversal/size caps, duplicate id, rollback.

#include "plugins/PluginInstaller.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtCore/private/qzipreader_p.h>
#include <QtCore/private/qzipwriter_p.h>

#include <cstdio>

using namespace charonos::plugins;

namespace {

int g_failures = 0;

void check(bool condition, const char* what)
{
    if (!condition) {
        std::printf("FAIL  %s\n", what);
        ++g_failures;
    }
}

const char* kManifest = R"({"id":"demo-plugin","name":"Demo","version":"1.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"demo_plugin:activate","permissions":["read_metadata"]})";

QByteArray manifestFor(const QString& id, const QString& version = QStringLiteral("1.0.0"))
{
    return QString(kManifest).replace(QStringLiteral("demo-plugin"), id).replace(QStringLiteral("1.0.0"), version).toUtf8();
}

bool makeZip(const QString& path, const QList<QPair<QString, QByteArray>>& files)
{
    QZipWriter writer(path);
    if (writer.status() != QZipWriter::NoError) return false;
    for (const auto& file : files) writer.addFile(file.first, file.second);
    writer.close();
    return QFile::exists(path);
}

void put16(QByteArray& out, quint16 value)
{
    out.append(char(value & 0xff));
    out.append(char((value >> 8) & 0xff));
}

void put32(QByteArray& out, quint32 value)
{
    out.append(char(value & 0xff));
    out.append(char((value >> 8) & 0xff));
    out.append(char((value >> 16) & 0xff));
    out.append(char((value >> 24) & 0xff));
}

quint32 crc32(const QByteArray& data)
{
    static quint32 table[256];
    static bool ready = false;
    if (!ready) {
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = true;
    }
    quint32 c = 0xffffffffu;
    for (const char byte : data) c = table[(c ^ quint8(byte)) & 0xff] ^ (c >> 8);
    return c ^ 0xffffffffu;
}

// QZipWriter sanitizes names, so malicious archives are written raw here.
bool makeRawZip(const QString& path, const QList<QPair<QString, QByteArray>>& files)
{
    QByteArray out;
    QList<QPair<QByteArray, quint32>> locals;
    quint32 offset = 0;
    for (const auto& file : files) {
        const QByteArray name = file.first.toUtf8();
        const QByteArray data = file.second;
        const quint32 crc = crc32(data);
        QByteArray header;
        put32(header, 0x04034b50);
        put16(header, 20);
        put16(header, 0);
        put16(header, 0);
        put16(header, 0);
        put16(header, 0);
        put32(header, crc);
        put32(header, quint32(data.size()));
        put32(header, quint32(data.size()));
        put16(header, quint16(name.size()));
        put16(header, 0);
        header.append(name);
        header.append(data);
        locals.append({ name, crc });
        out.append(header);
        offset += quint32(header.size());
    }
    const quint32 centralOffset = offset;
    QByteArray central;
    for (const auto& local : locals) {
        const QByteArray& name = local.first;
        const quint32 crc = local.second;
        put32(central, 0x02014b50);
        put16(central, 20);
        put16(central, 20);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, crc);
        put32(central, 0);
        put32(central, 0);
        put16(central, quint16(name.size()));
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, 0);
        put32(central, 0);
        central.append(name);
    }
    // Fix local offsets and sizes now that all locals are known.
    // Rebuild central with correct offsets (kept simple for the small test archives).
    central.clear();
    offset = 0;
    for (const auto& file : files) {
        const QByteArray name = file.first.toUtf8();
        const QByteArray data = file.second;
        const quint32 crc = crc32(data);
        put32(central, 0x02014b50);
        put16(central, 20);
        put16(central, 20);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, crc);
        put32(central, quint32(data.size()));
        put32(central, quint32(data.size()));
        put16(central, quint16(name.size()));
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, 0);
        put32(central, offset);
        central.append(name);
        offset += quint32(30 + name.size() + data.size());
    }
    out.append(central);
    QByteArray end;
    put32(end, 0x06054b50);
    put16(end, 0);
    put16(end, 0);
    put16(end, quint16(files.size()));
    put16(end, quint16(files.size()));
    put32(end, quint32(central.size()));
    put32(end, centralOffset);
    put16(end, 0);
    out.append(end);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    file.write(out);
    return true;
}

QString installError(PluginInstaller& installer, const QString& archive, const QString& userDir,
                     bool replace = false)
{
    QString error;
    installer.install(archive, userDir, &error, replace);
    return error;
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir root;
    if (!root.isValid()) return 1;
    const QString userDir = root.filePath(QStringLiteral("user"));
    QDir().mkpath(userDir);

    const QString validArchive = root.filePath(QStringLiteral("valid.chplugin"));
    check(makeZip(validArchive,
                  { { QStringLiteral("manifest.json"), QByteArray(kManifest) },
                    { QStringLiteral("python/demo_plugin.py"), QByteArray("def activate():\n    pass\n") } }),
          "valid archive is created");

    PluginInstaller installer;
    QString error;
    check(installer.install(validArchive, userDir, &error), "valid plugin installs");
    check(QFile::exists(QDir(userDir).filePath(QStringLiteral("demo-plugin/manifest.json"))),
          "manifest extracted");
    check(QFile::exists(QDir(userDir).filePath(QStringLiteral("demo-plugin/python/demo_plugin.py"))),
          "python file extracted");

    error.clear();
    check(!installer.install(validArchive, userDir, &error), "duplicate id is rejected");
    check(error.contains(QStringLiteral("already installed"), Qt::CaseInsensitive),
          "duplicate id error is clear");
    error.clear();
    check(installer.install(validArchive, userDir, &error, true), "replace update succeeds");

    const QString zipArchive = root.filePath(QStringLiteral("demo.zip"));
    check(makeZip(zipArchive,
                  { { QStringLiteral("manifest.json"), manifestFor(QStringLiteral("zip-plugin")) },
                    { QStringLiteral("python/demo_plugin.py"), QByteArray("def activate():\n    pass\n") } }),
          "zip archive is created");
    error.clear();
    check(installer.install(zipArchive, userDir, &error), "zip plugin installs directly");
    check(QFile::exists(QDir(userDir).filePath(QStringLiteral("zip-plugin/manifest.json"))),
          "zip plugin manifest extracted");

    const QString traversal = root.filePath(QStringLiteral("traversal.chplugin"));
    check(makeRawZip(traversal,
                  { { QStringLiteral("manifest.json"), manifestFor(QStringLiteral("traversal-plugin")) },
                    { QStringLiteral("../evil.txt"), QByteArray("bad") } }),
          "traversal archive is created");
    error = installError(installer, traversal, userDir);
    check(!PluginInstaller::safeRelativePath(QStringLiteral("../evil.txt")), "safeRelativePath rejects parent segments");
    check(!QFile::exists(root.filePath(QStringLiteral("evil.txt"))), "no file escapes the root");
    // Raw names are checked: a traversal entry refuses the whole archive (it is no longer
    // silently relocated the way QZipReader rewrites "../evil.txt" to "evil.txt").
    check(error.contains(QStringLiteral("Unsafe ZIP path")), "traversal archive is refused");
    check(!QFileInfo::exists(QDir(userDir).filePath(QStringLiteral("traversal-plugin"))),
          "nothing of the traversal archive is installed");

    // Lying size: 4 MB of zeros whose local and central headers claim 1000 bytes. QZipReader
    // would inflate all of it (and keep doubling its buffer); the bounded reader stops at 1000.
    {
        const QString lying = root.filePath(QStringLiteral("lying.chplugin"));
        check(makeZip(lying, { { QStringLiteral("manifest.json"), manifestFor(QStringLiteral("lying-plugin")) },
                               { QStringLiteral("big.bin"), QByteArray(4 << 20, '\0') } }),
              "lying-size archive is created");
        QFile f(lying);
        QByteArray bytes;
        if (f.open(QIODevice::ReadOnly)) bytes = f.readAll();
        f.close();
        int patched = 0;
        auto patchSizes = [&](const QByteArray& sig, int nameLenAt, int nameAt, int sizeAt) {
            for (qsizetype i = bytes.indexOf(sig); i >= 0; i = bytes.indexOf(sig, i + 4)) {
                const int n = uchar(bytes[i + nameLenAt]) | (uchar(bytes[i + nameLenAt + 1]) << 8);
                if (bytes.mid(i + nameAt, n) != "big.bin") continue;
                const quint32 lie = 1000;
                for (int b = 0; b < 4; ++b) bytes[i + sizeAt + b] = char((lie >> (8 * b)) & 0xff);
                ++patched;
            }
        };
        patchSizes(QByteArray("PK\x03\x04", 4), 26, 30, 22);
        patchSizes(QByteArray("PK\x01\x02", 4), 28, 46, 24);
        check(patched == 2, "lying-size headers are patched");
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(bytes);
        f.close();
        error = installError(installer, lying, userDir);
        check(error.contains(QStringLiteral("larger than its header")), "an entry larger than its header is refused");
        check(!QFileInfo::exists(QDir(userDir).filePath(QStringLiteral("lying-plugin"))), "nothing of the lying archive is installed");
    }

    const QString absolute = root.filePath(QStringLiteral("absolute.chplugin"));
    check(makeRawZip(absolute,
                  { { QStringLiteral("manifest.json"), manifestFor(QStringLiteral("absolute-plugin")) },
                    { QStringLiteral("C:/evil.txt"), QByteArray("bad") } }),
          "absolute archive is created");
    error = installError(installer, absolute, userDir);
    check(!PluginInstaller::safeRelativePath(QStringLiteral("C:/evil.txt")), "safeRelativePath rejects absolute paths");
    check(!QFile::exists(QStringLiteral("C:/evil.txt")), "no absolute file is written");

    PluginInstaller::Limits limits;
    limits.maxFileBytes = 1024;
    limits.maxTotalBytes = 2048;
    limits.maxEntries = 100;
    PluginInstaller capped(limits);
    const QString large = root.filePath(QStringLiteral("large.chplugin"));
    check(makeRawZip(large,
                  { { QStringLiteral("manifest.json"), manifestFor(QStringLiteral("large-plugin")) },
                    { QStringLiteral("big.bin"), QByteArray(2048, 'x') } }),
          "large archive is created");
    error = installError(capped, large, userDir);
    check(error.contains(QStringLiteral("too large"), Qt::CaseInsensitive), "size cap is enforced");

    const QString duplicate = root.filePath(QStringLiteral("duplicate.chplugin"));
    check(makeRawZip(duplicate,
                  { { QStringLiteral("manifest.json"), manifestFor(QStringLiteral("duplicate-plugin")) },
                    { QStringLiteral("a.txt"), QByteArray("one") },
                    { QStringLiteral("a.txt"), QByteArray("two") } }),
          "duplicate-entry archive is created");
    error = installError(installer, duplicate, userDir);
    check(error.contains(QStringLiteral("Duplicate ZIP entry"), Qt::CaseInsensitive),
          "duplicate ZIP entry is rejected");

    const QString update = root.filePath(QStringLiteral("update.chplugin"));
    const char* updateManifest = R"({"id":"demo-plugin","name":"Demo","version":"2.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"demo_plugin:activate","permissions":["read_metadata"]})";
    check(makeZip(update,
                  { { QStringLiteral("manifest.json"), QByteArray(updateManifest) } }),
          "update archive is created");
    error.clear();
    check(installer.install(update, userDir, &error, true), "same-id update succeeds");
    check(QFile::exists(QDir(userDir).filePath(QStringLiteral("demo-plugin/manifest.json"))),
          "updated plugin is present");

    const QString badUpdate = root.filePath(QStringLiteral("bad-update.chplugin"));
    check(makeZip(badUpdate,
                  { { QStringLiteral("manifest.json"), QByteArray("{bad json") } }),
          "malformed update archive is created");
    error = installError(installer, badUpdate, userDir, true);
    check(error.contains(QStringLiteral("manifest.json is invalid"), Qt::CaseInsensitive),
          "malformed update is rejected");
    check(QFile::exists(QDir(userDir).filePath(QStringLiteral("demo-plugin/manifest.json"))),
          "previous plugin survives a failed update");

    if (g_failures == 0) {
        std::printf("plugin_installer_test: PASS\n");
        return 0;
    }
    std::printf("plugin_installer_test: %d failure(s)\n", g_failures);
    return 1;
}