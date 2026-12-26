#include "CaptureValidationController.h"

#include "CollectorText.h"
#include "IBackend.h"

#include <QSet>
#include <QScopeGuard>

namespace {

constexpr int kBasePollMs = 750;
/// After this many consecutive transient failures the controller stops asking
/// and says so, rather than polling a Collector that accepts the pipe but never
/// answers for the rest of the session.
constexpr int kMaxRetries = 6;

constexpr QLatin1StringView kVerified("VERIFIED");

} // namespace

namespace mr {

CaptureValidationController::CaptureValidationController(Host *host, QObject *parent)
    : QObject(parent)
    , m_host(host)
{
    m_pollTimer.setInterval(kBasePollMs);
    connect(&m_pollTimer, &QTimer::timeout, this, [this] {
        // A profile query that has used up its retries is not asked again until
        // 重新扫描; a running validation still has its status polled.
        if ((m_profileStale || !m_profileLoaded) && m_profileRetryCount < kMaxRetries)
            refreshProfile();
        refreshStatusSnapshot();
    });
    // Every label is built when it is read; error and feedback are recipes.
    onLanguageChanged(this, [this] { Q_EMIT changed(); });
}

void CaptureValidationController::setBackend(IBackend *backend)
{
    m_backend = backend;
}

// ---------------------------------------------------------------------------
// Projection
// ---------------------------------------------------------------------------

QString CaptureValidationController::state() const
{
    return m_status.value(QStringLiteral("state")).toString();
}

bool CaptureValidationController::active() const
{
    const QString value = state();
    return value == QLatin1String("WAITING") || value == QLatin1String("RECORDING")
           || value == QLatin1String("STOPPING");
}

bool CaptureValidationController::recording() const
{
    return state() == QLatin1String("RECORDING");
}

bool CaptureValidationController::saved() const
{
    const QString trace = m_status.value(QStringLiteral("trace_path")).toString();
    const QString hashFile = m_status.value(QStringLiteral("sha256_path")).toString();
    const QString hash = m_status.value(QStringLiteral("sha256")).toString();
    return state() == QLatin1String("COMPLETED") && !trace.isEmpty() && !hashFile.isEmpty()
           && hash.size() == 64;
}

QString CaptureValidationController::notice() const
{
    return tr("仅验证，不自动记录；取证文件仅保存在本机，不会自动上传。");
}

bool CaptureValidationController::markerEnabled() const
{
    return m_backend && m_backend->isConnected() && recording() && !m_markerBusy
           && !m_commandBusy;
}

QString CaptureValidationController::effectiveProfileStatus() const
{
    QString standalone = m_profile.value(QStringLiteral("status")).toString();
    QString fromStatus = m_host ? m_host->captureProfileStatus() : QString();
    if (standalone.isEmpty())
        return fromStatus;
    if (fromStatus.isEmpty())
        return standalone;
    if (standalone == kVerified && fromStatus == kVerified)
        return standalone;
    // The two sources disagree. Take the one that is not VERIFIED; when
    // neither is, prefer the status object, which travels with every GetStatus
    // and is therefore the fresher of the two.
    return fromStatus != kVerified ? fromStatus : standalone;
}

CaptureValidationController::Action CaptureValidationController::captureAction() const
{
    // A stale snapshot can still identify an ongoing capture to stop, but
    // after retries run out it cannot authorize a new start.
    const auto current = state();
    if (current == QLatin1String("WAITING"))
        return Action::CancelWait;
    if (current == QLatin1String("RECORDING"))
        return Action::StopValidation;
    if (current == QLatin1String("STOPPING"))
        return Action::Stopping;
    if (m_host && m_host->formalCapturing())
        return Action::StopCapture;
    if (m_retriesExhausted)
        return Action::Unconfirmed;
    if (!m_profileLoaded || !m_statusLoaded)
        return Action::Loading;
    if (m_host && m_host->candidateValidationEnabled())
        return Action::StartCandidate;
    return effectiveProfileStatus() == kVerified ? Action::StartCapture : Action::StartValidation;
}

QString CaptureValidationController::actionLabel() const
{
    // No 「…」 on a button: while a command is on the wire, or a validation is
    // stopping, the button keeps the label of the action under way and its
    // turning ring (busy, bound in QML) shows the wait; it is disabled meanwhile.
    switch (captureAction()) {
    case Action::CancelWait: return tr("取消等待");
    case Action::StopValidation:
    case Action::Stopping: return tr("停止验证");
    case Action::StopCapture: return tr("停止捕获");
    case Action::Unconfirmed: return tr("状态未确认");
    case Action::Loading: return tr("正在确认状态");
    case Action::StartCandidate: return tr("开始候选捕获");
    case Action::StartCapture: return tr("开始捕获");
    case Action::StartValidation: return tr("开始验证");
    }
    Q_UNREACHABLE();
}

bool CaptureValidationController::actionEnabled() const
{
    return canPerform(captureAction());
}

bool CaptureValidationController::canPerform(Action action) const
{
    // A marker in flight is answered first, as for metadataActionEnabled(): a stop would
    // drop its answer, a refusal included (review 2026-12-16, 4.2).
    if (!m_backend || !m_backend->isConnected() || m_commandBusy || m_markerBusy)
        return false;
    if (action == Action::Stopping || action == Action::Unconfirmed || action == Action::Loading)
        return false;
    return action != Action::StartValidation || m_available;
}

bool CaptureValidationController::metadataActionEnabled() const
{
    // A marker in flight is answered before the round can be stopped: a stop
    // would drop its answer, refusal included, and the 采证 page would count a
    // marker the trace may not hold (review RV4-6).
    if (!m_backend || !m_backend->isConnected() || m_commandBusy || m_markerBusy
        || state() == QLatin1String("STOPPING"))
        return false;
    if (active()) return true;
    return m_statusLoaded && m_available && !(m_host && m_host->formalCapturing()
        && (m_host->captureProfileStatus().isEmpty() || m_host->captureProfileStatus() == kVerified
            || m_profile.value(QStringLiteral("status")).toString() == kVerified));
}

void CaptureValidationController::setMetadataOwned(bool owned)
{
    if (m_metadataOwned == owned) return;
    m_metadataOwned = owned;
    Q_EMIT metadataOwnershipChanged(owned);
}

QString CaptureValidationController::modeStatusText() const
{
    if (!m_backend || !m_backend->isConnected())
        return tr("状态未知（Collector 未连接）");
    const QString value = state();
    if (value == QLatin1String("WAITING"))
        return tr("验证等待中（不自动记录）");
    if (value == QLatin1String("RECORDING"))
        return tr("验证取证中（不自动记录）");
    if (value == QLatin1String("STOPPING"))
        return tr("验证停止中（正在排空已接收标记）");
    if (m_host && m_host->formalCapturing()) {
        if (m_host->candidateValidationEnabled()) return tr("候选观测中；VERIFIED 解析可独立生成正式记录");
        return effectiveProfileStatus() == kVerified ? tr("正式记录监听中") : tr("被动监听（不自动记录）");
    }
    if (m_status.value(QStringLiteral("reason")).toString() == QLatin1String("CANCELLED"))
        return tr("已取消等待，未创建取证文件");
    if (value == QLatin1String("COMPLETED"))
        return saved() ? tr("验证取证已保存") : tr("验证已结束，文件不完整");
    if (value == QLatin1String("FAILED"))
        return tr("验证失败");
    if (m_retriesExhausted)
        return tr("无法确认验证状态（已停止重试）");
    if (!m_statusLoaded)
        return tr("正在确认捕获状态");
    return tr("已停止");
}

QString CaptureValidationController::modeCompactText() const
{
    if (!m_backend || !m_backend->isConnected())
        return tr("状态未知");
    const QString value = state();
    if (value == QLatin1String("WAITING"))
        return tr("验证等待中");
    if (value == QLatin1String("RECORDING"))
        return tr("验证取证中");
    if (value == QLatin1String("STOPPING"))
        return tr("验证停止中");
    if (m_host && m_host->formalCapturing()) {
        if (m_host->candidateValidationEnabled()) return tr("候选观测中");
        return effectiveProfileStatus() == kVerified ? tr("正式监听中") : tr("被动监听中");
    }
    if (m_status.value(QStringLiteral("reason")).toString() == QLatin1String("CANCELLED"))
        return tr("已取消验证");
    if (value == QLatin1String("COMPLETED"))
        return saved() ? tr("验证已保存") : tr("验证已结束");
    if (value == QLatin1String("FAILED"))
        return tr("验证失败");
    if (m_retriesExhausted)
        return tr("状态未确认");
    if (!m_statusLoaded)
        return tr("状态未知");
    return tr("已停止");
}

void CaptureValidationController::setAdapterId(const QString &adapterId)
{
    if (active() || m_commandBusy || m_adapterId == adapterId)
        return;
    m_adapterId = adapterId;
    Q_EMIT changed();
}

// ---------------------------------------------------------------------------
// Polling
// ---------------------------------------------------------------------------

void CaptureValidationController::scheduleRetry()
{
    // The two refreshes count their failures apart and the backoff follows the
    // worse one: a status that answers says nothing about a profile query that
    // keeps failing, and must not reset its count (review OI-7).
    const int failures = qMax(m_retryCount, m_profileRetryCount);
    if (failures >= kMaxRetries) {
        m_retriesExhausted = true;
        // Only the profile query gave up: a running validation still needs its
        // own status read, at the ordinary period.
        if (active() && m_retryCount < kMaxRetries) {
            m_pollTimer.setInterval(kBasePollMs);
            if (!m_pollTimer.isActive())
                m_pollTimer.start();
            return;
        }
        m_pollTimer.stop();
        return;
    }
    // 750 / 1500 / 3000 / 6000 ms, then flat. Backoff, not a fixed drum beat.
    const auto shift = static_cast<unsigned>(qMin(failures, 3));
    m_pollTimer.setInterval(kBasePollMs * static_cast<int>(1U << shift));
    if (!m_pollTimer.isActive())
        m_pollTimer.start();
}

void CaptureValidationController::clearRetry()
{
    m_retryCount = 0;
    m_profileRetryCount = 0;
    m_retriesExhausted = false;
    m_pollTimer.setInterval(kBasePollMs);
}

void CaptureValidationController::reset()
{
    ++m_generation;
    ++m_statusSerial;
    ++m_markerSerial;
    ++m_profileSerial;
    m_status = QJsonObject();
    m_profile = QJsonObject();
    m_statusInFlight = false;
    m_statusRefreshQueued = false;
    m_profileInFlight = false;
    m_statusLoaded = false;
    m_available = false;
    m_profileLoaded = false;
    m_profileStale = false;
    m_commandBusy = false;
    m_markerBusy = false;
    m_errorFromStatus = false;
    m_error.clear();
    m_feedback.clear();
    clearRetry();
    m_pollTimer.stop();
}

void CaptureValidationController::refreshProfile()
{
    if (!m_backend || m_profileInFlight)
        return;
    m_profileInFlight = true;
    const quint64 serial = ++m_profileSerial;

    BackendReply *reply = m_backend->getProtocolProfileStatus();
    const QPointer<BackendReply> guard(reply);
    reply->whenDone(
        this, [this, serial, guard](bool ok, const QVariantMap &payload, const QString &,
                                    const QString &) {
            m_profileInFlight = false;
            if (serial != m_profileSerial)
                return;

            if (ok) {
                m_profile = QJsonObject::fromVariantMap(payload);
                m_profileLoaded = true;
                m_profileStale = false;
                m_profileRetryCount = 0;
                if (m_retryCount == 0)
                    clearRetry();
            } else if (BackendReply::isUnknownMessage(guard)) {
                // A refusal of the message is an answer: this Collector has no profile
                // status to give, and that is a stable fact, not a hiccup.
                m_profile = QJsonObject();
                m_profileLoaded = true;
                m_profileStale = false;
                m_profileRetryCount = 0;
                if (m_retryCount == 0)
                    clearRetry();
            } else {
                // Transient: keep the last known snapshot, or one timeout
                // disables the capture button permanently, and retry on the
                // shared poll timer.
                m_profileStale = true;
                ++m_profileRetryCount;
                scheduleRetry();
            }
            {
                Q_EMIT changed();
            }
        });
}

void CaptureValidationController::refreshStatusSnapshot()
{
    if (!m_backend || !m_backend->isConnected()) return;
    if (m_statusInFlight) {
        m_statusRefreshQueued = true;
        return;
    }

    m_statusInFlight = true;
    m_statusRefreshQueued = false;
    const quint64 serial = ++m_statusSerial;
    const quint64 generation = m_generation;

    BackendReply *reply = m_backend->getCaptureValidationStatus();
    const QPointer<BackendReply> guard(reply);
    reply->whenDone(
        this, [this, serial, generation, guard](bool ok, const QVariantMap &payload,
                                                const QString &code, const QString &message) {
            if (serial != m_statusSerial)
                return;
            m_statusInFlight = false;
            // 命令使旧 GET 过期时，仍必须执行等待中的新代次读取；IDLE 没有轮询兜底。
            const auto queuedRefresh = qScopeGuard([this] {
                if (m_statusRefreshQueued) {
                    m_statusRefreshQueued = false;
                    QTimer::singleShot(0, this, &CaptureValidationController::refreshStatusSnapshot);
                }
            });
            if (!m_backend || !m_backend->isConnected())
                return;
            if (generation != m_generation)
                return;

            if (!ok) {
                m_errorFromStatus = true;
                if (BackendReply::isUnknownMessage(guard)) {
                    m_statusLoaded = true;
                    m_available = false;
                    m_status = QJsonObject();
                    clearRetry();
                    m_pollTimer.stop();
                    m_error = [message] {
                        return message.isEmpty()
                                   ? tr("当前后台服务不支持桌面验证，请更新软件后重试。")
                                   : tr("当前后台服务不支持桌面验证，请更新软件后重试。（%1）").arg(message);
                    };
                } else {
                    // A timeout or transport error is not evidence that a newer
                    // Collector forgot the message. Keep the last canonical
                    // snapshot (and therefore the safe Stop action), make the
                    // uncertainty visible and retry with backoff.
                    ++m_retryCount;
                    scheduleRetry();
                    m_error = [exhausted = m_retriesExhausted, code, message] {
                        if (exhausted)
                            return tr("验证状态多次刷新失败（%1），已停止自动重试；"
                                      "可点击“重新检测游戏”再试一次。")
                                .arg(code);
                        if (message.isEmpty())
                            return tr("验证状态刷新失败（%1），将自动重试。").arg(code);
                        return tr("验证状态刷新失败：%1，将自动重试。").arg(message);
                    };
                }
                Q_EMIT changed();
                return;
            }
            applyStatus(payload, false);
        });
}

void CaptureValidationController::applyStatus(const QVariantMap &payload, bool clearError)
{
    m_status = QJsonObject::fromVariantMap(payload);
    m_statusLoaded = true;
    m_available = true;
    // 未知/缺字段不代表已结束；停止排空及断线重连确认期间仍归玩家所有。
    if (m_metadataOwned && !m_commandBusy && payload.contains(QStringLiteral("active"))
        && !payload.value(QStringLiteral("active")).toBool()) setMetadataOwned(false);
    if (clearError || m_errorFromStatus)
        m_error.clear();
    m_errorFromStatus = false;
    // The status answered; a profile query still failing keeps its own count.
    m_retryCount = 0;
    if (m_profileRetryCount == 0)
        clearRetry();

    if (active()) {
        // A running validation is read at the ordinary period, whatever the
        // profile query's backoff is doing.
        m_pollTimer.setInterval(kBasePollMs);
        if (!m_pollTimer.isActive())
            m_pollTimer.start();
    } else if (m_profileStale) {
        scheduleRetry();
    } else {
        m_pollTimer.stop();
    }
    {
        Q_EMIT changed();
    }
}

void CaptureValidationController::setFailure(const QString &code, const LiveText &message)
{
    m_errorFromStatus = false;
    m_error = message.isEmpty() ? LiveText::verbatim(code) : message;
    m_feedback.clear();
    if (m_host)
        m_host->showToast(m_error.text());
    Q_EMIT mutationFailed(code, message.text());
    Q_EMIT changed();
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

void CaptureValidationController::toggle()
{
    const Action action = captureAction();
    if (!canPerform(action))
        return;

    m_commandBusy = true;
    m_error.clear();
    Q_EMIT changed();

    if (action == Action::CancelWait || action == Action::StopValidation) {
        stopValidation();
        return;
    }

    if (action == Action::StopCapture) {
        const quint64 generation = ++m_generation;
        const quint64 captureRevision = m_host->formalCaptureRevision();
        BackendReply *reply = m_backend->stopCapture();
        const QPointer<BackendReply> guard(reply);
        reply->whenDone(
            this, [this, guard, generation, captureRevision](bool ok, const QVariantMap &payload,
                                     const QString &code, const QString &message) {
                m_commandBusy = false;
                if (generation != m_generation) {
                    Q_EMIT changed();
                    return;
                }
                if (!ok) {
                    setFailure(code, collector_text::replyErrorText(guard, message));
                    return;
                }
                if (m_host) {
                    if (captureRevision == m_host->formalCaptureRevision())
                        m_host->applyFormalCaptureStatus(payload);
                    m_host->refreshStatus();
                }
                Q_EMIT changed();
            });
        return;
    }

    if (action == Action::StartCapture || action == Action::StartCandidate) {
        ++m_generation;
        startFormalCapture(m_adapterId);
        return;
    }
    startValidation();
}

void CaptureValidationController::toggleMetadataObservation()
{
    if (!metadataActionEnabled()) return;
    setMetadataOwned(true);
    m_commandBusy = true;
    m_error.clear();
    Q_EMIT changed();
    if (active()) {
        stopValidation();
    } else {
        // 由采集器在同一生命周期锁内暂停未知模板监听并取得验证所有权，避免 FollowGame 抢占间隙。
        startValidation(m_host && m_host->formalCapturing(), m_identityProbe);
    }
}

void CaptureValidationController::startValidation(bool switchFromUnsupported, bool identityProbe)
{
    ++m_generation;
    m_error.clear();
    m_feedback.clear();
    const quint64 generation = m_generation;

    QJsonObject payload;
    if (!m_adapterId.isEmpty()) payload.insert(QStringLiteral("adapter_id"), m_adapterId);
    if (switchFromUnsupported) payload.insert(QStringLiteral("switch_from_unsupported"), true);
    if (identityProbe) payload.insert(QStringLiteral("identity_probe"), true);
    BackendReply *reply = m_backend->request(QStringLiteral("StartCaptureValidation"), payload);
    const QPointer<BackendReply> guard(reply);
    reply->whenDone(this, [this, guard, generation](bool ok, const QVariantMap &payload,
                                            const QString &code, const QString &message) {
            m_commandBusy = false;
            if (generation != m_generation) {
                Q_EMIT changed();
                return;
            }
            if (!ok) {
                setFailure(code, collector_text::replyErrorText(guard, message));
                if (m_metadataOwned) refreshStatusSnapshot();
                return;
            }
            applyStatus(payload);
        });
}

void CaptureValidationController::stopValidation()
{
    ++m_generation;
    m_feedback.clear();
    const quint64 generation = m_generation;

    BackendReply *reply = m_backend->stopCaptureValidation();
    const QPointer<BackendReply> guard(reply);
    reply->whenDone(this, [this, guard, generation](bool ok, const QVariantMap &payload,
                                            const QString &code, const QString &message) {
            m_commandBusy = false;
            if (generation != m_generation) {
                Q_EMIT changed();
                return;
            }
            if (!ok) {
                setFailure(code, collector_text::replyErrorText(guard, message));
                return;
            }
            applyStatus(payload);
        });
}

bool CaptureValidationController::canRetryFormalCapture() const
{
    return actionEnabled() && !active() && m_host && !m_host->formalCapturing()
        && effectiveProfileStatus() == kVerified;
}

void CaptureValidationController::retryFormalCapture()
{
    if (!canRetryFormalCapture())
        return;

    ++m_generation;
    m_commandBusy = true;
    m_error.clear();
    Q_EMIT changed();
    // Let the Collector resolve the saved preference, including a stale route.
    startFormalCapture({});
}

void CaptureValidationController::startFormalCapture(const QString &adapterId)
{
    const quint64 generation = m_generation;
    const quint64 captureRevision = m_host ? m_host->formalCaptureRevision() : 0;

    BackendReply *reply = m_backend->startCapture(adapterId);
    const QPointer<BackendReply> guard(reply);
    reply->whenDone(this, [this, guard, generation, captureRevision](bool ok, const QVariantMap &payload,
                                            const QString &code, const QString &message) {
            if (generation != m_generation) {
                m_commandBusy = false;
                Q_EMIT changed();
                return;
            }
            m_commandBusy = false;
            if (!ok) {
                setFailure(code, collector_text::replyErrorText(guard, message));
                return;
            }
            if (m_host) {
                if (captureRevision == m_host->formalCaptureRevision())
                    m_host->applyFormalCaptureStatus(payload);
                m_host->refreshStatus();
            }
            m_error.clear();
            Q_EMIT changed();
        });
}

void CaptureValidationController::addMarker(const QString &marker)
{
    // The single desktop-side copy of the whitelist. The Collector re-checks it
    // and the trace writer checks it again; this one only keeps the UI honest.
    // The five events of a run, then the five steps of the guided identity round
    // ($defs/AddCaptureValidationMarkerRequest).
    static const QSet<QString> allowed{QStringLiteral("queued"), QStringLiteral("pop"),
                                       QStringLiteral("entered"), QStringLiteral("victory"),
                                       QStringLiteral("left"),
                                       QStringLiteral("character_a"), QStringLiteral("character_b"),
                                       QStringLiteral("character_a_again"),
                                       QStringLiteral("after_teleport"), QStringLiteral("after_duty")};
    if (!allowed.contains(marker) || !recording()) {
        setFailure(QStringLiteral("ERR_BAD_REQUEST"),
                   LiveText([] { return tr("只能在验证取证中添加固定标记。"); }));
        return;
    }
    if (!m_backend || !m_backend->isConnected() || m_markerBusy || m_commandBusy)
        return;

    m_markerBusy = true;
    m_error.clear();
    m_feedback.clear();
    const quint64 generation = ++m_generation;
    const quint64 markerSerial = ++m_markerSerial;
    Q_EMIT changed();

    BackendReply *reply = m_backend->addCaptureValidationMarker(marker);
    const QPointer<BackendReply> guard(reply);
    reply->whenDone(this, [this, guard, generation, markerSerial](
                             bool ok, const QVariantMap &payload, const QString &code,
                             const QString &message) {
            if (markerSerial != m_markerSerial)
                return;
            m_markerBusy = false;
            if (generation != m_generation) {
                Q_EMIT changed();
                return;
            }
            if (!ok) {
                setFailure(code, collector_text::replyErrorText(guard, message));
                return;
            }
            m_feedback = [] { return tr("标记已接收"); };
            applyStatus(payload);
        });
}

} // namespace mr
