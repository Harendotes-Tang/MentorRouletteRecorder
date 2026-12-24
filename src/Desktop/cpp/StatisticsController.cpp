#include "StatisticsController.h"
#include "workflows/UtcTimestamp.h"
#include "CollectorText.h"
#include "IBackend.h"
#include "DisplayTimeZone.h"
#include "DutyCatalog.h"
#include "Formatters.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QMetaObject>
#include <QPointer>
#include <QTimeZone>
#include <utility>

namespace {
QVariantMap statCard(const QString &key, const QString &value)
{
    QVariantMap card;
    card.insert(QStringLiteral("k"), key);
    card.insert(QStringLiteral("v"), value);
    return card;
}

/// \a key of \a dashboard as a count, or a dash when the Collector has not said it: an
/// unread figure is not 0 (audit 2026-12-06, K1-1).
QString countOrDash(const QJsonObject &dashboard, const QString &key)
{
    const QJsonValue value = dashboard.value(key);
    return value.isDouble() ? QString::number(value.toInt()) : mr::Formatters::dash();
}

/// The regions a scope read of \a scopeRegion brings ("" = the overview of every region).
QStringList regionsOfScope(const QString &scopeRegion)
{
    return scopeRegion.isEmpty()
        ? QStringList{QStringLiteral("CN"), QStringLiteral("TC"), QStringLiteral("GLOBAL")}
        : QStringList{scopeRegion};
}
} // namespace

namespace mr {

StatisticsController::StatisticsController(IBackend *backend, QObject *parent, const QString &recordRegion)
    : QObject(parent)
    , m_backend(backend)
    , m_dungeons(new DungeonStatsModel(this))
    , m_jobs(new JobStatsModel(this))
    , m_recordRegion(isRecordRegion(recordRegion) ? recordRegion : QString())
    , m_systemZoneId([] { return QTimeZone::systemTimeZoneId(); })
{
    m_trendZoneKey = trendZoneKey();
    applyRegionFilter();
    m_dungeons->setBackend(backend);
    m_jobs->setBackend(backend);
    connect(backend, &QObject::destroyed, this, [this] {
        m_dungeons->setBackend(nullptr);
        m_jobs->setBackend(nullptr);
    });
    connect(m_dungeons, &DungeonStatsModel::countChanged,
            this, &StatisticsController::rebuildDutyOptions);
    connect(DisplayTimeZone::notifier(), &DisplayTimeZone::changed, this, [this] {
        // A chosen zone travels by its id and is read at once. Following the computer, the
        // read names no zone and the Collector cuts it in the one it holds: it waits until the
        // other handlers of this same change - DisplayTimeZoneSync's SetDisplayTimeZone among
        // them - have sent theirs, which the Collector handles first (it reads in order).
        if (DisplayTimeZone::followsSystem())
            QMetaObject::invokeMethod(this, [this] { refreshTrendCalendar(); }, Qt::QueuedConnection);
        else
            refreshTrendCalendar();
    });
}

void StatisticsController::setSystemZoneIdSource(std::function<QByteArray()> source)
{
    m_systemZoneId = std::move(source);
}

QString StatisticsController::trendZoneKey() const
{
    // '|' is in no zone id, so following the computer never reads as a chosen zone.
    QString chosen = DisplayTimeZone::id();
    if (!chosen.isEmpty())
        return chosen;
    QString key(QLatin1Char('|'));
    if (m_systemZoneId)
        key.append(QString::fromUtf8(m_systemZoneId()));
    return key;
}

QJsonValue StatisticsController::trendTimeZoneValue() const
{
    if (m_trendZoneRefused)
        return {QJsonValue::Undefined};
    const QString chosen = DisplayTimeZone::id();
    return chosen.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(chosen);
}

bool StatisticsController::adoptTrendZoneRefusal(const BackendReply *reply, const QString &code,
                                                 const QString &message)
{
    // Callers ask only about a read that carried the field, so the resend that leaves it
    // out cannot loop. Released Collectors (1.10.0 to 1.10.1-beta.3) do not know the field;
    // the 2026-12-06 dev build refused a zone it could not resolve, null included, with
    // ipc.request.time_zone_unknown.
    const QString field = QStringLiteral("trend_time_zone");
    const bool refused = collector_text::refusesUnknownField(reply, code, message, field)
        || (code == QLatin1String("ERR_BAD_REQUEST") && reply
            && reply->errorRef().toMap().value(QStringLiteral("key")).toString()
                   == QLatin1String("ipc.request.time_zone_unknown"));
    if (refused)
        m_trendZoneRefused = true;
    return refused;
}

void StatisticsController::setDashboardLoadState(bool loaded, bool failed)
{
    if (loaded == m_dashboardLoaded && failed == m_dashboardLoadFailed)
        return;
    m_dashboardLoaded = loaded;
    m_dashboardLoadFailed = failed;
    Q_EMIT dashboardLoadStateChanged();
}

QStringList StatisticsController::failedAchievementRegions() const
{
    QStringList out;
    for (const QString &region : {QStringLiteral("CN"), QStringLiteral("TC"),
                                 QStringLiteral("GLOBAL"), QStringLiteral("UNKNOWN")}) {
        if (m_failedAchievementRegions.contains(region) && !m_loadedAchievementRegions.contains(region))
            out.append(region);
    }
    return out;
}

void StatisticsController::setAchievementReadFailed(const QString &region, bool failed, bool refused)
{
    if (region.isEmpty())
        return;
    if (failed && refused)
        m_refusedAchievementRegions.insert(region);
    else
        m_refusedAchievementRegions.remove(region);
    if (m_failedAchievementRegions.contains(region) == failed)
        return;
    if (failed)
        m_failedAchievementRegions.insert(region);
    else
        m_failedAchievementRegions.remove(region);
    // failedAchievementRegions() is announced with the figures it qualifies.
    Q_EMIT dashboardChanged();
}

void StatisticsController::sweepAchievementRegions(bool scopeReadOk, const QString &scopeRegion)
{
    QStringList wanted;
    if (!m_achievementRegionsSwept) {
        m_achievementRegionsSwept = true;
        wanted << m_baselineRegion;
        // A failed scope read brought none of its regions; the overview's cards and the
        // 成就 editor would wait for them for good (audit 2026-12-06, K1-1).
        if (!scopeReadOk)
            wanted << regionsOfScope(scopeRegion);
        if (m_allAchievementRegionsWanted) {
            wanted << QStringLiteral("CN") << QStringLiteral("TC")
                   << QStringLiteral("GLOBAL") << QStringLiteral("UNKNOWN");
        }
    }
    // A region whose own read failed is asked for again after an overview read only when that
    // read was put off, and a few times at most: a refusal would be refused after every read
    // for the rest of the connection (review RV-CPP L-1). 重试 asks for every failed region.
    const bool everyFailedRegion = std::exchange(m_reaskEveryFailedRegion, false);
    const QStringList failedRegions = failedAchievementRegions();
    for (const QString &region : failedRegions) {
        if (everyFailedRegion) {
            m_achievementReasks.remove(region);
        } else {
            if (m_refusedAchievementRegions.contains(region)
                || m_achievementReasks.value(region) >= kMaxAchievementReasks)
                continue;
            m_achievementReasks.insert(region, m_achievementReasks.value(region) + 1);
        }
        wanted << region;
    }
    wanted.removeDuplicates();
    for (const QString &region : std::as_const(wanted)) {
        if (!m_loadedAchievementRegions.contains(region))
            requestRegionalAchievement(region);
    }
}

void StatisticsController::refreshDashboard()
{
    requestDashboard({});
}

void StatisticsController::retryDashboard()
{
    if (!m_backend)
        return;
    m_reaskEveryFailedRegion = true;
    countDashboardRetry(+1);
    // Every path through the read calls this once, a stale or failed answer included.
    requestDashboard([this](bool) {
        m_reaskEveryFailedRegion = false;
        countDashboardRetry(-1);
    });
}

void StatisticsController::countDashboardRetry(int delta)
{
    const bool before = dashboardRetrying();
    m_dashboardRetries = qMax(0, m_dashboardRetries + delta);
    if (dashboardRetrying() != before)
        Q_EMIT dashboardLoadStateChanged();
}

void StatisticsController::requestDashboard(std::function<void(bool ok)> then)
{
    if (!m_backend)
        return;

    // Always day granularity here. The dashboard's two "近 N 天完成" cards are
    // defined on days, so they are read off this series no matter which
    // granularity the chart happens to be showing.
    const QJsonValue zone = trendTimeZoneValue();
    BackendReply *reply = m_backend->getDashboardStats(regionFilter(), QStringLiteral("day"), zone);
    reply->whenDone(this, [this, then = std::move(then), guard = QPointer<BackendReply>(reply),
                         zoneSent = !zone.isUndefined(), connection = m_connectionGeneration,
                         trendZone = m_trendZoneGeneration,
                         observation = m_achievementObservationGeneration,
                         serial = ++m_achievementReadSerial, scope = m_scopeGeneration, region = m_recordRegion](
                             bool ok, const QVariantMap &payload, const QString &code,
                             const QString &message) {
            // A failed read is not evidence that the numbers changed: wiping the
            // snapshot would blank every card and make the achievement progress
            // read as "baseline + 0". The previous answer is only a moment stale.
            if (scope != m_scopeGeneration || connection != m_connectionGeneration || trendZone != m_trendZoneGeneration
                || serial < m_lastAchievementReadSerial) {
                if (then) then(false);
                return;
            }
            // A baseline save went out after this read: its answer may predate the write. Asked
            // again rather than dropped - a save that fails reads nothing afterwards, and the
            // read is not otherwise repeated on this connection (review 2026-12-16, 4.2).
            if (observation != m_achievementObservationGeneration) {
                requestDashboard(then);
                return;
            }
            // A Collector that refuses the trend calendar would refuse every overview read
            // for that one optional field: asked once more without it, in UTC days, and
            // never again on this connection (audit 2026-12-06, G2-1 / I5-1).
            if (!ok && zoneSent && adoptTrendZoneRefusal(guard, code, message)) {
                requestDashboard(then);
                return;
            }
            if (ok) {
                m_dashboard = QJsonObject::fromVariantMap(payload);

                adoptAchievements(m_dashboard, region, serial);
                const auto achievement = m_achievements.value(region.isEmpty() ? QStringLiteral("CN") : region);
                for (const QString &key : {QStringLiteral("goal_count"), QStringLiteral("baseline_completed_count"),
                        QStringLiteral("achievement_progress"), QStringLiteral("remaining")})
                    if (achievement.contains(key)) m_dashboard.insert(key, achievement.value(key));
                const QJsonObject trend = m_dashboard.value(QStringLiteral("trend")).toObject();
                applyDayCounts(trend);
                if (m_trendMode == QLatin1String("day"))
                    applyTrendSeries(trend);

                rebuildDutyOptions();
                Q_EMIT dashboardChanged();
                Q_EMIT trendChanged();

                // After dashboardChanged, so a form that refills itself on the
                // flag already reads the new goal and baseline.
                if (connection == m_connectionGeneration && !m_achievementSettingsLoaded
                    && m_loadedAchievementRegions.contains(m_baselineRegion)) {
                    m_achievementSettingsLoaded = true;
                    Q_EMIT achievementSettingsLoadedChanged();
                }
                if (connection == m_connectionGeneration
                    && observation == m_achievementObservationGeneration
                    && serial > m_lastAchievementReadSerial) {
                    m_lastAchievementReadSerial = serial;
                    observeAchievement(QJsonObject::fromVariantMap(payload), serial);
                }
            }
            // A failed read keeps what was adopted before; the page says that the figures
            // could not be read instead of showing them as 0 (audit 2026-12-06, K1-1).
            setDashboardLoadState(ok || m_dashboardLoaded, !ok);
            // The scope read restores only the regions it covers. A region something on
            // screen still needs - the 成就 editor's, and every region once the import
            // dialog has asked for them all - is read once per connection after this first
            // read (review I3-2 / K1-3), whether or not it succeeded: the achievement reads
            // carry no trend calendar and may well be answered when this one was not.
            if (connection == m_connectionGeneration)
                sweepAchievementRegions(ok, region);
            // Projections may coordinate dependent workflows before completion.
            Q_EMIT dashboardRequestFinished(ok);

            // Runs after the numbers have been adopted, which is the whole
            // point: a terminal announcement must speak this run's progress -
            // or, when this read failed, must not claim one at all.
            if (then)
                then(ok);
        });
}

QJsonObject StatisticsController::regionFilter() const
{
    return m_recordRegion.isEmpty() ? QJsonObject()
        : QJsonObject{{QStringLiteral("region"), m_recordRegion}};
}

void StatisticsController::applyRegionFilter()
{
    const QVariantMap filter = regionFilter().toVariantMap();
    m_dungeons->setFilter(filter);
    m_jobs->setFilter(filter);
}

QVariantList StatisticsController::achievements() const
{
    QVariantList out;
    if (!m_recordRegion.isEmpty()) {
        if (m_loadedAchievementRegions.contains(m_recordRegion))
            out.append(m_achievements.value(m_recordRegion).toVariantMap());
        return out;
    }
    // Render known regional entries while a scope read is in flight, or after it failed:
    // the overview waits for CN, TC and GLOBAL, which every all-region answer carries
    // (SettingsRepository.GetAchievementRegions). Implicit zero defaults for import
    // validation do not add UNKNOWN to this view.
    QSet<QString> shown{QStringLiteral("CN"), QStringLiteral("TC"), QStringLiteral("GLOBAL")};
    const QJsonArray dashboardEntries = m_dashboard.value(QStringLiteral("achievements")).toArray();
    for (const auto &entry : dashboardEntries)
        shown.insert(entry.toObject().value(QStringLiteral("region")).toString());
    for (const QString &region : {QStringLiteral("CN"), QStringLiteral("TC"),
                                 QStringLiteral("GLOBAL"), QStringLiteral("UNKNOWN")}) {
        if (shown.contains(region) && m_loadedAchievementRegions.contains(region))
            out.append(m_achievements.value(region).toVariantMap());
    }
    return out;
}

QVariantList StatisticsController::allAchievements() const
{
    QVariantList out;
    for (const QString &region : {QStringLiteral("CN"), QStringLiteral("TC"),
                                 QStringLiteral("GLOBAL"), QStringLiteral("UNKNOWN")}) {
        if (m_loadedAchievementRegions.contains(region))
            out.append(m_achievements.value(region).toVariantMap());
    }
    return out;
}

QVariantMap StatisticsController::achievementForRegion(const QString &region) const
{
    return m_achievements.value(region).toVariantMap();
}

void StatisticsController::adoptAchievements(const QJsonObject &dashboard, const QString &region, quint64 serial)
{
    QJsonArray entries = dashboard.value(QStringLiteral("achievements")).toArray();
    // A Collector predating regional achievements only owns CN. Never label its
    // compatibility scalar as a TC achievement.
    if (!dashboard.contains(QStringLiteral("achievements"))
        && (region.isEmpty() || region == QLatin1String("CN"))) {
        QJsonObject legacy = dashboard;
        legacy.insert(QStringLiteral("region"), region.isEmpty() ? QStringLiteral("CN") : region);
        entries.append(legacy);
    }
    for (const auto &entry : std::as_const(entries)) {
        const auto row = entry.toObject();
        const QString key = row.value(QStringLiteral("region")).toString();
        if (!key.isEmpty() && serial >= m_acceptedRegionalSerial.value(key)) {
            m_acceptedRegionalSerial.insert(key, serial);
            m_achievements.insert(key, row);
            m_loadedAchievementRegions.insert(key);
            m_failedAchievementRegions.remove(key);
            m_refusedAchievementRegions.remove(key);
            m_achievementReasks.remove(key);
        }
    }
    adoptProfiles(dashboard, serial);
    const bool loaded = m_loadedAchievementRegions.contains(m_baselineRegion);
    if (loaded != m_achievementSettingsLoaded) {
        m_achievementSettingsLoaded = loaded;
        Q_EMIT achievementSettingsLoadedChanged();
    }
}

bool StatisticsController::isRecordRegion(const QString &region)
{
    return region.isEmpty() || region == QLatin1String("CN") || region == QLatin1String("TC")
        || region == QLatin1String("GLOBAL") || region == QLatin1String("UNKNOWN");
}

void StatisticsController::setRecordRegion(const QString &region)
{
    if (region == m_recordRegion || !isRecordRegion(region)) return;
    m_recordRegion = region;
    m_dashboard = {};
    m_trendBuckets.clear();
    m_trendSeriesGranularity.clear();
    m_trendCalendar.clear();
    m_completedLast7Days = 0;
    m_completedLast30Days = 0;
    Q_EMIT dashboardChanged();
    Q_EMIT trendChanged();
    // Another scope's figures were never read: not loaded, and nothing has failed yet.
    setDashboardLoadState(false, false);
    ++m_scopeGeneration;
    ++m_trendGeneration;
    // A scope change observes existing progress; it is never a completion.
    for (auto &observation : m_regionalObservations) observation.ready = false;
    applyRegionFilter();
    Q_EMIT recordRegionChanged();
    refreshDashboard();
    refreshTrend();
}

void StatisticsController::setBaselineRegion(const QString &region)
{
    if (region == m_baselineRegion || (region != QLatin1String("CN") && region != QLatin1String("TC")
        && region != QLatin1String("GLOBAL") && region != QLatin1String("UNKNOWN"))) return;
    m_baselineRegion = region;
    m_achievementSettingsLoaded = m_loadedAchievementRegions.contains(region);
    if (m_baselineProfileId != 0) {
        m_baselineProfileId = 0;
        Q_EMIT baselineProfileIdChanged();
    }
    Q_EMIT baselineRegionChanged();
    Q_EMIT dashboardChanged();
    Q_EMIT achievementSettingsLoadedChanged();
    if (m_achievementSettingsLoaded || !m_backend) return;
    requestRegionalAchievement(region);

}

void StatisticsController::requestRegionalAchievement(const QString &region, std::function<void(bool)> then)
{
    if (!m_backend) { if (then) then(false); return; }
    const QJsonObject filter = region.isEmpty() ? QJsonObject()
        : QJsonObject{{QStringLiteral("region"), region}};
    const quint64 serial = ++m_achievementReadSerial;
    // Being read again: not failed until this read says so.
    setAchievementReadFailed(region, false);
    BackendReply *reply = m_backend->getDashboardStats(filter, QStringLiteral("day"));
    reply->whenDone(this, [this, region, serial, connection = m_connectionGeneration,
                         write = m_achievementObservationGeneration, then = std::move(then),
                         guard = QPointer<BackendReply>(reply)](
                bool ok, const QVariantMap &payload, const QString &code, const QString &) {
            if (connection != m_connectionGeneration
                || (!region.isEmpty() && serial < m_acceptedRegionalSerial.value(region))) {
                if (then) then(false);
                return;
            }
            // A settings write went out after this read: its answer may predate the write. Asked
            // again rather than dropped, or no read would bring the region again on this
            // connection (review 2026-12-16, 4.2).
            if (write != m_achievementObservationGeneration) {
                requestRegionalAchievement(region, then);
                return;
            }
            // Its goal and baseline stay unknown: the cards and the 成就 editor say the read
            // failed instead of waiting for good. A read put off is asked for again by the next
            // overview reads; a refused one by 重试 only (sweepAchievementRegions).
            setAchievementReadFailed(region, !ok, !ok && !BackendReply::wasPutOff(guard, code));
            if (ok) {
                adoptAchievements(QJsonObject::fromVariantMap(payload), region, serial);
                const QString projection = m_recordRegion.isEmpty() ? QStringLiteral("CN") : m_recordRegion;
                if (!m_dashboard.isEmpty() && region == projection) {
                    const QJsonObject row = m_achievements.value(region);
                    for (const QString &key : {QStringLiteral("goal_count"), QStringLiteral("baseline_completed_count"),
                            QStringLiteral("achievement_progress"), QStringLiteral("remaining")})
                        if (row.contains(key)) m_dashboard.insert(key, row.value(key));
                }
                observeAchievement(QJsonObject::fromVariantMap(payload), serial);
                Q_EMIT dashboardChanged();
            }
            if (then) then(ok && (region.isEmpty() || m_loadedAchievementRegions.contains(region)));
        });
}

void StatisticsController::refreshAchievementRegions()
{
    // Asked for again after every reconnect, and after the first connection when
    // this read could not be sent yet (review I3-2).
    m_allAchievementRegionsWanted = true;
    requestRegionalAchievement(QString(), [this](bool ok) {
        if (!ok) return;
        // All-region arrays omit an unused GLOBAL/UNKNOWN region. Ask the owner
        // for its default entry rather than interpreting absence as baseline 0.
        for (const QString &region : {QStringLiteral("GLOBAL"), QStringLiteral("UNKNOWN")})
            if (!m_loadedAchievementRegions.contains(region)) requestRegionalAchievement(region);
    });
}

void StatisticsController::observeAchievement(const QJsonObject &dashboard, quint64 serial)
{
    QJsonArray entries = dashboard.value(QStringLiteral("achievements")).toArray();
    if (entries.isEmpty()) {
        QJsonObject legacy = dashboard;
        legacy.insert(QStringLiteral("region"), QStringLiteral("CN"));
        entries.append(legacy);
    }
    for (const auto &entry : std::as_const(entries)) {
        const QString region = entry.toObject().value(QStringLiteral("region")).toString();
        if (m_acceptedRegionalSerial.value(region) != serial) continue;
        const QJsonObject row = m_achievements.value(region, entry.toObject());
        const int goal = row.value(QStringLiteral("goal_count")).toInt(0);
        const int baseline = row.value(QStringLiteral("baseline_completed_count")).toInt(-1);
        const int progress = row.value(QStringLiteral("achievement_progress")).toInt(-1);
        if (region.isEmpty() || goal < 1 || baseline < 0 || progress < 0) continue;
        auto &observation = m_regionalObservations[region];
        // A region's entry follows its current character: after a switch the numbers are another
        // character's, and a higher lap of theirs was not just reached.
        const int profileId = row.value(QStringLiteral("profile_id")).toInt(0);
        const bool sameSettings = goal == observation.goal && baseline == observation.baseline
            && profileId == observation.profileId;
        const int lap = progress / goal;
        // Runs being moved onto a profile (BIND) are no lap just reached either.
        const bool settled = !baselineSaving() && m_runMovesInFlight == 0;
        const bool celebrate = observation.ready && sameSettings && settled
            && lap > observation.highestLap;
        observation.highestLap = sameSettings ? qMax(observation.highestLap, lap) : lap;
        observation.goal = goal;
        observation.baseline = baseline;
        observation.profileId = profileId;
        observation.ready = settled;
        if (celebrate) {
            Q_EMIT regionalAchievementMilestoneReached(region, lap);
            if (region == (m_recordRegion.isEmpty() ? QStringLiteral("CN") : m_recordRegion))
                Q_EMIT achievementMilestoneReached(lap);
        }
    }
    settleRunMoves();
}

void StatisticsController::refreshTrend()
{
    // Switching back to cached days must also invalidate an outstanding week
    // or month query; otherwise its late answer is shown under the day label.
    const quint64 generation = ++m_trendGeneration;
    if (!m_backend)
        return;

    // The day series arrives with the dashboard, so asking for it again would
    // be a second round trip for bytes already in hand.
    if (m_trendMode == QLatin1String("day")) {
        applyTrendSeries(m_dashboard.value(QStringLiteral("trend")).toObject());
        Q_EMIT trendChanged();
        return;
    }

    const QJsonValue zone = trendTimeZoneValue();
    BackendReply *reply = m_backend->getDashboardStats(regionFilter(), m_trendMode, zone);
    reply->whenDone(this, [this, generation, guard = QPointer<BackendReply>(reply), zoneSent = !zone.isUndefined()](
                              bool ok, const QVariantMap &payload, const QString &code, const QString &message) {
            if (generation != m_trendGeneration)
                return;
            // As the overview read: a refused calendar costs only the calendar.
            if (!ok && zoneSent && adoptTrendZoneRefusal(guard, code, message)) {
                refreshTrend();
                return;
            }
            // A failed refresh is not evidence that the series changed: a chart
            // already showing this granularity keeps it (review OI-1). Only a
            // series of another granularity is dropped, so its bars are never
            // drawn under this one's label.
            if (!ok && m_trendSeriesGranularity == m_trendMode)
                return;
            applyTrendSeries(ok ? QJsonObject::fromVariantMap(payload)
                                      .value(QStringLiteral("trend"))
                                      .toObject()
                                : QJsonObject());
            Q_EMIT trendChanged();
        });
}

void StatisticsController::setTrendMode(const QString &mode)
{
    if (mode == m_trendMode)
        return;
    m_trendMode = mode;
    refreshTrend();
}

void StatisticsController::setTrendWindowDays(int days)
{
    const int clamped = days <= 7 ? 7 : 30;
    if (clamped == m_trendWindowDays)
        return;
    m_trendWindowDays = clamped;
    // The buckets themselves are not re-requested: the window only decides how
    // many of the day buckets already in hand the chart draws.
    Q_EMIT trendChanged();
}

void StatisticsController::applyTrendSeries(const QJsonObject &trend)
{
    const QString granularity = trend.value(QStringLiteral("granularity")).toString();
    m_trendSeriesGranularity = granularity;
    const bool monthly = granularity == QLatin1String("month");
    const QString format = monthly ? QStringLiteral("yyyy-MM") : QStringLiteral("MM-dd");

    m_trendBuckets.clear();
    const QJsonArray buckets = trend.value(QStringLiteral("buckets")).toArray();
    // start_day comes with every bucket of a series cut by a named or the display zone; a
    // series without it is the UTC days of a Collector older than trend_time_zone.
    if (trend.value(QStringLiteral("time_zone_unresolved")).toBool())
        m_trendCalendar = QStringLiteral("unresolved");
    else if (!buckets.isEmpty() && !buckets.first().toObject().contains(QStringLiteral("start_day")))
        m_trendCalendar = QStringLiteral("utc");
    else
        m_trendCalendar = QString();
    for (const auto &value : buckets) {
        const QJsonObject entry = value.toObject();
        const QString startUtc = entry.value(QStringLiteral("start_utc")).toString();

        QVariantMap bucket;
        const QString startDay = entry.value(QStringLiteral("start_day")).toString();
        QDate day = QDate::fromString(startDay, Qt::ISODate);
        if (startDay.isEmpty()) {
            // Older Collectors cut days, weeks and months at midnight UTC: the bucket is that
            // UTC date, which west of UTC starts the evening before in the display zone
            // (review 2026-12-16, 4.2). trendCalendar() says the days are UTC days.
            day = parseUtcTimestamp(startUtc).toUTC().date();
        }
        bucket.insert(QStringLiteral("label"), day.toString(format));
        bucket.insert(QStringLiteral("count"),
                      entry.value(QStringLiteral("completed_count")).toInt());
        bucket.insert(QStringLiteral("start_utc"), startUtc);
        if (!startDay.isEmpty())
            bucket.insert(QStringLiteral("start_day"), startDay);
        m_trendBuckets.append(bucket);
    }
}

void StatisticsController::refreshTrendCalendar()
{
    // While following the computer the key carries the computer's zone, so a zone change of
    // Windows under a running app reads the trend again once DisplayTimeZoneSync has told
    // the Collector (applied) - the trend no longer stays on the zone of the start.
    const QString key = trendZoneKey();
    if (key == m_trendZoneKey)
        return;
    m_trendZoneKey = key;
    // Answers cut in the old calendar are dropped when they arrive. The figures and bars on
    // screen stay until the new calendar's answer replaces them: zeroing them first showed
    // 0 for 近 7 / 30 天 as data, for good when the read failed (audit 2026-12-06, I2-3).
    ++m_trendZoneGeneration;
    if (m_trendMode != QLatin1String("day"))
        refreshTrend();
    refreshDashboard();
}

void StatisticsController::applyDayCounts(const QJsonObject &trend)
{
    // Only a day series can answer "the last 7 days"; anything else is left
    // alone rather than approximated from wider buckets.
    if (trend.value(QStringLiteral("granularity")).toString() != QLatin1String("day"))
        return;

    const QJsonArray buckets = trend.value(QStringLiteral("buckets")).toArray();
    m_completedLast7Days = 0;
    m_completedLast30Days = 0;
    for (int i = 0; i < buckets.size(); ++i) {
        const int count =
            buckets.at(i).toObject().value(QStringLiteral("completed_count")).toInt();
        m_completedLast30Days += count;
        if (i >= buckets.size() - 7)
            m_completedLast7Days += count;
    }
}

void StatisticsController::rebuildDutyOptions()
{
    // Options come from the dungeon statistics model so the history filter can
    // offer the same content ids and labels the statistics pages aggregate by.
    // The rows are already joined with the bundled duty catalogue by the model,
    // so duty_level / duty_expansion are filled in even though the contract
    // cannot carry them.
    // A failed read emptied the model, but the duties did not go away: keep the
    // options, or the history page's 副本 chip loses its name (review S2-2).
    if (m_dungeons && !m_dungeons->loadError().isEmpty())
        return;
    const QVariantList rows = m_dungeons ? m_dungeons->topRows(0) : QVariantList();
    QVariantList options;
    options.reserve(rows.size());

    for (const QVariant &rowValue : rows) {
        const QVariantMap row = rowValue.toMap();
        const QVariant contentId = row.value(QStringLiteral("content_id"));
        if (!contentId.isValid() || contentId.isNull())
            continue;

        QVariantMap option;
        option.insert(QStringLiteral("content_id"), contentId);
        option.insert(QStringLiteral("region"), row.value(QStringLiteral("region")));
        option.insert(QStringLiteral("duty_name"), row.value(QStringLiteral("duty_name")));
        option.insert(QStringLiteral("duty_category"),
                      row.value(QStringLiteral("duty_category")));
        option.insert(QStringLiteral("duty_level"), row.value(QStringLiteral("duty_level")));
        option.insert(QStringLiteral("duty_expansion"),
                      row.value(QStringLiteral("duty_expansion")));
        options.append(option);
    }

    if (options == m_dutyOptions)
        return;
    m_dutyOptions = options;
    Q_EMIT optionsChanged();
}

QVariantList StatisticsController::trendBuckets() const
{
    // Only a day series can be windowed to "the last 7 days"; a week or month
    // series is shown whole rather than truncated to something the label would
    // then misdescribe.
    if (m_trendMode != QLatin1String("day") || m_trendWindowDays >= 30)
        return m_trendBuckets;
    if (m_trendBuckets.size() <= m_trendWindowDays)
        return m_trendBuckets;
    return m_trendBuckets.mid(m_trendBuckets.size() - m_trendWindowDays);
}

QVariantList StatisticsController::resultBuckets() const
{
    QVariantList out;
    const QJsonArray buckets = m_dashboard.value(QStringLiteral("result_breakdown"))
                                   .toObject()
                                   .value(QStringLiteral("buckets"))
                                   .toArray();
    for (const auto &value : buckets) {
        QVariantMap bucket = value.toObject().toVariantMap();
        const QString code = bucket.value(QStringLiteral("result")).toString();
        bucket.insert(QStringLiteral("label"), Formatters::resultLabel(code));
        bucket.insert(QStringLiteral("color_token"), Formatters::resultColorToken(code));
        out.append(bucket);
    }
    return out;
}

QVariantList StatisticsController::statCards() const
{
    const QJsonObject breakdown = m_dashboard.value(QStringLiteral("result_breakdown")).toObject();
    QHash<QString, int> counts;
    const QJsonArray resultBuckets = breakdown.value(QStringLiteral("buckets")).toArray();
    for (const auto &value : resultBuckets) {
        const QJsonObject bucket = value.toObject();
        counts.insert(bucket.value(QStringLiteral("result")).toString(),
                      bucket.value(QStringLiteral("count")).toInt());
    }

    const QVariant completionRate =
        m_dashboard.value(QStringLiteral("completion_rate")).toVariant();
    const QVariant leaveRate = m_dashboard.value(QStringLiteral("leave_rate")).toVariant();
    const QVariant avgDuration =
        m_dashboard.value(QStringLiteral("avg_duration_ms")).toVariant();
    // Before the first answer for this scope, or after reads that all failed, nothing here
    // is known: every figure is a dash, never a 0 the Collector did not say (audit 2026-12-06,
    // K1-1).
    const bool breakdownKnown = breakdown.contains(QStringLiteral("buckets"));
    QVariantList cards{
        // Counts only what this software recorded; the 已有基数 typed in by hand is not in it,
        // so the card must not read as a lifetime total.
        statCard(tr("尝试次数"), countOrDash(m_dashboard, QStringLiteral("attempt_count"))),
        statCard(tr("完成次数"), countOrDash(m_dashboard, QStringLiteral("completed_count"))),
        statCard(tr("通关率"), Formatters::percent(completionRate)),
        statCard(tr("退出率"), Formatters::percent(leaveRate)),
        statCard(tr("平均耗时"), Formatters::duration(avgDuration)),
        statCard(tr("近 30 天完成"), m_dashboard.value(QStringLiteral("trend")).isObject()
                                         ? QString::number(m_completedLast30Days) : Formatters::dash()),
        statCard(tr("断线 / 中断"),
                 breakdownKnown ? QStringLiteral("%1 / %2")
                                      .arg(counts.value(QStringLiteral("DISCONNECTED")))
                                      .arg(counts.value(QStringLiteral("INTERRUPTED")))
                                : Formatters::dash()),
    };
    // 中途加入: the count, then its share among the attempts whose entry the software saw
    // (docs/statistics-definitions.md 12.2). Shown only once there is one, like 未知结果, so a
    // player without any keeps the eight-card layout. An older Collector sends no count.
    const int joined = m_dashboard.value(QStringLiteral("joined_in_progress_count")).toInt();
    if (joined != 0) {
        const QJsonValue rate = m_dashboard.value(QStringLiteral("joined_in_progress_rate"));
        cards.append(statCard(tr("中途加入"),
                              rate.isDouble()
                                  ? QStringLiteral("%1 · %2").arg(joined).arg(Formatters::percent(rate.toVariant()))
                                  : QString::number(joined)));
    }
    const int unknown = counts.value(QStringLiteral("UNKNOWN"));
    if (unknown != 0)
        cards.append(statCard(tr("未知结果"), QString::number(unknown)));
    return cards;
}

int StatisticsController::goalCount() const
{
    if (m_baselineProfileId != 0)
        return characterProfile(m_baselineProfileId).value(QStringLiteral("goal_count"), 2000).toInt();
    return m_achievements.value(m_baselineRegion).value(QStringLiteral("goal_count")).toInt(2000);
}

int StatisticsController::baselineCount() const
{
    if (m_baselineProfileId != 0)
        return characterProfile(m_baselineProfileId).value(QStringLiteral("baseline_completed_count"), 0).toInt();
    return m_achievements.value(m_baselineRegion).value(QStringLiteral("baseline_completed_count")).toInt(0);
}

int StatisticsController::achievementProgress() const
{
    // The Collector's figure: baseline plus the COMPLETED runs that count
    // towards the goal. baseline + completed_count would also count a run the
    // user took off the goal (review OK-1). Before the first answer there is
    // only the baseline, which is 0 then as well.
    const QJsonValue progress = m_dashboard.value(QStringLiteral("achievement_progress"));
    return progress.isDouble() ? progress.toInt() : baselineCount();
}

int StatisticsController::remainingCount() const
{
    const QJsonValue remaining = m_dashboard.value(QStringLiteral("remaining"));
    return remaining.isDouble() ? remaining.toInt() : qMax(0, goalCount() - achievementProgress());
}

int StatisticsController::pendingReviewCount() const
{
    return m_dashboard.value(QStringLiteral("unfinished_pending_review")).toInt(0);
}

void StatisticsController::forgetAchievementSettings()
{
    ++m_connectionGeneration;
    if (m_profilesSerial != 0 && !m_characterProfilesStale) {
        m_characterProfilesStale = true;
        Q_EMIT characterProfilesChanged();
    }
    // Identity ids are local to a database. GetStatus on the next connection
    // must not make an offer left over from this connection actionable.
    applyIdentities({}, ++m_achievementReadSerial);
    m_loadedAchievementRegions.clear();
    m_achievementRegionsSwept = false;
    m_failedAchievementRegions.clear();
    m_refusedAchievementRegions.clear();
    m_achievementReasks.clear();
    // The next connection may be another Collector: the trend calendar is offered again.
    m_trendZoneRefused = false;
    Q_EMIT dashboardChanged();
    for (auto &observation : m_regionalObservations) observation.ready = false;
    if (!m_achievementSettingsLoaded)
        return;
    m_achievementSettingsLoaded = false;
    Q_EMIT achievementSettingsLoadedChanged();
}

void StatisticsController::updateAchievementBaseline(int goal, int baseline, const QString &reason)
{
    if (!m_backend)
        return;
    if (!m_achievementSettingsLoaded) {
        // The form was filled from defaults, not from what is stored: a goal-only
        // save would send baseline 0, a real change, and wipe the stored baseline
        // (audit 2026-10-03, CS7-D3). The pages do not offer 保存 in this state.
        const QString message = tr("还没读到你保存的目标和起始次数，请稍后再保存。");
        Q_EMIT baselineFailed(QStringLiteral("ERR_INTERNAL"), message);
        Q_EMIT mutationFailed(QStringLiteral("ERR_INTERNAL"), message);
        Q_EMIT toastRequested(message);
        return;
    }
    // Pin the displayed owner before any signal can switch the selection.
    // Only an empty region or a legacy Collector needs the implicit target.
    const QString region = m_baselineRegion;
    const int profile = m_baselineProfileId != 0 ? m_baselineProfileId
        : m_achievements.value(region).value(QStringLiteral("profile_id")).toInt();
    // Old reads cannot prime a milestone observation after a settings write.
    ++m_achievementObservationGeneration;
    m_regionalObservations[m_baselineRegion].ready = false;
    // Counted before the request: a pipe that is down answers inside the call.
    if (m_baselineSavesInFlight++ == 0)
        Q_EMIT baselineSavingChanged();
    m_backend->updateAchievementBaseline(goal, baseline, reason, {}, region, profile)
        ->whenDone(this, [this, region, profile, connection = m_connectionGeneration](
                                bool ok, const QVariantMap &payload, const QString &code,
                                const QString &message) {
            m_regionalObservations[region].ready = false;
            if (ok && connection == m_connectionGeneration) {
                // A reopened guide may already have one edited field. Block a second
                // write until both stored values are read after this acknowledgement.
                // Reads issued while the save was outstanding may still carry the old pair.
                ++m_achievementObservationGeneration;
                m_loadedAchievementRegions.remove(region);
                if (region == m_baselineRegion && m_achievementSettingsLoaded) {
                    m_achievementSettingsLoaded = false;
                    Q_EMIT achievementSettingsLoadedChanged();
                }
            }
            // Release the in-flight guard before delivering the outcome.
            if (--m_baselineSavesInFlight == 0)
                Q_EMIT baselineSavingChanged();
            if (!ok) {
                // Baseline refusals need to stay next to the field, so the
                // settings card gets its own signal rather than only a toast.
                Q_EMIT baselineFailed(code, message);
                Q_EMIT mutationFailed(code, message);
                Q_EMIT toastRequested(message.isEmpty() ? code : message);
                return;
            }
            const int savedBaseline =
                payload.value(QStringLiteral("baseline_completed_count")).toInt();
            const int savedGoal = payload.value(QStringLiteral("goal_count")).toInt();
            Q_EMIT baselineSaved(savedGoal, savedBaseline);
            // The reply carries no achievement_progress (contracts/ipc-v1.schema.json);
            // the figure comes from the read that follows, and when that read
            // fails the toast names none rather than a wrong one (CS7-D1). The
            // Collector also publishes stats_invalidated for this change, but the
            // read here keeps the page correct even without the event.
            requestRegionalAchievement(region, [this, region, profile, savedBaseline, savedGoal](bool reread) {
                // The reply's profiles carry the named profile's own progress.
                const QVariant progress = profile != 0
                    ? characterProfile(profile).value(QStringLiteral("achievement_progress"))
                    : m_achievements.value(region).value(QStringLiteral("achievement_progress")).toVariant();
                if (reread && progress.isValid()) {
                    Q_EMIT toastRequested(tr("起始次数已设为 %1 · 目标 %2 · 总进度 %3")
                        .arg(savedBaseline).arg(savedGoal)
                        .arg(progress.toInt()));
                } else {
                    Q_EMIT toastRequested(tr("起始次数已设为 %1 · 目标 %2 · 已保存")
                        .arg(savedBaseline).arg(savedGoal));
                }
                refreshDashboard();
            });
            refreshTrend();
        });
}

} // namespace mr
