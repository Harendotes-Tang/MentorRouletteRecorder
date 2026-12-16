// ---------------------------------------------------------------------------
// tst_mockbackend - the mock speaks the contract the Collector speaks.
//
// The screenshots, the QML smoke tests and most controller tests run on
// MockBackend, so every place it answers differently from the Collector is a
// place those tests can pass while the shipping build misbehaves (review
// OJ-6 / OX-6, DT1-X1, DT2-X4, DT3-X2). Each test below names the Collector
// code it mirrors.
// History reads, run corrections and the import live in
// MockBackendHistoryQueryTests.cpp, MockBackendRunCorrectionsTests.cpp and
// MockBackendImportTests.cpp.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "SilentSpeechSupport.h"
#include "MockBackendTestSupport.h"
#include "MockBackendRunHelpers.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "CollectorText.h"
#include "DutyCatalog.h"
#include "Formatters.h"
#include "JobCatalog.h"
#include "MockBackend.h"
#include "TtsService.h"

#include <QDateTime>
#include <QFile>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QScopeGuard>
#include <QSet>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTextToSpeech>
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

Answer saveBaseline(mr::MockBackend &backend, int goal, int baseline, const QString &effectiveAt)
{
    return ask(backend, QStringLiteral("UpdateAchievementBaseline"),
               {{QStringLiteral("goal_count"), goal},
                {QStringLiteral("baseline_completed_count"), baseline},
                {QStringLiteral("baseline_effective_at"), effectiveAt},
                {QStringLiteral("reason"), QString::fromUtf8("核对")}});
}

} // namespace

namespace {
class MockBackendTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // DT2-X4: the dataset is anchored to a fixed date for reproducible
    // screenshots, but a live event is something happening now. AppController
    // ignores state events emitted before it started (review OH-1) and capture
    // events older than its last answer, so a fixed stamp silenced the mock.
    void liveEventsCarryTheTimeTheyAreEmitted()
    {
        mr::MockBackend backend;
        QSignalSpy events(&backend, &mr::IBackend::liveEvent);
        const QDateTime before = QDateTime::currentDateTimeUtc().addSecs(-1);
        backend.emitStateChanged(QStringLiteral("MENTOR_MATCHED"));
        QCOMPARE(events.size(), 1);
        const QDateTime emitted = QDateTime::fromString(
            events.at(0).at(0).toMap().value(QStringLiteral("emitted_at_utc")).toString(),
            Qt::ISODateWithMs);
        QVERIFY(emitted.isValid());
        QVERIFY2(emitted >= before && emitted <= QDateTime::currentDateTimeUtc().addSecs(1),
                 qPrintable(emitted.toString(Qt::ISODateWithMs)));
    }

    void aControllerStartedNowAnnouncesTheMocksMatchAndEntry()
    {
        mr::AppSettings settings;
        const bool wasEnabled = settings.ttsEnabled();
        const auto restore = qScopeGuard([&settings, wasEnabled] { settings.setTtsEnabled(wasEnabled); });
        settings.setTtsEnabled(true);
        mr::MockBackend backend;
        // Qt's silent mock engine, never the machine's own voice (review S33-10).
        mr::AppController controller(&backend, &settings, nullptr, nullptr,
                                     mr::TtsService::EngineMode::Mock);
        MR_REQUIRE_SILENT_SPEECH(controller.tts());
        QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);
        backend.simulateRunTransitions(QString());
        QCOMPARE(spoke.size(), 2);
        QCOMPARE(spoke.at(0).at(0).toString(), QStringLiteral("matched"));
        QCOMPARE(spoke.at(1).at(0).toString(), QStringLiteral("entered"));
    }

    // OX-6: CaptureController / CaptureWire. While several clients wait for a
    // choice nothing is locked: no capture runs, and the build and region of
    // no client are known, so no profile is matched (GameProcessDetection.NotRunning).
    void anUnchosenClientIsAStoppedCaptureWithoutAProfile()
    {
        mr::MockBackend backend;
        backend.setRecordingFixture(QStringLiteral("multiple"));
        Answer status = ask(backend, QStringLiteral("GetCaptureStatus"));
        QVERIFY(status.ok);
        QCOMPARE(status.payload.value(QStringLiteral("state")).toString(), QStringLiteral("STOPPED"));
        QCOMPARE(status.payload.value(QStringLiteral("profile_status")).toString(), QStringLiteral("NONE"));
        QCOMPARE(status.payload.value(QStringLiteral("region")).toString(), QStringLiteral("UNKNOWN"));
        QVERIFY(status.payload.value(QStringLiteral("game_build")).isNull());
        // $defs/CaptureStatus has no profile_id or profile_matches_build (audit 2026-12-02 X2-1).
        QVERIFY(!status.payload.contains(QStringLiteral("profile_id")));
        QVERIFY(status.payload.value(QStringLiteral("capture_session_id")).isNull());
        QVERIFY(!status.payload.contains(QStringLiteral("profile_matches_build")));
        QVERIFY(status.payload.value(QStringLiteral("game_selection_required")).toBool());

        const QJsonObject choice = status.payload.value(QStringLiteral("game_processes"))
                                       .toArray().first().toObject();
        QVERIFY(ask(backend, QStringLiteral("SelectGameProcess"),
                    {{QStringLiteral("process_id"), choice.value(QStringLiteral("process_id"))},
                     {QStringLiteral("selection_token"), choice.value(QStringLiteral("selection_token"))}})
                    .ok);
        status = ask(backend, QStringLiteral("GetCaptureStatus"));
        QCOMPARE(status.payload.value(QStringLiteral("state")).toString(), QStringLiteral("RUNNING"));
        QCOMPARE(status.payload.value(QStringLiteral("profile_status")).toString(), QStringLiteral("VERIFIED"));
        QCOMPARE(status.payload.value(QStringLiteral("region")).toString(), QStringLiteral("CN"));
    }

    // DT3-X2: Domain/Events/SemanticEvent.cs names, and the parsed fields
    // SemanticEventProcessor.DetailJson stores for them. Every row has a name a
    // player can read; none reads 其他事件.
    void runEventsUseTheCollectorsEventTypes()
    {
        mr::MockBackend backend;
        const Answer page = queryRuns(backend);
        QSet<QString> seen;
        const QJsonArray items = page.payload.value(QStringLiteral("items")).toArray();
        for (const auto &item : items) {
            const QJsonObject run = item.toObject();
            const Answer events = ask(backend, QStringLiteral("GetRunEvents"),
                                      {{QStringLiteral("run_id"), run.value(QStringLiteral("run_id"))}});
            QVERIFY(events.ok);
            const QJsonArray eventList = events.payload.value(QStringLiteral("events")).toArray();
            for (const auto &value : eventList) {
                const QJsonObject event = value.toObject();
                const QString type = event.value(QStringLiteral("event_type")).toString();
                seen.insert(type);
                QVERIFY2(mr::Formatters::runEventLabel(type) != QString::fromUtf8("其他事件"),
                         qPrintable(type));
                const QJsonValue parsed = event.value(QStringLiteral("parsed"));
                if (type == QLatin1String("CONTENT_FINDER_POP")) {
                    QCOMPARE(parsed.toObject().value(QStringLiteral("roulette_id")),
                             run.value(QStringLiteral("mentor_roulette_id")));
                } else if (type == QLatin1String("ZONE_INITIALIZATION")) {
                    QVERIFY(parsed.toObject().contains(QStringLiteral("territory_id")));
                } else if (type == QLatin1String("DUTY_RESULT")) {
                    QCOMPARE(run.value(QStringLiteral("result")).toString(), QStringLiteral("COMPLETED"));
                    QVERIFY(parsed.isNull());
                } else if (type == QLatin1String("CONNECTION_LOST")) {
                    QCOMPARE(event.value(QStringLiteral("parser_status")).toString(),
                             QStringLiteral("SYNTHETIC"));
                    QVERIFY(event.value(QStringLiteral("opcode")).isNull());
                }
            }
        }
        QVERIFY(seen.contains(QStringLiteral("CONTENT_FINDER_POP")));
        QVERIFY(seen.contains(QStringLiteral("ZONE_INITIALIZATION")));
        QVERIFY(seen.contains(QStringLiteral("DUTY_RESULT")));
    }

    // CS7-D4: RunMutationService.UpdateAchievementBaseline - only a changed baseline moves
    // its effective time. A save that leaves the count as stored (a goal-only edit, or the
    // same number entered again) keeps the stored time, whatever time the request carries,
    // and the reply names the time actually stored. The mock answered "now" every time.
    void aBaselineSaveMovesTheEffectiveTimeOnlyWhenTheBaselineChanges()
    {
        mr::MockBackend backend;
        backend.setAchievement(2000, 1374);
        const QString first = QStringLiteral("2026-10-01T08:00:00.000Z");
        const QString second = QStringLiteral("2026-10-02T09:30:00.000Z");

        const Answer goalOnly = saveBaseline(backend, 1800, 1374, first);
        QVERIFY(goalOnly.ok);
        QCOMPARE(goalOnly.payload.value(QStringLiteral("goal_count")).toInt(), 1800);
        const QString kept = goalOnly.payload.value(QStringLiteral("baseline_effective_at")).toString();
        QVERIFY(!kept.isEmpty());
        QVERIFY2(kept != first, qPrintable(kept));

        const Answer changed = saveBaseline(backend, 1800, 1400, first);
        QVERIFY(changed.ok);
        QCOMPARE(changed.payload.value(QStringLiteral("baseline_effective_at")).toString(), first);

        const Answer sameAgain = saveBaseline(backend, 2000, 1400, second);
        QVERIFY(sameAgain.ok);
        QCOMPARE(sameAgain.payload.value(QStringLiteral("baseline_effective_at")).toString(), first);
        QCOMPARE(sameAgain.payload.value(QStringLiteral("goal_count")).toInt(), 2000);
    }

    // S33-3 (mock parity): RunMutationService.UpdateAchievementBaseline - a save with the
    // stored goal and the stored baseline writes nothing. It answers what is stored - the
    // update time and the effective time - under the id of the history entry that stored
    // them, is no replay, and announces nothing. A real change gets an entry and a time of
    // its own, and the next save that changes nothing answers those. The mock answered a
    // fresh id and the current time every time.
    void aBaselineSaveThatChangesNothingAnswersWhatIsStored()
    {
        mr::MockBackend backend;
        QSignalSpy events(&backend, &mr::IBackend::liveEvent);
        const auto field = [](const Answer &answer, const char *key) {
            return answer.payload.value(QLatin1String(key)).toString();
        };

        // The sample player's settings, saved again unchanged: stored long before today.
        const Answer unchanged = saveBaseline(backend, 2000, 1374, QStringLiteral("2026-10-01T08:00:00.000Z"));
        QVERIFY(unchanged.ok);
        QVERIFY(!unchanged.payload.value(QStringLiteral("idempotent_replay")).toBool());
        const QDateTime storedAt = QDateTime::fromString(field(unchanged, "updated_at_utc"), Qt::ISODateWithMs);
        QVERIFY2(storedAt.isValid() && storedAt < QDateTime::currentDateTimeUtc().addDays(-1),
                 qPrintable(field(unchanged, "updated_at_utc")));
        QVERIFY(!field(unchanged, "audit_event_id").isEmpty());
        const Answer again = saveBaseline(backend, 2000, 1374, QStringLiteral("2026-10-02T09:30:00.000Z"));
        QCOMPARE(field(again, "audit_event_id"), field(unchanged, "audit_event_id"));
        QCOMPARE(field(again, "updated_at_utc"), field(unchanged, "updated_at_utc"));
        QCOMPARE(field(again, "baseline_effective_at"), field(unchanged, "baseline_effective_at"));
        QCOMPARE(events.count(), 0);

        // A changed goal is stored under an entry of its own, and saved again it answers that.
        // Only the change is announced, as stale statistics (MessageDispatcher.UpdateBaseline).
        const Answer changed = saveBaseline(backend, 1800, 1374, QStringLiteral("2026-10-03T10:00:00.000Z"));
        QVERIFY(changed.ok);
        QTRY_COMPARE(events.count(), 1);
        QCOMPARE(events.at(0).at(0).toMap().value(QStringLiteral("kind")).toString(), QStringLiteral("stats_invalidated"));
        QVERIFY(field(changed, "audit_event_id") != field(unchanged, "audit_event_id"));
        QVERIFY(QDateTime::fromString(field(changed, "updated_at_utc"), Qt::ISODateWithMs) > storedAt);
        const Answer repeated = saveBaseline(backend, 1800, 1374, QStringLiteral("2026-10-04T10:00:00.000Z"));
        QCOMPARE(field(repeated, "audit_event_id"), field(changed, "audit_event_id"));
        QCOMPARE(field(repeated, "updated_at_utc"), field(changed, "updated_at_utc"));
        QCOMPARE(field(repeated, "baseline_effective_at"), field(changed, "baseline_effective_at"));
        QCOMPARE(repeated.payload.value(QStringLiteral("goal_count")).toInt(), 1800);
        QCOMPARE(events.count(), 1);
    }

    // B3-1 (owner's report; withdraws CS7-D4): the baseline is the count completed before
    // the software was installed, and every contributing completion it recorded is added
    // on top, whenever it ended - a record ending before the effective time, or carrying
    // no time at all, included. baseline_effective_at is still stored and answered, as
    // information only. The mock left out what ended before a changed baseline's time, so
    // 227 -> 229 with 5 completions recorded read 229 instead of 234.
    void progressAddsEveryContributingCompletionOnTopOfTheBaseline()
    {
        mr::MockBackend backend;
        const auto completed = [](const QString &id, const QJsonValue &matched,
                                  const QJsonValue &entered, const QJsonValue &ended) {
            QJsonObject run = autoRun(id, QStringLiteral("COMPLETED"), true);
            run.insert(QStringLiteral("matched_at_utc"), matched);
            run.insert(QStringLiteral("entered_at_utc"), entered);
            run.insert(QStringLiteral("ended_at_utc"), ended);
            return run;
        };
        const QJsonValue none(QJsonValue::Null);
        const QString effective = QStringLiteral("2026-09-05T00:00:00.000Z");
        QJsonObject offGoal = completed(QStringLiteral("66666666-6666-4666-8666-666666666666"),
                                        QStringLiteral("2026-09-06T13:00:00.000Z"),
                                        QStringLiteral("2026-09-06T13:01:00.000Z"),
                                        QStringLiteral("2026-09-06T13:20:00.000Z"));
        offGoal.insert(QStringLiteral("contributes_to_goal"), false);
        backend.resetRuns(QJsonArray{
            // Ended before the baseline's effective time.
            completed(QStringLiteral("11111111-1111-4111-8111-111111111111"),
                      QStringLiteral("2026-09-04T23:00:00.000Z"), QStringLiteral("2026-09-04T23:01:00.000Z"),
                      QStringLiteral("2026-09-04T23:59:59.999Z")),
            // Ended exactly then, and later.
            completed(QStringLiteral("22222222-2222-4222-8222-222222222222"),
                      QStringLiteral("2026-09-04T23:30:00.000Z"), QStringLiteral("2026-09-04T23:31:00.000Z"),
                      effective),
            completed(QStringLiteral("33333333-3333-4333-8333-333333333333"),
                      QStringLiteral("2026-09-06T12:00:00.000Z"), QStringLiteral("2026-09-06T12:01:00.000Z"),
                      QStringLiteral("2026-09-06T12:20:00.000Z")),
            // No end.
            completed(QStringLiteral("44444444-4444-4444-8444-444444444444"),
                      QStringLiteral("2026-09-07T12:00:00.000Z"), QStringLiteral("2026-09-07T12:01:00.000Z"),
                      none),
            // No time at all.
            completed(QStringLiteral("55555555-5555-4555-8555-555555555555"), none, none, none),
            // Taken off the goal: not part of the progress (review OK-1).
            offGoal});

        const Answer set = saveBaseline(backend, 2000, 227, effective);
        QVERIFY(set.ok);
        QCOMPARE(set.payload.value(QStringLiteral("baseline_effective_at")).toString(), effective);
        QJsonObject stats = backend.dashboardStats({});
        QCOMPARE(stats.value(QStringLiteral("achievement_progress")).toInt(), 232);
        QCOMPARE(stats.value(QStringLiteral("remaining")).toInt(), 1768);

        // The owner's change: a new baseline, effective now - every record still counts.
        const QString now = QStringLiteral("2026-10-04T08:00:00.000Z");
        const Answer changed = saveBaseline(backend, 2000, 229, now);
        QVERIFY(changed.ok);
        QCOMPARE(changed.payload.value(QStringLiteral("baseline_effective_at")).toString(), now);
        stats = backend.dashboardStats({});
        QCOMPARE(stats.value(QStringLiteral("baseline_completed_count")).toInt(), 229);
        QCOMPARE(stats.value(QStringLiteral("achievement_progress")).toInt(), 234);
        QCOMPARE(stats.value(QStringLiteral("remaining")).toInt(), 1766);

        const Answer zero = saveBaseline(backend, 2000, 0, QStringLiteral("2026-10-04T09:00:00.000Z"));
        QVERIFY(zero.ok);
        stats = backend.dashboardStats({});
        QCOMPARE(stats.value(QStringLiteral("achievement_progress")).toInt(), 5);
    }

    // Audit 2026-11-26 J-2: CollectorHost.PlanPlayerRound protects the scope the tester
    // consented to. A round starts only with its whitelist named, a generic whitelist write
    // during it is refused, and a round id is used once - each with the Collector's sentence.
    void aPlayerRoundKeepsTheScopeTheTesterConsentedTo()
    {
        mr::MockBackend backend;
        backend.setCandidateRoundFixture(false);
        const QString settings = QStringLiteral("UpdateCaptureSettings");
        const QString roundId = QStringLiteral("6f1c2a10-3b4d-4e5f-8a9b-0c1d2e3f4a5b");
        const QJsonObject start{{QStringLiteral("candidate_validation_enabled"), true},
                                {QStringLiteral("candidate_round_id"), roundId},
                                {QStringLiteral("candidate_round_profile_id"), QStringLiteral("global.2026.12.02.candidate")}};
        Answer refused = ask(backend, settings, start);
        QCOMPARE(refused.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(refused.message, collectorChinese("ipc.field.missing",
                                                   {{QStringLiteral("field"), QStringLiteral("research_payload_opcodes")}}));
        QJsonObject scoped = start;
        scoped.insert(QStringLiteral("research_payload_opcodes"), QJsonArray{QStringLiteral("0x0215")});
        const Answer started = ask(backend, settings, scoped);
        QVERIFY2(started.ok, qPrintable(started.code + QLatin1Char(' ') + started.message));

        refused = ask(backend, settings, {{QStringLiteral("research_payload_opcodes"), QJsonArray{QStringLiteral("0x016f")}}});
        QCOMPARE(refused.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(refused.message, collectorChinese("candidate.round_finish_first"));
        QCOMPARE(ask(backend, QStringLiteral("GetCaptureSettings")).payload
                     .value(QStringLiteral("research_payload_opcodes")).toArray(),
                 QJsonArray{QStringLiteral("0x0215")});

        QVERIFY(ask(backend, settings, {{QStringLiteral("candidate_validation_enabled"), false},
                                        {QStringLiteral("candidate_round_id"), roundId}}).ok);
        refused = ask(backend, settings, scoped);
        QCOMPARE(refused.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(refused.message, collectorChinese("candidate.round_unavailable"));
    }

    // DT-10: RunMutationService.UpdateAchievementBaseline refuses a goal below 1 and a negative
    // baseline with ERR_BAD_REQUEST, its own sentences, and stores nothing. The mock clamped
    // them to 1 and 0 and saved.
    void aGoalBelowOneOrANegativeBaselineIsRefused()
    {
        mr::MockBackend backend;
        backend.setAchievement(2000, 1374);
        const QString effectiveAt = QStringLiteral("2026-10-01T08:00:00.000Z");
        const Answer noGoal = saveBaseline(backend, 0, 1374, effectiveAt);
        QCOMPARE(noGoal.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(noGoal.message, QString::fromUtf8("目标值必须大于等于 1。"));
        const Answer negative = saveBaseline(backend, 2000, -1, effectiveAt);
        QCOMPARE(negative.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(negative.message, QString::fromUtf8("已完成次数不能为负数。"));
        const QJsonObject stats = backend.dashboardStats({});
        QCOMPARE(stats.value(QStringLiteral("goal_count")).toInt(), 2000);
        QCOMPARE(stats.value(QStringLiteral("baseline_completed_count")).toInt(), 1374);
        QVERIFY(saveBaseline(backend, 1, 0, effectiveAt).ok);
    }

    // Wherever the mock imitates a Collector sentence it sends the catalogue key
    // beside the Chinese, exactly as the Collector does (contracts/collector-texts.md
    // §2.1), so screenshots in other languages show what a player would see.
    void collectorSentencesTravelWithTheirKeys()
    {
        mr::MockBackend backend;
        backend.setLiveMode(mr::MockBackend::LiveMode::None);
        backend.setMidstreamSuspected(true);
        backend.setUpdateAvailable(true);
        backend.setUpdateDownloadFixture(QStringLiteral("failed"));
        Answer status = ask(backend, QStringLiteral("GetStatus"));
        QVERIFY(status.ok);
        const QJsonObject capture = status.payload.value(QStringLiteral("capture")).toObject();
        QVERIFY(sameSentence(capture.value(QStringLiteral("hint")), capture.value(QStringLiteral("hint_ref"))));
        const QJsonArray warnings = status.payload.value(QStringLiteral("warnings")).toArray();
        const QJsonArray warningRefs = status.payload.value(QStringLiteral("warning_refs")).toArray();
        QCOMPARE(warningRefs.size(), warnings.size());
        QVERIFY(warningRefs.at(0).isNull()); // the mock's own line
        const QJsonObject download = status.payload.value(QStringLiteral("update")).toObject()
                                         .value(QStringLiteral("download")).toObject();
        QCOMPARE(download.value(QStringLiteral("state")).toString(), QStringLiteral("FAILED"));
        QVERIFY(sameSentence(download.value(QStringLiteral("message")), download.value(QStringLiteral("message_ref"))));

        backend.setNpcapMissing(true);
        status = ask(backend, QStringLiteral("GetStatus"));
        const QJsonObject npcap = status.payload.value(QStringLiteral("npcap")).toObject();
        QVERIFY(sameSentence(npcap.value(QStringLiteral("install_hint")), npcap.value(QStringLiteral("install_hint_ref"))));
        const QJsonArray npcapWarnings = status.payload.value(QStringLiteral("warnings")).toArray();
        QCOMPARE(npcapWarnings.size(), 2);
        QVERIFY(sameSentence(npcapWarnings.at(1), status.payload.value(QStringLiteral("warning_refs")).toArray().at(1)));
        const Answer adapters = ask(backend, QStringLiteral("ListCaptureAdapters"));
        QVERIFY(sameSentence(adapters.payload.value(QStringLiteral("install_hint")),
                             adapters.payload.value(QStringLiteral("install_hint_ref"))));
        backend.setNpcapMissing(false);

        for (const QString &fixture : {QStringLiteral("ready"), QStringLiteral("blocked")}) {
            backend.setCalibrationFixture(fixture);
            const QJsonObject calibration = ask(backend, QStringLiteral("GetStatus")).payload
                                                .value(QStringLiteral("capture")).toObject()
                                                .value(QStringLiteral("calibration")).toObject();
            const QJsonArray events = calibration.value(QStringLiteral("events")).toArray();
            QVERIFY(!events.isEmpty());
            for (const auto &event : events) {
                QVERIFY2(sameSentence(event.toObject().value(QStringLiteral("label")),
                                      event.toObject().value(QStringLiteral("label_ref"))),
                         qPrintable(event.toObject().value(QStringLiteral("label")).toString()));
            }
            const QJsonArray blockers = calibration.value(QStringLiteral("blockers")).toArray();
            const QJsonArray blockerRefs = calibration.value(QStringLiteral("blocker_refs")).toArray();
            QCOMPARE(blockerRefs.size(), blockers.size());
            for (qsizetype i = 0; i < blockers.size(); ++i)
                QVERIFY(sameSentence(blockers.at(i), blockerRefs.at(i)));
            if (fixture == QLatin1String("blocked"))
                QCOMPARE(blockers.size(), 1);
        }

        backend.setValidationFixture(QStringLiteral("RECORDING"));
        const Answer validation = ask(backend, QStringLiteral("GetCaptureValidationStatus"));
        QVERIFY(sameSentence(validation.payload.value(QStringLiteral("message")),
                             validation.payload.value(QStringLiteral("message_ref"))));

        // The Azure voice labels are catalogue sentences; the OpenAI names are names.
        const Answer speech = ask(backend, QStringLiteral("GetSpeechSettings"));
        const QJsonArray azure = speech.payload.value(QStringLiteral("azure_voices")).toArray();
        QVERIFY(!azure.isEmpty());
        for (const auto &voice : azure) {
            QVERIFY(sameSentence(voice.toObject().value(QStringLiteral("label")),
                                 voice.toObject().value(QStringLiteral("label_ref"))));
        }
        const QJsonArray openai = speech.payload.value(QStringLiteral("openai_voices")).toArray();
        for (const auto &voice : openai)
            QVERIFY(!voice.toObject().contains(QStringLiteral("label_ref")));

        // A refusal: message_ref beside the message, as $defs/ErrorPayload carries it.
        // The validation fixture stopped the formal capture: stopping it is refused.
        mr::BackendReply *reply = backend.request(QStringLiteral("StopCapture"), {});
        const QPointer<mr::BackendReply> guard(reply);
        QString message;
        QVariant ref;
        bool done = false;
        reply->whenDone(&backend, [&](bool ok, const QVariantMap &, const QString &code, const QString &text) {
            QVERIFY(!ok);
            QCOMPARE(code, QStringLiteral("ERR_CAPTURE_NOT_RUNNING"));
            message = text;
            ref = guard ? guard->errorRef() : QVariant();
            done = true;
        });
        QTRY_VERIFY(done);
        QVERIFY(sameSentence(message, QJsonObject::fromVariantMap(ref.toMap())));
        QCOMPARE(ref.toMap().value(QStringLiteral("key")).toString(), QStringLiteral("capture.stop.not_running"));
        // A refusal the mock wrote itself carries none.
        const Answer unknown = ask(backend, QStringLiteral("NoSuchMessage"));
        QVERIFY(!unknown.ok);
    }

    // OJ-6: a reply can be held back, so a test can let a later request
    // overtake an earlier one the way a slow Collector answer does.
    void aDelayedReplyCanArriveAfterALaterOne()
    {
        mr::MockBackend backend;
        backend.setReplyDelay(80, QStringLiteral("GetStatus"));
        QStringList order;
        backend.request(QStringLiteral("GetStatus"))->whenDone(&backend,
            [&order](bool, const QVariantMap &, const QString &, const QString &) {
                order.append(QStringLiteral("GetStatus"));
            });
        backend.request(QStringLiteral("GetVersion"))->whenDone(&backend,
            [&order](bool, const QVariantMap &, const QString &, const QString &) {
                order.append(QStringLiteral("GetVersion"));
            });
        QTRY_COMPARE(order.size(), 2);
        QCOMPARE(order, (QStringList{QStringLiteral("GetVersion"), QStringLiteral("GetStatus")}));

        // Without a delay replies keep their order.
        backend.setReplyDelay(0, QStringLiteral("GetStatus"));
        order.clear();
        backend.request(QStringLiteral("GetStatus"))->whenDone(&backend,
            [&order](bool, const QVariantMap &, const QString &, const QString &) {
                order.append(QStringLiteral("GetStatus"));
            });
        backend.request(QStringLiteral("GetVersion"))->whenDone(&backend,
            [&order](bool, const QVariantMap &, const QString &, const QString &) {
                order.append(QStringLiteral("GetVersion"));
            });
        QTRY_COMPARE(order.size(), 2);
        QCOMPARE(order, (QStringList{QStringLiteral("GetStatus"), QStringLiteral("GetVersion")}));
    }

    // J-4: the offline backend answers every message of the contract, or refuses it on
    // purpose - never as a type it does not know (ipc.unknown_message_type, what it answers to
    // a message it forgot, as the Collector does to one it does not have).
    // Event and Error are what the Collector sends; nobody requests them.
    void everyContractMessageIsAnsweredOrDeliberatelyRefused()
    {
        QFile schema(QStringLiteral(MR_SOURCE_DIR "/contracts/ipc-v1.schema.json"));
        QVERIFY(schema.open(QIODevice::ReadOnly));
        const QJsonArray types = QJsonDocument::fromJson(schema.readAll()).object()
                                     .value(QStringLiteral("$defs")).toObject()
                                     .value(QStringLiteral("MessageType")).toObject()
                                     .value(QStringLiteral("enum")).toArray();
        QVERIFY(types.size() > 50);
        const QSet<QString> notRequests{QStringLiteral("Event"), QStringLiteral("Error")};
        const QString forgotten = collectorChinese("ipc.unknown_message_type");
        QTemporaryDir data;
        QVERIFY(data.isValid());
        mr::MockBackend backend;
        backend.setDataDirectory(data.path());
        for (const auto &value : types) {
            const QString type = value.toString();
            const Answer answer = ask(backend, type);
            QVERIFY2(answer.done, qPrintable(type));
            if (notRequests.contains(type)) {
                QVERIFY2(!answer.ok, qPrintable(type));
                continue;
            }
            QVERIFY2(answer.message != forgotten,
                     qPrintable(type + QStringLiteral(": ") + answer.message));
        }
    }

    // J-4: CalibrationEvidenceHandlers / CaptureValidationController.GetTemplateObservation -
    // the offline backend has never completed a session or an observation, so it says
    // which of the Collector's reasons applies instead of refusing the message.
    void calibrationEvidenceSaysWhyNothingIsReady()
    {
        mr::MockBackend backend;
        const Answer none = ask(backend, QStringLiteral("GetCalibrationEvidence"));
        QVERIFY2(none.ok, qPrintable(none.message));
        QCOMPARE(none.payload.value(QStringLiteral("available")).toBool(), false);
        QCOMPARE(none.payload.value(QStringLiteral("kind")).toString(), QStringLiteral("CODE_VERIFICATION"));
        QVERIFY(none.payload.value(QStringLiteral("evidence_json")).isNull());
        QVERIFY(none.payload.value(QStringLiteral("issue_url")).isNull());
        QCOMPARE(none.payload.value(QStringLiteral("evidence_in_url")).toBool(), false);
        QCOMPARE(none.payload.value(QStringLiteral("reason")).toString(), QStringLiteral("NO_CURRENT_CANDIDATE"));
        const Answer badHash = ask(backend, QStringLiteral("GetCalibrationEvidence"),
                                   {{QStringLiteral("code_sha256"), QStringLiteral("XYZ")}});
        QCOMPARE(badHash.code, QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(badHash.message, collectorChinese("calibration.evidence_hash_invalid"));

        backend.setSharedCalibrationFixture(QStringLiteral("verifying"));
        const QJsonArray candidates = ask(backend, QStringLiteral("GetCaptureStatus")).payload
                                          .value(QStringLiteral("calibration")).toObject()
                                          .value(QStringLiteral("shared")).toObject()
                                          .value(QStringLiteral("candidates")).toArray();
        QCOMPARE(candidates.size(), 1);
        // The one candidate is the one the summary would describe.
        QCOMPARE(ask(backend, QStringLiteral("GetCalibrationEvidence")).payload.value(QStringLiteral("reason")).toString(),
                 QStringLiteral("NO_COMPLETED_HEALTHY_SESSION"));
        QCOMPARE(ask(backend, QStringLiteral("GetCalibrationEvidence"),
                     {{QStringLiteral("code_sha256"), QString(64, QLatin1Char('0'))}})
                     .payload.value(QStringLiteral("reason")).toString(),
                 QStringLiteral("CANDIDATE_NOT_OBSERVED"));

        const Answer observation = ask(backend, QStringLiteral("GetTemplateObservation"));
        QVERIFY2(observation.ok, qPrintable(observation.message));
        QCOMPARE(observation.payload.value(QStringLiteral("available")).toBool(), false);
        QCOMPARE(observation.payload.value(QStringLiteral("kind")).toString(), QStringLiteral("TEMPLATE_OBSERVATION"));
        QCOMPARE(observation.payload.value(QStringLiteral("reason")).toString(), QStringLiteral("NO_OBSERVATION"));
        backend.setValidationFixture(QStringLiteral("RECORDING"));
        QCOMPARE(ask(backend, QStringLiteral("GetTemplateObservation")).payload.value(QStringLiteral("reason")).toString(),
                 QStringLiteral("OBSERVATION_ACTIVE"));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(MockBackend)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    // Keep the developer's real desktop.ini untouched.
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    MockBackendTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "MockBackendTests.moc"
