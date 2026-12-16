// ---------------------------------------------------------------------------
// MockBackendRunCorrections - the offline backend's run mutations: corrections, undo, deletion, manual
// runs, revision chains and replays
// The rest of the mock-vs-Collector checks are in MockBackendTests.cpp; the helpers they share
// are in support/MockBackendRunHelpers.h.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "MockBackendTestSupport.h"
#include "TestCollectorGuard.h"
#include "DutyCatalog.h"
#include "JobCatalog.h"
#include "MockBackend.h"
#include "MockBackendRunHelpers.h"

#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QStandardPaths>
#include <QTest>

namespace {

using mrtest::Answer;
using mrtest::ask;
using mrtest::askWithId;
using mrtest::autoRun;
using mrtest::collectorChinese;
using mrtest::importStatuses;
using mrtest::previewImport;
using mrtest::runCount;

/// The latest revision in \a runId's chain.
QJsonObject lastRevision(mr::MockBackend &backend, const QString &runId)
{
    return ask(backend, QStringLiteral("GetRunRevisions"), {{QStringLiteral("run_id"), runId}})
        .payload.value(QStringLiteral("items")).toArray().last().toObject();
}

/// The changes a revision records, by field name.
QHash<QString, QJsonObject> changesByField(const QJsonObject &revision)
{
    QHash<QString, QJsonObject> changes;
    const QJsonArray changeList = revision.value(QStringLiteral("changes")).toArray();
    for (const auto &value : changeList)
        changes.insert(value.toObject().value(QStringLiteral("field")).toString(), value.toObject());
    return changes;
}

} // namespace

namespace {
class MockBackendRunCorrectionsTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // DT1-X1: MessageDispatcher.GetRunRevisions + RunRevisionRepository.ListForRun:
    // oldest first, page/page_size (default 1/50, at most 200), the page asked
    // for, and an unknown run is ERR_NOT_FOUND.
    void revisionsArePagedOldestFirst()
    {
        mr::MockBackend backend;
        const QString runId = createManualRun(backend);
        QVERIFY(!runId.isEmpty());
        QVERIFY(correct(backend, runId, {{QStringLiteral("note"), QStringLiteral("a")}}).ok);
        QVERIFY(correct(backend, runId, {{QStringLiteral("note"), QStringLiteral("b")}}).ok);

        const Answer second = ask(backend, QStringLiteral("GetRunRevisions"),
                                  {{QStringLiteral("run_id"), runId},
                                   {QStringLiteral("page"), 2},
                                   {QStringLiteral("page_size"), 1}});
        QVERIFY(second.ok);
        const QJsonArray items = second.payload.value(QStringLiteral("items")).toArray();
        QCOMPARE(items.size(), 1);
        QCOMPARE(items.first().toObject().value(QStringLiteral("revision")).toInt(), 2);
        const QJsonObject pageInfo = second.payload.value(QStringLiteral("page_info")).toObject();
        QCOMPARE(pageInfo.value(QStringLiteral("page")).toInt(), 2);
        QCOMPARE(pageInfo.value(QStringLiteral("page_size")).toInt(), 1);
        QCOMPARE(pageInfo.value(QStringLiteral("total")).toInt(), 3);

        const Answer whole = ask(backend, QStringLiteral("GetRunRevisions"),
                                 {{QStringLiteral("run_id"), runId}});
        QCOMPARE(whole.payload.value(QStringLiteral("page_info")).toObject()
                     .value(QStringLiteral("page_size")).toInt(), 50);
        QCOMPARE(whole.payload.value(QStringLiteral("items")).toArray().size(), 3);

        const Answer beyond = ask(backend, QStringLiteral("GetRunRevisions"),
                                  {{QStringLiteral("run_id"), runId}, {QStringLiteral("page"), 9}});
        QVERIFY(beyond.ok);
        QVERIFY(beyond.payload.value(QStringLiteral("items")).toArray().isEmpty());
        QCOMPARE(beyond.payload.value(QStringLiteral("page_info")).toObject()
                     .value(QStringLiteral("page")).toInt(), 9);

        QCOMPARE(ask(backend, QStringLiteral("GetRunRevisions"),
                     {{QStringLiteral("run_id"), runId}, {QStringLiteral("page_size"), 201}}).code,
                 QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(ask(backend, QStringLiteral("GetRunRevisions"),
                     {{QStringLiteral("run_id"), QStringLiteral("00000000-0000-4000-8000-000000000000")}}).code,
                 QStringLiteral("ERR_NOT_FOUND"));
    }

    // OJ-6: RunMutationService.UndoRevision commits ChangeKind.Correct; the
    // contract's change_kind has no UNDO.
    void anUndoIsRecordedAsACorrection()
    {
        mr::MockBackend backend;
        const QString runId = createManualRun(backend);
        QVERIFY(correct(backend, runId, {{QStringLiteral("note"), QStringLiteral("x")}}).ok);
        const Answer undone = ask(backend, QStringLiteral("UndoRevision"),
                                  {{QStringLiteral("run_id"), runId},
                                   {QStringLiteral("expected_revision"), 2},
                                   {QStringLiteral("reason"), QString::fromUtf8("撤销")}});
        QVERIFY(undone.ok);
        const QJsonArray revisions = ask(backend, QStringLiteral("GetRunRevisions"),
                                         {{QStringLiteral("run_id"), runId}})
                                         .payload.value(QStringLiteral("items")).toArray();
        QCOMPARE(revisions.size(), 3);
        QCOMPARE(revisions.last().toObject().value(QStringLiteral("change_kind")).toString(),
                 QStringLiteral("CORRECT"));
    }

    // OJ-6: RunMutationService.ApplyChangeSet moves territory_id with the
    // content_id, and RunMutationRules.ValidateFinalValue refuses a record that
    // cannot exist and derives the duration when an end point moved. Since
    // 76095f0 a record may lose its entry or end time whatever its result; the
    // duration then becomes unknown (docs/manual-correction.md §7).
    void aCorrectionIsCheckedAsAWholeLikeTheCollectorDoes()
    {
        mr::MockBackend backend;
        const QString runId = createManualRun(backend);
        const QVariantMap duty = mr::DutyCatalog::shared()->lookup(17);
        QVERIFY(duty.value(QStringLiteral("territory_id")).isValid());

        Answer moved = correct(backend, runId, {{QStringLiteral("content_id"), 17}});
        QVERIFY(moved.ok);
        const QJsonObject run = moved.payload.value(QStringLiteral("run")).toObject();
        QCOMPARE(run.value(QStringLiteral("territory_id")).toInteger(),
                 duty.value(QStringLiteral("territory_id")).toLongLong());

        QCOMPARE(correct(backend, runId, {{QStringLiteral("entered_at_utc"),
                                           QStringLiteral("2026-09-02T12:30:00.000Z")}}).code,
                 QStringLiteral("ERR_TIME_ORDER"));
        QCOMPARE(correct(backend, runId, {{QStringLiteral("matched_at_utc"),
                                           QStringLiteral("2026-09-02T12:05:00.000Z")}}).code,
                 QStringLiteral("ERR_TIME_ORDER"));
        QCOMPARE(correct(backend, runId, {{QStringLiteral("duration_ms"), -1.0}}).code,
                 QStringLiteral("ERR_NEGATIVE_DURATION"));

        const Answer shorter = correct(backend, runId, {{QStringLiteral("ended_at_utc"),
                                                         QStringLiteral("2026-09-02T12:11:00.000Z")}});
        QVERIFY(shorter.ok);
        QCOMPARE(shorter.payload.value(QStringLiteral("run")).toObject()
                     .value(QStringLiteral("duration_ms")).toDouble(), 600000.0);

        const Answer endless = correct(backend, runId, {{QStringLiteral("ended_at_utc"), QJsonValue(QJsonValue::Null)}});
        QVERIFY2(endless.ok, qPrintable(endless.message));
        QCOMPARE(endless.payload.value(QStringLiteral("run")).toObject()
                     .value(QStringLiteral("result")).toString(), QStringLiteral("COMPLETED"));
        QVERIFY(endless.payload.value(QStringLiteral("run")).toObject()
                    .value(QStringLiteral("duration_ms")).isNull());
        const Answer entryless = correct(backend, runId, {{QStringLiteral("result"), QStringLiteral("LEFT_OR_ABANDONED")},
                                                          {QStringLiteral("entered_at_utc"), QJsonValue(QJsonValue::Null)}});
        QVERIFY2(entryless.ok, qPrintable(entryless.message));
        QVERIFY(entryless.payload.value(QStringLiteral("run")).toObject()
                    .value(QStringLiteral("entered_at_utc")).isNull());

        // RequestParsers.RunChangeSet (audit 2026-11-20 Jb-2, after 2026-10-20 G-4): neither the
        // result nor contributes_to_goal can be cleared, the result must be a declared token, and
        // joined_in_progress is a boolean or null.
        const QString resultChoices = QStringLiteral(
            "COMPLETED / LEFT_OR_ABANDONED / CANCELLED_BEFORE_ENTRY / DISCONNECTED / INTERRUPTED / UNKNOWN");
        for (const QJsonValue &result : {QJsonValue(QJsonValue::Null), QJsonValue(QStringLiteral("FOO"))}) {
            const Answer refused = correct(backend, runId, {{QStringLiteral("result"), result}});
            QCOMPARE(refused.code, QStringLiteral("ERR_BAD_REQUEST"));
            QCOMPARE(refused.message, collectorChinese("ipc.field.not_one_of",
                {{QStringLiteral("field"), QStringLiteral("result")}, {QStringLiteral("choices"), resultChoices}}));
        }
        const Answer uncounted = correct(backend, runId, {{QStringLiteral("contributes_to_goal"), QJsonValue(QJsonValue::Null)}});
        QCOMPARE(uncounted.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(uncounted.message,
                 collectorChinese("ipc.field.not_boolean", {{QStringLiteral("field"), QStringLiteral("contributes_to_goal")}}));
        QCOMPARE(correct(backend, runId, {{QStringLiteral("joined_in_progress"), QStringLiteral("yes")}}).code,
                 QStringLiteral("ERR_BAD_REQUEST"));
        QVERIFY(correct(backend, runId, {{QStringLiteral("joined_in_progress"), true}}).ok);
        QVERIFY(correct(backend, runId, {{QStringLiteral("joined_in_progress"), QJsonValue(QJsonValue::Null)}}).ok);
    }

    // D1-3 (audit 2026-11-03): RunMutationRules.ValidateFinalValue also refuses a record that
    // ends before it was matched, which the two other ordering rules miss without an entry
    // time - whether a hand-entered record, a correction or an undo would store it.
    void aRecordThatEndsBeforeItWasMatchedIsRefusedLikeTheCollectorDoes()
    {
        const QString refusal = collectorChinese("mutation.matched_after_ended");
        QVERIFY(!refusal.isEmpty());
        mr::MockBackend backend;
        const Answer created = ask(backend, QStringLiteral("CreateManualRun"), {
            {QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-02T12:00:00.000Z")},
            {QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-02T11:59:00.000Z")},
            {QStringLiteral("result"), QStringLiteral("COMPLETED")},
            {QStringLiteral("reason"), QString::fromUtf8("补录")}});
        QCOMPARE(created.code, QStringLiteral("ERR_TIME_ORDER"));
        QCOMPARE(created.message, refusal);

        const QString runId = createManualRun(backend);
        QVERIFY(!runId.isEmpty());
        const Answer corrected = correct(backend, runId, {
            {QStringLiteral("entered_at_utc"), QJsonValue(QJsonValue::Null)},
            {QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-02T11:59:00.000Z")}});
        QCOMPARE(corrected.code, QStringLiteral("ERR_TIME_ORDER"));
        QCOMPARE(corrected.message, refusal);

        // A record stored before the rule existed: matched 12:00, no entry, ended 11:50.
        QJsonObject legacy = autoRun(QStringLiteral("11111111-1111-4111-8111-111111111111"),
                                     QStringLiteral("CANCELLED_BEFORE_ENTRY"), false);
        legacy.insert(QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-01T11:50:00.000Z"));
        backend.resetRuns(QJsonArray{legacy});
        const QString legacyId = legacy.value(QStringLiteral("run_id")).toString();
        const Answer repaired = correct(backend, legacyId, {{QStringLiteral("ended_at_utc"),
                                                            QStringLiteral("2026-09-01T12:10:00.000Z")}});
        QVERIFY2(repaired.ok, qPrintable(repaired.code + QLatin1Char(' ') + repaired.message));
        const Answer undone = ask(backend, QStringLiteral("UndoRevision"),
                                  {{QStringLiteral("run_id"), legacyId},
                                   {QStringLiteral("expected_revision"), 2},
                                   {QStringLiteral("reason"), QString::fromUtf8("撤销")}});
        QCOMPARE(undone.code, QStringLiteral("ERR_TIME_ORDER"));
        QCOMPARE(undone.message, refusal);
    }

    // DT4-X4: SemanticEventProcessor.CreateRun / AppendPendingRevisions - a run capture
    // recorded opens its chain with a SYSTEM CREATE_AUTO revision describing the row as
    // it was created at the match (DescribeCreation): no job, no entry, no end, result
    // UNKNOWN; whatever was learned or corrected later is not in it. A hand-entered run
    // opens with the player's CREATE_MANUAL instead. The chain ends at the run's revision.
    void everyRunOpensItsRevisionChainWithItsCreation()
    {
        mr::MockBackend backend;
        const Answer page = queryRuns(backend, {{QStringLiteral("include_deleted"), true}});
        const QJsonArray runs = page.payload.value(QStringLiteral("items")).toArray();
        QVERIFY(runs.size() > 50);
        int automatic = 0;
        int manual = 0;
        for (const auto &item : runs) {
            const QJsonObject run = item.toObject();
            const QString runId = run.value(QStringLiteral("run_id")).toString();
            const QJsonArray chain = ask(backend, QStringLiteral("GetRunRevisions"),
                                         {{QStringLiteral("run_id"), runId}})
                                         .payload.value(QStringLiteral("items")).toArray();
            QVERIFY2(!chain.isEmpty(), qPrintable(runId));
            const QJsonObject first = chain.first().toObject();
            QCOMPARE(first.value(QStringLiteral("revision")).toInt(), 1);
            QCOMPARE(chain.last().toObject().value(QStringLiteral("revision")).toInt(),
                     run.value(QStringLiteral("revision")).toInt());
            if (run.value(QStringLiteral("source")).toString() == QLatin1String("MANUAL")) {
                ++manual;
                QCOMPARE(first.value(QStringLiteral("change_kind")).toString(), QStringLiteral("CREATE_MANUAL"));
                QCOMPARE(first.value(QStringLiteral("actor")).toString(), QStringLiteral("USER"));
                continue;
            }
            ++automatic;
            QCOMPARE(first.value(QStringLiteral("change_kind")).toString(), QStringLiteral("CREATE_AUTO"));
            QCOMPARE(first.value(QStringLiteral("actor")).toString(), QStringLiteral("SYSTEM"));
            QCOMPARE(first.value(QStringLiteral("changed_at_utc")), run.value(QStringLiteral("matched_at_utc")));
            QHash<QString, QJsonValue> created;
            const QJsonArray creationChanges = first.value(QStringLiteral("changes")).toArray();
            for (const auto &value : creationChanges) {
                const QJsonObject change = value.toObject();
                QVERIFY(change.value(QStringLiteral("old_value")).isNull());
                created.insert(change.value(QStringLiteral("field")).toString(),
                               change.value(QStringLiteral("new_value")));
            }
            QCOMPARE(created.value(QStringLiteral("run_id")), run.value(QStringLiteral("run_id")));
            QCOMPARE(created.value(QStringLiteral("mentor_roulette_id")), run.value(QStringLiteral("mentor_roulette_id")));
            QCOMPARE(created.value(QStringLiteral("matched_at_utc")), run.value(QStringLiteral("matched_at_utc")));
            QCOMPARE(created.value(QStringLiteral("source")).toString(), QStringLiteral("AUTO_NETWORK"));
            QCOMPARE(created.value(QStringLiteral("result")).toString(), QStringLiteral("UNKNOWN"));
            QVERIFY(created.contains(QStringLiteral("entered_at_utc")));
            QVERIFY(created.value(QStringLiteral("entered_at_utc")).isNull());
            QVERIFY(created.value(QStringLiteral("job_id")).isNull());
            QCOMPARE(created.value(QStringLiteral("soft_deleted")), QJsonValue(false));
        }
        QVERIFY(automatic > 50);
        QVERIFY(manual > 0);
    }

    // DT4-X4: RunMutationService.CreateManualRun - the duty catalogue supplies the zone,
    // and the duty's name and category the request left out; the job catalogue the job's
    // name; an omitted duration is derived from the two times, an explicit null is kept;
    // and RunMutationRules.ValidateFinalValue refuses a record that cannot exist, storing
    // nothing.
    void aManualRunIsCheckedAndCompletedLikeTheCollectorDoes()
    {
        mr::MockBackend backend;
        const QVariantMap duty = mr::DutyCatalog::shared()->lookup(17);
        QVERIFY(duty.value(QStringLiteral("territory_id")).isValid());
        const QJsonObject request{
            {QStringLiteral("content_id"), 17},
            {QStringLiteral("job_id"), 24},
            {QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-02T12:00:00.000Z")},
            {QStringLiteral("entered_at_utc"), QStringLiteral("2026-09-02T12:01:00.000Z")},
            {QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-02T12:20:00.000Z")},
            {QStringLiteral("result"), QStringLiteral("COMPLETED")},
            {QStringLiteral("reason"), QString::fromUtf8("补录")}};
        const auto total = [&backend] {
            return ask(backend, QStringLiteral("QueryRuns"),
                       {{QStringLiteral("filter"), QJsonObject()},
                        {QStringLiteral("page"), 1}, {QStringLiteral("page_size"), 1}})
                .payload.value(QStringLiteral("page_info")).toObject()
                .value(QStringLiteral("total")).toInt();
        };
        const int before = total();

        const Answer created = ask(backend, QStringLiteral("CreateManualRun"), request);
        QVERIFY(created.ok);
        const QJsonObject run = created.payload.value(QStringLiteral("run")).toObject();
        QCOMPARE(run.value(QStringLiteral("territory_id")).toInteger(),
                 duty.value(QStringLiteral("territory_id")).toLongLong());
        QCOMPARE(run.value(QStringLiteral("duty_name")).toString(),
                 duty.value(QStringLiteral("duty_name")).toString());
        QCOMPARE(run.value(QStringLiteral("duty_category")).toString(),
                 duty.value(QStringLiteral("duty_category")).toString());
        QCOMPARE(run.value(QStringLiteral("job_name")).toString(), mr::JobCatalog().jobName(24));
        QVERIFY(run.value(QStringLiteral("job_name")).toString() != QString::fromUtf8("未知"));
        QCOMPARE(run.value(QStringLiteral("duration_ms")).toDouble(), 19 * 60 * 1000.0);

        QJsonObject named = request;
        named.insert(QStringLiteral("duty_name"), QString::fromUtf8("玩家自己写的名字"));
        named.insert(QStringLiteral("duration_ms"), QJsonValue(QJsonValue::Null));
        const QJsonObject kept = ask(backend, QStringLiteral("CreateManualRun"), named)
                                     .payload.value(QStringLiteral("run")).toObject();
        QCOMPARE(kept.value(QStringLiteral("duty_name")).toString(), QString::fromUtf8("玩家自己写的名字"));
        QVERIFY(kept.value(QStringLiteral("duration_ms")).isNull());
        QCOMPARE(total(), before + 2);

        const auto refused = [&backend, &request](const QJsonObject &changes) {
            QJsonObject payload = request;
            for (auto it = changes.constBegin(); it != changes.constEnd(); ++it)
                payload.insert(it.key(), it.value());
            return ask(backend, QStringLiteral("CreateManualRun"), payload).code;
        };
        QCOMPARE(refused({{QStringLiteral("entered_at_utc"), QStringLiteral("2026-09-02T12:30:00.000Z")}}),
                 QStringLiteral("ERR_TIME_ORDER"));
        QCOMPARE(refused({{QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-02T12:05:00.000Z")}}),
                 QStringLiteral("ERR_TIME_ORDER"));
        QCOMPARE(refused({{QStringLiteral("duration_ms"), -1.0}}), QStringLiteral("ERR_NEGATIVE_DURATION"));
        QCOMPARE(total(), before + 2);

        // 76095f0: a hand-entered record keeps its known outcome without recalled times.
        // The duration stays unknown, and StatisticsRepository.IsAttempt counts the record
        // by its result (docs/manual-correction.md §7, docs/statistics-definitions.md §2).
        const QJsonObject statsBefore = backend.dashboardStats({});
        QJsonObject timeless = request;
        for (const auto *field : {"matched_at_utc", "entered_at_utc", "ended_at_utc"})
            timeless.remove(QString::fromLatin1(field));
        const Answer completed = ask(backend, QStringLiteral("CreateManualRun"), timeless);
        QVERIFY2(completed.ok, qPrintable(completed.message));
        QVERIFY(completed.payload.value(QStringLiteral("run")).toObject()
                    .value(QStringLiteral("duration_ms")).isNull());
        timeless.insert(QStringLiteral("result"), QStringLiteral("LEFT_OR_ABANDONED"));
        timeless.insert(QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-02T12:20:00.000Z"));
        const Answer left = ask(backend, QStringLiteral("CreateManualRun"), timeless);
        QVERIFY2(left.ok, qPrintable(left.message));
        QCOMPARE(total(), before + 4);
        const QJsonObject statsAfter = backend.dashboardStats({});
        QCOMPARE(statsAfter.value(QStringLiteral("attempt_count")).toInt(),
                 statsBefore.value(QStringLiteral("attempt_count")).toInt() + 2);
        QCOMPARE(statsAfter.value(QStringLiteral("completed_count")).toInt(),
                 statsBefore.value(QStringLiteral("completed_count")).toInt() + 1);
    }

    // S33-1a: RunMutationService.InitialChanges - a CREATE_MANUAL revision records the
    // whole initial value set, every old value null (docs/manual-correction.md section 2),
    // so what the player first entered stays readable in 修正历史. The mock wrote an
    // empty list, for the runs it created and for its sample one alike.
    void aManualRunsCreationRevisionRecordsEveryInitialValue()
    {
        mr::MockBackend backend;
        const Answer created = ask(backend, QStringLiteral("CreateManualRun"), {
            {QStringLiteral("content_id"), 17},
            {QStringLiteral("job_id"), 24},
            {QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-02T12:00:00.000Z")},
            {QStringLiteral("entered_at_utc"), QStringLiteral("2026-09-02T12:01:00.000Z")},
            {QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-02T12:20:00.000Z")},
            {QStringLiteral("result"), QStringLiteral("COMPLETED")},
            {QStringLiteral("reason"), QString::fromUtf8("补录")}});
        QVERIFY(created.ok);
        const Answer samples = queryRuns(backend, {{QStringLiteral("source"), QJsonArray{QStringLiteral("MANUAL")}}});
        QJsonArray manual = samples.payload.value(QStringLiteral("items")).toArray();
        QCOMPARE(manual.size(), 2);

        const QStringList fields{
            QStringLiteral("content_id"), QStringLiteral("duty_name"), QStringLiteral("duty_category"),
            QStringLiteral("job_id"), QStringLiteral("job_name"), QStringLiteral("role"),
            QStringLiteral("matched_at_utc"), QStringLiteral("entered_at_utc"),
            QStringLiteral("ended_at_utc"), QStringLiteral("duration_ms"), QStringLiteral("result"),
            QStringLiteral("contributes_to_goal"), QStringLiteral("note"), QStringLiteral("joined_in_progress"),
            QStringLiteral("soft_deleted"), QStringLiteral("pending_review"), QStringLiteral("manually_corrected")};
        for (const auto &item : std::as_const(manual)) {
            const QJsonObject run = item.toObject();
            const QJsonObject first = ask(backend, QStringLiteral("GetRunRevisions"),
                                          {{QStringLiteral("run_id"), run.value(QStringLiteral("run_id"))}})
                                          .payload.value(QStringLiteral("items")).toArray().first().toObject();
            QCOMPARE(first.value(QStringLiteral("change_kind")).toString(), QStringLiteral("CREATE_MANUAL"));
            const QJsonArray changes = first.value(QStringLiteral("changes")).toArray();
            QStringList named;
            for (const auto &value : changes) {
                const QJsonObject change = value.toObject();
                const QString field = change.value(QStringLiteral("field")).toString();
                named.append(field);
                QVERIFY2(change.value(QStringLiteral("old_value")).isNull(), qPrintable(field));
                QVERIFY2(change.contains(QStringLiteral("new_value")), qPrintable(field));
                const QJsonValue stored = run.value(field);
                if (field == QLatin1String("pending_review") || field == QLatin1String("soft_deleted")
                    || field == QLatin1String("manually_corrected")) {
                    QCOMPARE(change.value(QStringLiteral("new_value")), QJsonValue(stored.toBool(false)));
                } else {
                    QCOMPARE(change.value(QStringLiteral("new_value")),
                             stored.isUndefined() ? QJsonValue(QJsonValue::Null) : stored);
                }
            }
            QCOMPARE(named, fields);
        }
    }

    // S33-1c: the sample run the player deleted carries its SOFT_DELETE revision
    // (RunMutationService.SoftDeleteRun), and the sample runs crash recovery closed carry
    // the SYSTEM revision CrashRecoveryService writes: before it the run was still in
    // flight (UNKNOWN, no end, not pending review); it closed the run as INTERRUPTED, or
    // as 进本前取消 when it never entered, at LOW confidence and pending review. Recovery
    // never infers a clear.
    void theSampleDeletionAndRecoveriesAreInTheirRevisionChains()
    {
        mr::MockBackend backend;
        const Answer page = queryRuns(backend, {{QStringLiteral("include_deleted"), true}});
        int deleted = 0;
        int recovered = 0;
        const QJsonArray items = page.payload.value(QStringLiteral("items")).toArray();
        for (const auto &item : items) {
            const QJsonObject run = item.toObject();
            const bool isDeleted = run.value(QStringLiteral("soft_deleted")).toBool();
            const bool isPending = run.value(QStringLiteral("pending_review")).toBool();
            if (!isDeleted && !isPending)
                continue;
            const QJsonObject last = lastRevision(backend, run.value(QStringLiteral("run_id")).toString());
            QCOMPARE(last.value(QStringLiteral("revision")).toInt(), run.value(QStringLiteral("revision")).toInt());
            QCOMPARE(run.value(QStringLiteral("revision")).toInt(), 2);
            const QHash<QString, QJsonObject> changes = changesByField(last);
            if (isDeleted) {
                ++deleted;
                QCOMPARE(last.value(QStringLiteral("change_kind")).toString(), QStringLiteral("SOFT_DELETE"));
                QCOMPARE(last.value(QStringLiteral("actor")).toString(), QStringLiteral("USER"));
                QCOMPARE(changes.size(), 1);
                QCOMPARE(changes.value(QStringLiteral("soft_deleted")).value(QStringLiteral("old_value")),
                         QJsonValue(false));
                QCOMPARE(changes.value(QStringLiteral("soft_deleted")).value(QStringLiteral("new_value")),
                         QJsonValue(true));
                continue;
            }
            ++recovered;
            QCOMPARE(last.value(QStringLiteral("change_kind")).toString(), QStringLiteral("CORRECT"));
            QCOMPARE(last.value(QStringLiteral("actor")).toString(), QStringLiteral("SYSTEM"));
            const QString result = run.value(QStringLiteral("result")).toString();
            const bool entered = run.value(QStringLiteral("entered_at_utc")).isString();
            // CrashRecoveryService's own sentences, which name no result token (DT-10).
            QCOMPARE(last.value(QStringLiteral("reason")).toString(),
                     entered ? QString::fromUtf8("程序重启时发现未完结记录，已记为中断并标记待复核。")
                             : QString::fromUtf8("程序重启时发现未完结记录，它尚未进入副本，"
                                                 "已记为进本前取消并标记待复核。"));
            QCOMPARE(result, entered ? QStringLiteral("INTERRUPTED") : QStringLiteral("CANCELLED_BEFORE_ENTRY"));
            QCOMPARE(run.value(QStringLiteral("detection_confidence")).toString(), QStringLiteral("LOW"));
            QVERIFY(run.value(QStringLiteral("ended_at_utc")).isString());
            const auto was = [&changes](const char *field) {
                return changes.value(QLatin1String(field)).value(QStringLiteral("old_value"));
            };
            const auto became = [&changes](const char *field) {
                return changes.value(QLatin1String(field)).value(QStringLiteral("new_value"));
            };
            QCOMPARE(was("result"), QJsonValue(QStringLiteral("UNKNOWN")));
            QCOMPARE(became("result"), QJsonValue(result));
            QVERIFY(changes.contains(QStringLiteral("ended_at_utc")));
            QVERIFY(was("ended_at_utc").isNull());
            QCOMPARE(became("ended_at_utc"), run.value(QStringLiteral("ended_at_utc")));
            QCOMPARE(was("pending_review"), QJsonValue(false));
            QCOMPARE(became("pending_review"), QJsonValue(true));
            QCOMPARE(became("detection_confidence"), QJsonValue(QStringLiteral("LOW")));
            QCOMPARE(last.value(QStringLiteral("changed_at_utc")), run.value(QStringLiteral("ended_at_utc")));
        }
        QCOMPARE(deleted, 1);
        QCOMPARE(recovered, 2);
    }

    // S33-1d: RunMutationService.UndoRevision - revision 1 is the record's creation, and a
    // SYSTEM revision that closed an unfinished run cannot be taken back into the shape it
    // closed (no statistic would count the run and no restart would close it again). Both
    // answer ERR_UNDO_NOT_ALLOWED with the Collector's own sentence; the player's own
    // correction of that run can still be undone.
    void anUndoIsRefusedWhereTheCollectorRefusesIt()
    {
        mr::MockBackend backend;
        const auto undo = [&backend](const QString &runId, int revision) {
            return ask(backend, QStringLiteral("UndoRevision"),
                       {{QStringLiteral("run_id"), runId},
                        {QStringLiteral("expected_revision"), revision},
                        {QStringLiteral("reason"), QString::fromUtf8("撤销")}});
        };

        const QString created = createManualRun(backend);
        const Answer creation = undo(created, 1);
        QCOMPARE(creation.code, QStringLiteral("ERR_UNDO_NOT_ALLOWED"));
        QCOMPARE(creation.message,
                 QString::fromUtf8("第 1 条修订是创建记录本身，无法撤销；如需移除请使用软删除。"));

        const Answer pending = queryRuns(backend, {{QStringLiteral("pending_review"), true}});
        const QJsonArray recovered = pending.payload.value(QStringLiteral("items")).toArray();
        QVERIFY(!recovered.isEmpty());
        for (const auto &item : recovered) {
            const QJsonObject run = item.toObject();
            const Answer refused = undo(run.value(QStringLiteral("run_id")).toString(),
                                        run.value(QStringLiteral("revision")).toInt());
            QCOMPARE(refused.code, QStringLiteral("ERR_UNDO_NOT_ALLOWED"));
            QCOMPARE(refused.message,
                     QString::fromUtf8("这条修订是程序为未完结的记录自动写下的。撤销它会让记录回到无法统计、"
                                       "也无法确认的状态，因此不能撤销；如果判断有误，请直接更正这条记录。"));
        }

        const QString runId = recovered.first().toObject().value(QStringLiteral("run_id")).toString();
        const Answer noted = correct(backend, runId, {{QStringLiteral("note"), QString::fromUtf8("看过了")}});
        QVERIFY(noted.ok);
        const int revision = noted.payload.value(QStringLiteral("revision")).toInt();
        const Answer undone = undo(runId, revision);
        QVERIFY2(undone.ok, qPrintable(undone.code + QLatin1Char(' ') + undone.message));
        QCOMPARE(undone.payload.value(QStringLiteral("revision")).toInt(), revision + 1);
        QVERIFY(undone.payload.value(QStringLiteral("run")).toObject().value(QStringLiteral("pending_review")).toBool());
    }

    // DT-10: RunMutationService.SoftDeleteRun commits with clearPendingReview - a deleted run
    // leaves the review list - and its revision records that change too. Restoring it does
    // not flag it again. The mock kept the flag.
    void aSoftDeleteClearsThePendingReviewFlag()
    {
        mr::MockBackend backend;
        const QJsonArray pending = queryRuns(backend, {{QStringLiteral("pending_review"), true}})
                                       .payload.value(QStringLiteral("items")).toArray();
        QVERIFY(!pending.isEmpty());
        const QJsonObject before = pending.first().toObject();
        const QString runId = before.value(QStringLiteral("run_id")).toString();
        const int revision = before.value(QStringLiteral("revision")).toInt();

        const Answer deleted = ask(backend, QStringLiteral("SoftDeleteRun"),
                                   {{QStringLiteral("run_id"), runId},
                                    {QStringLiteral("expected_revision"), revision},
                                    {QStringLiteral("reason"), QString::fromUtf8("重复记录")}});
        QVERIFY2(deleted.ok, qPrintable(deleted.code + QLatin1Char(' ') + deleted.message));
        const QJsonObject run = deleted.payload.value(QStringLiteral("run")).toObject();
        QVERIFY(run.value(QStringLiteral("soft_deleted")).toBool());
        QVERIFY(!run.value(QStringLiteral("pending_review")).toBool(true));
        const QHash<QString, QJsonObject> changes = changesByField(lastRevision(backend, runId));
        QCOMPARE(changes.size(), 2);
        QCOMPARE(changes.value(QStringLiteral("soft_deleted")).value(QStringLiteral("new_value")), QJsonValue(true));
        QCOMPARE(changes.value(QStringLiteral("pending_review")).value(QStringLiteral("old_value")), QJsonValue(true));
        QCOMPARE(changes.value(QStringLiteral("pending_review")).value(QStringLiteral("new_value")), QJsonValue(false));

        // A restore puts back the 待复核 the deletion cleared: nobody answered it, and it is
        // no 已确认 (owner's decision on audit 2026-11-26 K3-1).
        const Answer restored = ask(backend, QStringLiteral("RestoreRun"),
                                    {{QStringLiteral("run_id"), runId},
                                     {QStringLiteral("expected_revision"), revision + 1},
                                     {QStringLiteral("reason"), QString::fromUtf8("删错了")}});
        QVERIFY(restored.ok);
        const QJsonObject back = restored.payload.value(QStringLiteral("run")).toObject();
        QVERIFY(back.value(QStringLiteral("pending_review")).toBool(false));
        QVERIFY(!back.value(QStringLiteral("review_confirmed")).toBool(false));
        const QHash<QString, QJsonObject> restoredChanges = changesByField(lastRevision(backend, runId));
        QCOMPARE(restoredChanges.value(QStringLiteral("pending_review")).value(QStringLiteral("old_value")), QJsonValue(false));
        QCOMPARE(restoredChanges.value(QStringLiteral("pending_review")).value(QStringLiteral("new_value")), QJsonValue(true));
    }

    // Audit 2026-11-26 K3-1: Run.review_confirmed (已确认) only for a user correction that
    // answered 待复核 or filled a blank the software left, and not after that revision was
    // undone. A correction that overrules the record, a note, 改角色 and a deletion restored
    // never set it.
    void reviewConfirmedFollowsTheCollectorsRule()
    {
        QJsonObject pending = autoRun(QStringLiteral("11111111-1111-4111-8111-111111111111"),
                                      QStringLiteral("INTERRUPTED"), true);
        pending.insert(QStringLiteral("pending_review"), true);
        QJsonObject blank = autoRun(QStringLiteral("22222222-2222-4222-8222-222222222222"),
                                    QStringLiteral("COMPLETED"), true);
        blank.insert(QStringLiteral("job_id"), QJsonValue(QJsonValue::Null));
        blank.insert(QStringLiteral("job_name"), QString::fromUtf8("未知"));
        blank.insert(QStringLiteral("role"), QStringLiteral("UNKNOWN"));
        const QJsonObject settled = autoRun(QStringLiteral("33333333-3333-4333-8333-333333333333"),
                                            QStringLiteral("COMPLETED"), true);
        QJsonObject joined = autoRun(QStringLiteral("44444444-4444-4444-8444-444444444444"),
                                     QStringLiteral("COMPLETED"), true);
        joined.insert(QStringLiteral("joined_in_progress"), true);
        mr::MockBackend backend;
        backend.resetRuns(QJsonArray{pending, blank, settled, joined});
        const QString joinedId = joined.value(QStringLiteral("run_id")).toString();
        const auto confirmed = [](const Answer &answer) {
            return answer.payload.value(QStringLiteral("run")).toObject()
                .value(QStringLiteral("review_confirmed")).toBool(false);
        };
        const QString pendingId = pending.value(QStringLiteral("run_id")).toString();
        const QString blankId = blank.value(QStringLiteral("run_id")).toString();
        const QString settledId = settled.value(QStringLiteral("run_id")).toString();

        // 待复核 answered: confirmed. Undoing that answer takes the mark away again.
        Answer answer = correct(backend, pendingId, {{QStringLiteral("result"), QStringLiteral("COMPLETED")}});
        QVERIFY2(answer.ok, qPrintable(answer.code + QLatin1Char(' ') + answer.message));
        QVERIFY(confirmed(answer));
        const Answer undone = ask(backend, QStringLiteral("UndoRevision"),
                                  {{QStringLiteral("run_id"), pendingId},
                                   {QStringLiteral("expected_revision"), answer.payload.value(QStringLiteral("revision")).toInt()},
                                   {QStringLiteral("reason"), QString::fromUtf8("撤销")}});
        QVERIFY2(undone.ok, qPrintable(undone.code + QLatin1Char(' ') + undone.message));
        QVERIFY(!confirmed(undone));
        QVERIFY(undone.payload.value(QStringLiteral("run")).toObject().value(QStringLiteral("pending_review")).toBool());
        // Sent as false, not left out (re-review RD-5).
        QVERIFY(undone.payload.value(QStringLiteral("run")).toObject().value(QStringLiteral("review_confirmed")).isBool());

        // Undoing that undo brings the answer back, and the mark with it: the answer counts
        // again, the undo itself confirms nothing (re-review RB-1).
        const Answer redone = ask(backend, QStringLiteral("UndoRevision"),
                                  {{QStringLiteral("run_id"), pendingId},
                                   {QStringLiteral("expected_revision"), undone.payload.value(QStringLiteral("revision")).toInt()},
                                   {QStringLiteral("reason"), QString::fromUtf8("撤销撤销")}});
        QVERIFY2(redone.ok, qPrintable(redone.code + QLatin1Char(' ') + redone.message));
        QVERIFY(!redone.payload.value(QStringLiteral("run")).toObject().value(QStringLiteral("pending_review")).toBool(true));
        QVERIFY(confirmed(redone));

        // A blank job filled in: confirmed; a later note keeps it.
        answer = correct(backend, blankId, {{QStringLiteral("job_id"), 24}});
        QVERIFY2(answer.ok, qPrintable(answer.code + QLatin1Char(' ') + answer.message));
        QVERIFY(confirmed(answer));
        answer = correct(backend, blankId, {{QStringLiteral("note"), QString::fromUtf8("补上职业")}});
        QVERIFY(answer.ok);
        QVERIFY(confirmed(answer));

        // A note alone, and a settled outcome overruled, confirm nothing.
        answer = correct(backend, settledId, {{QStringLiteral("note"), QString::fromUtf8("顺利")}});
        QVERIFY(answer.ok);
        QVERIFY(!confirmed(answer));
        answer = correct(backend, settledId, {{QStringLiteral("result"), QStringLiteral("LEFT_OR_ABANDONED")}});
        QVERIFY(answer.ok);
        QVERIFY(markedCorrected(answer));
        QVERIFY(!confirmed(answer));

        // Undoing the player's blanking of a recorded value puts it back; that reads like a
        // blank filled, but an undo is never a confirmation (re-review RB-1).
        answer = correct(backend, joinedId, {{QStringLiteral("joined_in_progress"), QJsonValue(QJsonValue::Null)}});
        QVERIFY2(answer.ok, qPrintable(answer.code + QLatin1Char(' ') + answer.message));
        QVERIFY(!confirmed(answer));
        const Answer unblanked = ask(backend, QStringLiteral("UndoRevision"),
                                     {{QStringLiteral("run_id"), joinedId},
                                      {QStringLiteral("expected_revision"), answer.payload.value(QStringLiteral("revision")).toInt()},
                                      {QStringLiteral("reason"), QString::fromUtf8("撤销")}});
        QVERIFY2(unblanked.ok, qPrintable(unblanked.code + QLatin1Char(' ') + unblanked.message));
        QCOMPARE(unblanked.payload.value(QStringLiteral("run")).toObject().value(QStringLiteral("joined_in_progress")),
                 QJsonValue(true));
        QVERIFY(!confirmed(unblanked));

        // Every Run carries the field, false where nothing confirmed it (re-review RD-5).
        const QJsonArray items = queryRuns(backend, {{QStringLiteral("text"), QString()}})
                                     .payload.value(QStringLiteral("items")).toArray();
        QCOMPARE(items.size(), 4);
        for (const auto &item : items) {
            const QJsonObject run = item.toObject();
            QVERIFY2(run.value(QStringLiteral("review_confirmed")).isBool(),
                     qPrintable(run.value(QStringLiteral("run_id")).toString()));
            const QString id = run.value(QStringLiteral("run_id")).toString();
            const bool expected = id == pendingId || id == blankId;
            QCOMPARE(run.value(QStringLiteral("review_confirmed")).toBool(), expected);
        }
    }

    // DT-10: RunMutationService.CorrectRun marks a run 已修正 only when the correction overrules
    // what the software recorded (RunMutationRules.OverrulesTheRecord). Answering a run pending
    // review, filling a duty or job the software left blank, and the note are no corrections; a
    // recorded time, or a settled outcome changed, is - and the revision then says so. Once
    // marked, a run stays marked. The mock marked every correction.
    void aCorrectionMarksTheRunCorrectedOnlyWhenItOverrulesTheRecord()
    {
        QJsonObject pending = autoRun(QStringLiteral("11111111-1111-4111-8111-111111111111"),
                                      QStringLiteral("INTERRUPTED"), true);
        pending.insert(QStringLiteral("pending_review"), true);
        QJsonObject blank = autoRun(QStringLiteral("22222222-2222-4222-8222-222222222222"),
                                    QStringLiteral("COMPLETED"), true);
        blank.insert(QStringLiteral("job_id"), QJsonValue(QJsonValue::Null));
        blank.insert(QStringLiteral("job_name"), QString::fromUtf8("未知"));
        blank.insert(QStringLiteral("role"), QStringLiteral("UNKNOWN"));
        blank.insert(QStringLiteral("content_id"), QJsonValue(QJsonValue::Null));
        blank.insert(QStringLiteral("duty_name"), QJsonValue(QJsonValue::Null));
        const QJsonObject settled = autoRun(QStringLiteral("33333333-3333-4333-8333-333333333333"),
                                            QStringLiteral("COMPLETED"), true);
        mr::MockBackend backend;
        backend.resetRuns(QJsonArray{pending, blank, settled});

        const auto lastChanges = [&backend](const QString &runId) {
            return changesByField(lastRevision(backend, runId));
        };
        const QString pendingId = pending.value(QStringLiteral("run_id")).toString();
        const QString blankId = blank.value(QStringLiteral("run_id")).toString();
        const QString settledId = settled.value(QStringLiteral("run_id")).toString();

        // How a run pending review went: an answer, not a correction.
        Answer answer = correct(backend, pendingId, {{QStringLiteral("result"), QStringLiteral("COMPLETED")}});
        QVERIFY2(answer.ok, qPrintable(answer.code + QLatin1Char(' ') + answer.message));
        QVERIFY(!markedCorrected(answer));
        QVERIFY(!lastChanges(pendingId).contains(QStringLiteral("manually_corrected")));

        // A job and a duty the software left blank, filled in; then a note.
        answer = correct(backend, blankId, {{QStringLiteral("job_id"), 24}, {QStringLiteral("content_id"), 17}});
        QVERIFY2(answer.ok, qPrintable(answer.code + QLatin1Char(' ') + answer.message));
        QVERIFY(!markedCorrected(answer));
        answer = correct(backend, blankId, {{QStringLiteral("note"), QString::fromUtf8("补上职业")}});
        QVERIFY(answer.ok);
        QVERIFY(!markedCorrected(answer));

        // A recorded time changed: a correction, and its revision says so.
        answer = correct(backend, blankId, {{QStringLiteral("ended_at_utc"),
                                            QStringLiteral("2026-09-01T12:12:00.000Z")}});
        QVERIFY(answer.ok);
        QVERIFY(markedCorrected(answer));
        QVERIFY(lastChanges(blankId).contains(QStringLiteral("manually_corrected")));

        // A settled outcome changed: a correction too.
        answer = correct(backend, settledId, {{QStringLiteral("result"), QStringLiteral("LEFT_OR_ABANDONED")}});
        QVERIFY(answer.ok);
        QVERIFY(markedCorrected(answer));
        QVERIFY(lastChanges(settledId).contains(QStringLiteral("manually_corrected")));

        // Undoing it puts the values back, never the provenance (RunMutationService.Commit):
        // a run once marked stays marked, whatever comes after.
        const Answer undone = ask(backend, QStringLiteral("UndoRevision"),
                                  {{QStringLiteral("run_id"), settledId},
                                   {QStringLiteral("expected_revision"),
                                    answer.payload.value(QStringLiteral("revision")).toInt()},
                                   {QStringLiteral("reason"), QString::fromUtf8("撤销")}});
        QVERIFY2(undone.ok, qPrintable(undone.code + QLatin1Char(' ') + undone.message));
        QCOMPARE(undone.payload.value(QStringLiteral("run")).toObject()
                     .value(QStringLiteral("result")).toString(), QStringLiteral("COMPLETED"));
        QVERIFY(markedCorrected(undone));
        QVERIFY(!lastChanges(settledId).contains(QStringLiteral("manually_corrected")));
        answer = correct(backend, settledId, {{QStringLiteral("note"), QString::fromUtf8("队伍解散")}});
        QVERIFY(answer.ok);
        QVERIFY(markedCorrected(answer));
    }

    // DT-10: RunMutationService.UndoRevision checks the restored run as a whole
    // (RunMutationRules.ValidateFinalValue): putting back a value the rules refuse is refused,
    // with the Collector's own sentence, and nothing is written. Capture stored this run with
    // its match after its entry; the player fixed the match, and undoing that is refused.
    void anUndoIsCheckedAsAWholeLikeTheCollectorDoes()
    {
        QJsonObject captured = autoRun(QStringLiteral("11111111-1111-4111-8111-111111111111"),
                                       QStringLiteral("COMPLETED"), true);
        captured.insert(QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-01T12:05:00.000Z"));
        mr::MockBackend backend;
        backend.resetRuns(QJsonArray{captured});
        const QString runId = captured.value(QStringLiteral("run_id")).toString();

        const Answer fixed = correct(backend, runId, {{QStringLiteral("matched_at_utc"),
                                                      QStringLiteral("2026-09-01T12:00:00.000Z")}});
        QVERIFY2(fixed.ok, qPrintable(fixed.code + QLatin1Char(' ') + fixed.message));
        const Answer undone = ask(backend, QStringLiteral("UndoRevision"),
                                  {{QStringLiteral("run_id"), runId},
                                   {QStringLiteral("expected_revision"), 2},
                                   {QStringLiteral("reason"), QString::fromUtf8("撤销")}});
        QCOMPARE(undone.code, QStringLiteral("ERR_TIME_ORDER"));
        QCOMPARE(undone.message, QString::fromUtf8("匹配时间不能晚于进入副本的时间。"));
        const QJsonArray chain = ask(backend, QStringLiteral("GetRunRevisions"),
                                     {{QStringLiteral("run_id"), runId}})
                                     .payload.value(QStringLiteral("items")).toArray();
        QCOMPARE(chain.size(), 1);
        QCOMPARE(correct(backend, runId, {{QStringLiteral("note"), QStringLiteral("x")}})
                     .payload.value(QStringLiteral("revision")).toInt(), 3);
    }

    // J-3a: RunMutationService.CorrectRun - a correction may not put an automatic run into
    // the shape of one still in flight (UNKNOWN, no end, not pending review): it would leave
    // every statistic and the review list and never be closed again. The run the state
    // machine is still following has that shape already and stays correctable.
    void aCorrectionCannotPutAnAutomaticRunBackInFlight()
    {
        const QString runId = QStringLiteral("11111111-1111-4111-8111-111111111111");
        const QString openId = QStringLiteral("22222222-2222-4222-8222-222222222222");
        QJsonObject open = autoRun(openId, QStringLiteral("UNKNOWN"), true);
        open.insert(QStringLiteral("ended_at_utc"), QJsonValue(QJsonValue::Null));
        open.insert(QStringLiteral("duration_ms"), QJsonValue(QJsonValue::Null));
        mr::MockBackend backend;
        backend.resetRuns(QJsonArray{autoRun(runId, QStringLiteral("COMPLETED"), true), open});

        const Answer refused = correct(backend, runId, {{QStringLiteral("result"), QStringLiteral("UNKNOWN")},
                                                        {QStringLiteral("ended_at_utc"), QJsonValue(QJsonValue::Null)}});
        QCOMPARE(refused.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(refused.message, collectorChinese("mutation.unknown_needs_end"));
        const QJsonObject stored = ask(backend, QStringLiteral("QueryRuns"),
                                       {{QStringLiteral("filter"), QJsonObject{{QStringLiteral("run_id"), QJsonArray{runId}}}}})
                                       .payload.value(QStringLiteral("items")).toArray().at(0).toObject();
        QCOMPARE(stored.value(QStringLiteral("result")).toString(), QStringLiteral("COMPLETED"));
        QCOMPARE(stored.value(QStringLiteral("revision")).toInt(), 1);

        // An unknown result with an end time is a closed run, and may be recorded.
        QVERIFY(correct(backend, runId, {{QStringLiteral("result"), QStringLiteral("UNKNOWN")}}).ok);
        // The run still being followed may be corrected as before.
        QVERIFY(correct(backend, openId, {{QStringLiteral("note"), QStringLiteral("x")}}).ok);
    }

    // J-3b: RunMutationService.Apply / BatchMutateRuns - a mutation resent under the same
    // request_id (HistoryController keeps the id of a request it stopped waiting for) is
    // answered from its first outcome and applied once; the same id for another request is
    // refused with ERR_IDEMPOTENCY_CONFLICT (contracts/error-codes.md).
    void aResentMutationIsAppliedOnceAndAnsweredAsAReplay()
    {
        mr::MockBackend backend;
        const int before = runCount(backend);
        const QJsonObject manual{
            {QStringLiteral("content_id"), 4},
            {QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-02T12:00:00.000Z")},
            {QStringLiteral("entered_at_utc"), QStringLiteral("2026-09-02T12:01:00.000Z")},
            {QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-02T12:20:00.000Z")},
            {QStringLiteral("result"), QStringLiteral("COMPLETED")},
            {QStringLiteral("reason"), QString::fromUtf8("补录")}};
        const QString createId = QStringLiteral("aaaaaaaa-0000-4000-8000-000000000001");
        const Answer created = askWithId(backend, QStringLiteral("CreateManualRun"), manual, createId);
        const Answer resent = askWithId(backend, QStringLiteral("CreateManualRun"), manual, createId);
        QVERIFY2(created.ok, qPrintable(created.code));
        QVERIFY2(resent.ok, qPrintable(resent.code));
        QVERIFY(created.payload.contains(QStringLiteral("idempotent_replay")));
        QVERIFY(!created.payload.value(QStringLiteral("idempotent_replay")).toBool());
        QVERIFY(resent.payload.value(QStringLiteral("idempotent_replay")).toBool());
        const QString runId = created.payload.value(QStringLiteral("run_id")).toString();
        QCOMPARE(resent.payload.value(QStringLiteral("run_id")).toString(), runId);
        QCOMPARE(runCount(backend), before + 1);

        QJsonObject other = manual;
        other.insert(QStringLiteral("note"), QStringLiteral("x"));
        const Answer reused = askWithId(backend, QStringLiteral("CreateManualRun"), other, createId);
        QCOMPARE(reused.code, QStringLiteral("ERR_IDEMPOTENCY_CONFLICT"));
        QCOMPARE(reused.message, collectorChinese("idempotency.request_reused"));
        QCOMPARE(runCount(backend), before + 1);

        const QJsonObject correction{
            {QStringLiteral("run_id"), runId}, {QStringLiteral("expected_revision"), 1},
            {QStringLiteral("changes"), QJsonObject{{QStringLiteral("note"), QString::fromUtf8("核对")}}},
            {QStringLiteral("reason"), QString::fromUtf8("核对")}};
        const QString correctId = QStringLiteral("aaaaaaaa-0000-4000-8000-000000000002");
        QVERIFY(askWithId(backend, QStringLiteral("CorrectRun"), correction, correctId).ok);
        const Answer again = askWithId(backend, QStringLiteral("CorrectRun"), correction, correctId);
        QVERIFY2(again.ok, qPrintable(again.code)); // not ERR_REVISION_CONFLICT, not applied twice
        QVERIFY(again.payload.value(QStringLiteral("idempotent_replay")).toBool());
        QCOMPARE(again.payload.value(QStringLiteral("revision")).toInt(), 2);
        const auto revisions = [&backend, &runId] {
            return ask(backend, QStringLiteral("GetRunRevisions"), {{QStringLiteral("run_id"), runId}})
                .payload.value(QStringLiteral("items")).toArray().size();
        };
        QCOMPARE(revisions(), 2);

        const QJsonObject batch{
            {QStringLiteral("action"), QStringLiteral("soft_delete")},
            {QStringLiteral("reason"), QString::fromUtf8("重复")},
            {QStringLiteral("runs"), QJsonArray{QJsonObject{{QStringLiteral("run_id"), runId},
                                                            {QStringLiteral("expected_revision"), 2}}}}};
        const QString batchId = QStringLiteral("aaaaaaaa-0000-4000-8000-000000000003");
        const Answer deleted = askWithId(backend, QStringLiteral("BatchMutateRuns"), batch, batchId);
        QVERIFY2(deleted.ok, qPrintable(deleted.code));
        const Answer replayed = askWithId(backend, QStringLiteral("BatchMutateRuns"), batch, batchId);
        QVERIFY2(replayed.ok, qPrintable(replayed.code)); // not ERR_ALREADY_DELETED
        QVERIFY(replayed.payload.value(QStringLiteral("idempotent_replay")).toBool());
        QCOMPARE(replayed.payload.value(QStringLiteral("changed_count")).toInt(), 1);
        QCOMPARE(revisions(), 3);

        QJsonObject restore = batch;
        restore.insert(QStringLiteral("action"), QStringLiteral("restore"));
        restore.insert(QStringLiteral("runs"), QJsonArray{QJsonObject{{QStringLiteral("run_id"), runId},
                                                                      {QStringLiteral("expected_revision"), 3}}});
        const Answer reusedBatch = askWithId(backend, QStringLiteral("BatchMutateRuns"), restore, batchId);
        QCOMPARE(reusedBatch.code, QStringLiteral("ERR_IDEMPOTENCY_CONFLICT"));
        QCOMPARE(reusedBatch.message, collectorChinese("history.batch.request_reused"));
        QCOMPARE(revisions(), 3);
    }

    // J-3c: RunMutationService.BatchMutateRuns - a selection whose deletion state does not
    // fit the action is refused with the Collector's own codes and sentences, nothing is
    // applied, and an applied batch says it was no replay.
    void aBatchRefusesAMismatchedDeletionStateWithTheCollectorsCodes()
    {
        const QString liveId = QStringLiteral("11111111-1111-4111-8111-111111111111");
        const QString deletedId = QStringLiteral("22222222-2222-4222-8222-222222222222");
        QJsonObject deleted = autoRun(deletedId, QStringLiteral("COMPLETED"), true);
        deleted.insert(QStringLiteral("soft_deleted"), true);
        mr::MockBackend backend;
        backend.resetRuns(QJsonArray{autoRun(liveId, QStringLiteral("COMPLETED"), true), deleted});
        const auto batch = [&backend](const char *action, const QString &runId) {
            return ask(backend, QStringLiteral("BatchMutateRuns"),
                       {{QStringLiteral("action"), QString::fromLatin1(action)},
                        {QStringLiteral("reason"), QString::fromUtf8("整理")},
                        {QStringLiteral("runs"), QJsonArray{QJsonObject{{QStringLiteral("run_id"), runId},
                                                                        {QStringLiteral("expected_revision"), 1}}}}});
        };

        const Answer again = batch("soft_delete", deletedId);
        QCOMPARE(again.code, QStringLiteral("ERR_ALREADY_DELETED"));
        QCOMPARE(again.message, collectorChinese("history.batch.already_deleted"));
        for (const char *action : {"restore", "purge"}) {
            const Answer refused = batch(action, liveId);
            QCOMPARE(refused.code, QStringLiteral("ERR_NOT_DELETED"));
            QCOMPARE(refused.message, collectorChinese("history.batch.not_deleted"));
        }
        QCOMPARE(runCount(backend), 2);

        const Answer applied = batch("soft_delete", liveId);
        QVERIFY2(applied.ok, qPrintable(applied.code));
        QCOMPARE(applied.payload.value(QStringLiteral("changed_count")).toInt(), 1);
        QVERIFY(applied.payload.contains(QStringLiteral("idempotent_replay")));
        QVERIFY(!applied.payload.value(QStringLiteral("idempotent_replay")).toBool());
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(MockBackendRunCorrections)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    // Keep the developer's real desktop.ini untouched.
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    MockBackendRunCorrectionsTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "MockBackendRunCorrectionsTests.moc"
