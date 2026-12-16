// The Collector-shaped helpers the MockBackend suites share (MockBackend, MockBackendHistoryQuery,
// MockBackendRunCorrections, MockBackendImport): ask the offline backend for a page of runs, correct
// a run, create a hand-entered one. Everything is in an anonymous namespace: each suite gets its own
// copy inside its test executable.
#pragma once

#include "MockBackendTestSupport.h"
#include "CollectorText.h"
#include "MockBackend.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QTest>

namespace {

using mrtest::Answer;
using mrtest::ask;

/// The Collector's two copies of one sentence agree: \a ref names a catalogue
/// key this build knows, and renders exactly \a chinese (contracts/collector-texts.md).
bool sameSentence(const QJsonValue &chinese, const QJsonValue &ref)
{
    const QVariantMap map = ref.toObject().toVariantMap();
    return chinese.isString() && !chinese.toString().isEmpty()
           && mr::collector_text::knows(map.value(QStringLiteral("key")).toString())
           && mr::collector_text::chinese(map) == chinese.toString();
}

/// Page 1 of QueryRuns at the largest page size, so every run the filter finds is on it.
Answer queryRuns(mr::MockBackend &backend, const QJsonObject &filter = {})
{
    return ask(backend, QStringLiteral("QueryRuns"),
               {{QStringLiteral("filter"), filter}, {QStringLiteral("page"), 1}, {QStringLiteral("page_size"), 200}});
}

/// Whether the run a reply carries is marked 已修正.
bool markedCorrected(const Answer &answer)
{
    return answer.payload.value(QStringLiteral("run")).toObject()
        .value(QStringLiteral("manually_corrected")).toBool();
}

/// A hand-entered run the tests can correct: 20:00 matched, 20:01 entered,
/// 20:20 ended, so every time-order rule has room on both sides.
QString createManualRun(mr::MockBackend &backend)
{
    const Answer created = ask(backend, QStringLiteral("CreateManualRun"), {
        {QStringLiteral("content_id"), 4},
        {QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-02T12:00:00.000Z")},
        {QStringLiteral("entered_at_utc"), QStringLiteral("2026-09-02T12:01:00.000Z")},
        {QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-02T12:20:00.000Z")},
        {QStringLiteral("duration_ms"), 1140000.0},
        {QStringLiteral("result"), QStringLiteral("COMPLETED")},
        {QStringLiteral("reason"), QString::fromUtf8("补录")}});
    return created.ok ? created.payload.value(QStringLiteral("run_id")).toString() : QString();
}

Answer correct(mr::MockBackend &backend, const QString &runId, const QJsonObject &changes)
{
    const Answer page = queryRuns(backend, {{QStringLiteral("text"), QString()}});
    int revision = 0;
    const QJsonArray items = page.payload.value(QStringLiteral("items")).toArray();
    for (const auto &item : items) {
        if (item.toObject().value(QStringLiteral("run_id")).toString() == runId)
            revision = item.toObject().value(QStringLiteral("revision")).toInt();
    }
    return ask(backend, QStringLiteral("CorrectRun"),
               {{QStringLiteral("run_id"), runId},
                {QStringLiteral("expected_revision"), revision},
                {QStringLiteral("changes"), changes},
                {QStringLiteral("reason"), QString::fromUtf8("核对")}});
}

} // namespace
