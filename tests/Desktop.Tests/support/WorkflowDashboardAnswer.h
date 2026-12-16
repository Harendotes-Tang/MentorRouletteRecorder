#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace {

QJsonObject dashboard(int count)
{
    QJsonArray buckets;
    for (int i = 0; i < 10; ++i)
        buckets.append(QJsonObject{{QStringLiteral("start_utc"),
                                    QStringLiteral("2026-09-%1T00:00:00Z")
                                        .arg(i + 1, 2, 10, QLatin1Char('0'))},
                                   {QStringLiteral("completed_count"), 1}});
    return {{QStringLiteral("completed_count"), count},
            {QStringLiteral("goal_count"), 2000},
            {QStringLiteral("trend"), QJsonObject{
                {QStringLiteral("granularity"), QStringLiteral("day")},
                {QStringLiteral("buckets"), buckets}}}};
}

} // namespace
