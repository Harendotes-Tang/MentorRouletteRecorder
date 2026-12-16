// ---------------------------------------------------------------------------
// tst_ttsservice - template substitution and rate/volume mapping.
//
// Nothing here may produce sound: the pure helpers are static, and the
// announcement path is observed through TtsService::spoke(). Whatever does speak
// - a TtsService, or the one inside an AppController - is given Qt's silent "mock"
// engine; a test that makes it speak is skipped where that plugin is missing,
// never run on the machine's own voice (review S33-10).
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "SilentSpeechSupport.h"
#include "CollectorRefusalTestSupport.h"
#include "ScopedEnvironmentVariable.h"
#include "CollectorStubTestSupport.h"
#include "MockBackendTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "CalibrationController.h"
#include "CollectorProcess.h"
#include "MockBackend.h"
#include "RecoveryController.h"
#include "TtsService.h"

#include "IBackend.h"

#include <QDateTime>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QTextToSpeech>
#include <QDir>
#include <QStandardPaths>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QScopeGuard>
#include <QTimer>
#include <QUuid>
#include <memory>

namespace {

/// The database the fixture Collector reports. Nothing opens it; its absolute
/// path is the identity the recovery journal is keyed by, as the real
/// Collector's GetStatus.database_path always is.
QString fixtureDatabasePath()
{
    return QDir(QDir::tempPath())
        .absoluteFilePath(QStringLiteral("MentorRecorder-tts-tests/mentor_recorder.db"));
}

/// A backend that answers nothing and only emits the LiveEvent shapes the
/// Collector really sends ($defs/LiveEvent), so the shell's event routing can
/// be pinned on a machine that can never run a live capture.
class EventOnlyBackend final : public mr::IBackend
{
public:
    QString backendName() const override { return QStringLiteral("ipc"); }
    bool isConnected() const override { return m_connected; }

    /// Drop or restore the pipe, exactly as IpcClient does. Used to replay the
    /// bus's reconnect behaviour: the same events, with the same event_ids,
    /// delivered a second time.
    void setConnected(bool connected)
    {
        if (m_connected == connected)
            return;
        m_connected = connected;
        Q_EMIT connectionChanged();
    }

    /// One failed connect attempt, the way IpcClient reports one: the pipe is
    /// still down, and connectionChanged fires again.
    void reportConnectFailure() { Q_EMIT connectionChanged(); }

    /// GetDashboardStats refuses. The terminal announcement must then not
    /// invent a progress number, and the cards must keep what they had.
    bool failDashboard = false;
    /// Exercise completion coordination when a backend has already completed
    /// the reply, or retains it past a connection change.
    bool synchronousDashboard = false;
    bool holdDashboard = false;
    QList<QPointer<mr::BackendReply>> heldDashboardReplies;
    /// GetStatus times out while the pipe stays up - a read queued behind a
    /// long BackupDatabase, say.
    bool failStatus = false;
    /// How many further CorrectRun calls answer ERR_REVISION_CONFLICT.
    int correctRunConflicts = 0;
    /// What GetRunRevisions answers with.
    QJsonObject revisions;
    /// What GetStatus answers with. By default only what every real answer
    /// carries: the database_path that verifies the recovery journal's
    /// database. Automatic result questions and note prompts wait for it.
    QJsonObject status{{QStringLiteral("database_path"), fixtureDatabasePath()}};
    /// What GetCurrentRun answers with.
    QJsonObject currentRun;
    /// When set, SelectGameProcess behaves as the Collector does when the
    /// chosen client exits during the switch: the old capture is already
    /// stopped, this capture status is published as a collector_status event,
    /// and the request is refused with ERR_FFXIV_NOT_RUNNING.
    QJsonObject selectionExitedCapture;
    /// Whether that event reaches the pipe after the refusal rather than
    /// before it. Both happen: the bus writes events from a task of its own.
    bool selectionEventAfterAnswer = false;

    mr::BackendReply *request(const QString &messageType,
                              const QJsonObject &payload = {}) override
    {
        ++m_requestsByType[messageType];
        m_lastPayloadByType.insert(messageType, payload);
        auto *reply = new mr::BackendReply(QStringLiteral("test"), messageType, this);
        if (messageType == QLatin1String("GetDashboardStats") && holdDashboard) {
            heldDashboardReplies.append(reply);
            return reply;
        }
        if (messageType == QLatin1String("GetDashboardStats") && synchronousDashboard) {
            if (failDashboard)
                reply->fail(QStringLiteral("ERR_INTERNAL"), QStringLiteral("统计读取失败。"));
            else
                reply->succeed(m_dashboard);
            return reply;
        }
        if (messageType == QLatin1String("GetDashboardStats") && failDashboard) {
            QTimer::singleShot(0, reply, [reply] {
                reply->fail(QStringLiteral("ERR_INTERNAL"),
                            QString::fromUtf8("统计读取失败。"));
            });
            return reply;
        }
        if (messageType == QLatin1String("GetStatus") && failStatus) {
            QTimer::singleShot(0, reply, [reply] {
                reply->fail(QStringLiteral("ERR_TIMEOUT"),
                            QString::fromUtf8("读取状态超时。"));
            });
            return reply;
        }
        if (messageType == QLatin1String("SelectGameProcess") && !selectionExitedCapture.isEmpty()) {
            QVariantMap event;
            event.insert(QStringLiteral("event_id"), QUuid::createUuid().toString(QUuid::WithoutBraces));
            event.insert(QStringLiteral("event_type"), QStringLiteral("CaptureStatusChanged"));
            event.insert(QStringLiteral("kind"), QStringLiteral("collector_status"));
            event.insert(QStringLiteral("emitted_at_utc"),
                         QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
            event.insert(QStringLiteral("capture"), selectionExitedCapture.toVariantMap());
            const auto publish = [this, event] { Q_EMIT liveEvent(event); };
            const auto refuse = [reply] {
                reply->fail(QStringLiteral("ERR_FFXIV_NOT_RUNNING"),
                            QString::fromUtf8("所选游戏已退出或重新启动，请重新选择游戏窗口。"));
            };
            if (selectionEventAfterAnswer) {
                QTimer::singleShot(0, reply, refuse);
                QTimer::singleShot(0, this, publish);
            } else {
                QTimer::singleShot(0, this, publish);
                QTimer::singleShot(0, reply, refuse);
            }
            return reply;
        }
        if (messageType == QLatin1String("CorrectRun") && correctRunConflicts > 0) {
            --correctRunConflicts;
            QTimer::singleShot(0, reply, [reply] {
                reply->fail(QStringLiteral("ERR_REVISION_CONFLICT"),
                            QString::fromUtf8("记录已被修改。"));
            });
            return reply;
        }
        // GetDashboardStats answers with the numbers the fixture was told to
        // report, so a test can prove the terminal announcement waited for the
        // refreshed count instead of speaking the previous one.
        QJsonObject answer;
        if (messageType == QLatin1String("GetDashboardStats"))
            answer = m_dashboard;
        else if (messageType == QLatin1String("GetRunRevisions"))
            answer = revisions;
        else if (messageType == QLatin1String("GetStatus"))
            answer = status;
        else if (messageType == QLatin1String("GetCurrentRun"))
            answer = currentRun;
        else if (messageType == QLatin1String("CorrectRun"))
            answer = m_correctRunAnswer;
        else if (messageType == QLatin1String("BackupDatabase"))
            answer = QJsonObject{{QStringLiteral("integrity_check_passed"), true},
                                 {QStringLiteral("target_path"), QStringLiteral("backup.db")}};
        // An empty record list, as the contract shapes it. Without page_info the
        // recorded-region probe counts the read as failed, switches the default to
        // every region (a statistics refresh nobody asked for) and retries 3 s later.
        else if (messageType == QLatin1String("QueryRuns"))
            answer = QJsonObject{{QStringLiteral("items"), QJsonArray{}},
                                 {QStringLiteral("page_info"),
                                  QJsonObject{{QStringLiteral("total"), 0}}}};
        QTimer::singleShot(0, reply, [reply, answer, messageType] { mrtest::answerUnmodelled(reply, messageType, answer); });
        return reply;
    }

    void setCorrectRunAnswer(const QString &runId, int revision)
    {
        m_correctRunAnswer = QJsonObject{
            {QStringLiteral("run_id"), runId},
            {QStringLiteral("revision"), revision},
            {QStringLiteral("audit_event_id"), QStringLiteral("audit")}};
    }

    int countOf(const QString &messageType) const
    {
        return m_requestsByType.value(messageType, 0);
    }
    QJsonObject lastPayloadOf(const QString &messageType) const
    {
        return m_lastPayloadByType.value(messageType);
    }
    void resetCounts()
    {
        m_requestsByType.clear();
        m_lastPayloadByType.clear();
    }

    /// The $defs/DashboardStats every GetDashboardStats answers with.
    /// achievement_progress and remaining are the Collector's own figures and
    /// are required by the contract. They are not baseline + completed_count:
    /// a COMPLETED run that does not count towards the goal is in completed_count
    /// only (docs/statistics-definitions.md). \a progress < 0 means every
    /// completed run counts.
    void setDashboard(int completedCount, int baselineCount, int goalCount,
                      int pendingReview = 0, int progress = -1)
    {
        const int achievement = progress < 0 ? baselineCount + completedCount : progress;
        m_dashboard.insert(QStringLiteral("completed_count"), completedCount);
        m_dashboard.insert(QStringLiteral("baseline_completed_count"), baselineCount);
        m_dashboard.insert(QStringLiteral("achievement_progress"), achievement);
        m_dashboard.insert(QStringLiteral("goal_count"), goalCount);
        m_dashboard.insert(QStringLiteral("remaining"), qMax(0, goalCount - achievement));
        m_dashboard.insert(QStringLiteral("unfinished_pending_review"), pendingReview);
    }

    void emitEvent(const QVariantMap &event) { Q_EMIT liveEvent(event); }

private:
    QHash<QString, int> m_requestsByType;
    QHash<QString, QJsonObject> m_lastPayloadByType;
    QJsonObject m_dashboard;
    QJsonObject m_correctRunAnswer;
    bool m_connected = true;
};

using mrtest::alreadyRunningProgram;
using mrtest::launchesIn;
using mrtest::writeServePid;
using mrtest::ageServePid;

/// $defs/LiveEvent.sequence is monotonic per subscription, and the shell drops
/// anything at or below the sequence it has already adopted. Reusing one number
/// for every fixture event would therefore mean only the first one is seen, so
/// the helper counts the way the bus does.
qint64 g_sequence = 0;

QVariantMap liveEvent(const QString &eventType, const QString &kind)
{
    QVariantMap event;
    // Every event on the wire carries its own event_id, and that id - not the
    // sequence - is what the shell de-duplicates a reconnect replay by. A
    // fixture that reused one id for every event would have every event after
    // the first silently dropped, which is not what the bus does.
    event.insert(QStringLiteral("event_id"),
                 QStringLiteral("11111111-2222-4333-8444-%1")
                     .arg(g_sequence + 1, 12, 10, QLatin1Char('0')));
    event.insert(QStringLiteral("event_type"), eventType);
    event.insert(QStringLiteral("kind"), kind);
    // Published now, as a live event is: one emitted before the controller
    // existed is a replay, and the shell treats it as one.
    event.insert(QStringLiteral("emitted_at_utc"),
                 QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    event.insert(QStringLiteral("sequence"), ++g_sequence);
    return event;
}

/// A run that ended just now, so the "ended before this session" guard the
/// announcements and the result question share lets it through.
QVariantMap freshRun(const QString &runId, bool pendingReview = false)
{
    QVariantMap run;
    run.insert(QStringLiteral("run_id"), runId);
    run.insert(QStringLiteral("revision"), 3);
    run.insert(QStringLiteral("duty_name"), QString::fromUtf8("天狼星灯塔"));
    run.insert(QStringLiteral("result"),
               pendingReview ? QStringLiteral("UNKNOWN") : QStringLiteral("COMPLETED"));
    run.insert(QStringLiteral("pending_review"), pendingReview);
    run.insert(QStringLiteral("ended_at_utc"),
               QDateTime::currentDateTimeUtc().addSecs(1).toString(Qt::ISODateWithMs));
    return run;
}

QVariantMap runFinishedEvent(const QString &state, const QVariantMap &run)
{
    QVariantMap event = liveEvent(QStringLiteral("RunFinished"),
                                  QStringLiteral("run_finished"));
    event.insert(QStringLiteral("state"), state);
    event.insert(QStringLiteral("run"), run);
    return event;
}

QVariantMap stateChangedEvent(const QString &state, const QVariantMap &run)
{
    QVariantMap event = liveEvent(QStringLiteral("StateChanged"),
                                  QStringLiteral("run_state_changed"));
    event.insert(QStringLiteral("state"), state);
    event.insert(QStringLiteral("match_from_queue"), false);
    event.insert(QStringLiteral("run"), run);
    return event;
}

/// Every TtsService and AppController here speaks through Qt's "mock" engine, which
/// plays no sound: a test run must not talk through the machine's own voice (review
/// S33-10). What a test asserts is the spoke() signal, which does not depend on it.
constexpr auto kSilentSpeech = mr::TtsService::EngineMode::Mock;

} // namespace

/// A test that makes \a tts speak runs on the silent engine, and fails where Qt's mock
/// engine plugin is missing - never run on the machine's own voice (SilentSpeechSupport.h).
#define REQUIRE_SILENT_SPEECH(tts) MR_REQUIRE_SILENT_SPEECH(tts)

namespace {
class TtsServiceTests : public QObject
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
    void render_substitutesKnownPlaceholdersOnly();
    void rateAndVolume_mapAndClamp();
    void announce_usesTemplatesAndHonoursMasterSwitch();
    void preview_speaksEvenWhenTheMasterSwitchIsOff();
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
    void appController_queuesAResultQuestionRaisedWhileTheDialogIsBusy();
    void appController_dropsQueuedResultQuestionsWhenDisabled();
    void appController_retriesAResultConfirmationAfterARevisionConflict();
    void appController_adoptsTheRevisionARunUpdatedCarries();
    void appController_runsTheDailyBackupOnTheFirstConnection();
    void appController_runsTheDailyBackupAgainOnTheNextDay();
    void appController_leavesTheDailyBackupAWhileAfterADutyEnds();
    void appController_staysSilentAboutTransitionsFromBeforeItStarted();
    void appController_keepsANewerCaptureAnswerOverAnOlderStatusEvent();
    void appController_keepsTheCaptureWhenOneStatusReadFailsOnALivePipe();
    void appController_reportsAChosenGameThatExitedDuringTheSwitch_data();
    void appController_reportsAChosenGameThatExitedDuringTheSwitch();
    void appController_neverRelaunchesAReusedCollectorOnEveryFailedConnect();
    void appController_takesAVacatedLeaseOnTheFirstFailedConnect();
    void appController_neverRelaunchesACollectorThatRefusedToStart();
    void tts_voiceIsOnlyReconfiguredWhileTheEngineIsReady();
    void tts_switchingAnnouncementsOffLetsAStartedPreviewFinish();
    void tts_aPreviewKeepsTheAnnouncementsWaitingBehindIt();
    void voices_areListedChineseFirstWithReadableLabels();
    void savedVoice_fallsBackToTheDefaultWhenItCannotBeUsed();
    void setVoice_persistsLocalChoicesAndIgnoresOtherProviders();
    void appController_ignoresHeartbeats();
    void appController_asksToConfirmTheResultOfAFinishedMentorDuty();
    void appController_aClearedRunIsAnnouncedAsCompletedAndNoResultIsAsked();
    void appController_aNoteSavedBeforeTheFirstStatusIsNotAScopeChange();
    void appController_confirmingSendsOneAuditedCorrection();
    void mockBackend_refusesSettingPendingReviewTrue();
};
} // namespace

/// The title bar names the program's own background service the way every
/// other lifecycle line does: 「后台服务…」, never the component name
/// "Collector" or the word 实例 (review I1-3). Reached when the pipe is up but
/// this window's own child is not the one serving it.
void TtsServiceTests::appController_namesAReusedBackgroundServiceInPlainWords()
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

void TtsServiceTests::render_substitutesKnownPlaceholdersOnly()
{
    QVariantMap values;
    values.insert(QStringLiteral("duty"), QString::fromUtf8("天狼星灯塔"));
    values.insert(QStringLiteral("progress"), 1446);
    values.insert(QStringLiteral("remaining"), 554);

    QCOMPARE(mr::TtsService::render(QString::fromUtf8("进入 {duty}"), values),
             QString::fromUtf8("进入 天狼星灯塔"));
    QCOMPARE(mr::TtsService::render(
                 QString::fromUtf8("导随完成，当前 {progress} 次，剩余 {remaining}"), values),
             QString::fromUtf8("导随完成，当前 1446 次，剩余 554"));

    // No placeholder at all: the template is returned untouched.
    QCOMPARE(mr::TtsService::render(QString::fromUtf8("指导者任务匹配成功"), values),
             QString::fromUtf8("指导者任务匹配成功"));

    // An unknown placeholder stays visible instead of turning into an empty
    // string, so a typo in the settings page is obvious when it is spoken.
    QCOMPARE(mr::TtsService::render(QStringLiteral("{duty}/{typo}"), values),
             QString::fromUtf8("天狼星灯塔/{typo}"));

    // One pass over the template, never over the result: a duty name that
    // happens to contain a placeholder is spoken as it is written. Replacing
    // key by key over the growing output would substitute it a second time,
    // which is a template injection through a name the Collector received
    // from the network.
    QVariantMap hostile = values;
    hostile.insert(QStringLiteral("duty"), QStringLiteral("{progress}"));
    QCOMPARE(mr::TtsService::render(QStringLiteral("{duty}"), hostile),
             QStringLiteral("{progress}"));

    // An opening brace with no closing one is text, not a broken placeholder.
    QCOMPARE(mr::TtsService::render(QString::fromUtf8("剩余 {remaining"), values),
             QString::fromUtf8("剩余 {remaining"));

    QCOMPARE(mr::TtsService::render(QString(), values), QString());
}

void TtsServiceTests::rateAndVolume_mapAndClamp()
{
    QCOMPARE(mr::TtsService::rateFromPercent(100), 0.0);
    QCOMPARE(mr::TtsService::rateFromPercent(50), -0.5);
    QCOMPARE(mr::TtsService::rateFromPercent(200), 1.0);
    QCOMPARE(mr::TtsService::rateFromPercent(150), 0.5);
    // Out of range on both ends clamps into [-1, 1] rather than wrapping.
    QCOMPARE(mr::TtsService::rateFromPercent(500), 1.0);
    QCOMPARE(mr::TtsService::rateFromPercent(-400), -1.0);

    QCOMPARE(mr::TtsService::volumeFromPercent(0), 0.0);
    QCOMPARE(mr::TtsService::volumeFromPercent(80), 0.8);
    QCOMPARE(mr::TtsService::volumeFromPercent(100), 1.0);
    QCOMPARE(mr::TtsService::volumeFromPercent(140), 1.0);
    QCOMPARE(mr::TtsService::volumeFromPercent(-20), 0.0);
}

void TtsServiceTests::announce_usesTemplatesAndHonoursMasterSwitch()
{
    mr::AppSettings settings;
    const bool wasEnabled = settings.ttsEnabled();
    const QString savedEntered = settings.templateEntered();
    settings.setTtsEnabled(true);
    settings.setTemplateEntered(QString::fromUtf8("进入 {duty}"));

    mr::TtsService service(&settings, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(&service);
    QSignalSpy spy(&service, &mr::TtsService::spoke);

    QVariantMap values;
    values.insert(QStringLiteral("duty"), QString::fromUtf8("石卫塔"));
    service.announce(QStringLiteral("entered"), values);

    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("entered"));
    QCOMPARE(spy.at(0).at(1).toString(), QString::fromUtf8("进入 石卫塔"));

    // An unknown kind has no template, so nothing is announced.
    service.announce(QStringLiteral("no-such-kind"), values);
    QCOMPARE(spy.count(), 1);

    settings.setTtsEnabled(false);
    service.announce(QStringLiteral("entered"), values);
    QCOMPARE(spy.count(), 1);

    settings.setTtsEnabled(wasEnabled);
    settings.setTemplateEntered(savedEntered);
}

void TtsServiceTests::preview_speaksEvenWhenTheMasterSwitchIsOff()
{
    mr::AppSettings settings;
    const bool wasEnabled = settings.ttsEnabled();
    const QString savedCompleted = settings.templateCompleted();
    settings.setTtsEnabled(false);
    settings.setTemplateCompleted(
        QString::fromUtf8("导随完成，当前 {progress} 次，剩余 {remaining}"));

    mr::TtsService service(&settings, nullptr, kSilentSpeech);
    REQUIRE_SILENT_SPEECH(&service);
    QSignalSpy spy(&service, &mr::TtsService::spoke);

    service.preview(QStringLiteral("completed"));
    QCOMPARE(spy.count(), 1);
    const QString spoken = spy.at(0).at(1).toString();
    QVERIFY(spoken.startsWith(QString::fromUtf8("导随完成，当前 ")));
    QVERIFY(!spoken.contains(QLatin1Char('{')));

    settings.setTtsEnabled(wasEnabled);
    settings.setTemplateCompleted(savedCompleted);
}

void TtsServiceTests::mockBackend_emitsLiveEventsForEveryTransition()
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

void TtsServiceTests::appController_announcesEveryLiveTransition()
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

void TtsServiceTests::appController_speaksAgainWhenTheSameMatchIsOfferedAgain()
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

void TtsServiceTests::appController_onlyAnnouncesExplicitServerMatches_data()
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

void TtsServiceTests::appController_onlyAnnouncesExplicitServerMatches()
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

void TtsServiceTests::appController_routesEveryContractEventKind()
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

void TtsServiceTests::announcementKind_mapsEveryRunState_data()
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

void TtsServiceTests::announcementKind_mapsEveryRunState()
{
    QFETCH(QString, state);
    QFETCH(QString, kind);
    QCOMPARE(mr::AppController::announcementKind(state), kind);
}

void TtsServiceTests::appController_announcesTerminalStatesFromRunFinishedOnly_data()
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

void TtsServiceTests::appController_announcesTerminalStatesFromRunFinishedOnly()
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

void TtsServiceTests::appController_finishedLineCarriesTheRefreshedProgress()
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

void TtsServiceTests::appController_synchronousCompletionStatisticsKeepPromptBeforeSpeech_data()
{
    QTest::addColumn<bool>("statisticsOk");
    QTest::newRow("statistics-ready") << true;
    QTest::newRow("statistics-refused") << false;
}

void TtsServiceTests::appController_synchronousCompletionStatisticsKeepPromptBeforeSpeech()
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

void TtsServiceTests::appController_lateCompletionStatisticsAfterDisconnectSpeakNoNumbers()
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
void TtsServiceTests::appController_speaksTheCollectorsAchievementProgress()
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

void TtsServiceTests::appController_ignoresReplayedAndOutOfOrderEvents()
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
void TtsServiceTests::appController_speaksTheDutyCarriedByTheStateEvent()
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
void TtsServiceTests::appController_ignoresTheSameEventsReplayedAfterAReconnect()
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
void TtsServiceTests::appController_acceptsARestartedCollectorsLowSequences()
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
void TtsServiceTests::appController_keepsTheDashboardAndDropsTheNumbersWhenItCannotBeRead()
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
void TtsServiceTests::appController_speaksNoNumbersWhenTheDashboardWasNeverRead()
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

/// The dialog drops a request that arrives while it is already showing one.
/// Marking the run as asked at emit time loses that question for good.
void TtsServiceTests::appController_queuesAResultQuestionRaisedWhileTheDialogIsBusy()
{
    mr::AppSettings settings;
    settings.setConfirmPrompt(true);

    EventOnlyBackend backend;
    backend.setDashboard(10, 1400, 2000, 1);
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    QSignalSpy asked(&controller, &mr::AppController::resultConfirmationRequested);
    // Automatic questions and note prompts wait for the database identity the
    // start-up GetStatus verifies; let that answer land first, as it does live.
    QTRY_VERIFY_WITH_TIMEOUT(controller.recovery()->identityVerified(), 3000);

    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                       freshRun(QStringLiteral("run-first"), true)));
    QTRY_COMPARE_WITH_TIMEOUT(asked.count(), 1, 3000);
    // QML says the dialog really opened for this run.
    controller.resultConfirmationShown(QStringLiteral("run-first"));

    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                       freshRun(QStringLiteral("run-second"), true)));
    QTest::qWait(150);
    QCOMPARE(asked.count(), 1);

    controller.resultConfirmationClosed();
    QTRY_COMPARE_WITH_TIMEOUT(asked.count(), 2, 3000);
    QCOMPARE(asked.at(1).at(0).toMap().value(QStringLiteral("run_id")).toString(),
             QStringLiteral("run-second"));

    // The acknowledged one is never asked about again.
    controller.resultConfirmationShown(QStringLiteral("run-second"));
    controller.resultConfirmationClosed();
    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                       freshRun(QStringLiteral("run-first"), true)));
    QTest::qWait(150);
    QCOMPARE(asked.count(), 2);
}

void TtsServiceTests::appController_dropsQueuedResultQuestionsWhenDisabled()
{
    mr::AppSettings settings;
    settings.setConfirmPrompt(true);
    EventOnlyBackend backend;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    QSignalSpy asked(&controller, &mr::AppController::resultConfirmationRequested);
    QTRY_VERIFY_WITH_TIMEOUT(controller.recovery()->identityVerified(), 3000);
    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                       freshRun(QStringLiteral("run-first"), true)));
    QTRY_COMPARE(asked.count(), 1);
    controller.resultConfirmationShown(QStringLiteral("run-first"));
    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                       freshRun(QStringLiteral("run-second"), true)));
    settings.setConfirmPrompt(false);
    controller.resultConfirmationClosed();
    QCOMPARE(asked.count(), 1);
    settings.setConfirmPrompt(true);
    controller.resultConfirmationClosed();
    QCOMPARE(asked.count(), 1);
}

/// The dialog sends the revision run_finished handed it. Any automatic
/// correction that lands first bumps that number, so the answer the user
/// already gave is refused until the new revision is read back.
void TtsServiceTests::appController_retriesAResultConfirmationAfterARevisionConflict()
{
    mr::AppSettings settings;
    EventOnlyBackend backend;
    backend.correctRunConflicts = 1;
    backend.setCorrectRunAnswer(QStringLiteral("run-ask"), 7);
    backend.revisions = QJsonObject{
        {QStringLiteral("items"),
         QJsonArray{QJsonObject{{QStringLiteral("revision"), 1}},
                    QJsonObject{{QStringLiteral("revision"), 7}}}}};

    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    QSignalSpy succeeded(&controller, &mr::AppController::mutationSucceeded);
    QSignalSpy failed(&controller, &mr::AppController::mutationFailed);
    QSignalSpy revisions(&controller, &mr::AppController::runRevisionChanged);
    QTest::qWait(80);
    backend.resetCounts();

    controller.resolveRunResult(QStringLiteral("run-ask"), 3, QStringLiteral("COMPLETED"),
                                QString::fromUtf8("用户确认通关"), 24);

    QTRY_COMPARE_WITH_TIMEOUT(succeeded.count(), 1, 3000);
    QCOMPARE(failed.count(), 0);
    QCOMPARE(backend.countOf(QStringLiteral("CorrectRun")), 2);
    QCOMPARE(backend.countOf(QStringLiteral("GetRunRevisions")), 1);
    QCOMPARE(backend.lastPayloadOf(QStringLiteral("CorrectRun"))
                 .value(QStringLiteral("changes")).toObject()
                 .value(QStringLiteral("job_id")).toInt(), 24);
    // The retry used the revision that was read back, not the stale one.
    QCOMPARE(backend.lastPayloadOf(QStringLiteral("CorrectRun"))
                 .value(QStringLiteral("expected_revision"))
                 .toInt(),
             7);
    QCOMPARE(revisions.count(), 1);
    QCOMPARE(revisions.at(0).at(1).toInt(), 7);
    QCOMPARE(succeeded.at(0).at(0).toString(), QStringLiteral("review"));
}

/// A run_updated for the run a dialog is holding carries the new revision.
/// Adopting it is what keeps the next save from being refused.
void TtsServiceTests::appController_adoptsTheRevisionARunUpdatedCarries()
{
    mr::AppSettings settings;
    EventOnlyBackend backend;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    QTest::qWait(80);

    QVariantMap selected;
    selected.insert(QStringLiteral("run_id"), QStringLiteral("run-open"));
    selected.insert(QStringLiteral("revision"), 3);
    controller.selectRun(selected);
    QCOMPARE(controller.selectedRun().value(QStringLiteral("revision")).toInt(), 3);

    QSignalSpy revisions(&controller, &mr::AppController::runRevisionChanged);
    QVariantMap run = freshRun(QStringLiteral("run-open"));
    run.insert(QStringLiteral("revision"), 9);
    QVariantMap updated = liveEvent(QStringLiteral("RunUpdated"),
                                    QStringLiteral("run_updated"));
    updated.insert(QStringLiteral("run"), run);
    backend.emitEvent(updated);

    QTRY_COMPARE_WITH_TIMEOUT(revisions.count(), 1, 3000);
    QCOMPARE(revisions.at(0).at(0).toString(), QStringLiteral("run-open"));
    QCOMPARE(revisions.at(0).at(1).toInt(), 9);
    QCOMPARE(controller.selectedRun().value(QStringLiteral("revision")).toInt(), 9);
}

/// A backup needs a Collector, and at start-up there is not one yet: the child
/// has only just been launched. Sending it there fails instantly, burns the one
/// attempt this session gets and puts 「备份失败：Collector 未连接。」 on screen at
/// every launch, while the backup itself never happens.
void TtsServiceTests::appController_runsTheDailyBackupOnTheFirstConnection()
{
    QFile::remove(mr::AppSettings::filePath());
    mr::AppSettings settings;
    settings.setAutoBackup(true);
    settings.setLastAutoBackupDate(QString());

    EventOnlyBackend backend;
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
    backend.setConnected(false);
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    // A day of its own: a run across midnight would otherwise see two (review R5 L8).
    controller.setTodayForTest([] { return QDate(2026, 10, 3); });
    QTest::qWait(80);
    backend.resetCounts();

    controller.runDailyBackupIfDue();
    QTest::qWait(80);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 0);
    QVERIFY2(!controller.toastMessage().contains(QString::fromUtf8("备份失败")),
             qPrintable(controller.toastMessage()));

    backend.setConnected(true);
    QTRY_COMPARE_WITH_TIMEOUT(backend.countOf(QStringLiteral("BackupDatabase")), 1, 3000);

    // Still only once that day, however often the pipe comes and goes.
    backend.setConnected(false);
    backend.setConnected(true);
    QTest::qWait(150);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 1);
    QFile::remove(mr::AppSettings::filePath());
}

/// 每日自动备份 is daily, also for a Desktop that lives in the tray for a week:
/// the day is checked again on every connection and periodically while the
/// program runs, not once per process (review OH-5).
void TtsServiceTests::appController_runsTheDailyBackupAgainOnTheNextDay()
{
    QFile::remove(mr::AppSettings::filePath());
    mr::AppSettings settings;
    settings.setAutoBackup(true);
    settings.setLastAutoBackupDate(QString());

    EventOnlyBackend backend;
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    QDate today(2026, 10, 3);
    controller.setTodayForTest([&today] { return today; });
    QTest::qWait(80);
    backend.resetCounts();

    controller.runDailyBackupIfDue();
    QTRY_COMPARE_WITH_TIMEOUT(backend.countOf(QStringLiteral("BackupDatabase")), 1, 3000);
    QTRY_COMPARE(settings.lastAutoBackupDate(), QStringLiteral("2026-10-03"));

    // The same day: nothing more.
    backend.setConnected(false);
    backend.setConnected(true);
    QTest::qWait(150);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 1);

    // Past midnight, the next connection takes that day's backup.
    today = today.addDays(1);
    backend.setConnected(false);
    backend.setConnected(true);
    QTRY_COMPARE_WITH_TIMEOUT(backend.countOf(QStringLiteral("BackupDatabase")), 2, 3000);
    QTRY_COMPARE(settings.lastAutoBackupDate(), QStringLiteral("2026-10-04"));

    // And with the pipe up the whole time, the periodic check does - though
    // not in the middle of a duty, where copying the database competes with
    // recording it; it waits for the run to end, and a while longer
    // (appController_leavesTheDailyBackupAWhileAfterADutyEnds).
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("ENTERED_DUTY")}};
    controller.refreshStatus();
    QTRY_COMPARE(controller.currentRunState(), QStringLiteral("ENTERED_DUTY"));
    controller.setDailyBackupCheckMsForTest(50);
    controller.setBackupAfterDutyMsForTest(100);
    today = today.addDays(1);
    QTest::qWait(300);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 2);
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
    controller.refreshStatus();
    QTRY_COMPARE_WITH_TIMEOUT(backend.countOf(QStringLiteral("BackupDatabase")), 3, 3000);
    QTest::qWait(200);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 3);

    // A connection made in the middle of a duty waits as well: until the
    // current run has been read back, it is not known to be over.
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("ENTERED_DUTY")}};
    today = today.addDays(1);
    backend.setConnected(false);
    backend.setConnected(true);
    QTest::qWait(300);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 3);
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
    controller.refreshStatus();
    QTRY_COMPARE_WITH_TIMEOUT(backend.countOf(QStringLiteral("BackupDatabase")), 4, 3000);
    QFile::remove(mr::AppSettings::filePath());
}

/// The Collector answers BackupDatabase on the connection's read loop, so every
/// request sent behind it waits for the whole copy. A backup held back for a
/// duty started the moment that duty ended - just when 本次导随结果, the 心得
/// prompt and the announcement go out on the same connection, under an 8 s
/// deadline (review V4-3). It starts a while after the duty instead.
void TtsServiceTests::appController_leavesTheDailyBackupAWhileAfterADutyEnds()
{
    QFile::remove(mr::AppSettings::filePath());
    mr::AppSettings settings;
    settings.setAutoBackup(true);
    settings.setLastAutoBackupDate(QString());

    EventOnlyBackend backend;
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("ENTERED_DUTY")}};
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    // "A while" is a minute here, far beyond any wait below, so no assertion races the
    // clock (review 2026-12-16 M23). Its end is brought forward by hand: shortening the
    // interval restarts a running wait and leaves a stopped one stopped.
    constexpr int kWhile = 60 * 1000;
    const auto endTheWhile = [&controller] { controller.setBackupAfterDutyMsForTest(1); };
    controller.setBackupAfterDutyMsForTest(kWhile);
    // A day of its own: a run across midnight would otherwise see two (review R5 L1/L8).
    controller.setTodayForTest([] { return QDate(2026, 10, 3); });
    QTRY_COMPARE(controller.currentRunState(), QStringLiteral("ENTERED_DUTY"));
    backend.resetCounts();

    // Due, but in the middle of a duty: held back.
    controller.runDailyBackupIfDue();
    QTest::qWait(100);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 0);

    // The duty ends. Not now...
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
    controller.refreshStatus();
    QTRY_COMPARE(controller.currentRunState(), QStringLiteral("IDLE"));
    QTest::qWait(200);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 0);

    // ...and not while the next duty runs, which holds it back once more, even
    // when the wait it started has ended.
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("MENTOR_MATCHED")}};
    controller.refreshStatus();
    QTRY_COMPARE(controller.currentRunState(), QStringLiteral("MENTOR_MATCHED"));
    endTheWhile();
    QTest::qWait(100);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 0);
    controller.setBackupAfterDutyMsForTest(kWhile);

    // The wait starts again from the end of the last duty, and it runs only when
    // that wait is over.
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
    controller.refreshStatus();
    QTRY_COMPARE(controller.currentRunState(), QStringLiteral("IDLE"));
    QTest::qWait(200);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 0);
    endTheWhile();
    QTRY_COMPARE_WITH_TIMEOUT(backend.countOf(QStringLiteral("BackupDatabase")), 1, 3000);
    QTest::qWait(200);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 1);
    QFile::remove(mr::AppSettings::filePath());
}

/// A Collector that exited with ERR_ALREADY_RUNNING is not a fault: another
/// instance holds the per-user serve lease and is serving the pipe. Launching a
/// child on every failed reconnect only produces the same exit again, every 0.5
/// to 15 seconds, for as long as the program stays open, leaving a UI that says
/// 「复用已有实例」 while never connecting.
void TtsServiceTests::appController_neverRelaunchesAReusedCollectorOnEveryFailedConnect()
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
void TtsServiceTests::appController_takesAVacatedLeaseOnTheFirstFailedConnect()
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

/// The Collector replays its recent events to every client that connects. A
/// Desktop opened after a match was announced - by an earlier window, or
/// before the player closed and reopened this one - must not say 「匹配成功」
/// or 「进入 X」 again for it (review OH-1).
void TtsServiceTests::appController_staysSilentAboutTransitionsFromBeforeItStarted()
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

/// A capture status the Collector published while it was still working on a
/// request - in the middle of a switch to another game client, say - can reach
/// the pipe after the answer to that request. It must not replace the newer
/// answer the shell already holds (DT-1 hand-off); it still triggers a re-read.
void TtsServiceTests::appController_keepsANewerCaptureAnswerOverAnOlderStatusEvent()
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
void TtsServiceTests::appController_keepsTheCaptureWhenOneStatusReadFailsOnALivePipe()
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

void TtsServiceTests::appController_reportsAChosenGameThatExitedDuringTheSwitch_data()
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
void TtsServiceTests::appController_reportsAChosenGameThatExitedDuringTheSwitch()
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
void TtsServiceTests::appController_neverRelaunchesACollectorThatRefusedToStart()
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

/// The SAPI plugin declares itself Ready inside setVoice and starts the next
/// queued utterance, so re-applying the selection on a Speaking stateChanged
/// cuts the line that is playing off mid-word.
void TtsServiceTests::tts_voiceIsOnlyReconfiguredWhileTheEngineIsReady()
{
    QVERIFY(mr::TtsService::voiceApplicableInState(int(QTextToSpeech::Ready)));
    QVERIFY(!mr::TtsService::voiceApplicableInState(int(QTextToSpeech::Speaking)));
    QVERIFY(!mr::TtsService::voiceApplicableInState(int(QTextToSpeech::Paused)));
    QVERIFY(!mr::TtsService::voiceApplicableInState(int(QTextToSpeech::Error)));
    QVERIFY(!mr::TtsService::voiceApplicableInState(int(QTextToSpeech::Synthesizing)));
}

/// Switching 播报 off stops the announcements the engine is saying, but a 试听
/// that is already playing answers a click and plays to its end (review V4-4).
/// On Qt's mock engine, which says a word every 100 ms and plays no sound.
void TtsServiceTests::tts_switchingAnnouncementsOffLetsAStartedPreviewFinish()
{
    mr::AppSettings settings;
    const bool wasEnabled = settings.ttsEnabled();
    const QString savedVoice = settings.ttsVoice();
    const QString savedFinished = settings.templateFinished();
    const auto restore = qScopeGuard([&settings, wasEnabled, savedVoice, savedFinished] {
        settings.setTtsEnabled(wasEnabled);
        settings.setTtsVoice(savedVoice);
        settings.setTemplateFinished(savedFinished);
    });
    const QString longLine = QStringLiteral("one two three four five six seven eight nine ten");
    settings.setTtsEnabled(true);
    settings.setTtsVoice(QString());
    settings.setTemplateFinished(longLine);

    mr::TtsService tts(&settings, nullptr, mr::TtsService::EngineMode::Mock);
    MR_REQUIRE_SILENT_SPEECH(&tts);
    auto *engine = tts.findChild<QTextToSpeech *>();
    QTRY_COMPARE(engine->state(), QTextToSpeech::Ready);

    // A 试听 is playing when 播报 goes off: it goes on to its end.
    tts.preview(QStringLiteral("finished"));
    QTRY_COMPARE(engine->state(), QTextToSpeech::Speaking);
    settings.setTtsEnabled(false);
    QTest::qWait(100);
    QCOMPARE(engine->state(), QTextToSpeech::Speaking);
    QTRY_COMPARE_WITH_TIMEOUT(engine->state(), QTextToSpeech::Ready, 5000);

    // An announcement is playing: it stops at once.
    settings.setTtsEnabled(true);
    tts.announceText(QStringLiteral("entered"), longLine);
    QTRY_COMPARE(engine->state(), QTextToSpeech::Speaking);
    settings.setTtsEnabled(false);
    QTest::qWait(50);
    QCOMPARE(engine->state(), QTextToSpeech::Ready);

    // An announcement waits behind the 试听 inside the engine, which cannot drop
    // it alone: the announcements are what switching off is for, so it stops.
    settings.setTtsEnabled(true);
    tts.preview(QStringLiteral("finished"));
    tts.announceText(QStringLiteral("entered"), longLine);
    QTRY_COMPARE(engine->state(), QTextToSpeech::Speaking);
    settings.setTtsEnabled(false);
    QTest::qWait(50);
    QCOMPARE(engine->state(), QTextToSpeech::Ready);
}

/// A 试听 cuts off the line being said, as a click asks, but the run announcements
/// waiting behind it in the engine are said after it, as on the online route
/// (review 2026-12-16, 4.2): QTextToSpeech::say() drops everything the engine holds.
void TtsServiceTests::tts_aPreviewKeepsTheAnnouncementsWaitingBehindIt()
{
    mr::AppSettings settings;
    const bool wasEnabled = settings.ttsEnabled();
    const QString savedVoice = settings.ttsVoice();
    const QString savedFinished = settings.templateFinished();
    const auto restore = qScopeGuard([&settings, wasEnabled, savedVoice, savedFinished] {
        settings.setTtsEnabled(wasEnabled);
        settings.setTtsVoice(savedVoice);
        settings.setTemplateFinished(savedFinished);
    });
    settings.setTtsEnabled(true);
    settings.setTtsVoice(QString());
    settings.setTemplateFinished(QStringLiteral("preview line"));

    mr::TtsService tts(&settings, nullptr, mr::TtsService::EngineMode::Mock);
    MR_REQUIRE_SILENT_SPEECH(&tts);
    auto *engine = tts.findChild<QTextToSpeech *>();
    QTRY_COMPARE(engine->state(), QTextToSpeech::Ready);
    QStringList words;
    connect(engine, &QTextToSpeech::sayingWord, &tts,
            [&words](const QString &word, qsizetype, qsizetype, qsizetype) { words.append(word); });

    tts.announceText(QStringLiteral("matched"), QStringLiteral("alpha one two three"));
    tts.announceText(QStringLiteral("entered"), QStringLiteral("bravo four five"));
    QTRY_COMPARE(engine->state(), QTextToSpeech::Speaking);
    tts.preview(QStringLiteral("finished"));
    QTRY_VERIFY_WITH_TIMEOUT(words.contains(QStringLiteral("five")), 5000);
    QVERIFY2(words.indexOf(QStringLiteral("preview")) >= 0
                 && words.indexOf(QStringLiteral("preview")) < words.indexOf(QStringLiteral("bravo")),
             qPrintable(words.join(QLatin1Char(' '))));
    QTRY_COMPARE_WITH_TIMEOUT(engine->state(), QTextToSpeech::Ready, 5000);
    // Said once: nothing is put back twice.
    QCOMPARE(words.count(QStringLiteral("bravo")), 1);
}

namespace {

QList<mr::TtsService::VoiceEntry> sampleVoices()
{
    return {
        {.name=QStringLiteral("Microsoft David Desktop"), .locale=QLocale(QLocale::English, QLocale::UnitedStates),
         .gender=QVoice::Male},
        {.name=QStringLiteral("Microsoft Huihui Desktop"), .locale=QLocale(QLocale::Chinese, QLocale::China),
         .gender=QVoice::Female},
        {.name=QStringLiteral("Microsoft Hanhan Desktop"), .locale=QLocale(QLocale::Chinese, QLocale::Taiwan),
         .gender=QVoice::Female},
        {.name=QStringLiteral("Microsoft Kangkang Desktop"), .locale=QLocale(QLocale::Chinese, QLocale::China),
         .gender=QVoice::Male},
        {.name=QStringLiteral("Neutral"), .locale=QLocale(QLocale::Chinese, QLocale::China), .gender=QVoice::Unknown},
    };
}

} // namespace

/// Settings · 播报 lists the machine's voices with the Chinese ones on top - the
/// mainland's first, then Chinese of other territories - each with an id the
/// choice is stored under. (The interface language decides the language on top;
/// LanguageManagerTests covers the others.)
void TtsServiceTests::voices_areListedChineseFirstWithReadableLabels()
{
    const auto ordered = mr::TtsService::orderVoices(sampleVoices());
    QStringList names;
    for (const auto &voice : ordered)
        names.append(voice.name);
    QCOMPARE(names, (QStringList{QStringLiteral("Microsoft Huihui Desktop"),
                                 QStringLiteral("Microsoft Kangkang Desktop"),
                                 QStringLiteral("Neutral"),
                                 QStringLiteral("Microsoft Hanhan Desktop"),
                                 QStringLiteral("Microsoft David Desktop")}));

    const QVariantList rows = mr::TtsService::describeVoices(ordered);
    QCOMPARE(rows.size(), 5);
    const QVariantMap first = rows.first().toMap();
    QCOMPARE(first.value(QStringLiteral("id")).toString(),
             QStringLiteral("local:Microsoft Huihui Desktop"));
    QCOMPARE(first.value(QStringLiteral("name")).toString(),
             QStringLiteral("Microsoft Huihui Desktop"));
    QCOMPARE(first.value(QStringLiteral("label")).toString(),
             QString::fromUtf8("Microsoft Huihui Desktop（中文 · 女声）"));
    QCOMPARE(first.value(QStringLiteral("locale")).toString(), QStringLiteral("zh-CN"));
    QCOMPARE(first.value(QStringLiteral("provider")).toString(), QStringLiteral("local"));
    QCOMPARE(rows.at(1).toMap().value(QStringLiteral("label")).toString(),
             QString::fromUtf8("Microsoft Kangkang Desktop（中文 · 男声）"));
    // No gender: only the language is said.
    QCOMPARE(rows.at(2).toMap().value(QStringLiteral("label")).toString(),
             QString::fromUtf8("Neutral（中文）"));
    QCOMPARE(rows.at(4).toMap().value(QStringLiteral("label")).toString(),
             QString::fromUtf8("Microsoft David Desktop（英语 · 男声）"));
    // Chinese outside the mainland names its territory.
    QVERIFY(rows.at(3).toMap().value(QStringLiteral("label")).toString()
                .startsWith(QString::fromUtf8("Microsoft Hanhan Desktop（中文 · ")));
    QCOMPARE(mr::TtsService::localVoiceId(QStringLiteral("X")), QStringLiteral("local:X"));
}

/// Anything that does not name an installed local voice means "use today's
/// default" - never an error, never silence.
void TtsServiceTests::savedVoice_fallsBackToTheDefaultWhenItCannotBeUsed()
{
    const auto ordered = mr::TtsService::orderVoices(sampleVoices());
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("local:Microsoft Kangkang Desktop")), 1);
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("local:Microsoft David Desktop")), 4);
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QString()), -1);
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("local:")), -1);
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("local:Uninstalled Voice")), -1);
    // A bare name is not an id.
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("Microsoft Huihui Desktop")), -1);
    // An online voice is not a local one: the engine uses its default voice,
    // which is also what an online sentence falls back to.
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("azure:zh-CN-XiaoxiaoNeural")), -1);
    QCOMPARE(mr::TtsService::savedVoiceIndex(ordered, QStringLiteral("openai:alloy")), -1);
    QCOMPARE(mr::TtsService::savedVoiceIndex({}, QStringLiteral("local:Microsoft Huihui Desktop")), -1);
}

void TtsServiceTests::setVoice_persistsLocalChoicesAndIgnoresOtherProviders()
{
    mr::AppSettings settings;
    const QString saved = settings.ttsVoice();
    // Restored however the test ends: the INI is shared by the whole binary.
    const auto restore = qScopeGuard([&settings, saved] { settings.setTtsVoice(saved); });
    settings.setTtsVoice(QString());

    mr::TtsService service(&settings);
    // Ids of no known provider, and prefixes without a name, are not stored.
    service.setVoice(QStringLiteral("google:cmn-CN-Standard-A"));
    QCOMPARE(settings.ttsVoice(), QString());
    service.setVoice(QStringLiteral("azure:"));
    QCOMPARE(settings.ttsVoice(), QString());
    service.setVoice(QStringLiteral("local:"));
    QCOMPARE(settings.ttsVoice(), QString());

    // Online voices (P4b) are stored as chosen; the local engine keeps its
    // default voice, which is what an online sentence falls back to.
    service.setVoice(QStringLiteral("azure:zh-CN-XiaoxiaoNeural"));
    QCOMPARE(settings.ttsVoice(), QStringLiteral("azure:zh-CN-XiaoxiaoNeural"));
    QVERIFY(service.onlineVoiceSelected());
    // No Collector offers online speech here, so the id in use stays local.
    QVERIFY(!service.voiceId().startsWith(QStringLiteral("azure:")));
    service.setVoice(QStringLiteral("openai:alloy"));
    QCOMPARE(settings.ttsVoice(), QStringLiteral("openai:alloy"));
    service.setVoice(QString());
    QVERIFY(!service.onlineVoiceSelected());

    // A voice that is not installed is stored (it may come back) but not used.
    service.setVoice(QStringLiteral("local:Uninstalled Voice"));
    QCOMPARE(settings.ttsVoice(), QStringLiteral("local:Uninstalled Voice"));
    QVERIFY(service.voiceId() != QLatin1String("local:Uninstalled Voice"));
    QVERIFY(service.voiceName() != QLatin1String("Uninstalled Voice"));

    // With a real engine on this machine, a listed voice is actually switched to,
    // and clearing the choice goes back to the default. A machine without an
    // engine, or one whose voice list is still arriving, only runs the part above.
    const bool settled = QTest::qWaitFor(
        [&service] { return !service.voices().isEmpty() || !service.isAvailable(); }, 5000);
    if (settled && service.isAvailable() && !service.voices().isEmpty()) {
        const QVariantMap last = service.voices().constLast().toMap();
        const QString id = last.value(QStringLiteral("id")).toString();
        service.setVoice(id);
        QCOMPARE(settings.ttsVoice(), id);
        QTRY_COMPARE_WITH_TIMEOUT(service.voiceName(), last.value(QStringLiteral("name")).toString(), 3000);
        QCOMPARE(service.voiceId(), id);

        service.setVoice(QString());
        QCOMPARE(settings.ttsVoice(), QString());
        QTRY_VERIFY_WITH_TIMEOUT(!service.voiceId().isEmpty(), 3000);
        QVERIFY(service.voiceId().startsWith(QStringLiteral("local:")));
    }
}

void TtsServiceTests::appController_ignoresHeartbeats()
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

void TtsServiceTests::appController_asksToConfirmTheResultOfAFinishedMentorDuty()
{
    mr::AppSettings settings;
    settings.setConfirmPrompt(true);

    EventOnlyBackend backend;
    backend.setDashboard(10, 1400, 2000, 1);
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    QSignalSpy asked(&controller, &mr::AppController::resultConfirmationRequested);
    // Automatic questions and note prompts wait for the database identity the
    // start-up GetStatus verifies; let that answer land first, as it does live.
    QTRY_VERIFY_WITH_TIMEOUT(controller.recovery()->identityVerified(), 3000);

    // A run that really did end in a confirmed COMPLETED needs no question.
    backend.emitEvent(runFinishedEvent(QStringLiteral("COMPLETED"),
                                       freshRun(QStringLiteral("run-known"))));
    QTest::qWait(80);
    QCOMPARE(asked.count(), 0);

    // Left without the clear: finished, no observed result, pending_review.
    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                       freshRun(QStringLiteral("run-ask"), true)));
    QTRY_COMPARE_WITH_TIMEOUT(asked.count(), 1, 3000);
    QCOMPARE(asked.at(0).at(0).toMap().value(QStringLiteral("run_id")).toString(),
             QStringLiteral("run-ask"));

    // Asked once per run, never again on a replay.
    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                       freshRun(QStringLiteral("run-ask"), true)));
    QTest::qWait(80);
    QCOMPARE(asked.count(), 1);

    // A run that ended before this session started is history, not a question.
    QVariantMap old = freshRun(QStringLiteral("run-old"), true);
    old.insert(QStringLiteral("ended_at_utc"), QStringLiteral("2020-01-01T00:00:00.000Z"));
    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"), old));
    QTest::qWait(80);
    QCOMPARE(asked.count(), 1);

    // And the switch really switches it off.
    settings.setConfirmPrompt(false);
    backend.emitEvent(runFinishedEvent(QStringLiteral("UNKNOWN_FINAL_STATE"),
                                       freshRun(QStringLiteral("run-quiet"), true)));
    QTest::qWait(80);
    QCOMPARE(asked.count(), 1);
    settings.setConfirmPrompt(true);
}

/// A CN duty cleared in the duty reaches the Desktop as an ordinary run_finished
/// COMPLETED, not pending review (docs/protocol-profile-format.md §12). It is
/// announced with the 通关 line, the 心得 prompt follows when it is on, and the
/// result question - which is on here - is not asked.
void TtsServiceTests::appController_aClearedRunIsAnnouncedAsCompletedAndNoResultIsAsked()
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

/// A note saved before the start-up GetStatus has answered belongs to the
/// database that answer names: the first identity is not a change of database
/// (RecoveryController::setDatabasePath claims this process's earlier work for
/// it), so the save is adopted instead of being reported as 「记录库连接已变化」
/// (review P-4).
void TtsServiceTests::appController_aNoteSavedBeforeTheFirstStatusIsNotAScopeChange()
{
    mr::AppSettings settings;
    EventOnlyBackend backend;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    QSignalSpy saved(&controller, &mr::AppController::reflectionSaved);
    QSignalSpy failed(&controller, &mr::AppController::reflectionFailed);
    QVERIFY(!controller.recovery()->identityVerified());

    controller.saveReflection(QStringLiteral("run-early"), QStringLiteral("ok"),
                              QString::fromUtf8("开场前写下的笔记"), QString());

    QTRY_COMPARE_WITH_TIMEOUT(saved.count() + failed.count(), 1, 3000);
    QVERIFY2(failed.isEmpty(),
             failed.isEmpty() ? "" : qPrintable(failed.at(0).at(0).toString()));
    QCOMPARE(saved.at(0).at(0).toString(), QStringLiteral("run-early"));
    QVERIFY(controller.recovery()->identityVerified());
}

void TtsServiceTests::appController_confirmingSendsOneAuditedCorrection()
{
    mr::AppSettings settings;
    EventOnlyBackend backend;
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);

    backend.resetCounts();
    controller.resolveRunResult(QStringLiteral("run-ask"), 3, QStringLiteral("COMPLETED"),
                                QString::fromUtf8("用户确认通关"));
    QCOMPARE(backend.countOf(QStringLiteral("CorrectRun")), 1);

    const QJsonObject sent = backend.lastPayloadOf(QStringLiteral("CorrectRun"));
    QCOMPARE(sent.value(QStringLiteral("run_id")).toString(), QStringLiteral("run-ask"));
    QCOMPARE(sent.value(QStringLiteral("expected_revision")).toInt(), 3);
    QCOMPARE(sent.value(QStringLiteral("reason")).toString(),
             QString::fromUtf8("用户确认通关"));
    const QJsonObject changes = sent.value(QStringLiteral("changes")).toObject();
    // 通关 is the only thing that makes achievement_progress grow, and writing
    // the result is *also* what takes the run off the 待复核 list: CorrectRun
    // acknowledges pending_review even if the result is unchanged. The separate
    // acknowledgement action may send pending_review:false, but choosing an
    // outcome already carries that decision, so exactly one key is needed here.
    QCOMPARE(changes.keys(), QStringList{QStringLiteral("result")});
    QCOMPARE(changes.value(QStringLiteral("result")).toString(),
             QStringLiteral("COMPLETED"));

    // 未通关 uses the same path with the honest result.
    backend.resetCounts();
    controller.resolveRunResult(QStringLiteral("run-ask"), 3,
                                QStringLiteral("LEFT_OR_ABANDONED"),
                                QString::fromUtf8("用户确认未通关"));
    QCOMPARE(backend.lastPayloadOf(QStringLiteral("CorrectRun"))
                 .value(QStringLiteral("changes"))
                 .toObject()
                 .value(QStringLiteral("result"))
                 .toString(),
             QStringLiteral("LEFT_OR_ABANDONED"));

    // A correction with no reason is refused before it reaches the Collector.
    backend.resetCounts();
    QSignalSpy failures(&controller, &mr::AppController::mutationFailed);
    controller.resolveRunResult(QStringLiteral("run-ask"), 3, QStringLiteral("COMPLETED"),
                                QStringLiteral("   "));
    QCOMPARE(backend.countOf(QStringLiteral("CorrectRun")), 0);
    QCOMPARE(failures.count(), 1);
    QCOMPARE(failures.at(0).at(0).toString(), QStringLiteral("ERR_REASON_REQUIRED"));
}

void TtsServiceTests::mockBackend_refusesSettingPendingReviewTrue()
{
    // The fixture must enforce the same one-way acknowledgement as Collector:
    // pending_review:false is allowed, but only the state machine may set true.
    mr::MockBackend backend;

    // A run the fixture really does flag for review, so the accepted half can
    // also prove the flag clears without ever being sent.
    QJsonObject pendingFilter;
    pendingFilter.insert(QStringLiteral("pending_review"), true);

    QString runId;
    QString currentResult;
    int revision = -1;
    bool listed = false;
    backend.queryRuns(pendingFilter, 1, 1)
        ->whenDone(&backend, [&](bool ok, const QVariantMap &payload, const QString &,
                                 const QString &) {
            listed = ok;
            const QVariantList items = payload.value(QStringLiteral("items")).toList();
            if (items.isEmpty())
                return;
            const QVariantMap run = items.first().toMap();
            runId = run.value(QStringLiteral("run_id")).toString();
            revision = run.value(QStringLiteral("revision")).toInt();
            currentResult = run.value(QStringLiteral("result")).toString();
        });
    QTRY_VERIFY_WITH_TIMEOUT(listed, 3000);
    QVERIFY(!runId.isEmpty());

    // Also change the result so the refusal proves that an invalid review flag
    // cannot be bypassed by including another legitimate correction.
    const QString answer = currentResult == QLatin1String("COMPLETED")
                               ? QStringLiteral("LEFT_OR_ABANDONED")
                               : QStringLiteral("COMPLETED");
    QJsonObject changes;
    changes.insert(QStringLiteral("result"), answer);
    changes.insert(QStringLiteral("pending_review"), true);
    QJsonObject payload;
    payload.insert(QStringLiteral("run_id"), runId);
    payload.insert(QStringLiteral("expected_revision"), revision);
    payload.insert(QStringLiteral("reason"), QString::fromUtf8("用户确认通关"));
    payload.insert(QStringLiteral("changes"), changes);

    const mrtest::Answer refused = mrtest::ask(backend, QStringLiteral("CorrectRun"), payload);
    QVERIFY(refused.done);
    QVERIFY(!refused.ok);
    QCOMPARE(refused.code, QStringLiteral("ERR_BAD_REQUEST"));
    QVERIFY(refused.message.contains(QStringLiteral("pending_review")));

    // The same outcome correction without the forbidden true flag is accepted.
    changes.remove(QStringLiteral("pending_review"));
    bool corrected = false;
    backend.correctRun(runId, revision, changes, QString::fromUtf8("用户确认通关"))
        ->whenDone(&backend, [&](bool ok, const QVariantMap &reply, const QString &,
                                 const QString &) {
            corrected = ok;
            // CorrectRun is also the acknowledgement: 待复核 clears with it.
            QCOMPARE(reply.value(QStringLiteral("run"))
                         .toMap()
                         .value(QStringLiteral("pending_review"))
                         .toBool(),
                     false);
        });
    QTRY_VERIFY_WITH_TIMEOUT(corrected, 3000);
}

MR_DESKTOP_TEST_SUITE(TtsService)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    // Keep the developer's real desktop.ini untouched.
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    TtsServiceTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "TtsServiceTests.moc"
