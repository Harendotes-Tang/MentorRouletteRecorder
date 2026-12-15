#pragma once

// ---------------------------------------------------------------------------
// Named Pipe *client*.
//
// This class opens a QLocalSocket to \\.\pipe\MentorRecorder.<sid hash>.v1, or
// MentorRecorder.<sid hash>.dev.v1 in a development build (PipeName.cpp).
// It never creates a server, never binds a port and never touches the network
// stack; see docs/privacy-boundary.md and the NET-005 / NET-006 rules in
// tools/static-boundary-check/rules.json.
//
// Reconnect policy: the client reconnects with an exponential backoff, but it
// does NOT replay pending requests. Mutating requests are idempotent by
// request_id (contracts/error-codes.md), so a resend is only ever done by the
// caller, deliberately reusing the same id (IBackend::requestWithId).
//
// Server identity: the pipe name is derived from the user's SID but lives in
// the machine-global pipe namespace, so another local account could create it
// first. Every connection is checked before it is used: the pipe's owner must
// be this user (\ref pipeOwnedByCurrentUser), or the connection is dropped
// before a single request is written to it.
// ---------------------------------------------------------------------------

#include <QByteArray>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QLocalSocket>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <functional>

#include "LiveText.h"

namespace mr {

class BackendReply;

class IpcClient : public QObject
{
    Q_OBJECT

public:
    explicit IpcClient(QObject *parent = nullptr);
    ~IpcClient() override;

    /// The full \\.\pipe\... name this client connects to.
    QString serverName() const { return m_serverName; }
    void setServerName(const QString &serverName);

    bool isConnected() const;
    QString lastError() const { return m_lastError.text(); }

    /// Per-request timeout in milliseconds, for everything that is not a
    /// long-running export or backup.
    int requestTimeoutMs() const { return m_requestTimeoutMs; }
    void setRequestTimeoutMs(int milliseconds) { m_requestTimeoutMs = milliseconds; }

    /// Deadline for an export, a backup or a diagnostics report.
    ///
    /// These read or copy the whole database, which takes longer than any
    /// status poll. Under the ordinary deadline a Collector that is still
    /// working is reported as a failure, and its eventual answer is then
    /// discarded as a response to an unknown request_id.
    static constexpr int kLongRequestTimeoutMs = 120000;
    /// Deadline every other message type gets.
    static constexpr int kDefaultRequestTimeoutMs = 8000;
    /// Deadline for SynthesizeSpeech. The Collector answers it in the
    /// background after up to 8 s in its queue and 8 s on the wire, and the
    /// contract asks a client to allow at least 20 s
    /// ($defs/SynthesizeSpeechRequest). TtsService gives up a little earlier
    /// on its own and speaks the sentence with the local voice.
    static constexpr int kSpeechRequestTimeoutMs = 25000;
    /// Deadline for CheckUpdateNow. The Collector answers it only after its
    /// own HTTP GET has finished or given up, and that budget is 15 s
    /// (docs/privacy-boundary.md §8.4). Under the ordinary deadline the
    /// button would report a failure the check had not yet reached.
    static constexpr int kUpdateCheckRequestTimeoutMs = 20000;

    /// Deadline for one message type. \a defaultMs is what a message type
    /// that is not long-running gets, so a caller can shorten every ordinary
    /// request without also shortening the exports.
    static int timeoutForMessageType(const QString &messageType, int defaultMs,
                                     const QJsonObject &payload = {});

    /// Once a live-event subscription is answered, the Collector writes a frame
    /// - an event, a heartbeat or a response - at least every
    /// heartbeat_interval_ms. A connection that has written nothing for this
    /// many intervals is treated as gone: the stream is dropped and the client
    /// reconnects. Any frame counts, an ERR_DB_BUSY answer included, and the
    /// heartbeat pump runs beside the request loop, so a long request does not
    /// starve it. The default applies from connect until the first ACK. An
    /// unanswered initial subscription drops the connection at its deadline.
    /// After an ACK, missing events with a responsive pipe signal a stalled
    /// stream instead. A replacement subscription timing out leaves the pipe
    /// and outstanding business requests intact.
    static constexpr int kSilentIntervalsBeforeReconnect = 3;
    /// The interval assumed before the ACK, or when the interval it names
    /// is missing or outside 1000–60000 ms; the Collector's own default
    /// (PipeConnection.DefaultHeartbeatMs).
    static constexpr int kDefaultHeartbeatIntervalMs = 5000;
    /// Milliseconds without a frame after which the connection is dropped: the
    /// default limit from the moment it connects, the subscription answer's
    /// own once that arrives, and 0 while not connected.
    int silenceLimitMs() const { return m_silenceLimitMs; }
    /// How often the silence is checked.
    static constexpr int kSilenceCheckIntervalMs = 1000;
    /// A check that comes this much later than the one before it means this
    /// process itself was not running - the machine slept, or the GUI thread
    /// was blocked. The Collector then gets one whole limit to speak again
    /// instead of being dropped for a silence nobody could have heard.
    static constexpr int kLateSilenceCheckMs = 3 * kSilenceCheckIntervalMs;
    /// Test-only: run one silence check now, as the timer would.
    void runSilenceCheckForTest() { checkSilence(); }

    void start();
    void stop();
    /// Connect again soon, with the backoff back at its minimum. Called when a
    /// Collector of our own has just started: the backoff grown while nobody
    /// served the pipe would otherwise keep the new one waiting up to 15 s.
    /// No-op while connected or not running.
    void reconnectSoon();

    /// True when the owner of the pipe behind \a pipeHandle is this process's
    /// user - its token's user SID, or its default owner, which is the
    /// Administrators group for an elevated token. Reads the handle's security
    /// descriptor only; no process is opened.
    static bool pipeOwnedByCurrentUser(qintptr pipeHandle);
    /// Decides whether a freshly connected server may be used.
    using ServerOwnerCheck = std::function<bool(qintptr pipeHandle)>;
    /// Test-only: replaces \ref pipeOwnedByCurrentUser.
    void setServerOwnerCheckForTest(ServerOwnerCheck check) { m_ownerCheck = std::move(check); }

    /// Send one envelope and correlate the response by request_id. Reusing an
    /// in-flight ID fails the new reply locally. An ID can be retried after completion.
    /// Takes ownership of \a reply's lifetime bookkeeping only; \a reply
    /// deletes itself once it fires.
    /// \a timeoutMs overrides the per-message-type deadline; -1 (the default)
    /// selects it from \ref timeoutForMessageType.
    void send(BackendReply *reply, const QString &messageType,
              const QJsonObject &payload, int timeoutMs = -1);

Q_SIGNALS:
    void connectionChanged();
    void liveEventsStalled();
    void eventReceived(const QJsonObject &liveEvent);

private:
    void onConnected();
    void onDisconnected();
    void onError(QLocalSocket::LocalSocketError error);
    void onReadyRead();
    void scheduleReconnect();
    void dispatch(const QJsonObject &envelope);
    void failAllPending(const QString &code, const QString &message);
    /// The connection went away under the requests still waiting: the one sentence
    /// they all get, in the interface language.
    void failPendingAsInterrupted();
    void abortStream(const LiveText &reason);
    /// Fails every request whose deadline has passed.
    void expireOverdueRequests();
    /// Arms the silence check for \a heartbeatIntervalMs: the default on
    /// connect, then the interval a SubscribeLiveEvents answer names.
    void armSilenceCheck(int heartbeatIntervalMs);
    /// Disarms it; the next connection must subscribe again.
    void disarmSilenceCheck();
    /// One tick of the silence check.
    void checkSilence();
    /// Reads what the socket already holds but the event loop has not delivered
    /// yet. False when the connection went away meanwhile.
    bool readWaitingBytes();
    /// The connection has written nothing for \ref silenceLimitMs.
    void dropSilentConnection();

    struct Pending {
        QPointer<BackendReply> reply;
        /// Monotonic: a step of the system clock neither stretches nor ends it
        /// (review 2026-11-20 I5-3).
        QDeadlineTimer deadline;
        /// A SubscribeLiveEvents request; kept here because the reply object
        /// may be gone by the time its deadline passes.
        bool subscription = false;
    };

    QLocalSocket *m_socket = nullptr;
    QTimer m_reconnectTimer;
    QTimer m_timeoutTimer;
    /// Polls the silence check every \ref kSilenceCheckIntervalMs while it is armed.
    QTimer m_silenceTimer;
    /// Restarted by every frame read from the connection.
    QElapsedTimer m_sinceLastFrame;
    /// Started only by a subscription ACK. Replies keep the pipe alive,
    /// but only a delivered event (including Heartbeat) resets this clock.
    QElapsedTimer m_sinceLiveEvent;
    bool m_liveStallReported = false;
    /// Restarted by every silence check, to tell a check that ran late.
    QElapsedTimer m_sinceSilenceCheck;
    int m_silenceLimitMs = 0;
    QByteArray m_buffer;
    QHash<QString, Pending> m_pending;
    QString m_serverName;
    const bool m_traceEnabled;
    /// A recipe, so connectionDetail follows a language switch (LiveText.h).
    LiveText m_lastError;
    /// Empty in the shipping build: \ref pipeOwnedByCurrentUser decides.
    ServerOwnerCheck m_ownerCheck;
    int m_backoffMs = 500;
    int m_requestTimeoutMs = kDefaultRequestTimeoutMs;
    bool m_running = false;
    /// True after the owner check and cleared before any disconnect callbacks run.
    bool m_connectionReady = false;
};

} // namespace mr
