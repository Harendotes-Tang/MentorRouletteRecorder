#include "CandidateReviewController.h"
#include "AppSettings.h"
#include "CollectorText.h"
#include "DisplayTimeZone.h"
#include "IBackend.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QUuid>
#include <algorithm>
#include <utility>

namespace {
constexpr int kIndexPageSize = 200;
constexpr int kMaxObservations = 20000;
/// The player round last exported and the two files it produced, as compact JSON in the local
/// Desktop settings, so a restarted card shows that round as exported instead of offering a
/// second export without the tester's answers (audit 2026-11-26 I4-1).
const QString &exportedRoundKey()
{
    static const QString value = QStringLiteral("candidate_round/exported");
    return value;
}

/// A round id as startRound mints it: a UUID without braces; empty for anything else.
QString canonicalRoundId(const QString &id)
{
    const QUuid round(id);
    return !round.isNull() && round.toString(QUuid::WithoutBraces) == id ? id : QString();
}

/// A refusal kept for later: the Collector's message, following the language through
/// the reply's message_ref (contracts/collector-texts.md), or its code when it sent none.
mr::LiveText failureText(const mr::BackendReply *reply, const QString &code, const QString &message)
{
    return message.isEmpty() ? mr::LiveText::verbatim(code)
                             : mr::collector_text::replyErrorText(reply, message);
}

// Hypotheses that become timeline events. Everything else (queue acks, zone-load
// cluster members) is packet-level detail for the maintainer's list only.
bool isEventRow(const QVariantMap &row)
{
    const auto name = row.value(QStringLiteral("hypothesis_name")).toString();
    if (name == QLatin1String("ZONE_LOAD"))
        return row.value(QStringLiteral("direction")).toString() == QLatin1String("NONE");
    return name == QLatin1String("QUEUE_REGISTRATION") || name == QLatin1String("FINDER_ACTION")
        || name == QLatin1String("QUEUE_CANCELLATION") // pre-2026-09-06 name of FINDER_ACTION
        || name == QLatin1String("FINDER_STATE_NOTIFICATION");
}

// Finder notifications arrive in a short burst (two 0x0323 in the live trace); they are
// one event to the user.
constexpr qint64 kFinderBurstMs = 2000;
// A duty entry has to follow the finder state update within this window (confirm -> loading
// screen took 24 s live), or the update is treated as stale (it also follows a cancel).
constexpr qint64 kPopToEntryMs = 3LL * 60 * 1000;

bool before(const QVariant &left, const QVariant &right)
{
    const auto a = left.toMap();
    const auto b = right.toMap();
    // The monotonic clock defines capture order even if Windows wall time is corrected.
    const auto at = a.value(QStringLiteral("t_ms")).toLongLong();
    const auto bt = b.value(QStringLiteral("t_ms")).toLongLong();
    return at == bt ? a.value(QStringLiteral("observation_id")).toString() <
                         b.value(QStringLiteral("observation_id")).toString() : at < bt;
}
} // namespace

namespace mr {
CandidateReviewController::CandidateReviewController(QObject *parent)
    : QObject(parent)
    // The export folder is a local directory the Collector reported, opened with
    // QUrl::fromLocalFile, which backend data cannot re-scheme (as openCaptureValidationFolder).
    , m_openUrl([](const QUrl &url) { return QDesktopServices::openUrl(url); })
{
    m_liveRefresh.setSingleShot(true);
    m_liveRefresh.setInterval(750);
    connect(&m_liveRefresh, &QTimer::timeout, this, [this] {
        // Status-only refresh is a separate signal, never AppController::refreshAll.
        Q_EMIT captureStatusRefreshRequested();
        if (m_active && !m_loading && m_reviewBusyId.isEmpty()) loadPage(m_page);
    });
    const auto relabel = [this] {
        // The messages are recipes; only the session labels were built as text.
        for (auto &session : m_sessions) {
            auto summary = session.toMap();
            summary[QStringLiteral("label")] = sessionLabel(summary);
            session = summary;
        }
        Q_EMIT changed();
    };
    onLanguageChanged(this, relabel);
    // The labels carry a local time (显示时区).
    connect(DisplayTimeZone::notifier(), &DisplayTimeZone::changed, this, relabel);
}

void CandidateReviewController::setBackend(IBackend *backend)
{
    if (m_backend) disconnect(m_backend, nullptr, this, nullptr);
    disconnected();
    m_backend = backend;
    if (!backend) return;
    connect(backend, &IBackend::connectionChanged, this, [this] {
        if (!m_backend->isConnected()) disconnected();
        else if (m_active) refresh();
    });
}

void CandidateReviewController::disconnected()
{
    ++m_connectionGeneration;
    ++m_pageGeneration;
    ++m_indexGeneration;
    m_liveRefresh.stop();
    m_loading = m_indexLoading = m_indexComplete = m_exporting = m_settingsBusy = m_finishing = false;
    m_roundSettingsKnown = false;
    m_rows.clear();
    m_total = 0;
    m_hasNewObservations = false;
    m_sessions.clear();
    clearIndex();
    m_reviewBusyId.clear();
    m_indexMessage = [] { return tr("连接后刷新候选观测。"); };
    Q_EMIT changed();
}

void CandidateReviewController::setSettings(AppSettings *settings)
{
    m_settings = settings;
    if (!settings) return;
    restoreExportedRound();
    const auto draft = settings->candidateRoundFinishDraft();
    const QString id = canonicalRoundId(draft.value(QStringLiteral("round_id")).toString());
    if (id.isEmpty()) return;
    m_finishRoundId = id;
    m_roundAnswers = IBackend::candidateRoundAnswersPayload(draft.value(QStringLiteral("answers")).toMap()).toVariantMap();
}

void CandidateReviewController::restoreExportedRound()
{
    const QJsonObject saved = QJsonDocument::fromJson(
        m_settings->value(exportedRoundKey(),QString()).toUtf8()).object();
    const QString id = canonicalRoundId(saved.value(QStringLiteral("round_id")).toString());
    const QString target = saved.value(QStringLiteral("target_path")).toString();
    if (id.isEmpty() || target.isEmpty()) return;
    m_exportedRoundId = id;
    m_roundExportResult = {{QStringLiteral("target_path"), target},
                           {QStringLiteral("sha256_path"), saved.value(QStringLiteral("sha256_path")).toString()}};
    Q_EMIT changed();
}

void CandidateReviewController::rememberExportedRound(const QString &roundId, const QVariantMap &result)
{
    if (!m_settings) return;
    const QString saved = roundId.isEmpty() ? QString() : QString::fromUtf8(QJsonDocument(QJsonObject{
        {QStringLiteral("round_id"), roundId},
        {QStringLiteral("target_path"), result.value(QStringLiteral("target_path")).toString()},
        {QStringLiteral("sha256_path"), result.value(QStringLiteral("sha256_path")).toString()},
    }).toJson(QJsonDocument::Compact));
    m_settings->setValue(exportedRoundKey(), saved);
}

void CandidateReviewController::clearRoundFinishDraft()
{
    if (!finishPending()) return;
    m_finishRoundId.clear();
    if (m_settings)
        m_settings->setCandidateRoundFinishDraft({});
}

bool CandidateReviewController::roundRecoverable() const
{
    return m_roundSettingsKnown && m_scopedRoundsSupported && !m_candidateEnabled
        && !m_roundId.isEmpty() && m_roundId != m_exportedRoundId;
}

bool CandidateReviewController::canDiscardRoundFinish() const
{
    return finishPending() && !m_finishing && !m_settingsBusy;
}

void CandidateReviewController::adoptCaptureSettings(const QVariantMap &settings)
{
    if (!m_backend || !m_backend->isConnected()) return;
    const QString key = QStringLiteral("candidate_round_id");
    const bool supported = settings.contains(key);
    const bool enabled = settings.value(QStringLiteral("candidate_validation_enabled")).toBool();
    const QString observedId = settings.value(key).toString();
    const bool adoptId = !m_settingsBusy && observedId != m_roundId;
    const bool changedSettings = !m_roundSettingsKnown || supported != m_scopedRoundsSupported
        || enabled != m_candidateEnabled;
    m_roundSettingsKnown = true;
    m_scopedRoundsSupported = supported;
    m_candidateEnabled = enabled;
    if (adoptId) {
        m_roundId = observedId;
        if (!m_roundId.isEmpty() && m_roundId != m_finishRoundId && m_roundId != m_exportedRoundId) {
            // A maintenance session reports no player ID. Keep a pending or
            // exported player round until another player round takes its place.
            if (finishPending()) m_settingsError.clear();
            clearRoundFinishDraft();
            m_roundAnswers.clear();
            m_roundExportResult.clear();
            m_roundExportError.clear();
            if (!m_exportedRoundId.isEmpty())
                rememberExportedRound({}, {});
            m_exportedRoundId.clear();
        }
        m_seen.clear();
    }
    if (adoptId || changedSettings)
        Q_EMIT changed();
}

void CandidateReviewController::setActive(bool active)
{
    m_active = active;
    if (active && !m_indexComplete && !m_indexLoading) refresh();
}

QVariantMap CandidateReviewController::pageInfo() const
{
    return {{QStringLiteral("page"), m_page}, {QStringLiteral("page_size"), pageSize()},
            {QStringLiteral("total"), m_total}};
}

QVariantList CandidateReviewController::anchorPairs() const
{
    if (m_sessionId.isEmpty()) return m_pairs;
    QVariantList selected;
    for (const auto &pair : m_pairs)
        if (pair.toMap().value(QStringLiteral("capture_session_id")).toString() == m_sessionId)
            selected.append(pair);
    return selected;
}

void CandidateReviewController::refresh()
{
    if (!m_backend || !m_backend->isConnected()) {
        m_error = [] { return tr("Collector 未连接，请连接后重试。"); };
        Q_EMIT changed();
        return;
    }
    m_hasNewObservations = false;
    m_liveRefresh.stop();
    loadPage(m_page);
    startIndex();
}

void CandidateReviewController::setSessionId(const QString &sessionId)
{
    if (sessionId == m_sessionId) return;
    m_sessionId = sessionId;
    m_rows.clear();
    m_total = 0;
    loadPage(1);
}

void CandidateReviewController::loadPage(int page)
{
    if (!m_backend || !m_backend->isConnected()) return;
    const int generation = ++m_pageGeneration;
    m_page = qBound(1, page, kMaxObservations / pageSize());
    m_loading = true;
    m_error.clear();
    Q_EMIT changed();
    BackendReply *pageReply = m_backend->queryCandidateObservations(m_sessionId, {}, {}, m_page, pageSize());
    const QPointer<BackendReply> pageGuard(pageReply);
    pageReply->whenDone(
        this, [this, generation, pageGuard](bool ok, const QVariantMap &payload, const QString &code, const QString &message) {
            if (generation != m_pageGeneration) return;
            m_loading = false;
            if (!ok) {
                m_error = failureText(pageGuard, code, message);
                Q_EMIT changed();
                return;
            }
            const auto info = payload.value(QStringLiteral("page_info")).toMap();
            const auto items = payload.value(QStringLiteral("items")).toList();
            const int total = info.value(QStringLiteral("total"), -1).toInt();
            if (total < 0 || total > kMaxObservations || items.size() > pageSize()
                || info.value(QStringLiteral("page")).toInt() != m_page
                || info.value(QStringLiteral("page_size")).toInt() != pageSize()) {
                m_error = [] { return tr("候选分页响应不完整，请刷新。"); };
            } else {
                m_total = total;
                const int last = qMax(1, (total + pageSize() - 1) / pageSize());
                if (m_page > last) { loadPage(last); return; }
                m_rows = items;
            }
            Q_EMIT changed();
        });
}

void CandidateReviewController::clearIndex()
{
    m_indexExpectedTotal = -1;
    m_indexIds.clear();
    m_indexSessions.clear();
    m_indexEvents.clear();
    m_pairs.clear();
    m_timeline.clear();
}

void CandidateReviewController::startIndex(bool retry)
{
    if (!m_backend || !m_backend->isConnected()) return;
    const int generation = ++m_indexGeneration;
    m_indexRetried = retry;
    m_indexChanged = false;
    m_indexLoading = true;
    m_indexComplete = false;
    clearIndex();
    m_indexUpperUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    m_indexMessage = [retry] {
        return retry ? tr("观测发生变化，重新读取会话索引（1/1）……") : tr("正在读取完整会话与锚点索引……");
    };
    Q_EMIT changed();
    if (generation == m_indexGeneration) readIndexPage(1, generation);
}

void CandidateReviewController::readIndexPage(int page, int generation)
{
    BackendReply *indexReply = m_backend->queryCandidateObservations({}, {}, m_indexUpperUtc, page, kIndexPageSize);
    const QPointer<BackendReply> indexGuard(indexReply);
    indexReply->whenDone(
        this, [this, page, generation, indexGuard](bool ok, const QVariantMap &payload, const QString &code, const QString &message) {
            if (generation != m_indexGeneration) return;
            if (!ok) { indexFailed(failureText(indexGuard, code, message), false); return; }
            const auto info = payload.value(QStringLiteral("page_info")).toMap();
            const int total = info.value(QStringLiteral("total"), -1).toInt();
            const auto items = payload.value(QStringLiteral("items")).toList();
            if (m_indexExpectedTotal < 0) m_indexExpectedTotal = total;
            const int expected = qBound(0, total - ((page - 1) * kIndexPageSize), kIndexPageSize);
            if (total < 0 || total > kMaxObservations || total != m_indexExpectedTotal || items.size() != expected
                || info.value(QStringLiteral("page")).toInt() != page
                || info.value(QStringLiteral("page_size")).toInt() != kIndexPageSize) {
                indexFailed(LiveText([] { return tr("观测数量发生变化，需重新刷新后查看锚点配对。"); }), true);
                return;
            }
            for (const auto &value : items) {
                const auto row = value.toMap();
                const auto id = row.value(QStringLiteral("observation_id")).toString();
                const auto session = row.value(QStringLiteral("capture_session_id")).toString();
                const auto stamp = row.value(QStringLiteral("observed_at_utc")).toString();
                if (id.isEmpty() || session.isEmpty() || !QDateTime::fromString(stamp, Qt::ISODateWithMs).isValid()
                    || m_indexIds.contains(id)) {
                    indexFailed(LiveText([] { return tr("分页出现重复或缺失观测，需重新刷新。"); }), true);
                    return;
                }
                m_indexIds.insert(id);
                auto summary = m_indexSessions.value(session);
                if (summary.isEmpty()) {
                    summary = {{QStringLiteral("session_id"), session}, {QStringLiteral("count"), 0},
                               {QStringLiteral("first_at_utc"), stamp}, {QStringLiteral("last_at_utc"), stamp}};
                }
                summary[QStringLiteral("count")] = summary.value(QStringLiteral("count")).toInt() + 1;
                if (stamp < summary.value(QStringLiteral("first_at_utc")).toString()) summary[QStringLiteral("first_at_utc")] = stamp;
                if (stamp > summary.value(QStringLiteral("last_at_utc")).toString()) summary[QStringLiteral("last_at_utc")] = stamp;
                m_indexSessions.insert(session, summary);
                if (isEventRow(row)) {
                    const auto connection = row.value(QStringLiteral("connection_tag")).toString();
                    if (!connection.isEmpty()) m_indexEvents[session + QLatin1Char('|') + connection].append(row);
                }
            }
            Q_EMIT changed();
            if (page * kIndexPageSize < total) {
                QTimer::singleShot(0, this, [this, page, generation] {
                    if (generation == m_indexGeneration) readIndexPage(page + 1, generation);
                });
            } else if (m_indexIds.size() != total || m_indexChanged) {
                indexFailed(LiveText([] { return tr("捕获期间观测发生变化，需重新刷新后查看锚点配对。"); }), true);
            } else {
                finishIndex();
            }
        });
}

void CandidateReviewController::indexFailed(const LiveText &message, bool retryable)
{
    if (retryable && !m_indexRetried) {
        startIndex(true);
        return;
    }
    m_indexLoading = false;
    m_indexComplete = false;
    m_pairs.clear();
    m_timeline.clear();
    m_indexMessage = message;
    Q_EMIT changed();
}

void CandidateReviewController::finishIndex()
{
    m_sessions.clear();
    for (auto summary : std::as_const(m_indexSessions)) {
        summary[QStringLiteral("label")] = sessionLabel(summary);
        m_sessions.append(summary);
    }
    std::ranges::sort(m_sessions, [](const QVariant &a, const QVariant &b) {
        const auto x = a.toMap();
        const auto y = b.toMap();
        const auto xt = x.value(QStringLiteral("last_at_utc")).toString();
        const auto yt = y.value(QStringLiteral("last_at_utc")).toString();
        if (xt != yt) return xt > yt;
        return x.value(QStringLiteral("session_id")).toString() < y.value(QStringLiteral("session_id")).toString();
    });
    buildTimeline();
    m_indexLoading = false;
    m_indexComplete = true;
    m_indexMessage = [count = m_indexIds.size()] {
        return tr("已读取全部 %1 条观测；进本／离开为推断，请对照实际经历核对。").arg(count);
    };
    if (!m_sessionId.isEmpty() && !m_indexSessions.contains(m_sessionId)) {
        m_sessionId.clear();
        loadPage(1);
    }
    // Keep only the small public summaries after validation; no second copy of event rows.
    m_indexSessions.clear();
    m_indexEvents.clear();
    Q_EMIT changed();
}

QString CandidateReviewController::sessionLabel(const QVariantMap &summary)
{
    const auto local = DisplayTimeZone::toDisplay(
        QDateTime::fromString(summary.value(QStringLiteral("first_at_utc")).toString(), Qt::ISODateWithMs));
    return tr("%1 · %2 · %3 条")
        .arg(local.toString(QStringLiteral("MM-dd HH:mm")), summary.value(QStringLiteral("session_id")).toString().left(8))
        .arg(summary.value(QStringLiteral("count")).toInt());
}

// Reads the event rows of one connection in capture order and names them.
//
// What the live session of 2026-09-06 established (docs/live-validation-guide.md
// section 7.3): every zone-load burst is one zone transition, the first burst on a
// connection is the login itself, and entering or leaving a duty does not open a new
// connection on the CN client. So a burst on its own says "zone changed", nothing more.
// The finder state update (sent after the user confirms or cancels) is what tells
// entries apart: the first burst shortly after one is the duty entry, the burst after
// that is the exit. Without one in between, bursts are shown as plain zone changes and
// nothing is paired -- a guess is not evidence.
void CandidateReviewController::buildTimeline()
{
    m_timeline.clear();
    m_pairs.clear();
    for (auto rows : std::as_const(m_indexEvents)) {
        std::ranges::sort(rows, before);
        bool sawLogin = false;
        bool inDuty = false;
        qint64 popAt = -1;
        qint64 lastFinderAt = -1;
        qsizetype lastFinderIndex = -1;
        qsizetype entryIndex = -1;
        for (const auto &value : std::as_const(rows)) {
            const auto row = value.toMap();
            const auto name = row.value(QStringLiteral("hypothesis_name")).toString();
            const auto t = row.value(QStringLiteral("t_ms")).toLongLong();
            QVariantMap event{
                {QStringLiteral("capture_session_id"), row.value(QStringLiteral("capture_session_id"))},
                {QStringLiteral("connection_tag"), row.value(QStringLiteral("connection_tag"))},
                {QStringLiteral("observation_id"), row.value(QStringLiteral("observation_id"))},
                {QStringLiteral("at_utc"), row.value(QStringLiteral("observed_at_utc"))},
                {QStringLiteral("t_ms"), t},
                {QStringLiteral("hypothesis_name"), name},
                {QStringLiteral("review_verdict"), row.value(QStringLiteral("review_verdict"))},
                {QStringLiteral("review_note"), row.value(QStringLiteral("review_note"))},
                {QStringLiteral("count"), 1},
                {QStringLiteral("inferred"), false},
                {QStringLiteral("pair_at_utc"), QVariant{}},
            };
            if (name == QLatin1String("FINDER_STATE_NOTIFICATION")) {
                if (lastFinderIndex >= 0 && t - lastFinderAt <= kFinderBurstMs) {
                    auto burst = m_timeline[lastFinderIndex].toMap();
                    burst[QStringLiteral("count")] = burst.value(QStringLiteral("count")).toInt() + 1;
                    m_timeline[lastFinderIndex] = burst;
                    lastFinderAt = t;
                    continue;
                }
                event[QStringLiteral("kind")] = QStringLiteral("finder");
                popAt = t;
                lastFinderAt = t;
                lastFinderIndex = m_timeline.size();
            } else if (name == QLatin1String("QUEUE_REGISTRATION")) {
                event[QStringLiteral("kind")] = QStringLiteral("queue");
            } else if (name == QLatin1String("FINDER_ACTION") || name == QLatin1String("QUEUE_CANCELLATION")) {
                event[QStringLiteral("kind")] = QStringLiteral("finder_action");
            } else {
                // ZONE_LOAD anchor.
                event[QStringLiteral("at_utc")] = row.value(QStringLiteral("first_observed_at_utc"), row.value(QStringLiteral("observed_at_utc")));
                event[QStringLiteral("inferred")] = true;
                if (!sawLogin) {
                    event[QStringLiteral("kind")] = QStringLiteral("login");
                    sawLogin = true;
                } else if (popAt >= 0 && t - popAt <= kPopToEntryMs && !inDuty) {
                    event[QStringLiteral("kind")] = QStringLiteral("duty_enter");
                    inDuty = true;
                    entryIndex = m_timeline.size();
                } else if (inDuty) {
                    event[QStringLiteral("kind")] = QStringLiteral("duty_leave");
                    inDuty = false;
                    auto entry = m_timeline[entryIndex].toMap();
                    entry[QStringLiteral("pair_at_utc")] = event.value(QStringLiteral("at_utc"));
                    event[QStringLiteral("pair_at_utc")] = entry.value(QStringLiteral("at_utc"));
                    m_timeline[entryIndex] = entry;
                    m_pairs.append(QVariantMap{
                        {QStringLiteral("capture_session_id"), entry.value(QStringLiteral("capture_session_id"))},
                        {QStringLiteral("connection_tag"), entry.value(QStringLiteral("connection_tag"))},
                        {QStringLiteral("first_at_utc"), entry.value(QStringLiteral("at_utc"))},
                        {QStringLiteral("last_at_utc"), event.value(QStringLiteral("at_utc"))},
                        {QStringLiteral("first_observation_id"), entry.value(QStringLiteral("observation_id"))},
                        {QStringLiteral("last_observation_id"), event.value(QStringLiteral("observation_id"))},
                        {QStringLiteral("inferred"), true}, {QStringLiteral("complete"), true}});
                    entryIndex = -1;
                } else {
                    event[QStringLiteral("kind")] = QStringLiteral("zone");
                }
                popAt = -1;
                lastFinderIndex = -1;
            }
            m_timeline.append(event);
        }
        if (inDuty && entryIndex >= 0) {
            const auto entry = m_timeline[entryIndex].toMap();
            m_pairs.append(QVariantMap{
                {QStringLiteral("capture_session_id"), entry.value(QStringLiteral("capture_session_id"))},
                {QStringLiteral("connection_tag"), entry.value(QStringLiteral("connection_tag"))},
                {QStringLiteral("first_at_utc"), entry.value(QStringLiteral("at_utc"))},
                {QStringLiteral("last_at_utc"), QVariant{}},
                {QStringLiteral("first_observation_id"), entry.value(QStringLiteral("observation_id"))},
                {QStringLiteral("last_observation_id"), QVariant{}},
                {QStringLiteral("inferred"), true}, {QStringLiteral("complete"), false}});
        }
    }
    // Each capture session has its own clock, shared by all of its connections. Keep the
    // published session order fixed, then order every event in that session by t_ms.
    // A zone anchor displays its first UTC but retains its last t_ms for ordering/inference.
    QHash<QString, qsizetype> sessionOrder;
    for (qsizetype i = 0; i < m_sessions.size(); ++i)
        sessionOrder.insert(m_sessions[i].toMap().value(QStringLiteral("session_id")).toString(), i);
    std::ranges::sort(m_timeline, [&sessionOrder](const QVariant &a, const QVariant &b) {
        const auto x = a.toMap();
        const auto y = b.toMap();
        const auto sx = sessionOrder.value(x.value(QStringLiteral("capture_session_id")).toString());
        const auto sy = sessionOrder.value(y.value(QStringLiteral("capture_session_id")).toString());
        if (sx != sy) return sx < sy;
        const auto xt = x.value(QStringLiteral("t_ms")).toLongLong();
        const auto yt = y.value(QStringLiteral("t_ms")).toLongLong();
        if (xt != yt) return xt > yt;
        const auto cx = x.value(QStringLiteral("connection_tag")).toString();
        const auto cy = y.value(QStringLiteral("connection_tag")).toString();
        if (cx != cy) return cx < cy;
        return x.value(QStringLiteral("observation_id")).toString() < y.value(QStringLiteral("observation_id")).toString();
    });
    std::ranges::sort(m_pairs, [](const QVariant &a, const QVariant &b) {
        return a.toMap().value(QStringLiteral("first_at_utc")).toString() > b.toMap().value(QStringLiteral("first_at_utc")).toString();
    });
}

QVariantList CandidateReviewController::timeline() const
{
    if (m_sessionId.isEmpty()) return m_timeline;
    QVariantList selected;
    for (const auto &event : m_timeline)
        if (event.toMap().value(QStringLiteral("capture_session_id")).toString() == m_sessionId)
            selected.append(event);
    return selected;
}

void CandidateReviewController::observeLiveEvent(const QVariantMap &event)
{
    // The event names its hypothesis (and the inferred ZONE_LOAD / window rows); the
    // round keeps the distinct names, never anything of the packet.
    const QString name = event.value(QStringLiteral("name")).toString();
    if (!name.isEmpty() && !m_seen.contains(name)) m_seen.append(name);
    m_hasNewObservations = true;
    m_indexChanged = true;
    m_indexComplete = false;
    m_pairs.clear();
    m_timeline.clear();
    if (!m_indexLoading) m_indexMessage = [] { return tr("有新观测，刷新后重新计算完整锚点配对。"); };
    if (!m_liveRefresh.isActive()) m_liveRefresh.start();
    Q_EMIT changed();
}

void CandidateReviewController::review(const QString &id, const QString &verdict, const QString &note)
{
    if (!m_backend || !m_backend->isConnected() || !m_reviewBusyId.isEmpty()) return;
    if (id.isEmpty() || !QStringList{QStringLiteral("CORRECT"), QStringLiteral("WRONG"), QStringLiteral("UNSURE")}.contains(verdict)
        || note.size() > 2000) {
        m_reviewError = [] { return tr("请选择有效观测与核对结论，备注最多 2000 字符。"); };
        Q_EMIT changed();
        Q_EMIT reviewFinished(id, false, m_reviewError.text());
        return;
    }
    const int generation = m_connectionGeneration;
    m_reviewBusyId = id;
    m_reviewError.clear();
    // A cancelled page read already moved m_page; it is read again once the
    // verdict is stored, or the page number and the rows disagree (review OI-8).
    const bool pageWasLoading = m_loading;
    const int cancelledPage = ++m_pageGeneration; // A pending read must not replace the just-reviewed row with older data.
    m_loading = false;
    Q_EMIT changed();
    if (generation != m_connectionGeneration) return;
    BackendReply *reviewReply = m_backend->reviewCandidateObservation(id, verdict, note);
    const QPointer<BackendReply> reviewGuard(reviewReply);
    reviewReply->whenDone(this,
        [this, generation, id, note, pageWasLoading, cancelledPage, reviewGuard](bool ok, const QVariantMap &payload, const QString &code, const QString &message) {
            if (generation != m_connectionGeneration) return;
            m_reviewBusyId.clear();
            if (!ok) {
                m_reviewError = failureText(reviewGuard, code, message);
            } else {
                const auto patch = [&](QVariantList &list) {
                    for (auto &value : list) {
                        auto row = value.toMap();
                        if (row.value(QStringLiteral("observation_id")).toString() != id) continue;
                        row[QStringLiteral("review_verdict")] = payload.value(QStringLiteral("review_verdict"));
                        row[QStringLiteral("reviewed_at_utc")] = payload.value(QStringLiteral("reviewed_at_utc"));
                        row[QStringLiteral("review_note")] = note.trimmed().isEmpty() ? QVariant{} : note.trimmed();
                        value = row;
                    }
                };
                patch(m_rows);
                // Earlier pages and the outstanding request can both predate the verdict.
                if (m_indexLoading) startIndex();
                else patch(m_timeline);
                if (generation != m_connectionGeneration) return;
            }
            // No later read was started meanwhile: finish the one this review cut off.
            if (pageWasLoading && cancelledPage == m_pageGeneration) loadPage(m_page);
            Q_EMIT changed();
            Q_EMIT reviewFinished(id, ok, m_reviewError.text());
        });
}

void CandidateReviewController::writeSettings(const QJsonObject &changes, const std::function<void()> &applied)
{
    if (!m_backend || !m_backend->isConnected() || m_settingsBusy) return;
    const int generation = m_connectionGeneration;
    m_settingsBusy = true;
    m_settingsError.clear();
    Q_EMIT changed();
    if (generation != m_connectionGeneration) return;
    BackendReply *settingsReply = m_backend->updateCaptureSettings(changes);
    const QPointer<BackendReply> settingsGuard(settingsReply);
    settingsReply->whenDone(this,
        [this, generation, settingsGuard, applied](bool ok, const QVariantMap &payload, const QString &code,
                                                   const QString &message) {
            if (generation != m_connectionGeneration) return;
            m_settingsBusy = false;
            if (!ok) {
                m_settingsError = failureText(settingsGuard, code, message);
                m_finishing = false;
                if (finishPending())
                    Q_EMIT captureSettingsRefreshRequested();
            } else {
                Q_EMIT captureSettingsApplied(payload);
                Q_EMIT captureStatusRefreshRequested();
            }
            Q_EMIT changed();
            if (ok && applied && generation == m_connectionGeneration)
                applied();
        });
}

QVariantList CandidateReviewController::eligibleOpcodes(const QVariantList &hypotheses) const
{
    QVariantList opcodes;
    for (const auto &value : hypotheses) {
        const auto hypothesis = value.toMap();
        const auto opcode = hypothesis.value(QStringLiteral("opcode")).toString();
        if (hypothesis.value(QStringLiteral("research_eligible")).toBool() && !opcode.isEmpty()
            && !opcodes.contains(opcode))
            opcodes.append(opcode);
    }
    return opcodes;
}

void CandidateReviewController::startRound(const QVariantList &hypotheses)
{
    if (!m_backend || !m_backend->isConnected() || !m_roundSettingsKnown || m_settingsBusy
        || m_candidateEnabled || finishPending()) return;
    if (!m_scopedRoundsSupported) {
        m_settingsError = [] { return tr("当前后台服务无法按轮次限定证据，请更新软件后重试。"); };
        Q_EMIT changed();
        return;
    }
    const QString profileId = hypotheses.value(0).toMap().value(QStringLiteral("profile_id")).toString();
    if (profileId.isEmpty()) return;
    // The same request binds the consent, candidate profile and whitelist.
    writeSettings({{QStringLiteral("candidate_validation_enabled"), true},
                   {QStringLiteral("candidate_round_id"), QUuid::createUuid().toString(QUuid::WithoutBraces)},
                   {QStringLiteral("candidate_round_profile_id"), profileId},
                   {QStringLiteral("research_payload_opcodes"),
                    QJsonArray::fromVariantList(eligibleOpcodes(hypotheses))}});
}

void CandidateReviewController::finishRound()
{
    if (!m_backend || !m_backend->isConnected() || !m_roundSettingsKnown || !m_scopedRoundsSupported
        || m_settingsBusy || m_exporting || m_finishing) return;
    if (!finishPending()) {
        if (m_roundId.isEmpty() || (!m_candidateEnabled && !roundRecoverable())) return;
        m_finishRoundId = m_roundId;
        if (m_settings) {
            m_settings->setCandidateRoundFinishDraft({
                {QStringLiteral("round_id"), m_finishRoundId},
                {QStringLiteral("answers"), m_roundAnswers},
            });
        }
    }
    const QString roundId = m_finishRoundId;
    m_finishing = true;
    m_roundExportError.clear();
    // The Collector accepts repeat stops for an already closed round. Its
    // settings may describe a maintenance session, so enforce scope at export.
    writeSettings({{QStringLiteral("candidate_validation_enabled"), false},
                   {QStringLiteral("candidate_round_id"), roundId},
                   {QStringLiteral("research_payload_opcodes"), QJsonArray()}},
                  [this, roundId] {
        if (m_finishRoundId == roundId) {
            exportEvidence(roundId);
        } else {
            m_finishing = false;
            Q_EMIT changed();
        }
    });
}

void CandidateReviewController::discardRoundFinish()
{
    if (!canDiscardRoundFinish()) return;
    clearRoundFinishDraft();
    m_roundAnswers.clear();
    m_roundExportError.clear();
    m_settingsError.clear();
    Q_EMIT changed();
}

void CandidateReviewController::stopUnscopedRound()
{
    if (!m_roundSettingsKnown || !m_candidateEnabled || !m_roundId.isEmpty() || finishPending()) return;
    writeSettings({{QStringLiteral("candidate_validation_enabled"), false},
                   {QStringLiteral("research_payload_opcodes"), QJsonArray()}});
}

void CandidateReviewController::openExportFolder()
{
    openExportFolder(m_exportResult, m_exportError);
}

void CandidateReviewController::openRoundExportFolder()
{
    openExportFolder(m_roundExportResult, m_roundExportError);
}

void CandidateReviewController::openExportFolder(const QVariantMap &result, LiveText &error)
{
    const QString target = result.value(QStringLiteral("target_path")).toString();
    const QString directory = target.isEmpty() ? QString() : QFileInfo(target).absolutePath();
    if (directory.isEmpty() || !QDir(directory).exists() || !m_openUrl
        || !m_openUrl(QUrl::fromLocalFile(directory))) {
        error = [] { return tr("无法打开证据文件所在的文件夹，请按上面的路径自行打开。"); };
        Q_EMIT changed();
    }
}

void CandidateReviewController::setCandidateEnabled(bool enabled)
{
    writeSettings({{QStringLiteral("candidate_validation_enabled"), enabled}});
}

void CandidateReviewController::setResearchOpcodes(const QVariantList &opcodes)
{
    writeSettings({{QStringLiteral("research_payload_opcodes"), QJsonArray::fromVariantList(opcodes)}});
}

void CandidateReviewController::setRoundAnswers(const QVariantMap &answers)
{
    // Kept as they will travel, so the property shows what an export sends.
    if (finishPending()) return;
    const QVariantMap normalized = IBackend::candidateRoundAnswersPayload(answers).toVariantMap();
    if (normalized == m_roundAnswers) return;
    m_roundAnswers = normalized;
    Q_EMIT changed();
}

void CandidateReviewController::exportEvidence()
{
    if (!m_finishing)
        exportEvidence({});
}

void CandidateReviewController::exportEvidence(const QString &roundId)
{
    if (!m_backend || !m_backend->isConnected() || m_exporting) return;
    const bool scoped = !roundId.isEmpty();
    const int generation = m_connectionGeneration;
    m_exporting = true;
    (scoped ? m_roundExportError : m_exportError).clear();
    (scoped ? m_roundExportResult : m_exportResult).clear();
    QString path;
    if (!m_targetOverride.isEmpty()) path = QDir(m_targetOverride).absoluteFilePath(
        QStringLiteral("candidate-evidence-") + QUuid::createUuid().toString(QUuid::WithoutBraces) + QStringLiteral(".json"));
    Q_EMIT changed();
    if (generation != m_connectionGeneration) return;
    BackendReply *exportReply = m_backend->exportCandidateEvidence(path, scoped ? m_roundAnswers : QVariantMap{}, roundId);
    const QPointer<BackendReply> exportGuard(exportReply);
    exportReply->whenDone(this,
        [this, generation, exportGuard, scoped, roundId](bool ok, const QVariantMap &payload, const QString &code, const QString &message) {
            if (generation != m_connectionGeneration) return;
            m_exporting = false;
            if (scoped) {
                m_finishing = false;
                if (m_finishRoundId != roundId) {
                    Q_EMIT changed();
                    return;
                }
                if (ok) {
                    m_exportedRoundId = roundId;
                    rememberExportedRound(roundId, payload);
                    clearRoundFinishDraft();
                }
            }
            if (!ok) {
                (scoped ? m_roundExportError : m_exportError) = failureText(exportGuard, code, message);
                if (scoped) Q_EMIT captureSettingsRefreshRequested();
            } else {
                (scoped ? m_roundExportResult : m_exportResult) = payload;
            }
            Q_EMIT changed();
        });
}
} // namespace mr
