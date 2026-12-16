#pragma once

// The run row and the qml helpers the EditRunDialog binding suites (EditRunDialogBinding,
// ImportedRunCorrection, EditRunTimeEntry, EditRunDutyJobPicker) build their fixtures from.

#include "QmlComponentTestSupport.h"

#include <QString>
#include <QVariantMap>

namespace {

QVariantMap run(const QString &id, int contentId, int jobId, const QString &result)
{
    return {
        {QStringLiteral("run_id"), id},
        {QStringLiteral("revision"), 1},
        {QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-04T12:39:05.125Z")},
        {QStringLiteral("entered_at_utc"), QStringLiteral("2026-09-04T12:41:00.000Z")},
        {QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-04T12:59:40.422Z")},
        {QStringLiteral("content_id"), contentId},
        {QStringLiteral("job_id"), jobId},
        {QStringLiteral("result"), result},
        {QStringLiteral("contributes_to_goal"), true},
        {QStringLiteral("note"), QString()},
    };
}

using mrtest::qmlMap;

using mrtest::qmlList;

} // namespace
