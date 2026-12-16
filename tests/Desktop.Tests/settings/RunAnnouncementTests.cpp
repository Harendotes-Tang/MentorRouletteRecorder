// The announcements AppController makes from the Collector's live events: every transition, terminal
// states from RunFinished only, the progress they carry, and replayed, out-of-order or earlier events.
// TtsService itself is TtsServiceTests.cpp, the match line MatchAnnouncementTests.cpp. Nothing here
// makes a sound: every announcement goes to Qt's silent mock speech engine (SilentSpeechSupport.h).

#include "DesktopTestRunner.h"
#include "LiveEventFixture.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "CalibrationController.h"
#include "MockBackend.h"
#include "RecoveryController.h"
#include "TtsService.h"

#include <QDateTime>
#include <QGuiApplication>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <QUuid>

namespace {

QVariantMap stateChangedEvent(const QString &state, const QVariantMap &run)
{
    QVariantMap event = liveEvent(QStringLiteral("StateChanged"),
                                  QStringLiteral("run_state_changed"));
    event.insert(QStringLiteral("state"), state);
    event.insert(QStringLiteral("match_from_queue"), false);
    event.insert(QStringLiteral("run"), run);
    return event;
}

} // namespace

namespace {
class RunAnnouncementTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void mockBackend_emitsLiveEventsForEveryTransition();
    void appController_announcesEveryLiveTransition();
    void appController_onlyAnnouncesExplicitServerMatches_data();
    void appController_onlyAnnouncesExplicitServerMatches();
    void appController_speaksAgainWhenTheSameMatchIsOfferedAgain();
    void appController_routesEveryContractEventKind();
    void announcementKind_mapsEveryRunState_data();
    void announcementKind_mapsEveryRunState();
    void appController_announcesTerminalStatesFromRunFinishedOnly_data();
    void appController_announcesTerminalStatesFromRunFinishedOnly();
    void appController_finishedLineCarriesTheRefreshedProgress();
    void appController_synchronousCompletionStatisticsKeepPromptBeforeSpeech_data();
    void appController_synchronousCompletionStatisticsKeepPromptBeforeSpeech();
    void appController_lateCompletionStatisticsAfterDisconnectSpeakNoNumbers();
    void appController_speaksTheCollectorsAchievementProgress();
    void appController_ignoresReplayedAndOutOfOrderEvents();
    void appController_speaksTheDutyCarriedByTheStateEvent();
    void appController_ignoresTheSameEventsReplayedAfterAReconnect();
    void appController_acceptsARestartedCollectorsLowSequences();
    void appController_keepsTheDashboardAndDropsTheNumbersWhenItCannotBeRead();
    void appController_speaksNoNumbersWhenTheDashboardWasNeverRead();
    void appController_staysSilentAboutTransitionsFromBeforeItStarted();
    void appController_aClearedRunIsAnnouncedAsCompletedAndNoResultIsAsked();
};
} // namespace

void RunAnnouncementTests::mockBackend_emitsLiveEventsForEveryTransition()
{
    mr::MockBackend backend;
    QSignalSpy spy(&backend, &mr::IBackend::liveEvent);

    backend.simulateRunTransitions(QStringLiteral("COMPLETED"));
    // Three transitions plus the RunFinished the bus always publishes with a
    // terminal state - StateChanged can skip that state entirely when the next
    // duty pops immediately, so RunFinished is the one that always arrives.
    QCOMPARE(spy.count(), 4);
    QCOMPARE(spy.at(0).at(0).toMap().value(QStringLiteral("state")).toString(),
             QStringLiteral("MENTOR_MATCHED"));
    QCOMPARE(spy.at(1).at(0).toMap().value(QStringLiteral("state")).toString(),
             QStringLiteral("ENTERED_DUTY"));
    QCOMPARE(spy.at(2).at(0).toMap().value(QStringLiteral("state")).toString(),
             QStringLiteral("COMPLETED"));
    QCOMPARE(spy.at(0).at(0).toMap().value(QStringLiteral("event_type")).toString(),
             QStringLiteral("StateChanged"));
    QCOMPARE(spy.at(3).at(0).toMap().value(QStringLiteral("event_type")).toString(),
             QStringLiteral("RunFinished"));
    QCOMPARE(spy.at(3).at(0).toMap().value(QStringLiteral("state")).toString(),
             QStringLiteral("COMPLETED"));

    // Every event is numbered the way $defs/LiveEvent.sequence is: strictly
    // increasing, because the shell drops anything it has already adopted.
    for (int i = 1; i < spy.count(); ++i) {
        QVERIFY(spy.at(i).at(0).toMap().value(QStringLiteral("sequence")).toLongLong()
                > spy.at(i - 1).at(0).toMap().value(QStringLiteral("sequence")).toLongLong());
    }

    // Switching the simulated live mode is itself a transition. The finished run left the
    // machine idle, as the Collector's does, so the next switch enters another run.
    spy.clear();
    backend.setLiveMode(mr::MockBackend::LiveMode::Entered);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toMap().value(QStringLiteral("state")).toString(),
             QStringLiteral("ENTERED_DUTY"));
}

void RunAnnouncementTests::appController_announcesEveryLiveTransition()
{
    mr::AppSettings settings;
    settings.setTtsEnabled(true);

    mr::MockBackend backend;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QVERIFY(controller.tts() != nullptr);

    QSignalSpy spy(controller.tts(), &mr::TtsService::spoke);
    // The mock stamps its live events with the time they are emitted (review
    // DT2-X4), so they pass the controller's own start-of-session cutoff.
    backend.simulateRunTransitions(QStringLiteral("COMPLETED"));

    // 匹配 and 进本 are spoken straight from StateChanged; the terminal line
    // waits for the dashboard reply chained onto RunFinished.
    QCOMPARE(spy.count(), 2);
    QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("matched"));
    QCOMPARE(spy.at(1).at(0).toString(), QStringLiteral("entered"));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 3, 3000);
    QCOMPARE(spy.at(2).at(0).toString(), QStringLiteral("completed"));

    // Every abnormal terminal state maps onto the same 异常结束 template, and
    // the same run cannot be announced twice for the same state.
    spy.clear();
    backend.emitRunFinished(QStringLiteral("DISCONNECTED"));
    backend.emitRunFinished(QStringLiteral("DISCONNECTED"));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 3000);
    QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("aborted"));

    backend.emitRunFinished(QStringLiteral("INTERRUPTED"));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 2, 3000);
    QCOMPARE(spy.at(1).at(0).toString(), QStringLiteral("aborted"));

    // A terminal state on StateChanged alone stays silent: RunFinished is the
    // event that always arrives, and announcing from both would say it twice.
    spy.clear();
    backend.emitStateChanged(QStringLiteral("LEFT_OR_ABANDONED"));
    QTest::qWait(50);
    QCOMPARE(spy.count(), 0);
}

void RunAnnouncementTests::appController_speaksAgainWhenTheSameMatchIsOfferedAgain()
{
    // Reported from a real evening: the match popped and was announced, somebody withdrew, the
    // finder re-formed the party, and the second popup was silent. The Collector now sends a
    // second MENTOR_MATCHED for the same run with a higher match_offer; the duplicate guard,
    // which exists for replays after a reconnect, must not mistake it for one.
    mr::AppSettings settings;
    settings.setTtsEnabled(true);
    EventOnlyBackend backend;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);
    const auto run = freshRun(QStringLiteral("offered-again"));
    auto first = stateChangedEvent(QStringLiteral("MENTOR_MATCHED"), run);
    first.insert(QStringLiteral("match_from_queue"), false);
    first.insert(QStringLiteral("match_offer"), 1);
    backend.emitEvent(first);
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);

    // A replay of the same offer stays silent.
    backend.emitEvent(first);
    QTest::qWait(50);
    QCOMPARE(spoke.count(), 1);

    // A new event of its own (its own event id), as the Collector sends it.
    auto second = stateChangedEvent(QStringLiteral("MENTOR_MATCHED"), run);
    second.insert(QStringLiteral("match_from_queue"), false);
    second.insert(QStringLiteral("match_offer"), 2);
    backend.emitEvent(second);
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 2, 3000);
    QCOMPARE(spoke.last().at(0).toString(), QStringLiteral("matched"));
}

void RunAnnouncementTests::appController_onlyAnnouncesExplicitServerMatches_data()
{
    QTest::addColumn<QVariant>("matchFromQueue");
    QTest::addColumn<QString>("calibrationState");
    QTest::addColumn<bool>("announceMatch");
    QTest::newRow("queue after restart") << QVariant(true) << "IDLE" << false;
    QTest::newRow("queue while observing") << QVariant(true) << "OBSERVING" << false;
    QTest::newRow("queue while upgrade is ready") << QVariant(true) << "READY" << false;
    QTest::newRow("queue while upgrade is done") << QVariant(true) << "DONE" << false;
    QTest::newRow("old event without source") << QVariant() << "IDLE" << false;
    QTest::newRow("malformed source") << QVariant(QStringLiteral("false")) << "IDLE" << false;
    QTest::newRow("server match with stale provisional status") << QVariant(false) << "OBSERVING" << true;
    QTest::newRow("server match after restart") << QVariant(false) << "IDLE" << true;
}

void RunAnnouncementTests::appController_onlyAnnouncesExplicitServerMatches()
{
    QFETCH(QVariant, matchFromQueue);
    QFETCH(QString, calibrationState);
    QFETCH(bool, announceMatch);
    mr::AppSettings settings;
    settings.setTtsEnabled(true);
    EventOnlyBackend backend;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    controller.calibration()->refreshFromCaptureStatus({
        {QStringLiteral("calibration"), QVariantMap{
            {QStringLiteral("state"), calibrationState},
            {QStringLiteral("local_profile_id"), QStringLiteral("cn.local")}}}});
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);
    const auto run = freshRun(QStringLiteral("match-source"));
    auto matched = stateChangedEvent(QStringLiteral("MENTOR_MATCHED"), run);
    if (matchFromQueue.isValid())
        matched.insert(QStringLiteral("match_from_queue"), matchFromQueue);
    else
        matched.remove(QStringLiteral("match_from_queue"));
    backend.emitEvent(matched);
    // Waited for where it is said; the short pause stays for the rows where nothing may be
    // (review R5 L7).
    if (announceMatch)
        QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);
    QTest::qWait(50);
    QCOMPARE(spoke.count(), announceMatch ? 1 : 0);
    if (announceMatch)
        QCOMPARE(spoke.first().at(0).toString(), QStringLiteral("matched"));

    // Replayed queue events remain silent; the real entry must still be announced.
    backend.emitEvent(matched);
    backend.emitEvent(stateChangedEvent(QStringLiteral("ENTERED_DUTY"), run));
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), announceMatch ? 2 : 1, 3000);
    QCOMPARE(spoke.last().at(0).toString(), QStringLiteral("entered"));
}

void RunAnnouncementTests::appController_routesEveryContractEventKind()
{
    mr::AppSettings settings;
    settings.setTtsEnabled(true);

    EventOnlyBackend backend;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);

    // run_state_changed: re-reads the current run and announces the transition.
    backend.resetCounts();
    QVariantMap state = liveEvent(QStringLiteral("StateChanged"),
                                  QStringLiteral("run_state_changed"));
    state.insert(QStringLiteral("state"), QStringLiteral("ENTERED_DUTY"));
    backend.emitEvent(state);
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);
    QCOMPARE(spoke.at(0).at(0).toString(), QStringLiteral("entered"));
    QVERIFY(backend.countOf(QStringLiteral("GetCurrentRun")) >= 1);
    QVERIFY(backend.countOf(QStringLiteral("GetDashboardStats")) >= 1);

    // stats_invalidated: statistics only, never a TTS announcement.
    backend.resetCounts();
    backend.emitEvent(liveEvent(QStringLiteral("DiagnosticsMessage"),
                                QStringLiteral("stats_invalidated")));
    QVERIFY(backend.countOf(QStringLiteral("GetDashboardStats")) >= 1);
    QVERIFY(backend.countOf(QStringLiteral("GetDungeonStats")) >= 1);
    QVERIFY(backend.countOf(QStringLiteral("GetJobStats")) >= 1);
    QCOMPARE(spoke.count(), 1);

    // collector_status: the capture status object rides along and is adopted
    // before the follow-up GetStatus lands.
    backend.resetCounts();
    QVariantMap status = liveEvent(QStringLiteral("CaptureStatusChanged"),
                                   QStringLiteral("collector_status"));
    QVariantMap capture;
    capture.insert(QStringLiteral("state"), QStringLiteral("RUNNING"));
    capture.insert(QStringLiteral("npcap_installed"), true);
    capture.insert(QStringLiteral("ffxiv_running"), true);
    status.insert(QStringLiteral("capture"), capture);
    backend.emitEvent(status);
    QCOMPARE(controller.capturing(), true);
    QCOMPARE(controller.npcapInstalled(), true);
    QVERIFY(backend.countOf(QStringLiteral("GetStatus")) >= 1);

    // run_created: the history list is reloaded, statistics are not re-queried
    // by this kind (stats_invalidated follows it on the wire).
    backend.resetCounts();
    backend.emitEvent(liveEvent(QStringLiteral("RunStarted"),
                                QStringLiteral("run_created")));
    QVERIFY(backend.countOf(QStringLiteral("QueryRuns")) >= 1);
}

void RunAnnouncementTests::announcementKind_mapsEveryRunState_data()
{
    QTest::addColumn<QString>("state");
    QTest::addColumn<QString>("kind");

    QTest::newRow("matched") << "MENTOR_MATCHED" << "matched";
    QTest::newRow("entered") << "ENTERED_DUTY" << "entered";
    QTest::newRow("completed") << "COMPLETED" << "completed";
    // The duty was left without the clear being observed, so the line asks
    // instead of claiming a 通关. Such a run does not count toward the goal
    // until the user confirms it.
    QTest::newRow("unknown-final") << "UNKNOWN_FINAL_STATE" << "finished";
    QTest::newRow("left") << "LEFT_OR_ABANDONED" << "aborted";
    QTest::newRow("disconnected") << "DISCONNECTED" << "aborted";
    QTest::newRow("interrupted") << "INTERRUPTED" << "aborted";
    QTest::newRow("interrupted-pending") << "INTERRUPTED_PENDING_REVIEW" << "aborted";
    // Declining a duty pop is ordinary play, not an abnormal end.
    QTest::newRow("cancelled") << "CANCELLED_BEFORE_ENTRY" << "";
    QTest::newRow("idle") << "IDLE" << "";
    QTest::newRow("empty") << "" << "";
}

void RunAnnouncementTests::announcementKind_mapsEveryRunState()
{
    QFETCH(QString, state);
    QFETCH(QString, kind);
    QCOMPARE(mr::AppController::announcementKind(state), kind);
}

void RunAnnouncementTests::appController_announcesTerminalStatesFromRunFinishedOnly_data()
{
    QTest::addColumn<QString>("state");
    QTest::addColumn<QString>("kind");

    QTest::newRow("completed") << "COMPLETED" << "completed";
    QTest::newRow("unknown-final") << "UNKNOWN_FINAL_STATE" << "finished";
    QTest::newRow("left") << "LEFT_OR_ABANDONED" << "aborted";
    QTest::newRow("disconnected") << "DISCONNECTED" << "aborted";
    QTest::newRow("interrupted") << "INTERRUPTED" << "aborted";
    QTest::newRow("interrupted-pending") << "INTERRUPTED_PENDING_REVIEW" << "aborted";
    QTest::newRow("cancelled") << "CANCELLED_BEFORE_ENTRY" << "";
}

void RunAnnouncementTests::appController_announcesTerminalStatesFromRunFinishedOnly()
{
    QFETCH(QString, state);
    QFETCH(QString, kind);

    mr::AppSettings settings;
    settings.setTtsEnabled(true);
    settings.setConfirmPrompt(false);

    EventOnlyBackend backend;
    backend.setDashboard(10, 1400, 2000);
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);

    // 1. The same terminal state on StateChanged says nothing at all.
    backend.emitEvent(stateChangedEvent(state, freshRun(QStringLiteral("run-state"))));
    QTest::qWait(50);
    QCOMPARE(spoke.count(), 0);

    // 2. RunFinished is the event that speaks - or, for a declined pop, that
    //    deliberately stays silent.
    backend.emitEvent(runFinishedEvent(state, freshRun(QStringLiteral("run-finished"))));
    if (kind.isEmpty()) {
        QTest::qWait(80);
        QCOMPARE(spoke.count(), 0);
        return;
    }
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);
    QCOMPARE(spoke.at(0).at(0).toString(), kind);

    // 3. The very same run finishing again - the shape of a bus replay after a
    //    reconnect - is not announced a second time.
    backend.emitEvent(runFinishedEvent(state, freshRun(QStringLiteral("run-finished"))));
    QTest::qWait(80);
    QCOMPARE(spoke.count(), 1);
}

void RunAnnouncementTests::appController_finishedLineCarriesTheRefreshedProgress()
{
    // {progress} has to come from the dashboard refreshed after this run.
    // Reading the snapshot the shell already holds speaks the count from
    // *before* the run, always one behind.
    mr::AppSettings settings;
    settings.setTtsEnabled(true);
    settings.setConfirmPrompt(false);
    settings.setTemplateFinished(
        QString::fromUtf8("导随结束，请确认是否通关，已确认 {progress} 次"));

    EventOnlyBackend backend;
    backend.setDashboard(45, 1400, 2000);
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);

    // The Collector counted the run before it published RunFinished.
    backend.setDashboard(46, 1400, 2000);
    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                       freshRun(QStringLiteral("run-progress"), true)));

    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);
    QCOMPARE(spoke.at(0).at(0).toString(), QStringLiteral("finished"));
    QCOMPARE(spoke.at(0).at(1).toString(),
             QString::fromUtf8("导随结束，请确认是否通关，已确认 1446 次"));
}

void RunAnnouncementTests::appController_synchronousCompletionStatisticsKeepPromptBeforeSpeech_data()
{
    QTest::addColumn<bool>("statisticsOk");
    QTest::newRow("statistics-ready") << true;
    QTest::newRow("statistics-refused") << false;
}

void RunAnnouncementTests::appController_synchronousCompletionStatisticsKeepPromptBeforeSpeech()
{
    QFETCH(bool, statisticsOk);
    mr::AppSettings settings;
    const bool savedTts = settings.ttsEnabled();
    const bool savedConfirm = settings.confirmPrompt();
    const auto restore = qScopeGuard([&] {
        settings.setTtsEnabled(savedTts);
        settings.setConfirmPrompt(savedConfirm);
    });
    settings.setTtsEnabled(true);
    settings.setConfirmPrompt(true);
    EventOnlyBackend backend;
    backend.setDashboard(12, 1400, 2000);
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QTRY_VERIFY_WITH_TIMEOUT(controller.recovery()->identityVerified(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(controller.achievementSettingsLoaded(), 3000);
    backend.synchronousDashboard = true;
    backend.failDashboard = !statisticsOk;
    QStringList order;
    connect(&controller, &mr::AppController::resultConfirmationRequested, &controller,
            [&order] { order << QStringLiteral("prompt"); });
    connect(controller.tts(), &mr::TtsService::spoke, &controller,
            [&order] { order << QStringLiteral("speech"); });
    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                      freshRun(QUuid::createUuid().toString(QUuid::WithoutBraces), true)));
    QTRY_COMPARE_WITH_TIMEOUT(order.size(), 2, 3000);
    QCOMPARE(order, QStringList({QStringLiteral("prompt"), QStringLiteral("speech")}));
}

void RunAnnouncementTests::appController_lateCompletionStatisticsAfterDisconnectSpeakNoNumbers()
{
    mr::AppSettings settings;
    const bool savedTts = settings.ttsEnabled();
    const bool savedConfirm = settings.confirmPrompt();
    const auto restore = qScopeGuard([&] {
        settings.setTtsEnabled(savedTts);
        settings.setConfirmPrompt(savedConfirm);
    });
    settings.setTtsEnabled(true);
    settings.setConfirmPrompt(false);
    EventOnlyBackend backend;
    backend.setDashboard(12, 1400, 2000);
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QTRY_VERIFY_WITH_TIMEOUT(controller.recovery()->identityVerified(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(controller.achievementSettingsLoaded(), 3000);
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);
    backend.holdDashboard = true;
    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                      freshRun(QUuid::createUuid().toString(QUuid::WithoutBraces), true)));
    // The view refresh and the run's own regional progress are separate reads.
    QCOMPARE(backend.heldDashboardReplies.size(), 2);
    backend.setConnected(false);
    while (!backend.heldDashboardReplies.isEmpty()) {
        backend.heldDashboardReplies.takeFirst()->succeed({{QStringLiteral("achievement_progress"), 1413}});
        QCoreApplication::processEvents();
    }
    // The event the Collector replays on reconnect is already seen, so the late answer is the
    // only chance to say the run ended: the line is spoken once, but no number read on the lost
    // connection is spoken (audit 2026-12-02, I1-4), nor the snapshot read before the run
    // (12 + 1400 = 1412), which does not count the run just announced (audit 2026-12-06, I1-1).
    QCOMPARE(spoke.count(), 1);
    QCOMPARE(spoke.at(0).at(0).toString(), QStringLiteral("finished"));
    const QString line = spoke.at(0).at(1).toString();
    QVERIFY2(!line.contains(QStringLiteral("1412")), qPrintable(line));
    QCOMPARE(line, QString::fromUtf8("导随结束，请确认是否通关"));
}

/// 审查 OK-1：{progress} / {remaining} 是采集服务的 achievement_progress /
/// remaining。一次不计入目标的通关（向导里取消了「计入进度」）在 completed_count
/// 里，却不在进度里；按「基数 + completed_count」去算会多报。
void RunAnnouncementTests::appController_speaksTheCollectorsAchievementProgress()
{
    mr::AppSettings settings;
    settings.setTtsEnabled(true);
    settings.setConfirmPrompt(false);
    // The settings store outlives this test; later tests read the template
    // the earlier ones left behind.
    const QString previousTemplate = settings.templateFinished();
    const auto restoreTemplate = qScopeGuard([&settings, previousTemplate] {
        settings.setTemplateFinished(previousTemplate);
    });
    settings.setTemplateFinished(
        QString::fromUtf8("导随结束，请确认是否通关，已确认 {progress} 次，还差 {remaining} 次"));

    EventOnlyBackend backend;
    backend.setDashboard(46, 1400, 2000, 0, 1445);
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);

    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                       freshRun(QStringLiteral("run-uncounted"), true)));
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);
    QCOMPARE(spoke.at(0).at(1).toString(),
             QString::fromUtf8("导随结束，请确认是否通关，已确认 1445 次，还差 555 次"));
}

void RunAnnouncementTests::appController_ignoresReplayedAndOutOfOrderEvents()
{
    // On every (re)connect the bus replays up to 64 recent events without
    // marking them as replays. Acting on them again re-announces finished runs
    // and fires a burst of refreshes.
    mr::AppSettings settings;
    settings.setTtsEnabled(true);
    settings.setConfirmPrompt(false);

    EventOnlyBackend backend;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);

    QVariantMap matched = stateChangedEvent(QStringLiteral("MENTOR_MATCHED"),
                                            freshRun(QStringLiteral("run-seq")));
    backend.emitEvent(matched);
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);

    backend.resetCounts();
    // The identical event again, and one from before it: both are already
    // accounted for, so neither speaks nor starts a refresh.
    backend.emitEvent(matched);
    QVariantMap older = matched;
    older.insert(QStringLiteral("sequence"),
                 matched.value(QStringLiteral("sequence")).toLongLong() - 1);
    older.insert(QStringLiteral("state"), QStringLiteral("ENTERED_DUTY"));
    backend.emitEvent(older);
    QTest::qWait(80);
    QCOMPARE(spoke.count(), 1);
    QCOMPARE(backend.countOf(QStringLiteral("GetCurrentRun")), 0);
    QCOMPARE(backend.countOf(QStringLiteral("GetDashboardStats")), 0);

    // A newer sequence is adopted normally.
    backend.emitEvent(stateChangedEvent(QStringLiteral("ENTERED_DUTY"),
                                        freshRun(QStringLiteral("run-seq"))));
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 2, 3000);
    QCOMPARE(spoke.at(1).at(0).toString(), QStringLiteral("entered"));
}

/// 「进入 {duty}」 is spoken the instant the transition arrives, and the
/// current-run card is fetched asynchronously - so at that moment it still
/// holds the MENTOR_MATCHED snapshot, whose duty_name is empty. The name has to
/// come off the run the event itself carries, or every single 进本 line says
/// 「进入 未知副本」.
void RunAnnouncementTests::appController_speaksTheDutyCarriedByTheStateEvent()
{
    mr::AppSettings settings;
    settings.setTtsEnabled(true);

    // This backend answers GetCurrentRun with nothing at all, so anything the
    // line says about the duty can only have come from the event.
    EventOnlyBackend backend;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);

    backend.emitEvent(stateChangedEvent(QStringLiteral("ENTERED_DUTY"),
                                        freshRun(QStringLiteral("run-duty"))));
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);
    QCOMPARE(spoke.at(0).at(0).toString(), QStringLiteral("entered"));
    QCOMPARE(spoke.at(0).at(1).toString(), QString::fromUtf8("进入 天狼星灯塔"));

    // With no run on the event there is nothing to name, and the line says so
    // rather than inventing one.
    QVariantMap bare = liveEvent(QStringLiteral("StateChanged"),
                                 QStringLiteral("run_state_changed"));
    bare.insert(QStringLiteral("state"), QStringLiteral("MENTOR_MATCHED"));
    bare.insert(QStringLiteral("match_from_queue"), false);
    backend.emitEvent(bare);
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 2, 3000);
    QCOMPARE(spoke.at(1).at(0).toString(), QStringLiteral("matched"));
}

/// The bus replays up to 64 recent events to every new subscriber. Resetting
/// the sequence watermark on disconnect makes a reconnect to the *same*
/// Collector re-process all of them: the same runs announced again and a burst
/// of a hundred-odd IPC requests. event_id is what tells a replay from a
/// genuinely new event.
void RunAnnouncementTests::appController_ignoresTheSameEventsReplayedAfterAReconnect()
{
    mr::AppSettings settings;
    settings.setTtsEnabled(true);
    settings.setConfirmPrompt(false);

    EventOnlyBackend backend;
    backend.setDashboard(45, 1400, 2000);
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);

    const QVariantMap matched = stateChangedEvent(QStringLiteral("MENTOR_MATCHED"),
                                                  freshRun(QStringLiteral("run-replay")));
    const QVariantMap finished = runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                                  freshRun(QStringLiteral("run-replay"), true));
    backend.emitEvent(matched);
    backend.emitEvent(finished);
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 2, 3000);

    // The pipe drops and comes back. The reconnect refresh is expected; what
    // must not happen is the replay being acted on a second time.
    backend.setConnected(false);
    backend.setConnected(true);
    QTest::qWait(120);
    backend.resetCounts();

    backend.emitEvent(matched);
    backend.emitEvent(finished);
    QTest::qWait(120);

    QCOMPARE(spoke.count(), 2);
    QCOMPARE(backend.countOf(QStringLiteral("GetCurrentRun")), 0);
    QCOMPARE(backend.countOf(QStringLiteral("GetDashboardStats")), 0);
    QCOMPARE(backend.countOf(QStringLiteral("QueryRuns")), 0);
}

/// A Collector that really restarted numbers its events from the beginning
/// again. Those are new events, not a replay, and the watermark must follow
/// them down instead of silencing the whole new session.
void RunAnnouncementTests::appController_acceptsARestartedCollectorsLowSequences()
{
    mr::AppSettings settings;
    settings.setTtsEnabled(true);
    settings.setConfirmPrompt(false);

    EventOnlyBackend backend;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);

    backend.emitEvent(stateChangedEvent(QStringLiteral("MENTOR_MATCHED"),
                                        freshRun(QStringLiteral("run-before"))));
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);

    backend.setConnected(false);
    backend.setConnected(true);
    QTest::qWait(120);

    // Sequence 1 again, with an event_id this process has never seen.
    QVariantMap restarted = stateChangedEvent(QStringLiteral("ENTERED_DUTY"),
                                              freshRun(QStringLiteral("run-after")));
    restarted.insert(QStringLiteral("sequence"), 1);
    backend.emitEvent(restarted);

    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 2, 3000);
    QCOMPARE(spoke.at(1).at(0).toString(), QStringLiteral("entered"));
}

/// A failed GetDashboardStats is not evidence that the numbers changed.
/// Blanking the snapshot empties every card and makes the achievement progress
/// read as "baseline + 0"; the previous answer is at worst this run behind.
void RunAnnouncementTests::appController_keepsTheDashboardAndDropsTheNumbersWhenItCannotBeRead()
{
    mr::AppSettings settings;
    settings.setTtsEnabled(true);
    settings.setConfirmPrompt(false);

    EventOnlyBackend backend;
    backend.setDashboard(45, 1400, 2000);
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);
    QTRY_VERIFY_WITH_TIMEOUT(!controller.dashboard().isEmpty(), 3000);

    backend.failDashboard = true;
    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                       freshRun(QStringLiteral("run-stale"), true)));
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);

    // The cards still hold the last answer...
    QVERIFY(!controller.dashboard().isEmpty());
    QCOMPARE(controller.dashboard().value(QStringLiteral("completed_count")).toInt(), 45);
    // ...and the line speaks it rather than "baseline + 0".
    QCOMPARE(spoke.at(0).at(1).toString(),
             QString::fromUtf8("导随结束，请确认是否通关，已确认 1445 次"));
}

/// When the dashboard has never been read at all there is no number to speak,
/// so the terminal line drops the count instead of announcing a wrong one.
void RunAnnouncementTests::appController_speaksNoNumbersWhenTheDashboardWasNeverRead()
{
    mr::AppSettings settings;
    settings.setTtsEnabled(true);
    settings.setConfirmPrompt(false);

    EventOnlyBackend backend;
    backend.failDashboard = true;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);

    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                       freshRun(QStringLiteral("run-blind"), true)));
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);
    QCOMPARE(spoke.at(0).at(0).toString(), QStringLiteral("finished"));
    QCOMPARE(spoke.at(0).at(1).toString(),
             QString::fromUtf8("导随结束，请确认是否通关"));
    QVERIFY(controller.dashboard().isEmpty());
}

/// The Collector replays its recent events to every client that connects. A
/// Desktop opened after a match was announced - by an earlier window, or
/// before the player closed and reopened this one - must not say 「匹配成功」
/// or 「进入 X」 again for it (review OH-1).
void RunAnnouncementTests::appController_staysSilentAboutTransitionsFromBeforeItStarted()
{
    mr::AppSettings settings;
    settings.setTtsEnabled(true);
    EventOnlyBackend backend;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);

    const QVariantMap run = freshRun(QStringLiteral("replayed"));
    QVariantMap matched = stateChangedEvent(QStringLiteral("MENTOR_MATCHED"), run);
    matched.insert(QStringLiteral("emitted_at_utc"),
                   QDateTime::currentDateTimeUtc().addSecs(-40).toString(Qt::ISODateWithMs));
    QVariantMap entered = stateChangedEvent(QStringLiteral("ENTERED_DUTY"), run);
    entered.insert(QStringLiteral("emitted_at_utc"),
                   QDateTime::currentDateTimeUtc().addSecs(-30).toString(Qt::ISODateWithMs));
    backend.resetCounts();
    backend.emitEvent(matched);
    backend.emitEvent(entered);
    QTest::qWait(80);
    QCOMPARE(spoke.count(), 0);
    // Silent, not ignored: the current-run card still follows them.
    QVERIFY(backend.countOf(QStringLiteral("GetCurrentRun")) >= 1);

    // What happens from now on is spoken as before.
    backend.emitEvent(stateChangedEvent(QStringLiteral("ENTERED_DUTY"),
                                        freshRun(QStringLiteral("live"))));
    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);
    QCOMPARE(spoke.at(0).at(0).toString(), QStringLiteral("entered"));
}

/// A CN duty cleared in the duty reaches the Desktop as an ordinary run_finished
/// COMPLETED, not pending review (docs/protocol-profile-format.md §12). It is
/// announced with the 通关 line, the 心得 prompt follows when it is on, and the
/// result question - which is on here - is not asked.
void RunAnnouncementTests::appController_aClearedRunIsAnnouncedAsCompletedAndNoResultIsAsked()
{
    mr::AppSettings settings;
    const bool savedReflectPrompt = settings.reflectPrompt();
    const QString savedCompleted = settings.templateCompleted();
    const auto restore = qScopeGuard([&] {
        settings.setReflectPrompt(savedReflectPrompt);
        settings.setTemplateCompleted(savedCompleted);
    });
    settings.setTtsEnabled(true);
    settings.setConfirmPrompt(true);
    settings.setReflectPrompt(true);
    settings.setTemplateCompleted(QString::fromUtf8("{duty} 通关"));

    EventOnlyBackend backend;
    backend.setDashboard(11, 1400, 2000);
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(controller.tts());
    QSignalSpy spoke(controller.tts(), &mr::TtsService::spoke);
    QSignalSpy asked(&controller, &mr::AppController::resultConfirmationRequested);
    QSignalSpy prompted(&controller, &mr::AppController::reflectionPromptRequested);
    // Automatic questions and note prompts wait for the database identity the
    // start-up GetStatus verifies; let that answer land first, as it does live.
    QTRY_VERIFY_WITH_TIMEOUT(controller.recovery()->identityVerified(), 3000);

    const QVariantMap cleared = freshRun(QStringLiteral("run-cleared"));
    QCOMPARE(cleared.value(QStringLiteral("pending_review")).toBool(), false);
    backend.emitEvent(runFinishedEvent(QStringLiteral("COMPLETED"), cleared));

    QTRY_COMPARE_WITH_TIMEOUT(spoke.count(), 1, 3000);
    QCOMPARE(spoke.at(0).at(0).toString(), QStringLiteral("completed"));
    QCOMPARE(spoke.at(0).at(1).toString(), QString::fromUtf8("天狼星灯塔 通关"));
    QTRY_COMPARE_WITH_TIMEOUT(prompted.count(), 1, 3000);
    QCOMPARE(prompted.at(0).at(0).toMap().value(QStringLiteral("run_id")).toString(),
             QStringLiteral("run-cleared"));
    QTest::qWait(80);
    QCOMPARE(asked.count(), 0);
}

MR_DESKTOP_TEST_SUITE(RunAnnouncement)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    // Keep the developer's real desktop.ini untouched.
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    RunAnnouncementTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "RunAnnouncementTests.moc"
