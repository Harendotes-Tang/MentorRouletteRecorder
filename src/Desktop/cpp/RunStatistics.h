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

} // namespace mr
