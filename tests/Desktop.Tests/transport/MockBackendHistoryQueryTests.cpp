// ---------------------------------------------------------------------------
// MockBackendHistoryQuery - the offline backend's history reads: QueryRuns filters, paging and sort,
// calendar days and the statistics tables
// The rest of the mock-vs-Collector checks are in MockBackendTests.cpp; the helpers they share
// are in support/MockBackendRunHelpers.h.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "MockBackendTestSupport.h"
#include "TestCollectorGuard.h"
#include "DutyCatalog.h"
#include "Formatters.h"
#include "JobCatalog.h"
#include "MockBackend.h"
#include "MockBackendRunHelpers.h"

#include <QDateTime>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QStandardPaths>
#include <QTest>
#include <QTimeZone>

namespace {

using mrtest::Answer;
using mrtest::ask;
using mrtest::askWithId;
using mrtest::autoRun;
using mrtest::collectorChinese;
using mrtest::importStatuses;
using mrtest::previewImport;
using mrtest::runCount;

/// The ids of the runs \a filter finds, sorted.
QStringList foundRunIds(mr::MockBackend &backend, const QJsonObject &filter)
{
    QStringList ids;
    const QJsonArray items = queryRuns(backend, filter).payload.value(QStringLiteral("items")).toArray();
    for (const auto &item : items)
        ids.append(item.toObject().value(QStringLiteral("run_id")).toString());
    ids.sort();
    return ids;
}

/// The attempts of every row of a statistics table, added up.
int totalAttempts(const QJsonArray &rows)
{
    int total = 0;
    for (const auto &row : rows)
        total += row.toObject().value(QStringLiteral("attempt_count")).toInt();
    return total;
}

} // namespace

namespace {
class MockBackendHistoryQueryTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void unnamedAllianceStatisticsPreserveCustomCategory()
    {
        mr::MockBackend backend;
        QJsonObject row = autoRun(QStringLiteral("custom-alliance"), QStringLiteral("COMPLETED"), true);
        row.insert(QStringLiteral("content_id"), 92);
        row.insert(QStringLiteral("duty_name"), QJsonValue::Null);
        row.insert(QStringLiteral("duty_category"), QStringLiteral("个人分类"));
        backend.resetRuns(QJsonArray{row});
        const QJsonArray stats = backend.dungeonStats({});
        QCOMPARE(stats.size(), 1);
        QCOMPARE(stats.first().toObject().value(QStringLiteral("duty_category")).toString(),
                 QStringLiteral("个人分类"));
        row.insert(QStringLiteral("duty_category"), QStringLiteral("大型任务"));
        backend.resetRuns(QJsonArray{row});
        QCOMPARE(backend.dungeonStats({}).first().toObject()
                     .value(QStringLiteral("duty_category")).toString(), QStringLiteral("团队任务"));
    }

    void categoryFiltersDoNotInferMissingNonAllianceFacts()
    {
        mr::MockBackend backend;
        QJsonObject row = autoRun(QStringLiteral("unknown-raid-category"), QStringLiteral("COMPLETED"), true);
        row.insert(QStringLiteral("content_id"), 986);
        row.insert(QStringLiteral("duty_category"), QJsonValue::Null);
        backend.resetRuns(QJsonArray{row});
        const Answer filtered = ask(backend, QStringLiteral("QueryRuns"),
            {{QStringLiteral("filter"), QJsonObject{{QStringLiteral("duty_category"),
                                                    QJsonArray{QStringLiteral("大型任务")}}}}});
        QVERIFY(filtered.ok);
        QCOMPARE(filtered.payload.value(QStringLiteral("page_info")).toObject()
                     .value(QStringLiteral("total")).toInt(), 0);
        QCOMPARE(mr::DutyCatalog::shared()->enrich(row.toVariantMap())
                     .value(QStringLiteral("duty_category")).toString(), QStringLiteral("大型任务"));
    }

    void allianceCategoryFiltersUseTheDisplayedClassification()
    {
        mr::MockBackend backend;
        const Answer all = ask(backend, QStringLiteral("QueryRuns"),
                               {{QStringLiteral("page"), 1}, {QStringLiteral("page_size"), 200}});
        QVERIFY(all.ok);
        const QSet<int> allianceIds{92, 102, 111, 120, 168, 220, 281, 550, 636,
                                   700, 736, 779, 866, 911, 962, 1015, 1058, 1117};
        QSet<QString> expected;
        const QJsonArray allItems = all.payload.value(QStringLiteral("items")).toArray();
        for (const auto &value : allItems) {
            const QJsonObject run = value.toObject();
            if (allianceIds.contains(run.value(QStringLiteral("content_id")).toInt())
                || run.value(QStringLiteral("duty_category")).toString() == QString::fromUtf8("团队任务"))
                expected.insert(run.value(QStringLiteral("run_id")).toString());
        }
        QVERIFY(!expected.isEmpty());
        const auto query = [&backend](const char *category) {
            return queryRuns(backend, {{QStringLiteral("duty_category"), QJsonArray{QString::fromUtf8(category)}}});
        };
        const Answer team = query("团队任务");
        QVERIFY(team.ok);
        QSet<QString> actual;
        const QJsonArray teamItems = team.payload.value(QStringLiteral("items")).toArray();
        for (const auto &value : teamItems)
            actual.insert(value.toObject().value(QStringLiteral("run_id")).toString());
        QCOMPARE(actual, expected);
        QCOMPARE(team.payload.value(QStringLiteral("page_info")).toObject().value(QStringLiteral("total")).toInt(),
                 static_cast<int>(expected.size()));
        const Answer raid = query("大型任务");
        QVERIFY(raid.ok);
        const QJsonArray raidItems = raid.payload.value(QStringLiteral("items")).toArray();
        for (const auto &value : raidItems)
            QVERIFY(!expected.contains(value.toObject().value(QStringLiteral("run_id")).toString()));
    }

    // RunFilterSql: reflection_text is a substring of the reflection body, OR with
    // text; a run without a reflection never matches it, and QueryRunCalendarDays
    // accepts the field.
    void reflectionTextSearchesOnlyReflectionBodiesOrWithOriginalText()
    {
        mr::MockBackend backend;
        const auto row = [](const QString &id, const QString &note, const QString &reflection) {
            QJsonObject run = autoRun(id, QStringLiteral("COMPLETED"), true);
            run.insert(QStringLiteral("note"), note);
            if (!reflection.isEmpty())
                run.insert(QStringLiteral("reflection"), QJsonObject{{QStringLiteral("mood"), QStringLiteral("good")},
                                                                     {QStringLiteral("text"), reflection}});
            return run;
        };
        backend.resetRuns(QJsonArray{
            row(QStringLiteral("reflected"), QStringLiteral("unrelated"), QString::fromUtf8("带新人打灯塔，一次过")),
            row(QStringLiteral("note"), QString::fromUtf8("备注提到灯塔"), QString()),
            row(QStringLiteral("other"), QStringLiteral("unrelated"), QStringLiteral("nothing in common")),
            row(QStringLiteral("none"), QStringLiteral("unrelated"), QString())});
        QCOMPARE(foundRunIds(backend, {{QStringLiteral("reflection_text"), QString::fromUtf8("灯塔")}}),
                 QStringList{QStringLiteral("reflected")});
        QCOMPARE(foundRunIds(backend, {{QStringLiteral("text"), QString::fromUtf8("灯塔")},
                                       {QStringLiteral("reflection_text"), QString::fromUtf8("灯塔")}}),
                 (QStringList{QStringLiteral("note"), QStringLiteral("reflected")}));
        QCOMPARE(foundRunIds(backend, {{QStringLiteral("text"), QString::fromUtf8("灯塔")},
                                       {QStringLiteral("reflection_text"), QString::fromUtf8("灯塔")},
                                       {QStringLiteral("with_reflection"), true}}),
                 QStringList{QStringLiteral("reflected")});
        QCOMPARE(foundRunIds(backend, {{QStringLiteral("reflection_text"), QStringLiteral("  ")}}).size(), 4);
        const Answer calendar = ask(backend, QStringLiteral("QueryRunCalendarDays"),
            {{QStringLiteral("month"), QStringLiteral("2026-09")},
             {QStringLiteral("filter"), QJsonObject{{QStringLiteral("reflection_text"), QString::fromUtf8("灯塔")}}}});
        QVERIFY2(calendar.ok, qPrintable(calendar.message));
    }

    void localizedNameSearchPreservesOriginalNotesAndOtherFilters()
    {
        mr::MockBackend backend;
        const auto row = [](const QString &id, int jobId, const QString &jobName, const QString &note) {
            QJsonObject run = autoRun(id, QStringLiteral("COMPLETED"), true);
            run.insert(QStringLiteral("job_id"), jobId);
            run.insert(QStringLiteral("job_name"), jobName);
            run.insert(QStringLiteral("note"), note);
            return run;
        };
        backend.resetRuns(QJsonArray{
            row(QStringLiteral("job"), 19, QString::fromUtf8("骑士"), QStringLiteral("unrelated")),
            row(QStringLiteral("note"), 24, QString::fromUtf8("白魔法师"), QStringLiteral("helped a Paladin")),
            row(QStringLiteral("alias-in-note"), 24, QString::fromUtf8("白魔法师"), QString::fromUtf8("helped 骑士")),
            row(QStringLiteral("unrelated"), 24, QString::fromUtf8("白魔法师"), QStringLiteral("unrelated"))});
        const auto query = [&backend](const QJsonObject &filter) {
            return ask(backend, QStringLiteral("QueryRuns"), {{QStringLiteral("filter"), filter}});
        };
        QJsonObject filter{{QStringLiteral("text"), QStringLiteral("Paladin")},
                           {QStringLiteral("name_text"), QString::fromUtf8("骑士")}};
        const Answer both = query(filter);
        QVERIFY(both.ok);
        QCOMPARE(both.payload.value(QStringLiteral("page_info")).toObject().value(QStringLiteral("total")).toInt(), 2);
        const Answer names = query({{QStringLiteral("name_text"), QString::fromUtf8("骑士")}});
        QCOMPARE(names.payload.value(QStringLiteral("items")).toArray().size(), 1);
        QCOMPARE(names.payload.value(QStringLiteral("items")).toArray().first().toObject()
                     .value(QStringLiteral("run_id")).toString(), QStringLiteral("job"));
        filter.insert(QStringLiteral("job_id"), QJsonArray{24});
        const Answer constrained = query(filter);
        QCOMPARE(constrained.payload.value(QStringLiteral("items")).toArray().size(), 1);
        QCOMPARE(constrained.payload.value(QStringLiteral("items")).toArray().first().toObject()
                     .value(QStringLiteral("run_id")).toString(), QStringLiteral("note"));
        const Answer calendar = ask(backend, QStringLiteral("QueryRunCalendarDays"),
            {{QStringLiteral("month"), QStringLiteral("2026-09")}, {QStringLiteral("filter"), filter}});
        QVERIFY2(calendar.ok, qPrintable(calendar.message));
        QCOMPARE(calendar.payload.value(QStringLiteral("days")).toArray(), QJsonArray{QStringLiteral("2026-09-01")});

        // RunFilterSql.Build tests each column on its own (audit 2026-11-20 Jb-3): 「灯塔白」 spans
        // the end of a duty name and the start of a job name and finds nothing. A Chinese job
        // name or alias (AddChineseJobMatch) also finds that job's runs by job_id, and a run
        // without a job id by any of the job's names.
        QJsonObject lighthouse = row(QStringLiteral("boundary"), 24, QString::fromUtf8("白魔法师"), QStringLiteral("unrelated"));
        lighthouse.insert(QStringLiteral("duty_name"), QString::fromUtf8("天狼星灯塔"));
        QJsonObject nameOnly = row(QStringLiteral("name-only"), 24, QStringLiteral("WHM"), QStringLiteral("unrelated"));
        nameOnly.insert(QStringLiteral("job_id"), QJsonValue(QJsonValue::Null));
        backend.resetRuns(QJsonArray{
            lighthouse, nameOnly,
            row(QStringLiteral("english"), 24, QStringLiteral("White Mage"), QStringLiteral("unrelated")),
            row(QStringLiteral("paladin"), 19, QString::fromUtf8("骑士"), QStringLiteral("unrelated"))});
        const auto found = [&backend](const QString &text) {
            return foundRunIds(backend, {{QStringLiteral("text"), text}});
        };
        QCOMPARE(found(QString::fromUtf8("灯塔白")), QStringList{});
        const QStringList whiteMages{QStringLiteral("boundary"), QStringLiteral("english"), QStringLiteral("name-only")};
        QCOMPARE(found(QString::fromUtf8("白魔")), whiteMages);
        QCOMPARE(found(QString::fromUtf8("白魔法师")), whiteMages);
    }

    // RunFilterSql: name_exact matches duty_name or job_name by equality, OR with
    // text; 骑士 must not find 暗黑骑士, nor 万魔殿 边境之狱4 its Savage mode.
    void exactNamesMatchOnlyTheNamedJobsAndDuties()
    {
        mr::MockBackend backend;
        const auto row = [](const QString &id, const QString &jobName, const QString &dutyName,
                            const QString &note = QStringLiteral("unrelated")) {
            QJsonObject run = autoRun(id, QStringLiteral("COMPLETED"), true);
            run.insert(QStringLiteral("job_name"), jobName);
            run.insert(QStringLiteral("duty_name"), dutyName);
            run.insert(QStringLiteral("note"), note);
            return run;
        };
        const QString whiteMage = QString::fromUtf8("白魔法师");
        const QString sastasha = QString::fromUtf8("天然要害沙斯塔夏溶洞");
        backend.resetRuns(QJsonArray{
            row(QStringLiteral("paladin"), QString::fromUtf8("骑士"), sastasha),
            row(QStringLiteral("dark-knight"), QString::fromUtf8("暗黑骑士"), sastasha),
            row(QStringLiteral("note"), whiteMage, sastasha, QStringLiteral("helped a Paladin")),
            row(QStringLiteral("alias-in-note"), whiteMage, sastasha, QString::fromUtf8("骑士")),
            row(QStringLiteral("normal"), whiteMage, QString::fromUtf8("万魔殿 边境之狱4")),
            row(QStringLiteral("savage"), whiteMage, QString::fromUtf8("零式万魔殿 边境之狱4"))});
        const QJsonArray names{QString::fromUtf8("骑士"), QString::fromUtf8("万魔殿 边境之狱4")};
        QCOMPARE(foundRunIds(backend, {{QStringLiteral("name_exact"), names}}),
                 (QStringList{QStringLiteral("normal"), QStringLiteral("paladin")}));
        QCOMPARE(foundRunIds(backend, {{QStringLiteral("text"), QStringLiteral("Paladin")},
                                       {QStringLiteral("name_exact"), names}}),
                 (QStringList{QStringLiteral("normal"), QStringLiteral("note"), QStringLiteral("paladin")}));
        QCOMPARE(foundRunIds(backend, {{QStringLiteral("name_exact"), QJsonArray{QString::fromUtf8("骑")}}}),
                 QStringList{});
        QCOMPARE(foundRunIds(backend, {{QStringLiteral("name_exact"), QJsonArray{}}}).size(), 6);

        const Answer calendar = ask(backend, QStringLiteral("QueryRunCalendarDays"),
            {{QStringLiteral("month"), QStringLiteral("2026-09")},
             {QStringLiteral("filter"), QJsonObject{{QStringLiteral("name_exact"), names}}}});
        QVERIFY2(calendar.ok, qPrintable(calendar.message));
    }

    void calendarDaysUseFullSetIgnoreDateBoundsAndKeepLocalHistoryDays()
    {
        mr::MockBackend backend;
        QJsonArray rows;
        const auto archival = [](const QString &id, const QString &day, int job, bool deleted) {
            QJsonObject row = autoRun(id, QStringLiteral("COMPLETED"), false);
            row.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
            row.insert(QStringLiteral("matched_at_utc"), QJsonValue::Null);
            row.insert(QStringLiteral("ended_at_utc"), QJsonValue::Null);
            row.insert(QStringLiteral("job_id"), job);
            row.insert(QStringLiteral("soft_deleted"), deleted);
            row.insert(QStringLiteral("import_metadata"), QJsonObject{
                {QStringLiteral("source_recorded_at"), day},
                {QStringLiteral("source_recorded_at_utc"), QJsonValue::Null}});
            return row;
        };
        for (int i = 0; i < 205; ++i)
            rows.append(archival(QString::number(i), QStringLiteral("2026-09-01"), 24, false));
        rows.append(archival(QStringLiteral("last"), QStringLiteral("2026/9/30"), 24, false));
        rows.append(archival(QStringLiteral("deleted"), QStringLiteral("2026-09-15"), 19, true));
        rows.append(archival(QStringLiteral("unknown"), QStringLiteral("unknown"), 24, false));
        rows.append(archival(QStringLiteral("invalid"), QStringLiteral("2026-09-31"), 24, false));
        const QDateTime boundary(QDate(2026, 9, 1), QTime(0, 1), QTimeZone::systemTimeZone());
        QJsonObject instant = autoRun(QStringLiteral("instant"), QStringLiteral("COMPLETED"), true);
        instant.insert(QStringLiteral("matched_at_utc"), boundary.toUTC().toString(Qt::ISODateWithMs));
        instant.insert(QStringLiteral("job_id"), 25);
        rows.append(instant);
        QJsonObject historicalPending = archival(QStringLiteral("historical-pending"), QStringLiteral("2026-09-20"), 26, false);
        historicalPending.insert(QStringLiteral("pending_review"), true);
        rows.append(historicalPending);
        QJsonObject livePending = instant;
        livePending.insert(QStringLiteral("run_id"), QStringLiteral("live-pending"));
        livePending.insert(QStringLiteral("job_id"), 26);
        livePending.insert(QStringLiteral("pending_review"), true);
        rows.append(livePending);
        backend.resetRuns(rows);
        QJsonObject filter{{QStringLiteral("job_id"), QJsonArray{24}},
            {QStringLiteral("from_utc"), QStringLiteral("2026-09-02T00:00:00.000Z")},
            {QStringLiteral("to_utc"), QStringLiteral("2026-09-03T00:00:00.000Z")},
            {QStringLiteral("history_from_day"), QStringLiteral("2026-09-02")},
            {QStringLiteral("history_to_day"), QStringLiteral("2026-09-03")}};
        const auto query = [&] {
            return ask(backend, QStringLiteral("QueryRunCalendarDays"), {
                {QStringLiteral("month"), QStringLiteral("2026-09")}, {QStringLiteral("filter"), filter}});
        };
        Answer answer = query();
        QVERIFY(answer.ok);
        QCOMPARE(answer.payload.value(QStringLiteral("days")).toArray(),
            QJsonArray({QStringLiteral("2026-09-01"), QStringLiteral("2026-09-30")}));
        filter.insert(QStringLiteral("job_id"), QJsonArray{19});
        QVERIFY(query().payload.value(QStringLiteral("days")).toArray().isEmpty());
        filter.insert(QStringLiteral("deleted_only"), true);
        QCOMPARE(query().payload.value(QStringLiteral("days")).toArray(), QJsonArray{QStringLiteral("2026-09-15")});
        filter = {{QStringLiteral("job_id"), QJsonArray{25}}};
        QCOMPARE(query().payload.value(QStringLiteral("days")).toArray(), QJsonArray{QStringLiteral("2026-09-01")});
        filter = {{QStringLiteral("job_id"), QJsonArray{26}}, {QStringLiteral("pending_review"), true}};
        QCOMPARE(query().payload.value(QStringLiteral("days")).toArray(), QJsonArray{QStringLiteral("2026-09-01")});
        const Answer invalid = ask(backend, QStringLiteral("QueryRunCalendarDays"), {{QStringLiteral("month"), QStringLiteral("2026-13")}});
        QVERIFY(!invalid.ok);
        QCOMPARE(invalid.code, QStringLiteral("ERR_BAD_REQUEST"));
        QVERIFY(!ask(backend, QStringLiteral("QueryRunCalendarDays"), {
            {QStringLiteral("month"), QStringLiteral("2026-09")}, {QStringLiteral("page"), 1}}).ok);
        QVERIFY(!ask(backend, QStringLiteral("QueryRunCalendarDays"), {
            {QStringLiteral("month"), QStringLiteral("2026-09")},
            {QStringLiteral("filter"), QJsonObject{{QStringLiteral("unexpected"), true}}}}).ok);
    }

    // OJ-6: RunFilterSql - pending_review false keeps only the runs that are
    // not flagged; omitted is no constraint (schema RunFilter.pending_review).
    void pendingReviewFalseKeepsOnlyRunsThatAreNotFlagged()
    {
        mr::MockBackend backend;
        const int all = queryRuns(backend).payload.value(QStringLiteral("page_info")).toObject()
                            .value(QStringLiteral("total")).toInt();
        const Answer flagged = queryRuns(backend, {{QStringLiteral("pending_review"), true}});
        const Answer clear = queryRuns(backend, {{QStringLiteral("pending_review"), false}});
        const int flaggedTotal = flagged.payload.value(QStringLiteral("page_info")).toObject()
                                     .value(QStringLiteral("total")).toInt();
        QVERIFY(flaggedTotal > 0);
        QCOMPARE(clear.payload.value(QStringLiteral("page_info")).toObject()
                     .value(QStringLiteral("total")).toInt(), all - flaggedTotal);
        const QJsonArray clearItems = clear.payload.value(QStringLiteral("items")).toArray();
        for (const auto &item : clearItems)
            QVERIFY(!item.toObject().value(QStringLiteral("pending_review")).toBool());
    }

    // OJ-6: RunRepository.Query - NULLs last in both directions, run_id breaks ties.
    void anAscendingSortKeepsMissingValuesLast()
    {
        mr::MockBackend backend;
        const Answer page = ask(backend, QStringLiteral("QueryRuns"),
                                {{QStringLiteral("filter"), QJsonObject()},
                                 {QStringLiteral("page"), 1}, {QStringLiteral("page_size"), 200},
                                 {QStringLiteral("sort"), QJsonObject{
                                      {QStringLiteral("field"), QStringLiteral("ended_at_utc")},
                                      {QStringLiteral("direction"), QStringLiteral("asc")}}}});
        const QJsonArray items = page.payload.value(QStringLiteral("items")).toArray();
        QVERIFY(items.size() > 2);
        bool sawNull = false;
        QString previous;
        for (const auto &item : items) {
            const QJsonValue ended = item.toObject().value(QStringLiteral("ended_at_utc"));
            if (ended.isNull()) {
                sawNull = true;
                continue;
            }
            QVERIFY2(!sawNull, "a run with an end time sorted after one without");
            QVERIFY(ended.toString() >= previous);
            previous = ended.toString();
        }
        QVERIFY(sawNull);
    }

    // OJ-6: StatisticsRepository.BuildDashboard - leave_rate counts
    // LEFT_OR_ABANDONED among the attempts only. A run without an entry time is an
    // attempt by its result (D1-2, audit 2026-11-03); 进本前取消 never is.
    void theLeaveRateCountsOnlyRunsThatEnteredADuty()
    {
        mr::MockBackend backend;
        backend.resetRuns(QJsonArray{
            autoRun(QStringLiteral("11111111-1111-4111-8111-111111111111"), QStringLiteral("COMPLETED"), true),
            autoRun(QStringLiteral("22222222-2222-4222-8222-222222222222"), QStringLiteral("LEFT_OR_ABANDONED"), true),
            autoRun(QStringLiteral("33333333-3333-4333-8333-333333333333"), QStringLiteral("LEFT_OR_ABANDONED"), false),
            autoRun(QStringLiteral("44444444-4444-4444-8444-444444444444"), QStringLiteral("CANCELLED_BEFORE_ENTRY"), false)});
        const QJsonObject stats = backend.dashboardStats({});
        QCOMPARE(stats.value(QStringLiteral("attempt_count")).toInt(), 3);
        QCOMPARE(stats.value(QStringLiteral("leave_rate")).toDouble(), 2.0 / 3.0);
    }

    // DT4-X4: RunFilterSql.Build(forStatistics) - an automatic run still in flight
    // (UNKNOWN, no end, no review flag) has no outcome yet and takes part in no
    // statistic. One crash recovery handed to the player (pending_review) is over and
    // does, and so does a hand-entered one. The listing shows all of them.
    void statisticsLeaveOutAnAutomaticRunStillInFlight()
    {
        mr::MockBackend backend;
        const auto open = [](const QString &id) {
            QJsonObject run = autoRun(id, QStringLiteral("UNKNOWN"), true);
            run.insert(QStringLiteral("ended_at_utc"), QJsonValue(QJsonValue::Null));
            run.insert(QStringLiteral("duration_ms"), QJsonValue(QJsonValue::Null));
            return run;
        };
        QJsonObject recovered = open(QStringLiteral("55555555-5555-4555-8555-555555555555"));
        recovered.insert(QStringLiteral("pending_review"), true);
        QJsonObject manual = open(QStringLiteral("66666666-6666-4666-8666-666666666666"));
        manual.insert(QStringLiteral("source"), QStringLiteral("MANUAL"));
        manual.insert(QStringLiteral("mentor_roulette_id"), QJsonValue(QJsonValue::Null));
        backend.resetRuns(QJsonArray{
            autoRun(QStringLiteral("11111111-1111-4111-8111-111111111111"), QStringLiteral("COMPLETED"), true),
            open(QStringLiteral("44444444-4444-4444-8444-444444444444")), recovered, manual});

        const QJsonObject stats = backend.dashboardStats({});
        QCOMPARE(stats.value(QStringLiteral("attempt_count")).toInt(), 3);
        QCOMPARE(stats.value(QStringLiteral("completed_count")).toInt(), 1);
        QCOMPARE(stats.value(QStringLiteral("unfinished_pending_review")).toInt(), 1);
        int unknown = -1;
        const QJsonArray buckets = backend.resultStats({}).value(QStringLiteral("buckets")).toArray();
        for (const auto &bucket : buckets) {
            if (bucket.toObject().value(QStringLiteral("result")).toString() == QLatin1String("UNKNOWN"))
                unknown = bucket.toObject().value(QStringLiteral("count")).toInt();
        }
        QCOMPARE(unknown, 2);
        QCOMPARE(totalAttempts(backend.dungeonStats({})), 3);
        QCOMPARE(totalAttempts(backend.jobStats({})), 3);

        const Answer listed = queryRuns(backend);
        QCOMPARE(listed.payload.value(QStringLiteral("page_info")).toObject()
                     .value(QStringLiteral("total")).toInt(), 4);
    }

    void deletedOnlyFiltersBeforePaginationAndDoesNotAffectStatistics()
    {
        mr::MockBackend backend;
        const QJsonObject filter{{QStringLiteral("deleted_only"), true}, {QStringLiteral("include_deleted"), true}};
        const Answer all = queryRuns(backend, filter);
        QVERIFY(all.ok);
        const QJsonArray items = all.payload.value(QStringLiteral("items")).toArray();
        QVERIFY(!items.isEmpty());
        for (const auto &item : items) QVERIFY(item.toObject().value(QStringLiteral("soft_deleted")).toBool());
        const Answer page = ask(backend, QStringLiteral("QueryRuns"), {{QStringLiteral("filter"), filter},
            {QStringLiteral("page"), 1}, {QStringLiteral("page_size"), 1}});
        QCOMPARE(page.payload.value(QStringLiteral("items")).toArray().size(), 1);
        QCOMPARE(page.payload.value(QStringLiteral("page_info")).toObject().value(QStringLiteral("total")),
                 all.payload.value(QStringLiteral("page_info")).toObject().value(QStringLiteral("total")));
        const Answer stats = ask(backend, QStringLiteral("GetResultStats"), {{QStringLiteral("filter"), filter}});
        const Answer normalStats = ask(backend, QStringLiteral("GetResultStats"));
        QCOMPARE(stats.payload, normalStats.payload);
    }

    // S33-1b: RunFilterSql.AddContentIds - a duty asked for by its content id also finds
    // the runs that observed only a zone hosting that duty and no other (capture never
    // back-infers the content id). A zone several duties share is never expanded.
    void aContentIdFilterAlsoFindsRunsKnownOnlyByTheDutysOwnZone()
    {
        const mr::DutyCatalog *catalog = mr::DutyCatalog::shared();
        const qint64 ownZone = catalog->lookup(17).value(QStringLiteral("territory_id")).toLongLong();
        const qint64 sharedZone = catalog->lookup(482).value(QStringLiteral("territory_id")).toLongLong();
        QVERIFY(ownZone > 0);
        QVERIFY(sharedZone > 0);
        // The precondition: several duties share that zone, so it names none of them.
        QVERIFY(!catalog->lookupByTerritory(sharedZone).contains(QStringLiteral("duty_name")));
        QVERIFY(catalog->lookupByTerritory(ownZone).contains(QStringLiteral("duty_name")));

        const auto run = [](const QString &id, const QJsonValue &content, qint64 zone) {
            QJsonObject row = autoRun(id, QStringLiteral("COMPLETED"), true);
            row.insert(QStringLiteral("content_id"), content);
            row.insert(QStringLiteral("territory_id"), zone);
            return row;
        };
        const QJsonValue none(QJsonValue::Null);
        mr::MockBackend backend;
        backend.resetRuns(QJsonArray{
            run(QStringLiteral("11111111-1111-4111-8111-111111111111"), 17, ownZone),
            run(QStringLiteral("22222222-2222-4222-8222-222222222222"), none, ownZone),
            run(QStringLiteral("33333333-3333-4333-8333-333333333333"), 482, sharedZone),
            run(QStringLiteral("44444444-4444-4444-8444-444444444444"), none, sharedZone)});

        const auto found = [&backend](int contentId) {
            const QJsonObject filter{{QStringLiteral("content_id"), QJsonArray{contentId}}};
            QStringList ids;
            const QJsonArray items = queryRuns(backend, filter).payload.value(QStringLiteral("items")).toArray();
            for (const auto &item : items)
                ids.append(item.toObject().value(QStringLiteral("run_id")).toString().left(1));
            ids.sort();
            return ids;
        };
        QCOMPARE(found(17), (QStringList{QStringLiteral("1"), QStringLiteral("2")}));
        QCOMPARE(found(482), QStringList{QStringLiteral("3")});
        // Statistics take the same filter.
        QCOMPARE(backend.dashboardStats({{QStringLiteral("content_id"), QJsonArray{17}}})
                     .value(QStringLiteral("attempt_count")).toInt(), 2);
    }

    // DT-10: a run capture recorded and let go is closed - the state machine ends it, or the
    // next start's crash recovery does (CrashRecoveryService). Only the run being followed now
    // reads as in flight (RunMutationRules.ReadsAsInFlight), and that is GetCurrentRun's, not a
    // stored sample's. Four generated UNKNOWN runs had no end and read as 进行中 for good, left
    // out of every statistic.
    void noSampleRunReadsAsStillInFlight()
    {
        mr::MockBackend backend;
        const QJsonArray runs = queryRuns(backend, {{QStringLiteral("include_deleted"), true}})
                                    .payload.value(QStringLiteral("items")).toArray();
        QVERIFY(runs.size() > 50);
        int unknown = 0;
        for (const auto &item : runs) {
            const QJsonObject run = item.toObject();
            QVERIFY2(!mr::Formatters::runInProgress(run.toVariantMap()),
                     qPrintable(run.value(QStringLiteral("run_id")).toString()));
            if (run.value(QStringLiteral("result")).toString() == QLatin1String("UNKNOWN")) {
                ++unknown;
                QVERIFY(run.value(QStringLiteral("ended_at_utc")).isString());
            }
        }
        // The prototype's UNKNOWN runs are still there, ended.
        QVERIFY(unknown > 0);
    }

    // J-2: StatisticsRepository.GetDungeonStats - one row per duty identity (DutyKey: the
    // content_id, else the one duty the observed zone hosts, else the zone itself), every
    // group listed even when nothing in it was an attempt, named by the most recently
    // updated run that names it and otherwise by the catalogue, last seen at its latest
    // match, and ordered by attempts, then content_id (null first), then name.
    void dungeonStatisticsGroupByDutyIdentityLikeTheCollector()
    {
        const mr::DutyCatalog *duties = mr::DutyCatalog::shared();
        const QVariantMap sastasha = duties->lookup(4);
        const qint64 sastashaZone = sastasha.value(QStringLiteral("territory_id")).toLongLong();
        QVERIFY(sastashaZone > 0);
        // A zone three duties share: the catalogue names it by its lowest content id
        // (DutyCatalog.FindByTerritory) but it never identifies one of them.
        const qint64 sharedZone = 832;
        const QString sharedZoneName = duties->lookup(640).value(QStringLiteral("duty_name")).toString();
        QCOMPARE(duties->lookup(641).value(QStringLiteral("territory_id")).toLongLong(), sharedZone);
        QVERIFY(!sharedZoneName.isEmpty());

        const auto run = [](const char *id, const char *result, bool entered, const QJsonValue &content,
                            const QJsonValue &zone, const QJsonValue &name, const char *updated) {
            QJsonObject value = autoRun(QString::fromLatin1(id), QString::fromLatin1(result), entered);
            value.insert(QStringLiteral("content_id"), content);
            value.insert(QStringLiteral("territory_id"), zone);
            value.insert(QStringLiteral("duty_name"), name);
            value.insert(QStringLiteral("duty_category"), QJsonValue(QJsonValue::Null));
            value.insert(QStringLiteral("updated_at_utc"), QString::fromLatin1(updated));
            return value;
        };
        const QJsonValue none(QJsonValue::Null);
        QJsonObject cancelledEarly = run("44444444-4444-4444-8444-444444444444", "CANCELLED_BEFORE_ENTRY", false,
                                         17, none, none, "2026-09-01T12:10:00.000Z");
        cancelledEarly.insert(QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-03T08:00:00.000Z"));
        mr::MockBackend backend;
        backend.resetRuns(QJsonArray{
            run("11111111-1111-4111-8111-111111111111", "COMPLETED", true, 4, sastashaZone,
                QString::fromUtf8("沙斯塔夏溶洞"), "2026-09-01T12:10:00.000Z"),
            run("22222222-2222-4222-8222-222222222222", "COMPLETED", true, none, sastashaZone, none,
                "2026-09-02T12:10:00.000Z"),
            cancelledEarly,
            run("55555555-5555-4555-8555-555555555555", "CANCELLED_BEFORE_ENTRY", false, 2, none, none,
                "2026-09-01T12:10:00.000Z"),
            run("66666666-6666-4666-8666-666666666666", "LEFT_OR_ABANDONED", true, none, sharedZone, none,
                "2026-09-01T12:10:00.000Z"),
            run("77777777-7777-4777-8777-777777777777", "COMPLETED", true, none, none, none,
                "2026-09-01T12:10:00.000Z")});

        const QJsonArray rows = backend.dungeonStats({});
        QCOMPARE(rows.size(), 5);
        const auto row = [&rows](int index) { return rows.at(index).toObject(); };

        // The zone-only run joins the run that observed the content id: one duty, one row.
        QCOMPARE(row(0).value(QStringLiteral("content_id")).toInt(), 4);
        QCOMPARE(row(0).value(QStringLiteral("attempt_count")).toInt(), 2);
        QCOMPARE(row(0).value(QStringLiteral("completed_count")).toInt(), 2);
        QCOMPARE(row(0).value(QStringLiteral("duty_name")).toString(), QString::fromUtf8("沙斯塔夏溶洞"));
        QCOMPARE(row(0).value(QStringLiteral("duty_category")).toString(),
                 sastasha.value(QStringLiteral("duty_category")).toString());

        // One attempt each, both without a content id: ordered by name.
        const QString unknownDuty = QString::fromUtf8("未知副本");
        const bool zoneFirst = sharedZoneName < unknownDuty;
        const QJsonObject zoneRow = row(zoneFirst ? 1 : 2);
        const QJsonObject unknownRow = row(zoneFirst ? 2 : 1);
        QVERIFY(zoneRow.value(QStringLiteral("content_id")).isNull());
        QCOMPARE(zoneRow.value(QStringLiteral("duty_name")).toString(), sharedZoneName);
        QCOMPARE(zoneRow.value(QStringLiteral("attempt_count")).toInt(), 1);
        QVERIFY(unknownRow.value(QStringLiteral("content_id")).isNull());
        QCOMPARE(unknownRow.value(QStringLiteral("duty_name")).toString(), unknownDuty);
        QVERIFY(unknownRow.value(QStringLiteral("duty_category")).isNull());

        // No attempt at all: still listed, with a zero and no rate, content_id 2 before 17.
        QCOMPARE(row(3).value(QStringLiteral("content_id")).toInt(), 2);
        QCOMPARE(row(4).value(QStringLiteral("content_id")).toInt(), 17);
        QCOMPARE(row(4).value(QStringLiteral("attempt_count")).toInt(), 0);
        QVERIFY(row(4).value(QStringLiteral("completion_rate")).isNull());
        QCOMPARE(row(4).value(QStringLiteral("duty_name")).toString(),
                 duties->lookup(17).value(QStringLiteral("duty_name")).toString());
        QCOMPARE(row(4).value(QStringLiteral("last_seen_utc")).toString(),
                 QStringLiteral("2026-09-03T08:00:00.000Z"));

        // The most recently updated run that names the duty names the row.
        backend.resetRuns(QJsonArray{
            run("11111111-1111-4111-8111-111111111111", "COMPLETED", true, 4, sastashaZone,
                QString::fromUtf8("旧名字"), "2026-09-01T12:10:00.000Z"),
            run("22222222-2222-4222-8222-222222222222", "COMPLETED", true, 4, sastashaZone,
                QString::fromUtf8("新名字"), "2026-09-05T12:10:00.000Z"),
            run("33333333-3333-4333-8333-333333333333", "COMPLETED", true, 4, sastashaZone,
                QString::fromUtf8("中间的名字"), "2026-09-03T12:10:00.000Z")});
        QCOMPARE(backend.dungeonStats({}).at(0).toObject().value(QStringLiteral("duty_name")).toString(),
                 QString::fromUtf8("新名字"));
    }

    // RV2-5 (audit 2026-10-20 H1-4, RV2-4): StatisticsRepository.DutyKey - a zone the duty
    // table does not know names no duty, so its runs join the runs without any duty identity
    // in the one 未知副本 row, and that row is called 未知副本 whatever a run in it calls its
    // duty. A zone several duties share keeps its own row.
    void runsInZonesTheDutyTableDoesNotKnowJoinTheOneUnknownDutyRow()
    {
        const mr::DutyCatalog *duties = mr::DutyCatalog::shared();
        const qint64 newZone = 99998;
        const qint64 otherNewZone = 99999;
        QVERIFY(duties->lookupByTerritory(newZone).isEmpty());
        QVERIFY(duties->lookupByTerritory(otherNewZone).isEmpty());
        const qint64 sharedZone = 832;
        QCOMPARE(duties->lookup(641).value(QStringLiteral("territory_id")).toLongLong(), sharedZone);
        const QString sharedZoneName = duties->lookup(640).value(QStringLiteral("duty_name")).toString();

        const auto run = [](const char *id, const char *result, const QJsonValue &zone, const QJsonValue &name,
                            const QJsonValue &category, const char *updated) {
            QJsonObject value = autoRun(QString::fromLatin1(id), QString::fromLatin1(result), true);
            value.insert(QStringLiteral("content_id"), QJsonValue(QJsonValue::Null));
            value.insert(QStringLiteral("territory_id"), zone);
            value.insert(QStringLiteral("duty_name"), name);
            value.insert(QStringLiteral("duty_category"), category);
            value.insert(QStringLiteral("updated_at_utc"), QString::fromLatin1(updated));
            return value;
        };
        const QJsonValue none(QJsonValue::Null);
        mr::MockBackend backend;
        backend.resetRuns(QJsonArray{
            run("11111111-1111-4111-8111-111111111111", "COMPLETED", newZone, none, none, "2026-09-01T12:10:00.000Z"),
            run("22222222-2222-4222-8222-222222222222", "LEFT_OR_ABANDONED", otherNewZone, none, none,
                "2026-09-02T12:10:00.000Z"),
            run("33333333-3333-4333-8333-333333333333", "COMPLETED", none, none, none, "2026-09-03T12:10:00.000Z"),
            // An imported row whose 副本 cell matched no duty: free text, the most recent of the four.
            run("44444444-4444-4444-8444-444444444444", "COMPLETED", none, QString::fromUtf8("自由填写的副本"),
                QString::fromUtf8("自由填写的类别"), "2026-09-09T12:10:00.000Z"),
            run("55555555-5555-4555-8555-555555555555", "COMPLETED", sharedZone, none, none,
                "2026-09-01T12:10:00.000Z")});

        const QJsonArray rows = backend.dungeonStats({});
        QCOMPARE(rows.size(), 2);
        const QJsonObject unknown = rows.at(0).toObject();
        QVERIFY(unknown.value(QStringLiteral("content_id")).isNull());
        QCOMPARE(unknown.value(QStringLiteral("duty_name")).toString(), QString::fromUtf8("未知副本"));
        QVERIFY(unknown.value(QStringLiteral("duty_category")).isNull());
        QCOMPARE(unknown.value(QStringLiteral("attempt_count")).toInt(), 4);
        QCOMPARE(unknown.value(QStringLiteral("completed_count")).toInt(), 3);
        const QJsonObject shared = rows.at(1).toObject();
        QVERIFY(shared.value(QStringLiteral("content_id")).isNull());
        QCOMPARE(shared.value(QStringLiteral("duty_name")).toString(), sharedZoneName);
        QCOMPARE(shared.value(QStringLiteral("attempt_count")).toInt(), 1);
    }

    // J-2: StatisticsRepository.GetJobStats - one row per job_id, every group listed even
    // when nothing in it was an attempt, named and roled by the job catalogue rather than
    // by whatever the run carries, ordered by attempts, then job_id (null first).
    void jobStatisticsNameJobsFromTheCatalogueLikeTheCollector()
    {
        const mr::JobCatalog jobs;
        const auto run = [](const char *id, const char *result, bool entered, const QJsonValue &job,
                            const char *name, const char *role) {
            QJsonObject value = autoRun(QString::fromLatin1(id), QString::fromLatin1(result), entered);
            value.insert(QStringLiteral("job_id"), job);
            value.insert(QStringLiteral("job_name"), QString::fromUtf8(name));
            value.insert(QStringLiteral("role"), QString::fromLatin1(role));
            return value;
        };
        mr::MockBackend backend;
        backend.resetRuns(QJsonArray{
            run("11111111-1111-4111-8111-111111111111", "CANCELLED_BEFORE_ENTRY", false, 24, "白魔法师", "HEALER"),
            run("22222222-2222-4222-8222-222222222222", "COMPLETED", true, 21, "战士", "TANK"),
            run("33333333-3333-4333-8333-333333333333", "COMPLETED", true, 19, "改过的名字", "DPS"),
            run("44444444-4444-4444-8444-444444444444", "COMPLETED", true, QJsonValue(QJsonValue::Null),
                "某个职业", "DPS")});

        const QJsonArray rows = backend.jobStats({});
        QCOMPARE(rows.size(), 4);
        const auto row = [&rows](int index) { return rows.at(index).toObject(); };
        QVERIFY(row(0).value(QStringLiteral("job_id")).isNull());
        QCOMPARE(row(0).value(QStringLiteral("job_name")).toString(), QString::fromUtf8("未知"));
        QCOMPARE(row(0).value(QStringLiteral("role")).toString(), QStringLiteral("UNKNOWN"));
        QCOMPARE(row(1).value(QStringLiteral("job_id")).toInt(), 19);
        QCOMPARE(row(1).value(QStringLiteral("job_name")).toString(), jobs.jobName(19));
        QCOMPARE(row(1).value(QStringLiteral("role")).toString(), jobs.role(19));
        QCOMPARE(row(1).value(QStringLiteral("role")).toString(), QStringLiteral("TANK"));
        QCOMPARE(row(2).value(QStringLiteral("job_id")).toInt(), 21);
        QCOMPARE(row(3).value(QStringLiteral("job_id")).toInt(), 24);
        QCOMPARE(row(3).value(QStringLiteral("attempt_count")).toInt(), 0);
        QCOMPARE(row(3).value(QStringLiteral("completed_count")).toInt(), 0);
        QVERIFY(row(3).value(QStringLiteral("completion_rate")).isNull());
    }

    // J-3d: RequestParsers.Paging + RunRepository.Query - a page or page_size out of range
    // is refused, never clamped, and a page past the end is answered as asked and empty, so
    // the history list's own past-the-end recovery (RunListModel) runs offline as well.
    void queryRunsRefusesOutOfRangePagingAndAnswersAPagePastTheEnd()
    {
        mr::MockBackend backend;
        const auto query = [&backend](const QJsonObject &paging) {
            QJsonObject payload = paging;
            payload.insert(QStringLiteral("filter"), QJsonObject());
            return ask(backend, QStringLiteral("QueryRuns"), payload);
        };
        for (int size : {0, 201}) {
            const Answer refused = query({{QStringLiteral("page"), 1}, {QStringLiteral("page_size"), size}});
            QCOMPARE(refused.code, QStringLiteral("ERR_BAD_REQUEST"));
            QCOMPARE(refused.message, collectorChinese("ipc.field.out_of_range",
                                                       {{QStringLiteral("field"), QStringLiteral("page_size")},
                                                        {QStringLiteral("min"), 1}, {QStringLiteral("max"), 200}}));
        }
        QCOMPARE(query({{QStringLiteral("page"), 0}, {QStringLiteral("page_size"), 50}}).code,
                 QStringLiteral("ERR_BAD_REQUEST"));

        const Answer defaults = query({});
        QVERIFY(defaults.ok);
        const QJsonObject defaultInfo = defaults.payload.value(QStringLiteral("page_info")).toObject();
        QCOMPARE(defaultInfo.value(QStringLiteral("page")).toInt(), 1);
        QCOMPARE(defaultInfo.value(QStringLiteral("page_size")).toInt(), 50);
        const int total = defaultInfo.value(QStringLiteral("total")).toInt();
        QVERIFY(total > 0);

        const Answer past = query({{QStringLiteral("page"), 99}, {QStringLiteral("page_size"), 50}});
        QVERIFY(past.ok);
        QVERIFY(past.payload.value(QStringLiteral("items")).toArray().isEmpty());
        const QJsonObject pastInfo = past.payload.value(QStringLiteral("page_info")).toObject();
        QCOMPARE(pastInfo.value(QStringLiteral("page")).toInt(), 99);
        QCOMPARE(pastInfo.value(QStringLiteral("total")).toInt(), total);
    }

    // J-3e: RunFilterSql - pending_review true is the actionable review list, which leaves
    // imported history out (source IMPORT, import metadata, or an IMPORT creation revision),
    // in the listing as in the calendar.
    void thePendingReviewListLeavesOutImportedHistory()
    {
        const QString flaggedId = QStringLiteral("11111111-1111-4111-8111-111111111111");
        QJsonObject flagged = autoRun(flaggedId, QStringLiteral("INTERRUPTED"), true);
        flagged.insert(QStringLiteral("pending_review"), true);
        QJsonObject imported = autoRun(QStringLiteral("22222222-2222-4222-8222-222222222222"),
                                       QStringLiteral("UNKNOWN"), true);
        imported.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
        imported.insert(QStringLiteral("mentor_roulette_id"), QJsonValue(QJsonValue::Null));
        imported.insert(QStringLiteral("pending_review"), true);
        QJsonObject withMetadata = autoRun(QStringLiteral("33333333-3333-4333-8333-333333333333"),
                                           QStringLiteral("UNKNOWN"), true);
        withMetadata.insert(QStringLiteral("source"), QStringLiteral("MANUAL"));
        withMetadata.insert(QStringLiteral("pending_review"), true);
        withMetadata.insert(QStringLiteral("import_metadata"),
                            QJsonObject{{QStringLiteral("source_kind"), QStringLiteral("CSV")},
                                        {QStringLiteral("source_name"), QJsonValue(QJsonValue::Null)},
                                        {QStringLiteral("source_recorded_at"), QJsonValue(QJsonValue::Null)},
                                        {QStringLiteral("source_recorded_at_utc"), QJsonValue(QJsonValue::Null)},
                                        {QStringLiteral("imported_at_utc"), QStringLiteral("2026-09-03T12:00:00.000Z")},
                                        {QStringLiteral("incomplete"), true}});
        mr::MockBackend backend;
        backend.resetRuns(QJsonArray{flagged, imported, withMetadata});

        const Answer listed = ask(backend, QStringLiteral("QueryRuns"),
                                  {{QStringLiteral("filter"), QJsonObject{{QStringLiteral("pending_review"), true}}}});
        QVERIFY(listed.ok);
        const QJsonArray items = listed.payload.value(QStringLiteral("items")).toArray();
        QCOMPARE(items.size(), 1);
        QCOMPARE(items.at(0).toObject().value(QStringLiteral("run_id")).toString(), flaggedId);
        QCOMPARE(listed.payload.value(QStringLiteral("page_info")).toObject().value(QStringLiteral("total")).toInt(), 1);
        // Without the filter all three are listed.
        QCOMPARE(runCount(backend), 3);
    }

    // Audit 2026-11-26 J-3: HistorySelectionStore and DisplayTimeZoneHandlers refuse with the
    // catalogue's sentences; chunks must name strictly ascending runs; a later chunk of a set
    // the Collector does not hold is not found; at most four handles of a kind are kept.
    void historySelectionsAndTheZoneAreRefusedWithTheCollectorsSentences()
    {
        mr::MockBackend backend;
        const QString query = QStringLiteral("QueryHistorySelection");
        const QString stage = QStringLiteral("StageHistorySelection");
        Answer answer = ask(backend, query, {{QStringLiteral("selection_id"), QStringLiteral("ce7e2992-6de5-4efc-8c15-60bdda7bcb84")},
                                             {QStringLiteral("page"), 2}});
        QCOMPARE(answer.code, QStringLiteral("ERR_NOT_FOUND"));
        QCOMPARE(answer.message, collectorChinese("history.selection.unavailable"));
        answer = ask(backend, query, {{QStringLiteral("page"), 2}});
        QCOMPARE(answer.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(answer.message, collectorChinese("history.selection.first_page_required"));

        const QJsonObject first{{QStringLiteral("run_id"), QStringLiteral("11111111-1111-4111-8111-111111111111")},
                                {QStringLiteral("expected_revision"), 1}};
        const QJsonObject second{{QStringLiteral("run_id"), QStringLiteral("22222222-2222-4222-8222-222222222222")},
                                 {QStringLiteral("expected_revision"), 1}};
        const QString digest = mr::IBackend::historySelectionKey(QJsonArray{first, second});
        const auto chunk = [&](int index, const QJsonArray &runs) {
            return QJsonObject{{QStringLiteral("selection_id"), digest}, {QStringLiteral("chunk_index"), index},
                               {QStringLiteral("runs"), runs}, {QStringLiteral("last"), true}};
        };
        answer = ask(backend, stage, chunk(0, QJsonArray{second, first}));
        QCOMPARE(answer.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(answer.message, collectorChinese("history.selection.chunk_mismatch"));
        answer = ask(backend, stage, chunk(1, QJsonArray{first, second}));
        QCOMPARE(answer.code, QStringLiteral("ERR_NOT_FOUND"));
        QCOMPARE(answer.message, collectorChinese("history.selection.unavailable"));
        answer = ask(backend, stage, chunk(0, QJsonArray{first, second}));
        QVERIFY2(answer.ok, qPrintable(answer.code + QLatin1Char(' ') + answer.message));
        QVERIFY(answer.payload.value(QStringLiteral("sealed")).toBool());

        const QJsonObject batch{{QStringLiteral("action"), QStringLiteral("soft_delete")},
                                {QStringLiteral("reason"), QString::fromUtf8("清理")}};
        QJsonObject both = batch;
        both.insert(QStringLiteral("selection_id"), digest);
        both.insert(QStringLiteral("runs"), QJsonArray{first, second});
        answer = ask(backend, QStringLiteral("BatchMutateRuns"), both);
        QCOMPARE(answer.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(answer.message, collectorChinese("history.selection.exclusive_target"));
        QJsonObject unheld = batch;
        unheld.insert(QStringLiteral("selection_id"), QString(64, QLatin1Char('a')));
        answer = ask(backend, QStringLiteral("BatchMutateRuns"), unheld);
        QCOMPARE(answer.code, QStringLiteral("ERR_NOT_FOUND"));
        QCOMPARE(answer.message, collectorChinese("history.selection.unavailable"));

        QString oldest;
        for (int read = 0; read < 5; ++read) {
            const Answer frozen = ask(backend, query, {{QStringLiteral("filter"), QJsonObject{}}});
            QVERIFY(frozen.ok);
            if (read == 0)
                oldest = frozen.payload.value(QStringLiteral("selection_id")).toString();
        }
        answer = ask(backend, query, {{QStringLiteral("selection_id"), oldest}, {QStringLiteral("page"), 1}});
        QCOMPARE(answer.code, QStringLiteral("ERR_NOT_FOUND"));

        answer = ask(backend, QStringLiteral("SetDisplayTimeZone"), {{QStringLiteral("time_zone"), QStringLiteral("Mars/Olympus_Mons")}});
        QCOMPARE(answer.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(answer.message, collectorChinese("ipc.request.time_zone_unknown"));
    }

    // Joined in progress, mirrored from the Collector: the dashboard counts it over the attempts
    // with the share over the attempts whose entry was seen (docs/statistics-definitions.md 12.2),
    // the filter lists only the runs recorded that way, and filling the flag in where the
    // software saw nothing is not a correction while overruling a recorded value is.
    void joinedInProgressIsCountedListedAndCorrectedLikeTheCollectorDoes()
    {
        QJsonObject joined = autoRun(QStringLiteral("44444444-4444-4444-8444-444444444444"),
                                     QStringLiteral("COMPLETED"), true);
        joined.insert(QStringLiteral("joined_in_progress"), true);
        QJsonObject fresh = autoRun(QStringLiteral("55555555-5555-4555-8555-555555555555"),
                                    QStringLiteral("COMPLETED"), true);
        fresh.insert(QStringLiteral("joined_in_progress"), false);
        const QJsonObject unseen = autoRun(QStringLiteral("66666666-6666-4666-8666-666666666666"),
                                           QStringLiteral("COMPLETED"), true);
        mr::MockBackend backend;
        backend.resetRuns(QJsonArray{joined, fresh, unseen});

        const Answer dashboard = ask(backend, QStringLiteral("GetDashboardStats"),
                                     {{QStringLiteral("filter"), QJsonObject()}});
        QVERIFY2(dashboard.ok, qPrintable(dashboard.code + QLatin1Char(' ') + dashboard.message));
        QCOMPARE(dashboard.payload.value(QStringLiteral("attempt_count")).toInt(), 3);
        QCOMPARE(dashboard.payload.value(QStringLiteral("joined_in_progress_count")).toInt(), 1);
        QCOMPARE(dashboard.payload.value(QStringLiteral("joined_in_progress_rate")).toDouble(), 0.5);

        const Answer listed = ask(backend, QStringLiteral("QueryRuns"),
                                  {{QStringLiteral("filter"), QJsonObject{{QStringLiteral("joined_in_progress"), true}}},
                                   {QStringLiteral("page"), 1}, {QStringLiteral("page_size"), 50}});
        QVERIFY2(listed.ok, qPrintable(listed.code + QLatin1Char(' ') + listed.message));
        const QJsonArray items = listed.payload.value(QStringLiteral("items")).toArray();
        QCOMPARE(items.size(), 1);
        QCOMPARE(items.first().toObject().value(QStringLiteral("run_id")).toString(),
                 joined.value(QStringLiteral("run_id")).toString());

        const QString unseenId = unseen.value(QStringLiteral("run_id")).toString();
        Answer answer = correct(backend, unseenId, {{QStringLiteral("joined_in_progress"), true}});
        QVERIFY2(answer.ok, qPrintable(answer.code + QLatin1Char(' ') + answer.message));
        QVERIFY(!markedCorrected(answer));
        answer = correct(backend, unseenId, {{QStringLiteral("joined_in_progress"), false}});
        QVERIFY2(answer.ok, qPrintable(answer.code + QLatin1Char(' ') + answer.message));
        QVERIFY(markedCorrected(answer));
    }

    // D1-2 (audit 2026-11-03): a correction may leave an automatic record without an entry
    // time too. StatisticsRepository.IsAttempt counts such a record by its result, unless
    // that is 未知 or 进本前取消, so a completion is always an attempt and completion_rate
    // stays at most 1.
    void aCaptureRunCorrectedWithoutAnEntryTimeCountsByItsResult()
    {
        mr::MockBackend backend;
        const QString cancelledA = QStringLiteral("22222222-2222-4222-8222-222222222222");
        const QString cancelledB = QStringLiteral("33333333-3333-4333-8333-333333333333");
        backend.resetRuns(QJsonArray{
            autoRun(QStringLiteral("11111111-1111-4111-8111-111111111111"), QStringLiteral("LEFT_OR_ABANDONED"), true),
            autoRun(cancelledA, QStringLiteral("CANCELLED_BEFORE_ENTRY"), false),
            autoRun(cancelledB, QStringLiteral("CANCELLED_BEFORE_ENTRY"), false),
            autoRun(QStringLiteral("44444444-4444-4444-8444-444444444444"), QStringLiteral("CANCELLED_BEFORE_ENTRY"), false)});
        for (const QString &runId : {cancelledA, cancelledB}) {
            const Answer corrected = correct(backend, runId, {{QStringLiteral("result"), QStringLiteral("COMPLETED")}});
            QVERIFY2(corrected.ok, qPrintable(corrected.message));
            QVERIFY(corrected.payload.value(QStringLiteral("run")).toObject()
                        .value(QStringLiteral("entered_at_utc")).isNull());
        }

        const QJsonObject stats = backend.dashboardStats({});
        QCOMPARE(stats.value(QStringLiteral("completed_count")).toInt(), 2);
        QCOMPARE(stats.value(QStringLiteral("attempt_count")).toInt(), 3);
        QCOMPARE(stats.value(QStringLiteral("completion_rate")).toDouble(), 2.0 / 3.0);
        QCOMPARE(stats.value(QStringLiteral("leave_rate")).toDouble(), 1.0 / 3.0);
        QCOMPARE(backend.resultStats({}).value(QStringLiteral("attempt_count")).toInt(), 3);
        QCOMPARE(totalAttempts(backend.dungeonStats({})), 3);
        QCOMPARE(totalAttempts(backend.jobStats({})), 3);
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(MockBackendHistoryQuery)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    // Keep the developer's real desktop.ini untouched.
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    MockBackendHistoryQueryTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "MockBackendHistoryQueryTests.moc"
