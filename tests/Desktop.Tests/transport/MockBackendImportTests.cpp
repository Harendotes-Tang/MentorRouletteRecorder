// ---------------------------------------------------------------------------
// MockBackendImport - the offline backend's run import: preview paging, commit, JSON files,
// duplicate marks and the name-only catalogue preference
// The rest of the mock-vs-Collector checks are in MockBackendTests.cpp; the helpers they share
// are in support/MockBackendRunHelpers.h.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "MockBackendTestSupport.h"
#include "TestCollectorGuard.h"
#include "CollectorText.h"
#include "DutyCatalog.h"
#include "JobCatalog.h"
#include "MockBackend.h"
#include "MockBackendRunHelpers.h"

#include <QFile>
#include <QGuiApplication>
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

/// Commits every row of \a preview.
Answer commitWholePreview(mr::MockBackend &backend, const Answer &preview)
{
    QJsonArray numbers;
    const QJsonArray rows = preview.payload.value(QStringLiteral("rows")).toArray();
    for (const auto &row : rows)
        numbers.append(row.toObject().value(QStringLiteral("row_number")));
    return ask(backend, QStringLiteral("CommitRunImport"),
               {{QStringLiteral("preview_id"), preview.payload.value(QStringLiteral("preview_id"))},
                {QStringLiteral("row_numbers"), numbers},
                {QStringLiteral("confirm_own_records"), true}});
}

} // namespace

namespace {
class MockBackendImportTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void importEntryTextUsesThreeStatesWithoutRelaxingOtherFlags()
    {
        mr::MockBackend backend;
        QJsonArray candidates;
        for (const QString &mode : {QStringLiteral("正常"), QStringLiteral("中途"), QStringLiteral("  "),
                                    QStringLiteral("开局进入"), QStringLiteral("中途加入"), QStringLiteral("随意")})
            candidates.append(QJsonObject{{QStringLiteral("duty_name"), QStringLiteral("合成副本") + mode},
                                           {QStringLiteral("joined_in_progress"), mode}});
        candidates.append(QJsonObject{{QStringLiteral("duty_name"), QStringLiteral("合成非法字段")},
                                       {QStringLiteral("contributes_to_goal"), QStringLiteral("正常")}});
        const Answer preview = ask(backend, QStringLiteral("PreviewRunImport"),
                                   {{QStringLiteral("source_kind"), QStringLiteral("JSON")},
                                    {QStringLiteral("rows"), candidates}});
        QVERIFY2(preview.ok, qPrintable(preview.message));
        const QJsonArray rows = preview.payload.value(QStringLiteral("rows")).toArray();
        QCOMPARE(rows.size(), 7);
        const QList<QJsonValue> expected{false, true, QJsonValue::Null, false, true};
        for (int index = 0; index < expected.size(); ++index) {
            const QJsonObject row = rows[index].toObject();
            QVERIFY(row.value(QStringLiteral("can_import")).toBool());
            QCOMPARE(row.value(QStringLiteral("run")).toObject().value(QStringLiteral("joined_in_progress")), expected[index]);
        }
        QVERIFY(!rows[5].toObject().value(QStringLiteral("can_import")).toBool());
        QVERIFY(!rows[6].toObject().value(QStringLiteral("can_import")).toBool());
    }

    void nativeImportPreservesNestedProvenanceAndHonorsClearing()
    {
        mr::MockBackend backend;
        const QJsonObject metadata{{"source_name", "original.csv"},
                                   {"source_recorded_at", "2026-10-08 18:00:00"},
                                   {"source_recorded_at_utc", "2026-10-08T10:00:00.000Z"}};
        QJsonObject row{{"duty_name", "Imported duty"}, {"import_metadata", metadata}};
        auto preview = [&](const QJsonObject &candidate) {
            return ask(backend, QStringLiteral("PreviewRunImport"),
                       {{"source_kind", "JSON"}, {"source_name", "export.json"},
                        {"time_zone", "+09:00"}, {"rows", QJsonArray{candidate}}});
        };
        const Answer original = preview(row);
        QVERIFY2(original.ok, qPrintable(original.message));
        const QJsonObject first = original.payload.value("rows").toArray().at(0).toObject();
        QVERIFY(first.value("errors").toArray().isEmpty());
        const QJsonObject saved = first.value("run").toObject().value("import_metadata").toObject();
        QCOMPARE(saved.value("source_name"), metadata.value("source_name"));
        QCOMPARE(saved.value("source_recorded_at"), metadata.value("source_recorded_at"));
        QCOMPARE(saved.value("source_recorded_at_utc"), metadata.value("source_recorded_at_utc"));
        row.insert("source_recorded_at", QJsonValue(QJsonValue::Null));
        const Answer cleared = preview(row);
        QVERIFY(cleared.ok);
        const QJsonObject clearedRow = cleared.payload.value("rows").toArray().at(0).toObject();
        const QJsonObject clearedMetadata = clearedRow.value("run").toObject().value("import_metadata").toObject();
        QVERIFY(clearedMetadata.value("source_recorded_at").isNull());
        QVERIFY(clearedMetadata.value("source_recorded_at_utc").isNull());
        QVERIFY(clearedRow.value("candidate").toObject().value("source_recorded_at_utc").isNull());

        const Answer utcOnly = preview({{"duty_name", "Imported duty"}, {"source_recorded_at", ""},
                                        {"source_recorded_at_utc", metadata.value("source_recorded_at_utc")}});
        QVERIFY(utcOnly.ok);
        const auto candidate = utcOnly.payload.value("rows").toArray().at(0).toObject().value("candidate").toObject();
        QCOMPARE(candidate.value("source_recorded_at_utc"), metadata.value("source_recorded_at_utc"));
    }

    void blankSourceKeysUseRowIdentity()
    {
        mr::MockBackend backend;
        const QJsonObject first{{"duty_name", "Imported duty"}, {"source_key", ""}, {"mentor_confirmed", false}};
        const QJsonObject second{{"duty_name", "Imported duty"}, {"source_key", "  "}, {"mentor_confirmed", true}};
        const auto preview = previewImport(backend, QStringLiteral("JSON"), QJsonArray{first, second},
                                           QStringLiteral("test.json"));
        QVERIFY2(preview.ok, qPrintable(preview.message));
        QCOMPARE(importStatuses(preview), (QStringList{QStringLiteral("new"), QStringLiteral("new")}));
        const auto committed = commitWholePreview(backend, preview);
        QVERIFY2(committed.ok, qPrintable(committed.message));
        QCOMPARE(committed.payload.value("imported_count").toInt(), 2);
    }

    void conflictingSourceConfirmationsAreNotDuplicates()
    {
        mr::MockBackend backend;
        const QJsonObject omitted{{"duty_name", "Imported duty"}, {"source_key", "t1"}};
        QJsonObject first = omitted;
        first.insert("mentor_confirmed", false);
        QJsonObject opposite = omitted;
        opposite.insert("mentor_confirmed", true);
        const QJsonArray rows{first, opposite, omitted};
        const auto preview = previewImport(backend, QStringLiteral("JSON"), rows, QStringLiteral("test.json"));
        QVERIFY2(preview.ok, qPrintable(preview.message));
        QCOMPARE(importStatuses(preview), (QStringList{QStringLiteral("new"), QStringLiteral("conflict"), QStringLiteral("duplicate")}));
        const auto committed = commitWholePreview(backend, preview);
        QVERIFY2(committed.ok, qPrintable(committed.message));
        QCOMPARE(importStatuses(committed), (QStringList{QStringLiteral("imported"), QStringLiteral("conflict"), QStringLiteral("duplicate")}));
        const auto again = previewImport(backend, QStringLiteral("JSON"), rows, QStringLiteral("test.json"));
        QCOMPARE(importStatuses(again), (QStringList{QStringLiteral("duplicate"), QStringLiteral("conflict"), QStringLiteral("duplicate")}));
    }

    // S33-1e: MentorRun.IsConfirmedMentor / RunFilterSql - an imported run is a confirmed
    // mentor run when it carries the roulette id, like an automatic one. The mock read a
    // field no contract carries (import_confirmed_mentor) instead.
    void anImportedRunCountsWhenItCarriesTheRouletteId()
    {
        QJsonObject withRoulette = autoRun(QStringLiteral("11111111-1111-4111-8111-111111111111"),
                                           QStringLiteral("COMPLETED"), true);
        withRoulette.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
        QJsonObject withoutRoulette = autoRun(QStringLiteral("22222222-2222-4222-8222-222222222222"),
                                              QStringLiteral("LEFT_OR_ABANDONED"), true);
        withoutRoulette.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
        withoutRoulette.insert(QStringLiteral("mentor_roulette_id"), QJsonValue(QJsonValue::Null));
        withoutRoulette.insert(QStringLiteral("import_confirmed_mentor"), true);
        mr::MockBackend backend;
        backend.resetRuns(QJsonArray{withRoulette, withoutRoulette});

        const QJsonObject stats = backend.dashboardStats({});
        QCOMPARE(stats.value(QStringLiteral("attempt_count")).toInt(), 1);
        QCOMPARE(stats.value(QStringLiteral("completed_count")).toInt(), 1);
        QCOMPARE(stats.value(QStringLiteral("leave_rate")).toDouble(), 0.0);
    }

    // J-4: RunImportService - a preview of edited candidate rows (the screenshot path, and
    // every 重新校验) is classified as a whole and handed out in pages that share one
    // summary; the commit saves the selected rows once, deducts the completions the player
    // says the baseline already holds, and answers a resend from its receipt.
    void anImportIsPreviewedPageByPageAndCommittedOnce()
    {
        const mr::JobCatalog jobs;
        const QString sastasha = mr::DutyCatalog::shared()->lookup(4).value(QStringLiteral("duty_name")).toString();
        QVERIFY(!sastasha.isEmpty());
        const QJsonArray rows{
            QJsonObject{{QStringLiteral("region"), QStringLiteral("CN")}, {QStringLiteral("duty_name"), sastasha}, {QStringLiteral("job_name"), jobs.jobName(19)},
                        {QStringLiteral("result"), QStringLiteral("COMPLETED")},
                        {QStringLiteral("source_recorded_at"), QStringLiteral("2026-08-01")}},
            QJsonObject{{QStringLiteral("region"), QStringLiteral("CN")}, {QStringLiteral("content_id"), 17}, {QStringLiteral("job_id"), 24},
                        {QStringLiteral("result"), QString::fromUtf8("完成")},
                        {QStringLiteral("entered_at_utc"), QStringLiteral("2026-08-02T12:01:00.000Z")},
                        {QStringLiteral("ended_at_utc"), QStringLiteral("2026-08-02T12:20:00.000Z")}},
            QJsonObject{}};
        const QJsonObject source{{QStringLiteral("source_kind"), QStringLiteral("SCREENSHOT")},
                                 {QStringLiteral("source_name"), QString::fromUtf8("截图")},
                                 {QStringLiteral("time_zone"), QStringLiteral("Asia/Shanghai")},
                                 {QStringLiteral("page_size"), 2}, {QStringLiteral("rows"), rows}};
        mr::MockBackend backend;
        backend.setAchievement(2000, 10);
        const int before = runCount(backend);

        const Answer first = ask(backend, QStringLiteral("PreviewRunImport"), source);
        QVERIFY2(first.ok, qPrintable(first.code + QStringLiteral(" ") + first.message));
        const QString previewId = first.payload.value(QStringLiteral("preview_id")).toString();
        QVERIFY(!previewId.isEmpty());
        QCOMPARE(first.payload.value(QStringLiteral("source_kind")).toString(), QStringLiteral("SCREENSHOT"));
        const QJsonObject info = first.payload.value(QStringLiteral("page_info")).toObject();
        QCOMPARE(info.value(QStringLiteral("page")).toInt(), 1);
        QCOMPARE(info.value(QStringLiteral("page_size")).toInt(), 2);
        QCOMPARE(info.value(QStringLiteral("total")).toInt(), 3);
        const QJsonObject summary = first.payload.value(QStringLiteral("summary")).toObject();
        QCOMPARE(summary.value(QStringLiteral("new")).toInt(), 2);
        QCOMPARE(summary.value(QStringLiteral("invalid")).toInt(), 1);
        QCOMPARE(summary.value(QStringLiteral("incomplete")).toInt(), 1);
        QCOMPARE(summary.value(QStringLiteral("total")).toInt(), 3);
        const QJsonArray firstRows = first.payload.value(QStringLiteral("rows")).toArray();
        QCOMPARE(firstRows.size(), 2);
        const QJsonObject named = firstRows.at(0).toObject();
        QCOMPARE(named.value(QStringLiteral("row_number")).toInt(), 1);
        QCOMPARE(named.value(QStringLiteral("status")).toString(), QStringLiteral("new"));
        QVERIFY(named.value(QStringLiteral("can_import")).toBool());
        QVERIFY(named.value(QStringLiteral("incomplete")).toBool());
        const QJsonObject namedRun = named.value(QStringLiteral("run")).toObject();
        QCOMPARE(namedRun.value(QStringLiteral("content_id")).toInt(), 4);
        QCOMPARE(namedRun.value(QStringLiteral("job_id")).toInt(), 19);
        QCOMPARE(namedRun.value(QStringLiteral("source")).toString(), QStringLiteral("IMPORT"));
        QCOMPARE(namedRun.value(QStringLiteral("import_metadata")).toObject()
                     .value(QStringLiteral("source_recorded_at")).toString(), QStringLiteral("2026-08-01"));
        const QJsonArray warnings = named.value(QStringLiteral("warnings")).toArray();
        const QJsonArray warningRefs = named.value(QStringLiteral("warning_refs")).toArray();
        QCOMPARE(warningRefs.size(), warnings.size());
        QVERIFY(warnings.contains(collectorChinese("import.warning.source_date_only")));
        QVERIFY(warnings.contains(collectorChinese("import.warning.time_missing")));
        for (qsizetype i = 0; i < warnings.size(); ++i)
            QVERIFY(sameSentence(warnings.at(i), warningRefs.at(i)));
        const QJsonObject timed = firstRows.at(1).toObject().value(QStringLiteral("run")).toObject();
        QCOMPARE(timed.value(QStringLiteral("duration_ms")).toDouble(), 1140000.0);
        QCOMPARE(timed.value(QStringLiteral("result")).toString(), QStringLiteral("COMPLETED"));

        const Answer second = ask(backend, QStringLiteral("PreviewRunImport"),
                                  {{QStringLiteral("preview_id"), previewId}, {QStringLiteral("page"), 2}});
        QVERIFY2(second.ok, qPrintable(second.message));
        QCOMPARE(second.payload.value(QStringLiteral("summary")).toObject(), summary);
        const QJsonArray secondRows = second.payload.value(QStringLiteral("rows")).toArray();
        QCOMPARE(secondRows.size(), 1);
        const QJsonObject empty = secondRows.at(0).toObject();
        QCOMPARE(empty.value(QStringLiteral("row_number")).toInt(), 3);
        QCOMPARE(empty.value(QStringLiteral("status")).toString(), QStringLiteral("invalid"));
        QVERIFY(empty.value(QStringLiteral("run")).isNull());
        QCOMPARE(empty.value(QStringLiteral("errors")).toArray().at(0).toString(), collectorChinese("import.row.empty"));
        QCOMPARE(ask(backend, QStringLiteral("PreviewRunImport"),
                     {{QStringLiteral("preview_id"), previewId}, {QStringLiteral("page"), 3}}).code,
                 QStringLiteral("ERR_BAD_REQUEST"));

        QCOMPARE(ask(backend, QStringLiteral("CommitRunImport"),
                     {{QStringLiteral("preview_id"), previewId}, {QStringLiteral("row_numbers"), QJsonArray{1}},
                      {QStringLiteral("confirm_own_records"), false}}).message,
                 collectorChinese("import.commit.own_records_required"));
        QCOMPARE(ask(backend, QStringLiteral("CommitRunImport"),
                     {{QStringLiteral("preview_id"), previewId}, {QStringLiteral("row_numbers"), QJsonArray{1, 3}},
                      {QStringLiteral("confirm_own_records"), true}}).message,
                 collectorChinese("import.commit.rows_have_errors"));
        QCOMPARE(runCount(backend), before);

        const QJsonObject commit{{QStringLiteral("preview_id"), previewId},
                                 {QStringLiteral("row_numbers"), QJsonArray{1, 2}},
                                 {QStringLiteral("confirm_own_records"), true},
                                 {QStringLiteral("deduct_from_baseline"), true}};
        const QString commitId = QStringLiteral("bbbbbbbb-0000-4000-8000-000000000001");
        const Answer saved = askWithId(backend, QStringLiteral("CommitRunImport"), commit, commitId);
        QVERIFY2(saved.ok, qPrintable(saved.code + QStringLiteral(" ") + saved.message));
        QCOMPARE(saved.payload.value(QStringLiteral("imported_count")).toInt(), 2);
        QCOMPARE(saved.payload.value(QStringLiteral("replayed")).toBool(), false);
        QCOMPARE(saved.payload.value(QStringLiteral("baseline_deducted_count")).toInt(), 2);
        QCOMPARE(saved.payload.value(QStringLiteral("baseline_completed_count")).toInt(), 8);
        const QJsonArray runIds = saved.payload.value(QStringLiteral("run_ids")).toArray();
        QCOMPARE(runIds.size(), 2);
        const QJsonArray outcomes = saved.payload.value(QStringLiteral("rows")).toArray();
        QCOMPARE(outcomes.size(), 2);
        QCOMPARE(outcomes.at(0).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("imported"));
        QCOMPARE(runCount(backend), before + 2);
        QCOMPARE(backend.dashboardStats({}).value(QStringLiteral("baseline_completed_count")).toInt(), 8);
        const QJsonArray chain = ask(backend, QStringLiteral("GetRunRevisions"),
                                     {{QStringLiteral("run_id"), runIds.at(0)}})
                                     .payload.value(QStringLiteral("items")).toArray();
        QCOMPARE(chain.size(), 1);
        QCOMPARE(chain.at(0).toObject().value(QStringLiteral("change_kind")).toString(), QStringLiteral("IMPORT"));

        // A resend, under the same id or another, is answered from the receipt.
        const Answer resent = askWithId(backend, QStringLiteral("CommitRunImport"), commit, commitId);
        QVERIFY2(resent.ok, qPrintable(resent.message));
        QVERIFY(resent.payload.value(QStringLiteral("replayed")).toBool());
        QCOMPARE(resent.payload.value(QStringLiteral("run_ids")).toArray(), runIds);
        QVERIFY(ask(backend, QStringLiteral("CommitRunImport"), commit).payload.value(QStringLiteral("replayed")).toBool());
        QCOMPARE(runCount(backend), before + 2);
        QCOMPARE(backend.dashboardStats({}).value(QStringLiteral("baseline_completed_count")).toInt(), 8);
        QJsonObject narrower = commit;
        narrower.insert(QStringLiteral("row_numbers"), QJsonArray{1});
        const Answer changed = ask(backend, QStringLiteral("CommitRunImport"), narrower);
        QCOMPARE(changed.code, QStringLiteral("ERR_IDEMPOTENCY_CONFLICT"));
        QCOMPARE(changed.message, collectorChinese("import.commit.selection_changed"));

        // The same rows again are already in the library.
        QJsonObject whole = source;
        whole.remove(QStringLiteral("page_size"));
        const Answer again = ask(backend, QStringLiteral("PreviewRunImport"), whole);
        QVERIFY2(again.ok, qPrintable(again.message));
        QVERIFY(!again.payload.contains(QStringLiteral("page_info")));
        const QJsonArray againRows = again.payload.value(QStringLiteral("rows")).toArray();
        QCOMPARE(againRows.size(), 3);
        QCOMPARE(againRows.at(0).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("duplicate"));
        QCOMPARE(againRows.at(0).toObject().value(QStringLiteral("matching_run_id")), runIds.at(0));
        QVERIFY(!againRows.at(0).toObject().value(QStringLiteral("can_import")).toBool());
    }

    // J-4: the offline backend reads a JSON source the way the Collector does, and refuses -
    // saying so - the table, workbook and backup sources it does not parse.
    void anImportFromJsonIsReadAndOtherFilesAreRefusedOnPurpose()
    {
        mr::MockBackend backend;
        const Answer json = ask(backend, QStringLiteral("PreviewRunImport"),
                                {{QStringLiteral("source_kind"), QStringLiteral("JSON")},
                                 {QStringLiteral("text"), QStringLiteral("[{\"content_id\": 4, \"result\": \"COMPLETED\"}]")}});
        QVERIFY2(json.ok, qPrintable(json.message));
        QCOMPARE(json.payload.value(QStringLiteral("rows")).toArray().size(), 1);
        QCOMPARE(json.payload.value(QStringLiteral("summary")).toObject().value(QStringLiteral("new")).toInt(), 1);
        const Answer notArray = ask(backend, QStringLiteral("PreviewRunImport"),
                                    {{QStringLiteral("source_kind"), QStringLiteral("JSON")},
                                     {QStringLiteral("text"), QStringLiteral("{}")}});
        QCOMPARE(notArray.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(notArray.message,
                 collectorChinese("import.source.unreadable",
                                  {{QStringLiteral("detail"), mr::collector_text::textRef("import.json.not_array")}}));
        const Answer table = ask(backend, QStringLiteral("PreviewRunImport"),
                                 {{QStringLiteral("source_kind"), QStringLiteral("CSV")},
                                  {QStringLiteral("text"), QStringLiteral("duty_name,result\nx,COMPLETED")}});
        QCOMPARE(table.code, QStringLiteral("ERR_BAD_REQUEST"));
        QVERIFY(!table.message.isEmpty());
        QVERIFY(table.message != collectorChinese("ipc.unknown_message_type"));
        QCOMPARE(ask(backend, QStringLiteral("PreviewRunImport"),
                     {{QStringLiteral("source_kind"), QStringLiteral("DOCX")}}).message,
                 collectorChinese("import.preview.kind_unsupported"));

        // RunImportCandidateNormalizer.ParseRegion (audit 2026-11-20 Jb-5): the template's 区服
        // words, in either spelling, name the region as the wire tokens do.
        const Answer words = ask(backend, QStringLiteral("PreviewRunImport"),
            {{QStringLiteral("source_kind"), QStringLiteral("JSON")},
             {QStringLiteral("text"), QString::fromUtf8(
                 "[{\"region\":\"国服\",\"content_id\":4,\"result\":\"完成\"},"
                 "{\"region\":\"國際服\",\"content_id\":2,\"result\":\"完成\"},"
                 "{\"region\":\"繁中服\",\"content_id\":3,\"result\":\"完成\"}]")}});
        QVERIFY2(words.ok, qPrintable(words.message));
        QStringList regions;
        const QJsonArray wordRows = words.payload.value(QStringLiteral("rows")).toArray();
        for (const auto &row : wordRows) {
            QVERIFY(row.toObject().value(QStringLiteral("status")).toString() != QLatin1String("invalid"));
            regions.append(row.toObject().value(QStringLiteral("run")).toObject().value(QStringLiteral("region")).toString());
        }
        QCOMPARE(regions, (QStringList{QStringLiteral("CN"), QStringLiteral("GLOBAL"), QStringLiteral("TC")}));

        // RunImportService.FreezeAndCache (Jb-5): a preview too large to answer in one reply, or
        // whose candidates could not travel back in one re-check request, is refused, paged or not.
        mr::MockBackend crowded;
        crowded.resetRuns({});
        QJsonArray many;
        for (int i = 0; i < 400; ++i) {
            many.append(QJsonObject{{QStringLiteral("content_id"), 4}, {QStringLiteral("result"), QStringLiteral("COMPLETED")},
                                    {QStringLiteral("note"), QString(1000, QChar(0x5907))},
                                    {QStringLiteral("reflection_text"), QString(2000, QChar(0x5FC3))}});
        }
        QJsonObject large{{QStringLiteral("source_kind"), QStringLiteral("JSON")},
                          {QStringLiteral("text"), QString::fromUtf8(QJsonDocument(many).toJson(QJsonDocument::Compact))}};
        QCOMPARE(ask(crowded, QStringLiteral("PreviewRunImport"), large).message, collectorChinese("import.preview.too_large"));
        large.insert(QStringLiteral("page_size"), 50);
        QCOMPARE(ask(crowded, QStringLiteral("PreviewRunImport"), large).message, collectorChinese("import.preview.too_large"));
    }

    // RunReflectionService.Write (audit 2026-11-20 Jb-1): an imported reflection without a
    // recorded mood keeps "unknown" when its text is edited; the player's own record may not
    // take it, and a mood outside the contract is refused with the parser's sentence.
    void anImportedReflectionKeepsItsUnrecordedMood()
    {
        mr::MockBackend backend;
        const Answer preview = previewImport(backend, QStringLiteral("JSON"),
            QJsonArray{QJsonObject{{QStringLiteral("content_id"), 4}, {QStringLiteral("result"), QStringLiteral("COMPLETED")},
                                   {QStringLiteral("reflection_text"), QString::fromUtf8("带新人打完")}}},
            QStringLiteral("notes.json"));
        QVERIFY2(preview.ok, qPrintable(preview.message));
        const Answer imported = commitWholePreview(backend, preview);
        QVERIFY2(imported.ok, qPrintable(imported.message));
        const QString importedId = imported.payload.value(QStringLiteral("run_ids")).toArray().first().toString();
        const auto reflect = [&backend](const QString &runId, const QString &mood) {
            return ask(backend, QStringLiteral("SetRunReflection"),
                       {{QStringLiteral("run_id"), runId}, {QStringLiteral("mood"), mood},
                        {QStringLiteral("text"), QString::fromUtf8("改过的心得")}});
        };
        const Answer edited = reflect(importedId, QStringLiteral("unknown"));
        QVERIFY2(edited.ok, qPrintable(edited.message));

        const QString ownId = createManualRun(backend);
        QVERIFY(!ownId.isEmpty());
        const Answer own = reflect(ownId, QStringLiteral("unknown"));
        QCOMPARE(own.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(own.message, collectorChinese("reflection.unrecorded_mood_import_only"));
        QCOMPARE(reflect(ownId, QStringLiteral("great")).message,
                 collectorChinese("ipc.field.only_values", {{QStringLiteral("field"), QStringLiteral("mood")},
                                                            {QStringLiteral("choices"), QStringLiteral("good / ok / bad")}}));
        QVERIFY(reflect(ownId, QStringLiteral("good")).ok);
    }

    // RV2-5 (audit 2026-10-20 H2-1): RunImportService.PreviewSource - a row without its own
    // identity is known by its own cells (ordinal order, trimmed, empty cells left out) and how
    // many identical rows precede it, never by the whole file it came in. Re-importing an edited
    // file marks only the rows already imported as duplicates, wherever they moved.
    void aReimportedFileMarksOnlyTheRowsAlreadyImportedAsDuplicates()
    {
        const QString sastasha = mr::DutyCatalog::shared()->lookup(4).value(QStringLiteral("duty_name")).toString();
        QVERIFY(!sastasha.isEmpty());
        const auto row = [&sastasha](const char *day, int job) {
            return QJsonObject{{QStringLiteral("duty_name"), sastasha}, {QStringLiteral("job_id"), job},
                               {QStringLiteral("source_recorded_at"), QString::fromLatin1(day)},
                               {QStringLiteral("result"), QString::fromUtf8("通关")}};
        };
        const QString file = QStringLiteral("personal-records.json");
        const QStringList newRows{QStringLiteral("new"), QStringLiteral("new")};

        mr::MockBackend appending;
        appending.resetRuns({});
        const Answer first = previewImport(appending, QStringLiteral("JSON"),
                                           {row("2026-09-01", 21), row("2026-09-02", 21)}, file);
        QVERIFY2(first.ok, qPrintable(first.message));
        QCOMPARE(importStatuses(first), newRows);
        QCOMPARE(commitWholePreview(appending, first).payload.value(QStringLiteral("imported_count")).toInt(), 2);
        const Answer appended = previewImport(appending, QStringLiteral("JSON"),
                                              {row("2026-09-01", 21), row("2026-09-02", 21), row("2026-09-03", 21)}, file);
        QCOMPARE(importStatuses(appended),
                 (QStringList{QStringLiteral("duplicate"), QStringLiteral("duplicate"), QStringLiteral("new")}));
        QVERIFY(!appended.payload.value(QStringLiteral("rows")).toArray().at(0).toObject()
                     .value(QStringLiteral("can_import")).toBool());
        // A padded cell or an empty one added does not change who the row is; another job does.
        QJsonObject padded = row("2026-09-01", 21);
        padded.insert(QStringLiteral("duty_name"), QStringLiteral("  ") + sastasha + QStringLiteral(" "));
        padded.insert(QStringLiteral("note"), QString());
        const Answer edited = previewImport(appending, QStringLiteral("JSON"), {padded, row("2026-09-02", 19)}, file);
        QCOMPARE(importStatuses(edited), (QStringList{QStringLiteral("duplicate"), QStringLiteral("new")}));

        mr::MockBackend moving;
        moving.resetRuns({});
        const QJsonObject twice = row("2026-09-01", 21);
        QCOMPARE(commitWholePreview(moving, previewImport(moving, QStringLiteral("JSON"), {twice, twice}, file))
                     .payload.value(QStringLiteral("imported_count")).toInt(),
                 2);
        const Answer reordered = previewImport(moving, QStringLiteral("JSON"), {row("2026-09-05", 19), twice, twice}, file);
        QCOMPARE(importStatuses(reordered),
                 (QStringList{QStringLiteral("new"), QStringLiteral("duplicate"), QStringLiteral("duplicate")}));
        // A third identical row is a run the library may already hold: offered, never pre-judged new.
        const Answer third = previewImport(moving, QStringLiteral("JSON"), {twice, twice, twice}, file);
        QCOMPARE(importStatuses(third), (QStringList{QStringLiteral("duplicate"), QStringLiteral("duplicate"),
                                                     QStringLiteral("possible_duplicate")}));
        QVERIFY(third.payload.value(QStringLiteral("rows")).toArray().at(2).toObject()
                    .value(QStringLiteral("can_import")).toBool());
    }

    // RV2-5 (audit 2026-10-20 H2-1): RunImportService.FindNearby - a run of the same duty on
    // the same source day, with the same job where both name one, may be this record when at
    // least one of the two has no clock time. Two clock times decide on their own, and a
    // live-captured run has no source day to match.
    void aRowOnTheSameSourceDayAsAnImportedRunIsAPossibleDuplicate()
    {
        const mr::DutyCatalog *duties = mr::DutyCatalog::shared();
        const QString sastasha = duties->lookup(4).value(QStringLiteral("duty_name")).toString();
        const QString other = duties->lookup(17).value(QStringLiteral("duty_name")).toString();
        QVERIFY(!sastasha.isEmpty() && !other.isEmpty() && other != sastasha);
        const auto row = [](const QString &duty, const char *recorded, int job) {
            QJsonObject value{{QStringLiteral("duty_name"), duty},
                              {QStringLiteral("source_recorded_at"), QString::fromLatin1(recorded)},
                              {QStringLiteral("result"), QStringLiteral("COMPLETED")}};
            if (job > 0)
                value.insert(QStringLiteral("job_id"), job);
            return value;
        };

        mr::MockBackend backend;
        // A live-captured run of the duty that day, sorted before any generated id.
        QJsonObject live = autoRun(QStringLiteral("00000000-0000-4000-8000-000000000001"),
                                   QStringLiteral("CANCELLED_BEFORE_ENTRY"), false);
        live.insert(QStringLiteral("content_id"), 4);
        live.insert(QStringLiteral("duty_name"), sastasha);
        live.insert(QStringLiteral("job_id"), 21);
        backend.resetRuns(QJsonArray{live});
        const Answer stored = commitWholePreview(
            backend, previewImport(backend, QStringLiteral("JSON"), {row(sastasha, "2026-09-01", 21)},
                                   QStringLiteral("old.json")));
        QVERIFY2(stored.ok, qPrintable(stored.message));
        const QString storedId = stored.payload.value(QStringLiteral("run_ids")).toArray().at(0).toString();
        QVERIFY(!storedId.isEmpty());

        const Answer pasted = previewImport(backend, QStringLiteral("JSON"),
                                            {row(sastasha, "2026-09-01", 21), row(sastasha, "2026-09-01 20:30", 21),
                                             row(sastasha, "2026.9.1", 0), row(sastasha, "2026-09-01", 19),
                                             row(sastasha, "2026-09-02", 21), row(other, "2026-09-01", 21)},
                                            QString::fromUtf8("粘贴的表格"));
        QVERIFY2(pasted.ok, qPrintable(pasted.message));
        QCOMPARE(importStatuses(pasted),
                 (QStringList{QStringLiteral("possible_duplicate"), QStringLiteral("possible_duplicate"),
                              QStringLiteral("possible_duplicate"), QStringLiteral("new"), QStringLiteral("new"),
                              QStringLiteral("new")}));
        const QJsonArray rows = pasted.payload.value(QStringLiteral("rows")).toArray();
        for (int i = 0; i < 3; ++i) {
            QCOMPARE(rows.at(i).toObject().value(QStringLiteral("matching_run_id")).toString(), storedId);
            QVERIFY(rows.at(i).toObject().value(QStringLiteral("can_import")).toBool());
        }

        mr::MockBackend timed;
        timed.resetRuns({});
        QVERIFY(commitWholePreview(timed, previewImport(timed, QStringLiteral("JSON"),
                                                        {row(sastasha, "2026-09-01 20:30", 21)},
                                                        QStringLiteral("old.json"))).ok);
        QCOMPARE(importStatuses(previewImport(timed, QStringLiteral("JSON"), {row(sastasha, "2026-09-01 22:10", 21)},
                                              QString::fromUtf8("粘贴的表格"))),
                 QStringList{QStringLiteral("new")});
    }

    void nameOnlyImportUsesTheCatalogPreferenceWithoutChangingExplicitIds()
    {
        mr::MockBackend backend;
        const QString asura = QString::fromUtf8("阿修罗歼灭战");
        const Answer answer = previewImport(backend, QStringLiteral("JSON"), {
            QJsonObject{{"duty_name", asura}},
            QJsonObject{{"duty_name", asura}, {"content_id", 69}},
            QJsonObject{{"duty_name", asura}, {"region", "GLOBAL"}},
            QJsonObject{{"duty_name", QString::fromUtf8("赤土红沙")}}
        }, QStringLiteral("names.json"));
        QVERIFY2(answer.ok, qPrintable(answer.message));
        const auto rows = answer.payload.value("rows").toArray();
        QCOMPARE(rows.size(), 4);
        QCOMPARE(rows[0].toObject().value("run").toObject().value("content_id").toInt(), 944);
        QCOMPARE(rows[1].toObject().value("run").toObject().value("content_id").toInt(), 69);
        QVERIFY(rows[2].toObject().value("run").toObject().value("content_id").isNull());
        QVERIFY(rows[3].toObject().value("run").toObject().value("content_id").isNull());
        const Answer stored = commitWholePreview(backend, answer);
        QVERIFY2(stored.ok, qPrintable(stored.message));
        QCOMPARE(stored.payload.value("imported_count").toInt(), 4);
    }

    void catalogPreferenceKeepsOldImportFingerprintsAndPurgeTombstones()
    {
        const QJsonObject source{{"duty_name", QString::fromUtf8("阿修罗歼灭战")},
                                 {"content_id", QJsonValue(QJsonValue::Null)},
                                 {"territory_id", QJsonValue(QJsonValue::Null)},
                                 {"duty_category", QStringLiteral(" ")},
                                 {"source_key", QStringLiteral("legacy-key")}};
        mr::MockBackend backend;
        const Answer current = previewImport(backend, QStringLiteral("JSON"), {source}, QStringLiteral("legacy.json"));
        QVERIFY2(current.ok, qPrintable(current.message));
        const QJsonObject previewRow = current.payload.value("rows").toArray()[0].toObject();
        const QJsonObject candidate = previewRow.value("candidate").toObject();
        QVERIFY(candidate.value("content_id").isNull());
        QVERIFY(candidate.value("territory_id").isNull());
        QCOMPARE(candidate.value("duty_category").toString(), QStringLiteral(" "));
        QJsonObject oldRun = previewRow.value("run").toObject();
        QCOMPARE(oldRun.value("content_id").toInt(), 944);
        const QString oldId = QStringLiteral("aabbccdd-0000-4000-8000-000000000001");
        oldRun.insert("run_id", oldId);
        for (const char *field : {"content_id", "territory_id", "duty_category"})
            oldRun.insert(QLatin1String(field), QJsonValue(QJsonValue::Null));
        // Frozen pre-preference hash of this exact JSON/source_key; no matching by name/date.
        backend.resetRuns({oldRun}, {{QStringLiteral("c95e3a7815dca0b7062cc00620dbe9cad56d3cfe36a37936310dfa985d4699e9"), oldId}});
        const Answer again = previewImport(backend, QStringLiteral("JSON"), {candidate}, QStringLiteral("legacy.json"));
        QCOMPARE(importStatuses(again), QStringList{QStringLiteral("duplicate")});
        QCOMPARE(again.payload.value("rows").toArray()[0].toObject().value("matching_run_id").toString(), oldId);
        const Answer committed = commitWholePreview(backend, again);
        QVERIFY2(committed.ok, qPrintable(committed.message));
        QCOMPARE(committed.payload.value("imported_count").toInt(), 0);
        QCOMPARE(committed.payload.value("duplicate_count").toInt(), 1);
        QCOMPARE(runCount(backend), 1);
        const auto batch = [&](const char *action, int revision) {
            return ask(backend, QStringLiteral("BatchMutateRuns"), {
                {"action", QString::fromLatin1(action)}, {"reason", QStringLiteral("测试清理")},
                {"runs", QJsonArray{QJsonObject{{"run_id", oldId}, {"expected_revision", revision}}}}});
        };
        QVERIFY(batch("soft_delete", 1).ok);
        QVERIFY(batch("purge", 2).ok);
        QCOMPARE(runCount(backend), 0);
        const Answer purged = previewImport(backend, QStringLiteral("JSON"), {candidate}, QStringLiteral("legacy.json"));
        QCOMPARE(importStatuses(purged), QStringList{QStringLiteral("duplicate")});
        const Answer noResurrection = commitWholePreview(backend, purged);
        QVERIFY2(noResurrection.ok, qPrintable(noResurrection.message));
        QCOMPARE(noResurrection.payload.value("imported_count").toInt(), 0);
        QCOMPARE(runCount(backend), 0);
    }

    // RV2-5 (audit 2026-10-20 I3-1): RunImportService.Render - the same card read twice in one
    // batch (overlapping screenshots, one picture added twice) differs only in what the reading
    // added; the later copy is a possible duplicate of the first. The twin key is the duty, the
    // clock time and the reflection text, so date-only rows of one day are never twins.
    void theSameCardTwiceInOneBatchIsOfferedOnceAsNew()
    {
        const mr::JobCatalog jobs;
        const QString sastasha = mr::DutyCatalog::shared()->lookup(4).value(QStringLiteral("duty_name")).toString();
        QVERIFY(!sastasha.isEmpty());
        const auto card = [&](const QString &text, const char *time, int job) {
            return QJsonObject{{QStringLiteral("duty_name"), sastasha}, {QStringLiteral("job_name"), jobs.jobName(job)},
                               {QStringLiteral("reflection_text"), text},
                               {QStringLiteral("source_recorded_at"), QString::fromLatin1(time)},
                               {QStringLiteral("result"), QStringLiteral("COMPLETED")}};
        };
        const QString thought = QString::fromUtf8("合成截图心得");
        QJsonObject overlapping = card(thought, "2026-10-08 20:30:00", 19);
        overlapping.insert(QStringLiteral("warnings"), QJsonArray{QString::fromUtf8("职业是按图标推测的")});
        mr::MockBackend backend;
        backend.resetRuns({});
        const Answer preview = previewImport(
            backend, QStringLiteral("SCREENSHOT"),
            {card(thought, "2026-10-08 20:30:00", 21), card(QString::fromUtf8("另一条心得"), "2026-10-08 20:30:00", 21),
             card(thought, "2026-10-08 20:30:00", 21), overlapping, card(thought, "2026-10-08 21:30:00", 21)},
            QString::fromUtf8("合成截图 等 2 张截图"));
        QVERIFY2(preview.ok, qPrintable(preview.message));
        QCOMPARE(importStatuses(preview),
                 (QStringList{QStringLiteral("new"), QStringLiteral("new"), QStringLiteral("possible_duplicate"),
                              QStringLiteral("possible_duplicate"), QStringLiteral("new")}));
        const QJsonArray rows = preview.payload.value(QStringLiteral("rows")).toArray();
        const QString firstCopy = rows.at(0).toObject().value(QStringLiteral("run")).toObject()
                                      .value(QStringLiteral("run_id")).toString();
        QVERIFY(!firstCopy.isEmpty());
        QCOMPARE(rows.at(2).toObject().value(QStringLiteral("matching_run_id")).toString(), firstCopy);
        QCOMPARE(rows.at(3).toObject().value(QStringLiteral("matching_run_id")).toString(), firstCopy);
        QVERIFY(rows.at(2).toObject().value(QStringLiteral("can_import")).toBool());
        QCOMPARE(preview.payload.value(QStringLiteral("summary")).toObject()
                     .value(QStringLiteral("possible_duplicate")).toInt(),
                 2);

        const QJsonObject dateOnly{{QStringLiteral("duty_name"), sastasha}, {QStringLiteral("job_id"), 21},
                                   {QStringLiteral("source_recorded_at"), QStringLiteral("2026-10-09")},
                                   {QStringLiteral("result"), QStringLiteral("COMPLETED")}};
        QCOMPARE(importStatuses(previewImport(backend, QStringLiteral("SCREENSHOT"), {dateOnly, dateOnly},
                                              QString::fromUtf8("截图"))),
                 (QStringList{QStringLiteral("new"), QStringLiteral("new")}));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(MockBackendImport)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    // Keep the developer's real desktop.ini untouched.
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    MockBackendImportTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "MockBackendImportTests.moc"
