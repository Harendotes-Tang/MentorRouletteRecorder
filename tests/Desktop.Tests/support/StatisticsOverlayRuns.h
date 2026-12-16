#pragma once

#include <QDateTime>
#include <QString>
#include <QVariantMap>

namespace {
QVariantMap unknownResultRun(int sequence = 1)
{
    const QString now = QDateTime::currentDateTimeUtc().addSecs(1).toString(Qt::ISODateWithMs);
    const QString earlier = QDateTime::currentDateTimeUtc().addSecs(-1200).toString(Qt::ISODateWithMs);
    return {{QStringLiteral("run_id"), QStringLiteral("5f0cc3bd-3333-4444-8555-%1").arg(sequence, 12, 10, QLatin1Char('0'))},
            {QStringLiteral("revision"), 1}, {QStringLiteral("source"), QStringLiteral("AUTO_NETWORK")},
            {QStringLiteral("state"), QStringLiteral("UNKNOWN_FINAL_STATE")}, {QStringLiteral("result"), QStringLiteral("UNKNOWN")},
            {QStringLiteral("mentor_roulette_id"), 9}, {QStringLiteral("mentor_confirmed"), true}, {QStringLiteral("is_mentor"), true},
            {QStringLiteral("duty_name"), QStringLiteral("天狼星灯塔")}, {QStringLiteral("duty_category"), QStringLiteral("四人迷宫")},
            {QStringLiteral("job_id"), 24}, {QStringLiteral("job_name"), QStringLiteral("白魔法师")},
            {QStringLiteral("created_at_utc"), earlier}, {QStringLiteral("matched_at_utc"), earlier},
            {QStringLiteral("entered_at_utc"), earlier}, {QStringLiteral("ended_at_utc"), now},
            {QStringLiteral("duration_ms"), 965000}, {QStringLiteral("pending_review"), true},
            {QStringLiteral("soft_deleted"), false}};
}

/// A cleared run that only waits for a note: its result is known.
QVariantMap completedRun(int sequence = 1)
{
    QVariantMap run = unknownResultRun(sequence);
    run.insert(QStringLiteral("state"), QStringLiteral("COMPLETED"));
    run.insert(QStringLiteral("result"), QStringLiteral("COMPLETED"));
    run.insert(QStringLiteral("pending_review"), false);
    return run;
}
}
