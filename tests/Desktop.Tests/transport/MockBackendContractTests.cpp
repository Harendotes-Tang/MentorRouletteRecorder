// ---------------------------------------------------------------------------
// The offline backend sends only what the contract declares and answers as the Collector does
// where the 2026-12-02 audit found it did not (X2-1 to X2-5, R2a-6, R2b-1): capture status
// fields and tokens, the job's role group, catalogue references on refusals, tie-breaks, and the
// 提醒与宏 actions a mock run reaches - submission refusals, file import, the GitHub account
// actions and the source update in "keep" mode. MockBackendTests.cpp holds the older checks.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "MockBackendTestSupport.h"
#include "TestCollectorGuard.h"
#include "CollectorText.h"
#include "MockBackend.h"

#include <algorithm>

#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QStandardPaths>
#include <QTest>

namespace {

using mrtest::Answer;
using mrtest::ask;
using mrtest::autoRun;
using mrtest::collectorChinese;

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
    QTest::qWaitFor([&] { return done; }, 3000);
    return key;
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
    for (const auto &row : localRows(backend))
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

    // X2-3: $defs/Run and $defs/JobStatsRow have no role_group; the Desktop derives it from the
    // job, as against the Collector, and a job correction records no role_group change.
    void runsAndJobRowsCarryNoRoleGroup()
    {
        mr::MockBackend backend;
        const auto noGroup = [](const QJsonArray &rows) {
            return std::ranges::none_of(rows, [](const QJsonValue &row) {
                return row.toObject().contains(QStringLiteral("role_group"));
            });
        };
        const Answer seeded = ask(backend, QStringLiteral("QueryRuns"),
                                  {{QStringLiteral("filter"), QJsonObject{}}, {QStringLiteral("page"), 1},
                                   {QStringLiteral("page_size"), 200}});
        QVERIFY(seeded.ok);
        QVERIFY(!seeded.payload.value(QStringLiteral("items")).toArray().isEmpty());
        QVERIFY(noGroup(seeded.payload.value(QStringLiteral("items")).toArray()));
        QVERIFY(noGroup(backend.jobStats({})));

        const QString id = QStringLiteral("11111111-1111-4111-8111-111111111111");
        QJsonObject run = autoRun(id, QStringLiteral("COMPLETED"), true);
        run.insert(QStringLiteral("job_id"), 21);
        backend.resetRuns({run});
        const Answer corrected = ask(backend, QStringLiteral("CorrectRun"),
                                     {{QStringLiteral("run_id"), id}, {QStringLiteral("expected_revision"), 1},
                                      {QStringLiteral("changes"), QJsonObject{{QStringLiteral("job_id"), 24}}},
                                      {QStringLiteral("reason"), QString::fromUtf8("核对")}});
        QVERIFY2(corrected.ok, qPrintable(corrected.code + QLatin1Char(' ') + corrected.message));
        const Answer after = ask(backend, QStringLiteral("QueryRuns"),
                                 {{QStringLiteral("filter"), QJsonObject{}}, {QStringLiteral("page"), 1},
                                  {QStringLiteral("page_size"), 200}});
        QVERIFY(noGroup(after.payload.value(QStringLiteral("items")).toArray()));
        QVERIFY(!QJsonDocument(corrected.payload).toJson().contains("role_group"));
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
        const int before = localRows(backend).size();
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
            const int before = localRows(backend).size();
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
