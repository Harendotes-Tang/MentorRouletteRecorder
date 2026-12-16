#include "RoleCatalog.h"

#include "IconSource.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>

namespace {

Q_LOGGING_CATEGORY(lcRoles, "mr.icons")

constexpr auto kManifest = ":/resources/icons/roles/manifest.json";
constexpr auto kFallbackKey = "allrounder";

/// Paths (relative to the icon directory) baked in as a last resort: if the manifest
/// ever fails to parse the UI still shows framed glyphs instead of empty squares.
QString builtinPath(const QString &key)
{
    return QStringLiteral("roles/") + key + QStringLiteral(".png");
}

} // namespace

namespace mr {

RoleCatalog::RoleCatalog(QObject *parent) : QObject(parent)
{
    load();
}

QStringList RoleCatalog::roleGroups()
{
    return {QStringLiteral("坦克"),
            QStringLiteral("治疗"),
            QStringLiteral("近战"),
            QStringLiteral("远程物理"),
            QStringLiteral("魔法"),
            QStringLiteral("未知")};
}

QString RoleCatalog::roleKey(const QString &roleZh)
{
    const QString role = roleZh.trimmed();
    if (role == QStringLiteral("坦克") || role == QLatin1String("TANK"))
        return QStringLiteral("tank");
    if (role == QStringLiteral("治疗") || role == QLatin1String("HEALER"))
        return QStringLiteral("healer");
    if (role == QStringLiteral("近战"))
        return QStringLiteral("melee");
    if (role == QStringLiteral("远程物理") || role == QStringLiteral("远程"))
        return QStringLiteral("ranged");
    if (role == QStringLiteral("魔法"))
        return QStringLiteral("magic");
    // 未知 / 其他 / empty / anything unmapped -> the in-game All-Rounder plate.
    return QString::fromLatin1(kFallbackKey);
}

void RoleCatalog::load()
{
    QFile file(QString::fromLatin1(kManifest));
    if (file.open(QIODevice::ReadOnly)) {
        QJsonParseError error{};
        const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &error);
        if (error.error != QJsonParseError::NoError) {
            qCWarning(lcRoles) << kManifest << "parse error" << error.errorString();
        } else {
            const QJsonArray entries = doc.object().value(QStringLiteral("entries")).toArray();
            for (const auto &value : entries) {
                const QJsonObject object = value.toObject();
                const QString key = object.value(QStringLiteral("key")).toString();
                const QString path = object.value(QStringLiteral("path")).toString();
                if (key.isEmpty() || path.isEmpty())
                    continue;
                m_iconsByKey.insert(key, path);
            }
        }
    } else {
        qCWarning(lcRoles) << "cannot open" << kManifest;
    }

    // Every key the mapping can produce must resolve, manifest or not.
    const QStringList groups = roleGroups();
    for (const QString &role : groups) {
        const QString key = roleKey(role);
        if (!m_iconsByKey.contains(key))
            m_iconsByKey.insert(key, builtinPath(key));
    }
}

QString RoleCatalog::roleIconSource(const QString &roleZh) const
{
    // Empty when no copy is at hand: RoleIcon then draws its original text badge.
    // Manifest paths are compiled in, but are held to the same checks as every icon's.
    const QString key = roleKey(roleZh);
    return icon_source::sourceUrl(m_iconsByKey.value(key, builtinPath(key)));
}

} // namespace mr
