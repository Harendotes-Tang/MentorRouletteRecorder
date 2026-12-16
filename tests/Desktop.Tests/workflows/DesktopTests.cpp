// IPC framing, formatting, job statistics and the duty catalogue. AppController is tested in the
// AppController*Tests.cpp suites beside this file.

#include "DesktopTestRunner.h"
#include "SilentSpeechSupport.h"
#include "MockBackendTestSupport.h"
#include "ScopedEnvironmentVariable.h"
#include "TestCollectorGuard.h"
#include "DutyCatalog.h"
#include "Formatters.h"
#include "JobCatalog.h"
#include "IpcFraming.h"
#include "MockBackend.h"
#include "RoleCatalog.h"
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
