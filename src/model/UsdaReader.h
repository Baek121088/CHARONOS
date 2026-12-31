#pragma once

// A reader for text USD (.usda) as Maya's mayaUSD writes it: the prim tree with its attributes
// (default values and timeSamples, kept as text and parsed on demand), relationships and
// connections. No composition (references / payloads / sublayers / variants are skipped and
// reported), which a single exported file does not need.

#include <QByteArray>
#include <QHash>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>

namespace usda {

struct Attribute {
    QString typeName;               // "point3f[]", "matrix4d", "token", ...
    bool hasDefault = false;
    QByteArray value;               // the default value, as written
    QMap<double, QByteArray> samples;  // timeSamples
    QStringList connections;        // .connect targets (prim paths with .property)
    QByteArray metadata;            // ( interpolation = "faceVarying" elementSize = 2 ... )

    bool isArray() const { return typeName.endsWith(QLatin1String("[]")); }
    bool animated() const { return !samples.isEmpty(); }
    // Metadata value of `key` (e.g. interpolation), unquoted; empty when absent.
    QString meta(const char* key) const;
};

struct Prim {
    QString specifier;  // def / over / class
    QString typeName;   // Mesh, Xform, Skeleton, ... (empty for typeless)
    QString name;
    QString path;       // /a/b
    QByteArray metadata;
    QHash<QString, Attribute> attributes;
    QHash<QString, QStringList> relationships;  // targets (paths)
    QVector<std::shared_ptr<Prim>> children;
    Prim* parent = nullptr;

    const Attribute* attr(const QString& n) const
    {
        auto it = attributes.constFind(n);
        return it == attributes.constEnd() ? nullptr : &it.value();
    }
    QStringList rel(const QString& n) const { return relationships.value(n); }
    QString metaToken(const char* key) const;
};

struct Stage {
    std::shared_ptr<Prim> root;  // pseudo-root ("/")
    QHash<QString, Prim*> byPath;
    double startTime = 0, endTime = 0;
    bool hasTimeRange = false;
    double timeCodesPerSecond = 24, framesPerSecond = 0;
    QString upAxis = QStringLiteral("Y");
    double metersPerUnit = 0.01;
    QString defaultPrim;
    QStringList warnings;

    Prim* find(const QString& path) const { return byPath.value(path, nullptr); }
};

bool parse(const QByteArray& text, Stage& out, QString* error = nullptr);

// ---- value parsing helpers (text -> numbers / strings) ----
// Every number in the text, in order (brackets, parentheses and commas ignored).
QVector<double> numbers(const QByteArray& text);
QVector<float> floats(const QByteArray& text);
QVector<int> ints(const QByteArray& text);
// Quoted strings / tokens of an array value: ["a", "b/c"] -> {a, b/c}.
QStringList strings(const QByteArray& text);
QString string(const QByteArray& text);  // one quoted string or token
QString asset(const QByteArray& text);   // @path@ -> path
// The parent prim path of a property path (/a/b.outputs:rgb -> /a/b) and the property name.
QString primPathOf(const QString& propertyPath);
QString propertyOf(const QString& propertyPath);

}  // namespace usda
