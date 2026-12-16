#include "DesktopTestRunner.h"
#include "SilentSpeechSupport.h"
#include "CollectorRefusalTestSupport.h"
#include "MockBackendTestSupport.h"
#include "ScopedEnvironmentVariable.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "DutyCatalog.h"
#include "Formatters.h"
#include "JobCatalog.h"
#include "IpcFraming.h"
#include "MockBackend.h"
#include "RoleCatalog.h"
#include "RecoveryController.h"
#include "StatsModels.h"
#include "AppSettings.h"
#include "TtsService.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QJsonDocument>
#include <QFile>
#include <QMetaProperty>
#include <QPointer>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextToSpeech>
#include <QUrl>

namespace {

QString firstRoleGroup(const QVariantList &rows, int index)
{
    return rows.at(index).toMap().value(QStringLiteral("role_group")).toString();
}

int sumAttempts(const QVariantList &rows)
{
    int total = 0;
    for (const QVariant &value : rows)
        total += value.toMap().value(QStringLiteral("attempt_count")).toInt();
    return total;
}

QJsonObject validationSnapshot(const QString &state, const QString &reason = {});

class DeferredBackend final : public mr::IBackend
{
public:
    QString backendName() const override { return QStringLiteral("ipc"); }
    bool isConnected() const override { return m_connected; }
    QString connectionDetail() const override
    {
        return m_connected ? QStringLiteral("connected")
                           : QStringLiteral("后台服务尚未连接。");
    }

    mr::BackendReply *request(const QString &messageType,
                              const QJsonObject &payload = {}) override
    {
        auto *reply =
            new mr::BackendReply(QStringLiteral("test-request"), messageType, this);
        m_seenMessages.append(messageType);
        m_seenPayloads.append(payload);
        if (messageType == QLatin1String("SubscribeLiveEvents"))
            ++m_subscribeCalls;

        if (messageType == m_syncFailureType) {
            reply->fail(m_syncFailureCode, m_syncFailureMessage, {}, m_syncFailureRef);
            return reply;
        }

        // The recorded-region probe: a one-row QueryRuns filtered by region only.
        const QJsonObject filter = payload.value(QStringLiteral("filter")).toObject();
        if (answerRegionProbes && messageType == QLatin1String("QueryRuns")
            && filter.keys() == QStringList{QStringLiteral("region")}) {
            const QString region = filter.value(QStringLiteral("region")).toString();
            if (region == failRegionOnce) {
                failRegionOnce.clear();
                QTimer::singleShot(0, reply, [reply] {
                    reply->fail(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timeout"));
                });
                return reply;
            }
            const QJsonObject result{{QStringLiteral("items"), QJsonArray{}},
                                     {QStringLiteral("page_info"),
                                      QJsonObject{{QStringLiteral("page"), 1},
                                                  {QStringLiteral("total"), recordedRuns.value(region)}}}};
            QTimer::singleShot(0, reply, [reply, result] { reply->succeed(result); });
            return reply;
        }

        if (!m_autoRespond) {
            m_pending.append(reply);
            return reply;
        }

        const bool connected = m_connected;
        const QJsonObject response = payloadFor(messageType);
        QPointer<mr::BackendReply> guard(reply);
        QTimer::singleShot(0, this, [guard, connected, response, messageType] {
            if (!guard)
                return;
            if (!connected) {
                guard->fail(QStringLiteral("ERR_INTERNAL"),
                            QString::fromUtf8("后台服务尚未连接。"));
                return;
            }
            mrtest::answerUnmodelled(guard, messageType, response);
        });
        return reply;
    }

    void setConnected(bool connected)
    {
        if (m_connected == connected)
            return;
        m_connected = connected;
        Q_EMIT connectionChanged();
    }

    int subscribeCalls() const { return m_subscribeCalls; }
    const QStringList &seenMessages() const { return m_seenMessages; }
    const QList<QJsonObject> &seenPayloads() const { return m_seenPayloads; }
    qsizetype count(const QString &messageType) const { return m_seenMessages.count(messageType); }
    void setAutoRespond(bool value) { m_autoRespond = value; }
    void setSyncFailureType(const QString &value) { m_syncFailureType = value; }
    void setSyncFailure(const QString &type, const QString &code,
                        const QString &message, const QJsonObject &messageRef = {})
    {
        m_syncFailureType = type;
        m_syncFailureCode = code;
        m_syncFailureMessage = message;
        m_syncFailureRef = messageRef;
    }
    void setProfileStatus(const QString &value) { m_profileStatus = value; }
    void setCaptureState(const QString &value) { m_captureState = value; }

    /// Answer the recorded-region probe from recordedRuns (live records per region),
    /// failing failRegionOnce's first read.
    bool answerRegionProbes = false;
    QHash<QString, int> recordedRuns;
    QString failRegionOnce;

    void completeNext(const QString &messageType, const QJsonObject &payload,
                      bool ok = true, const QString &code = {}, const QString &message = {})
    {
        for (qsizetype i = 0; i < m_pending.size(); ++i) {
            mr::BackendReply *reply = m_pending.at(i);
            if (reply && reply->messageType() == messageType) {
                m_pending.removeAt(i);
                if (ok)
                    reply->succeed(payload);
                else
                    reply->fail(code, message);
                return;
            }
        }
        QFAIL(qPrintable(QStringLiteral("no pending reply for ") + messageType));
    }

    /// Answers every pending \a messageType with \a payload; returns how many.
    int completeEvery(const QString &messageType, const QJsonObject &payload)
    {
        // Taken out first: an answer may send the next request synchronously.
        QList<QPointer<mr::BackendReply>> due;
        for (qsizetype i = 0; i < m_pending.size();) {
            if (m_pending.at(i) && m_pending.at(i)->messageType() == messageType)
                due.append(m_pending.takeAt(i));
            else
                ++i;
        }
        for (const auto &reply : due) {
            if (reply)
                reply->succeed(payload);
        }
        return static_cast<int>(due.size());
    }

private:
    QJsonObject payloadFor(const QString &messageType) const
    {
        if (messageType == QLatin1String("GetStatus")) {
            // profile_status_label is not a contract field: protocolProfileStatus must
            // ignore it (audit 2026-12-02, X2-1).
            return QJsonObject{
                {QStringLiteral("capture"),
                 QJsonObject{{QStringLiteral("state"), m_captureState},
                             {QStringLiteral("npcap_installed"), true},
                             {QStringLiteral("ffxiv_running"), false},
                             {QStringLiteral("profile_status_label"), QStringLiteral("SYNTHETIC_ONLY")}}}};
        }
        if (messageType == QLatin1String("GetCurrentRun"))
            return QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
        if (messageType == QLatin1String("GetProtocolProfileStatus")) {
            return QJsonObject{{QStringLiteral("status"), m_profileStatus},
                               {QStringLiteral("status_label"), m_profileStatus}};
        }
        if (messageType == QLatin1String("GetCaptureValidationStatus"))
            return validationSnapshot(QStringLiteral("IDLE"));
        if (messageType == QLatin1String("GetDashboardStats")) {
            return QJsonObject{
                {QStringLiteral("attempt_count"), 0},
                {QStringLiteral("completed_count"), 0},
                {QStringLiteral("completion_rate"), QJsonValue::Null},
                {QStringLiteral("leave_rate"), QJsonValue::Null},
                {QStringLiteral("cancelled_count"), 0},
                {QStringLiteral("completed_last_7_days"), 0},
                {QStringLiteral("completed_last_30_days"), 0}};
        }
        if (messageType == QLatin1String("QueryRuns")) {
            return QJsonObject{
                {QStringLiteral("items"), QJsonArray{}},
                {QStringLiteral("page"), 1},
                {QStringLiteral("page_size"), 10},
                {QStringLiteral("total"), 0},
                {QStringLiteral("total_pages"), 0}};
        }
        if (messageType == QLatin1String("GetDungeonStats")
            || messageType == QLatin1String("GetJobStats")) {
            return QJsonObject{
                {QStringLiteral("items"), QJsonArray{}},
                {QStringLiteral("page"), 1},
                {QStringLiteral("page_size"), 200},
                {QStringLiteral("total"), 0},
                {QStringLiteral("total_pages"), 0}};
        }
        return QJsonObject{};
    }

    bool m_connected = false;
    bool m_autoRespond = true;
    int m_subscribeCalls = 0;
    QStringList m_seenMessages;
    QList<QJsonObject> m_seenPayloads;
    QList<QPointer<mr::BackendReply>> m_pending;
    QString m_syncFailureType;
    QString m_syncFailureCode = QStringLiteral("ERR_SYNC_TEST");
    QString m_syncFailureMessage = QString::fromUtf8("同步拒绝测试");
    QJsonObject m_syncFailureRef;
    QString m_profileStatus = QStringLiteral("UNVERIFIED");
    QString m_captureState = QStringLiteral("STOPPED");
};

QJsonObject validationSnapshot(const QString &state, const QString &reason)
{
    const bool active = state == QLatin1String("WAITING")
                        || state == QLatin1String("RECORDING")
                        || state == QLatin1String("STOPPING");
    const bool recording = state == QLatin1String("RECORDING")
                           || state == QLatin1String("STOPPING")
                           || state == QLatin1String("COMPLETED");
    QJsonObject status{
        {QStringLiteral("state"), state},
        {QStringLiteral("active"), active},
        {QStringLiteral("reason"), reason.isEmpty() ? state : reason},
        {QStringLiteral("message"), QString::fromUtf8("测试验证状态")},
        {QStringLiteral("session_id"), active || recording
                                          ? QJsonValue(QStringLiteral("validation-test"))
                                          : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("started_at_utc"), recording
                                              ? QJsonValue(QStringLiteral("2026-09-05T00:00:00.000Z"))
                                              : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("ended_at_utc"), state == QLatin1String("COMPLETED")
                                            ? QJsonValue(QStringLiteral("2026-09-05T00:05:00.000Z"))
                                            : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("message_count"), recording ? QJsonValue(12) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("marker_count"), recording ? QJsonValue(1) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("decode_error_count"), recording ? QJsonValue(0) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("queue_dropped"), recording ? QJsonValue(0) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("truncated"), false},
        {QStringLiteral("trace_path"), state == QLatin1String("COMPLETED")
                                          ? QJsonValue(QStringLiteral("D:/trace/session/trace.jsonl"))
                                          : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("sha256_path"), state == QLatin1String("COMPLETED")
                                           ? QJsonValue(QStringLiteral("D:/trace/session/trace.jsonl.sha256"))
                                           : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("sha256"), state == QLatin1String("COMPLETED")
                                      ? QJsonValue(QString(64, QLatin1Char('a')))
                                      : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("error_code"), QJsonValue(QJsonValue::Null)},
    };
    return status;
}

} // namespace

namespace {
class DesktopTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void ipcFraming_roundTripsAndRejectsInvalidPayload();
    void dutyCatalog_fillsLevelAndExpansionByTerritoryWhenContentIdIsMissing();
    void dutyCatalog_projectsAllianceCategoriesWithoutChangingRecordedFacts();
    void dutyCatalog_sameNamesKeepEveryIdentityAndResolveOnlyAnExplicitPreference();
    void ipcEnvelope_readsSuccessErrorAndEventShapes();
    void ipcEnvelope_readsTheErrorsMessageRef();
    void ipcEnvelope_toleratesAdditiveFields();
    void formatters_renderNullsAndDurations();
    void mockBackend_reportsTheMatchAnnouncementBeforeTheDutyIsEntered();
    void ttsService_readsTheVoicesAgainWhenTheAppIsActivated();
    void jobStatsModel_roleBreakdownKeepsFixedOrder();
    void mockStatisticsPagesKeepTheSameTotalWithoutRepeatingRows();
    void jobStatsModel_derivesRoleGroupFromTheContractFields();
    void roleCatalog_mapsEveryRoleToAnExistingIcon();
    void appController_mentorJobChoicesExcludeLimitedJobsButKeepTheirNames();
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
    void appController_recentDutiesKeepEachRunsRegion();
    void appController_offersTheAllianceRaidCategory();
    void appController_rescanBeforeTheFirstStatusStillVerifiesTheDatabase();
    void appController_redetectReadsTheNpcapStatusAgain();
    void appController_recordingPollRefreshesNpcapWithTheCapture();
    void appController_forwardsTheBackupInProgress();
    void appController_keepsTheAdapterListWhenAListingFails();
    void appController_retriesAFailedRecordedRegionRead();
    void appController_regionUnsupportedFollowsTheProfileReply();
    void appController_aBoundCharacterAwaitingItsNameIsNoSecondCharacter();
};
} // namespace

void DesktopTests::ipcFraming_roundTripsAndRejectsInvalidPayload()
{
    const QJsonObject request =
        mr::ipc::makeRequest(QStringLiteral("11111111-1111-1111-1111-111111111111"),
                             QStringLiteral("GetStatus"),
                             QJsonObject{{QStringLiteral("ping"), true}});
    const QByteArray frame = mr::ipc::encodeFrame(request);
    QVERIFY(!frame.isEmpty());

    QByteArray partial = frame.left(3);
    QJsonObject decoded;
    QCOMPARE(mr::ipc::takeFrame(partial, decoded), mr::ipc::FrameStatus::Incomplete);
    QCOMPARE(partial, frame.left(3));

    QByteArray buffer = frame;
    QCOMPARE(mr::ipc::takeFrame(buffer, decoded), mr::ipc::FrameStatus::Ok);
    QCOMPARE(decoded, request);
    QVERIFY(buffer.isEmpty());

    QByteArray oversized;
    oversized.append(static_cast<char>(0x01));
    oversized.append(static_cast<char>(0x00));
    oversized.append(static_cast<char>(0x40));
    oversized.append(static_cast<char>(0x00));
    QCOMPARE(mr::ipc::takeFrame(oversized, decoded), mr::ipc::FrameStatus::Oversized);

    const QByteArray badBody = QByteArrayLiteral("{not-json");
    QByteArray badFrame;
    const quint32 length = static_cast<quint32>(badBody.size());
    badFrame.append(static_cast<char>(length & 0xffU));
    badFrame.append(static_cast<char>((length >> 8U) & 0xffU));
    badFrame.append(static_cast<char>((length >> 16U) & 0xffU));
    badFrame.append(static_cast<char>((length >> 24U) & 0xffU));
    badFrame.append(badBody);
    QCOMPARE(mr::ipc::takeFrame(badFrame, decoded), mr::ipc::FrameStatus::BadJson);
}

void DesktopTests::ipcEnvelope_readsSuccessErrorAndEventShapes()
{
    const QString requestId = QStringLiteral("11111111-1111-1111-1111-111111111111");

    // 1. Success: {ok: true, payload}.
    QJsonObject success;
    success.insert(QStringLiteral("protocol_version"), mr::ipc::kProtocolVersion);
    success.insert(QStringLiteral("request_id"), requestId);
    success.insert(QStringLiteral("message_type"), QStringLiteral("GetVersion"));
    success.insert(QStringLiteral("ok"), true);
    success.insert(QStringLiteral("payload"),
                   QJsonObject{{QStringLiteral("collector_version"), QStringLiteral("0.1.0")}});

    mr::ipc::EnvelopeView view = mr::ipc::readEnvelope(success);
    QCOMPARE(view.kind, mr::ipc::EnvelopeKind::Response);
    QVERIFY(view.ok);
    QCOMPARE(view.requestId, requestId);
    QCOMPARE(view.payload.value(QStringLiteral("collector_version")).toString(),
             QStringLiteral("0.1.0"));
    QVERIFY(view.errorCode.isEmpty());

    // 2. Failure on a known message type: ok = false, the error object wins and
    //    the payload copy is discarded.
    QJsonObject error;
    error.insert(QStringLiteral("code"), QStringLiteral("ERR_IDEMPOTENCY_CONFLICT"));
    error.insert(QStringLiteral("message"), QStringLiteral("conflict"));
    error.insert(QStringLiteral("field"), QStringLiteral("request_id"));
    error.insert(QStringLiteral("retryable"), false);
    error.insert(QStringLiteral("details"),
                 QJsonObject{{QStringLiteral("conflict"), QStringLiteral("idempotency")}});

    QJsonObject failure;
    failure.insert(QStringLiteral("protocol_version"), mr::ipc::kProtocolVersion);
    failure.insert(QStringLiteral("request_id"), requestId);
    failure.insert(QStringLiteral("message_type"), QStringLiteral("CorrectRun"));
    failure.insert(QStringLiteral("ok"), false);
    failure.insert(QStringLiteral("error"), error);
    failure.insert(QStringLiteral("payload"), error);

    view = mr::ipc::readEnvelope(failure);
    QVERIFY(!view.ok);
    QCOMPARE(view.errorCode, QStringLiteral("ERR_IDEMPOTENCY_CONFLICT"));
    QCOMPARE(view.errorMessage, QStringLiteral("conflict"));
    QCOMPARE(view.errorDetails.value(QStringLiteral("conflict")).toString(),
             QStringLiteral("idempotency"));
    QVERIFY(view.payload.isEmpty());

    // 3. The message_type == "Error" branch, with no "error" object at all:
    //    the payload carries the error and the envelope is still a failure.
    QJsonObject unreadable;
    unreadable.insert(QStringLiteral("protocol_version"), mr::ipc::kProtocolVersion);
    unreadable.insert(QStringLiteral("request_id"), requestId);
    unreadable.insert(QStringLiteral("message_type"), QStringLiteral("Error"));
    unreadable.insert(QStringLiteral("payload"),
                      QJsonObject{{QStringLiteral("code"), QStringLiteral("ERR_BAD_REQUEST")},
                                  {QStringLiteral("message"), QStringLiteral("bad json")}});

    view = mr::ipc::readEnvelope(unreadable);
    QVERIFY(!view.ok);
    QCOMPARE(view.errorCode, QStringLiteral("ERR_BAD_REQUEST"));
    QCOMPARE(view.errorMessage, QStringLiteral("bad json"));

    // 4. An event: the payload is the LiveEvent, "kind" and all.
    QJsonObject event;
    event.insert(QStringLiteral("protocol_version"), mr::ipc::kProtocolVersion);
    event.insert(QStringLiteral("request_id"), requestId);
    event.insert(QStringLiteral("message_type"), QStringLiteral("Event"));
    event.insert(QStringLiteral("ok"), true);
    event.insert(QStringLiteral("payload"),
                 QJsonObject{{QStringLiteral("event_type"), QStringLiteral("DiagnosticsMessage")},
                             {QStringLiteral("kind"), QStringLiteral("stats_invalidated")},
                             {QStringLiteral("sequence"), 7}});

    view = mr::ipc::readEnvelope(event);
    QCOMPARE(view.kind, mr::ipc::EnvelopeKind::Event);
    QVERIFY(view.ok);
    QCOMPARE(view.payload.value(QStringLiteral("kind")).toString(),
             QStringLiteral("stats_invalidated"));

    // 5. A failure with no readable code still names one.
    QJsonObject codeless;
    codeless.insert(QStringLiteral("protocol_version"), mr::ipc::kProtocolVersion);
    codeless.insert(QStringLiteral("request_id"), requestId);
    codeless.insert(QStringLiteral("message_type"), QStringLiteral("GetStatus"));
    codeless.insert(QStringLiteral("ok"), false);
    codeless.insert(QStringLiteral("payload"), QJsonObject{});

    view = mr::ipc::readEnvelope(codeless);
    QVERIFY(!view.ok);
    QCOMPARE(view.errorCode, QStringLiteral("ERR_INTERNAL"));
}

void DesktopTests::ipcEnvelope_readsTheErrorsMessageRef()
{
    // contracts/collector-texts.md: $defs/ErrorPayload.message_ref names the
    // sentence in message by catalogue key; the error object is authoritative,
    // the payload copy serves the message_type == "Error" branch.
    const QString requestId = QStringLiteral("33333333-3333-3333-3333-333333333333");
    const QJsonObject ref{{QStringLiteral("key"), QStringLiteral("ipc.field.missing")},
                          {QStringLiteral("args"),
                           QJsonObject{{QStringLiteral("field"), QStringLiteral("run_id")}}}};
    const QJsonObject error{{QStringLiteral("code"), QStringLiteral("ERR_BAD_REQUEST")},
                            {QStringLiteral("message"), QString::fromUtf8("缺少必填字段 run_id。")},
                            {QStringLiteral("message_ref"), ref}};
    QJsonObject failure{{QStringLiteral("protocol_version"), mr::ipc::kProtocolVersion},
                        {QStringLiteral("request_id"), requestId},
                        {QStringLiteral("message_type"), QStringLiteral("CorrectRun")},
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("error"), error},
                        {QStringLiteral("payload"), error}};
    mr::ipc::EnvelopeView view = mr::ipc::readEnvelope(failure);
    QVERIFY(!view.ok);
    QCOMPARE(view.errorRef, ref);
    QCOMPARE(view.errorMessage, QString::fromUtf8("缺少必填字段 run_id。"));

    QJsonObject unreadable{{QStringLiteral("protocol_version"), mr::ipc::kProtocolVersion},
                           {QStringLiteral("request_id"), requestId},
                           {QStringLiteral("message_type"), QStringLiteral("Error")},
                           {QStringLiteral("payload"), error}};
    QCOMPARE(mr::ipc::readEnvelope(unreadable).errorRef, ref);

    // An older Collector sends none, and a malformed one is not a reference.
    QJsonObject older = error;
    older.remove(QStringLiteral("message_ref"));
    failure.insert(QStringLiteral("error"), older);
    QVERIFY(mr::ipc::readEnvelope(failure).errorRef.isEmpty());
    older.insert(QStringLiteral("message_ref"), QStringLiteral("ipc.field.missing"));
    failure.insert(QStringLiteral("error"), older);
    QVERIFY(mr::ipc::readEnvelope(failure).errorRef.isEmpty());

    // A success never carries one.
    QJsonObject success{{QStringLiteral("protocol_version"), mr::ipc::kProtocolVersion},
                        {QStringLiteral("request_id"), requestId},
                        {QStringLiteral("message_type"), QStringLiteral("GetVersion")},
                        {QStringLiteral("ok"), true},
                        {QStringLiteral("payload"), QJsonObject{{QStringLiteral("message_ref"), ref}}}};
    QVERIFY(mr::ipc::readEnvelope(success).errorRef.isEmpty());
}

void DesktopTests::ipcEnvelope_toleratesAdditiveFields()
{
    // The contract only ever grows within protocol_version 1, so a field this
    // build has never heard of must be carried, not rejected.
    QJsonObject envelope;
    envelope.insert(QStringLiteral("protocol_version"), mr::ipc::kProtocolVersion);
    envelope.insert(QStringLiteral("request_id"),
                    QStringLiteral("22222222-2222-2222-2222-222222222222"));
    envelope.insert(QStringLiteral("message_type"), QStringLiteral("GetCurrentRun"));
    envelope.insert(QStringLiteral("ok"), true);
    envelope.insert(QStringLiteral("server_hint"), QStringLiteral("from a newer build"));
    envelope.insert(QStringLiteral("payload"),
                    QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")},
                                {QStringLiteral("run"), QJsonValue::Null},
                                {QStringLiteral("future_field"), 42}});

    const mr::ipc::EnvelopeView view = mr::ipc::readEnvelope(envelope);
    QVERIFY(view.ok);
    QCOMPARE(view.messageType, QStringLiteral("GetCurrentRun"));
    QCOMPARE(view.payload.value(QStringLiteral("state")).toString(), QStringLiteral("IDLE"));
    QCOMPARE(view.payload.value(QStringLiteral("future_field")).toInt(), 42);

    // A frame carrying such a field still round-trips through the framing layer.
    QByteArray buffer = mr::ipc::encodeFrame(envelope);
    QJsonObject decoded;
    QCOMPARE(mr::ipc::takeFrame(buffer, decoded), mr::ipc::FrameStatus::Ok);
    QCOMPARE(decoded, envelope);

    // An envelope that predates "ok" entirely is read as a success, not as an
    // error with no code.
    QJsonObject legacy = envelope;
    legacy.remove(QStringLiteral("ok"));
    QVERIFY(mr::ipc::readEnvelope(legacy).ok);

    // The timestamp helper produces the contract's $defs/UtcTimestamp shape.
    const QString stamp = mr::ipc::utcTimestamp(
        QDateTime(QDate(2026, 9, 4), QTime(11, 22, 33, 456), QTimeZone::UTC));
    QCOMPARE(stamp, QStringLiteral("2026-09-04T11:22:33.456Z"));
}

void DesktopTests::formatters_renderNullsAndDurations()
{
    QCOMPARE(mr::Formatters::dash(), QString::fromUtf8("—"));
    QCOMPARE(mr::Formatters::duration(QVariant()), QString::fromUtf8("—"));
    QCOMPARE(mr::Formatters::duration(-1), QString::fromUtf8("—"));
    QCOMPARE(mr::Formatters::duration(65 * 1000), QStringLiteral("01:05"));
    QCOMPARE(mr::Formatters::duration(((2 * 3600) + (3 * 60) + 4) * 1000),
             QStringLiteral("2:03:04"));
    QCOMPARE(mr::Formatters::percent(QVariant()), QString::fromUtf8("—"));
    QCOMPARE(mr::Formatters::percent(0.996, 1), QStringLiteral("99.6%"));
    QCOMPARE(mr::Formatters::count(42), QStringLiteral("42"));
    QCOMPARE(mr::Formatters::resultLabel(QStringLiteral("DISCONNECTED")),
             QString::fromUtf8("断线"));
    // How the duty was entered: null and a missing key both read as not known, never as a guess.
    QCOMPARE(mr::Formatters::joinedInProgressLabel(QVariant(true)), QString::fromUtf8("中途加入"));
    QCOMPARE(mr::Formatters::joinedInProgressLabel(QVariant(false)), QString::fromUtf8("开局进入"));
    QCOMPARE(mr::Formatters::joinedInProgressLabel(QVariant()), QString::fromUtf8("未知"));
    QCOMPARE(mr::Formatters::joinedInProgressLabel(QVariant(QStringLiteral("true"))), QString::fromUtf8("未知"));
    // The revision log and the run trail name the field and the two director events.
    QCOMPARE(mr::Formatters::fieldLabel(QStringLiteral("joined_in_progress")), QString::fromUtf8("进入方式"));
    QVERIFY(mr::Formatters::revisionFieldVisible(QStringLiteral("joined_in_progress")));
    QCOMPARE(mr::Formatters::revisionFieldValue(QStringLiteral("joined_in_progress"), QVariant()), QString::fromUtf8("未知"));
    QCOMPARE(mr::Formatters::revisionFieldValue(QStringLiteral("joined_in_progress"), QVariant(true)), QString::fromUtf8("中途加入"));
    QCOMPARE(mr::Formatters::eventKindLabel(QStringLiteral("DUTY_COMMENCED")), QString::fromUtf8("副本开始"));
    QCOMPARE(mr::Formatters::runEventLabel(QStringLiteral("DUTY_TIME_REMAINING")), QString::fromUtf8("副本剩余时间"));
    // A duty still being played is stored as UNKNOWN with no end time. The history page read
    // 未知 for it, which is what a finished run with an unconfirmed outcome reads: two different
    // things, and the player asked why a run in progress already had a result.
    const QVariantMap inFlight{{QStringLiteral("source"), QStringLiteral("AUTO_NETWORK")},
                               {QStringLiteral("result"), QStringLiteral("UNKNOWN")},
                               {QStringLiteral("entered_at_utc"), QStringLiteral("2026-09-19T04:44:18.000Z")},
                               {QStringLiteral("ended_at_utc"), QVariant()}};
    QVERIFY(mr::Formatters::runInProgress(inFlight));
    QCOMPARE(mr::Formatters::runResultLabel(inFlight), QString::fromUtf8("进行中"));
    QVariantMap finished = inFlight;
    finished.insert(QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-19T05:01:20.000Z"));
    QVERIFY(!mr::Formatters::runInProgress(finished));
    QCOMPARE(mr::Formatters::runResultLabel(finished), QString::fromUtf8("未知"));
    // A tank is blue in every UI style. "accent" is blue only in classic: it is gold in 艾欧泽亚 and
    // flame orange in Harendotes, where the job statistics drew tanks in the theme's highlight colour.
    QCOMPARE(mr::JobCatalog::tokenForRoleGroup(QString::fromUtf8("坦克")), QStringLiteral("blue"));
    QVariantMap recovered = inFlight;
    recovered.insert(QStringLiteral("pending_review"), true);
    QVERIFY(!mr::Formatters::runInProgress(recovered));
    QVariantMap manual = inFlight;
    manual.insert(QStringLiteral("source"), QStringLiteral("MANUAL"));
    QVERIFY(!mr::Formatters::runInProgress(manual));
    // Live-run states and confidence never reach the player as raw tokens.
    QCOMPARE(mr::Formatters::stateLabel(QStringLiteral("IDLE")),
             QString::fromUtf8("空闲 · 等待匹配"));
    QCOMPARE(mr::Formatters::stateLabel(QStringLiteral("MENTOR_MATCHED")),
             QString::fromUtf8("已匹配导随"));
    QCOMPARE(mr::Formatters::stateLabel(QStringLiteral("ENTERED_DUTY")),
             QString::fromUtf8("已进入副本"));
    QCOMPARE(mr::Formatters::stateLabel(QStringLiteral("UNKNOWN_FINAL_STATE")),
             QString::fromUtf8("未知"));
    QCOMPARE(mr::Formatters::confidenceLabel(QStringLiteral("HIGH")), QString::fromUtf8("高"));
    QCOMPARE(mr::Formatters::confidenceLabel(QString()), QString::fromUtf8("—"));
    // The Collector grades a run when it ends; until then the stored value is only the MEDIUM
    // every run starts with, and showing it reads as a verdict on a run that has none yet.
    QVariantMap ungraded = inFlight;
    ungraded.insert(QStringLiteral("detection_confidence"), QStringLiteral("MEDIUM"));
    QCOMPARE(mr::Formatters::runConfidenceLabel(ungraded), QString::fromUtf8("结束时评定"));
    QVariantMap graded = finished;
    graded.insert(QStringLiteral("detection_confidence"), QStringLiteral("HIGH"));
    QCOMPARE(mr::Formatters::runConfidenceLabel(graded), QString::fromUtf8("高"));

    // 最近有效事件 on the capture page: every contract token has a Chinese name;
    // null and a token this build does not know give nothing (time only). The table
    // is the whole $defs/CaptureStatus.last_valid_event_kind enum (null aside), walked
    // token by token, so a value added to the contract cannot reach the page without a
    // name the way MATCH_ANNOUNCED did (2026-09-21 audit, finding 20). The count is
    // pinned beside it: this binary cannot read the schema file, so growing the enum
    // without growing the table has to fail here.
    const QList<QPair<const char *, const char *>> kinds{
        {"CONTENT_FINDER_POP", "匹配成功"}, {"ZONE_INITIALIZATION", "进入区域"},
        {"ZONE_TERRITORY", "识别所在区域"}, {"DUTY_RESULT", "副本结算"},
        {"PLAYER_JOB", "识别职业"}, {"ZONE_LEFT", "离开副本区域"},
        {"INSTANCE_LEFT", "退出副本"}, {"MATCH_CANCELLED", "匹配取消"},
        {"MATCH_ANNOUNCED", "匹配成功通知"}};
    QCOMPARE(kinds.size(), static_cast<qsizetype>(9));
    for (const auto &kind : kinds) {
        const QString label = mr::Formatters::eventKindLabel(QString::fromLatin1(kind.first));
        QVERIFY2(!label.isEmpty(), kind.first);
        QCOMPARE(label, QString::fromUtf8(kind.second));
    }
    // The queue pop and the server's announcement are two different events; a player
    // reading the capture page must be able to tell which one the time belongs to.
    QVERIFY(mr::Formatters::eventKindLabel(QStringLiteral("MATCH_ANNOUNCED"))
            != mr::Formatters::eventKindLabel(QStringLiteral("CONTENT_FINDER_POP")));
    QVERIFY(mr::Formatters::eventKindLabel(QString()).isEmpty());
    QVERIFY(mr::Formatters::eventKindLabel(QStringLiteral("SOMETHING_NEW")).isEmpty());

    // 最近失败 rows: a Chinese sentence per refusal code, never hex or a token.
    for (const char *code : {"E_UNKNOWN_OPCODE", "E_LEN_MISMATCH", "E_OFFSET_OOB",
                             "E_FIELD_CONSTRAINT", "E_PROFILE_UNSUPPORTED", "E_INTERNAL",
                             "E_FROM_THE_FUTURE"}) {
        const QString label = mr::Formatters::parserErrorLabel(QString::fromLatin1(code));
        QVERIFY2(!label.isEmpty(), code);
        QVERIFY2(!label.contains(QStringLiteral("0x")) && !label.contains(QLatin1Char('_')), code);
    }
    QCOMPARE(mr::Formatters::parserErrorLabel(QStringLiteral("E_LEN_MISMATCH")),
             QString::fromUtf8("游戏数据的格式不符合预期，已跳过"));
}

void DesktopTests::mockBackend_reportsTheMatchAnnouncementBeforeTheDutyIsEntered()
{
    // The offline backend has to be able to produce every token the capture page can
    // render, or a missing label is never seen until a player hits it live: the mock
    // reported DUTY_RESULT in every fixture, so MATCH_ANNOUNCED was unreachable
    // (2026-09-21 audit, finding 20). Matched-but-not-entered is where the Collector
    // reports it, and it is the fixture `--live matched` arms for screenshots.
    mr::MockBackend backend;
    backend.setLiveMode(mr::MockBackend::LiveMode::Matched);

    const mrtest::Answer status = mrtest::ask(backend, QStringLiteral("GetCaptureStatus"));
    QVERIFY(status.ok);
    QCOMPARE(status.payload.value(QStringLiteral("last_valid_event_kind")).toString(),
             QStringLiteral("MATCH_ANNOUNCED"));
    QVERIFY(!mr::Formatters::eventKindLabel(
                 status.payload.value(QStringLiteral("last_valid_event_kind")).toString())
                 .isEmpty());
    // The time is set with the kind, the way the contract requires of the Collector.
    QVERIFY(!status.payload.value(QStringLiteral("last_valid_event_at_utc")).toString().isEmpty());

    // Every other fixture keeps the settled duty result: this changes one scenario,
    // not the projection the rest of the capture-page tests read.
    mr::MockBackend entered;
    const mrtest::Answer enteredStatus = mrtest::ask(entered, QStringLiteral("GetCaptureStatus"));
    QVERIFY(enteredStatus.ok);
    QCOMPARE(enteredStatus.payload.value(QStringLiteral("last_valid_event_kind")).toString(),
             QStringLiteral("DUTY_RESULT"));
}

// Review I4-4: a voice added through 「打开 Windows 语音设置」 appears when the player
// comes back to the app; the list was read once per process before.
void DesktopTests::ttsService_readsTheVoicesAgainWhenTheAppIsActivated()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    mr::AppSettings settings(dir.filePath(QStringLiteral("desktop.ini")), nullptr);
    mr::TtsService tts(&settings, nullptr, mr::TtsService::EngineMode::Mock);
    MR_REQUIRE_SILENT_SPEECH(&tts);
    auto *engine = tts.findChild<QTextToSpeech *>();
    QTRY_COMPARE(engine->state(), QTextToSpeech::Ready);
    QTRY_VERIFY(!tts.voices().isEmpty());
    // The mock engine has no Chinese voice: the page offers the Windows speech settings.
    QVERIFY(tts.languageVoiceMissing());

    QSignalSpy reread(&tts, &mr::TtsService::voicesChanged);
    QVERIFY(reread.isValid());
    Q_EMIT qGuiApp->applicationStateChanged(Qt::ApplicationInactive);
    QCOMPARE(reread.count(), 0);
    Q_EMIT qGuiApp->applicationStateChanged(Qt::ApplicationActive);
    QTRY_VERIFY(reread.count() > 0);
    QVERIFY(!tts.voices().isEmpty());
    QCOMPARE(engine->state(), QTextToSpeech::Ready);
}

void DesktopTests::mockStatisticsPagesKeepTheSameTotalWithoutRepeatingRows()
{
    mr::MockBackend backend;
    for (const QString &type : {QStringLiteral("GetDungeonStats"), QStringLiteral("GetJobStats")}) {
        const auto query = [&backend, &type](int page, int size) {
            return mrtest::ask(backend, type, {{"page", page}, {"page_size", size}});
        };
        const mrtest::Answer all = query(1, 200);
        QVERIFY(all.ok);
        const auto expected = all.payload.value("items").toArray();
        QVERIFY(expected.size() > 2);
        QJsonArray collected;
        for (int page = 1; collected.size() < expected.size(); ++page) {
            const mrtest::Answer response = query(page, 2);
            QVERIFY(response.ok);
            QCOMPARE(response.payload.value("page_info").toObject().value("total").toInt(), expected.size());
            QCOMPARE(response.payload.value("page_info").toObject().value("page").toInt(), page);
            const auto items = response.payload.value("items").toArray();
            QVERIFY(!items.isEmpty());
            for (const auto &item : items)
                collected.append(item);
        }
        QCOMPARE(collected, expected);
    }
}

void DesktopTests::jobStatsModel_roleBreakdownKeepsFixedOrder()
{
    mr::MockBackend backend;
    mr::JobStatsModel model;
    model.setBackend(&backend);

    QCOMPARE(static_cast<int>(mr::StatsRowsModel::RowRole), Qt::UserRole + 1);
    QCOMPARE(model.roleNames().value(Qt::UserRole + 1), QByteArray("row"));
    model.reload();
    QTRY_VERIFY_WITH_TIMEOUT(model.rowCount() > 0, 3000);
    QCOMPARE(model.data(model.index(0), Qt::UserRole + 1).toMap(), model.rowAt(0));
    QVERIFY(!model.data(model.index(0), Qt::UserRole).isValid());

    const QVariantList roles = model.roleBreakdown();
    QCOMPARE(roles.size(), 6);
    QCOMPARE(firstRoleGroup(roles, 0), QString::fromUtf8("坦克"));
    QCOMPARE(firstRoleGroup(roles, 1), QString::fromUtf8("治疗"));
    QCOMPARE(firstRoleGroup(roles, 5), QString::fromUtf8("未知"));
    QCOMPARE(sumAttempts(roles), model.totalAttemptCount());
}

void DesktopTests::roleCatalog_mapsEveryRoleToAnExistingIcon()
{
    mr::RoleCatalog roles;

    const QStringList groups = mr::RoleCatalog::roleGroups();
    QCOMPARE(groups.size(), 6);
    QCOMPARE(groups.first(), QString::fromUtf8("坦克"));
    QCOMPARE(groups.last(), QString::fromUtf8("未知"));

    // The legend order must line up with JobStatsModel::roleBreakdown().
    const QStringList expectedKeys{QStringLiteral("tank"),
                                   QStringLiteral("healer"),
                                   QStringLiteral("melee"),
                                   QStringLiteral("ranged"),
                                   QStringLiteral("magic"),
                                   QStringLiteral("allrounder")};

    // The player's own extracted glyphs, in a folder of the test's own.
    QTemporaryDir own;
    QVERIFY(own.isValid());
    const mrtest::ScopedEnvironmentVariable localAppData("LOCALAPPDATA", own.path().toUtf8());
    for (int i = 0; i < groups.size(); ++i) {
        const QString &group = groups.at(i);
        QCOMPARE(mr::RoleCatalog::roleKey(group), expectedKeys.at(i));

        // Game art is not bundled in a distributable build: the source is then empty and
        // RoleIcon draws its badge. A personal build (MR_BUNDLE_GAME_ICONS) resolves it.
        const QString relative = QStringLiteral("roles/") + expectedKeys.at(i) + QStringLiteral(".png");
        const QString bundled = QStringLiteral(":/resources/icons/") + relative;
        QCOMPARE(roles.roleIconSource(group),
                 QFile::exists(bundled) ? QStringLiteral("qrc") + bundled : QString());
        // A glyph the player extracted comes first.
        const QString extracted = QDir(own.path()).filePath(QStringLiteral("MentorRecorder/icons/") + relative);
        QVERIFY(QDir().mkpath(QFileInfo(extracted).absolutePath()));
        QFile file(extracted);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("png") == 3);
        file.close();
        QCOMPARE(roles.roleIconSource(group), QUrl::fromLocalFile(extracted).toString());
    }

    // Anything unmapped - a null role, an empty string, the coarse DPS bucket,
    // a job the catalogue has never seen - falls back to All-Rounder.
    const QString allrounder = roles.roleIconSource(QString::fromUtf8("未知"));
    QVERIFY(allrounder.endsWith(QStringLiteral("/roles/allrounder.png")));
    QCOMPARE(roles.roleIconSource(QString()), allrounder);
    QCOMPARE(roles.roleIconSource(QStringLiteral("DPS")), allrounder);
    QCOMPARE(roles.roleIconSource(QString::fromUtf8("其他")), allrounder);
    QCOMPARE(mr::RoleCatalog::roleKey(QString()), QStringLiteral("allrounder"));

    // Coarse English aliases still resolve to the right glyph.
    QCOMPARE(mr::RoleCatalog::roleKey(QStringLiteral("TANK")), QStringLiteral("tank"));
    QCOMPARE(mr::RoleCatalog::roleKey(QStringLiteral("HEALER")), QStringLiteral("healer"));

    // The manifest that drives the mapping ships with the icons.
    QVERIFY(QFile::exists(QStringLiteral(":/resources/icons/roles/manifest.json")));
}

void DesktopTests::jobStatsModel_derivesRoleGroupFromTheContractFields()
{
    const auto group = [](const QJsonObject &row) {
        return mr::JobStatsModel::roleGroupOf(row);
    };

    // role_group is not a contract field: a row that carries one anyway is grouped by
    // its job like any other (audit 2026-12-02, X2-3).
    QCOMPARE(group({{QStringLiteral("role_group"), QString::fromUtf8("远程物理")},
                    {QStringLiteral("job_id"), 19}}),
             QString::fromUtf8("坦克"));

    // ipc-v1's $defs/JobStatsRow has job_id and the coarse role only; the fine
    // group comes from the shipping job catalogue.
    QCOMPARE(group({{QStringLiteral("job_id"), 19}, {QStringLiteral("role"), QStringLiteral("TANK")}}),
             QString::fromUtf8("坦克"));
    QCOMPARE(group({{QStringLiteral("job_id"), 24},
                    {QStringLiteral("role"), QStringLiteral("HEALER")}}),
             QString::fromUtf8("治疗"));

    // No job_id: the coarse role is all there is. TANK and HEALER still map;
    // a DPS whose job is unknown must stay 未知 rather than be guessed into a
    // melee / ranged / magic bucket.
    QCOMPARE(group({{QStringLiteral("job_id"), QJsonValue::Null},
                    {QStringLiteral("role"), QStringLiteral("TANK")}}),
             QString::fromUtf8("坦克"));
    QCOMPARE(group({{QStringLiteral("job_id"), QJsonValue::Null},
                    {QStringLiteral("role"), QStringLiteral("DPS")}}),
             QString::fromUtf8("未知"));
    QCOMPARE(group({{QStringLiteral("job_id"), QJsonValue::Null},
                    {QStringLiteral("role"), QStringLiteral("UNKNOWN")}}),
             QString::fromUtf8("未知"));
    QCOMPARE(group({}), QString::fromUtf8("未知"));
}

void DesktopTests::appController_mentorJobChoicesExcludeLimitedJobsButKeepTheirNames()
{
    mr::MockBackend backend;
    mr::AppController controller(&backend, nullptr);
    QSet<int> choices;
    const QVariantList options = controller.battleJobOptions();
    for (const QVariant &value : options)
        choices.insert(value.toMap().value(QStringLiteral("job_id")).toInt());

    const QSet<int> mentorJobs = {19, 20, 21, 22, 23, 24, 25, 27, 28, 30, 31,
                                 32, 33, 34, 35, 37, 38, 39, 40, 41, 42};
    QCOMPARE(choices, mentorJobs);

    // Old/imported records still need the complete catalogue for display.
    const mr::JobCatalog catalogue;
    QCOMPARE(controller.battleJobOptions(), catalogue.battleJobs());
    QSet<int> catalogueChoices;
    const QVariantList catalogueJobs = catalogue.battleJobs();
    for (const QVariant &value : catalogueJobs)
        catalogueChoices.insert(value.toMap().value(QStringLiteral("job_id")).toInt());
    QCOMPARE(catalogueChoices, mentorJobs);
    QCOMPARE(catalogue.jobName(36), QString::fromUtf8("青魔法师"));
    QCOMPARE(catalogue.jobName(43), QString::fromUtf8("驯兽师"));
}

void DesktopTests::appController_rebuildsDutyOptionsAndHandlesCaptureFailure()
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

void DesktopTests::appController_subscribesAndRefreshesAfterDelayedBackendConnect()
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

void DesktopTests::appController_routesValidationAndBlocksDuplicateCommands()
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

void DesktopTests::appController_handlesSynchronousValidationFailure()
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

void DesktopTests::appController_persistentlyReportsUnsupportedOldCollector()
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
void DesktopTests::appController_saysPlainlyThatAnOldServiceCannotValidate()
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
void DesktopTests::appController_rescanNamesTheRunningGameWithoutProcessDetails()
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

void DesktopTests::appController_recentDutiesKeepEachRunsRegion()
{
    // 最近打过 looks each run up in its own region's catalogue: a duty only TC has
    // is offered to a TC record, a duty played on TC is not a CN chip, and one
    // region's runs never take another region's five places (review I1-4).
    const auto run = [](int contentId, const char *region) {
        return QJsonObject{{QStringLiteral("content_id"), contentId},
                           {QStringLiteral("region"), QString::fromLatin1(region)}};
    };
    QJsonArray runs{run(1029, "TC"), run(4, "TC")};
    for (int id : {4, 2, 3, 11, 15, 239})
        runs.append(run(id, "CN"));
    QStringList got;
    const QVariantList recent = mr::AppController::recentDutiesFromRuns(runs, 5);
    for (const QVariant &value : recent) {
        const QVariantMap row = value.toMap();
        got.append(row.value(QStringLiteral("region")).toString() + QLatin1Char(':')
                   + QString::number(row.value(QStringLiteral("content_id")).toLongLong()));
    }
    QCOMPARE(got, (QStringList{QStringLiteral("TC:1029"), QStringLiteral("TC:4"), QStringLiteral("CN:4"),
                               QStringLiteral("CN:2"), QStringLiteral("CN:3"), QStringLiteral("CN:11"),
                               QStringLiteral("CN:15")}));
}

void DesktopTests::appController_offersTheAllianceRaidCategory()
{
    // The Collector files standard 24-player raids under 团队任务 and filters on it;
    // the type pickers offer it next to 大型任务 (review K3-2).
    DeferredBackend backend;
    mr::AppController controller(&backend, nullptr);
    const QVariantList options = controller.categoryOptions();
    const auto alliance = options.indexOf(QString::fromUtf8("团队任务"));
    QVERIFY(alliance > 0);
    QCOMPARE(alliance, options.indexOf(QString::fromUtf8("大型任务")) + 1);
}

void DesktopTests::appController_rescanBeforeTheFirstStatusStillVerifiesTheDatabase()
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

void DesktopTests::appController_redetectReadsTheNpcapStatusAgain()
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

void DesktopTests::appController_recordingPollRefreshesNpcapWithTheCapture()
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

void DesktopTests::appController_forwardsTheBackupInProgress()
{
    // 设置 · 数据 binds App.backupRunning: a disabled 立即备份 with its turning ring
    // while one backup is on the wire (review K1-8, ExportController's flag).
    DeferredBackend backend;
    backend.setConnected(true);
    mr::AppController controller(&backend, nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(backend.count(QStringLiteral("GetStatus")) >= 1, 3000);
    QTest::qWait(50);
    backend.setAutoRespond(false);
    QSignalSpy changes(&controller, &mr::AppController::backupRunningChanged);
    QVERIFY(!controller.property("backupRunning").toBool());
    controller.backupDatabase();
    QVERIFY(controller.property("backupRunning").toBool());
    QCOMPARE(changes.count(), 1);
    backend.completeNext(QStringLiteral("BackupDatabase"),
                         QJsonObject{{QStringLiteral("backup_path"), QStringLiteral("D:/backups/mentor.db")}});
    QVERIFY(!controller.property("backupRunning").toBool());
    QCOMPARE(changes.count(), 2);
}

void DesktopTests::appController_keepsTheAdapterListWhenAListingFails()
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

void DesktopTests::appController_retriesAFailedRecordedRegionRead()
{
    // Review 2026-11-20 I1-1: one failed read of the four recorded-region probes left
    // the interface language's region in force for the session. The failed round shows
    // every region, and the read is tried again until the records decide.
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
    DeferredBackend backend;
    backend.answerRegionProbes = true;
    backend.recordedRuns.insert(QStringLiteral("TC"), 3);
    backend.failRegionOnce = QStringLiteral("GLOBAL");
    mr::AppController controller(&backend, &settings, nullptr, nullptr, mr::TtsService::EngineMode::Mock);
    backend.setConnected(true);
    QTRY_COMPARE(controller.recordRegion(), QString());
    QTRY_COMPARE_WITH_TIMEOUT(controller.recordRegion(), QStringLiteral("TC"), 10000);
    // The automatic default is never stored as a pick.
    QCOMPARE(settings.value(QStringLiteral("dashboard/record_region"), QStringLiteral("AUTO")),
             QStringLiteral("AUTO"));
}

void DesktopTests::appController_regionUnsupportedFollowsTheProfileReply()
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

void DesktopTests::appController_aBoundCharacterAwaitingItsNameIsNoSecondCharacter()
{
    // Owner decision 2026-11-20 (audit K1-2): a character bound to the region's only
    // profile, whose naming offer is open or put off with 「以后再说」, does not turn on
    // the character column, filter and 改角色; a character bound to no profile does.
    DeferredBackend backend;
    backend.setAutoRespond(false);
    mr::AppController controller(&backend, nullptr);
    backend.setConnected(true);
    const auto identity = [](int id, const QString &state) {
        QJsonObject value{{QStringLiteral("identity_id"), id}, {QStringLiteral("region"), QStringLiteral("CN")},
                          {QStringLiteral("state"), state},
                          {QStringLiteral("first_seen_at_utc"), QStringLiteral("2026-11-01T00:00:00.000Z")},
                          {QStringLiteral("last_seen_at_utc"), QStringLiteral("2026-11-20T00:00:00.000Z")},
                          {QStringLiteral("run_count"), 0}};
        if (state == QLatin1String("BOUND"))
            value.insert(QStringLiteral("registration_profile_id"), 1);
        return value;
    };
    const QJsonArray profiles{QJsonObject{{QStringLiteral("profile_id"), 1}, {QStringLiteral("region"), QStringLiteral("CN")}}};
    QVERIFY(backend.completeEvery(QStringLiteral("GetDashboardStats"),
                                  QJsonObject{{QStringLiteral("profiles"), profiles},
                                              {QStringLiteral("identities"), QJsonArray{identity(5, QStringLiteral("BOUND"))}}}) >= 1);
    QCOMPARE(controller.pendingCharacterIdentities(QStringLiteral("CN")).size(), 1);
    QVERIFY(!controller.characterFeaturesVisible(QStringLiteral("CN")));
    QVERIFY(!controller.characterFeaturesVisible(QString()));
    controller.dismissCharacterRegistration(5);
    QVERIFY(controller.pendingCharacterIdentities(QStringLiteral("CN")).isEmpty());
    QVERIFY(!controller.characterFeaturesVisible(QStringLiteral("CN")));

    controller.refreshDashboard();
    QVERIFY(backend.completeEvery(QStringLiteral("GetDashboardStats"),
                                  QJsonObject{{QStringLiteral("profiles"), profiles},
                                              {QStringLiteral("identities"),
                                               QJsonArray{identity(5, QStringLiteral("BOUND")),
                                                          identity(6, QStringLiteral("PENDING"))}}}) >= 1);
    QVERIFY(controller.characterFeaturesVisible(QStringLiteral("CN")));
    QVERIFY(controller.characterFeaturesVisible(QString()));
}

void DesktopTests::appController_ignoresStaleValidationStatusAfterStop()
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

void DesktopTests::appController_disconnectMakesValidationUnknownAndReconnectOnlyPolls()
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

void DesktopTests::appController_keepsRecordingOnTransientStatusFailureAndRecovers()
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

void DesktopTests::appController_gatesMarkersAndUsesFormalCaptureForVerifiedProfile()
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

void DesktopTests::appController_stopWhileMarkerPendingDoesNotLatchBusy()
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

void DesktopTests::appController_ignoresStaleFormalCallbacksAfterReconnect()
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

void DesktopTests::appController_prioritizesCurrentFormalCaptureOverTerminalValidation()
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

void DesktopTests::appController_waitsForValidationModeBeforeNewStart()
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

void DesktopTests::appController_notifiesAggregateCaptureProjectionForFormalStatus()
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

// A run identified from its zone alone (schema 8: duty_source = TERRITORY) has
// no content_id, so the 资料片 · 等级 line stayed empty in the history list even
// though the catalogue knows the duty by its territory_id.
void DesktopTests::dutyCatalog_sameNamesKeepEveryIdentityAndResolveOnlyAnExplicitPreference()
{
    const auto *catalog = mr::DutyCatalog::shared();
    QHash<QString, QSet<qint64>> idsByName;
    const QVariantList duties = catalog->allDuties();
    for (const auto &value : duties) {
        const auto row = value.toMap();
        idsByName[row.value("duty_name").toString()].insert(row.value("content_id").toLongLong());
    }
    int ambiguousGroups = 0;
    for (auto it = idsByName.cbegin(); it != idsByName.cend(); ++it) {
        if (it.value().size() < 2) continue;
        ++ambiguousGroups;
        for (qint64 id : it.value())
            QVERIFY(catalog->lookup(id).value("name_ambiguous").toBool());
        const auto match = catalog->findByName(it.key());
        if (it.key() == QString::fromUtf8("阿修罗歼灭战"))
            QCOMPARE(match.value("content_id").toInt(), 944);
        else
            QVERIFY2(match.isEmpty(), qPrintable(it.key()));
        QVERIFY(catalog->findByName(it.key(), QStringLiteral("GLOBAL")).isEmpty());
    }
    QCOMPARE(ambiguousGroups, 17);
    QCOMPARE(catalog->lookup(69).value("duty_name"), catalog->lookup(944).value("duty_name"));
    QCOMPARE(catalog->findByName(QString::fromUtf8("伊弗利特讨伐战")).value("content_id"),
             catalog->lookup(56).value("content_id"));
    QVERIFY(catalog->findByName(QString::fromUtf8("阿修罗歼殛战")).isEmpty());
    QVERIFY(catalog->findByName(QString::fromUtf8("阿修罗")).isEmpty());
}

void DesktopTests::dutyCatalog_projectsAllianceCategoriesWithoutChangingRecordedFacts()
{
    const auto *catalogue = mr::DutyCatalog::shared();
    const QString raid = QString::fromUtf8("大型任务");
    const QString alliance = QString::fromUtf8("团队任务");
    for (int id : {92, 102, 111, 120, 168, 220, 281, 550, 636, 700, 736, 779,
                   866, 911, 962, 1015, 1058, 1117}) {
        QCOMPARE(catalogue->lookup(id).value("duty_category").toString(), alliance);
        const QVariantMap original{{"content_id", id}, {"region", "CN"}, {"duty_category", raid}};
        QCOMPARE(catalogue->enrich(original).value("duty_category").toString(), alliance);
        QCOMPARE(original.value("duty_category").toString(), raid);
        QVariantMap custom = original;
        custom.insert("duty_category", QString::fromUtf8("个人分类"));
        QCOMPARE(catalogue->enrich(custom).value("duty_category"), custom.value("duty_category"));
    }
    QCOMPARE(catalogue->lookup(986).value("duty_category").toString(), raid);
    const QVariantMap water = catalogue->lookup(92);
    const QVariantMap byTerritory{{"territory_id", water.value("territory_id")},
                                  {"region", "CN"}, {"duty_category", raid}};
    QCOMPARE(catalogue->enrich(byTerritory).value("duty_category").toString(), alliance);
    QVariantMap unknown = byTerritory;
    unknown.insert("content_id", 999999);
    QCOMPARE(catalogue->enrich(unknown).value("duty_category").toString(), raid);
    for (const QVariant &invalid : {QVariant(QStringLiteral("92")), QVariant(91.6), QVariant(true)}) {
        unknown.insert("content_id", invalid);
        QCOMPARE(catalogue->enrich(unknown).value("duty_category").toString(), raid);
    }
    for (const QVariant &invalid : {QVariant(QStringLiteral("174")), QVariant(173.6), QVariant(true)}) {
        QVariantMap badTerritory = byTerritory;
        badTerritory.insert("territory_id", invalid);
        QCOMPARE(catalogue->enrich(badTerritory).value("duty_category").toString(), raid);
    }
}

void DesktopTests::dutyCatalog_fillsLevelAndExpansionByTerritoryWhenContentIdIsMissing()
{
    const auto *catalogue = mr::DutyCatalog::shared();
    QVERIFY(catalogue->count() > 0);

    // 险峻峡谷塞尔法特尔溪谷: content_id 182, territory 1113, Heavensward 60.
    const QVariantMap byId = catalogue->lookup(182);
    QVERIFY(!byId.isEmpty());
    QCOMPARE(byId.value(QStringLiteral("territory_id")).toLongLong(), static_cast<qint64>(1113));

    QVariantMap run;
    run.insert(QStringLiteral("content_id"), QVariant::fromValue(nullptr));
    run.insert(QStringLiteral("territory_id"), 1113);
    run.insert(QStringLiteral("duty_name"), QString::fromUtf8("险峻峡谷塞尔法特尔溪谷"));
    const QVariantMap enriched = catalogue->enrich(run);
    QCOMPARE(enriched.value(QStringLiteral("duty_expansion")).toString(),
             byId.value(QStringLiteral("duty_expansion")).toString());
    QCOMPARE(enriched.value(QStringLiteral("duty_level")).toInt(),
             byId.value(QStringLiteral("duty_level")).toInt());
    // The zone never supplies an identity the record does not have.
    QVERIFY(enriched.value(QStringLiteral("content_id")).isNull());
    QCOMPARE(enriched.value(QStringLiteral("duty_name")).toString(),
             QString::fromUtf8("险峻峡谷塞尔法特尔溪谷"));

    // An unknown zone, or none at all, changes nothing.
    QVERIFY(catalogue->lookupByTerritory(QVariant()).isEmpty());
    QVERIFY(catalogue->lookupByTerritory(999999).isEmpty());
    QVariantMap bare;
    bare.insert(QStringLiteral("territory_id"), 999999);
    QCOMPARE(catalogue->enrich(bare), bare);

    // Zones shared by several duties only yield what all of them agree on.
    QHash<qint64, QList<qint64>> byTerritory;
    const QVariantList allDuties = catalogue->allDuties();
    for (const QVariant &row : allDuties) {
        const QVariantMap duty = row.toMap();
        if (duty.contains(QStringLiteral("territory_id")))
            byTerritory[duty.value(QStringLiteral("territory_id")).toLongLong()]
                .append(duty.value(QStringLiteral("content_id")).toLongLong());
    }
    for (auto it = byTerritory.cbegin(); it != byTerritory.cend(); ++it) {
        if (it.value().size() < 2)
            continue;
        const QVariantMap shared = catalogue->lookupByTerritory(it.key());
        QVERIFY(!shared.contains(QStringLiteral("content_id")));
        QVERIFY(!shared.contains(QStringLiteral("duty_name")));
        for (qint64 contentId : it.value()) {
            const QVariantMap duty = catalogue->lookup(contentId);
            for (auto field = shared.cbegin(); field != shared.cend(); ++field)
                QCOMPARE(duty.value(field.key()), field.value());
        }
    }
}

MR_DESKTOP_TEST_SUITE(Desktop)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QGuiApplication app(argc, argv);
    DesktopTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DesktopTests.moc"
