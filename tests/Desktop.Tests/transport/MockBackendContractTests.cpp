// ---------------------------------------------------------------------------
// The offline backend sends only what the contract declares and answers as the Collector does
// where the 2026-12-02 audit found it did not (X2-1 to X2-5, R2a-6, R2b-1): capture status
// fields and tokens, the job's role group, catalogue references on refusals, tie-breaks, and the
// 提醒与宏 actions a mock run reaches - submission refusals, file import, the GitHub account
// actions and the source update in "keep" mode; since the 2026-12-06 audit also every Run key
// against the schema (J-2), the trend calendar's fallback (J-1) and network_path's game traffic
// count (K4-1); since the 2026-12-16 review (R3) the live events of mutations and of a finished
// run, and the refusals, links and paging the Collector has. MockBackendTests.cpp holds the
// older checks.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "MockBackendTestSupport.h"
#include "TestCollectorGuard.h"
#include "CollectorText.h"
#include "MockBackend.h"

#include <algorithm>

#include <QDate>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSet>
#include <QStandardPaths>
#include <QTest>
#include <QTimeZone>
#include <QUrl>
#include <QVariantMap>

namespace {

using mrtest::Answer;
using mrtest::ask;
using mrtest::askWithId;
using mrtest::autoRun;
using mrtest::collectorChinese;
using mrtest::previewImport;
using mrtest::runCount;

/// Every live event the backend emits while it lives.
struct EventLog
{
    explicit EventLog(const mr::IBackend &backend)
    {
        QObject::connect(&backend, &mr::IBackend::liveEvent, &context,
                         [this](const QVariantMap &event) { events.append(event); });
    }
    /// The kind of every event so far, in order.
    QStringList kinds() const
    {
        QStringList out;
        for (const QVariantMap &event : events)
            out.append(event.value(QStringLiteral("kind")).toString());
        return out;
    }
    QObject context;
    QList<QVariantMap> events;
};

QString entryId(int number)
{
    return QStringLiteral("00000000-0000-4000-8000-%1").arg(number, 12, 10, QLatin1Char('0'));
}

/// The key of the message_ref a failed request carried, or an empty string.
QString refusalKey(mr::MockBackend &backend, const QString &type, const QJsonObject &payload)
{
    QString key;
    bool done = false;
    QObject context;
    QPointer<mr::BackendReply> reply = backend.request(type, payload);
    reply->whenDone(&context, [&](bool, const QVariantMap &, const QString &, const QString &) {
        if (reply) key = reply->errorRef().toMap().value(QStringLiteral("key")).toString();
        done = true;
    });
    static_cast<void>(QTest::qWaitFor([&] { return done; }, 3000));
    return key;
}

/// The property names $defs/<name> of contracts/ipc-v1.schema.json declares; empty when the
/// schema cannot be read.
QSet<QString> declaredProperties(const char *name)
{
    QFile schema(QStringLiteral(MR_SOURCE_DIR "/contracts/ipc-v1.schema.json"));
    if (!schema.open(QIODevice::ReadOnly))
        return {};
    const QStringList keys = QJsonDocument::fromJson(schema.readAll()).object()
                                 .value(QStringLiteral("$defs")).toObject()
                                 .value(QLatin1String(name)).toObject()
                                 .value(QStringLiteral("properties")).toObject().keys();
    return {keys.cbegin(), keys.cend()};
}

/// The keys of \a object that \a declared does not hold, sorted.
QStringList undeclaredKeys(const QJsonObject &object, const QSet<QString> &declared)
{
    QStringList extra;
    const QStringList keys = object.keys();
    for (const QString &key : keys)
        if (!declared.contains(key))
            extra.append(key);
    return extra;
}

/// Every run QueryRuns lists, deleted ones included, page by page.
QJsonArray everyListedRun(mr::MockBackend &backend)
{
    QJsonArray runs;
    for (int page = 1; page <= 50; ++page) {
        const QJsonArray items = ask(backend, QStringLiteral("QueryRuns"),
                                     {{QStringLiteral("filter"), QJsonObject{{QStringLiteral("include_deleted"), true}}},
                                      {QStringLiteral("page"), page}, {QStringLiteral("page_size"), 200}})
                                     .payload.value(QStringLiteral("items")).toArray();
        if (items.isEmpty())
            break;
        for (const auto &item : items)
            runs.append(item);
    }
    return runs;
}

/// One DutyCommunity action; its whole answer.
QJsonObject community(mr::MockBackend &backend, const QString &action, QJsonObject payload = {})
{
    payload.insert(QStringLiteral("action"), action);
    return ask(backend, QStringLiteral("DutyCommunity"), payload).payload;
}

QString communityStatus(mr::MockBackend &backend, const QString &action, const QJsonObject &payload = {})
{
    return community(backend, action, payload).value(QStringLiteral("status")).toString();
}

/// A local draft with the 15 content fields (CommunityContent.Fields).
QJsonObject draft(int number, const QString &type, const QString &title, const QString &body)
{
    return {{QStringLiteral("schema_version"), 1}, {QStringLiteral("id"), entryId(number)},
            {QStringLiteral("type"), type}, {QStringLiteral("content_id"), 0},
            {QStringLiteral("region"), QStringLiteral("ALL")}, {QStringLiteral("language"), QStringLiteral("zh-Hans")},
            {QStringLiteral("title"), title}, {QStringLiteral("body"), body},
            {QStringLiteral("boss"), QString()}, {QStringLiteral("phase"), QString()},
            {QStringLiteral("role"), QString()}, {QStringLiteral("tags"), QJsonArray()},
            {QStringLiteral("game_version"), QString()}, {QStringLiteral("links"), QJsonArray()},
            {QStringLiteral("source"), QString()}};
}

/// The local rows the mock lists.
QJsonArray localRows(mr::MockBackend &backend)
{
    return community(backend, QStringLiteral("list")).value(QStringLiteral("items")).toArray();
}

QJsonObject localRow(mr::MockBackend &backend, const QString &id)
{
    const auto rows = localRows(backend);
    for (const auto &row : rows)
        if (row.toObject().value(QStringLiteral("content")).toObject().value(QStringLiteral("id")).toString() == id)
            return row.toObject();
    return {};
}

class MockBackendContractTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // X2-1 / X2-2: $defs/CaptureStatus has no profile label, profile id, build match or adapter
    // description; the built-in Oodle table is "builtin" and belongs to no profile; an undeclared
    // opcode is counted, never listed as a parser error.
    void captureStatusSpeaksOnlyTheContract()
    {
        mr::MockBackend backend;
        const Answer status = ask(backend, QStringLiteral("GetCaptureStatus"));
        QVERIFY(status.ok);
        const QJsonObject capture = status.payload;
        QCOMPARE(capture.value(QStringLiteral("state")).toString(), QStringLiteral("RUNNING"));
        for (const char *key : {"profile_status_label", "profile_id", "profile_matches_build",
                                "adapter_description", "adapter_auto_selected"})
            QVERIFY2(!capture.contains(QLatin1String(key)), key);
        QCOMPARE(capture.value(QStringLiteral("oodle_signature_source")).toString(), QStringLiteral("builtin"));
        QVERIFY(capture.value(QStringLiteral("oodle_profile_id")).isNull());
        QVERIFY(capture.value(QStringLiteral("oodle_profile_status")).isNull());
        const QJsonArray errors = capture.value(QStringLiteral("recent_parser_errors")).toArray();
        QVERIFY(!errors.isEmpty());
        for (const auto &error : errors)
            QVERIFY(error.toObject().value(QStringLiteral("code")).toString() != QLatin1String("E_UNKNOWN_OPCODE"));
    }

    // K4-1 parity (audit 2026-12-06): the reading behind 无法确定网卡 carries the game's own
    // traffic count the Collector now sends, and nothing $defs/NetworkPath does not declare.
    void networkPathCountsTheGamesOwnTraffic()
    {
        mr::MockBackend backend;
        backend.setAdapterUndetermined(true);
        const Answer status = ask(backend, QStringLiteral("GetCaptureStatus"));
        QVERIFY(status.ok);
        const QJsonObject path = status.payload.value(QStringLiteral("network_path")).toObject();
        const QSet<QString> declared = declaredProperties("NetworkPath");
        QVERIFY(!declared.isEmpty());
        QVERIFY2(undeclaredKeys(path, declared).isEmpty(), qPrintable(undeclaredKeys(path, declared).join(u',')));
        QVERIFY(path.value(QStringLiteral("game_traffic_connections")).isDouble());
        QVERIFY(path.value(QStringLiteral("game_traffic_connections")).toInt()
                <= path.value(QStringLiteral("ipv4_connections")).toInt());
    }

    // X2-3 / J-2 (audit 2026-12-06): $defs/Run is additionalProperties: false, so every key of
    // every listed run is one the schema declares - checked against the schema itself, not a
    // list of known offenders. The seeded runs carried the prototype's duty_level and
    // duty_expansion, which hid DutyCatalog::enrich's join behind the mock's own values.
    // $defs/JobStatsRow has no role_group either; the Desktop derives it from the job, as
    // against the Collector, and a job correction records no role_group change.
    void runsCarryOnlyTheDeclaredRunFields()
    {
        mr::MockBackend backend;
        const QSet<QString> declared = declaredProperties("Run");
        QVERIFY(declared.contains(QStringLiteral("run_id")));
        const auto onlyDeclared = [&declared](const QJsonArray &runs) {
            QStringList extra;
            for (const auto &run : runs) {
                const QStringList undeclared = undeclaredKeys(run.toObject(), declared);
                for (const QString &key : undeclared)
                    if (!extra.contains(key))
                        extra.append(key);
            }
            return extra.join(u',');
        };
        const QJsonArray seeded = everyListedRun(backend);
        QVERIFY(seeded.size() > 71);
        QVERIFY2(onlyDeclared(seeded).isEmpty(), qPrintable(onlyDeclared(seeded)));
        QVERIFY(std::ranges::none_of(backend.jobStats({}), [](const QJsonValue &row) {
            return row.toObject().contains(QStringLiteral("role_group"));
        }));

        const QString id = QStringLiteral("11111111-1111-4111-8111-111111111111");
        QJsonObject run = autoRun(id, QStringLiteral("COMPLETED"), true);
        run.insert(QStringLiteral("job_id"), 21);
        backend.resetRuns({run});
        const Answer corrected = ask(backend, QStringLiteral("CorrectRun"),
                                     {{QStringLiteral("run_id"), id}, {QStringLiteral("expected_revision"), 1},
                                      {QStringLiteral("changes"), QJsonObject{{QStringLiteral("job_id"), 24}}},
                                      {QStringLiteral("reason"), QString::fromUtf8("核对")}});
        QVERIFY2(corrected.ok, qPrintable(corrected.code + QLatin1Char(' ') + corrected.message));
        const QJsonArray after = everyListedRun(backend);
        QCOMPARE(after.size(), 1);
        QVERIFY2(onlyDeclared(after).isEmpty(), qPrintable(onlyDeclared(after)));
        QVERIFY(!QJsonDocument(corrected.payload).toJson().contains("role_group"));
    }

    // J-1 (audit 2026-12-06): RequestParsers.TrendTimeZone. Left out, the legacy UTC days; null,
    // the display zone SetDisplayTimeZone holds; an id the zone database does not know, or a
    // blank one, the display zone with time_zone_unresolved, never a refusal. The mock refused
    // such an id with a sentence of its own, so no mock-backed screen could show the answer the
    // Collector gives. Only a value of the wrong shape is refused.
    void trendTimeZoneFallsBackToTheDisplayZoneLikeTheCollector()
    {
        mr::MockBackend backend;
        QJsonObject run = autoRun(QStringLiteral("11111111-1111-4111-8111-111111111111"), QStringLiteral("COMPLETED"), true);
        // 00:30 on 2 September in Singapore, still 1 September in UTC.
        run.insert(QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-01T16:30:00.000Z"));
        run.insert(QStringLiteral("entered_at_utc"), QStringLiteral("2026-09-01T16:31:00.000Z"));
        run.insert(QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-01T16:50:00.000Z"));
        run.insert(QStringLiteral("duration_ms"), 1140000.0);
        backend.resetRuns({run});
        const QString singapore = QStringLiteral("Asia/Singapore");
        QVERIFY(ask(backend, QStringLiteral("SetDisplayTimeZone"), {{QStringLiteral("time_zone"), singapore}}).ok);

        const auto request = [](const QJsonValue &zone) {
            QJsonObject payload{{QStringLiteral("filter"), QJsonObject{}},
                                {QStringLiteral("trend_granularity"), QStringLiteral("day")}};
            if (!zone.isUndefined())
                payload.insert(QStringLiteral("trend_time_zone"), zone);
            return payload;
        };
        const auto trend = [&](const QJsonValue &zone) {
            const Answer answer = ask(backend, QStringLiteral("GetDashboardStats"), request(zone));
            return answer.ok ? answer.payload.value(QStringLiteral("trend")).toObject() : QJsonObject();
        };
        const auto bucketOn = [](const QJsonObject &series, const QString &key, const QString &value) {
            const QJsonArray buckets = series.value(QStringLiteral("buckets")).toArray();
            for (const auto &bucket : buckets)
                if (bucket.toObject().value(key).toString() == value)
                    return bucket.toObject();
            return QJsonObject();
        };

        const QJsonObject utc = trend(QJsonValue(QJsonValue::Undefined));
        QCOMPARE(utc.value(QStringLiteral("buckets")).toArray().size(), 30);
        QVERIFY(!bucketOn(utc, QStringLiteral("start_utc"), QStringLiteral("2026-09-01T00:00:00.000Z")).isEmpty());
        QCOMPARE(bucketOn(utc, QStringLiteral("start_utc"), QStringLiteral("2026-09-01T00:00:00.000Z"))
                     .value(QStringLiteral("completed_count")).toInt(), 1);
        const QJsonArray utcBuckets = utc.value(QStringLiteral("buckets")).toArray();
        for (const auto &bucket : utcBuckets)
            QVERIFY(!bucket.toObject().contains(QStringLiteral("start_day")));

        const QJsonObject display = trend(QJsonValue(QJsonValue::Null));
        QCOMPARE(display.value(QStringLiteral("buckets")).toArray().size(), 30);
        QVERIFY(!display.contains(QStringLiteral("time_zone_unresolved")));
        const QJsonArray displayBuckets = display.value(QStringLiteral("buckets")).toArray();
        for (const auto &value : displayBuckets) {
            const QJsonObject bucket = value.toObject();
            const QDate day = QDate::fromString(bucket.value(QStringLiteral("start_day")).toString(), Qt::ISODate);
            QVERIFY(day.isValid());
            QCOMPARE(bucket.value(QStringLiteral("start_utc")).toString(),
                     day.startOfDay(QTimeZone(singapore.toUtf8())).toUTC().toString(Qt::ISODateWithMs));
        }
        QCOMPARE(bucketOn(display, QStringLiteral("start_day"), QStringLiteral("2026-09-02"))
                     .value(QStringLiteral("completed_count")).toInt(), 1);
        QCOMPARE(bucketOn(display, QStringLiteral("start_day"), QStringLiteral("2026-09-01"))
                     .value(QStringLiteral("completed_count")).toInt(), 0);
        QCOMPARE(trend(singapore), display);

        for (const QString &unknown : {QStringLiteral("Mars/Olympus_Mons"), QStringLiteral(" ")}) {
            QJsonObject fallback = trend(unknown);
            QCOMPARE(fallback.value(QStringLiteral("time_zone_unresolved")).toBool(), true);
            fallback.remove(QStringLiteral("time_zone_unresolved"));
            QCOMPARE(fallback, display);
        }

        QCOMPARE(refusalKey(backend, QStringLiteral("GetDashboardStats"), request(42)),
                 QStringLiteral("ipc.field.not_string"));
        QCOMPARE(refusalKey(backend, QStringLiteral("GetDashboardStats"), request(QString(101, QLatin1Char('a')))),
                 QStringLiteral("ipc.field.too_long"));
    }

    // X2-4: the refusals the Collector words from its catalogue come with that sentence and its
    // reference, so a translated interface shows them translated in a mock run too.
    void refusalsCarryTheCatalogueReference()
    {
        mr::MockBackend backend;
        const QString id = QStringLiteral("11111111-1111-4111-8111-111111111111");
        backend.resetRuns({autoRun(id, QStringLiteral("COMPLETED"), true)});
        const auto correction = [&](const QString &runId, int revision, const QString &reason) {
            return QJsonObject{{QStringLiteral("run_id"), runId}, {QStringLiteral("expected_revision"), revision},
                               {QStringLiteral("changes"), QJsonObject{{QStringLiteral("note"), QStringLiteral("x")}}},
                               {QStringLiteral("reason"), reason}};
        };
        const Answer unreasoned = ask(backend, QStringLiteral("CorrectRun"), correction(id, 1, QString()));
        QCOMPARE(unreasoned.code, QStringLiteral("ERR_REASON_REQUIRED"));
        QCOMPARE(unreasoned.message, collectorChinese("mutation.reason_required"));
        QCOMPARE(refusalKey(backend, QStringLiteral("CorrectRun"), correction(id, 1, QString())),
                 QStringLiteral("mutation.reason_required"));
        QCOMPARE(refusalKey(backend, QStringLiteral("CorrectRun"), correction(id, 7, QStringLiteral("r"))),
                 QStringLiteral("mutation.revision_conflict"));
        QCOMPARE(refusalKey(backend, QStringLiteral("CorrectRun"),
                            correction(QStringLiteral("99999999-9999-4999-8999-999999999999"), 1, QStringLiteral("r"))),
                 QStringLiteral("history.run_not_found"));
        QJsonObject backwards = correction(id, 1, QStringLiteral("r"));
        backwards.insert(QStringLiteral("changes"),
                         QJsonObject{{QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-01T12:05:00.000Z")}});
        QCOMPARE(refusalKey(backend, QStringLiteral("CorrectRun"), backwards), QStringLiteral("mutation.matched_after_entered"));
    }

    // X2-5: RunReflectionRepository.GetSummary breaks ties on run_id, and a run without a match
    // time is the last candidate for 下一条待写.
    void reflectionSummaryBreaksTiesLikeTheCollector()
    {
        mr::MockBackend backend;
        const auto written = [](const char *id) {
            QJsonObject run = autoRun(QString::fromLatin1(id), QStringLiteral("COMPLETED"), true);
            run.insert(QStringLiteral("reflection"),
                       QJsonObject{{QStringLiteral("updated_at_utc"), QStringLiteral("2026-09-02T08:00:00.000Z")}});
            return run;
        };
        QJsonObject unmatched = autoRun(QStringLiteral("00000000-0000-4000-8000-000000000001"),
                                        QStringLiteral("COMPLETED"), true);
        unmatched.insert(QStringLiteral("matched_at_utc"), QJsonValue::Null);
        backend.resetRuns({written("22222222-2222-4222-8222-222222222222"), written("11111111-1111-4111-8111-111111111111"),
                           unmatched,
                           autoRun(QStringLiteral("44444444-4444-4444-8444-444444444444"), QStringLiteral("COMPLETED"), true),
                           autoRun(QStringLiteral("33333333-3333-4333-8333-333333333333"), QStringLiteral("COMPLETED"), true)});
        const QJsonObject summary = backend.reflectionSummary(5);
        const QJsonArray recent = summary.value(QStringLiteral("recent")).toArray();
        QCOMPARE(recent.size(), 2);
        QCOMPARE(recent.at(0).toObject().value(QStringLiteral("run")).toObject().value(QStringLiteral("run_id")).toString(),
                 QStringLiteral("11111111-1111-4111-8111-111111111111"));
        QCOMPARE(summary.value(QStringLiteral("next_pending")).toObject().value(QStringLiteral("run_id")).toString(),
                 QStringLiteral("33333333-3333-4333-8333-333333333333"));
    }

    // R2b-1 / F4: prepare_issue and submit name each entry the library would refuse - an edited copy
    // of another account's entry (refused only when another account is signed in; without a known
    // account the publisher refuses that entry alone), a macro of 16 lines, a refused character -
    // with the catalogue sentence; nothing is prepared.
    void communitySubmissionNamesWhatTheLibraryRefuses()
    {
        mr::MockBackend backend;
        backend.setCommunityLibraryFetched(true);
        QCOMPARE(communityStatus(backend, QStringLiteral("install"), {{QStringLiteral("id"), entryId(103)}}),
                 QStringLiteral("installed"));
        const QJsonObject installed = localRow(backend, entryId(103));
        QJsonObject edited = installed.value(QStringLiteral("content")).toObject();
        edited.insert(QStringLiteral("body"), QStringLiteral("/p my own words"));
        QCOMPARE(communityStatus(backend, QStringLiteral("save"),
                                 {{QStringLiteral("content"), edited}, {QStringLiteral("revision"), 1},
                                  {QStringLiteral("position"), 0}, {QStringLiteral("favorite"), false}}),
                 QStringLiteral("saved"));
        QStringList sixteen;
        for (int line = 0; line < 16; ++line) sixteen << QStringLiteral("/p %1").arg(line);
        const QJsonObject longMacro = draft(201, QStringLiteral("macro"), QStringLiteral("Long"), sixteen.join(u'\n'));
        const QJsonObject hidden = draft(202, QStringLiteral("reminder"), QStringLiteral("Hidden") + QChar(0x200B),
                                         QStringLiteral("text"));
        const QJsonObject clean = draft(203, QStringLiteral("reminder"), QStringLiteral("Clean"), QStringLiteral("text"));
        const auto submit = [&](const QString &action, const QJsonArray &items, const QJsonValue &author) {
            QJsonObject payload{{QStringLiteral("items"), items}, {QStringLiteral("base_revisions"), QJsonObject{}},
                                {QStringLiteral("license"), QStringLiteral("CC-BY-4.0")}, {QStringLiteral("consent"), true}};
            if (!author.isNull()) payload.insert(QStringLiteral("author_id"), author);
            return community(backend, action, payload);
        };

        const QJsonObject refused = submit(QStringLiteral("prepare_issue"), {edited, longMacro, hidden, clean}, 999);
        QCOMPARE(refused.value(QStringLiteral("status")).toString(), QStringLiteral("items_refused"));
        const QJsonArray items = refused.value(QStringLiteral("items")).toArray();
        QCOMPARE(items.size(), 3);
        const auto item = [&](int index) { return items.at(index).toObject(); };
        QCOMPARE(item(0).value(QStringLiteral("id")).toString(), entryId(103));
        QCOMPARE(item(0).value(QStringLiteral("problem")).toString(), QStringLiteral("not_original_author"));
        QCOMPARE(item(0).value(QStringLiteral("message_ref")).toObject().value(QStringLiteral("key")).toString(),
                 QStringLiteral("community.submission.not_original_author"));
        QCOMPARE(item(1).value(QStringLiteral("problem")).toString(), QStringLiteral("macro_lines"));
        QCOMPARE(item(1).value(QStringLiteral("message_ref")).toObject().value(QStringLiteral("key")).toString(),
                 QStringLiteral("community.submission.macro_too_long"));
        if (mr::collector_text::knows(QStringLiteral("community.submission.macro_too_long")))
            QCOMPARE(item(1).value(QStringLiteral("message")).toString(),
                     collectorChinese("community.submission.macro_too_long", {{QStringLiteral("title"), QStringLiteral("Long")}}));
        QCOMPARE(item(2).value(QStringLiteral("problem")).toString(), QStringLiteral("invalid_characters"));

        // The publisher's account may revise its entry; another account may not; without a known
        // account the copy is not held back here; submit is checked the same way, before anything else.
        QCOMPARE(submit(QStringLiteral("prepare_issue"), {edited}, 1001).value(QStringLiteral("status")).toString(),
                 QStringLiteral("prepared"));
        QCOMPARE(submit(QStringLiteral("prepare_issue"), {edited}, QJsonValue()).value(QStringLiteral("status")).toString(),
                 QStringLiteral("prepared"));
        QCOMPARE(submit(QStringLiteral("prepare_issue"), {edited}, 999).value(QStringLiteral("status")).toString(),
                 QStringLiteral("items_refused"));
        QCOMPARE(submit(QStringLiteral("submit"), {longMacro}, 123).value(QStringLiteral("status")).toString(),
                 QStringLiteral("items_refused"));
        QCOMPARE(submit(QStringLiteral("prepare_issue"), {clean}, QJsonValue()).value(QStringLiteral("status")).toString(),
                 QStringLiteral("prepared"));
    }

    // R2a-6: CommunityWorkspace.ImportFile - an exported file adds its rows, all or none; the mock
    // always answered invalid_file.
    void communityImportFileAddsTheExportedRows()
    {
        mr::MockBackend backend;
        const auto file = [](const QJsonArray &rows) {
            return QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("schema_version"), 1},
                                                               {QStringLiteral("items"), rows}}).toJson());
        };
        const auto row = [](const QJsonObject &content) {
            return QJsonObject{{QStringLiteral("content"), content}, {QStringLiteral("position"), 0},
                               {QStringLiteral("favorite"), false}, {QStringLiteral("upstream"), QJsonValue::Null}};
        };
        const QJsonObject macro = draft(301, QStringLiteral("macro"), QStringLiteral("Imported"), QStringLiteral("/p hi"));
        QJsonObject reminder = draft(302, QStringLiteral("reminder"), QStringLiteral("Linked"), QStringLiteral("text"));
        reminder.insert(QStringLiteral("links"), QJsonArray{entryId(301)});
        const qsizetype before = localRows(backend).size();
        QCOMPARE(communityStatus(backend, QStringLiteral("import_file"), {{QStringLiteral("file"), file({row(macro), row(reminder)})}}),
                 QStringLiteral("installed"));
        const QJsonArray after = localRows(backend);
        QCOMPARE(after.size(), before + 2);
        QCOMPARE(after.at(0).toObject().value(QStringLiteral("content")).toObject().value(QStringLiteral("id")).toString(),
                 entryId(301));
        QCOMPARE(communityStatus(backend, QStringLiteral("import_file"), {{QStringLiteral("file"), file({row(macro)})}}),
                 QStringLiteral("local_conflict"));
        QJsonObject dangling = draft(303, QStringLiteral("reminder"), QStringLiteral("Dangling"), QStringLiteral("text"));
        dangling.insert(QStringLiteral("links"), QJsonArray{entryId(399)});
        QCOMPARE(communityStatus(backend, QStringLiteral("import_file"), {{QStringLiteral("file"), file({row(dangling)})}}),
                 QStringLiteral("invalid_links"));
        QCOMPARE(communityStatus(backend, QStringLiteral("import_file"), {{QStringLiteral("file"), QStringLiteral("{\"items\":[]}")}}),
                 QStringLiteral("invalid_file"));
        QCOMPARE(localRows(backend).size(), before + 2);
    }

    // R2a-6: sign_out and cancel are answered in every build, as CommunityGithub ends them before it
    // asks for an App; with an App the account and a signed-in submit are answered too.
    void communityAccountActionsAnswerAsTheCollector()
    {
        mr::MockBackend backend;
        QCOMPARE(communityStatus(backend, QStringLiteral("sign_out")), QStringLiteral("signed_out"));
        QCOMPARE(communityStatus(backend, QStringLiteral("cancel")), QStringLiteral("cancelled"));
        QCOMPARE(communityStatus(backend, QStringLiteral("account")), QStringLiteral("app_not_configured"));

        backend.setCommunityGithubConfigured(true);
        QCOMPARE(communityStatus(backend, QStringLiteral("account")), QStringLiteral("signed_out"));
        const QJsonObject clean = draft(203, QStringLiteral("reminder"), QStringLiteral("Clean"), QStringLiteral("text"));
        const auto submit = [&](int author) {
            return community(backend, QStringLiteral("submit"),
                             {{QStringLiteral("items"), QJsonArray{clean}}, {QStringLiteral("base_revisions"), QJsonObject{}},
                              {QStringLiteral("license"), QStringLiteral("CC-BY-4.0")}, {QStringLiteral("consent"), true},
                              {QStringLiteral("author_id"), author}});
        };
        QCOMPARE(submit(123).value(QStringLiteral("status")).toString(), QStringLiteral("signed_out"));
        QCOMPARE(communityStatus(backend, QStringLiteral("poll")), QStringLiteral("signed_in"));
        QCOMPARE(community(backend, QStringLiteral("account")).value(QStringLiteral("account")).toObject()
                     .value(QStringLiteral("id")).toInt(), 123);
        QCOMPARE(submit(5).value(QStringLiteral("status")).toString(), QStringLiteral("account_changed"));
        const QJsonObject sent = submit(123);
        QCOMPARE(sent.value(QStringLiteral("status")).toString(), QStringLiteral("submitted"));
        QVERIFY(sent.value(QStringLiteral("issue")).toInt() > 0);
        QCOMPARE(communityStatus(backend, QStringLiteral("sign_out")), QStringLiteral("signed_out"));
        QCOMPARE(communityStatus(backend, QStringLiteral("account")), QStringLiteral("signed_out"));
        QCOMPARE(community(backend, QStringLiteral("cancel")).value(QStringLiteral("app_configured")).toBool(), true);
    }

    // R1-1 parity (CommunityWorkspace.Apply): a "keep" update does not bring back a linked entry the
    // player deleted, and leaves it unlinked; "replace" takes the source's links and installs them.
    void communityKeepUpdateLeavesADeletedLinkDeleted()
    {
        for (const char *mode : {"keep", "replace"}) {
            mr::MockBackend backend;
            backend.setCommunityLibraryFetched(true);
            const QString reminder = entryId(105);
            const QString macro = entryId(104);
            QCOMPARE(communityStatus(backend, QStringLiteral("install"), {{QStringLiteral("id"), reminder}}),
                     QStringLiteral("installed"));
            QCOMPARE(communityStatus(backend, QStringLiteral("delete"),
                                     {{QStringLiteral("id"), macro},
                                      {QStringLiteral("revision"), localRow(backend, macro).value(QStringLiteral("revision")).toInt()}}),
                     QStringLiteral("deleted"));
            // The author publishes revision 2 of the reminder (here through the review run, which
            // is the mock's one way to change a published entry).
            QCOMPARE(communityStatus(backend, QStringLiteral("review_dispatch"),
                                     {{QStringLiteral("id"), reminder}, {QStringLiteral("revision"), 1},
                                      {QStringLiteral("target_status"), QStringLiteral("verified")}}),
                     QStringLiteral("review_queued"));
            QCOMPARE(communityStatus(backend, QStringLiteral("review_run"), {{QStringLiteral("workflow_run_id"), 5'000'000'012.0}}),
                     QStringLiteral("review_succeeded"));
            const qsizetype before = localRows(backend).size();
            QCOMPARE(communityStatus(backend, QStringLiteral("apply"),
                                     {{QStringLiteral("id"), reminder},
                                      {QStringLiteral("revision"), localRow(backend, reminder).value(QStringLiteral("revision")).toInt()},
                                      {QStringLiteral("source_revision"), 2}, {QStringLiteral("mode"), QString::fromLatin1(mode)}}),
                     QStringLiteral("updated"));
            const bool keep = QLatin1String(mode) == QLatin1String("keep");
            QCOMPARE(localRows(backend).size(), keep ? before : before + 1);
            QCOMPARE(localRow(backend, reminder).value(QStringLiteral("content")).toObject().value(QStringLiteral("links")).toArray(),
                     keep ? QJsonArray() : QJsonArray{macro});
        }
    }

    // R3-1: MessageDispatcher.PublishAndRender, ReflectionHandlers, RunImportHandlers, UpdateBaseline
    // and BatchMutateRuns publish run_created / run_updated and stats_invalidated for an applied
    // mutation, and nothing for a replay or a save that changed nothing. The mock published none.
    void appliedMutationsPublishTheCollectorsLiveEvents()
    {
        mr::MockBackend backend;
        backend.setLiveMode(mr::MockBackend::LiveMode::None);
        const QString id = QStringLiteral("11111111-1111-4111-8111-111111111111");
        backend.resetRuns({autoRun(id, QStringLiteral("COMPLETED"), true)});
        backend.setAchievement(100, 10);
        EventLog log(backend);
        const QString reason = QString::fromUtf8("核对");
        const QStringList runAndStats{QStringLiteral("run_updated"), QStringLiteral("stats_invalidated")};

        const QJsonObject correction{{"run_id", id}, {"expected_revision", 1},
                                     {"changes", QJsonObject{{"note", "x"}}}, {"reason", reason}};
        const QString requestId = QStringLiteral("22222222-2222-4222-8222-222222222222");
        QVERIFY(askWithId(backend, QStringLiteral("CorrectRun"), correction, requestId).ok);
        QTRY_COMPARE(log.kinds(), runAndStats);
        QCOMPARE(log.events.at(0).value(QStringLiteral("event_type")).toString(), QStringLiteral("RunUpdated"));
        QCOMPARE(log.events.at(0).value(QStringLiteral("run")).toMap().value(QStringLiteral("revision")).toInt(), 2);
        QCOMPARE(log.events.at(1).value(QStringLiteral("event_type")).toString(), QStringLiteral("DiagnosticsMessage"));
        log.events.clear();
        QVERIFY(askWithId(backend, QStringLiteral("CorrectRun"), correction, requestId).payload
                    .value(QStringLiteral("idempotent_replay")).toBool());
        QTest::qWait(20);
        QVERIFY(log.events.isEmpty());

        QVERIFY(ask(backend, QStringLiteral("SetRunReflection"),
                    {{"run_id", id}, {"mood", "good"}, {"text", QString::fromUtf8("心得")}}).ok);
        QTRY_COMPARE(log.kinds(), runAndStats);
        QCOMPARE(log.events.at(1).value(QStringLiteral("message")).toString(), QStringLiteral("reflection_changed"));
        log.events.clear();

        const Answer created = ask(backend, QStringLiteral("CreateManualRun"),
                                   {{"region", "CN"}, {"content_id", 5}, {"result", "COMPLETED"},
                                    {"entered_at_utc", "2026-09-01T12:01:00.000Z"},
                                    {"ended_at_utc", "2026-09-01T12:10:00.000Z"}, {"reason", reason}});
        QVERIFY2(created.ok, qPrintable(created.message));
        QTRY_COMPARE(log.kinds(), (QStringList{QStringLiteral("run_created"), QStringLiteral("stats_invalidated")}));
        QCOMPARE(log.events.at(0).value(QStringLiteral("event_type")).toString(), QStringLiteral("RunStarted"));
        QCOMPARE(log.events.at(0).value(QStringLiteral("run")).toMap().value(QStringLiteral("run_id")).toString(),
                 created.payload.value(QStringLiteral("run_id")).toString());
        log.events.clear();

        // A baseline save announces only the statistics, and only when it changed something.
        const QJsonObject baseline{{"goal_count", 200}, {"baseline_completed_count", 10}, {"reason", reason}};
        QVERIFY(ask(backend, QStringLiteral("UpdateAchievementBaseline"), baseline).ok);
        QTRY_COMPARE(log.kinds(), QStringList{QStringLiteral("stats_invalidated")});
        log.events.clear();
        QVERIFY(ask(backend, QStringLiteral("UpdateAchievementBaseline"), baseline).ok);
        QTest::qWait(20);
        QVERIFY(log.events.isEmpty());

        // A batch and an import announce only the statistics; a replayed import nothing.
        QVERIFY(ask(backend, QStringLiteral("BatchMutateRuns"),
                    {{"action", "soft_delete"}, {"reason", reason},
                     {"runs", QJsonArray{QJsonObject{{"run_id", id}, {"expected_revision", 2}}}}}).ok);
        QTRY_COMPARE(log.kinds(), QStringList{QStringLiteral("stats_invalidated")});
        log.events.clear();
        const Answer preview = previewImport(backend, QStringLiteral("JSON"),
                                             {QJsonObject{{"region", "CN"}, {"content_id", 5}, {"result", "COMPLETED"},
                                                          {"entered_at_utc", "2026-09-02T12:01:00.000Z"},
                                                          {"ended_at_utc", "2026-09-02T12:10:00.000Z"}}},
                                             QStringLiteral("own.json"));
        QVERIFY2(preview.ok, qPrintable(preview.message));
        const QJsonObject commit{{"preview_id", preview.payload.value(QStringLiteral("preview_id"))},
                                 {"row_numbers", QJsonArray{1}}, {"confirm_own_records", true}};
        QVERIFY(ask(backend, QStringLiteral("CommitRunImport"), commit).ok);
        QTRY_COMPARE(log.kinds(), QStringList{QStringLiteral("stats_invalidated")});
        QCOMPARE(log.events.at(0).value(QStringLiteral("message")).toString(), QStringLiteral("records_imported"));
        log.events.clear();
        QVERIFY(ask(backend, QStringLiteral("CommitRunImport"), commit).payload.value(QStringLiteral("replayed")).toBool());
        QTest::qWait(20);
        QVERIFY(log.events.isEmpty());

        // A restore, a delete and an undo announce the run as it now stands, as a correction does;
        // a batch assignment only the statistics, in the batch's sentence (CR DB2, DB5).
        int revision = 3;
        for (const char *type : {"RestoreRun", "SoftDeleteRun", "UndoRevision"}) {
            const Answer applied = ask(backend, QLatin1String(type), {{"run_id", id}, {"expected_revision", revision++}, {"reason", reason}});
            QVERIFY2(applied.ok, qPrintable(QLatin1String(type) + u' ' + applied.message));
            QTRY_COMPARE(log.kinds(), runAndStats);
            QCOMPARE(log.events.at(0).value(QStringLiteral("run")).toMap().value(QStringLiteral("revision")).toInt(), revision);
            QCOMPARE(log.events.at(1).value(QStringLiteral("message")).toString(), QString::fromUtf8("记录已变更，统计需要重新查询。"));
            log.events.clear();
        }
        const int other = backend.addCharacterProfile(QStringLiteral("CN"), QStringLiteral("B"), 50, 0, false);
        QVERIFY(ask(backend, QStringLiteral("BatchMutateRuns"),
                    {{"action", "assign_profile"}, {"profile_id", other}, {"reason", reason},
                     {"runs", QJsonArray{QJsonObject{{"run_id", id}, {"expected_revision", revision}}}}}).ok);
        QTRY_COMPARE(log.kinds(), QStringList{QStringLiteral("stats_invalidated")});
        QCOMPARE(log.events.at(0).value(QStringLiteral("message")).toString(), QString::fromUtf8("历史记录已批量更新，请重新查询。"));
    }

    // R3-2: LiveEventBus.PublishRunFinished carries the run as it now stands, with its final result,
    // stored before the event; the match is published before the run is entered or its duty known.
    // The mock sent the frozen in-flight run and never stored it.
    void aFinishedRunIsStoredAndCarriedByItsEvents()
    {
        mr::MockBackend backend;
        const int before = runCount(backend);
        EventLog log(backend);
        backend.simulateRunTransitions(QStringLiteral("COMPLETED"));
        QCOMPARE(log.kinds(), (QStringList{QStringLiteral("run_state_changed"), QStringLiteral("run_state_changed"),
                                           QStringLiteral("run_state_changed"), QStringLiteral("run_finished")}));
        const QVariantMap matched = log.events.at(0).value(QStringLiteral("run")).toMap();
        QVERIFY(!matched.value(QStringLiteral("run_id")).toString().isEmpty());
        for (const char *key : {"entered_at_utc", "content_id", "duty_name", "job_id"})
            QVERIFY2(matched.value(QLatin1String(key)).isNull(), key);
        const QVariantMap finished = log.events.at(3).value(QStringLiteral("run")).toMap();
        QCOMPARE(log.events.at(3).value(QStringLiteral("state")).toString(), QStringLiteral("COMPLETED"));
        QCOMPARE(finished.value(QStringLiteral("run_id")), matched.value(QStringLiteral("run_id")));
        QCOMPARE(finished.value(QStringLiteral("result")).toString(), QStringLiteral("COMPLETED"));
        QVERIFY(QDateTime::fromString(finished.value(QStringLiteral("ended_at_utc")).toString(), Qt::ISODateWithMs).isValid());
        QVERIFY(finished.value(QStringLiteral("duration_ms")).toDouble() > 0);
        QCOMPARE(finished.value(QStringLiteral("pending_review")).toBool(), false);
        QCOMPARE(log.events.at(2).value(QStringLiteral("run")).toMap().value(QStringLiteral("result")).toString(),
                 QStringLiteral("COMPLETED"));
        QCOMPARE(ask(backend, QStringLiteral("GetCurrentRun")).payload.value(QStringLiteral("state")).toString(),
                 QStringLiteral("IDLE"));
        QCOMPARE(runCount(backend), before + 1);
        const Answer chain = ask(backend, QStringLiteral("GetRunRevisions"),
                                 {{"run_id", finished.value(QStringLiteral("run_id")).toString()}});
        QVERIFY(chain.ok);
        QCOMPARE(chain.payload.value(QStringLiteral("items")).toArray().at(0).toObject()
                     .value(QStringLiteral("change_kind")).toString(), QStringLiteral("CREATE_AUTO"));

        // The same finish arriving again names the same run; the next run is another one.
        log.events.clear();
        backend.emitRunFinished(QStringLiteral("COMPLETED"));
        QCOMPARE(log.events.at(0).value(QStringLiteral("run")).toMap().value(QStringLiteral("run_id")),
                 finished.value(QStringLiteral("run_id")));
        QCOMPARE(runCount(backend), before + 1);
        log.events.clear();
        backend.simulateRunTransitions(QStringLiteral("UNKNOWN_FINAL_STATE"));
        const QVariantMap unknown = log.events.last().value(QStringLiteral("run")).toMap();
        QVERIFY(unknown.value(QStringLiteral("run_id")) != finished.value(QStringLiteral("run_id")));
        QCOMPARE(unknown.value(QStringLiteral("result")).toString(), QStringLiteral("UNKNOWN"));
        QCOMPARE(unknown.value(QStringLiteral("pending_review")).toBool(), true);
        QCOMPARE(runCount(backend), before + 2);
    }

    // R3-3: LiveProtocolPipeline.ValidateCandidateModeChange - the candidate observer is set up when a
    // capture session starts, so validation cannot be switched on while capture runs; off always can.
    void candidateValidationWaitsForCaptureToStop()
    {
        mr::MockBackend backend;
        const QJsonObject on{{"candidate_validation_enabled", true}};
        const Answer refused = ask(backend, QStringLiteral("UpdateCaptureSettings"), on);
        QCOMPARE(refused.code, QStringLiteral("ERR_CAPTURE_ALREADY_RUNNING"));
        QCOMPARE(refusalKey(backend, QStringLiteral("UpdateCaptureSettings"), on),
                 QStringLiteral("capture.settings.stop_before_validation"));
        QVERIFY(!ask(backend, QStringLiteral("GetCaptureSettings")).payload
                     .value(QStringLiteral("candidate_validation_enabled")).toBool());
        QVERIFY(ask(backend, QStringLiteral("StopCapture")).ok);
        QVERIFY(ask(backend, QStringLiteral("UpdateCaptureSettings"), on).ok);
        QVERIFY(ask(backend, QStringLiteral("StartCapture")).ok);
        QVERIFY(ask(backend, QStringLiteral("UpdateCaptureSettings"), {{"candidate_validation_enabled", false}}).ok);
    }

    // R3-4: CalibrationHandlers.Confirm accepts RELABEL with a roulette_name, which the Desktop sends
    // for 改名, and words its refusals from the catalogue. It reads the verdicts before it asks the
    // pipeline whether a draft is ready (CR DB3).
    void calibrationRelabelIsAcceptedWithItsName()
    {
        mr::MockBackend backend;
        const auto verdicts = [](const QJsonObject &verdict) {
            return QJsonObject{{"verdicts", verdict.isEmpty() ? QJsonArray() : QJsonArray{verdict}}};
        };
        backend.setCalibrationFixture(QStringLiteral("observing"));
        QCOMPARE(refusalKey(backend, QStringLiteral("ConfirmCalibration"), verdicts({{"event_id", "e1"}, {"verdict", "MAYBE"}})),
                 QStringLiteral("calibration.verdict_invalid"));
        QCOMPARE(refusalKey(backend, QStringLiteral("ConfirmCalibration"), verdicts({{"event_id", "e1"}, {"verdict", "CORRECT"}})),
                 QStringLiteral("calibration.not_ready"));
        backend.setCalibrationFixture(QStringLiteral("ready"));
        QCOMPARE(refusalKey(backend, QStringLiteral("ConfirmCalibration"), verdicts({})),
                 QStringLiteral("calibration.verdicts_empty"));
        QCOMPARE(refusalKey(backend, QStringLiteral("ConfirmCalibration"),
                            verdicts({{"event_id", "e1"}, {"verdict", "MAYBE"}})),
                 QStringLiteral("calibration.verdict_invalid"));
        QCOMPARE(refusalKey(backend, QStringLiteral("ConfirmCalibration"),
                            verdicts({{"event_id", "e1"}, {"verdict", "RELABEL"}})),
                 QStringLiteral("calibration.relabel_needs_name"));
        const Answer relabelled = ask(backend, QStringLiteral("ConfirmCalibration"),
                                      verdicts({{"event_id", "e1"}, {"verdict", "RELABEL"},
                                                {"roulette_name", QString::fromUtf8("导随")}}));
        QVERIFY2(relabelled.ok, qPrintable(relabelled.message));
        QCOMPARE(backend.calibrationFixture(), QStringLiteral("done"));
        backend.setCalibrationFixture(QStringLiteral("ready"));
        QCOMPARE(refusalKey(backend, QStringLiteral("ConfirmCalibration"), verdicts({{"event_id", "e1"}, {"verdict", "WRONG"}})),
                 QStringLiteral("calibration.rejected"));
        QCOMPARE(backend.calibrationFixture(), QStringLiteral("observing"));
    }

    // R3-5: MentorRunStateMachine - stopping capture interrupts a run inside a duty and cancels one
    // only matched; with no run in flight nothing finishes and only the capture status changes.
    void stoppingCaptureFinishesOnlyARunInFlight()
    {
        mr::MockBackend backend;
        EventLog log(backend);
        QVERIFY(ask(backend, QStringLiteral("StopCapture")).ok);
        QTRY_VERIFY(log.kinds().contains(QStringLiteral("run_finished")));
        const QVariantMap finished = log.events.last();
        QCOMPARE(finished.value(QStringLiteral("state")).toString(), QStringLiteral("INTERRUPTED"));
        QCOMPARE(finished.value(QStringLiteral("run")).toMap().value(QStringLiteral("result")).toString(),
                 QStringLiteral("INTERRUPTED"));
        QVERIFY(!finished.value(QStringLiteral("run")).toMap().value(QStringLiteral("run_id")).toString().isEmpty());
        log.events.clear();
        QVERIFY(ask(backend, QStringLiteral("StartCapture")).ok);
        QVERIFY(ask(backend, QStringLiteral("StopCapture")).ok);
        QTRY_VERIFY(log.kinds().contains(QStringLiteral("collector_status")));
        QVERIFY(!log.kinds().contains(QStringLiteral("run_finished")));

        mr::MockBackend matched;
        matched.setLiveMode(mr::MockBackend::LiveMode::Matched);
        EventLog cancelled(matched);
        QVERIFY(ask(matched, QStringLiteral("StopCapture")).ok);
        QTRY_VERIFY(cancelled.kinds().contains(QStringLiteral("run_finished")));
        QCOMPARE(cancelled.events.last().value(QStringLiteral("state")).toString(), QStringLiteral("CANCELLED_BEFORE_ENTRY"));
        QCOMPARE(cancelled.events.last().value(QStringLiteral("run")).toMap().value(QStringLiteral("result")).toString(),
                 QStringLiteral("CANCELLED_BEFORE_ENTRY"));
    }

    // R3-7 / R3-11: refusals the mock wrote in its own words are the Collector's catalogue sentences,
    // and the capture and validation requests the Collector refuses are refused.
    void captureAndHistoryRefusalsAreTheCollectors()
    {
        mr::MockBackend backend;
        QCOMPARE(refusalKey(backend, QStringLiteral("StartCaptureValidation"), {}), QStringLiteral("capture.ownership_busy"));
        QCOMPARE(refusalKey(backend, QStringLiteral("UpdateHistoryRetentionSettings"), {{"retention_days", 40000}}),
                 QStringLiteral("history.retention_days_range"));
        const QString id = QStringLiteral("11111111-1111-4111-8111-111111111111");
        backend.resetRuns({autoRun(id, QStringLiteral("COMPLETED"), true)});
        QCOMPARE(refusalKey(backend, QStringLiteral("CorrectRun"),
                            {{"run_id", id}, {"expected_revision", 1}, {"changes", QJsonObject{{"game_build", "x"}}},
                             {"reason", "r"}}),
                 QStringLiteral("ipc.field.unknown"));
        QCOMPARE(refusalKey(backend, QStringLiteral("UndoRevision"), {{"run_id", id}, {"reason", "r"}}),
                 QStringLiteral("mutation.undo.creation"));
        QCOMPARE(refusalKey(backend, QStringLiteral("CreateManualRun"),
                            {{"region", "CN"}, {"result", "COMPLETED"}, {"game_build", "x"}, {"reason", "r"}}),
                 QStringLiteral("ipc.field.unknown"));

        // Validation: one session at a time, the declared markers, identity steps in an identity round.
        QVERIFY(ask(backend, QStringLiteral("StopCapture")).ok);
        QVERIFY(ask(backend, QStringLiteral("StartCaptureValidation")).ok);
        QCOMPARE(refusalKey(backend, QStringLiteral("StartCaptureValidation"), {}),
                 QStringLiteral("capture.validation.still_running"));
        backend.setValidationFixture(QStringLiteral("RECORDING"));
        QCOMPARE(refusalKey(backend, QStringLiteral("AddCaptureValidationMarker"), {{"marker", "lunch"}}),
                 QStringLiteral("capture.validation.marker_invalid"));
        QCOMPARE(refusalKey(backend, QStringLiteral("AddCaptureValidationMarker"), {{"marker", "character_a"}}),
                 QStringLiteral("capture.validation.marker_invalid"));
        QVERIFY(ask(backend, QStringLiteral("AddCaptureValidationMarker"), {{"marker", "pop"}}).ok);

        mr::MockBackend undetermined;
        undetermined.setAdapterUndetermined(true);
        QCOMPARE(refusalKey(undetermined, QStringLiteral("StartCapture"), {}), QStringLiteral("capture.start.adapter_undetermined"));
        QVERIFY(ask(undetermined, QStringLiteral("StartCapture"), {{"adapter_id", "Ethernet"}}).ok);

        mr::MockBackend missing;
        missing.setNpcapMissing(true);
        QCOMPARE(refusalKey(missing, QStringLiteral("StartCapture"), {}), QStringLiteral("capture.npcap.not_installed"));
        QCOMPARE(refusalKey(missing, QStringLiteral("StartCaptureValidation"), {}),
                 QStringLiteral("capture.validation.npcap_unavailable"));
    }

    // R3-8: MessageDispatcher.BackupDatabase answers the file it wrote - the managed backup folder
    // when the request names none, as the Desktop's never does - and how many old copies it pruned.
    void backupNamesTheFileItWrote()
    {
        mr::MockBackend backend;
        const Answer backup = ask(backend, QStringLiteral("BackupDatabase"));
        QVERIFY(backup.ok);
        const QString target = backup.payload.value(QStringLiteral("target_path")).toString();
        QVERIFY2(target.startsWith(backend.dataDirectory()) && target.endsWith(QStringLiteral(".db")), qPrintable(target));
        QVERIFY(backup.payload.value(QStringLiteral("pruned_count")).isDouble());
    }

    // R3-9: $defs/ProtocolProfileStatus and $defs/Run are additionalProperties: false, and the run in
    // flight carries the required pending_review like every other Run.
    void liveRunsAndProfileStatusCarryOnlyDeclaredFields()
    {
        mr::MockBackend backend;
        const QSet<QString> profileFields = declaredProperties("ProtocolProfileStatus");
        QVERIFY(!profileFields.isEmpty());
        const QJsonObject profile = ask(backend, QStringLiteral("GetProtocolProfileStatus")).payload;
        QVERIFY2(undeclaredKeys(profile, profileFields).isEmpty(), qPrintable(undeclaredKeys(profile, profileFields).join(u',')));

        const QSet<QString> runFields = declaredProperties("Run");
        const QJsonObject live = ask(backend, QStringLiteral("GetCurrentRun")).payload.value(QStringLiteral("run")).toObject();
        QCOMPARE(live.value(QStringLiteral("pending_review")), QJsonValue(false));
        QVERIFY2(undeclaredKeys(live, runFields).isEmpty(), qPrintable(undeclaredKeys(live, runFields).join(u',')));
        EventLog log(backend);
        backend.simulateRunTransitions(QStringLiteral("COMPLETED"));
        for (const QVariantMap &event : std::as_const(log.events)) {
            const QJsonObject run = QJsonObject::fromVariantMap(event.value(QStringLiteral("run")).toMap());
            QVERIFY2(undeclaredKeys(run, runFields).isEmpty(), qPrintable(undeclaredKeys(run, runFields).join(u',')));
            QVERIFY(run.contains(QStringLiteral("pending_review")));
        }
    }

    // R3-10: CalibrationHandlers.Discard / LiveProtocolPipeline.DiscardCalibration. 重新观察 keeps a
    // local profile in force; 重新校准 retires it, which offers the rollback; retiring and restoring
    // together is refused, and so is either while a run is under way.
    void recalibrationRetiresAndRefusesLikeTheCollector()
    {
        mr::MockBackend backend;
        backend.setCalibrationFixture(QStringLiteral("idle"));
        const Answer observed = ask(backend, QStringLiteral("DiscardCalibration"));
        QVERIFY(observed.ok);
        QCOMPARE(backend.calibrationFixture(), QStringLiteral("idle"));
        QCOMPARE(refusalKey(backend, QStringLiteral("DiscardCalibration"),
                            {{"retire_local_profile", true}, {"restore_local_profile", true}}),
                 QStringLiteral("calibration.discard_conflict"));
        QCOMPARE(refusalKey(backend, QStringLiteral("DiscardCalibration"), {{"retire_local_profile", true}}),
                 QStringLiteral("calibration.change_during_run"));
        backend.setLiveMode(mr::MockBackend::LiveMode::None);
        const Answer retired = ask(backend, QStringLiteral("DiscardCalibration"), {{"retire_local_profile", true}});
        QVERIFY2(retired.ok, qPrintable(retired.message));
        QCOMPARE(retired.payload.value(QStringLiteral("state")).toString(), QStringLiteral("OBSERVING"));
        QVERIFY(backend.retiredLocalProfileAvailable());
        QVERIFY(ask(backend, QStringLiteral("DiscardCalibration"), {{"restore_local_profile", true}}).ok);
        QCOMPARE(backend.calibrationFixture(), QStringLiteral("idle"));
    }

    // R3-12: GetDungeonStats / GetJobStats refuse paging out of range as QueryRuns does, and order by
    // the requested column (StatsSorting); an undeclared sort field is refused.
    void statsTablesPageAndSortLikeTheCollector()
    {
        mr::MockBackend backend;
        QCOMPARE(refusalKey(backend, QStringLiteral("GetDungeonStats"), {{"page", 0}}), QStringLiteral("ipc.field.out_of_range"));
        QCOMPARE(refusalKey(backend, QStringLiteral("GetJobStats"), {{"page_size", 500}}), QStringLiteral("ipc.field.out_of_range"));
        QCOMPARE(refusalKey(backend, QStringLiteral("GetJobStats"), {{"sort", QJsonObject{{"field", "role"}}}}),
                 QStringLiteral("ipc.field.undeclared_value"));
        // Both directions, so an order the mock happened to keep anyway cannot pass (CR DB5).
        for (const bool ascending : {true, false}) {
            const Answer byName = ask(backend, QStringLiteral("GetJobStats"),
                                      {{"page_size", 200}, {"sort", QJsonObject{{"field", "name"}, {"direction", ascending ? "asc" : "desc"}}}});
            QVERIFY(byName.ok);
            const QJsonArray rows = byName.payload.value(QStringLiteral("items")).toArray();
            QVERIFY(rows.size() > 2);
            for (qsizetype i = 1; i < rows.size(); ++i) {
                const QString before = rows.at(i - 1).toObject().value(QStringLiteral("job_name")).toString();
                const QString after = rows.at(i).toObject().value(QStringLiteral("job_name")).toString();
                QVERIFY2(ascending ? before <= after : before >= after, qPrintable(before + u' ' + after));
            }
        }
    }

    // R3-13: an export of a staged selection may carry filter {include_deleted: true}; only another
    // filter key, or include_deleted false, is refused (MessageDispatcher.InvokeExport).
    void exportingASelectionAcceptsIncludeDeleted()
    {
        mr::MockBackend backend;
        const QString id = QStringLiteral("11111111-1111-4111-8111-111111111111");
        backend.resetRuns({autoRun(id, QStringLiteral("COMPLETED"), true)});
        const QJsonArray runs{QJsonObject{{"run_id", id}, {"expected_revision", 1}}};
        const Answer staged = ask(backend, QStringLiteral("StageHistorySelection"),
                                  {{"selection_id", mr::IBackend::historySelectionKey(runs)}, {"chunk_index", 0},
                                   {"last", true}, {"runs", runs}});
        QVERIFY2(staged.ok, qPrintable(staged.message));
        const QJsonValue selection = staged.payload.value(QStringLiteral("selection_id"));
        const auto exportWith = [&](const QJsonObject &filter) {
            return QJsonObject{{"target_path", "C:/x.csv"}, {"selection_id", selection}, {"filter", filter}};
        };
        const Answer exported = ask(backend, QStringLiteral("ExportCsv"), exportWith({{"include_deleted", true}}));
        QVERIFY2(exported.ok, qPrintable(exported.message));
        QCOMPARE(exported.payload.value(QStringLiteral("row_count")).toInt(), 1);
        QCOMPARE(refusalKey(backend, QStringLiteral("ExportCsv"), exportWith({{"include_deleted", false}})),
                 QStringLiteral("export.selection_requires_deleted"));
        QCOMPARE(refusalKey(backend, QStringLiteral("ExportCsv"), exportWith({{"job_id", 24}})),
                 QStringLiteral("ipc.field.unknown"));
    }

    // R3-14: CommunityHandlers answers an action it does not know with invalid_action, and pages the
    // public library by offset like the local list, its counts on the first page only.
    void communityAnswersUnknownActionsAndPagesTheLibrary()
    {
        mr::MockBackend backend;
        QCOMPARE(communityStatus(backend, QStringLiteral("frobnicate")), QStringLiteral("invalid_action"));
        backend.setCommunityLibraryFetched(true);
        const QJsonObject first = community(backend, QStringLiteral("browse"));
        QVERIFY(!first.value(QStringLiteral("entries")).toArray().isEmpty());
        QVERIFY(first.contains(QStringLiteral("likes")));
        const QJsonObject later = community(backend, QStringLiteral("browse"), {{"offset", 1}});
        QCOMPARE(later.value(QStringLiteral("entries")).toArray().size(),
                 first.value(QStringLiteral("entries")).toArray().size() - 1);
        QVERIFY(!later.contains(QStringLiteral("likes")));
        QCOMPARE(communityStatus(backend, QStringLiteral("browse"), {{"offset", -1}}), QStringLiteral("invalid_offset"));
    }

    // R3-6 / CR DB1: MessageDispatcher.UnknownMessageType refuses a type it does not know with
    // ERR_BAD_REQUEST, ipc.unknown_message_type and the type in details. The mock's older Collector
    // (no update download) refuses the download messages so as well; otherwise
    // BackendReply::isUnknownMessage does not take it for one and the Desktop does not fall back.
    void unknownMessagesAreRefusedLikeTheCollector()
    {
        const auto refusal = [](mr::MockBackend &backend, const QString &type) {
            QString answer;
            QObject context;
            QPointer<mr::BackendReply> reply = backend.request(type, {});
            reply->whenDone(&context, [&](bool, const QVariantMap &, const QString &code, const QString &) {
                answer = reply && mr::BackendReply::isUnknownMessage(reply)
                    ? code + u' ' + reply->errorDetails().value(QStringLiteral("message_type")).toString()
                    : QStringLiteral("not refused as unknown: ") + code;
            });
            static_cast<void>(QTest::qWaitFor([&] { return !answer.isEmpty(); }, 3000));
            return answer;
        };
        mr::MockBackend old;
        old.setUpdateDownloadSupported(false);
        for (const QString &type : {QStringLiteral("StartUpdateDownload"), QStringLiteral("CancelUpdateDownload"),
                                   QStringLiteral("ResolveUpdateMirrorOffer")})
            QCOMPARE(refusal(old, type), QStringLiteral("ERR_BAD_REQUEST ") + type);
        mr::MockBackend backend;
        QCOMPARE(refusal(backend, QStringLiteral("NoSuchMessage")), QStringLiteral("ERR_BAD_REQUEST NoSuchMessage"));
        QCOMPARE(ask(backend, QStringLiteral("NoSuchMessage")).message, collectorChinese("ipc.unknown_message_type"));
    }

    // R3-15: a mock run hands out a synthetic calibration code and a synthetic 99.9.9: neither link
    // may open the public calibration form or the project's real latest release.
    void mockLinksNeverReachThePublicPages()
    {
        mr::MockBackend backend;
        backend.setSharedCalibrationFixture(QStringLiteral("share"));
        const Answer share = ask(backend, QStringLiteral("GetCalibrationShareCode"));
        QVERIFY(share.ok);
        const QUrl form(share.payload.value(QStringLiteral("issue_url")).toString());
        QVERIFY(form.isValid());
        QVERIFY2(!form.path().startsWith(QStringLiteral("/Harendotes-Tang/MentorRecorder-Calibrations/")),
                 qPrintable(form.toString()));
        backend.setUpdateAvailable(true);
        const QJsonObject update = ask(backend, QStringLiteral("GetStatus")).payload.value(QStringLiteral("update")).toObject();
        QVERIFY(!update.value(QStringLiteral("release_url")).toString().endsWith(QStringLiteral("/releases/latest")));
        QVERIFY(update.value(QStringLiteral("release_url")).toString().endsWith(QStringLiteral("/v99.9.9")));
    }
};

} // namespace

MR_DESKTOP_TEST_SUITE(MockBackendContract)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    MockBackendContractTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "MockBackendContractTests.moc"
