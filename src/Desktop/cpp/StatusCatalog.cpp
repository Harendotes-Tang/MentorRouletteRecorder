#include "StatusCatalog.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>
#include <utility>

namespace {

Q_LOGGING_CATEGORY(lcStatuses, "mr.icons")

constexpr auto kManifest = ":/resources/icons/statuses.json";
constexpr auto kIconRoot = ":/resources/icons";
constexpr auto kTerms = ":/resources/status-terms.json";
// As statuses.json: a shorter name would match parts of ordinary words.
constexpr int kMinNameLength = 2;

const QStringList &contentLanguages()
{
    static const QStringList languages{QStringLiteral("zh-Hans"), QStringLiteral("zh-Hant"),
                                       QStringLiteral("en"), QStringLiteral("ja")};
    return languages;
}

/// A manifest path that stays inside the icon directory: "statuses/icon_215004.png".
bool isPlainRelative(const QString &file)
{
    return !file.isEmpty() && !file.contains(QLatin1String("..")) && !file.contains(QLatin1Char(':'))
        && !file.startsWith(QLatin1Char('/')) && !file.startsWith(QLatin1Char('\\'));
}

} // namespace

namespace mr {

StatusCatalog::StatusCatalog()
    : StatusCatalog(QString::fromLatin1(kManifest), QString::fromLatin1(kIconRoot), QString::fromLatin1(kTerms))
{
}

StatusCatalog::StatusCatalog(const QString &manifest, QString iconRoot, const QString &terms)
    : m_iconRoot(std::move(iconRoot))
{
    load(manifest);
    if (!terms.isEmpty())
        loadTerms(terms);
}

void StatusCatalog::load(const QString &manifest)
{
    QFile file(manifest);
    if (!file.open(QIODevice::ReadOnly)) {
        // Without the manifest no status has an icon: reminders read as plain text.
        qCInfo(lcStatuses) << "no status icon manifest at" << manifest;
        return;
    }
    QJsonParseError error{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError) {
        qCWarning(lcStatuses) << manifest << "parse error" << error.errorString();
        return;
    }
    const QJsonArray rows = doc.object().value(QStringLiteral("rows")).toArray();
    for (const auto &value : rows) {
        const QJsonObject row = value.toObject();
        Status status;
        status.key = row.value(QStringLiteral("key")).toString();
        status.file = row.value(QStringLiteral("file")).toString();
        if (!isPlainRelative(status.file))
            continue;
        const double width = row.value(QStringLiteral("width")).toDouble();
        const double height = row.value(QStringLiteral("height")).toDouble();
        if (width > 0 && height > 0)
            status.ratio = width / height;
        const QJsonObject names = row.value(QStringLiteral("names")).toObject();
        for (const QString &language : contentLanguages()) {
            QStringList list;
            const QJsonArray languageNames = names.value(language).toArray();
            for (const auto &name : languageNames) {
                const QString text = name.toString().trimmed();
                if (!text.isEmpty() && !list.contains(text))
                    list << text;
            }
            if (!list.isEmpty())
                status.names.insert(language, list);
            const QJsonArray leftOutNames =
                row.value(QStringLiteral("left_out_names")).toObject().value(language).toArray();
            for (const auto &name : leftOutNames)
                status.leftOut << name.toString().trimmed();
        }
        if (!status.names.isEmpty())
            m_statuses << status;
    }
}

void StatusCatalog::loadTerms(const QString &terms)
{
    QFile file(terms);
    if (!file.open(QIODevice::ReadOnly)) {
        qCWarning(lcStatuses) << "cannot open" << terms;
        return;
    }
    QJsonParseError error{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError) {
        qCWarning(lcStatuses) << terms << "parse error" << error.errorString();
        return;
    }
    const QJsonObject byKey = doc.object().value(QStringLiteral("statuses")).toObject();
    for (Status &status : m_statuses) {
        const QJsonObject entry = byKey.value(status.key).toObject();
        status.group = entry.value(QStringLiteral("group")).toString();
        const QJsonObject aliases = entry.value(QStringLiteral("aliases")).toObject();
        for (const QString &language : contentLanguages()) {
            QStringList list;
            const QJsonArray languageAliases = aliases.value(language).toArray();
            for (const auto &alias : languageAliases) {
                const QString text = alias.toString().trimmed();
                // A word the manifest keeps out of matching stays out, whoever lists it.
                if (text.size() >= kMinNameLength && !status.leftOut.contains(text)
                    && !status.names.value(language).contains(text) && !list.contains(text))
                    list << text;
            }
            if (!list.isEmpty())
                status.aliases.insert(language, list);
        }
    }
}

QString StatusCatalog::sourceFor(const QString &file) const
{
    // A player's own extracted icon first, then the build's embedded copy (the same order as
    // RoleCatalog and JobCatalog); a build without game art has only the player's, if any.
    const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
    if (!localAppData.isEmpty()) {
        const QString user = QDir(localAppData).filePath(QStringLiteral("MentorRecorder/icons/") + file);
        if (QFile::exists(user))
            return QUrl::fromLocalFile(user).toString();
    }
    const QString bundled = m_iconRoot + QLatin1Char('/') + file;
    if (!QFile::exists(bundled))
        return {};
    return bundled.startsWith(QLatin1Char(':')) ? QStringLiteral("qrc") + bundled
                                                : QUrl::fromLocalFile(bundled).toString();
}

QVariantList StatusCatalog::marks(const QString &language) const
{
    const auto cached = m_marks.constFind(language);
    if (cached != m_marks.constEnd())
        return *cached;
    struct Mark
    {
        QString name;
        QString source;
        double ratio = 0;
    };
    QList<Mark> found;
    for (const Status &status : m_statuses) {
        const QStringList names = status.names.value(language) + status.aliases.value(language);
        if (names.isEmpty())
            continue;
        const QString source = sourceFor(status.file);
        if (source.isEmpty())
            continue;
        for (const QString &name : names) {
            const bool taken = std::ranges::any_of(found, [&name](const Mark &mark) { return mark.name == name; });
            if (!taken)
                found.append({.name = name, .source = source, .ratio = status.ratio});
        }
    }
    // Longest first, so 物理受伤加重 is found before 受伤加重.
    std::ranges::stable_sort(found, [](const Mark &a, const Mark &b) { return a.name.size() > b.name.size(); });
    QVariantList out;
    out.reserve(found.size());
    for (const Mark &mark : std::as_const(found))
        out << QVariantMap{{QStringLiteral("name"), mark.name}, {QStringLiteral("source"), mark.source},
                           {QStringLiteral("ratio"), mark.ratio}};
    m_marks.insert(language, out);
    return out;
}

QVariantList StatusCatalog::terms(const QString &language) const
{
    QVariantList out;
    for (const Status &status : m_statuses) {
        const QStringList names = status.names.value(language);
        if (names.isEmpty())
            continue;
        out << QVariantMap{{QStringLiteral("key"), status.key},
                           {QStringLiteral("group"), status.group},
                           {QStringLiteral("name"), names.constFirst()},
                           {QStringLiteral("aliases"), status.aliases.value(language)},
                           {QStringLiteral("source"), sourceFor(status.file)},
                           {QStringLiteral("ratio"), status.ratio}};
    }
    return out;
}

} // namespace mr
