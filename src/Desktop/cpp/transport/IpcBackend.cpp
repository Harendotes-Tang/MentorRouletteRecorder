#include "IpcBackend.h"

#include "IpcFraming.h"

#include <QJsonArray>
#include <QJsonValue>

#include <memory>
#include <vector>

namespace mr {
namespace {

// ---------------------------------------------------------------------------
// A backend that answers nothing and only records what it was asked to send.
// It is what makes buildRequestForTest honest: the samples come out of the very
// same IBackend wrappers the UI calls, not out of a second copy of them.
// ---------------------------------------------------------------------------
class CapturingBackend final : public IBackend
{
public:
    explicit CapturingBackend(QObject *parent = nullptr) : IBackend(parent) {}

    QString backendName() const override { return QStringLiteral("capture"); }
    bool isConnected() const override { return false; }

    BackendReply *request(const QString &messageType, const QJsonObject &payload) override
    {
        m_messageType = messageType;
        m_payload = payload;
        // These replies never complete; the capture backend keeps them until its scope ends.
        m_replies.push_back(std::make_unique<BackendReply>(QStringLiteral("unused"), messageType));
        return m_replies.back().get();
    }

    QString messageType() const { return m_messageType; }
    QJsonObject payload() const { return m_payload; }

private:
    QString m_messageType;
    QJsonObject m_payload;
    std::vector<std::unique_ptr<BackendReply>> m_replies;
};

QJsonObject objectArg(const QJsonObject &args, const char *name)
{
    return args.value(QLatin1String(name)).toObject();
}

QString stringArg(const QJsonObject &args, const char *name)
{
    return args.value(QLatin1String(name)).toString();
}

int intArg(const QJsonObject &args, const char *name, int fallback)
{
    const QJsonValue value = args.value(QLatin1String(name));
    return value.isDouble() ? value.toInt() : fallback;
}

QList<int> intListArg(const QJsonObject &args, const char *name)
{
    QList<int> values;
    const QJsonArray items = args.value(QLatin1String(name)).toArray();
    for (const auto &value : items)
        values.append(value.toInt());
    return values;
}

QStringList stringListArg(const QJsonObject &args, const char *name)
{
    QStringList values;
    const QJsonArray items = args.value(QLatin1String(name)).toArray();
    for (const auto &value : items)
        values.append(value.toString());
    return values;
}

} // namespace

IpcBackend::IpcBackend(QObject *parent, const QString &serverName)
    : IBackend(parent)
    , m_client(new IpcClient(this))
{
    if (!serverName.isEmpty())
        m_client->setServerName(serverName);
    connect(m_client, &IpcClient::connectionChanged,
            this, &IBackend::connectionChanged);
    connect(m_client, &IpcClient::liveEventsStalled, this, &IBackend::liveEventsStalled);
    connect(m_client, &IpcClient::eventReceived, this,
            [this](const QJsonObject &event) { Q_EMIT liveEvent(event.toVariantMap()); });
    m_client->start();
}

bool IpcBackend::isConnected() const
{
    return m_client->isConnected();
}

QString IpcBackend::connectionDetail() const
{
    if (m_client->isConnected())
        return m_client->serverName();
    const QString error = m_client->lastError();
    return error.isEmpty()
               ? tr("后台服务尚未连接 · %1").arg(m_client->serverName())
               : tr("后台服务尚未连接 · %1").arg(error);
}

BackendReply *IpcBackend::request(const QString &messageType, const QJsonObject &payload)
{
    return requestWithId(messageType, payload, QString());
}

BackendReply *IpcBackend::requestWithId(const QString &messageType, const QJsonObject &payload,
                                        const QString &requestId)
{
    auto *reply = new BackendReply(requestId.isEmpty() ? ipc::newRequestId() : requestId,
                                   messageType, this);
    m_client->send(reply, messageType, payload);
    return reply;
}

const char *IpcBackend::testRequestId()
{
    return "11111111-2222-4333-8444-555555555555";
}

QJsonObject IpcBackend::buildRequestForTest(const QString &messageType,
                                            const QJsonObject &args)
{
    CapturingBackend backend;

    if (messageType == QLatin1String("GetVersion")) {
        backend.getVersion();
    } else if (messageType == QLatin1String("GetStatus")) {
        backend.getStatus();
    } else if (messageType == QLatin1String("GetCaptureStatus")) {
        backend.getCaptureStatus();
    } else if (messageType == QLatin1String("StartCaptureValidation")) {
        backend.startCaptureValidation(stringArg(args, "adapter_id"));
    } else if (messageType == QLatin1String("GetCaptureValidationStatus")) {
        backend.getCaptureValidationStatus();
    } else if (messageType == QLatin1String("AddCaptureValidationMarker")) {
        backend.addCaptureValidationMarker(stringArg(args, "marker"));
    } else if (messageType == QLatin1String("StopCaptureValidation")) {
        backend.stopCaptureValidation();
    } else if (messageType == QLatin1String("ConfirmCalibration")) {
        backend.confirmCalibration(args.value(QLatin1String("verdicts")).toArray());
    } else if (messageType == QLatin1String("DiscardCalibration")) {
        backend.discardCalibration();
    } else if (messageType == QLatin1String("GetCalibrationShareCode")) {
        backend.getCalibrationShareCode();
    } else if (messageType == QLatin1String("GetCalibrationEvidence")
             || messageType == QLatin1String("GetTemplateObservation")
             || messageType == QLatin1String("PreviewRunRegionMigration")
             || messageType == QLatin1String("QueryHistorySelection")
             || messageType == QLatin1String("StageHistorySelection")) {
        // These controllers use the generic request entry directly.
        backend.request(messageType, args);
    } else if (messageType == QLatin1String("CheckSharedCalibration")) {
        backend.checkSharedCalibration(args);
    } else if (messageType == QLatin1String("ImportCalibrationCode")) {
        backend.importCalibrationCode(stringArg(args, "code"));
    } else if (messageType == QLatin1String("AcceptSharedQueueInference")) {
        backend.acceptSharedQueueInference();
    } else if (messageType == QLatin1String("RejectSharedCalibration")) {
        backend.rejectSharedCalibration();
    } else if (messageType == QLatin1String("GetProtocolProfileStatus")) {
        backend.getProtocolProfileStatus();
    } else if (messageType == QLatin1String("GetCaptureSettings")) {
        backend.getCaptureSettings();
    } else if (messageType == QLatin1String("UpdateCaptureSettings")) {
        backend.updateCaptureSettings(objectArg(args, "changes"));
    } else if (messageType == QLatin1String("ListCaptureAdapters")) {
        backend.listCaptureAdapters();
    } else if (messageType == QLatin1String("RescanCapturePaths")) {
        backend.rescanCapturePaths();
    } else if (messageType == QLatin1String("StartCapture")) {
        backend.startCapture(stringArg(args, "adapter_id"));
    } else if (messageType == QLatin1String("SelectGameProcess")) {
        backend.selectGameProcess(intArg(args, "process_id", 0), stringArg(args, "selection_token"));
    } else if (messageType == QLatin1String("StopCapture")) {
        backend.stopCapture();
    } else if (messageType == QLatin1String("GetCurrentRun")) {
        backend.getCurrentRun();
    } else if (messageType == QLatin1String("SubscribeLiveEvents")) {
        backend.subscribeLiveEvents();
    } else if (messageType == QLatin1String("QueryRunCalendarDays")) {
        backend.queryRunCalendarDays(stringArg(args, "month"), objectArg(args, "filter"));
    } else if (messageType == QLatin1String("QueryRuns")) {
        backend.queryRuns(objectArg(args, "filter"), intArg(args, "page", 1),
                          intArg(args, "page_size", 50), objectArg(args, "sort"));
    } else if (messageType == QLatin1String("GetRunRevisions")) {
        backend.getRunRevisions(stringArg(args, "run_id"));
    } else if (messageType == QLatin1String("GetRunEvents")) {
        backend.getRunEvents(stringArg(args, "run_id"));
    } else if (messageType == QLatin1String("QueryCandidateObservations")) {
        backend.queryCandidateObservations(stringArg(args, "session_id"),
                                             stringArg(args, "from_utc"),
                                             stringArg(args, "to_utc"),
                                             intArg(args, "page", 1),
                                             intArg(args, "page_size", 50));
    } else if (messageType == QLatin1String("ReviewCandidateObservation")) {
        backend.reviewCandidateObservation(stringArg(args, "observation_id"),
                                             stringArg(args, "verdict"),
                                             stringArg(args, "note"));
    } else if (messageType == QLatin1String("ExportCandidateEvidence")) {
        backend.exportCandidateEvidence(stringArg(args, "target_path"),
                                        objectArg(args, "round_answers").toVariantMap(),
                                        stringArg(args, "candidate_round_id"));
    } else if (messageType == QLatin1String("GetDashboardStats")) {
        // trend_time_zone may be null (the Collector's display zone): passed on as it is.
        backend.getDashboardStats(objectArg(args, "filter"),
                                  stringArg(args, "trend_granularity"),
                                  args.contains(QLatin1String("trend_time_zone"))
                                      ? args.value(QLatin1String("trend_time_zone"))
                                      : QJsonValue(QJsonValue::Undefined));
    } else if (messageType == QLatin1String("GetDungeonStats")) {
        backend.getDungeonStats(objectArg(args, "filter"), intArg(args, "page", 1),
                                intArg(args, "page_size", 200));
    } else if (messageType == QLatin1String("GetJobStats")) {
        backend.getJobStats(objectArg(args, "filter"), intArg(args, "page", 1),
                            intArg(args, "page_size", 200));
    } else if (messageType == QLatin1String("GetResultStats")) {
        backend.getResultStats(objectArg(args, "filter"));
    } else if (messageType == QLatin1String("CreateManualRun")) {
        backend.createManualRun(objectArg(args, "run"), stringArg(args, "reason"));
    } else if (messageType == QLatin1String("CorrectRun")) {
        backend.correctRun(stringArg(args, "run_id"), intArg(args, "expected_revision", 1),
                           objectArg(args, "changes"), stringArg(args, "reason"));
    } else if (messageType == QLatin1String("SoftDeleteRun")) {
        backend.softDeleteRun(stringArg(args, "run_id"),
                              intArg(args, "expected_revision", 1), stringArg(args, "reason"));
    } else if (messageType == QLatin1String("RestoreRun")) {
        backend.restoreRun(stringArg(args, "run_id"),
                           intArg(args, "expected_revision", 1), stringArg(args, "reason"));
    } else if (messageType == QLatin1String("UndoRevision")) {
        backend.undoRevision(stringArg(args, "run_id"),
                             intArg(args, "expected_revision", 1),
                             stringArg(args, "reason"));
    } else if (messageType == QLatin1String("CreateCharacterProfile")) {
        backend.createCharacterProfile(stringArg(args, "region"), stringArg(args, "display_name"),
                                       intArg(args, "goal_count", 2000),
                                       intArg(args, "baseline_completed_count", 0),
                                       args.value(QLatin1String("make_current")).toBool(false), {},
                                       intArg(args, "identity_id", 0));
    } else if (messageType == QLatin1String("UpdateCharacterProfile")
               && args.value(QLatin1String("forget_identities")).toBool(false)) {
        backend.forgetCharacterIdentities(intArg(args, "profile_id", 0));
    } else if (messageType == QLatin1String("ResolveCharacterIdentity")) {
        const QJsonValue name = args.value(QLatin1String("display_name"));
        backend.resolveCharacterIdentity(intArg(args, "identity_id", 0), stringArg(args, "action"),
                                         intArg(args, "profile_id", 0), QString(),
                                         name.isString() ? name.toString() : QString());
    } else if (messageType == QLatin1String("UpdateCharacterProfile")) {
        const QJsonValue name = args.value(QLatin1String("display_name"));
        backend.updateCharacterProfile(intArg(args, "profile_id", 0),
                                       name.isString() ? name.toString() : QString(),
                                       args.value(QLatin1String("make_current")).toBool(false));
    } else if (messageType == QLatin1String("DeleteCharacterProfile")) {
        backend.deleteCharacterProfile(intArg(args, "profile_id", 0));
    } else if (messageType == QLatin1String("BatchMutateRuns")) {
        const QString action = stringArg(args, "action");
        backend.request(messageType, batchMutationPayload(action, args.value(QLatin1String("runs")).toArray(),
            stringArg(args, "reason"), intArg(args, "profile_id", 0),
            action == QLatin1String("move_region") ? args : QJsonObject{}));
    } else if (messageType == QLatin1String("GetHistoryRetentionSettings")) {
        backend.getHistoryRetentionSettings();
    } else if (messageType == QLatin1String("UpdateHistoryRetentionSettings")) {
        backend.updateHistoryRetentionSettings(intArg(args, "retention_days", 0));
    } else if (messageType == QLatin1String("GetPendingImageCleanup")) {
        backend.getPendingImageCleanup();
    } else if (messageType == QLatin1String("AcknowledgeImageCleanup")) {
        backend.acknowledgeImageCleanup(stringListArg(args, "run_ids"));
    } else if (messageType == QLatin1String("PreviewRunImport") && args.contains(QLatin1String("page"))) {
        backend.previewRunImportPage(stringArg(args, "preview_id"), intArg(args, "page", 1));
    } else if (messageType == QLatin1String("PreviewRunImport")) {
        RunImportSource source;
        source.kind = stringArg(args, "source_kind");
        source.name = stringArg(args, "source_name");
        source.timeZone = stringArg(args, "time_zone");
        source.rows = args.value(QLatin1String("rows")).toArray();
        source.filePath = stringArg(args, "file_path");
        source.text = stringArg(args, "text");
        source.columnMapping = objectArg(args, "column_mapping");
        source.pageSize = intArg(args, "page_size", 0);
        backend.previewRunImport(source);
    } else if (messageType == QLatin1String("CommitRunImport")) {
        backend.commitRunImport(stringArg(args, "preview_id"), intListArg(args, "row_numbers"),
                                args.value(QLatin1String("deduct_from_baseline")).toBool(false), {},
                                intArg(args, "profile_id", 0));
    } else if (messageType == QLatin1String("UpdateAchievementBaseline")) {
        backend.updateAchievementBaseline(intArg(args, "goal_count", 2000),
                                          intArg(args, "baseline_completed_count", 0),
                                          stringArg(args, "reason"),
                                          stringArg(args, "baseline_effective_at"),
                                          stringArg(args, "region"),
                                          intArg(args, "profile_id", 0));
    } else if (messageType == QLatin1String("SetRunReflection")) {
        backend.setRunReflection(stringArg(args, "run_id"), stringArg(args, "mood"),
                                 stringArg(args, "text"));
    } else if (messageType == QLatin1String("DutyCommunity")) {
        backend.dutyCommunity(args);
    } else if (messageType == QLatin1String("MentorPool")) {
        backend.mentorPool(args);
    } else if (messageType == QLatin1String("GetReflectionSummary")) {
        backend.getReflectionSummary(intArg(args, "recent_limit", 3));
    } else if (messageType == QLatin1String("ExportCsv")) {
        backend.exportCsv(stringArg(args, "target_path"), objectArg(args, "filter"), false,
                          objectArg(args, "sort"));
    } else if (messageType == QLatin1String("ExportJson")) {
        backend.exportJson(stringArg(args, "target_path"), objectArg(args, "filter"), false,
                           objectArg(args, "sort"));
    } else if (messageType == QLatin1String("BackupDatabase")) {
        backend.backupDatabase(stringArg(args, "target_path"));
    } else if (messageType == QLatin1String("ExportDiagnosticsReport")) {
        backend.exportDiagnosticsReport(stringArg(args, "target_path"), false,
                                        objectArg(args, "desktop"));
    } else if (messageType == QLatin1String("CheckDatabaseIntegrity")) {
        backend.checkDatabaseIntegrity();
    } else if (messageType == QLatin1String("GetSpeechSettings")) {
        backend.getSpeechSettings();
    } else if (messageType == QLatin1String("UpdateSpeechSettings")) {
        backend.updateSpeechSettings(objectArg(args, "fields").toVariantMap());
    } else if (messageType == QLatin1String("SynthesizeSpeech")) {
        backend.synthesizeSpeech(stringArg(args, "text"), intArg(args, "rate_percent", 100),
                                 args.value(QLatin1String("test")).toBool(false));
    } else if (messageType == QLatin1String("CheckUpdateNow")) {
        backend.checkUpdateNow();
    } else if (messageType == QLatin1String("StartUpdateDownload")) {
        backend.startUpdateDownload(args.value(QLatin1String("reinstall")).toBool(false),
                                    args.value(QLatin1String("expected_version")).toString());
    } else if (messageType == QLatin1String("CancelUpdateDownload")) {
        backend.cancelUpdateDownload();
    } else if (messageType == QLatin1String("ResolveUpdateMirrorOffer")) {
        backend.resolveUpdateMirrorOffer(stringArg(args, "offer_id"),
                                         args.value(QLatin1String("use_gitcode")).toBool());
    } else if (messageType == QLatin1String("SetDisplayTimeZone")) {
        backend.setDisplayTimeZone(stringArg(args, "time_zone"));
    } else {
        return {};
}

    return ipc::makeRequest(QString::fromLatin1(testRequestId()),
                            backend.messageType(), backend.payload());
}

} // namespace mr
