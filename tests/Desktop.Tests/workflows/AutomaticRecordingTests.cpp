#include "DesktopTestRunner.h"
#include "TestCollectorGuard.h"
#include "AutomaticRecordingController.h"
#include "AppController.h"
#include "CollectorText.h"
#include "CollectorTextTestSupport.h"
#include "AutomaticRecordingTestSupport.h"
#include <QSignalSpy>
#include <QJsonArray>
#include <QGuiApplication>
#include <QTest>

namespace {
class AutomaticRecordingTests : public QObject
{
    Q_OBJECT
private slots:
    void recoveryProgressDefersCaptureActionsUntilFailure() {
        RecordingBackend b;
        b.capture["silent_reason"] = "MIDSTREAM";
        b.capture["midstream_suspected"] = true;
        b.capture["last_error_code"] = "ERR_INTERNAL";
        b.capture["state"] = "STARTING";
        b.capture["hint"] = QString::fromUtf8("请重新登录游戏。");
        b.capture["path_recovery"] = QJsonObject{{"state", "RECOVERING"}, {"attempts", 1}, {"retry_after_ms", 15000}};
        mr::AutomaticRecordingController c(&b);
        QSignalSpy alerts(&c, &mr::AutomaticRecordingController::incidentRaised);
        c.refresh();
        QCOMPARE(c.state(), QStringLiteral("recovering"));
        QVERIFY(c.recovering());
        QVERIFY(!c.blocked());
        QVERIFY(!c.pendingAlert());
        QVERIFY(!c.attention());
        QVERIFY(!c.retryAvailable());
        QCOMPARE(alerts.count(), 0);
        QVERIFY(c.message().contains(QStringLiteral("暂时无需操作")));
        QVERIFY(!c.message().contains(QStringLiteral("请重新登录")));

        b.capture["path_recovery"] = QJsonObject{{"state", "FAILED"}, {"attempts", 3}, {"retry_after_ms", 0}};
        c.refresh();
        QVERIFY(!c.recovering());
        QVERIFY(c.blocked());
        QCOMPARE(c.message(), QString::fromUtf8("请重新登录游戏。"));
        QCOMPARE(alerts.count(), 1);

        // cppcheck-suppress redundantAssignment ; the code under test reads it through the reference it holds
        b.capture["path_recovery"] = QJsonObject{{"state", "NONE"}, {"attempts", 0}, {"retry_after_ms", 0}};
        c.refresh();
        QVERIFY(c.blocked()); // NONE alone does not prove game data is readable.
        b.capture["silent_reason"] = "NONE";
        b.capture["midstream_suspected"] = false;
        b.capture["last_error_code"] = "NONE";
        b.capture["state"] = "RUNNING";
        c.refresh();
        QCOMPARE(c.state(), QStringLiteral("listening"));
        QVERIFY(!c.blocked());
    }
    void recoveryClearsAnEarlierCaptureIncidentWithoutANewPopup_data() {
        QTest::addColumn<bool>("settingsPending");
        QTest::newRow("normal-poll") << false;
        QTest::newRow("settings-pending") << true;
    }
    void recoveryClearsAnEarlierCaptureIncidentWithoutANewPopup() {
        QFETCH(bool, settingsPending);
        RecordingBackend b; b.capture["silent_reason"] = "MIDSTREAM";
        b.capture["npcap_installed"] = true;
        b.capture["hint"] = QStringLiteral("请重新登录游戏。");
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(c.pendingAlert());
        QSignalSpy alerts(&c, &mr::AutomaticRecordingController::incidentRaised);
        b.capture["path_recovery"] = QJsonObject{{"state", "RECOVERING"}};
        b.holdSettings = settingsPending;
        c.refresh();
        if (settingsPending) {
            QVERIFY(b.heldSettings);
            c.observeCapture(b.capture.toVariantMap());
        }
        QVERIFY(c.recovering());
        QVERIFY(!c.blocked());
        QVERIFY(!c.pendingAlert());
        QVERIFY(!c.message().contains(QStringLiteral("重新登录")));
        QCOMPARE(alerts.count(), 0);
        if (settingsPending)
            b.heldSettings->succeed(b.settings);
    }
    void aFailedRecoveryWithoutASilentVerdictCannotTurnGreen() {
        RecordingBackend b; b.capture["silent_reason"] = "NONE";
        b.capture["path_recovery"] = QJsonObject{{"state", "FAILED"}};
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(c.blocked());
        QVERIFY(c.message().contains(QStringLiteral("未能恢复读取")));
    }
    void recoveryRetainsIndependentPrerequisites_data() {
        QTest::addColumn<QString>("prerequisite");
        for (const auto &value : {"npcap", "profile", "game", "database"})
            QTest::newRow(value) << QString::fromLatin1(value);
    }
    void recoveryRetainsIndependentPrerequisites() {
        QFETCH(QString, prerequisite);
        RecordingBackend b;
        b.capture["path_recovery"] = QJsonObject{{"state", "RECOVERING"}};
        if (prerequisite == QLatin1String("npcap")) b.capture["npcap_installed"] = false;
        if (prerequisite == QLatin1String("profile")) b.capture["profile_status"] = "UNSUPPORTED_BUILD";
        if (prerequisite == QLatin1String("database")) b.capture["last_error_code"] = "ERR_DB_INTEGRITY";
        if (prerequisite == QLatin1String("game")) {
            b.capture["game_selection_required"] = true;
            b.capture["game_processes"] = QJsonArray{QJsonObject{{"process_id", 123}}};
        }
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(!c.recovering());
        QVERIFY(c.blocked() || c.state() == QLatin1String("choosing_game"));
    }
    void unknownRecoveryStatesRetainLegacySilence_data() {
        QTest::addColumn<QString>("recovery");
        for (const auto &value : {"", "NONE", "SOMETHING_NEW"})
            QTest::newRow(value[0] ? value : "old-collector") << QString::fromLatin1(value);
    }
    void unknownRecoveryStatesRetainLegacySilence() {
        QFETCH(QString, recovery);
        RecordingBackend b; b.capture["silent_reason"] = "MIDSTREAM";
        if (!recovery.isEmpty()) b.capture["path_recovery"] = QJsonObject{{"state", recovery}};
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(c.blocked());
        QVERIFY(!c.recovering());
        QVERIFY(c.message().contains(QStringLiteral("还没有收到可识别的游戏数据")));
        QVERIFY(!c.message().contains(QStringLiteral("重新登录")));
    }
    void recoveryBlocksCalibrationInputWithoutDispatchingDutyInstructions() {
        RecordingBackend b;
        b.capture["profile_status"] = "UNSUPPORTED_BUILD";
        b.capture["silent_reason"] = "MIDSTREAM";
        b.capture["calibration"] = QJsonObject{{"state", "OBSERVING"}};
        b.capture["path_recovery"] = QJsonObject{{"state", "RECOVERING"}};
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(c.recovering());
        QVERIFY(!c.calibrating());
        QVERIFY(!c.message().contains(QStringLiteral("请照常完成随机任务")));
        b.capture["path_recovery"] = QJsonObject{{"state", "FAILED"}};
        c.refresh();
        QVERIFY(c.blocked());
        // cppcheck-suppress redundantAssignment ; the code under test reads it through the reference it holds
        b.capture["path_recovery"] = QJsonObject{{"state", "NONE"}};
        b.capture["silent_reason"] = "NONE";
        c.refresh();
        QVERIFY(c.calibrating());
    }
    void recoveryProgressHidesCachedInitializationRetry() {
        RecordingBackend b;
        b.settings["follow_game"] = false;
        b.failWrite = true;
        b.capture["profile_status"] = "UNSUPPORTED_BUILD";
        b.capture["silent_reason"] = "MIDSTREAM";
        b.capture["calibration"] = QJsonObject{{"state", "OBSERVING"}};
        b.capture["path_recovery"] = QJsonObject{{"state", "RECOVERING"}};
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(c.recovering());
        QVERIFY(!c.retryAvailable());
        QVERIFY(!c.attention());
        b.capture["path_recovery"] = QJsonObject{{"state", "FAILED"}};
        c.refresh();
        QVERIFY(!c.recovering());
        QVERIFY(c.retryAvailable()); // The cached initialization error was retained.
    }
    void noGameHasNoPopup() {
        RecordingBackend b; b.capture["ffxiv_running"] = false; b.capture["profile_status"] = "NONE";
        mr::AutomaticRecordingController c(&b); QSignalSpy alerts(&c, &mr::AutomaticRecordingController::incidentRaised);
        c.refresh(); QCOMPARE(c.state(), "waiting"); QCOMPARE(alerts.count(), 0); QVERIFY(!c.pendingAlert());
    }
    void recordingPollAndPageShareTheSameGameFacts() {
        RecordingBackend b;
        b.capture["ffxiv_running"] = false;
        b.capture["profile_status"] = "NONE";
        mr::AppController app(&b, nullptr);
        QVERIFY(!app.ffxivRunning());

        b.capture["ffxiv_running"] = true;
        b.capture["profile_status"] = "UNSUPPORTED_BUILD";
        app.recording()->refresh();
        QVERIFY(app.recording()->blocked());
        QVERIFY(app.ffxivRunning());
        QCOMPARE(app.captureProfileStatus(), QStringLiteral("UNSUPPORTED_BUILD"));

        b.capture["ffxiv_running"] = false;
        app.recording()->refresh();
        QVERIFY(!app.ffxivRunning());
        QVERIFY(!app.recording()->blocked());
        QVERIFY(!app.recording()->pendingAlert());
        QCOMPARE(app.recording()->state(), QStringLiteral("waiting"));
    }
    void oldPageStatusCannotOverwriteANewerRecordingPoll() {
        RecordingBackend b;
        b.capture["ffxiv_running"] = false;
        mr::AppController app(&b, nullptr);
        const auto oldCapture = b.capture;
        b.holdStatus = true;
        app.refreshStatus();
        auto *old = b.held;
        QVERIFY(old);
        b.capture["ffxiv_running"] = true;
        b.capture["profile_status"] = "UNSUPPORTED_BUILD";
        app.recording()->refresh();
        old->succeed({{"capture", oldCapture}, {"game", b.game}});
        QVERIFY(app.ffxivRunning());
        QVERIFY(app.recording()->blocked());
    }
    void oldRecordingPollCannotResurrectAClosedGameIncident() {
        RecordingBackend b;
        b.capture["profile_status"] = "NONE";
        mr::AppController app(&b, nullptr);
        b.holdStatus = true;
        app.recording()->refresh();
        auto *old = b.held;
        QVERIFY(old);
        const auto oldCapture = b.capture;
        b.capture["ffxiv_running"] = false;
        app.applyFormalCaptureStatus(b.capture.toVariantMap());
        old->succeed({{"capture", oldCapture}, {"game", b.game}, {"warnings", QJsonArray{"stale"}}});
        QVERIFY(app.collectorWarnings().isEmpty());
        QVERIFY(!app.ffxivRunning());
        QVERIFY(!app.recording()->blocked());
        QVERIFY(!app.recording()->pendingAlert());
        QCOMPARE(app.recording()->state(), QStringLiteral("waiting"));
    }
    void recordingPollPublishesAndClearsTheTemporarySignatureWarning() {
        RecordingBackend b;
        mr::AppController app(&b, nullptr);
        b.holdStatus = true;
        app.refreshStatus();
        auto *old = b.held;
        QVERIFY(old);

        const auto ref = mr::collector_text::textRef("capture.oodle.temporary_signature_paused");
        b.warnings = QJsonArray{"fallback"};
        b.warningRefs = QJsonArray{QJsonObject::fromVariantMap(ref)};
        app.recording()->refresh();
        const QVariantList expected{mr::collector_text::render(ref, QStringLiteral("fallback"))};
        QCOMPARE(app.collectorWarnings(), expected);
        QCOMPARE(app.collectorStatus().value("warning_refs").toList(), b.warningRefs.toVariantList());
        old->succeed({{"capture", b.capture}, {"warnings", QJsonArray{"old"}}});
        QCOMPARE(app.collectorWarnings(), expected);

        // A failed status read cannot disprove the last poll. A successful
        // legacy answer without refs can, and must not reuse the old key.
        // cppcheck-suppress redundantAssignment ; the code under test reads it through the reference it holds
        b.holdStatus = true;
        app.refreshStatus();
        b.held->fail("ERR_TIMEOUT", "timeout");
        QCOMPARE(app.collectorWarnings(), expected);
        // cppcheck-suppress redundantAssignment ; the code under test reads it through the reference it holds
        b.warnings = QJsonArray{"legacy"};
        b.warningRefs = {};
        app.recording()->refresh();
        QCOMPARE(app.collectorWarnings(), QVariantList{QStringLiteral("legacy")});
        // cppcheck-suppress redundantAssignment ; the code under test reads it through the reference it holds
        b.warnings = {};
        app.recording()->refresh();
        QVERIFY(app.collectorWarnings().isEmpty());
    }
    void oldConnectionStatusCannotReplaceTheReconnectedGame() {
        RecordingBackend b;
        b.capture["ffxiv_running"] = false;
        mr::AppController app(&b, nullptr);
        const auto oldCapture = b.capture;
        b.holdStatus = true;
        app.refreshStatus();
        auto *old = b.held;
        QVERIFY(old);
        b.capture["ffxiv_running"] = true;
        b.capture["profile_status"] = "UNSUPPORTED_BUILD";
        b.reconnect();
        old->succeed({{"capture", oldCapture}, {"game", b.game}});
        QVERIFY(app.ffxivRunning());
        QVERIFY(app.recording()->blocked());
    }
    void staleCaptureDoesNotDiscardUnrelatedStatusInformation() {
        RecordingBackend b;
        b.capture["ffxiv_running"] = false;
        mr::AppController app(&b, nullptr);
        const auto oldCapture = b.capture;
        b.holdStatus = true;
        app.refreshStatus();
        auto *old = b.held;
        b.capture["ffxiv_running"] = true;
        app.recording()->refresh();
        old->succeed({{"capture", oldCapture}, {"update", QJsonObject{{"state", "checking"}}}});
        QVERIFY(app.ffxivRunning());
        QCOMPARE(app.collectorStatus().value("update").toMap().value("state").toString(),
                 QStringLiteral("checking"));
    }
    void externalObservationDoesNotReleasePendingInitialization() {
        RecordingBackend b;
        mr::AppController app(&b, nullptr);
        b.calls.clear();
        b.holdSettings = true;
        app.recording()->refresh();
        QVERIFY(b.heldSettings);
        app.applyFormalCaptureStatus(b.capture.toVariantMap());
        app.recording()->refresh();
        QCOMPARE(b.calls.count(QStringLiteral("GetCaptureSettings")), 1);
        b.heldSettings->succeed(b.settings);
        QCOMPARE(app.recording()->state(), QStringLiteral("listening"));
    }
    void aNullRunningFactCannotClearAnIncident() {
        RecordingBackend b;
        b.capture["profile_status"] = "NONE";
        mr::AppController app(&b, nullptr);
        app.recording()->refresh();
        QVERIFY(app.recording()->blocked());
        b.capture["ffxiv_running"] = QJsonValue::Null;
        app.applyFormalCaptureStatus(b.capture.toVariantMap());
        app.refreshStatus();
        QVERIFY(app.ffxivRunning());
        QVERIFY(app.recording()->blocked());
    }
    void unreadablePathDoesNotAlternateBetweenPathAndRegionIncidents_data() {
        QTest::addColumn<QString>("region");
        QTest::newRow("unknown") << QStringLiteral("UNKNOWN");
        QTest::newRow("cn override") << QStringLiteral("CN");
        QTest::newRow("global override") << QStringLiteral("GLOBAL");
    }
    void unreadablePathDoesNotAlternateBetweenPathAndRegionIncidents() {
        QFETCH(QString, region);
        RecordingBackend b;
        b.capture["region"] = region;
        b.capture["game_build"] = QJsonValue::Null;
        b.capture["profile_status"] = "NONE";
        b.game["install_path_readable"] = false;
        mr::AppController app(&b, nullptr);
        app.recording()->refresh();
        QVERIFY(app.recording()->message().contains(QStringLiteral("找不到游戏的安装位置")));
        app.recording()->acknowledge();
        QSignalSpy alerts(app.recording(), &mr::AutomaticRecordingController::incidentRaised);
        app.refreshStatus();
        app.applyFormalCaptureStatus(b.capture.toVariantMap());
        app.recording()->refresh();
        QCOMPARE(alerts.count(), 0);
        QVERIFY(!app.recording()->pendingAlert());
        QVERIFY(app.recording()->message().contains(QStringLiteral("找不到游戏的安装位置")));
    }
    void lateFormalCommandCannotResurrectClosedGame_data() {
        QTest::addColumn<bool>("stopping");
        QTest::newRow("stop") << true;
        QTest::newRow("start") << false;
    }
    void lateFormalCommandCannotResurrectClosedGame() {
        QFETCH(bool, stopping);
        RecordingBackend b;
        b.capture["state"] = stopping ? "RUNNING" : "STOPPED";
        mr::AppController app(&b, nullptr);
        app.setMaintainerToolsVisible(true);
        b.holdFormalType = stopping ? QStringLiteral("StopCapture") : QStringLiteral("StartCapture");
        app.toggleCapture();
        QVERIFY(b.heldFormal);
        const auto oldCapture = b.capture;
        b.capture["ffxiv_running"] = false;
        b.capture["state"] = "STOPPED";
        app.applyFormalCaptureStatus(b.capture.toVariantMap());
        bool resurrected = false;
        connect(&app, &mr::AppController::statusChanged, &app, [&] {
            resurrected = resurrected || app.ffxivRunning();
        });
        b.heldFormal->succeed(oldCapture);
        QVERIFY(!resurrected);
        QVERIFY(!app.ffxivRunning());
    }
    void unknownRegionNamesTheActualRecoverySetting() {
        RecordingBackend b;
        b.capture["region"] = "UNKNOWN";
        b.capture["game_build"] = "2026.09.15.0000.0000";
        b.capture["profile_status"] = "NONE";
        mr::AutomaticRecordingController c(&b);
        c.refresh();
        QVERIFY(c.blocked());
        QVERIFY(c.message().contains(QStringLiteral("区服")));
        QVERIFY(c.message().contains(QStringLiteral("设置 → 通用")));
        QVERIFY(!c.message().contains(QStringLiteral("支持文件")));
        QVERIFY(!b.calls.contains(QStringLiteral("StartCaptureValidation")));
    }
    // The Collector also reports an unknown region when a manual region choice made
    // for another client contradicts this client's install path. The blocked
    // reason is then its own sentence, which says why and where to fix it; the
    // generic one stays for an install path without a region mark.
    // With no region chosen, the path/program-file contradiction has its own
    // sentence (audit 2026-12-02, F1 A2a-2), handled the same way.
    void unknownRegionFromAMismatchedOverrideSaysWhy_data() {
        QTest::addColumn<bool>("withRefs");
        QTest::addColumn<QByteArray>("key");
        const QByteArray chosen("capture.game.region_override_mismatch");
        const QByteArray none("capture.game.region_path_executable_mismatch");
        QTest::newRow("warning_refs") << true << chosen;
        QTest::newRow("older collector: warnings only") << false << chosen;
        QTest::newRow("no region chosen: warning_refs") << true << none;
        QTest::newRow("no region chosen: warnings only") << false << none;
    }
    void unknownRegionFromAMismatchedOverrideSaysWhy() {
        QFETCH(bool, withRefs);
        QFETCH(QByteArray, key);
        const QVariantMap ref = mr::collector_text::textRef(key.constData());
        const QString chinese = mr::collector_text::chinese(ref);
        QVERIFY2(!chinese.isEmpty(), key.constData());
        if (key.endsWith("override_mismatch"))
            QVERIFY(chinese.contains(QString::fromUtf8("手动指定的区服")));
        else
            QVERIFY(!chinese.contains(QString::fromUtf8("手动指定的区服")));
        RecordingBackend b;
        b.capture["region"] = "UNKNOWN";
        b.capture["game_build"] = "2026.09.15.0000.0000";
        b.capture["profile_status"] = "NONE";
        b.warnings = QJsonArray{QString::fromUtf8("另一条与区服无关的提示。"), chinese};
        if (withRefs)
            b.warningRefs = QJsonArray{QJsonObject{{"key", "status.unrelated_for_test"}},
                                       QJsonObject::fromVariantMap(ref)};
        mr::AutomaticRecordingController c(&b);
        c.refresh();
        QVERIFY(c.blocked());
        QCOMPARE(c.message(), mr::collector_text::render(ref, chinese));
        // Never the selector hint: with no region chosen, choosing one is refused.
        QVERIFY(!c.message().contains(QStringLiteral("设置 → 通用")));
        // Fixed (the warning gone, the region still unknown for another reason):
        // back to the generic sentence.
        b.warnings = {};
        b.warningRefs = {};
        c.refresh();
        QVERIFY(c.message().contains(QStringLiteral("设置 → 通用")));
        QVERIFY(c.message() != mr::collector_text::render(ref, chinese));
    }
    void unknownBuildIsNotReportedAsAnUnsupportedBuild() {
        RecordingBackend b;
        b.capture["region"] = "CN";
        b.capture["game_build"] = QJsonValue::Null;
        b.capture["profile_status"] = "NONE";
        mr::AutomaticRecordingController c(&b);
        c.refresh();
        QVERIFY(c.blocked());
        QVERIFY(c.message().contains(QStringLiteral("无法读取游戏版本")));
        QVERIFY(!c.message().contains(QStringLiteral("支持文件")));
    }
    void confirmedRegionSaveRechecksCaptureWithoutStartingValidation() {
        RecordingBackend b;
        b.settings["region_override"] = QJsonValue::Null;
        mr::AppController app(&b, nullptr);
        b.holdWrites = true;
        app.updateCaptureSetting(QStringLiteral("region_override"), QStringLiteral("CN"));
        QTRY_COMPARE(b.heldWrites.size(), 1);
        b.calls.clear();
        b.completeWrite(0);
        QCOMPARE(b.writes.last(), QJsonObject({{"region_override", "CN"}}));
        QVERIFY(b.calls.contains(QStringLiteral("GetStatus")));
        QVERIFY(!b.calls.contains(QStringLiteral("StartCaptureValidation")));
        QVERIFY(!b.calls.contains(QStringLiteral("StartCapture")));
    }
    void refusedRegionSaveRestoresTheSettingAndKeepsTheErrorVisible() {
        RecordingBackend b;
        b.settings["region_override"] = QJsonValue::Null;
        mr::AppController app(&b, nullptr);
        b.failWrite = true;
        app.updateCaptureSetting(QStringLiteral("region_override"), QStringLiteral("CN"));
        QTRY_VERIFY(!b.writes.isEmpty());
        QVERIFY(app.captureSettings().value("region_override").isNull());
        QVERIFY(!app.captureSettingsError().isEmpty());
        QVERIFY(!b.calls.contains(QStringLiteral("StartCaptureValidation")));
    }
    void incidentAcknowledgementRecoveryAndNewSession() {
        RecordingBackend b; b.capture["profile_status"] = "NONE";
        mr::AutomaticRecordingController c(&b); QSignalSpy alerts(&c, &mr::AutomaticRecordingController::incidentRaised);
        c.refresh(); QVERIFY(c.blocked()); QVERIFY(c.pendingAlert()); QCOMPARE(alerts.count(), 1);
        c.acknowledge(); c.refresh(); QVERIFY(c.blocked()); QVERIFY(!c.pendingAlert()); QCOMPARE(alerts.count(), 1);
        b.capture["profile_status"] = "VERIFIED"; c.refresh(); QCOMPARE(c.state(), "listening"); QVERIFY(!c.pendingAlert());
        b.capture.insert("profile_status", "NONE"); c.refresh(); QCOMPARE(alerts.count(), 2);
        b.capture["ffxiv_process_id"] = 456; c.refresh(); QCOMPARE(alerts.count(), 3);
    }
    void unreadableInstallPathIsNamedInsteadOfAProfileMismatch() {
        RecordingBackend b; b.capture["profile_status"] = "NONE"; b.game["install_path_readable"] = false;
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(c.blocked()); QVERIFY(c.message().contains(QStringLiteral("找不到游戏的安装位置")));
        b.game["install_path_readable"] = true; c.refresh();
        QVERIFY(c.blocked()); QVERIFY(c.message().contains(QStringLiteral("适用于当前游戏版本的支持文件")));
    }
    void deferredFaultClearsOnlyOnConfirmedRecovery() {
        RecordingBackend b; b.capture["profile_status"] = "NONE"; mr::AutomaticRecordingController c(&b);
        c.refresh(); QVERIFY(c.pendingAlert());
        b.capture.remove("ffxiv_running"); c.refresh(); QVERIFY(c.blocked()); QVERIFY(c.pendingAlert());
        b.capture["ffxiv_running"] = false; c.refresh(); QVERIFY(!c.pendingAlert()); QVERIFY(!c.blocked());
    }
    void candidateDoesNotBlockVerified() {
        RecordingBackend b; mr::AutomaticRecordingController c(&b); c.refresh(); QCOMPARE(c.state(), "listening");
        QVERIFY(!c.blocked()); QVERIFY(!b.calls.contains("StartCaptureValidation"));
    }
    // Audit 2026-12-06, I1-2: a screenshot run against the real backend shares the player's
    // Collector. Its recording poll reads and projects, but never stops the 采证 round running
    // there nor switches follow-the-game back on, not even on 重试自动记录.
    void anObserveOnlyControllerNeverWritesToTheCollector() {
        RecordingBackend b; b.settings["follow_game"] = false;
        b.validation = QJsonObject{{"active", true}, {"state", "RECORDING"}};
        mr::AutomaticRecordingController c(&b); c.setObserveOnly(true);
        c.refresh(); c.retry();
        QVERIFY(b.calls.contains("GetCaptureValidationStatus")); QVERIFY(b.calls.contains("GetStatus"));
        QVERIFY(!b.calls.contains("UpdateCaptureSettings")); QVERIFY(!b.calls.contains("StopCaptureValidation"));
        QVERIFY(c.state() != "listening");
        // The same controller without the flag writes both, as it always has.
        RecordingBackend writer; writer.settings["follow_game"] = false;
        writer.validation = QJsonObject{{"active", true}, {"state", "RECORDING"}};
        mr::AutomaticRecordingController normal(&writer); normal.refresh();
        QVERIFY(writer.calls.contains("UpdateCaptureSettings")); QVERIFY(writer.calls.contains("StopCaptureValidation"));
    }
    // Audit 2026-12-06, K4-2: DEGRADED is a running capture that has dropped something this session;
    // its drop counters are cumulative, so it stays DEGRADED while it keeps recording. It is listening,
    // never 「正在启动自动记录服务」 for the rest of the session.
    void aDegradedCaptureIsListening() {
        RecordingBackend b; b.capture["state"] = "DEGRADED"; mr::AutomaticRecordingController c(&b);
        c.refresh(); QCOMPARE(c.state(), "listening");
        QVERIFY(!c.message().contains(QString::fromUtf8("正在启动")));
        QVERIFY(!c.blocked()); QVERIFY(!c.attention());
    }
    void restoresOnlyFollowAndConfirmsReply() {
        RecordingBackend b; b.settings["follow_game"] = false;
        const auto candidate = b.settings["candidate_validation_enabled"];
        const auto whitelist = b.settings["research_payload_opcodes"];
        mr::AutomaticRecordingController c(&b); c.refresh(); c.refresh();
        QCOMPARE(b.writes.size(), 1); QCOMPARE(b.writes.first(), QJsonObject({{"follow_game", true}}));
        QCOMPARE(b.settings["candidate_validation_enabled"], candidate); QCOMPARE(b.settings["research_payload_opcodes"], whitelist);
        QCOMPARE(c.state(), "listening");
        b.settings["follow_game"] = false; c.refresh(); QVERIFY(c.blocked()); QCOMPARE(b.writes.size(), 1);
        c.retry(); QCOMPARE(b.writes.size(), 2); QCOMPARE(c.state(), "listening");
    }
    void failedWriteDoesNotLoopAndExternalRecoveryWorks() {
        RecordingBackend b; b.settings["follow_game"] = false; b.failWrite = true;
        mr::AutomaticRecordingController c(&b); c.refresh(); c.refresh();
        QVERIFY(c.blocked()); QVERIFY(c.retryAvailable()); QCOMPARE(b.writes.size(), 1);
        b.settings["follow_game"] = true; c.refresh(); QCOMPARE(c.state(), "listening"); QVERIFY(!c.retryAvailable());
    }
    void validationStopFailureRecoveryAndSafeStop() {
        RecordingBackend b; b.validation["active"] = true; b.failStop = true;
        mr::AutomaticRecordingController c(&b); c.refresh(); c.refresh();
        QVERIFY(c.blocked()); QCOMPARE(b.calls.count("StopCaptureValidation"), 1);
        b.validation["active"] = false; c.refresh(); QCOMPARE(c.state(), "listening");
        b.validation.insert("active", true); b.failStop = false; c.retry();
        QCOMPARE(c.state(), "listening"); QCOMPARE(b.calls.count("StopCaptureValidation"), 2);
    }
    void explicitObservationPausesMutationsButLegacyCleanupStillWorks() {
        RecordingBackend b;
        mr::AutomaticRecordingController c(&b);
        c.setUserObservation(true);
        b.validation["active"] = true;
        b.validation["state"] = "RECORDING";
        const qsizetype calls = b.calls.size();
        c.refresh(); c.retry(); b.reconnect();
        QCOMPARE(c.state(), "observing");
        QCOMPARE(b.calls.size(), calls);
        QCOMPARE(b.calls.count("StopCaptureValidation"), 0);
        // 显式所有权释放后，原有清理遗留验证工具的初始化契约继续有效。
        c.setUserObservation(false);
        QCOMPARE(b.calls.count("StopCaptureValidation"), 1);
        QCOMPARE(c.state(), "listening");
    }
    void lateAutomaticSnapshotCannotOverwriteExplicitObservation() {
        RecordingBackend b; b.holdStatus = true;
        mr::AutomaticRecordingController c(&b); c.refresh();
        auto *old = b.held; QVERIFY(old);
        c.setUserObservation(true);
        old->succeed({{"capture", b.capture}});
        QCOMPARE(c.state(), "observing");
        QVERIFY(!c.blocked());
    }
    void acceptedStopDrainsWithoutFailureOrRepeatedStop() {
        RecordingBackend b; b.validation["active"] = true; b.validation["state"] = "RECORDING";
        b.drainStop = true;
        mr::AutomaticRecordingController c(&b); QSignalSpy alerts(&c, &mr::AutomaticRecordingController::incidentRaised);
        c.refresh(); QCOMPARE(c.state(), "checking"); QVERIFY(!c.retryAvailable()); QVERIFY(!c.blocked());
        c.refresh(); QCOMPARE(c.state(), "checking"); QCOMPARE(b.calls.count("StopCaptureValidation"), 1);
        QCOMPARE(alerts.count(), 0);
        b.validation["active"] = false; b.validation["state"] = "COMPLETED"; c.refresh();
        QCOMPARE(c.state(), "listening"); QCOMPARE(b.calls.count("StopCaptureValidation"), 1);
    }
    void pendingStopImmediatelyRemovesListeningStatus() {
        RecordingBackend b; mr::AutomaticRecordingController c(&b); c.refresh();
        QCOMPARE(c.state(), "listening");
        b.validation["active"] = true; b.holdStop = true; c.refresh();
        QCOMPARE(c.state(), "checking"); QVERIFY(b.held);
        b.validation["active"] = false; b.held->succeed(b.validation);
        QCOMPARE(c.state(), "listening");
    }
    void staleConnectionCannotRecoverCurrentIncident() {
        RecordingBackend b; b.holdStatus = true; mr::AutomaticRecordingController c(&b);
        c.refresh(); auto *old = b.held; QVERIFY(old);
        b.capture["profile_status"] = "NONE"; b.reconnect(); QVERIFY(c.blocked());
        old->succeed({{"capture", QJsonObject{{"ffxiv_running", false}}}});
        QVERIFY(c.blocked()); QVERIFY(c.pendingAlert());
    }
    void auxiliaryFailureNeverHidesConfirmedProtocolBlocker() {
        RecordingBackend b; b.failSettings = true; b.capture["profile_status"] = "NONE";
        mr::AutomaticRecordingController c(&b); c.refresh(); QVERIFY(c.blocked());
        b.capture["profile_status"] = "VERIFIED"; c.refresh(); QVERIFY(c.blocked());
        b.failSettings = false; c.refresh(); QCOMPARE(c.state(), "listening");
    }
    // ---------------------------------------------------------------- polling --
    // Three requests every two seconds while the game is not running is wasted
    // traffic: nothing they read can change until the game starts.
    void pollingBacksOffWhileTheGameIsNotRunning() {
        RecordingBackend b; b.capture["ffxiv_running"] = false;
        mr::AutomaticRecordingController c(&b);
        QCOMPARE(c.pollIntervalMs(), mr::AutomaticRecordingController::kActivePollMs);
        c.refresh();
        QCOMPARE(c.state(), "waiting");
        QCOMPARE(c.pollIntervalMs(), mr::AutomaticRecordingController::kIdlePollMs);

        // A status that says the game is running brings the fast period back.
        b.capture["ffxiv_running"] = true; c.refresh();
        QCOMPARE(c.state(), "listening");
        QCOMPARE(c.pollIntervalMs(), mr::AutomaticRecordingController::kActivePollMs);

        // So does a reconnect, before any observation: nothing may be assumed
        // about the game across a connection change.
        b.capture.insert("ffxiv_running", false); c.refresh();
        QCOMPARE(c.pollIntervalMs(), mr::AutomaticRecordingController::kIdlePollMs);
        b.holdStatus = true; b.reconnect();
        QCOMPARE(c.pollIntervalMs(), mr::AutomaticRecordingController::kActivePollMs);
    }

    // While the game runs and both prerequisites were just confirmed, the poll (and a
    // status event) reads the status alone: follow-the-game and the validation tool are
    // read again only after kPrerequisiteRecheckMs, or at once on an explicit refresh.
    void aSteadyPollReadsOnlyTheStatus() {
        RecordingBackend b; mr::AutomaticRecordingController c(&b);
        c.refresh(); QCOMPARE(c.state(), "listening");
        b.calls.clear();
        c.poll(); c.poll();
        QCOMPARE(b.calls, (QStringList{"GetStatus", "GetStatus"}));
        QCOMPARE(c.state(), "listening");
        c.refresh();
        QVERIFY(b.calls.contains("GetCaptureSettings")); QVERIFY(b.calls.contains("GetCaptureValidationStatus"));

        // What was not confirmed is read on every poll.
        b.failSettings = true; c.refresh(); b.calls.clear();
        c.poll();
        QVERIFY(b.calls.contains("GetCaptureSettings"));
    }

    // A refresh asked for while a full read is under way voids what that read confirms:
    // it may have read the settings before the change the refresh is about. The full read
    // that follows it reads them again, and only that one stands for the poll.
    void aRefreshDuringACheckKeepsItFromStandingForThePoll() {
        RecordingBackend b; b.holdSettings = true; mr::AutomaticRecordingController c(&b);
        c.refresh(); QVERIFY(b.heldSettings);
        b.settings["follow_game"] = false;
        c.refresh();
        b.calls.clear();
        b.heldSettings->succeed(QJsonObject{{"follow_game", true}});
        QVERIFY2(b.calls.count("GetCaptureSettings") == 1, "the voided check stood without a read after the change");
        QCOMPARE(b.writes.size(), 1); // that read found follow-the-game off and switched it on
        QCOMPARE(c.state(), "listening");
        b.calls.clear();
        c.poll();
        QCOMPARE(b.calls, QStringList{"GetStatus"});
    }

    // A refresh asked for while a read is out is not dropped: that read was sent before the
    // change it is about. Dropped, a game that started on a build the capture cannot read
    // went unsaid until the next poll, ten seconds away while the game was not running
    // (the QmlAlertFlow fixtures under a parallel ctest).
    void aRefreshAskedForDuringAReadReadsAgainAfterIt() {
        RecordingBackend b; b.capture["ffxiv_running"] = false;
        mr::AutomaticRecordingController c(&b);
        b.holdStatus = true; c.refresh(); QVERIFY(b.held);
        const QJsonObject before{{"capture", b.capture}, {"game", b.game}};
        b.capture["ffxiv_running"] = true; b.capture["profile_status"] = "NONE";
        c.refresh();
        b.calls.clear();
        b.held->succeed(before);
        QVERIFY2(c.blocked(), qPrintable(c.state()));
        QCOMPARE(b.calls.count("GetStatus"), 1);
        // Once: a second refresh while the read is out asks for the same one read.
        // cppcheck-suppress redundantAssignment ; the code under test reads it through the reference it holds
        b.holdStatus = true; c.refresh(); QVERIFY(b.held);
        c.refresh(); c.refresh();
        b.calls.clear();
        b.held->succeed({{"capture", b.capture}, {"game", b.game}});
        QCOMPARE(b.calls.count("GetStatus"), 1);
        QVERIFY(c.blocked());
    }

    // A poll that comes round while a full read is still out has nothing to add: it
    // neither starts a second read nor voids what the one under way confirms, which
    // would make every poll on a slow Collector a full read (review 2026-12-16, 4.2).
    void aPollDuringACheckLeavesItsConfirmationStanding() {
        RecordingBackend b; b.holdSettings = true; mr::AutomaticRecordingController c(&b);
        c.refresh(); QVERIFY(b.heldSettings);
        const qsizetype asked = b.calls.size();
        c.poll(); c.poll();
        QCOMPARE(b.calls.size(), asked);
        b.heldSettings->succeed(QJsonObject{{"follow_game", true}});
        QCOMPARE(c.state(), "listening");
        b.calls.clear();
        c.poll();
        QCOMPARE(b.calls, QStringList{"GetStatus"});
    }

    // 重试自动记录 while a read is out starts afresh: the answers on their way were asked
    // with the old attempt, and would only say again that switching on was tried
    // (review 2026-12-16, 4.2).
    void aRetryDuringACheckStartsAFreshOne() {
        RecordingBackend b; b.settings["follow_game"] = false; b.failWrite = true;
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(c.blocked()); QVERIFY(c.retryAvailable()); QCOMPARE(b.writes.size(), 1);
        b.holdSettings = true; c.refresh(); QVERIFY(b.heldSettings);
        b.failWrite = false;
        c.retry();
        QCOMPARE(b.writes.size(), 2); QCOMPARE(c.state(), "listening");
        // The superseded read changes nothing when it lands.
        b.heldSettings->succeed(QJsonObject{{"follow_game", false}});
        QCOMPARE(b.writes.size(), 2); QCOMPARE(c.state(), "listening");
    }

    // 设置 › 跟随游戏 is a maintainer switch. Its write, and the end of the maintenance
    // that allows it, are each followed by a full read: the confirmation window of the
    // steady poll never hides the change.
    void aFollowSwitchChangeIsReadAtOnce() {
        RecordingBackend b; mr::AppController app(&b, nullptr);
        auto *recording = app.recording();
        recording->refresh(); QCOMPARE(recording->state(), "listening");
        b.calls.clear(); recording->poll();
        QCOMPARE(b.calls, QStringList{"GetStatus"});
        app.setMaintainerToolsVisible(true);
        app.updateCaptureSetting("follow_game", false);
        QTRY_VERIFY(!b.writes.isEmpty());
        QCOMPARE(b.writes.last(), QJsonObject({{"follow_game", false}}));
        b.calls.clear();
        app.setMaintainerToolsVisible(false);
        QVERIFY(b.calls.contains("GetCaptureSettings"));
    }

    // The 2 s poll returns the value the Collector held when asked. Adopting it
    // while a local edit is still waiting out the 400 ms debounce snaps the
    // switch back under the user's cursor.
    void settingsPollNeverOverwritesAnEditThatIsStillPending() {
        RecordingBackend b; b.settings["autostart"] = false;
        mr::AppController app(&b, nullptr);
        QCOMPARE(app.captureSettings().value("autostart").toBool(), false);

        // The user moves the switch: optimistic locally, written after 400 ms.
        app.updateCaptureSetting("autostart", true);
        QCOMPARE(app.captureSettings().value("autostart").toBool(), true);

        // The poll lands mid-debounce and confirms the Collector's stale value.
        app.recording()->refresh();
        QCOMPARE(app.captureSettings().value("autostart").toBool(), true);

        // The debounced write goes out and is confirmed.
        QTRY_VERIFY(!b.writes.isEmpty());
        QCOMPARE(b.writes.last(), QJsonObject({{"autostart", true}}));
        QCOMPARE(app.captureSettings().value("autostart").toBool(), true);

        // With nothing pending the poll is authoritative again, so an external
        // change still reaches the page.
        b.settings["autostart"] = false;
        app.recording()->refresh();
        QCOMPARE(app.captureSettings().value("autostart").toBool(), false);
    }

    // 第 11 条：两次设置写入重叠时，第一条回应不能代表第二条。它既不得让 2 秒
    // 轮询的旧快照重新生效，也不得把自己那份「更早的」全量设置照单收下——两者
    // 都会把用户刚拨的第二个开关弹回旧值。M-8 只处理了单条写入的情形。
    void settingsPollWaitsForEveryOutstandingWriteNotJustTheFirst() {
        RecordingBackend b;
        b.settings["autostart"] = false;
        b.settings["update_check_enabled"] = false;
        mr::AppController app(&b, nullptr);
        QCOMPARE(app.captureSettings().value("update_check_enabled").toBool(), false);
        b.holdWrites = true;

        // 普通设置防抖结束后，联网开关立即发送，此时第一条尚未回应。
        app.updateCaptureSetting("autostart", true);
        QTRY_VERIFY(b.heldWrites.size() == 1);
        app.updateCaptureSetting("update_check_enabled", true);
        QCOMPARE(b.heldWrites.size(), 2);

        // 第一条回应到达。它带回的是采集服务处理它时的设置，其中第二个开关还是
        // 旧值；第二条仍在途，故界面必须保留用户刚拨的那一下。
        b.completeWrite(0);
        QCOMPARE(app.captureSettings().value("autostart").toBool(), true);
        QCOMPARE(app.captureSettings().value("update_check_enabled").toBool(), true);

        // 轮询此刻带回同样过时的快照，也不得采纳。
        app.recording()->refresh();
        QCOMPARE(app.captureSettings().value("update_check_enabled").toBool(), true);

        // 第二条回应到达，在途写入清零，轮询重新具有权威。
        b.completeWrite(1);
        QCOMPARE(app.captureSettings().value("update_check_enabled").toBool(), true);
        b.holdWrites = false;
        b.settings["update_check_enabled"] = false;
        app.recording()->refresh();
        QCOMPARE(app.captureSettings().value("update_check_enabled").toBool(), false);
    }

    void networkChoicesAreSentIndividuallyAndSurviveAnOlderReply() {
        RecordingBackend b;
        b.settings["shared_calibration_enabled"] = true;
        b.settings["update_check_enabled"] = true;
        mr::AppController app(&b, nullptr);
        b.holdWrites = true;
        app.updateCaptureSetting("autostart", true);
        app.updateCaptureSetting("shared_calibration_enabled", false);
        app.updateCaptureSetting("update_check_enabled", false);
        QCOMPARE(b.heldWrites.size(), 2);
        QCOMPARE(b.heldWritePayloads.at(0), QJsonObject({{"shared_calibration_enabled", false}}));
        QCOMPARE(b.heldWritePayloads.at(1), QJsonObject({{"update_check_enabled", false}}));
        QCOMPARE(app.pendingPrivacySettings().size(), 2);
        b.completeWrite(1);
        QCOMPARE(app.pendingPrivacySettings(), QStringList({"shared_calibration_enabled"}));
        b.heldWrites.at(0)->succeed({{"shared_calibration_enabled", false}, {"update_check_enabled", true}});
        QVERIFY(app.pendingPrivacySettings().isEmpty());
        QVERIFY(!app.captureSettings().value("update_check_enabled").toBool());
        QVERIFY(!app.captureSettings().value("shared_calibration_enabled").toBool());
        QTRY_COMPARE(b.heldWrites.size(), 3);
        QCOMPARE(b.heldWritePayloads.at(2), QJsonObject({{"autostart", true}}));
    }

    void networkChoicesAreReadBackRatherThanReplayedAfterDisconnect() {
        RecordingBackend b;
        b.settings["update_check_enabled"] = true;
        mr::AppController app(&b, nullptr);
        b.holdWrites = true;
        app.updateCaptureSetting("update_check_enabled", false);
        QCOMPARE(b.heldWrites.size(), 1);
        b.reconnect();
        QVERIFY(app.privacySaveFailed());
        QVERIFY(!app.captureSettingsPending());
        QVERIFY(app.pendingPrivacySettings().isEmpty());
        QVERIFY(app.captureSettingsLoaded());
        QVERIFY(app.captureSettings().value("update_check_enabled").toBool());
        b.heldWrites.at(0)->succeed({{"update_check_enabled", false}});
        QVERIFY(app.captureSettings().value("update_check_enabled").toBool());
        QCOMPARE(b.writes.size(), 1);
    }

    void networkWriteNeedsConfirmationOfTheRequestedValue() {
        RecordingBackend b;
        b.settings["shared_calibration_enabled"] = true;
        mr::AppController app(&b, nullptr);
        b.holdWrites = true;
        app.updateCaptureSetting("shared_calibration_enabled", false);
        QCOMPARE(b.heldWrites.size(), 1);
        b.heldWrites.at(0)->succeed(b.settings);
        QVERIFY(app.privacySaveFailed());
        QVERIFY(!app.captureSettingsError().isEmpty());
        QVERIFY(app.captureSettings().value("shared_calibration_enabled").toBool());
        app.updateCaptureSetting("shared_calibration_enabled", false);
        QCOMPARE(b.heldWrites.size(), 2);
        b.completeWrite(1);
        QVERIFY(!app.privacySaveFailed());
        QVERIFY(!app.captureSettings().value("shared_calibration_enabled").toBool());
    }

    void aSuccessfulNetworkWriteDoesNotHideAnotherRefusal_data() {
        QTest::addColumn<int>("refused");
        QTest::newRow("older-refused") << 0;
        QTest::newRow("newer-refused") << 1;
    }

    void aSuccessfulNetworkWriteDoesNotHideAnotherRefusal() {
        QFETCH(int, refused);
        const QStringList keys{"shared_calibration_enabled", "update_check_enabled"};
        RecordingBackend b;
        for (const auto &key : keys)
            b.settings[key] = true;
        mr::AppController app(&b, nullptr);
        b.holdWrites = true;
        for (const auto &key : keys)
            app.updateCaptureSetting(key, false);
        QCOMPARE(b.heldWrites.size(), 2);
        b.heldWrites.at(refused)->fail("ERR_TEST", "refused");
        QVERIFY(!app.captureSettingsLoaded());
        b.completeWrite(1 - refused);
        QVERIFY(app.pendingPrivacySettings().isEmpty());
        QVERIFY(app.privacySaveFailed());
        QVERIFY(app.captureSettingsLoaded());
        QCOMPARE(app.captureSettingsError(), QStringLiteral("refused"));
        QVERIFY(app.captureSettings().value(keys.at(refused)).toBool());
        QVERIFY(!app.captureSettings().value(keys.at(1 - refused)).toBool());
    }

    // 「点重新检测游戏再试」 is only accurate if the rescan re-reads everything
    // the hint names, including the validation snapshot.
    void rescanAlsoRefreshesTheValidationSnapshot() {
        RecordingBackend b;
        mr::AppController app(&b, nullptr);
        const qsizetype before = b.calls.count("GetCaptureValidationStatus");
        app.rescanGame();
        QVERIFY2(b.calls.count("GetCaptureValidationStatus") > before,
                 "rescanGame must re-read the capture validation status");
        QVERIFY(b.calls.contains("GetProtocolProfileStatus"));
    }

    // A choice outranks the profile and waiting messages only while there is
    // something to choose: the listed clients are what the player picks from.
    void gameChoiceOutranksProfileAndWaitingMessages() {
        RecordingBackend b;
        b.capture["ffxiv_running"] = false;
        b.capture["profile_status"] = "UNSUPPORTED_BUILD";
        b.capture["game_selection_required"] = true;
        b.capture["game_selection_reason"] = "MULTIPLE";
        b.capture["game_processes"] = QJsonArray{
            QJsonObject{{"process_id", 101}, {"started_at_utc", "2026-10-02T01:00:00.000Z"}, {"selection_token", "first"}},
            QJsonObject{{"process_id", 202}, {"started_at_utc", "2026-10-02T02:00:00.000Z"}, {"selection_token", "second"}}};
        mr::AutomaticRecordingController recording(&b);
        recording.refresh();
        QCOMPARE(recording.state(), QStringLiteral("choosing_game"));
        QVERIFY(recording.attention());
        QVERIFY(!recording.pendingAlert());
        QVERIFY(recording.message().contains(QString::fromUtf8("多个游戏客户端")));
        // The selected client exited and another one is still listed.
        b.capture["game_selection_reason"] = "EXITED";
        b.capture["game_processes"] = QJsonArray{b.capture["game_processes"].toArray().at(1)};
        recording.refresh();
        QCOMPARE(recording.state(), QStringLiteral("choosing_game"));
        QVERIFY(recording.message().contains(QString::fromUtf8("已退出")));
    }

    // 审查 OD-1：唯一的客户端正常关闭（EXITED），或几个客户端都关掉了
    // （MULTIPLE），列表里已经没有可选的游戏。这是普通的「等待游戏启动」：
    // 不点橙色、不要求选择，轮询也退回空闲周期。
    void nothingListedToChooseIsOrdinaryWaiting_data() {
        QTest::addColumn<QString>("reason");
        QTest::newRow("only client closed") << QStringLiteral("EXITED");
        QTest::newRow("every client closed") << QStringLiteral("MULTIPLE");
    }
    void nothingListedToChooseIsOrdinaryWaiting() {
        QFETCH(QString, reason);
        RecordingBackend b;
        b.capture["ffxiv_running"] = false;
        b.capture["ffxiv_process_id"] = QJsonValue::Null;
        b.capture["state"] = "STOPPED";
        b.capture["game_selection_required"] = true;
        b.capture["game_selection_reason"] = reason;
        b.capture["game_processes"] = QJsonArray();
        mr::AutomaticRecordingController recording(&b);
        recording.refresh();
        QCOMPARE(recording.state(), QStringLiteral("waiting"));
        QVERIFY(!recording.attention());
        QCOMPARE(recording.pollIntervalMs(), mr::AutomaticRecordingController::kIdlePollMs);
        QVERIFY(recording.message().contains(QString::fromUtf8("等待游戏启动")));
    }

    // 审查 OI-2：只列出一个客户端时，不能说「检测到多个游戏客户端」。
    void aSingleListedClientIsNotCalledSeveral() {
        RecordingBackend b;
        b.capture["ffxiv_running"] = false;
        b.capture["game_selection_required"] = true;
        b.capture["game_selection_reason"] = "MULTIPLE";
        b.capture["game_processes"] = QJsonArray{
            QJsonObject{{"process_id", 202}, {"started_at_utc", "2026-10-02T02:00:00.000Z"}, {"selection_token", "second"}}};
        mr::AutomaticRecordingController recording(&b);
        recording.refresh();
        QCOMPARE(recording.state(), QStringLiteral("choosing_game"));
        QVERIFY(recording.attention());
        QVERIFY2(!recording.message().contains(QString::fromUtf8("多个")), qPrintable(recording.message()));
        QVERIFY(recording.message().contains(QString::fromUtf8("选择")));
    }

    // 「重扫 FF14」 must not ask for a choice when the scan found nothing to choose.
    void rescanWithNothingListedDoesNotAskForAChoice() {
        RecordingBackend b;
        b.capture["ffxiv_running"] = false;
        b.capture["ffxiv_process_id"] = QJsonValue::Null;
        b.capture["game_selection_required"] = true;
        b.capture["game_selection_reason"] = "EXITED";
        b.capture["game_processes"] = QJsonArray();
        b.game["running"] = false;
        mr::AppController app(&b, nullptr);
        app.rescanGame();
        QVERIFY2(!app.toastMessage().contains(QString::fromUtf8("记录对象")), qPrintable(app.toastMessage()));
        QVERIFY(app.toastMessage().contains(QString::fromUtf8("未找到正在运行的 FF14")));
        QVERIFY(!app.gameSelection()->required());
    }

    void normalMutationIsGatedAndMaintenancePreservesFollowChoice() {
        RecordingBackend b; b.settings["follow_game"] = false;
        mr::AppController app(&b, nullptr);
        app.toggleCapture(); app.updateCaptureSetting("follow_game", false); app.navigate(6);
        QVERIFY(!b.calls.contains("StartCaptureValidation")); QVERIFY(!b.calls.contains("StartCapture"));
        QVERIFY(b.writes.isEmpty()); QCOMPARE(app.currentPage(), 0);
        app.setMaintainerToolsVisible(true); app.recording()->refresh();
        QVERIFY(b.writes.isEmpty());
    }
};
} // namespace
MR_DESKTOP_TEST_SUITE(AutomaticRecording)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QGuiApplication app(argc, argv);
    AutomaticRecordingTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "AutomaticRecordingTests.moc"
