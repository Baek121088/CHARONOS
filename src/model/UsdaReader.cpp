#include "model/UsdaReader.h"

#include <QRegularExpression>

#include <cctype>
#include <cstdlib>

namespace usda {

namespace {

bool isIdentChar(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == ':' || c == '.' || c == '[' || c == ']' ||
           c == '!' || c == '-';
}

class Lexer {
public:
    explicit Lexer(const QByteArray& t) : s(t), n(t.size()) {}

    const QByteArray& s;
    qsizetype n;
    qsizetype i = 0;

    bool atEnd() { skipWs(); return i >= n; }
    char peek() { skipWs(); return i < n ? s[i] : '\0'; }

    void skipWs()
    {
        while (i < n) {
            const char c = s[i];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++i; continue; }
            if (c == '#') {  // comment (the #usda header is read before)
                while (i < n && s[i] != '\n') ++i;
                continue;
            }
            break;
        }
    }

    bool accept(char c)
    {
        if (peek() == c) { ++i; return true; }
        return false;
    }

    // An identifier-ish word (def, Mesh, point3f[], xformOp:translate:pivot, !invert!...).
    QByteArray word()
    {
        skipWs();
        const qsizetype b = i;
        while (i < n && isIdentChar(s[i])) ++i;
        return s.mid(b, i - b);
    }

    // A quoted string ("..", '..', """..""" or '''..'''); returns its content.
    QByteArray quoted()
    {
        skipWs();
        if (i >= n) return {};
        const char q = s[i];
        if (q != '"' && q != '\'') return {};
        const bool triple = i + 2 < n && s[i + 1] == q && s[i + 2] == q;
        if (triple) {
            const qsizetype b = i + 3;
            const QByteArray end(3, q);
            const qsizetype e = s.indexOf(end, b);
            i = e < 0 ? n : e + 3;
            return s.mid(b, (e < 0 ? n : e) - b);
        }
        QByteArray out;
        ++i;
        while (i < n && s[i] != q) {
            if (s[i] == '\\' && i + 1 < n) { out += s[i + 1]; i += 2; continue; }
            out += s[i++];
        }
        if (i < n) ++i;
        return out;
    }

    // From an opening bracket at i to its match (strings, assets and paths respected). Returns the
    // text including the brackets.
    QByteArray balanced()
    {
        skipWs();
        const qsizetype b = i;
        int depth = 0;
        while (i < n) {
            const char c = s[i];
            if (c == '"' || c == '\'') { quoted(); continue; }
            if (c == '@') {
                const qsizetype e = s.indexOf('@', i + 1);
                i = e < 0 ? n : e + 1;
                continue;
            }
            if (c == '<') {
                const qsizetype e = s.indexOf('>', i + 1);
                i = e < 0 ? n : e + 1;
                continue;
            }
            if (c == '#') { while (i < n && s[i] != '\n') ++i; continue; }
            if (c == '(' || c == '[' || c == '{') ++depth;
            else if (c == ')' || c == ']' || c == '}') {
                --depth;
                if (depth == 0) { ++i; return s.mid(b, i - b); }
            }
            ++i;
        }
        return s.mid(b);
    }

    // A value: a bracketed group, a quoted string, an asset, a path or a bare word / number.
    QByteArray value()
    {
        const char c = peek();
        if (c == '(' || c == '[' || c == '{') return balanced();
        if (c == '"' || c == '\'') {
            const qsizetype b = i;
            quoted();
            return s.mid(b, i - b);
        }
        if (c == '@' || c == '<') {
            const char end = c == '@' ? '@' : '>';
            const qsizetype b = i;
            const qsizetype e = s.indexOf(end, i + 1);
            i = e < 0 ? n : e + 1;
            return s.mid(b, i - b);
        }
        const qsizetype b = i;
        while (i < n && !std::isspace(static_cast<unsigned char>(s[i])) && s[i] != ')' && s[i] != ']' && s[i] != '}' &&
               s[i] != ',' && s[i] != '(')
            ++i;
        return s.mid(b, i - b);
    }

    void skipLine()
    {
        while (i < n && s[i] != '\n') ++i;
    }
};

QString metaValue(const QByteArray& meta, const char* key)
{
    if (meta.isEmpty()) return {};
    const QRegularExpression re(QStringLiteral(R"((?:^|[\s(])%1\s*=\s*("[^"]*"|[^\s)]+))").arg(QRegularExpression::escape(QLatin1String(key))));
    const auto m = re.match(QString::fromUtf8(meta));
    if (!m.hasMatch()) return {};
    QString v = m.captured(1);
    if (v.startsWith('"') && v.endsWith('"') && v.size() >= 2) v = v.mid(1, v.size() - 2);
    return v;
}

QStringList pathList(const QByteArray& text)
{
    QStringList out;
    qsizetype p = 0;
    while ((p = text.indexOf('<', p)) >= 0) {
        const qsizetype e = text.indexOf('>', p + 1);
        if (e < 0) break;
        out << QString::fromUtf8(text.mid(p + 1, e - p - 1));
        p = e + 1;
    }
    return out;
}

void parseLayerMetadata(const QByteArray& meta, Stage& st)
{
    bool ok = false;
    double v = metaValue(meta, "startTimeCode").toDouble(&ok);
    if (ok) { st.startTime = v; st.hasTimeRange = true; }
    v = metaValue(meta, "endTimeCode").toDouble(&ok);
    if (ok) { st.endTime = v; st.hasTimeRange = true; }
    v = metaValue(meta, "timeCodesPerSecond").toDouble(&ok);
    if (ok && v > 0) st.timeCodesPerSecond = v;
    v = metaValue(meta, "framesPerSecond").toDouble(&ok);
    if (ok && v > 0) st.framesPerSecond = v;
    v = metaValue(meta, "metersPerUnit").toDouble(&ok);
    if (ok && v > 0) st.metersPerUnit = v;
    const QString up = metaValue(meta, "upAxis");
    if (!up.isEmpty()) st.upAxis = up;
    st.defaultPrim = metaValue(meta, "defaultPrim");
    for (const char* comp : { "subLayers", "references", "payload" })
        if (meta.contains(comp)) st.warnings << QStringLiteral("%1 are not followed").arg(QLatin1String(comp));
}

bool parsePrimBody(Lexer& lx, Prim& prim, Stage& st, int depth);

bool parsePrim(Lexer& lx, const QByteArray& specifier, Prim& parent, Stage& st, int depth)
{
    auto prim = std::make_shared<Prim>();
    prim->specifier = QString::fromUtf8(specifier);
    if (lx.peek() != '"') prim->typeName = QString::fromUtf8(lx.word());
    prim->name = QString::fromUtf8(lx.quoted());
    prim->parent = &parent;
    prim->path = (parent.path == QLatin1String("/") ? QString() : parent.path) + QLatin1Char('/') + prim->name;
    if (lx.peek() == '(') prim->metadata = lx.balanced();
    if (!lx.accept('{')) return false;
    if (!parsePrimBody(lx, *prim, st, depth + 1)) return false;
    if (prim->specifier != QLatin1String("class")) {
        st.byPath.insert(prim->path, prim.get());
        parent.children.append(prim);
    }
    return true;
}

bool parsePrimBody(Lexer& lx, Prim& prim, Stage& st, int depth)
{
    if (depth > 256) return false;
    while (!lx.atEnd()) {
        if (lx.accept('}')) return true;
        const char c = lx.peek();
        if (c == ';' || c == ',') { ++lx.i; continue; }
        const qsizetype start = lx.i;
        QByteArray w = lx.word();
        if (w.isEmpty()) {  // stray token: skip the line
            lx.skipLine();
            if (lx.i == start) ++lx.i;
            continue;
        }
        if (w == "def" || w == "over" || w == "class") {
            if (!parsePrim(lx, w, prim, st, depth)) return false;
            continue;
        }
        if (w == "variantSet") {  // variantSet "name" = { ... }: not composed
            lx.quoted();
            lx.accept('=');
            if (lx.peek() == '{') lx.balanced();
            st.warnings << QStringLiteral("variant sets are not composed (%1)").arg(prim.path);
            continue;
        }
        // Property: [custom] [varying|uniform] [prepend|append|delete|add|reorder] (rel | type) name ...
        bool listOp = false;
        while (w == "custom" || w == "uniform" || w == "varying" || w == "config" || w == "prepend" || w == "append" ||
               w == "delete" || w == "add" || w == "reorder") {
            listOp = listOp || w == "delete";
            w = lx.word();
        }
        if (w == "rel") {
            const QString name = QString::fromUtf8(lx.word());
            QStringList targets;
            if (lx.accept('=')) targets = pathList(lx.value());
            if (lx.peek() == '(') lx.balanced();
            if (!listOp) prim.relationships[name] += targets;
            continue;
        }
        const QString typeName = QString::fromUtf8(w);
        QString name = QString::fromUtf8(lx.word());
        if (name.isEmpty()) { lx.skipLine(); continue; }
        enum { Default, Samples, Connect } kind = Default;
        if (name.endsWith(QLatin1String(".timeSamples"))) { kind = Samples; name.chop(12); }
        else if (name.endsWith(QLatin1String(".connect"))) { kind = Connect; name.chop(8); }
        Attribute& a = prim.attributes[name];
        if (a.typeName.isEmpty()) a.typeName = typeName;
        if (lx.accept('=')) {
            const QByteArray v = lx.value();
            if (kind == Samples) {
                // { t: value, t: value, ... }
                Lexer in(v);
                in.accept('{');
                while (!in.atEnd() && !in.accept('}')) {
                    in.skipWs();
                    const qsizetype tb = in.i;
                    while (in.i < in.n && in.s[in.i] != ':' && !std::isspace(static_cast<unsigned char>(in.s[in.i]))) ++in.i;
                    bool ok = false;
                    const double t = in.s.mid(tb, in.i - tb).toDouble(&ok);
                    if (in.i == tb) break;
                    if (!in.accept(':')) break;
                    const QByteArray sv = in.value();
                    if (ok) a.samples.insert(t, sv);
                    in.accept(',');
                }
            } else if (kind == Connect) {
                a.connections += pathList(v);
            } else {
                a.value = v;
                a.hasDefault = true;
            }
        }
        if (lx.peek() == '(') a.metadata = lx.balanced();
    }
    return depth == 0;
}

}  // namespace

QString Attribute::meta(const char* key) const { return metaValue(metadata, key); }
QString Prim::metaToken(const char* key) const { return metaValue(metadata, key); }

bool parse(const QByteArray& text, Stage& out, QString* error)
{
    out = Stage{};
    if (!text.startsWith("#usda")) {
        if (error) *error = QStringLiteral("not a text USD file (#usda header missing)");
        return false;
    }
    Lexer lx(text);
    lx.skipLine();  // #usda 1.0
    out.root = std::make_shared<Prim>();
    out.root->path = QStringLiteral("/");
    if (lx.peek() == '(') parseLayerMetadata(lx.balanced(), out);
    while (!lx.atEnd()) {
        const qsizetype start = lx.i;
        const QByteArray w = lx.word();
        if (w == "def" || w == "over" || w == "class") {
            if (!parsePrim(lx, w, *out.root, out, 0)) {
                if (error) *error = QStringLiteral("could not read the prim near byte %1").arg(start);
                return false;
            }
        } else {
            lx.skipLine();
            if (lx.i == start) ++lx.i;
        }
    }
    return true;
}

QVector<double> numbers(const QByteArray& text)
{
    QVector<double> out;
    out.reserve(text.size() / 6);
    const char* p = text.constData();
    const char* end = p + text.size();
    while (p < end) {
        const char c = *p;
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.') {
            char* e = nullptr;
            const double v = std::strtod(p, &e);
            if (e && e > p) {
                out.append(v);
                p = e;
                continue;
            }
        } else if (c == 'i' || c == 'n') {  // inf / nan
            if (end - p >= 3 && (std::strncmp(p, "inf", 3) == 0 || std::strncmp(p, "nan", 3) == 0)) {
                out.append(0.0);
                p += 3;
                continue;
            }
        }
        ++p;
    }
    return out;
}

QVector<float> floats(const QByteArray& text)
{
    const QVector<double> d = numbers(text);
    QVector<float> out(d.size());
    for (qsizetype i = 0; i < d.size(); ++i) out[i] = float(d[i]);
    return out;
}

QVector<int> ints(const QByteArray& text)
{
    const QVector<double> d = numbers(text);
    QVector<int> out(d.size());
    for (qsizetype i = 0; i < d.size(); ++i) out[i] = int(d[i]);
    return out;
}

QStringList strings(const QByteArray& text)
{
    QStringList out;
    Lexer lx(text);
    lx.accept('[');
    while (!lx.atEnd()) {
        const char c = lx.peek();
        if (c == ']') break;
        if (c == ',') { ++lx.i; continue; }
        if (c == '"' || c == '\'') out << QString::fromUtf8(lx.quoted());
        else {
            const QByteArray w = lx.value();
            if (w.isEmpty()) ++lx.i;
            else out << QString::fromUtf8(w);
        }
    }
    return out;
}

QString string(const QByteArray& text)
{
    Lexer lx(text);
    const char c = lx.peek();
    if (c == '"' || c == '\'') return QString::fromUtf8(lx.quoted());
    return QString::fromUtf8(text.trimmed());
}

QString asset(const QByteArray& text)
{
    const qsizetype b = text.indexOf('@');
    if (b < 0) return string(text);
    const qsizetype e = text.indexOf('@', b + 1);
    return QString::fromUtf8(text.mid(b + 1, (e < 0 ? text.size() : e) - b - 1));
}

QString primPathOf(const QString& propertyPath)
{
    const qsizetype slash = propertyPath.lastIndexOf('/');
    const qsizetype dot = propertyPath.indexOf('.', slash < 0 ? 0 : slash);
    return dot < 0 ? propertyPath : propertyPath.left(dot);
}

QString propertyOf(const QString& propertyPath)
{
    const qsizetype slash = propertyPath.lastIndexOf('/');
    const qsizetype dot = propertyPath.indexOf('.', slash < 0 ? 0 : slash);
    return dot < 0 ? QString() : propertyPath.mid(dot + 1);
}

}  // namespace usda
