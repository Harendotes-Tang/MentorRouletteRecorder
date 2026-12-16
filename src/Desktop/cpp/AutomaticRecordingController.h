#pragma once

#include "IBackend.h"
#include "LiveText.h"
#include <QElapsedTimer>
#include <QPointer>
#include <QQmlEngine>
#include <QTimer>

namespace mr {
// Owns the normal desktop's confirmed recording capability and incident lifecycle.
// One serialized observation reads settings, validation ownership, then the self-contained
// GetStatus.capture snapshot. Connection generations discard every obsolete callback.
class AutomaticRecordingController : public QObject
{
    Q_OBJECT
    QML_ANONYMOUS
    Q_PROPERTY(QString state READ state NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    /// Changes whenever \ref message starts to say something else, and never
    /// on a language switch alone: the banner remembers what was dismissed by
    /// this number, not by text that a switch re-renders.
    Q_PROPERTY(int messageSerial READ messageSerial NOTIFY changed)
    Q_PROPERTY(bool blocked READ blocked NOTIFY changed)
    /// True whenever \ref message is something the player has to act on: a
    /// confirmed blocker, or a capture that is running and decoding nothing.
    /// Badges bind to this, not to \ref blocked, or the silent case renders in
    /// the same neutral grey as "checking".
    Q_PROPERTY(bool attention READ attention NOTIFY changed)
    /// True while the capture is RUNNING but producing nothing usable. The
    /// state token is "listening_silent"; this is the same fact as a property,
    /// for bindings that only need to know that green is not honest.
    Q_PROPERTY(bool silent READ silent NOTIFY changed)
    /// Automatic path recovery is progress, without an incident or manual retry.
    Q_PROPERTY(bool recovering READ recovering NOTIFY changed)
    /// True while the Collector is relearning this client build's messages.
    /// Deliberately not the same thing as blocked: it raises no alert dialog.
    Q_PROPERTY(bool calibrating READ calibrating NOTIFY changed)
    Q_PROPERTY(bool pendingAlert READ pendingAlert NOTIFY changed)
    Q_PROPERTY(bool retryAvailable READ retryAvailable NOTIFY changed)
    /// A continuous confirmed-unavailable episode, independent of the old
    /// blocking dialog. Recovery progress can warn without becoming blocked.
    Q_PROPERTY(bool warningActive READ warningActive NOTIFY changed)
    Q_PROPERTY(bool warningPending READ warningPending NOTIFY changed)
    Q_PROPERTY(quint64 warningSerial READ warningSerial NOTIFY changed)
    Q_PROPERTY(QString warningMessage READ warningMessage NOTIFY changed)
    /// One recovery confirmation for a previously unavailable episode.
    Q_PROPERTY(bool recoveryPending READ recoveryPending NOTIFY changed)
public:
    explicit AutomaticRecordingController(IBackend *backend, QObject *parent = nullptr);
    QString state() const { return m_state; }
    QString message() const { return m_message.text(); }
    int messageSerial() const { return m_messageSerial; }
    bool blocked() const { return !m_incident.isEmpty(); }
    bool silent() const { return m_state == QLatin1String("listening_silent"); }
    bool recovering() const { return m_state == QLatin1String("recovering"); }
    /// True in the three 本机校准 projections. Calibration is never an
    /// incident - nothing is broken and there is nothing to acknowledge - but
    /// it does mean no run is being recorded, so the banner has to say so.
    bool calibrating() const
    {
        return m_state == QLatin1String("calibrating")
            || m_state == QLatin1String("calibration_ready")
            || m_state == QLatin1String("calibration_blocked");
    }
    bool attention() const { return blocked() || silent() || calibrating() || m_state == QLatin1String("choosing_game"); }
    bool pendingAlert() const { return m_pending; }
    bool retryAvailable() const { return !recovering() && (!m_followError.isEmpty() || !m_validationError.isEmpty()); }
    bool warningActive() const { return m_warningActive; }
    bool warningPending() const { return m_warningPending; }
    quint64 warningSerial() const { return m_warningSerial; }
    QString warningMessage() const { return m_warningMessage.text(); }
    bool recoveryPending() const { return m_recoveryPending; }
    void setMaintenance(bool enabled);
    /// 本桌面显式采证期间暂停自动初始化；重连保留意图，旧会话仍按原逻辑清理。
    void setUserObservation(bool enabled);
    /// Reads and projects as before but never writes to the Collector: no
    /// UpdateCaptureSettings {follow_game: true}, no StopCaptureValidation. For a
    /// screenshot run against the real backend, whose Collector is the one the
    /// player's own Desktop uses: a 新区服采证 or validation round running there,
    /// and a maintainer's follow-the-game switch, are not this process's to change
    /// (audit 2026-12-06, I1-2). What it would have written is said as the usual
    /// retry sentence instead.
    void setObserveOnly(bool enabled) { m_observeOnly = enabled; }
    bool observeOnly() const { return m_observeOnly; }
    /// setObserveOnly(true) for every controller built afterwards in this process.
    /// AppController polls at once, so main() calls this before it builds one.
    static void observeOnlyInThisProcess();
    /// No profile fits because the region itself is not supported; the blocked
    /// sentence then names the region instead of the game version.
    void setRegionUnsupported(bool unsupported);
    /// Current poll period in milliseconds. \ref kIdlePollMs while the game is
    /// not running, \ref kActivePollMs otherwise.
    int pollIntervalMs() const { return m_timer.interval(); }
    /// Shared request order for full status reads, automatic polls and update replies.
    quint64 nextStatusSequence() { return ++m_statusSequence; }
    /// 本进程接纳捕获事实的序号；连接变化也递增，使旧请求不能覆盖新观察。
    quint64 captureRevision() const { return m_captureRevision; }
    /// 接纳其他已确认的捕获回应。只发布有效的游戏运行事实；不会启动采证或写设置。
    void observeCapture(const QVariantMap &capture);
    /// Reads a full GetStatus answer's `warnings` / `warning_refs` for the one the
    /// blocked-region sentence depends on (capture.game.region_override_mismatch
    /// with a region chosen, capture.game.region_path_executable_mismatch without).
    /// Captures from events carry no warnings, so the last full answer stands.
    void observeStatusWarnings(const QVariantMap &status);
    /// A full observation is three serialized IPC requests, hence the long idle
    /// period: while the game is not running nothing this reads can change except
    /// "the game started", which arrives as a status event anyway.
    static constexpr int kActivePollMs = 2000;
    static constexpr int kIdlePollMs = 10000;
    /// How long a clean read of follow-the-game and of the validation tool stands
    /// for \ref poll. Only a full \ref refresh reads them sooner.
    static constexpr int kPrerequisiteRecheckMs = 10000;
    /// The full observation: settings, validation tool, then the status.
    Q_INVOKABLE void refresh();
    /// The timer's observation, and a status event's: the status alone while both
    /// prerequisites were confirmed less than \ref kPrerequisiteRecheckMs ago,
    /// otherwise \ref refresh. A steady recording costs one request a period, not three.
    /// Nothing while a read is under way: that read answers for the tick.
    void poll();
    /// 重试自动记录: tries switching on and stopping the validation tool again, superseding
    /// a read under way.
    Q_INVOKABLE void retry();
    Q_INVOKABLE void acknowledge();
    /// Dismiss the current warning or recovery confirmation. Acknowledging a warning
    /// leaves its episode active. TrayController tracks system notification delivery.
    Q_INVOKABLE void acknowledgeWarning();
    /// Prefer actionable monitor and elevated Oodle faults over the generic internal error label.
    Q_INVOKABLE static QString collectorErrorSentence(const QVariantMap &capture, const QString &code);

Q_SIGNALS:
    void changed();
    void incidentRaised();
    /// A new warning serial is available. Late subscribers must also inspect
    /// warningActive/serial; this signal does not prove OS notification display.
    void warningRaised();
    /// recoveryPending has just become true: the episode that was warned about
    /// reads game data again. Once per recovery; never without an earlier warning.
    void recoveryRaised();
    void settingsConfirmed(const QVariantMap &settings);
    /// Every capture snapshot this poll read; the calibration card follows it so progress
    /// ticks appear within one poll interval instead of on the next state change.
    void captureObserved(const QVariantMap &capture);
    /// The available npcap, game and update sections and both warning lists
    /// (empty if absent), just before captureObserved for the same snapshot.
    void statusSectionsRead(const QVariantMap &sections, quint64 sequence);
private:
    void readSettings(quint64 generation);
    void readValidation(quint64 generation);
    /// readCapture once both prerequisites have just been read: a clean pair is
    /// remembered for \ref poll, anything else is read again on the next one.
    void readCaptureAfterChecks(quint64 generation);
    /// The next poll reads both prerequisites again, and a check already under way
    /// confirms nothing.
    void invalidatePrerequisites();
    void readCapture(quint64 generation);
    void finishUnknown(const LiveText &message);
    void project(const QVariantMap &capture);
    /// Empty when the capture is healthy; otherwise the Collector's
    /// silent_reason, or NO_STREAM_OWNERSHIP when it was inferred locally.
    static QString silentReason(const QVariantMap &capture);
    /// Plain-Chinese, actionable text for one silent_reason.
    static QString silentMessage(const QVariantMap &capture, const QString &reason);
    /// 「暂时不能自动记录。…」 for a last_error_code: this build's wording, else
    /// the Collector's sentence, else the generic line with the raw token
    /// trailing for a maintainer.
    static QString captureErrorMessage(const QVariantMap &capture, const QString &code);
    /// The 本机校准 projection for \a capture, or false when that capture is
    /// not calibrating and the ordinary profile rules apply.
    bool projectCalibration(const QVariantMap &capture);
    /// Apply the optional recovery progress or an exhausted episode with no
    /// measured silent reason. Other failure facts keep their existing wording.
    bool projectPathRecovery(const QVariantMap &capture);
    /// How long a RUNNING capture may decode nothing before the desktop says
    /// so on its own. Only used when the Collector reports no silent_reason.
    static constexpr qint64 kSilenceGraceMs = 60000;
    void setState(const QString &state, const LiveText &message);
    /// Poll every \a milliseconds from now on. A no-op when that is already
    /// the period, so an unchanged projection never restarts the timer.
    void setPollInterval(int milliseconds);
    void block(const QString &key, const LiveText &message);
    void clearIncident();
    /// Updates the early-warning episode from a confirmed desktop projection;
    /// returns true only when a new serial was created. Unknown states retain it.
    bool updateWarning(const QString &state, const LiveText &message);
    bool receivedGameDataSinceWarning();
    void clearWarning();
    /// A QPointer: IpcClient fails every request still in flight from its own
    /// destructor, and those callbacks land here while the backend is already
    /// being torn down (review finding M-1).
    QPointer<IBackend> m_backend;
    QTimer m_timer;
    /// Started by the last clean read of both prerequisites; invalid otherwise.
    QElapsedTimer m_prerequisitesConfirmed;
    /// Raised by every invalidation; a check confirms only if none came after it started.
    quint64 m_prerequisiteEpoch = 0;
    quint64 m_checkEpoch = 0;
    quint64 m_generation = 0;
    quint64 m_captureRevision = 0;
    quint64 m_statusSequence = 0;
    QVariantMap m_latestCapture;
    /// The Collector's own sentence for a region left unknown because a manual
    /// choice made for another client contradicts this one's install path: its
    /// TextRef and Chinese, both empty when the last full status had none.
    QVariant m_regionMismatchRef;
    QString m_regionMismatchText;
    bool m_initializationPending = false;
    /// True while a projection made only because the settings read is unanswered is applied.
    bool m_transientProjection = false;
    bool m_busy = false;
    /// A refresh() was asked for while a read was out; one more full read follows that read.
    bool m_refreshQueued = false;
    bool m_maintenance = false;
    bool m_userObservation = false;
    bool m_observeOnly = false;
    bool m_regionUnsupported = false;
    bool m_followAttempted = false;
    bool m_stopAttempted = false;
    bool m_stopPending = false;
    bool m_pending = false;
    bool m_followReady = false;
    bool m_validationReady = false;
    bool m_warningActive = false;
    bool m_warningPending = false;
    bool m_recoveryPending = false;
    quint64 m_warningSerial = 0;
    QString m_currentGame;
    QString m_warningGame;
    // Last confirmed unavailable snapshot. Recovery needs a subsequent game IPC
    // segment in this capture, or the first one from its replacement.
    QVariantMap m_warningCapture;
    LiveText m_warningMessage;
    // Kept as recipes so a language switch re-renders them (LiveText.h).
    LiveText m_followError;
    LiveText m_validationError;
    QString m_incident;
    QString m_state = QStringLiteral("checking");
    LiveText m_message{[] { return tr("正在检查自动记录能力…"); }};
    int m_messageSerial = 0;
};
}
