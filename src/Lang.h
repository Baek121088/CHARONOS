#pragma once

#include <QCoreApplication>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QString>

#include <atomic>

// UI language. English is the default; Korean, Japanese and Chinese are chosen in
// SetupWizard or Edit > Settings > Language (applies after restart).
namespace Lang {

enum Language { English = 0, Korean = 1, Japanese = 2, Chinese = 3 };

inline std::atomic<int> g_current{ English };

inline Language current() { return Language(g_current.load()); }
inline void set(Language l) { g_current = int(l); }

inline QString code(Language l)
{
    switch (l) {
    case Korean:   return QStringLiteral("ko");
    case Japanese: return QStringLiteral("ja");
    case Chinese:  return QStringLiteral("zh");
    case English:
    default:       return QStringLiteral("en");
    }
}

inline Language fromCode(const QString& c)
{
    const QString lower = c.trimmed().toLower();
    if (lower == QLatin1String("ko") || lower.startsWith(QLatin1String("ko_")) || lower.startsWith(QLatin1String("ko-")))
        return Korean;
    if (lower == QLatin1String("ja") || lower.startsWith(QLatin1String("ja_")) || lower.startsWith(QLatin1String("ja-")))
        return Japanese;
    if (lower == QLatin1String("zh") || lower.startsWith(QLatin1String("zh_")) || lower.startsWith(QLatin1String("zh-")))
        return Chinese;
    return English;
}

inline Language systemDefault()
{
    switch (QLocale::system().language()) {
    case QLocale::Korean:   return Korean;
    case QLocale::Japanese: return Japanese;
    case QLocale::Chinese:  return Chinese;
    default:                return English;
    }
}

inline const QHash<QString, QString>& catalog(Language lang)
{
    static QHash<QString, QString> jaMap;
    static QHash<QString, QString> zhMap;
    static bool jaLoaded = false;
    static bool zhLoaded = false;
    static const QHash<QString, QString> emptyMap;

    auto loadInto = [](QHash<QString, QString>& target, bool& loaded, const char* file) {
        if (loaded) return;
        loaded = true;
        QByteArray bytes;
        QFile res(QStringLiteral(":/i18n/") + QLatin1String(file));
        if (res.open(QIODevice::ReadOnly)) {
            bytes = res.readAll();
        } else if (QCoreApplication::instance()) {
            QFile disk(QCoreApplication::applicationDirPath() + QStringLiteral("/i18n/") + QLatin1String(file));
            if (disk.open(QIODevice::ReadOnly)) bytes = disk.readAll();
        }
        if (bytes.isEmpty()) return;
        const QJsonDocument doc = QJsonDocument::fromJson(bytes);
        if (!doc.isObject()) return;
        const QJsonObject obj = doc.object();
        target.reserve(obj.size());
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it)
            if (it.value().isString()) target.insert(it.key(), it.value().toString());
    };

    if (lang == Japanese) {
        loadInto(jaMap, jaLoaded, "ja.json");
        return jaMap;
    }
    if (lang == Chinese) {
        loadInto(zhMap, zhLoaded, "zh.json");
        return zhMap;
    }
    return emptyMap;
}

inline QString translate(const char* en, const char* ko)
{
    const Language cur = current();
    if (cur == English) return QString::fromUtf8(en);
    if (cur == Korean) return QString::fromUtf8(ko);
    const QString key = QString::fromUtf8(en);
    const auto& map = catalog(cur);
    const auto it = map.constFind(key);
    if (it != map.constEnd() && !it.value().isEmpty()) return it.value();
    return key;
}

} // namespace Lang

// L("Open", "열기"): the text for the current UI language (en / ko / ja / zh).
inline QString L(const char* en, const char* ko)
{
    return Lang::translate(en, ko);
}
