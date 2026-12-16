#pragma once

#include <QJsonObject>

namespace mr {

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

/// Mirrors RunMutationRules.ReadsAsInFlight: an automatic run still in flight - UNKNOWN, no end,
/// not pending review, not imported history - which every statistic and the review list leave out.
inline bool readsAsInFlight(const QJsonObject &run)
{
    return run.value(QStringLiteral("source")).toString() == QLatin1String("AUTO_NETWORK")
           && !run.value(QStringLiteral("import_metadata")).isObject()
           && run.value(QStringLiteral("result")).toString() == QLatin1String("UNKNOWN")
           && !run.value(QStringLiteral("ended_at_utc")).isString()
           && !run.value(QStringLiteral("pending_review")).toBool(false);
}

} // namespace mr
