// AppController and the result of a finished duty: the question asked once per run and queued while
// the dialog is busy, the audited CorrectRun an answer sends and its retry after a revision conflict,
// the revision a run_updated carries, a 心得 saved before the first status, and the mock backend
// refusing pending_review:true as the Collector does. The other AppController suites here are AppController*.

#include "DesktopTestRunner.h"
#include "LiveEventFixture.h"
#include "MockBackendTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "MockBackend.h"
#include "RecoveryController.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

namespace {
class AppControllerResultConfirmationTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void appController_queuesAResultQuestionRaisedWhileTheDialogIsBusy();
    void appController_dropsQueuedResultQuestionsWhenDisabled();
    void appController_retriesAResultConfirmationAfterARevisionConflict();
    void appController_adoptsTheRevisionARunUpdatedCarries();
    void appController_asksToConfirmTheResultOfAFinishedMentorDuty();
    void appController_aNoteSavedBeforeTheFirstStatusIsNotAScopeChange();
    void appController_confirmingSendsOneAuditedCorrection();
    void mockBackend_refusesSettingPendingReviewTrue();
};
} // namespace

/// The dialog drops a request that arrives while it is already showing one.
/// Marking the run as asked at emit time loses that question for good.
void AppControllerResultConfirmationTests::appController_queuesAResultQuestionRaisedWhileTheDialogIsBusy()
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

void AppControllerResultConfirmationTests::appController_dropsQueuedResultQuestionsWhenDisabled()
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
void AppControllerResultConfirmationTests::appController_retriesAResultConfirmationAfterARevisionConflict()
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
void AppControllerResultConfirmationTests::appController_adoptsTheRevisionARunUpdatedCarries()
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

void AppControllerResultConfirmationTests::appController_asksToConfirmTheResultOfAFinishedMentorDuty()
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

/// A note saved before the start-up GetStatus has answered belongs to the
/// database that answer names: the first identity is not a change of database
/// (RecoveryController::setDatabasePath claims this process's earlier work for
/// it), so the save is adopted instead of being reported as 「记录库连接已变化」
/// (review P-4).
void AppControllerResultConfirmationTests::appController_aNoteSavedBeforeTheFirstStatusIsNotAScopeChange()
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

void AppControllerResultConfirmationTests::appController_confirmingSendsOneAuditedCorrection()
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

void AppControllerResultConfirmationTests::mockBackend_refusesSettingPendingReviewTrue()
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

MR_DESKTOP_TEST_SUITE(AppControllerResultConfirmation)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    // Keep the developer's real desktop.ini untouched.
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    AppControllerResultConfirmationTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "AppControllerResultConfirmationTests.moc"
