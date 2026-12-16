#include "AutomaticRecordingController.h"

#include "CollectorText.h"
#include "Formatters.h"
#include <QPointer>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <utility>

namespace mr {
namespace {
constexpr QLatin1StringView kMidstreamIncident("capture:midstream");
/// observeOnlyInThisProcess(): every controller built afterwards starts observe-only.
bool g_observeOnlyInThisProcess = false;

/// DEGRADED is a RUNNING capture that has dropped something this session. Its
/// drop counters are cumulative, so it stays DEGRADED while it keeps recording:
/// it is running for every decision here, as AppController::capturing() counts
/// it (audit 2026-12-06, K4-2).
bool captureRunning(const QVariantMap &c)
{
    const QString state = c.value(QStringLiteral("state")).toString();
    return state == QLatin1String("RUNNING") || state == QLatin1String("DEGRADED");
}
}

AutomaticRecordingController::AutomaticRecordingController(IBackend *backend, QObject *parent)
    : QObject(parent), m_backend(backend), m_observeOnly(g_observeOnlyInThisProcess)
{
    m_timer.setInterval(kActivePollMs);
    connect(&m_timer, &QTimer::timeout, this, &AutomaticRecordingController::poll);
    connect(backend, &IBackend::connectionChanged, this, [this] {
        // A connection change is the one moment nothing may be assumed about
        // the game, so the fast period comes back until an observation says
        // otherwise.
        setPollInterval(kActivePollMs);
        invalidatePrerequisites();
        ++m_generation;
        ++m_captureRevision;
        m_latestCapture.clear();
        m_initializationPending = false;
        m_busy = false;
        m_followAttempted = m_stopAttempted = false;
        m_stopPending = false;
        m_followError.clear();
        m_validationError.clear();
        // A disconnect is not evidence of recovery; retain acknowledged/pending incidents.
        setState(blocked() ? QStringLiteral("blocked") : QStringLiteral("checking"),
                 blocked() ? m_message : LiveText([] { return tr("正在连接自动记录服务，请稍候。"); }));
        refresh();
    });
    // The message is a recipe (LiveText): reading it again is the whole re-translation.
    onLanguageChanged(this, [this] { Q_EMIT changed(); });
    m_timer.start();
    QTimer::singleShot(0, this, &AutomaticRecordingController::refresh);
}

void AutomaticRecordingController::setMaintenance(bool enabled)
{
    if (m_maintenance == enabled) return;
    m_maintenance = enabled;
    invalidatePrerequisites();
    ++m_generation;
    m_busy = false;
    m_followError.clear();
    m_validationError.clear();
    m_followAttempted = m_stopAttempted = false;
    m_stopPending = false;
    clearIncident();
    clearWarning();
    const QPointer<AutomaticRecordingController> guard(this);
    Q_EMIT changed();
    if (!guard.isNull())
        refresh();
}

void AutomaticRecordingController::observeOnlyInThisProcess()
{
    g_observeOnlyInThisProcess = true;
}

void AutomaticRecordingController::setPollInterval(int milliseconds)
{
    if (m_timer.interval() == milliseconds)
        return;
    m_timer.setInterval(milliseconds);
    if (m_timer.isActive())
        m_timer.start();
}

void AutomaticRecordingController::setUserObservation(bool enabled)
{
    if (m_userObservation == enabled) return;
    m_userObservation = enabled;
    invalidatePrerequisites();
    ++m_generation; // 已在途的初始化不能越过玩家刚开始的采证。
    m_busy = false;
    m_stopAttempted = false;
    m_stopPending = false;
    m_validationError.clear();
    clearIncident();
    clearWarning();
    const QPointer<AutomaticRecordingController> guard(this);
    Q_EMIT changed();
    if (!guard.isNull())
        refresh();
}

void AutomaticRecordingController::setRegionUnsupported(bool unsupported)
{
    if (m_regionUnsupported == unsupported) return;
    m_regionUnsupported = unsupported;
    // The sentence on screen was built for the other reason; say it again.
    if (m_state == QLatin1String("blocked") && !m_busy)
        refresh();
}

void AutomaticRecordingController::setState(const QString &state, const LiveText &message)
{
    // Both texts are built now, in the language on screen, so a switch between
    // two polls does not count as something new to say.
    if (state != m_state || message.text() != m_message.text())
        ++m_messageSerial;
    m_state = state;
    m_message = message;
    const bool recoveryWasPending = m_recoveryPending;
    const bool freshWarning = updateWarning(state, message);
    const bool freshRecovery = !recoveryWasPending && m_recoveryPending;
    const auto publishedSerial = m_warningSerial;
    const QPointer<AutomaticRecordingController> guard(this);
    Q_EMIT changed();
    // A changed observer may synchronously accept a newer capture snapshot or
    // enter maintenance. Never deliver the warning that observer just withdrew.
    if (!guard.isNull() && freshWarning && m_warningActive && m_warningSerial == publishedSerial)
        Q_EMIT warningRaised();
    // The same holds for the recovery: one that an observer dismissed or withdrew
    // while it was being published is not announced.
    if (!guard.isNull() && freshRecovery && m_recoveryPending && m_warningSerial == publishedSerial)
        Q_EMIT recoveryRaised();
}

void AutomaticRecordingController::clearWarning()
{
    m_warningActive = false;
    m_warningPending = false;
    m_recoveryPending = false;
    m_warningGame.clear();
    m_warningCapture.clear();
    m_warningMessage.clear();
}

bool AutomaticRecordingController::receivedGameDataSinceWarning()
{
    // Older Collectors only expose semantic events as proof of a game read.
    // Their parser is recreated when the capture session changes.
    const QString ipc = QStringLiteral("ipc_decoded");
    const QString counter = m_latestCapture.contains(ipc) ? ipc : QStringLiteral("parse_ok_count");
    if (!m_latestCapture.contains(counter))
        return false;
    const QString session = QStringLiteral("capture_session_id");
    const QString currentSession = m_latestCapture.value(session).toString();
    const bool replaced = !currentSession.isEmpty() && m_warningCapture.contains(session)
        && currentSession != m_warningCapture.value(session).toString();
    if (!replaced && !m_warningCapture.contains(counter)) {
        // A partial warning snapshot gave no baseline. The next increase will
        // be fresh, even if this first complete reading includes older traffic.
        m_warningCapture = m_latestCapture;
        return false;
    }
    const qint64 before = replaced ? 0 : m_warningCapture.value(counter).toLongLong();
    return m_latestCapture.value(counter).toLongLong() > before;
}

bool AutomaticRecordingController::updateWarning(const QString &state, const LiveText &message)
{
    if (m_maintenance || m_userObservation || state == QLatin1String("waiting")
        || state == QLatin1String("observing")) {
        clearWarning();
        return false;
    }
    const bool anotherGame = !m_currentGame.isEmpty() && !m_warningGame.isEmpty()
        && m_currentGame != m_warningGame;
    if (state == QLatin1String("listening")) {
        const bool gameKnown = m_latestCapture.value(QStringLiteral("ffxiv_process_id")).toULongLong() > 0;
        if (anotherGame || (m_recoveryPending && !gameKnown)) {
            clearWarning();
        } else if (m_warningActive && gameKnown && receivedGameDataSinceWarning()) {
            const bool sameGame = !m_warningGame.isEmpty() && m_warningGame == m_currentGame;
            clearWarning();
            if (sameGame) {
                m_warningGame = m_currentGame;
                m_recoveryPending = true;
            }
        }
        return false;
    }
    // A status event that arrives while this poll's settings are still being read projects
    // "checking" for a moment. It says nothing about the capture, and withdrawing the recovery
    // on it would take back a notice that was just correctly raised (audit 2026-11-19, L3-7).
    if (m_recoveryPending && !m_transientProjection)
        clearWarning();
    const bool calibrationProgress = state == QLatin1String("calibrating")
        || state == QLatin1String("calibration_ready");
    const bool rawRecovering = m_latestCapture.value(QStringLiteral("path_recovery")).toMap()
        .value(QStringLiteral("state")).toString() == QLatin1String("RECOVERING");
    const QString rawSilent = silentReason(m_latestCapture);
    const bool rawMidstream = m_latestCapture.value(QStringLiteral("midstream_suspected")).toBool();
    const bool calibrationUnavailable = calibrationProgress
        && (rawRecovering || rawMidstream || !rawSilent.isEmpty());
    if (state != QLatin1String("recovering") && state != QLatin1String("listening_silent")
        && state != QLatin1String("blocked") && state != QLatin1String("calibration_blocked")
        && !calibrationUnavailable) {
        // Calibration progress is not evidence that formal recording recovered.
        // Preserve an existing episode, including its acknowledgement, until a
        // healthy listening projection or explicit exit withdraws it.
        if (calibrationProgress && m_warningActive)
            m_warningMessage = message;
        return false; // Missing/checking facts cannot establish recovery.
    }

    const bool fresh = !m_warningActive || anotherGame;
    if (fresh) {
        m_warningActive = true;
        m_warningPending = true;
        m_recoveryPending = false;
        ++m_warningSerial;
    }
    if (!m_currentGame.isEmpty())
        m_warningGame = m_currentGame;
    if (!m_latestCapture.isEmpty())
        m_warningCapture = m_latestCapture;
    if (state == QLatin1String("recovering") || (calibrationProgress && rawRecovering)) {
        m_warningMessage = LiveText([] {
            return tr("暂时读不到可用的游戏数据，自动记录尚未恢复。软件正在后台尝试恢复，恢复前不会自动生成记录。");
        });
    } else if (calibrationUnavailable) {
        const QVariantMap snapshot = m_latestCapture;
        const QString reason = rawMidstream ? QStringLiteral("MIDSTREAM") : rawSilent;
        m_warningMessage = LiveText([snapshot, reason] { return silentMessage(snapshot, reason); });
    } else {
        m_warningMessage = message;
    }
    return fresh;
}

void AutomaticRecordingController::clearIncident()
{
    m_incident.clear();
    m_pending = false;
}

void AutomaticRecordingController::block(const QString &key, const LiveText &message)
{
    const bool fresh = m_incident != key;
    m_incident = key;
    if (fresh) m_pending = true;
    const QPointer<AutomaticRecordingController> guard(this);
    setState(QStringLiteral("blocked"), message);
    if (!guard.isNull() && fresh && !m_maintenance && m_incident == key) Q_EMIT incidentRaised();
}

void AutomaticRecordingController::acknowledge()
{
    m_pending = false;
    Q_EMIT changed();
}

void AutomaticRecordingController::acknowledgeWarning()
{
    m_warningPending = false;
    m_recoveryPending = false;
    m_pending = false;
    Q_EMIT changed();
}

void AutomaticRecordingController::retry()
{
    // A read under way was asked with the attempt now being retried: its answers would only
    // say again that switching on was tried. It is superseded, as by a maintenance or an
    // observation change, and the check starts afresh (review 2026-12-16, 4.2).
    if (m_busy) {
        ++m_generation;
        m_busy = false;
    }
    m_followAttempted = m_stopAttempted = false;
    m_stopPending = false;
    m_followError.clear();
    m_validationError.clear();
    refresh();
}

void AutomaticRecordingController::invalidatePrerequisites()
{
    m_prerequisitesConfirmed.invalidate();
    ++m_prerequisiteEpoch;
}

void AutomaticRecordingController::refresh()
{
    // Whatever asked for a full read may have changed a prerequisite: until a read that
    // starts after it has come back clean, poll() reads them too.
    invalidatePrerequisites();
    if (m_busy) {
        // The read under way was sent before whatever asks for this one, so its answer cannot
        // stand for it: one more full read follows it (readCapture). Dropped, a game choice, a
        // calibration or a follow-the-game write went unread until the next poll - ten seconds
        // away while the game is not running.
        m_refreshQueued = true;
        return;
    }
    m_refreshQueued = false;
    if (m_maintenance || !m_backend || !m_backend->isConnected()) return;
    if (m_userObservation) {
        setState(QStringLiteral("observing"), LiveText([] { return tr("正在进行你主动开启的元数据采证，自动记录已暂停。请在「捕获诊断」停止采证。"); }));
        return;
    }
    m_busy = true;
    m_initializationPending = true;
    m_checkEpoch = m_prerequisiteEpoch;
    readSettings(m_generation);
}

void AutomaticRecordingController::poll()
{
    // A read is under way and answers for this tick. Going through refresh() would void what
    // that read confirms, so every poll on a slow Collector became a full read (review
    // 2026-12-16, 4.2).
    if (m_busy)
        return;
    const bool prerequisitesFresh = m_prerequisitesConfirmed.isValid()
                                    && !m_prerequisitesConfirmed.hasExpired(kPrerequisiteRecheckMs);
    if (!prerequisitesFresh || m_maintenance || m_userObservation || !m_backend
        || !m_backend->isConnected()) {
        refresh();
        return;
    }
    m_busy = true;
    readCapture(m_generation);
}

void AutomaticRecordingController::observeCapture(const QVariantMap &capture)
{
    // 缺失或空的字段不是“游戏已退出”，不能用它清除已确认的故障。
    if (capture.value(QStringLiteral("ffxiv_running")).metaType().id() != QMetaType::Bool)
        return;
    const auto revision = ++m_captureRevision;
    m_latestCapture = capture;
    const QPointer<AutomaticRecordingController> guard(this);
    Q_EMIT captureObserved(capture);
    if (guard.isNull() || revision != m_captureRevision || m_maintenance || m_userObservation
        || !m_backend || !m_backend->isConnected())
        return;
    // 初始化尚未答复时，不拿上一轮的设置错误为新会话建立故障。
    // 游戏退出、选择对象以及档案不可用则已有充分事实，可以立即投影。
    if (m_initializationPending && capture.value(QStringLiteral("ffxiv_running")).toBool()
        && capture.value(QStringLiteral("profile_status")).toString() == QLatin1String("VERIFIED")
        && !capture.value(QStringLiteral("game_selection_required")).toBool()) {
        const QString game = capture.value(QStringLiteral("ffxiv_process_id")).toString();
        const bool sameMidstreamIncident = !game.isEmpty() && m_incident == game + QLatin1Char(':') + kMidstreamIncident;
        // A confirmed recovery supersedes a retained silence instruction while
        // settings are still being checked. Keep independent prerequisites intact.
        if (sameMidstreamIncident && capture.value(QStringLiteral("npcap_installed")).toBool()
            && capture.value(QStringLiteral("path_recovery")).toMap()
                   .value(QStringLiteral("state")).toString() == QLatin1String("RECOVERING")
            && projectPathRecovery(capture))
            return;
        const LiveText checking([] { return tr("正在准备自动记录，请稍候…"); });
        // 新的游戏数据已推翻同一游戏的中途接入故障。设置检查仍在进行，随后才确认能否自动记录。
        if (sameMidstreamIncident && captureRunning(capture)
            && !capture.value(QStringLiteral("midstream_suspected")).toBool()
            && silentReason(capture).isEmpty() && receivedGameDataSinceWarning()) {
            clearIncident();
            m_warningMessage = checking;
        }
        const QScopedValueRollback<bool> transient(m_transientProjection, true);
        finishUnknown(checking);
        return;
    }
    project(capture);
}

void AutomaticRecordingController::observeStatusWarnings(const QVariantMap &status)
{
    // Either contradiction between the install path and the program file: with
    // a region chosen in 设置, or with none (then the folder name is the likely
    // cause, and choosing a region in 设置 would only be refused). Both
    // sentences say what to change, so neither offers the region selector.
    static constexpr const char *kMismatchKeys[] = {"capture.game.region_override_mismatch",
                                                    "capture.game.region_path_executable_mismatch"};
    static const QStringList kMismatches{QLatin1String(kMismatchKeys[0]), QLatin1String(kMismatchKeys[1])};
    m_regionMismatchRef.clear();
    m_regionMismatchText.clear();
    const QVariantList refs = status.value(QStringLiteral("warning_refs")).toList();
    const QVariantList texts = status.value(QStringLiteral("warnings")).toList();
    for (qsizetype i = 0; i < refs.size(); ++i) {
        if (!kMismatches.contains(refs.at(i).toMap().value(QStringLiteral("key")).toString()))
            continue;
        m_regionMismatchRef = refs.at(i);
        // warning_refs parallels warnings; another length is not trusted.
        if (refs.size() == texts.size())
            m_regionMismatchText = texts.at(i).toString();
        return;
    }
    // A Collector that sends no warning_refs: its Chinese line, word for word the
    // catalogue's, is the same sentence and is shown in the interface language.
    for (const char *key : kMismatchKeys) {
        const QVariantMap ref = collector_text::textRef(key);
        const QString chinese = collector_text::chinese(ref);
        for (const QVariant &text : texts) {
            if (!chinese.isEmpty() && text.toString() == chinese) {
                m_regionMismatchRef = ref;
                m_regionMismatchText = chinese;
                return;
            }
        }
    }
}

void AutomaticRecordingController::finishUnknown(const LiveText &message)
{
    // Missing facts cannot clear an incident, or resurrect a green status.
    setState(blocked() ? QStringLiteral("blocked") : QStringLiteral("checking"),
             blocked() ? m_message : message);
}

void AutomaticRecordingController::readSettings(quint64 generation)
{
    m_followReady = false;
    m_validationReady = false;
    if (!m_backend) return;
    m_backend->getCaptureSettings()->whenDone(this,
        [this, generation](bool ok, const QVariantMap &p, const QString &, const QString &) {
        if (generation != m_generation) return;
        if (!ok || !p.contains(QStringLiteral("follow_game"))) {
            setState(blocked() ? QStringLiteral("blocked") : QStringLiteral("checking"),
                     blocked() ? m_message : LiveText([] { return tr("正在检查自动记录设置…"); }));
            readValidation(generation); return;
        }
        Q_EMIT settingsConfirmed(p);
        m_followReady = p.value(QStringLiteral("follow_game")).toBool();
        if (!m_followReady) {
            setState(blocked() ? QStringLiteral("blocked") : QStringLiteral("checking"),
                     blocked() ? m_message : LiveText([] { return tr("正在开启游戏启动后自动记录…"); }));
            // An observe-only controller says so instead of writing the setting.
            if (m_followAttempted || !m_backend || m_observeOnly) {
                m_followError = [] { return tr("还没能开启自动记录，请点「重试自动记录」。"); };
                readValidation(generation); return;
            }
            m_followAttempted = true;
            m_backend->updateCaptureSettings({{QStringLiteral("follow_game"), true}})->whenDone(this,
                [this, generation](bool saved, const QVariantMap &settings, const QString &, const QString &message) {
                if (generation != m_generation) return;
                m_followReady = saved && settings.value(QStringLiteral("follow_game")).toBool();
                if (!m_followReady) {
                    m_followError = [message] { return tr("没能开启自动记录，请点「重试自动记录」或查看「捕获诊断」。%1").arg(message); };
                } else { m_followError.clear(); Q_EMIT settingsConfirmed(settings); }
                readValidation(generation);
            });
            return;
        }
        m_followError.clear();
        readValidation(generation);
    });
}

void AutomaticRecordingController::readValidation(quint64 generation)
{
    if (!m_backend) return;
    m_backend->getCaptureValidationStatus()->whenDone(this,
        [this, generation](bool ok, const QVariantMap &p, const QString &, const QString &) {
        if (generation != m_generation) return;
        if (!ok || !p.contains(QStringLiteral("active"))) {
            setState(blocked() ? QStringLiteral("blocked") : QStringLiteral("checking"),
                     blocked() ? m_message : LiveText([] { return tr("正在检查验证工具是否已停止…"); }));
            readCaptureAfterChecks(generation); return;
        }
        m_validationReady = !p.value(QStringLiteral("active")).toBool();
        if (!m_validationReady) {
            setState(blocked() ? QStringLiteral("blocked") : QStringLiteral("checking"),
                     blocked() ? m_message : LiveText([] { return tr("正在停止验证工具，请稍候。停止后才能自动记录。"); }));
            // An observe-only controller leaves another process's round running.
            if (!m_stopAttempted && m_backend && !m_observeOnly) {
                m_stopAttempted = true;
                m_backend->stopCaptureValidation()->whenDone(this,
                    [this, generation](bool stopped, const QVariantMap &status, const QString &, const QString &message) {
                    if (generation != m_generation) return;
                    m_validationReady = stopped && status.contains(QStringLiteral("active"))
                        && !status.value(QStringLiteral("active")).toBool();
                    // Stop acknowledges ownership drainage before it completes: STOPPING
                    // remains active in the existing IPC contract and is not a refusal.
                    m_stopPending = stopped && status.value(QStringLiteral("active")).toBool()
                        && status.value(QStringLiteral("state")).toString() == QLatin1String("STOPPING");
                    if (!m_validationReady && !m_stopPending)
                        m_validationError = [message] { return tr("验证工具还没有停止，暂时不能自动记录。请点「重试自动记录」。%1").arg(message); };
                    else m_validationError.clear();
                    readCaptureAfterChecks(generation);
                });
                return;
            }
            if (m_stopPending && p.value(QStringLiteral("state")).toString() == QLatin1String("STOPPING")) {
                m_validationError.clear();
            } else {
                m_stopPending = false;
                m_validationError = [] { return tr("验证工具还没有停止，暂时不能自动记录。请点「重试自动记录」。"); };
            }
        } else {
            m_stopPending = false;
            m_validationError.clear();
        }
        readCaptureAfterChecks(generation);
    });
}

void AutomaticRecordingController::readCaptureAfterChecks(quint64 generation)
{
    if (m_followReady && m_validationReady && m_followError.isEmpty() && m_validationError.isEmpty()
        && m_checkEpoch == m_prerequisiteEpoch)
        m_prerequisitesConfirmed.start();
    else
        m_prerequisitesConfirmed.invalidate();
    readCapture(generation);
}

void AutomaticRecordingController::readCapture(quint64 generation)
{
    if (!m_backend) return;
    m_initializationPending = false;
    const auto revision = m_captureRevision;
    const auto sequence = nextStatusSequence();
    m_backend->getStatus()->whenDone(this,
        [this, generation, revision, sequence](bool ok, const QVariantMap &p, const QString &, const QString &error) {
        if (generation != m_generation) return;
        m_busy = false;
        // A refresh asked for while this read was out runs once its answer is taken in.
        const QPointer<AutomaticRecordingController> self(this);
        const auto queuedRefresh = qScopeGuard([self] {
            if (!self.isNull() && std::exchange(self->m_refreshQueued, false))
                self->refresh();
        });
        if (revision != m_captureRevision) {
            if (!m_latestCapture.isEmpty() && !m_maintenance && !m_userObservation)
                project(m_latestCapture);
            return;
        }
        if (!ok) { finishUnknown(LiveText([error] { return tr("暂时无法确认自动记录服务是否正常。%1").arg(error); })); return; }
        auto capture = p.value(QStringLiteral("capture")).toMap();
        const auto game = p.value(QStringLiteral("game")).toMap();
        if (game.contains(QStringLiteral("install_path_readable")))
            capture.insert(QStringLiteral("install_path_readable"), game.value(QStringLiteral("install_path_readable")));
        if (capture.value(QStringLiteral("ffxiv_running")).metaType().id() != QMetaType::Bool) {
            finishUnknown(LiveText([] { return tr("正在获取自动记录状态，请稍候…"); })); return;
        }
        observeStatusWarnings(p);
        QVariantMap sections;
        for (const auto *name : {"npcap", "game", "update"}) {
            const auto key = QString::fromLatin1(name);
            if (p.value(key).metaType().id() == QMetaType::QVariantMap)
                sections.insert(key, p.value(key));
        }
        // Both lists belong to this capture. An older Collector may omit
        // warning_refs, and a clean snapshot may omit both lists.
        for (const auto *name : {"warnings", "warning_refs"}) {
            const auto key = QString::fromLatin1(name);
            sections.insert(key, p.value(key).toList());
        }
        const QPointer<AutomaticRecordingController> guard(this);
        Q_EMIT statusSectionsRead(sections, sequence);
        if (guard.isNull() || generation != m_generation || revision != m_captureRevision) return;
        observeCapture(capture);
    });
}

void AutomaticRecordingController::project(const QVariantMap &c)
{
    // Keep a known identity across incomplete observations. Missing identity is
    // not a new game; an explicit exit below clears the current warning instead.
    bool validGame = false;
    const auto game = c.value(QStringLiteral("ffxiv_process_id")).toULongLong(&validGame);
    if (c.value(QStringLiteral("ffxiv_running")).toBool() && validGame && game > 0)
        m_currentGame = QString::number(game);
    // A choice is asked for only while there is a listed client to choose. With
    // the only client closed (EXITED) or every client gone (MULTIPLE) the list
    // is empty, and that is the ordinary wait for the game below (review OD-1).
    const int listed = static_cast<int>(c.value(QStringLiteral("game_processes")).toList().size());
    if (c.value(QStringLiteral("game_selection_required")).toBool() && listed > 0) {
        setPollInterval(kActivePollMs);
        clearIncident();
        const QString reason = c.value(QStringLiteral("game_selection_reason")).toString();
        setState(QStringLiteral("choosing_game"), LiveText([reason, listed] {
            if (reason == QLatin1String("EXITED"))
                return tr("所选游戏已退出，记录已暂停。单开时重新启动同一游戏会自动接续；无法确认时请在总览或捕获诊断页重新选择游戏窗口。");
            if (reason == QLatin1String("IDENTITY_UNAVAILABLE"))
                return tr("暂时无法确认游戏的启动时间，记录已暂停。请重新检测后选择游戏窗口。");
            if (listed > 1)
                return tr("检测到多个游戏客户端，请在总览或捕获诊断页选择要记录的游戏窗口。");
            return tr("尚未确定要记录的游戏，请在总览或捕获诊断页选择要记录的游戏窗口。");
        }));
        return;
    }
    const LiveText initError = !m_followError.isEmpty() ? m_followError : m_validationError;
    if (!c.value(QStringLiteral("ffxiv_running")).toBool()) {
        // Nothing this poll reads can change while the game is not running,
        // and the Collector publishes a status event when it starts. Three
        // requests every two seconds all evening is pure noise.
        setPollInterval(kIdlePollMs);
        m_currentGame.clear();
        clearIncident();
        setState(QStringLiteral("waiting"), initError.isEmpty()
                 ? LiveText([] { return tr("等待游戏启动 · 可查看历史记录与统计"); }) : initError);
        return;
    }
    setPollInterval(kActivePollMs);
    const QString session = c.value(QStringLiteral("ffxiv_process_id")).toString() + QLatin1Char(':');
    const QString profile = c.value(QStringLiteral("profile_status")).toString();
    if (profile.isEmpty()) { finishUnknown(LiveText([] { return tr("正在检查当前游戏版本能否自动记录…"); })); return; }
    const bool pathUnreadable = c.contains(QStringLiteral("install_path_readable"))
                                && !c.value(QStringLiteral("install_path_readable")).toBool();
    const bool npcapMissing = c.contains(QStringLiteral("npcap_installed"))
                              && !c.value(QStringLiteral("npcap_installed")).toBool();
    const bool regionUnknown = c.contains(QStringLiteral("region"))
        && (c.value(QStringLiteral("region")).toString().isEmpty()
            || c.value(QStringLiteral("region")).toString() == QLatin1String("UNKNOWN"));
    const bool buildUnknown = c.contains(QStringLiteral("game_build"))
        && c.value(QStringLiteral("game_build")).toString().isEmpty();
    if (!c.contains(QStringLiteral("install_path_readable")) && buildUnknown) {
        // GetCaptureStatus/事件没有路径可读性，须等待完整 GetStatus 才能区分
        // 安装位置不可读和可读目录没有区服标记；缺字段不能当成路径可读。
        finishUnknown(LiveText([] { return tr("正在检查游戏安装位置、区服和版本，请稍候…"); }));
        return;
    }
    // 本机校准 outranks "协议档案不匹配": a mismatched profile is the situation
    // calibration exists for. An unreadable install path still wins - nothing can
    // be calibrated for an unknown build - and so does a missing Npcap, with no
    // packets to learn from.
    if (!pathUnreadable && !npcapMissing && !regionUnknown && !buildUnknown
        && profile != QLatin1String("VERIFIED") && projectCalibration(c))
        return;
    if (profile != QLatin1String("VERIFIED")) {
        const QString reason = [&] {
            if (pathUnreadable)
                return QStringLiteral("path");
            if (regionUnknown)
                return QStringLiteral("region");
            if (buildUnknown)
                return QStringLiteral("build");
            return QStringLiteral("profile:") + profile;
        }();
        const bool regionMismatch = m_regionMismatchRef.isValid() || !m_regionMismatchText.isEmpty();
        const bool regionUnsupported = m_regionUnsupported && profile == QLatin1String("UNSUPPORTED_BUILD");
        block(session + reason, LiveText([pathUnreadable, regionUnknown, buildUnknown, regionMismatch, regionUnsupported,
                                          mismatchRef = m_regionMismatchRef, mismatchText = m_regionMismatchText] {
            // The install path contradicts the program file (or a manual region
            // chosen for another client): the Collector's sentence says so and
            // what to change; choosing "the actual region" would not explain it,
            // and with no region chosen the Collector would refuse one anyway.
            if (regionUnknown && !pathUnreadable && regionMismatch)
                return collector_text::render(mismatchRef, mismatchText);
            if (regionUnknown && !pathUnreadable)
                return tr("无法识别游戏区服，暂时不能自动记录。请在「设置 → 通用」中选择实际区服（国服 / 繁中服 / 国际服），保存后会重新检查。");
            if (buildUnknown && !pathUnreadable)
                return tr("无法读取游戏版本，暂时不能自动记录。请确认游戏文件完整，再点「重新检测游戏」。");
            if (regionUnsupported && !pathUnreadable)
                return tr("目前还不支持这个区服的自动记录，校准也不会自动开始。请查看「捕获诊断」，期间可以先手动记录。");
            return pathUnreadable
                // 路径取自内核进程表，本就不需要额外权限，提权对此没有帮助，
                // 因此这里不再建议以管理员身份运行（审查 2026-09-21 第 1 条）。
                ? tr("找不到游戏的安装位置，无法确认游戏版本，暂时不能自动记录。请确认游戏已启动，再查看「捕获诊断」。")
                : tr("还没有适用于当前游戏版本的支持文件，暂时不能自动记录。请查看「捕获诊断」，期间可以先手动记录。");
        })); return;
    }
    if (!initError.isEmpty()) {
        block(session + (m_followError.isEmpty() ? QStringLiteral("validation") : QStringLiteral("follow")), initError);
        return;
    }
    if (!m_followReady || !m_validationReady) {
        finishUnknown(LiveText([] { return tr("正在准备自动记录，请稍候…"); })); return;
    }
    if (c.contains(QStringLiteral("npcap_installed")) && !c.value(QStringLiteral("npcap_installed")).toBool()) {
        block(session + QStringLiteral("npcap"), LiveText([] { return tr("尚未安装 Npcap 驱动，暂时不能自动记录。请按「捕获诊断」中的说明安装。"); })); return;
    }
    const QString error = c.value(QStringLiteral("last_error_code")).toString();
    const QString reason = silentReason(c);
    if (projectPathRecovery(c)) return;
    if (c.value(QStringLiteral("midstream_suspected")).toBool()
        || reason == QLatin1String("MIDSTREAM")) {
        block(session + kMidstreamIncident, LiveText([c, reason] { return silentMessage(c, reason); })); return;
    }
    if (!error.isEmpty() && error != QLatin1String("NONE")) {
        // The whole explanation is a sentence (captureErrorMessage): this
        // build's for a code it knows, else the Collector's own.
        block(session + QStringLiteral("capture:") + error, LiveText([c, error] {
            return captureErrorMessage(c, error);
        })); return;
    }
    if (!captureRunning(c)) {
        finishUnknown(LiveText([] { return tr("正在启动自动记录服务，请稍候…"); })); return;
    }
    if (!reason.isEmpty()) {
        // RUNNING is a fact about a socket, not about the game: a capture that
        // decodes nothing must not be shown as a green 「自动监听中」.
        clearIncident();
        setState(QStringLiteral("listening_silent"), LiveText([c, reason] { return silentMessage(c, reason); })); return;
    }
    clearIncident();
    // A profile this machine calibrated is a VERIFIED profile like any other,
    // but the user should be able to see where it came from without opening
    // the diagnostics page.
    const QString origin = c.value(QStringLiteral("profile_origin")).toString();
    if (origin == QLatin1String("LOCAL_CALIBRATION")) {
        setState(QStringLiteral("listening"),
                 LiveText([] { return tr("本机校准已完成，自动记录已开启。"); })); return;
    }
    if (origin == QLatin1String("SHARED_CALIBRATION")) {
        setState(QStringLiteral("listening"),
                 LiveText([] { return tr("共享校准已启用，自动记录已开启。"); })); return;
    }
    setState(QStringLiteral("listening"), LiveText([] { return tr("自动记录已开启，正在读取游戏数据。完成后的记录可在「历史记录」中查看。"); }));
}

/// The three calibration projections the capture page card binds to.
/// Returns false when \a c is not calibrating, so the caller falls through to
/// the ordinary profile rules.
///
/// Calibration itself is an expected patch-day state, so it sets attention
/// without raising an incident. A capture fault during observation takes the
/// same precedence and incident handling as it does during normal listening.
bool AutomaticRecordingController::projectCalibration(const QVariantMap &c)
{
    const QVariant raw = c.value(QStringLiteral("calibration"));
    if (!raw.isValid() || raw.isNull())
        return false;
    const QVariantMap calibration = raw.toMap();
    const QString state = calibration.value(QStringLiteral("state")).toString();

    if ((state == QLatin1String("WAITING") || state == QLatin1String("OBSERVING"))
        && projectPathRecovery(c))
        return true;

    if (state == QLatin1String("WAITING")
        || (state == QLatin1String("OBSERVING") && c.contains(QStringLiteral("state"))
            && !captureRunning(c))) {
        // Armed but nothing is being captured: say so instead of pretending the
        // roulette the player is about to run will be seen.
        const QString error = c.value(QStringLiteral("last_error_code")).toString();
        clearIncident();
        setState(QStringLiteral("calibrating"), LiveText([c, error] {
            // The Collector's own sentence for a code this build cannot word
            // stands as a sentence of its own, not inside the bracket.
            const QString sentence = collectorErrorSentence(c, error);
            QString detail;
            if (error.isEmpty() || error == QLatin1String("NONE"))
                detail = tr("正在连接游戏，暂时不能自动记录。");
            else if (!sentence.isEmpty())
                detail = tr("暂时读不到游戏数据，正在重试。%1 请查看「捕获诊断」。").arg(sentence);
            else
                detail = tr("暂时读不到游戏数据（%1），正在重试。请查看「捕获诊断」。").arg(Formatters::captureErrorLabel(error));
            return tr("当前游戏版本需要校准。%1").arg(detail);
        }));
        return true;
    }
    if (state == QLatin1String("OBSERVING")) {
        // 校准观察需要有效的捕获输入；已确认的连接故障优先于排本指引。
        // 复用正式监听的故障状态，恢复后仍投影同一份校准进度。
        const QString reason = silentReason(c);
        if (c.value(QStringLiteral("midstream_suspected")).toBool()
            || reason == QLatin1String("MIDSTREAM")) {
            block(c.value(QStringLiteral("ffxiv_process_id")).toString()
                      + QLatin1Char(':') + kMidstreamIncident,
                  LiveText([c, reason] { return silentMessage(c, reason); }));
            return true;
        }
        if (!reason.isEmpty()) {
            clearIncident();
            setState(QStringLiteral("listening_silent"),
                     LiveText([c, reason] { return silentMessage(c, reason); }));
            return true;
        }
        clearIncident();
        // A shared calibration that infers the match waits for the player's consent, and
        // nothing records until they give it; the banner has to send them to the card.
        const QVariantMap shared = calibration.value(QStringLiteral("shared")).toMap();
        if (shared.value(QStringLiteral("phase")).toString() == QLatin1String("AWAITING_CONSENT")
            && !shared.value(QStringLiteral("user_rejected")).toBool()) {
            setState(QStringLiteral("calibrating"),
                     LiveText([] { return tr("共享校准已通过检查。请在「捕获诊断」的「共享校准」中阅读说明，点「同意，开始记录」。"); }));
            return true;
        }
        // The four progress ticks live on the capture page's calibration card. This
        // sentence also appears in the dashboard's fixed-height 当前导随 card, so it
        // carries no progress suffix.
        setState(QStringLiteral("calibrating"), LiveText([] {
            return tr("正在校准当前游戏版本。"
                      "请照常完成随机任务，再按提示核对。完成前暂时不能自动记录。");
        }));
        return true;
    }
    if (state == QLatin1String("READY")) {
        int required = 0;
        const auto events = calibration.value(QStringLiteral("events")).toList();
        for (const auto &event : events) {
            if (event.toMap().value(QStringLiteral("requires_confirmation")).toBool())
                ++required;
        }
        clearIncident();
        setState(QStringLiteral("calibration_ready"),
                 LiveText([required] { return tr("还差最后一步：核对 %1 件事，就能开始自动记录。").arg(required); }));
        return true;
    }
    if (state == QLatin1String("BLOCKED")) {
        // The Collector's blockers are already written for the player
        // (section 2.2); repeating the first one verbatim is the whole message.
        const auto blockers = calibration.value(QStringLiteral("blockers")).toList();
        const QString first = blockers.isEmpty() ? QString() : blockers.first().toString();
        // blocker_refs parallels blockers; a list of another length is ignored as a
        // whole (contracts/collector-texts.md §3).
        const auto refs = calibration.value(QStringLiteral("blocker_refs")).toList();
        const QVariant firstRef = refs.size() == blockers.size() && !refs.isEmpty() ? refs.first() : QVariant();
        clearIncident();
        setState(QStringLiteral("calibration_blocked"), LiveText([first, firstRef] {
            return first.isEmpty() ? tr("校准遇到了问题，暂时不能自动记录。请查看「捕获诊断」。")
                                   : tr("%1 请查看「捕获诊断」。").arg(collector_text::render(firstRef, first));
        }));
        return true;
    }
    // IDLE and DONE are not calibration projections: DONE has already produced
    // a VERIFIED profile, so the ordinary listening path applies.
    return false;
}

bool AutomaticRecordingController::projectPathRecovery(const QVariantMap &c)
{
    const QString state = c.value(QStringLiteral("path_recovery")).toMap()
                              .value(QStringLiteral("state")).toString();
    const QString error = c.value(QStringLiteral("last_error_code")).toString();
    // Driver and version prerequisites cannot be fixed by rediscovering paths.
    // Their independent errors retain the existing actionable projection.
    if (!error.isEmpty() && error != QLatin1String("NONE")
        && error != QLatin1String("UNAVAILABLE") && error != QLatin1String("ERR_INTERNAL")
        && !error.startsWith(QLatin1String("ERR_CAPTURE_"))) {
        if (state == QLatin1String("RECOVERING")) {
            block(c.value(QStringLiteral("ffxiv_process_id")).toString()
                      + QStringLiteral(":capture:") + error, LiveText([c, error] {
                return captureErrorMessage(c, error);
            }));
            return true;
        }
        return false;
    }
    if (state == QLatin1String("RECOVERING")) {
        clearIncident();
        setState(QStringLiteral("recovering"), LiveText([] {
            return collector_text::render(QVariantMap{{QStringLiteral("key"),
                                                      QStringLiteral("capture.hint.path_recovering")}},
                QStringLiteral("正在自动寻找可读取的游戏网络路径，请稍候；暂时无需操作。"));
        }));
        return true;
    }
    // A failed recovery is never evidence of readable traffic, even if the
    // replacement source has not yet measured its own silent reason.
    if (state == QLatin1String("FAILED") && silentReason(c).isEmpty()
        && !c.value(QStringLiteral("midstream_suspected")).toBool()
        && (error.isEmpty() || error == QLatin1String("NONE"))) {
        block(c.value(QStringLiteral("ffxiv_process_id")).toString()
                  + QStringLiteral(":capture:path_recovery"), LiveText([c] {
            const QString hint = c.value(QStringLiteral("hint")).toString();
            return hint.isEmpty()
                ? tr("自动寻找网络路径未能恢复读取，请查看「捕获诊断」中的说明。")
                : collector_text::render(c.value(QStringLiteral("hint_ref")), hint);
        }));
        return true;
    }
    return false;
}

/// Why this RUNNING capture is producing nothing, or an empty string when it
/// is producing something (or has not been observed long enough to tell).
///
/// The Collector's own \c silent_reason is authoritative in both directions:
/// a value of NONE means it measured and found nothing wrong, and the local
/// heuristic must not overrule that. Only when the field is absent - an older
/// Collector - does the desktop fall back to the counters, and then only after
/// a full minute, because a capture that just started has measured nothing.
QString AutomaticRecordingController::silentReason(const QVariantMap &c)
{
    const QVariant reported = c.value(QStringLiteral("silent_reason"));
    if (reported.isValid() && !reported.isNull()) {
        const QString reason = reported.toString();
        return reason == QLatin1String("NONE") ? QString() : reason;
    }
    const QVariant decoded = c.value(QStringLiteral("messages_decoded"));
    const QVariant uptime = c.value(QStringLiteral("uptime_ms"));
    // Absent means "not measured"; that is never turned into an accusation.
    if (!decoded.isValid() || decoded.isNull() || !uptime.isValid() || uptime.isNull())
        return {};
    if (decoded.toLongLong() > 0 || uptime.toLongLong() <= kSilenceGraceMs)
        return {};
    return QStringLiteral("NO_STREAM_OWNERSHIP");
}

/// What to tell the player about \a reason. The Collector's hint wins when it
/// sent one: it knows the specific connection. No branch ever renders the
/// reason token itself.
QString AutomaticRecordingController::silentMessage(const QVariantMap &c, const QString &reason)
{
    // hint_ref renders it in the interface language (contracts/collector-texts.md).
    QString hint = collector_text::render(c.value(QStringLiteral("hint_ref")),
                                                c.value(QStringLiteral("hint")).toString());
    if (!hint.isEmpty())
        return hint;
    if ((reason == QLatin1String("MIDSTREAM") || c.value(QStringLiteral("midstream_suspected")).toBool())
        && c.value(QStringLiteral("preexisting_connections")).toLongLong() > 0)
        return collector_text::render(collector_text::textRef("capture.warning.preexisting"));
    if (reason == QLatin1String("NO_PACKETS_ON_ADAPTER"))
        return tr("当前监听路径暂未收到游戏流量。请在「捕获诊断」点「重新检测网卡」，再按网卡提示操作。");
    return tr("正在监听，但还没有收到可识别的游戏数据。");
}

/// The 2026-11-03 report: the Collector refused to start because it could not
/// tell which card carries the game, and said so in a sentence that told the
/// player what to do; this build had no wording for the code and answered "an
/// unrecognised problem". The status now carries that sentence beside the code
/// (last_error_text / last_error_ref, contracts/CHANGELOG.md 2026-11-04), and it
/// is what a player reads for a code this build cannot word itself.
QString AutomaticRecordingController::collectorErrorSentence(const QVariantMap &c, const QString &code)
{
    const auto ref = c.value(QStringLiteral("last_error_ref")).toMap();
    const QString key = ref.value(QStringLiteral("key")).toString();
    const bool actionableFault = code == QLatin1String("ERR_INTERNAL")
        && (key.startsWith(QLatin1String("capture.fault.monitor_"))
            || key == QLatin1String("capture.oodle.elevated_executable_unrecognised")
            || key == QLatin1String("capture.oodle.elevated_executable_unreadable")
            || key == QLatin1String("capture.oodle.elevated_library_refused")
            || key == QLatin1String("capture.oodle.elevated_folder_unsafe"));
    if (Formatters::captureErrorKnown(code) && !actionableFault)
        return {};
    const QString text = c.value(QStringLiteral("last_error_text")).toString();
    if (text.isEmpty())
        return {};
    // last_error_ref renders it in the interface language; an older Collector
    // or a sentence from outside the catalogue leaves the Chinese.
    return collector_text::render(c.value(QStringLiteral("last_error_ref")), text);
}

/// A player cannot act on "ERR_DB_BUSY". The sentence is the whole explanation;
/// the raw token only ever trails it, and only for a code neither this build
/// nor the Collector has wording for.
QString AutomaticRecordingController::captureErrorMessage(const QVariantMap &c, const QString &code)
{
    const QString sentence = collectorErrorSentence(c, code);
    QString detail;
    if (!sentence.isEmpty())
        detail = sentence;
    else if (Formatters::captureErrorKnown(code))
        detail = Formatters::captureErrorLabel(code);
    else
        detail = tr("%1（代码 %2）").arg(Formatters::captureErrorLabel(code), code);
    return tr("暂时不能自动记录。%1 请查看「捕获诊断」。").arg(detail);
}
}
