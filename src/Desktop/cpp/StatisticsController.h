#pragma once

#include <functional>
#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>
#include <QHash>
#include <QSet>
#include <QObject>
#include <QPointer>
#include <QVariantList>
#include <QVariantMap>
#include "StatsModels.h"

namespace mr {
class IBackend;
class BackendReply;

/// Owns the dashboard/trend snapshots, statistics models and baseline request handling.
/// The backend and its reply objects are borrowed; this QObject supplies the callback
/// context, while QPointer and backend-destruction handlers guard the borrowed backend.
class StatisticsController : public QObject
{
    Q_OBJECT
public:
    explicit StatisticsController(IBackend *backend, QObject *parent = nullptr, const QString &recordRegion = {});
    QJsonObject dashboardSnapshot() const { return m_dashboard; }
    QVariantMap dashboard() const { return m_dashboard.toVariantMap(); }
    QVariantList achievements() const;
    QVariantList allAchievements() const;
    QVariantMap achievementForRegion(const QString &region) const;
    QString recordRegion() const { return m_recordRegion; }
    static bool isRecordRegion(const QString &region);
    void setRecordRegion(const QString &region);
    QString baselineRegion() const { return m_baselineRegion; }
    void setBaselineRegion(const QString &region);
    DungeonStatsModel *dungeons() const { return m_dungeons; }
    JobStatsModel *jobs() const { return m_jobs; }
    QVariantList dutyOptions() const { return m_dutyOptions; }
    QString trendMode() const { return m_trendMode; }
    int trendWindowDays() const { return m_trendWindowDays; }
    int completedLast7Days() const { return m_completedLast7Days; }
    int completedLast30Days() const { return m_completedLast30Days; }
    /// True once a read of the overview's scope (GetDashboardStats of recordRegion()) has been
    /// adopted; false before and after a scope change until its first answer. Figures that have
    /// not been read render as a dash, never as 0.
    bool dashboardLoaded() const { return m_dashboardLoaded; }
    /// True while the newest scope read failed or was refused. Whatever was adopted before
    /// stays: a failed refresh is no evidence that the numbers changed (audit 2026-12-06, K1-1).
    bool dashboardLoadFailed() const { return m_dashboardLoadFailed; }
    /// The regions whose last achievement read failed and that are still not loaded: their goal
    /// and baseline are unknown and nothing is reading them. An overview read asks again for a
    /// read that was put off (BackendReply::wasPutOff), at most kMaxAchievementReasks times per
    /// region and connection; a refused one is asked again only by retryDashboard().
    QStringList failedAchievementRegions() const;
    /// True while a read the player asked for with 重试 (retryDashboard()) is unanswered: the
    /// 重试 buttons turn until it is in, so a retry that failed again is told from a click that
    /// did nothing (review RV-QML-5). Announced with dashboardLoadStateChanged.
    bool dashboardRetrying() const { return m_dashboardRetries > 0; }
    /// How the trend on screen is cut: "" by the 显示时区; "unresolved" when the Collector
    /// did not know the zone named and cut it in its own display zone
    /// (TrendSeries.time_zone_unresolved); "utc" for the UTC days of a Collector older than
    /// trend_time_zone.
    QString trendCalendar() const { return m_trendCalendar; }
    /// Test seam: where the computer's zone id is read while 显示时区 follows it
    /// (QTimeZone::systemTimeZoneId unless set).
    void setSystemZoneIdSource(std::function<QByteArray()> source);

    void refreshDashboard();
    /// 重试: reads the overview again and, after it, every region whose own read failed,
    /// refused ones and those past their automatic re-asks included. dashboardRetrying() holds
    /// until the overview read is answered; the region reads then show as being read.
    void retryDashboard();
    void requestDashboard(std::function<void(bool ok)> then);
    /// Reads lifetime progress without replacing the listing scope or its trend.
    void requestRegionalAchievement(const QString &region, std::function<void(bool ok)> then = {});
    void refreshAchievementRegions();
    void refreshTrend();
    /// Reads the trend again when the calendar it is cut in has changed: another 显示时区, or
    /// while following the computer, another computer zone. Called on DisplayTimeZone::changed
    /// and when the Collector has acknowledged a zone (DisplayTimeZoneSync::applied). The figures
    /// on screen stay until the new calendar's answer replaces them (audit 2026-12-06, I2-3).
    void refreshTrendCalendar();
    void setTrendMode(const QString &mode);
    void setTrendWindowDays(int days);
    QVariantList trendBuckets() const;
    QVariantList resultBuckets() const;
    QVariantList statCards() const;
    int goalCount() const;
    int baselineCount() const;
    /// DashboardStats.achievement_progress / remaining as the Collector reported them.
    int achievementProgress() const;
    int remainingCount() const;
    int pendingReviewCount() const;
    /// True once a dashboard answer has been read on the current connection. Until then
    /// goalCount() / baselineCount() are defaults or a dropped connection's answer, and a
    /// save of them would overwrite what the Collector stores (audit 2026-10-03, CS7-D3).
    bool achievementSettingsLoaded() const { return m_achievementSettingsLoaded; }
    /// The connection dropped: what is stored is unknown again until the next read.
    void forgetAchievementSettings();
    /// Refused without a request until achievementSettingsLoaded().
    void updateAchievementBaseline(int goal, int baseline, const QString &reason);
    /// True while an UpdateAchievementBaseline is unanswered, whoever sent it.
    bool baselineSaving() const { return m_baselineSavesInFlight > 0; }
    /// True while a request that moves runs onto a profile (BIND, 改角色, 更正原始区服, 单条区服更正) is
    /// unanswered, and after its answer until the next achievement read has been adopted:
    /// a rise in progress meanwhile is runs being filed, not completions (audit 2026-11-20, L3-8).
    bool runMovesSettling() const { return m_runMovesInFlight > 0 || m_runMoveReadOwed; }
    /// A refused or failed batch changed nothing and is followed by no read: only an answer
    /// that \a mayHaveApplied owes one (re-review 2026-11-20, R3-1).
    void setHistoryRegionMovePending(bool pending, bool mayHaveApplied);

    // -- 角色档案 (StatisticsControllerProfiles.cpp) --------------------------
    /// $defs/DashboardStats.profiles of the newest answer, or of the newest profile
    /// change's reply: every profile of every region, unaffected by any filter.
    QVariantList characterProfiles() const { return m_profiles.toVariantList(); }
    /// A cached list from an earlier connection can label an existing filter,
    /// but cannot identify the destination of a new assignment.
    bool characterProfilesStale() const { return m_characterProfilesStale; }
    QVariantList characterProfilesForRegion(const QString &region) const;
    /// The profile with \a profileId; empty when it is not known.
    QVariantMap characterProfile(int profileId) const;
    /// True when \a region holds two or more profiles or runs assigned to none; for an
    /// empty \a region, when any region does. The one switch that keeps a player with a
    /// single character on the interface they had before profiles existed.
    bool characterFeaturesVisible(const QString &region) const;
    /// The numbers a finished \a run's progress is spoken and shown with: its own
    /// profile's; for a run without profile_id (an older Collector) its region's entry;
    /// empty for a run assigned to no profile (profile_id null) or a profile not known.
    QVariantMap achievementForRun(const QJsonObject &run) const;
    /// True when \a run says it belongs to no character profile (profile_id: null).
    static bool runIsUnassigned(const QJsonObject &run);
    /// 0: goalCount() / baselineCount() / updateAchievementBaseline() address the current
    /// profile of baselineRegion(). Otherwise the profile they address; refused (left as
    /// it is) for a profile that is not known or not of baselineRegion(). Back to 0 when
    /// the region changes or the profile disappears.
    int baselineProfileId() const { return m_baselineProfileId; }
    void setBaselineProfileId(int profileId);
    bool characterProfileSaving() const { return m_profileSavesInFlight > 0; }
    /// \a identityId above 0 binds that identity to the new profile in the same request.
    void createCharacterProfile(const QString &region, const QString &displayName, int goalCount,
                                int baselineCount, bool makeCurrent, int identityId = 0);
    void renameCharacterProfile(int profileId, const QString &displayName);
    void selectCharacterProfile(int profileId);
    void deleteCharacterProfile(int profileId);

    // -- 自动识别角色 (StatisticsControllerIdentities.cpp) ----------------------
    /// $defs/DashboardStats.identities of the newest answer, or of the newest
    /// ResolveCharacterIdentity reply: every identity bound to no profile, as received.
    QVariantList characterIdentities() const { return m_identities.toVariantList(); }
    /// The PENDING identities of \a region in the Collector's order; "" for every region.
    QVariantList pendingCharacterIdentities(const QString &region) const;
    /// How many identities of \a region are IGNORED; "" for every region.
    int ignoredCharacterIdentityCount(const QString &region) const;
    /// RegionalAchievement.identification of \a region; "" when the Collector sent none.
    QString characterIdentification(const QString &region) const;
    /// True when \a region ("" = any region) has an identity in characterIdentities() that is
    /// bound to no profile (PENDING or IGNORED); a BOUND one awaiting its name does not count.
    bool hasCharacterIdentities(const QString &region) const;
    void bindCharacterIdentity(int identityId, int profileId, const QString &displayName = {});
    void ignoreCharacterIdentity(int identityId);
    /// ASK_AGAIN for every IGNORED identity of \a region, one request after the other; one
    /// characterProfileSaved(0, "ask_again") at the end, or characterProfileFailed at the
    /// first refusal (the rest are not sent).
    void askAgainAboutCharacterIdentities(const QString &region);
    void forgetCharacterIdentities(int profileId);

Q_SIGNALS:
    void dashboardChanged();
    /// A newly observed whole-goal milestone; first reads/settings/reconnects
    /// only prime the observation. UI consumers may discard it while hidden.
    void achievementMilestoneReached(int completedLaps);
    void regionalAchievementMilestoneReached(const QString &region, int completedLaps);
    void recordRegionChanged();
    void baselineRegionChanged();
    void trendChanged();
    void optionsChanged();
    void achievementSettingsLoadedChanged();
    /// Emitted after adoption/notifications, before the request callback.
    void dashboardRequestFinished(bool ok);
    /// dashboardLoaded(), dashboardLoadFailed() or dashboardRetrying() changed.
    void dashboardLoadStateChanged();
    void baselineSavingChanged();
    void runMovesSettlingChanged();
    /// UpdateAchievementBaseline was accepted; \a goal and \a baseline are what the
    /// Collector stored. Emitted before the dashboard is read again.
    void baselineSaved(int goal, int baseline);
    void baselineFailed(const QString &code, const QString &message);
    void mutationFailed(const QString &code, const QString &message);
    void toastRequested(const QString &message);
    void characterProfilesChanged();
    void baselineProfileIdChanged();
    void characterProfileSavingChanged();
    void characterIdentitiesChanged();
    /// A profile change was accepted; \a action is "create", "rename", "select", "delete",
    /// "bind", "register", "ignore", "ask_again" or "forget". characterProfiles() (and, for a
    /// ResolveCharacterIdentity, characterIdentities()) already hold the reply's lists.
    void characterProfileSaved(int profileId, const QString &action);
    /// A profile change was refused or went unanswered; \a message is the Collector's
    /// sentence in the interface language (collector_text::replyErrorText).
    void characterProfileFailed(const QString &action, const QString &code, const QString &message);

private:
    /// Adopts \a dashboard's profiles unless a newer list (by \a serial) is held.
    void adoptProfiles(const QJsonObject &dashboard, quint64 serial);
    void applyProfiles(const QJsonArray &profiles, quint64 serial);
    void projectCurrentProfiles();
    /// Watches one profile request through to characterProfileSaved / characterProfileFailed.
    /// With \a then, an accepted answer calls it instead of emitting characterProfileSaved,
    /// before characterProfileSaving drops, so a chain of requests reads as one save.
    /// \a movesRuns: the request files runs under a profile (BIND, create with an identity);
    /// while one is unanswered no lap is celebrated, and after it the next read only primes.
    /// \a boundIdentityId: on success that identity leaves characterIdentities() at once
    /// (a CharacterProfileResult carries no identities).
    void watchProfileRequest(const QString &action, BackendReply *reply,
                             std::function<void()> then = {}, bool movesRuns = false,
                             int boundIdentityId = 0);
    /// Drops \a identityId from characterIdentities(); true when it was there.
    bool dropIdentity(int identityId);
    /// Adopts \a dashboard's identities unless a newer list (by \a serial) is held.
    void adoptIdentities(const QJsonObject &dashboard, quint64 serial);
    void applyIdentities(const QJsonArray &identities, quint64 serial);
    /// A request is about to move runs onto a profile of \a region: the next read of the
    /// region's progress primes the milestone observation instead of celebrating a lap.
    void suspendMilestone(const QString &region);
    /// A run move was sent (+1) or answered (-1; \a answered: the next read is owed), with
    /// runMovesSettlingChanged when runMovesSettling() flips.
    void countRunMove(int delta, bool answered);
    /// Called after an achievement read was adopted: once its change notifications are
    /// through, a read owed to an answered move has arrived and runMovesSettling() drops.
    void settleRunMoves();
    /// Sends ASK_AGAIN for the first of \a identityIds and the rest after it is accepted.
    void askAgainInTurn(QList<int> identityIds);
    void observeAchievement(const QJsonObject &dashboard, quint64 serial);
    void adoptAchievements(const QJsonObject &dashboard, const QString &region, quint64 serial);
    /// The calendar key m_trendZoneKey holds: the chosen 显示时区 id, or '|' and the
    /// computer's zone id while following it.
    QString trendZoneKey() const;
    /// StatsRequest.trend_time_zone for the next scope or trend read: the chosen id; null
    /// while following the computer, so the Collector cuts the trend in the display zone it
    /// holds and never has to resolve an IANA id (audit 2026-12-06, G2-1 / D1a-3); left out
    /// once this connection's Collector refused the field.
    QJsonValue trendTimeZoneValue() const;
    /// True when \a reply, a read that carried trend_time_zone, was refused for that field
    /// (an older Collector's unknown field, or the zone refusal of a build between); the
    /// refusal is then remembered for the connection.
    bool adoptTrendZoneRefusal(const BackendReply *reply, const QString &code, const QString &message);
    void setDashboardLoadState(bool loaded, bool failed);
    /// After every scope read: asks for the achievement regions still unknown. On the first
    /// read of a connection the 成就 editor's region and, when the read failed, every region
    /// it would have brought; afterwards, the regions whose own read was put off, each at most
    /// kMaxAchievementReasks times, and after a retryDashboard() every failed region.
    void sweepAchievementRegions(bool scopeReadOk, const QString &scopeRegion);
    /// Records whether \a region's achievement read failed (failedAchievementRegions()), and
    /// whether that failure was a refusal (\a refused) rather than a read put off.
    void setAchievementReadFailed(const QString &region, bool failed, bool refused = false);
    void countDashboardRetry(int delta);
    QJsonObject regionFilter() const;
    void applyRegionFilter();
    void applyTrendSeries(const QJsonObject &trend);
    void applyDayCounts(const QJsonObject &trend);
    void rebuildDutyOptions();
    QPointer<IBackend> m_backend;
    DungeonStatsModel *m_dungeons;
    JobStatsModel *m_jobs;
    QJsonObject m_dashboard;
    QString m_recordRegion;
    QString m_baselineRegion = QStringLiteral("CN");
    QHash<QString, QJsonObject> m_achievements;
    QSet<QString> m_loadedAchievementRegions;
    struct AchievementObservation {
        bool ready = false;
        int goal = 0;
        int baseline = 0;
        int highestLap = 0;
        /// The character profile the region's entry belonged to; 0 from an older Collector.
        int profileId = 0;
    };
    QHash<QString, AchievementObservation> m_regionalObservations;
    QHash<QString, quint64> m_acceptedRegionalSerial;
    quint64 m_scopeGeneration = 0;
    QVariantList m_trendBuckets;
    /// Granularity of m_trendBuckets as the Collector named it; empty when none.
    QString m_trendSeriesGranularity;
    QVariantList m_dutyOptions;
    QString m_trendMode = QStringLiteral("day");
    /// trendZoneKey() of the calendar the trend was last asked in.
    QString m_trendZoneKey;
    std::function<QByteArray()> m_systemZoneId;
    /// This connection's Collector refused trend_time_zone: reads leave it out (UTC days).
    bool m_trendZoneRefused = false;
    QString m_trendCalendar;
    bool m_dashboardLoaded = false;
    bool m_dashboardLoadFailed = false;
    QSet<QString> m_failedAchievementRegions;
    /// The failed regions whose last read was refused, not put off: no overview read asks
    /// for them again on its own (review RV-CPP L-1).
    QSet<QString> m_refusedAchievementRegions;
    /// Overview reads that asked again for a region's put-off read on this connection.
    QHash<QString, int> m_achievementReasks;
    static constexpr int kMaxAchievementReasks = 3;
    /// retryDashboard() reads unanswered (dashboardRetrying()).
    int m_dashboardRetries = 0;
    /// Set by retryDashboard(): the next sweep asks for every failed region.
    bool m_reaskEveryFailedRegion = false;
    quint64 m_trendGeneration = 0;
    quint64 m_trendZoneGeneration = 0;
    /// Bumped by forgetAchievementSettings(): a read asked before the drop does not
    /// count as this connection's.
    quint64 m_connectionGeneration = 0;
    quint64 m_achievementObservationGeneration = 0;
    quint64 m_achievementReadSerial = 0;
    quint64 m_lastAchievementReadSerial = 0;
    bool m_achievementSettingsLoaded = false;
    /// Set once the regions the first dashboard read of this connection left
    /// out have been asked for; cleared on disconnect (review I3-2 / K1-3).
    bool m_achievementRegionsSwept = false;
    /// Set by refreshAchievementRegions(): every region's settings are wanted,
    /// GLOBAL and UNKNOWN included, on this connection and the following ones.
    bool m_allAchievementRegionsWanted = false;
    int m_baselineSavesInFlight = 0;
    QJsonArray m_profiles;
    /// The read serial m_profiles came with; an older answer never replaces it.
    quint64 m_profilesSerial = 0;
    bool m_characterProfilesStale = false;
    int m_baselineProfileId = 0;
    int m_profileSavesInFlight = 0;
    /// Unanswered requests that move runs onto a profile (watchProfileRequest movesRuns).
    int m_runMovesInFlight = 0;
    /// A move was answered and the read after it has not been adopted yet.
    bool m_runMoveReadOwed = false;
    /// Bumped by every answered move, so a settle queued for an earlier read keeps a newer debt.
    quint64 m_runMoveAnswers = 0;
    QJsonArray m_identities;
    /// The read serial m_identities came with; an older answer never replaces it.
    quint64 m_identitiesSerial = 0;
    int m_completedLast7Days = 0;
    int m_completedLast30Days = 0;
    int m_trendWindowDays = 30;
};

} // namespace mr
