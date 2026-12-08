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

namespace {

Q_LOGGING_CATEGORY(lcStatuses, "mr.icons")

constexpr auto kManifest = ":/resources/icons/statuses.json";
constexpr auto kIconRoot = ":/resources/icons";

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
    : StatusCatalog(QString::fromLatin1(kManifest), QString::fromLatin1(kIconRoot))
{
}

StatusCatalog::StatusCatalog(const QString &manifest, const QString &iconRoot)
    : m_iconRoot(iconRoot)
{
    load(manifest);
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
    for (const QJsonValue &value : doc.object().value(QStringLiteral("rows")).toArray()) {
        const QJsonObject row = value.toObject();
        Status status;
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
            for (const QJsonValue &name : names.value(language).toArray()) {
                const QString text = name.toString().trimmed();
                if (!text.isEmpty() && !list.contains(text))
                    list << text;
            }
            if (!list.isEmpty())
                status.names.insert(language, list);
        }
        if (!status.names.isEmpty())
            m_statuses << status;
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
        double ratio;
    };
    QList<Mark> found;
    for (const Status &status : m_statuses) {
        const QStringList names = status.names.value(language);
        if (names.isEmpty())
            continue;
        const QString source = sourceFor(status.file);
        if (source.isEmpty())
            continue;
        for (const QString &name : names) {
            const bool taken = std::any_of(found.cbegin(), found.cend(),
                                           [&name](const Mark &mark) { return mark.name == name; });
            if (!taken)
                found.append({name, source, status.ratio});
        }
    }
    // Longest first, so 物理受伤加重 is found before 受伤加重.
    std::stable_sort(found.begin(), found.end(),
                     [](const Mark &a, const Mark &b) { return a.name.size() > b.name.size(); });
    QVariantList out;
    out.reserve(found.size());
    for (const Mark &mark : found)
        out << QVariantMap{{QStringLiteral("name"), mark.name}, {QStringLiteral("source"), mark.source},
                           {QStringLiteral("ratio"), mark.ratio}};
    m_marks.insert(language, out);
    return out;
}

} // namespace mr
