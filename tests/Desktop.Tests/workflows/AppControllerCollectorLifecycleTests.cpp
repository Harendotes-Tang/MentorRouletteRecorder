// AppController and the Collector it supervises or reuses: no process authority without a supervisor,
// a reused or refused Collector never relaunched on every failed connect, a vacated lease taken at
// once, heartbeats, and the capture status across live events, failed reads, a lost pipe and a game
// switch. The other AppController suites in this folder are named AppController*.

#include "DesktopTestRunner.h"
#include "LiveEventFixture.h"
#include "CollectorStubTestSupport.h"
#include "ScopedEnvironmentVariable.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "CollectorProcess.h"

#include <QDateTime>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <memory>

namespace {
using mrtest::alreadyRunningProgram;
using mrtest::launchesIn;
using mrtest::writeServePid;
using mrtest::ageServePid;
} // namespace

namespace {
class AppControllerCollectorLifecycleTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void appControllerWithoutSupervisorHasNoProcessAuthority()
    {
        mr::AppSettings settings;
        EventOnlyBackend backend;
        backend.setConnected(false);
        mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
        QVERIFY(!controller.collectorForTest());
        QVERIFY(controller.findChildren<mr::CollectorProcess *>().isEmpty());
        for (int attempt = 0; attempt < 6; ++attempt)
            backend.reportConnectFailure();
        QVERIFY(!controller.collectorForTest());
        QCOMPARE(controller.collectorState(), QStringLiteral("missing"));
    }

    void injectedSupervisorIsBorrowedAndMayDisappear()
    {
        mr::AppSettings settings;
        EventOnlyBackend backend;
        auto supervisor = std::make_unique<mr::CollectorProcess>();
        mr::AppController controller(&backend, &settings, nullptr, supervisor.get(), kSilentSpeech);
        QCOMPARE(controller.collectorForTest(), supervisor.get());
        QVERIFY(!supervisor->parent());
        supervisor.reset();
        QVERIFY(!controller.collectorForTest());
        backend.setConnected(false);
        backend.reportConnectFailure();
        QCOMPARE(controller.collectorState(), QStringLiteral("missing"));
    }
    void appController_namesAReusedBackgroundServiceInPlainWords();
    void appController_keepsANewerCaptureAnswerOverAnOlderStatusEvent();
    void appController_keepsTheCaptureWhenOneStatusReadFailsOnALivePipe();
    void appController_reportsAChosenGameThatExitedDuringTheSwitch_data();
    void appController_reportsAChosenGameThatExitedDuringTheSwitch();
    void appController_neverRelaunchesAReusedCollectorOnEveryFailedConnect();
    void appController_takesAVacatedLeaseOnTheFirstFailedConnect();
    void appController_neverRelaunchesACollectorThatRefusedToStart();
    void appController_ignoresHeartbeats();
};
} // namespace

/// The title bar names the program's own background service the way every
/// other lifecycle line does: 「后台服务…」, never the component name
/// "Collector" or the word 实例 (review I1-3). Reached when the pipe is up but
/// this window's own child is not the one serving it.
void AppControllerCollectorLifecycleTests::appController_namesAReusedBackgroundServiceInPlainWords()
{
    mr::AppSettings settings;
    EventOnlyBackend backend;
    mr::CollectorProcess supervisor;
    mr::AppController controller(&backend, &settings, nullptr, &supervisor, kSilentSpeech);
    QCOMPARE(controller.collectorState(), QStringLiteral("reused"));
    const QString text = controller.collectorStatusText();
    QVERIFY2(text.startsWith(QString::fromUtf8("后台服务")), qPrintable(text));
    QVERIFY2(!text.contains(QLatin1String("Collector")), qPrintable(text));
    QVERIFY2(!text.contains(QString::fromUtf8("实例")), qPrintable(text));
}

/// A Collector that exited with ERR_ALREADY_RUNNING is not a fault: another
/// instance holds the per-user serve lease and is serving the pipe. Launching a
/// child on every failed reconnect only produces the same exit again, every 0.5
/// to 15 seconds, for as long as the program stays open, leaving a UI that says
/// 「复用已有实例」 while never connecting.
void AppControllerCollectorLifecycleTests::appController_neverRelaunchesAReusedCollectorOnEveryFailedConnect()
{
#ifndef Q_OS_WIN
    QSKIP("The stub needs a Windows batch file.");
#else
    QTemporaryDir stubDirectory;
    QTemporaryDir dataDirectory;
    QVERIFY(stubDirectory.isValid());
    QVERIFY(dataDirectory.isValid());

    const QString stub = alreadyRunningProgram(stubDirectory.path());
    QVERIFY(!stub.isEmpty());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR",
                                                            QFile::encodeName(dataDirectory.path()));
    // A serve.pid that names somebody else and was not written just now: the
    // only state in which four failed connects may take the lease at all.
    QVERIFY(writeServePid(dataDirectory.path(), 424242));
    QVERIFY(ageServePid(dataDirectory.path(), 60000));

    mr::AppSettings settings;
    EventOnlyBackend backend;
    backend.setConnected(false);
    mr::CollectorProcess supervisor(stub, nullptr);
    mr::AppController controller(&backend, &settings, nullptr, &supervisor, kSilentSpeech);
    auto *collector = controller.collectorForTest();
    QVERIFY(collector);
    // The takeover must never reach the real system tools, nor the stop event
    // the developer's own Collector is waiting on.
    collector->setStopEventNameForTest(
        QStringLiteral("Local\\mr-tts-test-%1.stop").arg(QCoreApplication::applicationPid()));
    collector->setTakeoverTimingsForTest(150, 80);
    int toolCalls = 0;
    collector->setToolRunnerForTest([&toolCalls](const QString &, const QStringList &) {
        ++toolCalls;
        // "no task matches": whatever serve.pid named is not a Collector.
        return mr::CollectorProcess::ToolResult{
            .exitCode=0, .output=QString::fromUtf8("信息: 没有运行的任务匹配指定标准。")};
    });
    QTRY_COMPARE_WITH_TIMEOUT(collector->stateToken(), QStringLiteral("reused"), 15000);

    // Three failed reconnects: nothing is launched, nothing is listed, nothing
    // is taken over.
    for (int attempt = 0; attempt < 3; ++attempt)
        backend.reportConnectFailure();
    QTest::qWait(250);
    QCOMPARE(collector->stateToken(), QStringLiteral("reused"));
    QVERIFY(!collector->isRunning());
    QCOMPARE(toolCalls, 0);
    QVERIFY(controller.toastMessage().isEmpty());

    // The fourth says the holder is not answering. Even then the holder is
    // asked through its stop event and given a grace before anything else.
    backend.reportConnectFailure();
    QTRY_VERIFY_WITH_TIMEOUT(
        controller.toastMessage().contains(QString::fromUtf8("采集服务")), 15000);
    QVERIFY(toolCalls > 0);
#endif
}

/// The ordinary hand-off is not a takeover and must not look like one.
///
/// When the Collector this Desktop was reusing quits it removes its serve.pid,
/// so nothing holds the lease. Waiting out four failed reconnects (about seven
/// seconds) and then showing a toast naming 任务管理器 would alarm the user on a
/// completely normal path: the second window simply starts its own Collector,
/// on the first failed connect, and says nothing.
void AppControllerCollectorLifecycleTests::appController_takesAVacatedLeaseOnTheFirstFailedConnect()
{
#ifndef Q_OS_WIN
    QSKIP("The stub needs a Windows batch file.");
#else
    QTemporaryDir stubDirectory;
    QTemporaryDir dataDirectory;
    QVERIFY(stubDirectory.isValid());
    QVERIFY(dataDirectory.isValid());

    const QString stub = alreadyRunningProgram(stubDirectory.path());
    QVERIFY(!stub.isEmpty());
    // No serve.pid: the holder took it with it when it quit.
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR",
                                                            QFile::encodeName(dataDirectory.path()));

    mr::AppSettings settings;
    EventOnlyBackend backend;
    backend.setConnected(false);
    mr::CollectorProcess supervisor(stub, nullptr);
    mr::AppController controller(&backend, &settings, nullptr, &supervisor, kSilentSpeech);
    auto *collector = controller.collectorForTest();
    QVERIFY(collector);
    collector->setStopEventNameForTest(
        QStringLiteral("Local\\mr-tts-vacant-%1.stop").arg(QCoreApplication::applicationPid()));
    int toolCalls = 0;
    collector->setToolRunnerForTest([&toolCalls](const QString &, const QStringList &) {
        ++toolCalls;
        return mr::CollectorProcess::ToolResult{.exitCode=0, .output=QString()};
    });
    QTRY_COMPARE_WITH_TIMEOUT(collector->stateToken(), QStringLiteral("reused"), 15000);
    const int restartsBefore = collector->restartCount();

    // One failed reconnect is enough.
    backend.reportConnectFailure();
    QTRY_VERIFY_WITH_TIMEOUT(collector->stateToken() != QStringLiteral("reused"), 5000);
    // Nothing was listed, nothing was killed and the user was told nothing.
    QCOMPARE(toolCalls, 0);
    QVERIFY2(controller.toastMessage().isEmpty(),
             qPrintable(controller.toastMessage()));
    // It is a fresh launch, not the crash-restart backoff.
    QCOMPARE(supervisor.restartCount(), restartsBefore);
#endif
}

/// A capture status the Collector published while it was still working on a
/// request - in the middle of a switch to another game client, say - can reach
/// the pipe after the answer to that request. It must not replace the newer
/// answer the shell already holds (DT-1 hand-off); it still triggers a re-read.
void AppControllerCollectorLifecycleTests::appController_keepsANewerCaptureAnswerOverAnOlderStatusEvent()
{
    mr::AppSettings settings;
    EventOnlyBackend backend;
    backend.status = QJsonObject{{QStringLiteral("capture"),
                                  QJsonObject{{QStringLiteral("state"), QStringLiteral("RUNNING")},
                                              {QStringLiteral("ffxiv_running"), true},
                                              {QStringLiteral("ffxiv_process_id"), 200}}}};
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    QTRY_COMPARE_WITH_TIMEOUT(
        controller.captureStatus().value(QStringLiteral("ffxiv_process_id")).toInt(), 200, 3000);

    QVariantMap stale = liveEvent(QStringLiteral("CaptureStatusChanged"),
                                  QStringLiteral("collector_status"));
    stale.insert(QStringLiteral("emitted_at_utc"),
                 QDateTime::currentDateTimeUtc().addSecs(-5).toString(Qt::ISODateWithMs));
    // Every capture snapshot says whether the game runs: one without it is
    // "unknown" and never adopted, which would prove nothing here.
    stale.insert(QStringLiteral("capture"),
                 QVariantMap{{QStringLiteral("state"), QStringLiteral("STOPPED")},
                             {QStringLiteral("ffxiv_running"), true},
                             {QStringLiteral("ffxiv_process_id"), 100}});
    backend.resetCounts();
    backend.emitEvent(stale);
    QCOMPARE(controller.captureStatus().value(QStringLiteral("ffxiv_process_id")).toInt(), 200);
    QVERIFY(controller.capturing());
    QVERIFY(backend.countOf(QStringLiteral("GetStatus")) >= 1);

    // An event published after that answer is adopted at once, as before.
    QTest::qWait(20);
    QVariantMap fresh = liveEvent(QStringLiteral("CaptureStatusChanged"),
                                  QStringLiteral("collector_status"));
    fresh.insert(QStringLiteral("capture"),
                 QVariantMap{{QStringLiteral("state"), QStringLiteral("STOPPED")},
                             {QStringLiteral("ffxiv_running"), true},
                             {QStringLiteral("ffxiv_process_id"), 300}});
    backend.emitEvent(fresh);
    QCOMPARE(controller.captureStatus().value(QStringLiteral("ffxiv_process_id")).toInt(), 300);
}

/// One failed GetStatus while the pipe stays up says nothing about the capture.
/// The last capture answer stays, so the calibration card, an open shared
/// calibration answer and an evidence preview do not see the capture drop to
/// idle although nothing stopped it (review I4-3); a status event older than
/// that answer is still not adopted over it. Npcap and the game come from the
/// same snapshot and stay with it: an installed Npcap that cannot be used must
/// not read as ready for one poll (review RV3-2 / RV5-7). Losing the pipe
/// still forgets all three.
void AppControllerCollectorLifecycleTests::appController_keepsTheCaptureWhenOneStatusReadFailsOnALivePipe()
{
    mr::AppSettings settings;
    EventOnlyBackend backend;
    backend.status = QJsonObject{{QStringLiteral("database_path"), fixtureDatabasePath()},
                                 {QStringLiteral("capture"),
                                  QJsonObject{{QStringLiteral("state"), QStringLiteral("RUNNING")},
                                              {QStringLiteral("ffxiv_running"), true},
                                              {QStringLiteral("ffxiv_process_id"), 200},
                                              {QStringLiteral("npcap_installed"), true}}},
                                 {QStringLiteral("npcap"),
                                  QJsonObject{{QStringLiteral("status"), QStringLiteral("NPCAP_ADMIN_ONLY")}}},
                                 {QStringLiteral("game"),
                                  QJsonObject{{QStringLiteral("running"), true},
                                              {QStringLiteral("instance_count"), 1}}}};
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    QTRY_COMPARE_WITH_TIMEOUT(
        controller.captureStatus().value(QStringLiteral("ffxiv_process_id")).toInt(), 200, 3000);
    QCOMPARE(controller.npcapInfo().value(QStringLiteral("status")).toString(),
             QStringLiteral("NPCAP_ADMIN_ONLY"));

    backend.failStatus = true;
    QSignalSpy statusChanged(&controller, &mr::AppController::statusChanged);
    controller.refreshStatus();
    QTRY_VERIFY_WITH_TIMEOUT(statusChanged.count() >= 1, 3000);
    QCOMPARE(controller.captureStatus().value(QStringLiteral("ffxiv_process_id")).toInt(), 200);
    QVERIFY(controller.capturing());
    QCOMPARE(controller.npcapInfo().value(QStringLiteral("status")).toString(),
             QStringLiteral("NPCAP_ADMIN_ONLY"));
    QCOMPARE(controller.gameInfo().value(QStringLiteral("instance_count")).toInt(), 1);

    QVariantMap stale = liveEvent(QStringLiteral("CaptureStatusChanged"),
                                  QStringLiteral("collector_status"));
    stale.insert(QStringLiteral("emitted_at_utc"),
                 QDateTime::currentDateTimeUtc().addSecs(-5).toString(Qt::ISODateWithMs));
    stale.insert(QStringLiteral("capture"),
                 QVariantMap{{QStringLiteral("state"), QStringLiteral("STOPPED")},
                             {QStringLiteral("ffxiv_running"), true},
                             {QStringLiteral("ffxiv_process_id"), 100}});
    backend.emitEvent(stale);
    QCOMPARE(controller.captureStatus().value(QStringLiteral("ffxiv_process_id")).toInt(), 200);

    backend.setConnected(false);
    QVERIFY(controller.captureStatus().isEmpty());
    QVERIFY(!controller.capturing());
    QVERIFY(controller.npcapInfo().isEmpty());
    QVERIFY(controller.gameInfo().isEmpty());
}

void AppControllerCollectorLifecycleTests::appController_reportsAChosenGameThatExitedDuringTheSwitch_data()
{
    QTest::addColumn<bool>("eventAfterAnswer");
    QTest::newRow("event-first") << false;
    QTest::newRow("answer-first") << true;
}

/// The Collector stops the old capture before it switches clients; when the
/// chosen client exits in that moment, it publishes the stopped state and
/// refuses with ERR_FFXIV_NOT_RUNNING (DT-1 hand-off). Whichever of the two
/// reaches the pipe first, the player is told the chosen game exited, and the
/// shell ends where the Collector is: nothing recording and a choice asked
/// for - not the old client still shown as running.
void AppControllerCollectorLifecycleTests::appController_reportsAChosenGameThatExitedDuringTheSwitch()
{
    QFETCH(bool, eventAfterAnswer);
    mr::AppSettings settings;
    EventOnlyBackend backend;
    const QJsonArray both{
        QJsonObject{{QStringLiteral("process_id"), 101},
                    {QStringLiteral("started_at_utc"), QStringLiteral("2026-10-03T01:00:00.000Z")},
                    {QStringLiteral("selection_token"), QStringLiteral("first")}},
        QJsonObject{{QStringLiteral("process_id"), 202},
                    {QStringLiteral("started_at_utc"), QStringLiteral("2026-10-03T02:00:00.000Z")},
                    {QStringLiteral("selection_token"), QStringLiteral("second")}}};
    backend.status = QJsonObject{
        {QStringLiteral("capture"),
         QJsonObject{{QStringLiteral("state"), QStringLiteral("RUNNING")},
                     {QStringLiteral("ffxiv_running"), true},
                     {QStringLiteral("ffxiv_process_id"), 101},
                     {QStringLiteral("game_selection_required"), false},
                     {QStringLiteral("game_processes"), both}}}};
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    QTRY_VERIFY_WITH_TIMEOUT(controller.capturing(), 3000);
    auto *selection = controller.gameSelection();
    QCOMPARE(selection->choices().size(), 2);

    // What the Collector holds once the switch failed: nothing recording, the
    // choice committed to the client that is gone, the other one still listed.
    const QJsonObject after{{QStringLiteral("state"), QStringLiteral("IDLE")},
                            {QStringLiteral("ffxiv_running"), false},
                            {QStringLiteral("ffxiv_process_id"), QJsonValue::Null},
                            {QStringLiteral("game_selection_required"), true},
                            {QStringLiteral("game_selection_reason"), QStringLiteral("EXITED")},
                            {QStringLiteral("game_processes"), QJsonArray{both.at(0)}}};
    backend.selectionExitedCapture = after;
    backend.selectionEventAfterAnswer = eventAfterAnswer;
    backend.status = QJsonObject{{QStringLiteral("capture"), after}};
    selection->select(1);

    QTRY_VERIFY_WITH_TIMEOUT(!selection->busy(), 3000);
    QTest::qWait(100);
    QVERIFY(!controller.capturing());
    QVERIFY(!controller.ffxivRunning());
    QVERIFY(selection->required());
    QCOMPARE(selection->choices().size(), 1);
    const QString shown = selection->message() + QLatin1Char('|') + selection->selectionMessage();
    QVERIFY2(shown.contains(QString::fromUtf8("所选游戏已退出")), qPrintable(shown));
    QVERIFY2(!shown.contains(QString::fromUtf8("已锁定")), qPrintable(shown));
}

/// A Collector that refused to start - its database failed the integrity
/// check - is not launched again on every failed reconnect, and the player
/// reads the Collector's own reason instead of 「已退出（代码 3）」 over and
/// over (review OH-3 / OF-1).
void AppControllerCollectorLifecycleTests::appController_neverRelaunchesACollectorThatRefusedToStart()
{
#ifndef Q_OS_WIN
    QSKIP("The stub needs a Windows batch file.");
#else
    QTemporaryDir stubDirectory;
    QTemporaryDir dataDirectory;
    QVERIFY(stubDirectory.isValid());
    QVERIFY(dataDirectory.isValid());
    const QString stub = mrtest::refusingProgram(stubDirectory.path(), mr::CollectorProcess::kCannotServeExitCode,
                                                    QByteArrayLiteral("ERR_DB_INTEGRITY: database check failed"));
    QVERIFY(!stub.isEmpty());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR",
                                                            QFile::encodeName(dataDirectory.path()));

    mr::AppSettings settings;
    EventOnlyBackend backend;
    backend.setConnected(false);
    mr::CollectorProcess supervisor(stub, nullptr);
    mr::AppController controller(&backend, &settings, nullptr, &supervisor, kSilentSpeech);
    QTRY_VERIFY_WITH_TIMEOUT(
        controller.toastMessage().contains(QStringLiteral("database check failed")), 10000);

    // Nothing serves the pipe, so every reconnect attempt fails.
    for (int attempt = 0; attempt < 4; ++attempt) {
        backend.reportConnectFailure();
        QTest::qWait(100);
    }
    QTest::qWait(mr::CollectorProcess::minBackoffMs() * 2);
    QCOMPARE(launchesIn(stubDirectory.path()), 1);
    QVERIFY2(controller.collectorStatusText().contains(QStringLiteral("database check failed")),
             qPrintable(controller.collectorStatusText()));
    QVERIFY(!controller.collectorStatusText().contains(QLatin1String("ERR_")));
#endif
}

void AppControllerCollectorLifecycleTests::appController_ignoresHeartbeats()
{
    // A heartbeat says only that the pipe is alive. Falling through to the
    // catch-all would fire a GetStatus - and the handlers hanging off it -
    // every five seconds.
    mr::AppSettings settings;
    EventOnlyBackend backend;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    // Let the start-up refresh finish first, or one of its two GetStatus reads -
    // the window's own and the one ending the automatic-recording check - would
    // be mistaken for one a heartbeat caused. Counted, not timed: on a busy
    // machine the start-up chain can take longer than any fixed wait.
    QTRY_COMPARE_WITH_TIMEOUT(backend.countOf(QStringLiteral("GetStatus")), 2, 3000);
    QTest::qWait(80);

    backend.resetCounts();
    backend.emitEvent(liveEvent(QStringLiteral("Heartbeat"), QStringLiteral("heartbeat")));
    backend.emitEvent(liveEvent(QStringLiteral("Heartbeat"), QStringLiteral("heartbeat")));
    QTest::qWait(50);
    QCOMPARE(backend.countOf(QStringLiteral("GetStatus")), 0);

    // An event this build does not name yet still refreshes the status, so a
    // future kind is never silently dropped.
    QVariantMap unknown = liveEvent(QStringLiteral("ProfileStatusChanged"),
                                    QStringLiteral("profile_status_changed"));
    backend.emitEvent(unknown);
    QVERIFY(backend.countOf(QStringLiteral("GetStatus")) >= 1);
}

MR_DESKTOP_TEST_SUITE(AppControllerCollectorLifecycle)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    // Keep the developer's real desktop.ini untouched.
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    AppControllerCollectorLifecycleTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "AppControllerCollectorLifecycleTests.moc"
