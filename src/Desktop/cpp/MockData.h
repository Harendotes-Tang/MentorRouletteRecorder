#pragma once

// ---------------------------------------------------------------------------
// Small helpers shared by the two MockBackend translation units.
// Nothing here is specific to the mock data itself; the predicates encode the
// filtering rules of docs/statistics-definitions.md.
// ---------------------------------------------------------------------------

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QString>
#include <QTimeZone>

namespace mr::mock {

/// Closed service-region tokens; language locales are never accepted as regions.
inline bool isRegion(const QString &region)
{
    return region == QLatin1String("CN") || region == QLatin1String("TC")
        || region == QLatin1String("GLOBAL") || region == QLatin1String("UNKNOWN");
}

/// Dashboard lists put CN and TC first; the remaining regions use token order.
inline bool regionBefore(const QString &left, const QString &right)
{
    if (left == right) return false;
    if (left == QLatin1String("CN") || right == QLatin1String("CN"))
        return left == QLatin1String("CN");
    if (left == QLatin1String("TC") || right == QLatin1String("TC"))
        return left == QLatin1String("TC");
    return left < right;
}

/// Legacy hand-written mock fixtures omitted region and represented CN sample records.
inline QString runRegion(const QJsonObject &run)
{
    return run.value(QStringLiteral("region")).toString(QStringLiteral("CN"));
}

inline QString isoUtc(const QDateTime &dt)
{
    return dt.toUTC().toString(Qt::ISODateWithMs);
}

inline QDateTime fromIso(const QJsonValue &value)
{
    if (!value.isString())
        return {};
    QDateTime dt = QDateTime::fromString(value.toString(), Qt::ISODateWithMs);
    if (!dt.isValid())
        dt = QDateTime::fromString(value.toString(), Qt::ISODate);
    if (dt.isValid() && dt.timeSpec() == Qt::LocalTime)
        dt.setTimeZone(QTimeZone::UTC);
    return dt;
}

/// Canonical UUID text used in mock request payloads, including the nil UUID.
inline bool isUuid(const QJsonValue &value)
{
    static const QRegularExpression pattern(QStringLiteral(
        "^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$"));
    return value.isString() && pattern.match(value.toString()).hasMatch();
}

/// Deterministic pseudo-UUID so mock ids stay stable between processes.
inline QString mockUuid(const QString &seed)
{
    const QByteArray hash =
        QCryptographicHash::hash(seed.toUtf8(), QCryptographicHash::Md5).toHex();
    return QStringLiteral("%1-%2-%3-%4-%5")
        .arg(QString::fromLatin1(hash.mid(0, 8)),
             QString::fromLatin1(hash.mid(8, 4)),
             QString::fromLatin1(hash.mid(12, 4)),
             QString::fromLatin1(hash.mid(16, 4)),
             QString::fromLatin1(hash.mid(20, 12)));
}

/// Mirrors MentorRun.IsConfirmedMentor, including confirmed imported history.
inline bool isConfirmedMentor(const QJsonObject &run)
{
    const QString source = run.value(QStringLiteral("source")).toString();
    const QJsonObject metadata = run.value(QStringLiteral("import_metadata")).toObject();
    if (source == QLatin1String("IMPORT") || !metadata.isEmpty())
        return !run.value(QStringLiteral("pending_review")).toBool(false)
            && run.value(QStringLiteral("result")).toString() != QLatin1String("UNKNOWN")
            && (run.value(QStringLiteral("mentor_roulette_id")).isDouble()
                || metadata.value(QStringLiteral("mentor_confirmed")).toBool(false));
    if (source == QLatin1String("MANUAL"))
        return true;
    if (source == QLatin1String("AUTO_NETWORK"))
        return !run.value(QStringLiteral("mentor_roulette_id")).isNull();
    return false;
}

/// Mirrors StatisticsRepository.IsAttempt: an entry time proves the attempt. Without
/// one - imported history, a hand-entered record (76095f0) or a corrected capture
/// (D1-2, audit 2026-11-03) - a known result other than CANCELLED_BEFORE_ENTRY stands
/// in for it.
inline bool hasEntered(const QJsonObject &run)
{
    const QJsonValue value = run.value(QStringLiteral("entered_at_utc"));
    if (value.isString() && !value.toString().isEmpty()) return true;
    const QString result = run.value(QStringLiteral("result")).toString();
    return result != QLatin1String("UNKNOWN") && result != QLatin1String("CANCELLED_BEFORE_ENTRY");
}

inline bool isSoftDeleted(const QJsonObject &run)
{
    return run.value(QStringLiteral("soft_deleted")).toBool(false);
}

/// RunMutationRules.ReadsAsInFlight: an automatic run still in flight - UNKNOWN, no end,
/// not pending review - which every statistic and the review list leave out.
inline bool readsAsInFlight(const QJsonObject &run)
{
    return run.value(QStringLiteral("source")).toString() == QLatin1String("AUTO_NETWORK")
           && run.value(QStringLiteral("result")).toString() == QLatin1String("UNKNOWN")
           && !run.value(QStringLiteral("ended_at_utc")).isString()
           && !run.value(QStringLiteral("pending_review")).toBool(false);
}

/// A JSON number when \a defined, JSON null otherwise. Undefined statistics
/// are null and are rendered as an em dash - never as zero.
inline QJsonValue nullableNumber(bool defined, double value)
{
    return defined ? QJsonValue(value) : QJsonValue(QJsonValue::Null);
}

} // namespace mr::mock
