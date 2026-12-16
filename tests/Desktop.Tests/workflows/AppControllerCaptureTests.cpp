// AppController and the capture page: starting and stopping validation and formal capture, markers,
// stale and failed answers, an old Collector that cannot validate, and the game, Npcap, adapters and
// protocol profile it reads on connecting, on 重新检测 and in the recording poll. The record side is
// AppControllerRecordsTests.cpp.

#include "DesktopTestRunner.h"
#include "DeferredBackend.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "MockBackend.h"
#include "RecoveryController.h"
#include "TtsService.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QMetaProperty>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {
class AppControllerCaptureTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void appController_rebuildsDutyOptionsAndHandlesCaptureFailure();
    void appController_subscribesAndRefreshesAfterDelayedBackendConnect();
    void appController_routesValidationAndBlocksDuplicateCommands();
    void appController_handlesSynchronousValidationFailure();
    void appController_persistentlyReportsUnsupportedOldCollector();
    void appController_saysPlainlyThatAnOldServiceCannotValidate();
    void appController_rescanNamesTheRunningGameWithoutProcessDetails();
    void appController_ignoresStaleValidationStatusAfterStop();
    void appController_keepsRecordingOnTransientStatusFailureAndRecovers();
    void appController_disconnectMakesValidationUnknownAndReconnectOnlyPolls();
    void appController_gatesMarkersAndUsesFormalCaptureForVerifiedProfile();
    void appController_stopWhileMarkerPendingDoesNotLatchBusy();
    void appController_ignoresStaleFormalCallbacksAfterReconnect();
    void appController_prioritizesCurrentFormalCaptureOverTerminalValidation();
    void appController_waitsForValidationModeBeforeNewStart();
    void appController_notifiesAggregateCaptureProjectionForFormalStatus();
    void appController_rescanBeforeTheFirstStatusStillVerifiesTheDatabase();
    void appController_redetectReadsTheNpcapStatusAgain();
    void appController_recordingPollRefreshesNpcapWithTheCapture();
    void appController_keepsTheAdapterListWhenAListingFails();
    void appController_regionUnsupportedFollowsTheProfileReply();
};
} // namespace

void AppControllerCaptureTests::appController_rebuildsDutyOptionsAndHandlesCaptureFailure()
{
    mr::MockBackend backend;
    backend.setNpcapMissing(true);

    mr::AppController controller(&backend, nullptr);
    controller.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(!controller.dutyOptions().isEmpty(), 3000);
    QCOMPARE(controller.npcapInstalled(), false);

    // The non-VERIFIED profile routes to validation even when cached Npcap
    // status is missing; the persistent error is still the backend's own
    // ERR_NPCAP_MISSING refusal, not a sentence invented by the UI.
    QSignalSpy refusals(&controller, &mr::AppController::mutationFailed);
    controller.toggleCapture();
    // capture.validation.npcap_unavailable, the Collector's own sentence for it.
    QTRY_COMPARE_WITH_TIMEOUT(controller.toastMessage(),
                              QString::fromUtf8("Npcap 不可用，请安装官方 Npcap 并启用兼容模式后重试。"), 3000);
    QCOMPARE(refusals.count(), 1);
    QCOMPARE(refusals.at(0).at(0).toString(), QStringLiteral("ERR_NPCAP_MISSING"));

    mr::MockBackend runningBackend;
    mr::AppController runningController(&runningBackend, nullptr);
    runningController.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(runningController.capturing(), 3000);

    runningController.toggleCapture();
    QTRY_VERIFY_WITH_TIMEOUT(!runningController.capturing(), 3000);
}

void AppControllerCaptureTests::appController_subscribesAndRefreshesAfterDelayedBackendConnect()
{
    DeferredBackend backend;
    mr::AppController controller(&backend, nullptr);
    controller.setMaintainerToolsVisible(true);

    QCOMPARE(backend.subscribeCalls(), 0);
    QVERIFY(!controller.backendConnected());
    QCOMPARE(controller.npcapInstalled(), false);

    backend.setConnected(true);

    QTRY_VERIFY_WITH_TIMEOUT(controller.backendConnected(), 3000);
    QTRY_COMPARE_WITH_TIMEOUT(backend.subscribeCalls(), 1, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(controller.npcapInstalled(), true, 3000);
    QVERIFY(backend.seenMessages().contains(QStringLiteral("GetStatus")));
    QVERIFY(backend.seenMessages().contains(QStringLiteral("GetCurrentRun")));
}

void AppControllerCaptureTests::appController_routesValidationAndBlocksDuplicateCommands()
{
    DeferredBackend backend;
    backend.setConnected(true);
    mr::AppController controller(&backend, nullptr);
    controller.setMaintainerToolsVisible(true);

    QTRY_VERIFY_WITH_TIMEOUT(controller.validationStatusLoaded(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(controller.captureActionEnabled(), 3000);
    QCOMPARE(controller.protocolProfileStatus(), QStringLiteral("UNVERIFIED"));

    backend.setAutoRespond(false);
    controller.setCaptureAdapterId(QStringLiteral("NPF_TEST_ADAPTER"));
    controller.toggleCapture();
    QCOMPARE(backend.count(QStringLiteral("StartCaptureValidation")), 1);
    QCOMPARE(backend.seenPayloads().last().value(QStringLiteral("adapter_id")).toString(),
             QStringLiteral("NPF_TEST_ADAPTER"));
    QVERIFY(controller.captureCommandBusy());
    QVERIFY(!controller.captureActionEnabled());
    // No 「…」 on a button: the label of the action under way stays (its ring turns in QML).
    QCOMPARE(controller.captureActionLabel(), QString::fromUtf8("开始验证"));

    controller.toggleCapture();
    QCOMPARE(backend.count(QStringLiteral("StartCaptureValidation")), 1);

    backend.completeNext(QStringLiteral("StartCaptureValidation"),
                         validationSnapshot(QStringLiteral("WAITING"),
                                            QStringLiteral("WAITING_GAME")));
    QCOMPARE(controller.validationState(), QStringLiteral("WAITING"));
    QVERIFY(controller.validationActive());
    QCOMPARE(controller.captureActionLabel(), QString::fromUtf8("取消等待"));
    QVERIFY(controller.captureActionEnabled());
    QVERIFY(controller.validationNotice().contains(QString::fromUtf8("仅验证")));

    controller.toggleCapture();
    backend.completeNext(QStringLiteral("StopCaptureValidation"),
                         validationSnapshot(QStringLiteral("IDLE"),
                                            QStringLiteral("CANCELLED")));
    QVERIFY(!controller.validationSaved());
    QCOMPARE(controller.captureModeStatusText(),
             QString::fromUtf8("已取消等待，未创建取证文件"));
}

void AppControllerCaptureTests::appController_handlesSynchronousValidationFailure()
{
    DeferredBackend backend;
    backend.setConnected(true);
    mr::AppController controller(&backend, nullptr);
    controller.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(controller.captureActionEnabled(), 3000);

    backend.setSyncFailureType(QStringLiteral("StartCaptureValidation"));
    QSignalSpy failures(&controller, &mr::AppController::mutationFailed);
    controller.toggleCapture();

    QCOMPARE(failures.count(), 1);
    QCOMPARE(failures.at(0).at(0).toString(), QStringLiteral("ERR_SYNC_TEST"));
    QCOMPARE(controller.validationError(), QString::fromUtf8("同步拒绝测试"));
    QVERIFY(!controller.captureCommandBusy());
}

void AppControllerCaptureTests::appController_persistentlyReportsUnsupportedOldCollector()
{
    // The Collector's refusal of a type it does not know (ipc.unknown_message_type), here
    // without its reference, as a Collector before the text catalogue sent it.
    const QString unknownType = QString::fromUtf8("收到本版本不支持的消息类型，请确认两端版本一致。");
    DeferredBackend backend;
    backend.setSyncFailure(QStringLiteral("GetCaptureValidationStatus"),
                           QStringLiteral("ERR_BAD_REQUEST"), unknownType);
    backend.setConnected(true);
    mr::AppController controller(&backend, nullptr);
    controller.setMaintainerToolsVisible(true);

    QTRY_VERIFY_WITH_TIMEOUT(controller.validationStatusLoaded(), 3000);
    QVERIFY(!controller.validationAvailable());
    QVERIFY(!controller.captureActionEnabled());
    QVERIFY(controller.validationError().contains(QString::fromUtf8("不支持桌面验证")));

    DeferredBackend verifiedBackend;
    verifiedBackend.setProfileStatus(QStringLiteral("VERIFIED"));
    verifiedBackend.setSyncFailure(QStringLiteral("GetCaptureValidationStatus"),
                                   QStringLiteral("ERR_BAD_REQUEST"), unknownType);
    verifiedBackend.setConnected(true);
    mr::AppController verifiedController(&verifiedBackend, nullptr);
    verifiedController.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(verifiedController.validationStatusLoaded(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(verifiedController.captureActionEnabled(), 3000);
    verifiedBackend.setAutoRespond(false);
    verifiedController.toggleCapture();
    QCOMPARE(verifiedBackend.count(QStringLiteral("StartCapture")), 1);
    QCOMPARE(verifiedBackend.count(QStringLiteral("StartCaptureValidation")), 0);
}

/// The refusal of an old background service is said in plain words with what to
/// do, never with the component's name or an error code (audit RV6 / Z5).
void AppControllerCaptureTests::appController_saysPlainlyThatAnOldServiceCannotValidate()
{
    // The Collector's refusal of a type it does not know: ERR_BAD_REQUEST with
    // ipc.unknown_message_type (review R5 L11), then the same sentence from a Collector
    // that sends no references.
    const QString unknownType = QString::fromUtf8("收到本版本不支持的消息类型，请确认两端版本一致。");
    DeferredBackend backend;
    backend.setSyncFailure(QStringLiteral("GetCaptureValidationStatus"), QStringLiteral("ERR_BAD_REQUEST"),
                           unknownType, {{QStringLiteral("key"), QStringLiteral("ipc.unknown_message_type")}});
    backend.setConnected(true);
    mr::AppController controller(&backend, nullptr);
    controller.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(controller.validationStatusLoaded(), 3000);
    QCOMPARE(controller.validationError(),
             QString::fromUtf8("当前后台服务不支持桌面验证，请更新软件后重试。（%1）").arg(unknownType));

    DeferredBackend explained;
    explained.setSyncFailure(QStringLiteral("GetCaptureValidationStatus"),
                             QStringLiteral("ERR_BAD_REQUEST"), unknownType);
    explained.setConnected(true);
    mr::AppController explainedController(&explained, nullptr);
    explainedController.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(explainedController.validationStatusLoaded(), 3000);
    const QString error = explainedController.validationError();
    QVERIFY2(error.startsWith(QString::fromUtf8("当前后台服务不支持桌面验证，请更新软件后重试。")), qPrintable(error));
    QVERIFY2(error.contains(unknownType), qPrintable(error));
    QVERIFY2(!error.contains(QStringLiteral("Collector")) && !error.contains(QStringLiteral("ERR_")), qPrintable(error));
}

/// 重新检测游戏 answers in a player's sentence; the process id, the instance
/// count and the build stay in the maintainer section (audit RV6 / Z5).
void AppControllerCaptureTests::appController_rescanNamesTheRunningGameWithoutProcessDetails()
{
    DeferredBackend backend;
    backend.setConnected(true);
    mr::AppController controller(&backend, nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(backend.count(QStringLiteral("GetStatus")) >= 1, 3000);
    QTest::qWait(50);
    backend.setAutoRespond(false);
    controller.rescanGame();
    backend.completeNext(QStringLiteral("GetStatus"),
                         QJsonObject{{QStringLiteral("capture"),
                                      QJsonObject{{QStringLiteral("state"), QStringLiteral("STOPPED")},
                                                  {QStringLiteral("npcap_installed"), true},
                                                  {QStringLiteral("ffxiv_running"), true},
                                                  {QStringLiteral("ffxiv_process_id"), 4321}}},
                                     {QStringLiteral("game"),
                                      QJsonObject{{QStringLiteral("running"), true},
                                                  {QStringLiteral("process_id"), 4321},
                                                  {QStringLiteral("instance_count"), 1},
                                                  {QStringLiteral("game_build"), QStringLiteral("2026.10.06.0000.0000")}}}});
    QCOMPARE(controller.toastMessage(), QString::fromUtf8("已重新检测，找到正在运行的 FF14。"));
    QCOMPARE(controller.gameInfo().value(QStringLiteral("process_id")).toInt(), 4321);
}

namespace {
QJsonObject npcapStatus(bool installed)
{
    return QJsonObject{
        {QStringLiteral("capture"),
         QJsonObject{{QStringLiteral("state"), QStringLiteral("STOPPED")},
                     {QStringLiteral("npcap_installed"), installed},
                     {QStringLiteral("ffxiv_running"), false}}},
        {QStringLiteral("npcap"),
         QJsonObject{{QStringLiteral("status"),
                      installed ? QStringLiteral("READY") : QStringLiteral("NOT_INSTALLED")}}},
        {QStringLiteral("game"), QJsonObject{{QStringLiteral("running"), false}}}};
}
} // namespace

void AppControllerCaptureTests::appController_rescanBeforeTheFirstStatusStillVerifiesTheDatabase()
{
    // 重新检测游戏 pressed while the connection's first status read is still out
    // supersedes that read. Its own answer names the database, so recovery is
    // verified without waiting for some later status read (review I1-5).
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
    DeferredBackend backend;
    backend.setAutoRespond(false);
    mr::AppController controller(&backend, &settings, nullptr, nullptr, mr::TtsService::EngineMode::Mock);
    backend.setConnected(true);
    QVERIFY(!controller.recovery()->identityVerified());
    controller.rescanGame();
    QJsonObject status = npcapStatus(true);
    status.insert(QStringLiteral("database_path"), directory.filePath(QStringLiteral("mentor.db")));
    QVERIFY(backend.completeEvery(QStringLiteral("GetStatus"), status) >= 2);
    QVERIFY(controller.recovery()->identityVerified());
    QCOMPARE(controller.toastMessage(), QString::fromUtf8("已重新检测，未找到正在运行的 FF14。"));
}

void AppControllerCaptureTests::appController_redetectReadsTheNpcapStatusAgain()
{
    // Npcap installed with the game closed, then 「重新检测」: the adapters and the
    // Npcap verdict are read again together, so the page leaves 降级模式 (review K2-1).
    DeferredBackend backend;
    backend.setAutoRespond(false);
    mr::AppController controller(&backend, nullptr);
    backend.setConnected(true);
    QVERIFY(backend.completeEvery(QStringLiteral("GetStatus"), npcapStatus(false)) >= 1);
    QCOMPARE(controller.npcapInfo().value(QStringLiteral("status")).toString(), QStringLiteral("NOT_INSTALLED"));

    controller.rescanAdapters();
    QVERIFY(backend.completeEvery(QStringLiteral("ListCaptureAdapters"),
                                  QJsonObject{{QStringLiteral("adapters"), QJsonArray{}},
                                              {QStringLiteral("npcap_installed"), true}}) >= 1);
    QCOMPARE(backend.completeEvery(QStringLiteral("GetStatus"), npcapStatus(true)), 1);
    QCOMPARE(controller.npcapInfo().value(QStringLiteral("status")).toString(), QStringLiteral("READY"));
    QVERIFY(controller.npcapInstalled());
}

void AppControllerCaptureTests::appController_recordingPollRefreshesNpcapWithTheCapture()
{
    // The automatic-recording poll reads the whole status. Npcap and the game are
    // taken from that snapshot together with the capture; otherwise an install
    // made with the game closed keeps reading as missing (review K2-1).
    DeferredBackend backend;
    backend.setAutoRespond(false);
    mr::AppController controller(&backend, nullptr);
    backend.setConnected(true);
    QVERIFY(backend.completeEvery(QStringLiteral("GetStatus"), npcapStatus(false)) >= 1);
    QCOMPARE(controller.npcapInfo().value(QStringLiteral("status")).toString(), QStringLiteral("NOT_INSTALLED"));

    // The poll: settings, then the validation tool, then the status.
    QVERIFY(backend.completeEvery(QStringLiteral("GetCaptureSettings"),
                                  QJsonObject{{QStringLiteral("follow_game"), true}}) >= 1);
    QVERIFY(backend.completeEvery(QStringLiteral("GetCaptureValidationStatus"),
                                  validationSnapshot(QStringLiteral("IDLE"))) >= 1);
    QCOMPARE(backend.completeEvery(QStringLiteral("GetStatus"), npcapStatus(true)), 1);
    QCOMPARE(controller.npcapInfo().value(QStringLiteral("status")).toString(), QStringLiteral("READY"));
    QCOMPARE(controller.gameInfo().value(QStringLiteral("running")).toBool(), false);
    QVERIFY(controller.npcapInstalled());
}

void AppControllerCaptureTests::appController_keepsTheAdapterListWhenAListingFails()
{
    // A failed ListCaptureAdapters says nothing about the adapters: the chosen
    // one must not read as gone until the next listing that answers.
    DeferredBackend backend;
    backend.setAutoRespond(false);
    mr::AppController controller(&backend, nullptr);
    backend.setConnected(true);
    const QJsonArray adapters{QJsonObject{{QStringLiteral("id"), QStringLiteral("adapter-1")},
                                          {QStringLiteral("name"), QStringLiteral("Ethernet")}}};
    QVERIFY(backend.completeEvery(QStringLiteral("ListCaptureAdapters"),
                                  QJsonObject{{QStringLiteral("adapters"), adapters},
                                              {QStringLiteral("npcap_installed"), true}}) >= 1);
    QCOMPARE(controller.captureAdapters().size(), 1);
    controller.refreshStatus();
    backend.completeNext(QStringLiteral("ListCaptureAdapters"), {}, false,
                         QStringLiteral("ERR_TIMEOUT"), QString::fromUtf8("网卡列表读取超时"));
    QCOMPARE(controller.captureAdapters().size(), 1);
    QVERIFY(controller.adapterInfo().value(QStringLiteral("npcap_installed")).toBool());
}

void AppControllerCaptureTests::appController_regionUnsupportedFollowsTheProfileReply()
{
    // Review 2026-11-20 K4-5: the profile reply arrives after the status reply and only
    // emits validationChanged; a binding on regionUnsupported must see it at once, not
    // at the next status poll.
    DeferredBackend backend;
    backend.setAutoRespond(false);
    mr::AppController controller(&backend, nullptr);
    backend.setConnected(true);
    const QMetaObject *meta = controller.metaObject();
    const QMetaProperty property = meta->property(meta->indexOfProperty("regionUnsupported"));
    QVERIFY(property.hasNotifySignal());
    QSignalSpy notified(&controller, property.notifySignal());
    QVERIFY(notified.isValid());
    QVERIFY(!controller.regionUnsupported());
    QVERIFY(backend.completeEvery(QStringLiteral("GetProtocolProfileStatus"),
                                  QJsonObject{{QStringLiteral("status"), QStringLiteral("UNSUPPORTED_BUILD")},
                                              {QStringLiteral("message_ref"),
                                               QJsonObject{{QStringLiteral("key"),
                                                            QStringLiteral("profile.unavailable.region_unsupported")}}}})
            >= 1);
    QVERIFY(notified.count() > 0);
    QVERIFY(controller.regionUnsupported());
    QCOMPARE(meta->property(meta->indexOfProperty("protocolProfile")).notifySignal(), property.notifySignal());
}

void AppControllerCaptureTests::appController_ignoresStaleValidationStatusAfterStop()
{
    DeferredBackend backend;
    backend.setConnected(true);
    mr::AppController controller(&backend, nullptr);
    controller.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(controller.captureActionEnabled(), 3000);

    backend.setAutoRespond(false);
    controller.toggleCapture();
    backend.completeNext(QStringLiteral("StartCaptureValidation"),
                         validationSnapshot(QStringLiteral("WAITING"),
                                            QStringLiteral("WAITING_RESTART")));

    controller.refreshCaptureValidation();
    controller.refreshCaptureValidation();
    QCOMPARE(backend.count(QStringLiteral("GetCaptureValidationStatus")), 2);
    controller.toggleCapture();
    QCOMPARE(backend.count(QStringLiteral("StopCaptureValidation")), 1);
    backend.completeNext(QStringLiteral("StopCaptureValidation"),
                         validationSnapshot(QStringLiteral("STOPPING")));
    QCOMPARE(controller.validationState(), QStringLiteral("STOPPING"));
    QVERIFY(!controller.captureActionEnabled());

    backend.completeNext(QStringLiteral("GetCaptureValidationStatus"), {}, false,
                         QStringLiteral("ERR_TIMEOUT"),
                         QString::fromUtf8("旧查询超时"));
    QCOMPARE(controller.validationState(), QStringLiteral("STOPPING"));
    QVERIFY(controller.validationAvailable());
}

void AppControllerCaptureTests::appController_disconnectMakesValidationUnknownAndReconnectOnlyPolls()
{
    DeferredBackend backend;
    backend.setConnected(true);
    mr::AppController controller(&backend, nullptr);
    controller.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(controller.captureActionEnabled(), 3000);

    backend.setAutoRespond(false);
    controller.toggleCapture();
    backend.completeNext(QStringLiteral("StartCaptureValidation"),
                         validationSnapshot(QStringLiteral("WAITING"),
                                            QStringLiteral("WAITING_IDENTITY")));
    QCOMPARE(backend.count(QStringLiteral("StartCaptureValidation")), 1);

    backend.setConnected(false);
    QVERIFY(!controller.validationStatusLoaded());
    QVERIFY(controller.validationState().isEmpty());
    QVERIFY(!controller.captureActionEnabled());

    backend.setAutoRespond(true);
    backend.setConnected(true);
    QTRY_VERIFY_WITH_TIMEOUT(controller.validationStatusLoaded(), 3000);
    QCOMPARE(controller.validationState(), QStringLiteral("IDLE"));
    QCOMPARE(backend.count(QStringLiteral("StartCaptureValidation")), 1);
}

void AppControllerCaptureTests::appController_keepsRecordingOnTransientStatusFailureAndRecovers()
{
    DeferredBackend backend;
    backend.setConnected(true);
    mr::AppController controller(&backend, nullptr);
    controller.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(controller.captureActionEnabled(), 3000);

    backend.setAutoRespond(false);
    controller.toggleCapture();
    backend.completeNext(QStringLiteral("StartCaptureValidation"),
                         validationSnapshot(QStringLiteral("RECORDING")));
    controller.refreshCaptureValidation();
    backend.completeNext(QStringLiteral("GetCaptureValidationStatus"), {}, false,
                         QStringLiteral("ERR_INTERNAL"),
                         QString::fromUtf8("临时超时"));

    QCOMPARE(controller.validationState(), QStringLiteral("RECORDING"));
    QVERIFY(controller.validationAvailable());
    QVERIFY(controller.captureActionEnabled());
    QVERIFY(controller.validationError().contains(QString::fromUtf8("刷新失败")));

    controller.refreshCaptureValidation();
    backend.completeNext(QStringLiteral("GetCaptureValidationStatus"),
                         validationSnapshot(QStringLiteral("RECORDING")));
    QCOMPARE(controller.validationState(), QStringLiteral("RECORDING"));
    QVERIFY(controller.validationError().isEmpty());
}

void AppControllerCaptureTests::appController_gatesMarkersAndUsesFormalCaptureForVerifiedProfile()
{
    DeferredBackend backend;
    backend.setConnected(true);
    mr::AppController controller(&backend, nullptr);
    controller.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(controller.captureActionEnabled(), 3000);

    QSignalSpy failures(&controller, &mr::AppController::mutationFailed);
    controller.addCaptureValidationMarker(QStringLiteral("queued"));
    QCOMPARE(backend.count(QStringLiteral("AddCaptureValidationMarker")), 0);
    QCOMPARE(failures.count(), 1);

    backend.setAutoRespond(false);
    controller.toggleCapture();
    backend.completeNext(QStringLiteral("StartCaptureValidation"),
                         validationSnapshot(QStringLiteral("RECORDING")));
    QVERIFY(controller.validationMarkerEnabled());

    controller.addCaptureValidationMarker(QStringLiteral("invalid"));
    QCOMPARE(backend.count(QStringLiteral("AddCaptureValidationMarker")), 0);
    controller.addCaptureValidationMarker(QStringLiteral("queued"));
    controller.addCaptureValidationMarker(QStringLiteral("pop"));
    QCOMPARE(backend.count(QStringLiteral("AddCaptureValidationMarker")), 1);
    QVERIFY(controller.markerCommandBusy());
    backend.completeNext(QStringLiteral("AddCaptureValidationMarker"),
                         validationSnapshot(QStringLiteral("RECORDING")));
    QCOMPARE(controller.validationFeedback(), QString::fromUtf8("标记已接收"));
    QVERIFY(!controller.markerCommandBusy());

    DeferredBackend verifiedBackend;
    verifiedBackend.setProfileStatus(QStringLiteral("VERIFIED"));
    verifiedBackend.setConnected(true);
    mr::AppController verifiedController(&verifiedBackend, nullptr);
    verifiedController.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(verifiedController.captureActionEnabled(), 3000);
    QCOMPARE(verifiedController.protocolProfileStatus(), QStringLiteral("VERIFIED"));

    verifiedBackend.setAutoRespond(false);
    verifiedController.toggleCapture();
    QCOMPARE(verifiedBackend.count(QStringLiteral("StartCapture")), 1);
    QCOMPARE(verifiedBackend.count(QStringLiteral("StartCaptureValidation")), 0);
    verifiedBackend.completeNext(QStringLiteral("StartCapture"), {}, false,
                                 QStringLiteral("ERR_PROFILE_UNSUPPORTED"),
                                 QString::fromUtf8("档案已变更"));
    QCOMPARE(verifiedBackend.count(QStringLiteral("StartCaptureValidation")), 0);
    QVERIFY(!verifiedController.captureCommandBusy());
    QVERIFY(!verifiedController.validationError().isEmpty());
}

void AppControllerCaptureTests::appController_stopWhileMarkerPendingDoesNotLatchBusy()
{
    DeferredBackend backend;
    backend.setConnected(true);
    mr::AppController controller(&backend, nullptr);
    controller.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(controller.captureActionEnabled(), 3000);

    backend.setAutoRespond(false);
    controller.toggleCapture();
    backend.completeNext(QStringLiteral("StartCaptureValidation"),
                         validationSnapshot(QStringLiteral("RECORDING")));
    controller.addCaptureValidationMarker(QStringLiteral("queued"));
    QVERIFY(controller.markerCommandBusy());

    // The stop waits for the marker's answer: sent first, it would drop that answer, a
    // refusal included (review 2026-12-16, 4.2). Nothing stays busy either way.
    QVERIFY(!controller.captureActionEnabled());
    controller.toggleCapture();
    QCOMPARE(backend.count(QStringLiteral("StopCaptureValidation")), 0);
    backend.completeNext(QStringLiteral("AddCaptureValidationMarker"),
                         validationSnapshot(QStringLiteral("RECORDING")));
    QVERIFY(!controller.markerCommandBusy());
    QVERIFY(controller.captureActionEnabled());
    controller.toggleCapture();
    backend.completeNext(QStringLiteral("StopCaptureValidation"),
                         validationSnapshot(QStringLiteral("COMPLETED")));
    QVERIFY(!controller.captureCommandBusy());
    QCOMPARE(controller.validationState(), QStringLiteral("COMPLETED"));
}

void AppControllerCaptureTests::appController_ignoresStaleFormalCallbacksAfterReconnect()
{
    DeferredBackend startBackend;
    startBackend.setProfileStatus(QStringLiteral("VERIFIED"));
    startBackend.setConnected(true);
    mr::AppController startController(&startBackend, nullptr);
    startController.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(startController.captureActionEnabled(), 3000);

    startBackend.setAutoRespond(false);
    startController.toggleCapture();
    QCOMPARE(startBackend.count(QStringLiteral("StartCapture")), 1);
    startBackend.setConnected(false);
    startBackend.setAutoRespond(true);
    startBackend.setConnected(true);
    QTRY_VERIFY_WITH_TIMEOUT(startController.captureActionEnabled(), 3000);
    startBackend.completeNext(QStringLiteral("StartCapture"), {}, false,
                              QStringLiteral("ERR_PROFILE_UNSUPPORTED"),
                              QString::fromUtf8("旧请求失败"));
    QCOMPARE(startBackend.count(QStringLiteral("StartCaptureValidation")), 0);

    DeferredBackend stopBackend;
    stopBackend.setProfileStatus(QStringLiteral("VERIFIED"));
    stopBackend.setCaptureState(QStringLiteral("RUNNING"));
    stopBackend.setConnected(true);
    mr::AppController stopController(&stopBackend, nullptr);
    stopController.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(stopController.capturing(), 3000);

    stopBackend.setAutoRespond(false);
    stopController.toggleCapture();
    QCOMPARE(stopBackend.count(QStringLiteral("StopCapture")), 1);
    stopBackend.setConnected(false);
    stopBackend.setCaptureState(QStringLiteral("STOPPED"));
    stopBackend.setAutoRespond(true);
    stopBackend.setConnected(true);
    QTRY_VERIFY_WITH_TIMEOUT(!stopController.capturing(), 3000);
    stopBackend.completeNext(QStringLiteral("StopCapture"),
                             QJsonObject{{QStringLiteral("state"),
                                          QStringLiteral("RUNNING")}});
    QVERIFY(!stopController.capturing());
}

void AppControllerCaptureTests::appController_prioritizesCurrentFormalCaptureOverTerminalValidation()
{
    const QList<QJsonObject> terminalSnapshots{
        validationSnapshot(QStringLiteral("COMPLETED")),
        validationSnapshot(QStringLiteral("IDLE"), QStringLiteral("CANCELLED")),
        validationSnapshot(QStringLiteral("FAILED"))};

    for (const QJsonObject &terminal : terminalSnapshots) {
        DeferredBackend backend;
        backend.setProfileStatus(QStringLiteral("VERIFIED"));
        backend.setConnected(true);
        mr::AppController controller(&backend, nullptr);
        controller.setMaintainerToolsVisible(true);
        QTRY_VERIFY_WITH_TIMEOUT(controller.captureActionEnabled(), 3000);

        backend.setAutoRespond(false);
        controller.refreshCaptureValidation();
        backend.completeNext(QStringLiteral("GetCaptureValidationStatus"), terminal);
        QCOMPARE(controller.validationState(),
                 terminal.value(QStringLiteral("state")).toString());

        controller.toggleCapture();
        QCOMPARE(backend.count(QStringLiteral("StartCapture")), 1);
        // A capture answer counts only when it says whether the game runs.
        backend.completeNext(QStringLiteral("StartCapture"),
                             QJsonObject{{QStringLiteral("state"),
                                          QStringLiteral("RUNNING")},
                                         {QStringLiteral("ffxiv_running"), true}});

        QVERIFY(controller.capturing());
        QCOMPARE(controller.captureActionLabel(), QString::fromUtf8("停止捕获"));
        QCOMPARE(controller.captureModeStatusText(),
                 QString::fromUtf8("正式记录监听中"));
        QCOMPARE(controller.captureModeCompactText(), QString::fromUtf8("正式监听中"));
        QCOMPARE(controller.validationStatus(), terminal.toVariantMap());
    }
}

void AppControllerCaptureTests::appController_waitsForValidationModeBeforeNewStart()
{
    const QStringList activeStates{QStringLiteral("WAITING"),
                                   QStringLiteral("RECORDING")};
    for (const QString &state : activeStates) {
        DeferredBackend backend;
        backend.setProfileStatus(QStringLiteral("VERIFIED"));
        backend.setAutoRespond(false);
        mr::AppController controller(&backend, nullptr);
        controller.setMaintainerToolsVisible(true);
        backend.setConnected(true);

        backend.completeNext(QStringLiteral("GetProtocolProfileStatus"),
                             QJsonObject{{QStringLiteral("status"),
                                          QStringLiteral("VERIFIED")},
                                         {QStringLiteral("status_label"),
                                          QStringLiteral("VERIFIED")}});
        QCOMPARE(controller.protocolProfileStatus(), QStringLiteral("VERIFIED"));
        QVERIFY(!controller.validationStatusLoaded());
        QVERIFY(!controller.captureActionEnabled());
        QCOMPARE(controller.captureActionLabel(), QString::fromUtf8("正在确认状态"));
        QCOMPARE(controller.captureModeStatusText(),
                 QString::fromUtf8("正在确认捕获状态"));
        QCOMPARE(controller.captureModeCompactText(), QString::fromUtf8("状态未知"));

        controller.toggleCapture();
        QCOMPARE(backend.count(QStringLiteral("StartCapture")), 0);
        QCOMPARE(backend.count(QStringLiteral("StartCaptureValidation")), 0);

        backend.completeNext(QStringLiteral("GetCaptureValidationStatus"), {}, false,
                             QStringLiteral("ERR_INTERNAL"),
                             QString::fromUtf8("首次查询暂时失败"));
        QVERIFY(!controller.validationStatusLoaded());
        QCOMPARE(controller.captureModeStatusText(),
                 QString::fromUtf8("正在确认捕获状态"));
        QCOMPARE(controller.captureModeCompactText(), QString::fromUtf8("状态未知"));

        controller.refreshCaptureValidation();
        backend.completeNext(QStringLiteral("GetCaptureValidationStatus"),
                             validationSnapshot(state));
        QVERIFY(controller.captureActionEnabled());
        QCOMPARE(controller.captureActionLabel(),
                 state == QLatin1String("WAITING") ? QString::fromUtf8("取消等待")
                                                   : QString::fromUtf8("停止验证"));
        QCOMPARE(controller.captureModeStatusText(),
                 state == QLatin1String("WAITING")
                     ? QString::fromUtf8("验证等待中（不自动记录）")
                     : QString::fromUtf8("验证取证中（不自动记录）"));
        QCOMPARE(controller.captureModeCompactText(),
                 state == QLatin1String("WAITING") ? QString::fromUtf8("验证等待中")
                                                   : QString::fromUtf8("验证取证中"));
        controller.toggleCapture();
        QCOMPARE(backend.count(QStringLiteral("StopCaptureValidation")), 1);
    }
}

void AppControllerCaptureTests::appController_notifiesAggregateCaptureProjectionForFormalStatus()
{
    DeferredBackend backend;
    backend.setProfileStatus(QStringLiteral("VERIFIED"));
    backend.setConnected(true);
    mr::AppController controller(&backend, nullptr);
    controller.setMaintainerToolsVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(controller.captureActionEnabled(), 3000);

    backend.setAutoRespond(false);
    QSignalSpy projectionChanges(&controller, &mr::AppController::validationChanged);
    controller.refreshStatus();
    projectionChanges.clear();
    // A capture answer counts only when it says whether the game runs.
    backend.completeNext(QStringLiteral("GetStatus"),
                         QJsonObject{{QStringLiteral("capture"),
                                      QJsonObject{{QStringLiteral("state"),
                                                   QStringLiteral("RUNNING")},
                                                  {QStringLiteral("ffxiv_running"), true}}}});
    QCOMPARE(projectionChanges.count(), 1);
    QVERIFY(controller.capturing());
    QCOMPARE(controller.captureActionLabel(), QString::fromUtf8("停止捕获"));
    QVERIFY(controller.captureActionEnabled());

    controller.refreshStatus();
    projectionChanges.clear();
    backend.completeNext(QStringLiteral("GetStatus"),
                         QJsonObject{{QStringLiteral("capture"),
                                      QJsonObject{{QStringLiteral("state"),
                                                   QStringLiteral("STOPPED")},
                                                  {QStringLiteral("ffxiv_running"), true}}}});
    QCOMPARE(projectionChanges.count(), 1);
    QVERIFY(!controller.capturing());
    QCOMPARE(controller.captureActionLabel(), QString::fromUtf8("开始捕获"));
    QVERIFY(controller.captureActionEnabled());
}

MR_DESKTOP_TEST_SUITE(AppControllerCapture)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QGuiApplication app(argc, argv);
    AppControllerCaptureTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "AppControllerCaptureTests.moc"
