#include "IpcClient.h"

#include "IBackend.h"
#include "IpcFraming.h"
#include "PipeName.h"

#include <QJsonDocument>
#include <QLoggingCategory>
#include <QSet>

#include <algorithm>
#include <bit>
#include <utility>

#ifdef Q_OS_WIN
// libstdc++ on MinGW defines NOMINMAX itself; see CollectorProcess.cpp.
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <aclapi.h>
#  include <vector>
#endif

namespace {
Q_LOGGING_CATEGORY(lcIpc, "mr.ipc")

constexpr int kMinBackoffMs = 500;
constexpr int kMaxBackoffMs = 15000;

/// The message types that read or copy the whole database, or write one.
///
/// Nothing else on the wire is unbounded: every query is paged and every
/// status poll answers from memory. These walk the records - or, for
/// ConfirmCalibration, write a profile and reload a directory - so their
/// duration grows with the user's history and cannot share a deadline chosen
/// for a status poll.
bool isLongRunning(const QString &messageType)
{
    static const QSet<QString> kLongRunning{
        QStringLiteral("BackupDatabase"),
        QStringLiteral("ExportCsv"),
        QStringLiteral("ExportJson"),
        QStringLiteral("QueryHistorySelection"),
        QStringLiteral("ExportDiagnosticsReport"),
        QStringLiteral("ExportCandidateEvidence"),
        // Imports parse bounded files and recheck/write a batch transaction;
        // both are deferred by the Collector, so a status-poll deadline is insufficient.
        QStringLiteral("PreviewRunImport"),
        QStringLiteral("CommitRunImport"),
        // PRAGMA integrity_check reads the whole database file, which is why
        // the Collector answers it off the connection's read loop
        // (MessageDispatcher.AsynchronousMessageTypes). Its duration grows with
        // the user's history exactly like an export's, so it belongs here
        // rather than getting a named constant: the two constants below exist
        // because their deadline comes from a budget the Collector documents (a
        // queue slot, one HTTP request), not from the size of the database
        // (2026-09-21 review finding 2).
        QStringLiteral("CheckDatabaseIntegrity"),
        // Not queries: an accepted calibration validates and atomically writes
        // a profile file, then re-reads the whole profile directory, and both
        // calibration verdicts wait on the same coordinator as that write.
        QStringLiteral("ConfirmCalibration"),
        QStringLiteral("DiscardCalibration"),
    };
    return kLongRunning.contains(messageType);
}

/// Trace only paging and the shape of an import, never user-supplied text,
/// paths, filter values, credentials or row contents (including uncommitted OCR).
QJsonObject traceMetadata(const QJsonObject &payload)
{
    QJsonObject metadata;
    for (const auto &key : {QStringLiteral("page"), QStringLiteral("page_size")}) {
        const auto value = payload.value(key);
        if (value.toInt(-1) >= 0)
            metadata.insert(key, value);
    }
    const auto kind = payload.value(QStringLiteral("source_kind")).toString();
    if (mr::RunImportSource::isKnownKind(kind))
        metadata.insert(QStringLiteral("source_kind"), kind);
    const auto rows = payload.value(QStringLiteral("rows"));
    if (rows.isArray())
        metadata.insert(QStringLiteral("row_count"), rows.toArray().size());
    return metadata;
}
} // namespace

namespace mr {

IpcClient::IpcClient(QObject *parent)
    : QObject(parent), m_serverName(ipc::currentUserServerName())
    , m_traceEnabled(qEnvironmentVariableIntValue("MR_IPC_TRACE") != 0)
{
    m_socket = new QLocalSocket(this);
    connect(m_socket, &QLocalSocket::connected, this, &IpcClient::onConnected);
    connect(m_socket, &QLocalSocket::disconnected, this, &IpcClient::onDisconnected);
    connect(m_socket, &QLocalSocket::errorOccurred, this, &IpcClient::onError);
    connect(m_socket, &QLocalSocket::readyRead, this, &IpcClient::onReadyRead);

    m_reconnectTimer.setSingleShot(true);
    connect(&m_reconnectTimer, &QTimer::timeout, this, [this] {
        if (m_running && m_socket->state() == QLocalSocket::UnconnectedState)
            m_socket->connectToServer(m_serverName);
    });

    m_timeoutTimer.setInterval(1000);
    connect(&m_timeoutTimer, &QTimer::timeout, this, &IpcClient::expireOverdueRequests);

    // A Collector that cut the connection may keep the pipe open until its
    // deferred work returns, and a hung one may never close it: without this
    // the Desktop would stay "connected" to a pipe nobody reads (review
    // 2026-12-02 I5-2).
    m_silenceTimer.setInterval(kSilenceCheckIntervalMs);
    connect(&m_silenceTimer, &QTimer::timeout, this, &IpcClient::checkSilence);
}

void IpcClient::expireOverdueRequests()
{
    // An answer already waiting in the socket is not late: a GUI thread that was
    // blocked can run this timer before readyRead (review 2026-12-02 RV-DC-2).
    if (std::ranges::any_of(std::as_const(m_pending),
                            [](const Pending &pending) { return pending.deadline.hasExpired(); })) {
        readWaitingBytes();
    }
    bool subscriptionUnanswered = false;
    const QStringList ids = m_pending.keys();
    for (const QString &id : ids) {
        const Pending pending = m_pending.value(id);
        if (!pending.deadline.hasExpired())
            continue;
        m_pending.remove(id);
        subscriptionUnanswered = subscriptionUnanswered || pending.subscription;
        if (pending.reply) {
            pending.reply->failTransport(
                QStringLiteral("ERR_INTERNAL"),
                tr("后台服务暂时没有响应，操作结果还未确认。请稍后检查结果。"));
        }
    }
    if (m_pending.isEmpty())
        m_timeoutTimer.stop();
    // A Collector that accepts the connection but cannot answer its subscription
    // is not serving it. Kept, the connection would bring no live events and no
    // heartbeats, and nothing would ever reconnect it (review 2026-12-02 RV-DC-1).
    // A replacement subscription on a responsive pipe must not abort writes.
    // Its caller handles the retry deadline, independently of frame silence.
    if (subscriptionUnanswered && !m_sinceLiveEvent.isValid() && isConnected())
        dropSilentConnection();
}

void IpcClient::checkSilence()
{
    const qint64 sinceCheck = m_sinceSilenceCheck.isValid() ? m_sinceSilenceCheck.restart() : 0;
    const auto eventsOverdue = [this] {
        return !m_liveStallReported && m_sinceLiveEvent.isValid()
               && m_sinceLiveEvent.elapsed() > m_silenceLimitMs;
    };
    if (m_silenceLimitMs <= 0 || !isConnected() || !m_sinceLastFrame.isValid()
        || (m_sinceLastFrame.elapsed() <= m_silenceLimitMs && !eventsOverdue())) {
        return;
    }
    // Bytes the event loop has not delivered yet are a frame like any other.
    if (!readWaitingBytes())
        return;
    if (sinceCheck > kLateSilenceCheckMs) {
        // This process was not running either - the machine slept, or the GUI
        // thread was blocked - so the silence says nothing about the Collector.
        // It gets one whole limit to speak (review 2026-12-02 RV-DC-2).
        qCInfo(lcIpc) << "silence check ran" << sinceCheck << "ms after the last one; waiting one more limit";
        m_sinceLastFrame.restart();
        if (m_sinceLiveEvent.isValid())
            m_sinceLiveEvent.restart();
        return;
    }
    if (m_sinceLastFrame.elapsed() > m_silenceLimitMs) {
        dropSilentConnection();
    } else if (eventsOverdue()) {
        m_liveStallReported = true;
        Q_EMIT liveEventsStalled();
    }
}

bool IpcClient::readWaitingBytes()
{
    if (!isConnected())
        return false;
    // waitForReadyRead(0) takes in a read the system has already completed but
    // the event loop has not reported, and emits readyRead itself; reading
    // again below is then a no-op.
    if (m_socket->bytesAvailable() > 0 || m_socket->waitForReadyRead(0))
        onReadyRead();
    return isConnected();
}

IpcClient::~IpcClient()
{
    stop();
}

int IpcClient::timeoutForMessageType(const QString &messageType, int defaultMs, const QJsonObject &payload)
{
    if (payload.contains(QStringLiteral("selection_id"))
        && (messageType == QLatin1String("BatchMutateRuns") || messageType == QLatin1String("PreviewRunRegionMigration")))
        return kLongRequestTimeoutMs;
    if (messageType == QLatin1String("DutyCommunity"))
        return qMax(defaultMs, 55'000);
    if (messageType == QLatin1String("SynthesizeSpeech"))
        return kSpeechRequestTimeoutMs;
    if (messageType == QLatin1String("CheckUpdateNow"))
        return kUpdateCheckRequestTimeoutMs;
    return isLongRunning(messageType) ? kLongRequestTimeoutMs : defaultMs;
}

void IpcClient::setServerName(const QString &serverName)
{
    if (m_serverName == serverName)
        return;
    m_serverName = serverName;
    if (m_running) {
        stop();
        start();
    }
}

bool IpcClient::isConnected() const
{
    return m_connectionReady && m_socket->state() == QLocalSocket::ConnectedState;
}

void IpcClient::start()
{
    if (m_running)
        return;
    m_running = true;
    m_backoffMs = kMinBackoffMs;

    if (m_serverName.isEmpty()) {
        m_lastError = [] { return tr("无法确认当前 Windows 用户，暂时不能连接后台服务。"); };
        Q_EMIT connectionChanged();
        return;
    }
    m_socket->connectToServer(m_serverName);
}

void IpcClient::reconnectSoon()
{
    if (!m_running || m_serverName.isEmpty() || isConnected())
        return;
    m_backoffMs = kMinBackoffMs;
    m_reconnectTimer.stop();
    scheduleReconnect();
}

void IpcClient::armSilenceCheck(int heartbeatIntervalMs)
{
    // $defs/SubscribeLiveEventsRequest permits 1–60 s. A malformed echo
    // must not overflow the deadline or force an immediate reconnect loop.
    const int interval = heartbeatIntervalMs >= 1000 && heartbeatIntervalMs <= 60000
                         ? heartbeatIntervalMs : kDefaultHeartbeatIntervalMs;
    m_silenceLimitMs = interval * kSilentIntervalsBeforeReconnect;
    m_sinceLastFrame.start();
    m_sinceSilenceCheck.start();
    m_silenceTimer.start();
}

void IpcClient::disarmSilenceCheck()
{
    m_silenceLimitMs = 0;
    m_silenceTimer.stop();
    m_sinceLastFrame.invalidate();
    m_sinceLiveEvent.invalidate();
    m_liveStallReported = false;
    m_sinceSilenceCheck.invalidate();
}

void IpcClient::dropSilentConnection()
{
    qCWarning(lcIpc) << "no frame from" << m_serverName << "for" << m_sinceLastFrame.elapsed()
                     << "ms; reconnecting";
    disarmSilenceCheck();
    m_connectionReady = false;
    m_lastError = [] { return tr("后台服务长时间没有回应，正在重新连接。"); };
    m_buffer.clear();
    failPendingAsInterrupted();
    m_socket->abort();
    if (!m_reconnectTimer.isActive()) {
        // abort() reported no disconnect of its own.
        Q_EMIT connectionChanged();
        scheduleReconnect();
    }
}

void IpcClient::stop()
{
    m_running = false;
    m_connectionReady = false;
    disarmSilenceCheck();
    m_reconnectTimer.stop();
    failAllPending(QStringLiteral("ERR_INTERNAL"),
                   tr("与后台服务的连接已关闭。"));
    if (m_socket && m_socket->state() != QLocalSocket::UnconnectedState)
        m_socket->abort();
    m_buffer.clear();
}

bool IpcClient::pipeOwnedByCurrentUser(qintptr pipeHandle)
{
#ifdef Q_OS_WIN
    // The owner recorded in the pipe's own security descriptor, read through
    // the handle we already hold - the check .NET's PipeOptions.CurrentUserOnly
    // makes. The Collector's pipe is created with this user's token, so its
    // owner is the token's user, or its default owner (the Administrators group
    // when elevated). Another standard account can make neither the owner.
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (::GetSecurityInfo(std::bit_cast<HANDLE>(pipeHandle), SE_KERNEL_OBJECT,
                          OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr,
                          &descriptor)
            != ERROR_SUCCESS
        || owner == nullptr) {
        if (descriptor)
            ::LocalFree(descriptor);
        return false;
    }

    bool owned = false;
    HANDLE token = nullptr;
    // Our own process token only; no other process is opened.
    if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) {
        for (const TOKEN_INFORMATION_CLASS kind : {TokenUser, TokenOwner}) {
            DWORD needed = 0;
            ::GetTokenInformation(token, kind, nullptr, 0, &needed);
            if (needed == 0)
                continue;
            std::vector<unsigned char> buffer(needed);
            if (!::GetTokenInformation(token, kind, buffer.data(), needed, &needed))
                continue;
            const PSID sid = kind == TokenUser
                                 ? reinterpret_cast<const TOKEN_USER *>(buffer.data())->User.Sid
                                 : reinterpret_cast<const TOKEN_OWNER *>(buffer.data())->Owner;
            if (sid && ::EqualSid(owner, sid)) {
                owned = true;
                break;
            }
        }
        ::CloseHandle(token);
    }
    ::LocalFree(descriptor);
    return owned;
#else
    Q_UNUSED(pipeHandle)
    return true;
#endif
}

void IpcClient::onConnected()
{
    const qintptr handle = m_socket->socketDescriptor();
    const bool owned = m_ownerCheck ? m_ownerCheck(handle) : pipeOwnedByCurrentUser(handle);
    if (!owned) {
        // Another account created the pipe first, under the name this user's
        // Collector would serve. Nothing - an online-speech key above all - may
        // be written to it (review OH-4).
        qCWarning(lcIpc) << "refused" << m_serverName << ": the pipe belongs to another account";
        m_buffer.clear();
        m_lastError = [] { return tr("后台服务属于另一个 Windows 用户，无法连接。请在当前用户下重新启动软件。"); };
        m_socket->abort();
        if (!m_reconnectTimer.isActive()) {
            // abort() reported no disconnect of its own.
            Q_EMIT connectionChanged();
            scheduleReconnect();
        }
        return;
    }

    m_backoffMs = kMinBackoffMs;
    m_lastError.clear();
    m_buffer.clear();
    // Held to the default limit from the start, before any subscription: a
    // Collector that accepts the connection and then never says anything is
    // dropped like one that falls silent later (review 2026-12-02 RV-DC-1). The
    // subscription answer replaces it with its own interval.
    armSilenceCheck(kDefaultHeartbeatIntervalMs);
    m_connectionReady = true;
    qCInfo(lcIpc) << "connected to" << m_serverName;
    Q_EMIT connectionChanged();
}

void IpcClient::onDisconnected()
{
    m_connectionReady = false;
    disarmSilenceCheck();
    // Pending requests are failed, never silently replayed: a mutation may
    // already have been applied on the other side.
    failPendingAsInterrupted();
    m_buffer.clear();
    Q_EMIT connectionChanged();
    scheduleReconnect();
}

void IpcClient::onError(QLocalSocket::LocalSocketError error)
{
    Q_UNUSED(error)
    m_connectionReady = false;
    disarmSilenceCheck();
    // The socket's own wording (Qt's, in English) stays the connection detail; a
    // request that was waiting is told in the interface language, as on a disconnect.
    m_lastError = LiveText::verbatim(m_socket->errorString());
    failPendingAsInterrupted();
    if (m_socket->state() != QLocalSocket::UnconnectedState)
        m_socket->abort();
    Q_EMIT connectionChanged();
    scheduleReconnect();
}

void IpcClient::scheduleReconnect()
{
    if (!m_running || m_reconnectTimer.isActive())
        return;
    m_reconnectTimer.start(m_backoffMs);
    m_backoffMs = qMin(m_backoffMs * 2, kMaxBackoffMs);
}

void IpcClient::onReadyRead()
{
    if (!isConnected())
        return;
    const QByteArray received = m_socket->readAll();
    // Any bytes prove the server is still writing to this connection.
    if (!received.isEmpty() && m_sinceLastFrame.isValid())
        m_sinceLastFrame.restart();
    m_buffer.append(received);

    while (isConnected()) {
        QJsonObject envelope;
        const ipc::FrameStatus status = ipc::takeFrame(m_buffer, envelope);
        if (status == ipc::FrameStatus::Incomplete)
            return;
        if (status == ipc::FrameStatus::Oversized) {
            abortStream(LiveText([] { return tr("后台服务返回的数据量过大，连接已断开。请重启软件，并先检查上次操作的结果。"); }));
            return;
        }
        if (status == ipc::FrameStatus::BadJson) {
            abortStream(LiveText([] { return tr("后台服务返回的数据无法读取，连接已断开。请重启软件，并先检查上次操作的结果。"); }));
            return;
        }
        dispatch(envelope);
    }
}

void IpcClient::abortStream(const LiveText &reason)
{
    m_connectionReady = false;
    disarmSilenceCheck();
    qCWarning(lcIpc) << reason.text();
    m_lastError = reason;
    m_buffer.clear();
    failAllPending(QStringLiteral("ERR_PROTOCOL_VERSION"), reason.text());
    m_socket->abort();
    Q_EMIT connectionChanged();
    scheduleReconnect();
}

void IpcClient::dispatch(const QJsonObject &envelope)
{
    // One decoder for both branches ("ok" and message_type == "Error") and for
    // both copies of the error object, so the two cannot drift apart. See
    // ipc::readEnvelope in IpcFraming.cpp.
    const ipc::EnvelopeView view = ipc::readEnvelope(envelope);

    if (view.protocolVersion != ipc::kProtocolVersion) {
        abortStream(LiveText([] { return tr("界面和后台服务的版本不匹配，请重新安装软件后重试。"); }));
        return;
    }

    if (view.kind == ipc::EnvelopeKind::Event) {
        if (m_sinceLiveEvent.isValid())
            m_sinceLiveEvent.restart();
        m_liveStallReported = false;
        Q_EMIT eventReceived(view.payload);
        return;
    }

    const auto it = m_pending.constFind(view.requestId);
    if (it == m_pending.constEnd()) {
        qCDebug(lcIpc) << "response for unknown request_id" << view.requestId;
        return;
    }
    const Pending pending = m_pending.take(view.requestId);
    if (m_pending.isEmpty())
        m_timeoutTimer.stop();

    if (view.ok && pending.subscription) {
        armSilenceCheck(view.payload.value(QStringLiteral("heartbeat_interval_ms"))
                            .toInt(kDefaultHeartbeatIntervalMs));
        m_sinceLiveEvent.start();
        m_liveStallReported = false;
    }
    if (!pending.reply)
        return;

    if (!view.ok) {
        pending.reply->fail(view.errorCode, view.errorMessage, view.errorDetails, view.errorRef);
        return;
    }
    pending.reply->succeed(view.payload);
}

void IpcClient::failAllPending(const QString &code, const QString &message)
{
    const auto pending = m_pending;
    m_pending.clear();
    m_timeoutTimer.stop();
    for (const Pending &entry : pending) {
        // The connection failed before a usable response arrived. A mutation
        // may already have been applied even when the stream is unreadable.
        if (entry.reply)
            entry.reply->failTransport(code, message);
    }
}

void IpcClient::failPendingAsInterrupted()
{
    failAllPending(QStringLiteral("ERR_INTERNAL"),
                   tr("与后台服务的连接已中断，暂时无法确认操作结果。连接恢复后，请先检查操作结果。"));
}

void IpcClient::send(BackendReply *reply, const QString &messageType,
                     const QJsonObject &payload, int timeoutMs)
{
    // The local refusals below are made before a complete frame is written, so they
    // say the request never left (BackendReply::failUnsent): a form may stay
    // editable after one, never after a request that went out unanswered.
    if (!isConnected()) {
        reply->failUnsent(QStringLiteral("ERR_INTERNAL"),
                          tr("后台服务尚未连接。"));
        scheduleReconnect();
        return;
    }

    const QString requestId = reply->requestId();
    if (m_pending.contains(requestId)) {
        reply->failUnsent(QStringLiteral("ERR_BAD_REQUEST"),
                          tr("同一请求仍在等待后台服务响应，请稍后重试。"));
        return;
    }

    if (m_traceEnabled) {
        qCInfo(lcIpc).noquote()
            << "-->" << messageType
            << QString::fromUtf8(QJsonDocument(traceMetadata(payload)).toJson(QJsonDocument::Compact));
    }

    const QByteArray frame =
        ipc::encodeFrame(ipc::makeRequest(requestId, messageType, payload));
    if (frame.isEmpty()) {
        reply->failUnsent(QStringLiteral("ERR_BAD_REQUEST"),
                          tr("本次操作的数据量过大，无法发送。请减少数据量后重试。"));
        return;
    }

    const int deadlineMs = timeoutMs > 0 ? timeoutMs
        : timeoutForMessageType(messageType, m_requestTimeoutMs, payload);

    Pending pending;
    pending.reply = reply;
    pending.deadline = QDeadlineTimer(deadlineMs);
    pending.subscription = messageType == QLatin1String("SubscribeLiveEvents");
    m_pending.insert(requestId, pending);
    if (!m_timeoutTimer.isActive())
        m_timeoutTimer.start();

    // A refused or partial write means the request never reached the Collector;
    // unchecked, it would wait out its whole deadline and then blame the
    // Collector for not answering something it never received.
    if (m_socket->write(frame) != frame.size()) {
        const auto it = m_pending.find(requestId);
        if (it == m_pending.end() || it->reply != pending.reply)
            return;
        m_pending.erase(it);
        if (m_pending.isEmpty())
            m_timeoutTimer.stop();
        const QString detail = m_socket->errorString();
        qCWarning(lcIpc) << "short write for" << messageType << detail;
        if (pending.reply) {
            pending.reply->failUnsent(QStringLiteral("ERR_INTERNAL"),
                                      detail.isEmpty()
                                          ? tr("操作还没有完整发送给后台服务，请重试。")
                                          : tr("操作还没有完整发送给后台服务，请重试。%1").arg(detail));
        }
    }
}

} // namespace mr
