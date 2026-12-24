#pragma once

#include <QJsonObject>

namespace mr {

/// Only the overlay's since-launch window has a moving UTC end and no calendar
/// bounds. Keep the last snapshot visible while that same window grows.
inline bool isStatisticsRefresh(const QJsonObject &previous, const QJsonObject &next)
{
    if (previous == next)
        return true;
    if (next.value(QStringLiteral("date_field")) != QLatin1String("history_date")
        || next.contains(QStringLiteral("history_from_day")) || next.contains(QStringLiteral("history_to_day"))
        || !next.value(QStringLiteral("from_utc")).isString())
        return false;
    const auto end = QStringLiteral("to_utc");
    const auto previousEnd = previous.value(end).toString();
    if (previousEnd.isEmpty() || previousEnd >= next.value(end).toString())
        return false;
    auto extended = previous;
    extended.insert(end, next.value(end));
    return extended == next;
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
