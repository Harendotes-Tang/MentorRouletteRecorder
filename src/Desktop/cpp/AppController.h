#pragma once

// ---------------------------------------------------------------------------
// The single object QML talks to.
//
// Borrows the backend and owns the history/statistics workflows, exposing their
// models and derived values as projections. Pages stay declarative: they read
// properties and call slots, never assembling an IPC payload themselves.
//
// Capture validation (CaptureValidationController) and export / backup
// (ExportController) are implemented elsewhere; their projections stay here
// because that is the surface QML binds to.
// ---------------------------------------------------------------------------

#include <QCoreApplication>
#include <functional>

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include "BuildFlavour.h"
#include "CaptureValidationController.h"
#include "AutomaticRecordingController.h"
#include "GameSelectionController.h"
#include "CalibrationController.h"
#include "CandidateReviewController.h"
#include "RunListModel.h"
#include "StatsModels.h"
#include "HistoryController.h"
#include "LiveText.h"
#include "SpeechController.h"
#include "StatisticsController.h"
#include "StatisticsOverlayController.h"
#include "DutyCommunityController.h"
#include "MentorPoolController.h"
#include "HistoryColumnsController.h"
#include "RecoveryController.h"
#include "TtsService.h"
#include "UpdateController.h"

namespace mr {

class AppSettings;
class CollectorProcess;
class ExportController;
class IBackend;
class NoteImageStore;
class RunCompletionCoordinator;
class DailyBackupScheduler;
class HistoryImageCleanupController;
class DisplayTimeZoneSync;
class TtsService;

// `final`: the constructor calls refreshAll(), which reaches the virtual Host slot
// refreshStatus(); sealing guarantees that call can never dispatch to an override.
class AppController final : public QObject, public CaptureValidationController::Host
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("App is registered as a singleton instance by main()")

    // -- navigation and appearance -----------------------------------------
    Q_PROPERTY(int currentPage READ currentPage WRITE navigate NOTIFY currentPageChanged)
    Q_PROPERTY(QString themeMode READ themeMode WRITE setThemeMode NOTIFY themeChanged)
    Q_PROPERTY(bool dark READ isDark NOTIFY themeChanged)
    // Validation captures, research whitelist, adapter table and raw pipeline
    // counters on the capture page. Off for players; the mock harness turns it on.
    Q_PROPERTY(bool maintainerToolsVisible READ maintainerToolsVisible NOTIFY maintainerToolsChanged)
    Q_PROPERTY(mr::AutomaticRecordingController *recording READ recording CONSTANT)
    Q_PROPERTY(mr::GameSelectionController *gameSelection READ gameSelection CONSTANT)
    Q_PROPERTY(int uiScale READ uiScale WRITE setUiScale NOTIFY uiScaleChanged)

    // -- backend ------------------------------------------------------------
    Q_PROPERTY(QString backendName READ backendName NOTIFY backendChanged)
    Q_PROPERTY(bool backendConnected READ backendConnected NOTIFY backendChanged)
    Q_PROPERTY(QString backendDetail READ backendDetail NOTIFY backendChanged)
    Q_PROPERTY(bool usingMockData READ usingMockData NOTIFY backendChanged)
    Q_PROPERTY(QString collectorStatusText READ collectorStatusText NOTIFY backendChanged)
    /// missing / idle / starting / running / reused / exited / stopped, or
    /// "mock" when the deterministic backend is in use.
    Q_PROPERTY(QString collectorState READ collectorState NOTIFY backendChanged)

    // -- live state ---------------------------------------------------------
    Q_PROPERTY(QVariantMap collectorStatus READ collectorStatus NOTIFY statusChanged)
    Q_PROPERTY(QVariantMap captureStatus READ captureStatus NOTIFY statusChanged)
    Q_PROPERTY(bool capturing READ capturing NOTIFY statusChanged)
    Q_PROPERTY(QVariantMap validationStatus READ validationStatus NOTIFY validationChanged)
    Q_PROPERTY(bool validationStatusLoaded READ validationStatusLoaded NOTIFY validationChanged)
    Q_PROPERTY(bool validationAvailable READ validationAvailable NOTIFY validationChanged)
    Q_PROPERTY(QString validationState READ validationState NOTIFY validationChanged)
    Q_PROPERTY(bool validationActive READ validationActive NOTIFY validationChanged)
    Q_PROPERTY(bool validationRecording READ validationRecording NOTIFY validationChanged)
    Q_PROPERTY(bool validationSaved READ validationSaved NOTIFY validationChanged)
    Q_PROPERTY(QString validationNotice READ validationNotice NOTIFY validationChanged)
    Q_PROPERTY(QString validationError READ validationError NOTIFY validationChanged)
    Q_PROPERTY(QString validationFeedback READ validationFeedback NOTIFY validationChanged)
    Q_PROPERTY(bool captureCommandBusy READ captureCommandBusy NOTIFY validationChanged)
    Q_PROPERTY(bool markerCommandBusy READ markerCommandBusy NOTIFY validationChanged)
    Q_PROPERTY(bool validationMarkerEnabled READ validationMarkerEnabled NOTIFY validationChanged)
    Q_PROPERTY(QString captureActionLabel READ captureActionLabel NOTIFY validationChanged)
    Q_PROPERTY(bool captureSettingsPending READ captureSettingsPending NOTIFY captureSettingsChanged)
    Q_PROPERTY(QStringList pendingPrivacySettings READ pendingPrivacySettings NOTIFY captureSettingsChanged)
    Q_PROPERTY(bool captureRetryEnabled READ captureRetryEnabled NOTIFY validationChanged)
    Q_PROPERTY(bool captureActionEnabled READ captureActionEnabled NOTIFY validationChanged)
    Q_PROPERTY(bool templateObservationActionEnabled READ templateObservationActionEnabled NOTIFY validationChanged)
    Q_PROPERTY(QString captureModeStatusText READ captureModeStatusText NOTIFY validationChanged)
    Q_PROPERTY(QString captureModeCompactText READ captureModeCompactText NOTIFY validationChanged)
    Q_PROPERTY(QString captureAdapterId READ captureAdapterId WRITE setCaptureAdapterId NOTIFY captureAdapterIdChanged)
    Q_PROPERTY(bool npcapInstalled READ npcapInstalled NOTIFY statusChanged)
    Q_PROPERTY(bool ffxivRunning READ ffxivRunning NOTIFY statusChanged)
    Q_PROPERTY(QVariantMap currentRun READ currentRun NOTIFY currentRunChanged)
    Q_PROPERTY(mr::DutyCommunityController *dutyCommunity READ dutyCommunity CONSTANT)
    Q_PROPERTY(mr::MentorPoolController *mentorPool READ mentorPool CONSTANT)
    Q_PROPERTY(QVariantMap activeCommunityRun READ activeCommunityRun NOTIFY currentRunChanged)
    Q_PROPERTY(QVariantMap currentGuideRun READ currentGuideRun NOTIFY currentRunChanged)
    Q_PROPERTY(QString currentRunState READ currentRunState NOTIFY currentRunChanged)
    Q_PROPERTY(QVariant liveElapsedMs READ liveElapsedMs NOTIFY tick)

    // -- capture health (midstream / silent capture) -------------------------
    /// $defs/CaptureStatus.midstream_suspected: capture started after the game
    /// had already logged in, so the connection's Oodle state is unknown and
    /// every frame will be rejected until the client reconnects.
    Q_PROPERTY(bool captureMidstreamSuspected READ captureMidstreamSuspected NOTIFY statusChanged)
    /// The Collector's own hint for that situation: hint_ref in the interface
    /// language, or its Chinese (contracts/collector-texts.md). Built on every
    /// read; a binding wraps it in Theme.live() to follow a language switch.
    Q_PROPERTY(QString captureHint READ captureHint NOTIFY statusChanged)
    /// Capture is RUNNING, has decoded nothing at all and is accumulating
    /// decode errors. The status line must not read "监听中" in that state.
    Q_PROPERTY(bool captureSilent READ captureSilent NOTIFY statusChanged)
    /// Its own notifier, raised with statusChanged and on a language switch, so a
    /// switch does not replay statusChanged's side effects.
    Q_PROPERTY(QString captureHealthText READ captureHealthText NOTIFY captureHealthTextChanged)
    /// The Collector's capture.warning.preexisting line, in the interface language, while
    /// capture runs and no path recovery is under way; empty otherwise. Some of the game's
    /// connections were open before the reader started on their card, so their data is
    /// not read until the player logs in again - even while other connections decode
    /// (audit 2026-12-06, K2-1). Built on every read; bind it through Theme.live().
    Q_PROPERTY(QString captureUnreadConnectionsWarning READ captureUnreadConnectionsWarning NOTIFY statusChanged)
    /// The capture page's and the overview's 「部分游戏连接读不到」: that warning stands and game data
    /// has been decoded in this capture session. Before anything decodes - at the title screen,
    /// or with only a proxy's web connections counted - nothing can be missed yet and a login
    /// reads the new connections, so the warning stays a line in 后台服务提示 (review RV-QML-2).
    Q_PROPERTY(bool captureConnectionsUnread READ captureConnectionsUnread NOTIFY statusChanged)

    // -- capture settings (GetCaptureSettings / UpdateCaptureSettings) -------
    Q_PROPERTY(QVariantMap captureSettings READ captureSettings NOTIFY captureSettingsChanged)
    Q_PROPERTY(bool captureSettingsLoaded READ captureSettingsLoaded NOTIFY captureSettingsChanged)
    /// False once the Collector has refused the message; the settings page then
    /// disables the switches and says why.
    Q_PROPERTY(bool captureSettingsSupported READ captureSettingsSupported NOTIFY captureSettingsChanged)
    Q_PROPERTY(QString captureSettingsError READ captureSettingsError NOTIFY captureSettingsChanged)
    /// $defs/CaptureSettings.character_identification_enabled; true while the Collector
    /// has not sent the field (its default). Written by setCharacterIdentificationEnabled.
    Q_PROPERTY(bool characterIdentificationEnabled READ characterIdentificationEnabled
                   NOTIFY captureSettingsChanged)
    // -- 完整性校验 (CheckDatabaseIntegrity) ---------------------------------
    Q_PROPERTY(bool integrityCheckRunning READ integrityCheckRunning NOTIFY integrityCheckChanged)
    /// Empty before the first check; see ExportController::integrityCheckResult().
    Q_PROPERTY(QVariantMap integrityCheckResult READ integrityCheckResult NOTIFY integrityCheckChanged)
    /// 立即备份 is under way (ExportController::backupRunning, review K1-8).
    Q_PROPERTY(bool backupRunning READ backupRunning NOTIFY backupRunningChanged)
    Q_PROPERTY(mr::CandidateReviewController *candidates READ candidates CONSTANT)
    /// 本机校准: the capture page card and the confirmation dialog bind to this.
    Q_PROPERTY(mr::CalibrationController *calibration READ calibration CONSTANT)
    /// 在线语音 (docs/privacy-boundary.md §8.3): the Collector's speech
    /// settings and the settings page's 保存 / 清除 / 测试.
    Q_PROPERTY(mr::SpeechController *speech READ speech CONSTANT)
    /// 检查新版本 (docs/privacy-boundary.md §8.4): what the Collector decided
    /// about a newer release, and the two buttons the banner offers.
    Q_PROPERTY(mr::UpdateController *update READ update CONSTANT)

    // -- statistics ---------------------------------------------------------
    Q_PROPERTY(QVariantMap dashboard READ dashboard NOTIFY dashboardChanged)
    Q_PROPERTY(QVariantList achievements READ achievements NOTIFY dashboardChanged)
    Q_PROPERTY(QVariantList visibleAchievements READ visibleAchievements NOTIFY dashboardChanged)
    Q_PROPERTY(QString recordRegion READ recordRegion WRITE setRecordRegion NOTIFY recordRegionChanged)
    Q_PROPERTY(QString baselineRegion READ baselineRegion WRITE setBaselineRegion NOTIFY baselineRegionChanged)
    Q_PROPERTY(QVariantList resultBuckets READ resultBuckets NOTIFY dashboardChanged)
    Q_PROPERTY(QVariantList statCards READ statCards NOTIFY dashboardChanged)
    Q_PROPERTY(QVariantList trendBuckets READ trendBuckets NOTIFY trendChanged)
    Q_PROPERTY(QString trendMode READ trendMode WRITE setTrendMode NOTIFY trendChanged)
    /// 7 or 30: how many trailing day buckets the chart shows. Only meaningful
    /// for the day granularity; week / month always show the whole series.
    Q_PROPERTY(int trendWindowDays READ trendWindowDays WRITE setTrendWindowDays NOTIFY trendChanged)
    Q_PROPERTY(int completedLast7Days READ completedLast7Days NOTIFY trendChanged)
    Q_PROPERTY(int completedLast30Days READ completedLast30Days NOTIFY trendChanged)
    /// 总览's own read (StatisticsController::dashboardLoaded / dashboardLoadFailed): loaded once
    /// an answer for the shown scope is in; failed while the newest read failed, with what was
    /// read before kept on screen (audit 2026-12-06, K1-1).
    Q_PROPERTY(bool dashboardLoaded READ dashboardLoaded NOTIFY dashboardLoadStateChanged)
    Q_PROPERTY(bool dashboardLoadFailed READ dashboardLoadFailed NOTIFY dashboardLoadStateChanged)
    /// 重试 waits for both the dashboard and any missing database identity.
    Q_PROPERTY(bool dashboardRetrying READ dashboardRetrying NOTIFY dashboardLoadStateChanged)
    Q_PROPERTY(bool databaseIdentityReadFailed READ databaseIdentityReadFailed NOTIFY dashboardLoadStateChanged)
    /// Regions whose goal and baseline could not be read (StatisticsController::failedAchievementRegions).
    Q_PROPERTY(QStringList failedAchievementRegions READ failedAchievementRegions NOTIFY dashboardChanged)
    /// "" / "unresolved" / "utc": how the trend is cut (StatisticsController::trendCalendar).
    Q_PROPERTY(QString trendCalendar READ trendCalendar NOTIFY trendChanged)
    Q_PROPERTY(int goalCount READ goalCount NOTIFY dashboardChanged)
    Q_PROPERTY(int baselineCount READ baselineCount NOTIFY dashboardChanged)
    /// False until a dashboard answer has been read on the current connection, and again
    /// after a disconnect: goalCount / baselineCount are then not what is stored, and the
    /// achievement settings are not offered for saving (audit 2026-10-03, CS7-D3).
    Q_PROPERTY(bool achievementSettingsLoaded READ achievementSettingsLoaded
                   NOTIFY achievementSettingsLoadedChanged)
    /// True while an UpdateAchievementBaseline is unanswered, whoever sent it. The
    /// first-run guide sends only when none is, and nothing else can send one while
    /// it is open, so the next baseline answer is its own (audit 2026-10-03, DT6-X1).
    Q_PROPERTY(bool baselineSaving READ baselineSaving NOTIFY baselineSavingChanged)
    /// Runs are being moved onto a profile (BIND, 改角色, 更正原始区服, 单条区服更正), or the read after the
    /// move is not in yet: a rise in progress meanwhile is no completion (audit 2026-11-20, L3-8).
    Q_PROPERTY(bool runMovesSettling READ runMovesSettling NOTIFY runMovesSettlingChanged)
    /// 角色档案: $defs/DashboardStats.profiles as the Collector last sent them - every
    /// profile of every region with its own progress, the wire maps unchanged.
    Q_PROPERTY(QVariantList characterProfiles READ characterProfiles NOTIFY characterProfilesChanged)
    Q_PROPERTY(bool characterProfilesStale READ characterProfilesStale NOTIFY characterProfilesChanged)
    /// 0: goalCount / baselineCount / updateAchievementBaseline address the current profile
    /// of baselineRegion (the behaviour before profiles). Otherwise the profile they read
    /// and write (profile_id). Back to 0 when baselineRegion changes or the profile goes.
    Q_PROPERTY(int baselineProfileId READ baselineProfileId WRITE setBaselineProfileId
                   NOTIFY baselineProfileIdChanged)
    /// True while a Create/Update/DeleteCharacterProfile is unanswered.
    Q_PROPERTY(bool characterProfileSaving READ characterProfileSaving
                   NOTIFY characterProfileSavingChanged)
    /// 自动识别角色: $defs/DashboardStats.identities as the Collector last sent them (or the
    /// last ResolveCharacterIdentity reply) - every identity bound to no profile, PENDING
    /// and IGNORED, the wire maps unchanged.
    Q_PROPERTY(QVariantList characterIdentities READ characterIdentities
                   NOTIFY characterIdentitiesChanged)
    /// $defs/DashboardStats.unfinished_pending_review: runs the crash-recovery
    /// service closed without evidence and that a human still has to confirm.
    Q_PROPERTY(int pendingReviewCount READ pendingReviewCount NOTIFY dashboardChanged)

    // -- models -------------------------------------------------------------
    Q_PROPERTY(mr::RunListModel *runs READ runs CONSTANT)
    Q_PROPERTY(mr::DungeonStatsModel *dungeons READ dungeons CONSTANT)
    Q_PROPERTY(mr::JobStatsModel *jobs READ jobs CONSTANT)
    Q_PROPERTY(mr::StatisticsOverlayController *statisticsOverlay READ statisticsOverlay CONSTANT)
    /// The history table's columns as the user arranged them (docs/ui-design.md §4.2).
    Q_PROPERTY(mr::HistoryColumnsController *historyColumns READ historyColumns CONSTANT)
    /// Local deferred prompts and drafts; run mutations still belong to HistoryController.
    Q_PROPERTY(mr::RecoveryController *recovery READ recovery CONSTANT)

    // -- selection and dialogs ---------------------------------------------
    Q_PROPERTY(QVariantMap selectedRun READ selectedRun NOTIFY selectionChanged)
    Q_PROPERTY(bool hasSelection READ hasSelection NOTIFY selectionChanged)
    Q_PROPERTY(QVariantList selectedRunRevisions READ selectedRunRevisions NOTIFY selectionChanged)
    /// idle / loading / ready / error for selectedRunRevisions (HistoryController::revisionsState):
    /// only "ready" makes an empty list mean no revisions (audit 2026-12-06, I2-2).
    Q_PROPERTY(QString selectedRunRevisionsState READ selectedRunRevisionsState NOTIFY selectionChanged)
    /// True when the newest revision of the selected run can still be undone:
    /// there is one, it is the run's current revision, and it is not revision 1
    /// (the Collector refuses that with ERR_UNDO_NOT_ALLOWED).
    Q_PROPERTY(bool selectedRunCanUndo READ selectedRunCanUndo NOTIFY selectionChanged)
    /// $defs/RunEventEntry rows for the selected run, for the 事件摘要 tab.
    Q_PROPERTY(QVariantList selectedRunEvents READ selectedRunEvents NOTIFY runEventsChanged)
    /// idle / loading / ready / unsupported / error.
    Q_PROPERTY(QString runEventsState READ runEventsState NOTIFY runEventsChanged)
    Q_PROPERTY(QString runEventsMessage READ runEventsMessage NOTIFY runEventsChanged)
    Q_PROPERTY(bool firstRun READ firstRun NOTIFY firstRunChanged)

    // -- 导随心得 -----------------------------------------------------------
    /// The GetReflectionSummary response: reflection_count,
    /// pending_completed_count, recent (list of {run, reflection}) and
    /// next_pending (a run map, or null). Empty until the first load.
    Q_PROPERTY(QVariantMap reflectionSummary READ reflectionSummary NOTIFY reflectionsChanged)
    Q_PROPERTY(bool reflectionSaving READ reflectionSaving NOTIFY reflectionsChanged)

    // -- filter options -----------------------------------------------------
    Q_PROPERTY(QVariantList dutyOptions READ dutyOptions NOTIFY optionsChanged)
    /// Every duty the bundled table knows, for correcting a record by hand.
    /// dutyOptions lists only duties this player has already recorded, so it
    /// cannot correct a record whose duty is unknown.
    /// Re-read after a language switch only (catalogOptionsChanged).
    Q_PROPERTY(QVariantList dutyCatalogOptions READ dutyCatalogOptions NOTIFY catalogOptionsChanged)
    /// Jobs a duty can actually be run on: no crafters, no gatherers.
    Q_PROPERTY(QVariantList battleJobOptions READ battleJobOptions NOTIFY catalogOptionsChanged)
    /// 最近打过 in the record wizard: catalogue rows (DutyCatalog keys) of the
    /// distinct duties of the latest runs, newest first, at most five. Filled
    /// by refreshRecentDuties().
    Q_PROPERTY(QVariantList recentDuties READ recentDuties NOTIFY recentDutiesChanged)
    /// This build's version as the title bar and the 关于 page show it: the
    /// version, followed by " dev" in a development build (BuildFlavour.h).
    Q_PROPERTY(QString appVersion READ appVersion CONSTANT)
    /// The operating system as the 新区服采证 report names it ("Windows 11
    /// Version 24H2 (10.0.26100)"); never a machine name or a user name.
    Q_PROPERTY(QString systemVersion READ systemVersion CONSTANT)
    Q_PROPERTY(QVariantList categoryOptions READ categoryOptions NOTIFY optionsChanged)
    Q_PROPERTY(QVariantList jobOptions READ jobOptions NOTIFY optionsChanged)
    Q_PROPERTY(QVariantMap historyFilter READ historyFilter NOTIFY historyFilterChanged)
    Q_PROPERTY(mr::HistoryFilterFacets *historyFilterFacets READ historyFilterFacets CONSTANT)
    Q_PROPERTY(QStringList checkedHistoryRunIds READ checkedHistoryRunIds NOTIFY checkedHistoryRunsChanged)
    Q_PROPERTY(int checkedHistoryRunCount READ checkedHistoryRunCount NOTIFY checkedHistoryRunsChanged)
    Q_PROPERTY(int checkedHistoryDeletedCount READ checkedHistoryDeletedCount NOTIFY checkedHistoryRunsChanged)
    Q_PROPERTY(bool allCurrentHistoryPageChecked READ allCurrentHistoryPageChecked NOTIFY checkedHistoryRunsChanged)
    Q_PROPERTY(bool historyCheckAllLoading READ historyCheckAllLoading NOTIFY checkedHistoryRunsChanged)
    Q_PROPERTY(bool historyBatchRunning READ historyBatchRunning NOTIFY historyBatchChanged)
    Q_PROPERTY(QString historyBatchFeedback READ historyBatchFeedback NOTIFY historyBatchChanged)
    Q_PROPERTY(QString historyMigrationSource READ historyMigrationSource NOTIFY checkedHistoryRunsChanged)
    Q_PROPERTY(QString historyCheckedRegion READ historyCheckedRegion NOTIFY checkedHistoryRunsChanged)
    Q_PROPERTY(bool historyMigrationReady READ historyMigrationReady NOTIFY historyMigrationReadyChanged)
    Q_PROPERTY(QVariantMap historyRegionMigrationPreview READ historyRegionMigrationPreview NOTIFY historyRegionMigrationChanged)
    Q_PROPERTY(bool historyRegionMigrationLoading READ historyRegionMigrationLoading NOTIFY historyRegionMigrationChanged)
    Q_PROPERTY(bool historySupersededRegionPreviewPending READ historySupersededRegionPreviewPending NOTIFY historyRegionMigrationChanged)
    Q_PROPERTY(QString historyRegionMigrationFeedback READ historyRegionMigrationFeedback NOTIFY historyRegionMigrationChanged)
    Q_PROPERTY(bool historyFilterConfirmationPending READ historyFilterConfirmationPending NOTIFY historyFilterConfirmationChanged)
    Q_PROPERTY(int historyRetentionDays READ historyRetentionDays NOTIFY historyRetentionChanged)
    Q_PROPERTY(bool historyRetentionLoaded READ historyRetentionLoaded NOTIFY historyRetentionChanged)
    Q_PROPERTY(bool historyRetentionSaving READ historyRetentionSaving NOTIFY historyRetentionChanged)
    Q_PROPERTY(QString historyRetentionFeedback READ historyRetentionFeedback NOTIFY historyRetentionChanged)
    Q_PROPERTY(bool historyImageCleanupRunning READ historyImageCleanupRunning NOTIFY historyImageCleanupChanged)
    Q_PROPERTY(QString historyImageCleanupFeedback READ historyImageCleanupFeedback NOTIFY historyImageCleanupChanged)

    // -- feedback -----------------------------------------------------------
    Q_PROPERTY(QString toastMessage READ toastMessage NOTIFY toastChanged)
    Q_PROPERTY(QString feedbackEmail READ feedbackEmail CONSTANT)

    // -- capture diagnostics -------------------------------------------------
    Q_PROPERTY(QVariantList parserErrors READ parserErrors NOTIFY statusChanged)
    Q_PROPERTY(QString liveCaptureStatus READ liveCaptureStatus CONSTANT)
    Q_PROPERTY(QString protocolProfileStatus READ protocolProfileStatus NOTIFY validationChanged)
    Q_PROPERTY(bool publicDistributionReady READ publicDistributionReady CONSTANT)
    /// $defs/CaptureAdapter rows from ListCaptureAdapters. IPv4 addresses are
    /// already masked to a /24 by the Collector and are never unmasked here.
    Q_PROPERTY(QVariantList captureAdapters READ captureAdapters NOTIFY adaptersChanged)
    Q_PROPERTY(QVariantMap adapterInfo READ adapterInfo NOTIFY adaptersChanged)
    /// $defs/ProtocolProfileStatus from GetProtocolProfileStatus. The profile reply lands
    /// on validationChanged (CaptureValidationController::changed), which statusChanged
    /// also reaches, so these follow it without waiting for the next status poll.
    Q_PROPERTY(QVariantMap protocolProfile READ protocolProfile NOTIFY validationChanged)
    Q_PROPERTY(bool regionUnsupported READ regionUnsupported NOTIFY validationChanged)
    /// True while the profile snapshot on screen is older than the last refresh
    /// attempt, so the page can say "上次已知" instead of pretending it is live.
    Q_PROPERTY(bool protocolProfileStale READ protocolProfileStale NOTIFY validationChanged)
    /// GetStatus extras: the npcap / game facts and the two Oodle disclosures.
    Q_PROPERTY(QVariantMap npcapInfo READ npcapInfo NOTIFY statusChanged)
    Q_PROPERTY(QVariantMap gameInfo READ gameInfo NOTIFY statusChanged)
    Q_PROPERTY(QString oodleMode READ oodleMode NOTIFY statusChanged)
    Q_PROPERTY(bool readsGameExecutable READ readsGameExecutable NOTIFY statusChanged)
    /// GetStatus.warnings, each in the interface language where warning_refs
    /// allows. Built on every read; bind it through Theme.live().
    Q_PROPERTY(QVariantList collectorWarnings READ collectorWarnings NOTIFY statusChanged)
    /// True once the Collector has actually sent the parser counters. They are
    /// optional in $defs/CaptureStatus, so the diagnostics page prints an em
    /// dash rather than rendering a zero it never received.
    Q_PROPERTY(bool parserStatsAvailable READ parserStatsAvailable NOTIFY statusChanged)
    /// The $defs/CaptureStatus pipeline counters, copied only where the
    /// Collector sent them. A key that is absent here was not measured.
    Q_PROPERTY(QVariantMap captureCounters READ captureCounters NOTIFY statusChanged)
    /// The Collector refused, or never acknowledged, the chosen 显示时区
    /// (DisplayTimeZoneSync::refused): 设置 says it still works in the computer's zone.
    Q_PROPERTY(bool displayTimeZoneRefused READ displayTimeZoneRefused NOTIFY displayTimeZoneRefusedChanged)
    /// Every attempt went unanswered (DisplayTimeZoneSync::unconfirmed): the service may
    /// have applied the zone; it is sent again on reconnection.
    Q_PROPERTY(bool displayTimeZoneUnconfirmed READ displayTimeZoneUnconfirmed NOTIFY displayTimeZoneRefusedChanged)

public:
    bool displayTimeZoneRefused() const;
    bool displayTimeZoneUnconfirmed() const;
    /// \a speechEngine is the engine the announcements go to: the machine's own voice
    /// in the program; a test passes TtsService::EngineMode::Mock, which plays no sound.
    AppController(IBackend *backend, AppSettings *settings, QObject *parent = nullptr,
                  CollectorProcess *collector = nullptr,
                  TtsService::EngineMode speechEngine = TtsService::EngineMode::System,
                  const QDateTime &desktopStartedUtc = {});
    ~AppController() override;

    AppSettings *settings() const { return m_settings; }
    TtsService *tts() const { return m_tts; }

    /// Test-only: the supervised Collector, so a test can drive it into the
    /// Reused state and check the reconnect loop.
    CollectorProcess *collectorForTest() const;

    /// Runs that ended before this instant are history, not "刚刚完成": the
    /// completion prompt is never offered for them, and a transition emitted
    /// before it is never announced. Defaults to construction time; tests move
    /// it so fixture runs with fixed timestamps still count.
    void setReflectionPromptCutoffForTest(const QDateTime &utc);

    /// Test-only: what "today" is for the daily backup.
    void setTodayForTest(std::function<QDate()> today);
    /// Test-only: how often the running program checks whether a new day's
    /// backup is due (an hour otherwise).
    void setDailyBackupCheckMsForTest(int milliseconds);
    /// Test-only: how long the daily backup keeps away from the end of a duty
    /// (five minutes otherwise).
    void setBackupAfterDutyMsForTest(int milliseconds);

    int currentPage() const { return m_currentPage; }
    QString themeMode() const { return m_themeMode; }
    bool maintainerToolsVisible() const { return m_maintainerToolsVisible; }
    void setMaintainerToolsVisible(bool visible)
    {
        if (visible == m_maintainerToolsVisible)
            return;
        m_maintainerToolsVisible = visible;
        m_recording->setMaintenance(visible);
        emit maintainerToolsChanged();
    }
    /// A refusal or failure as a reader is shown it: its sentence, and the machine code in
    /// brackets after it only while the maintainer tools are visible - ordinary users never
    /// see internal identifiers. One that came without a sentence reads as one whose reason
    /// is unknown. Every place that explains a refusal goes through here.
    Q_INVOKABLE QString errorText(const QString &message, const QString &code) const;

    AutomaticRecordingController *recording() const { return m_recording; }
    GameSelectionController *gameSelection() const { return m_gameSelection; }
    bool isDark() const;
    int uiScale() const;

    QString backendName() const;
    bool backendConnected() const;
    QString backendDetail() const;
    bool usingMockData() const;
    QString collectorStatusText() const;

    QVariantMap collectorStatus() const { return m_collectorStatus.toVariantMap(); }
    QVariantMap captureStatus() const;
    bool capturing() const;
    bool candidateValidationEnabled() const override
    {
        return m_captureSettingsLoaded && m_captureSettings.value(QStringLiteral("candidate_validation_enabled")).toBool(false);
    }

    QVariantMap validationStatus() const { return m_capture->status(); }
    bool validationStatusLoaded() const { return m_capture->statusLoaded(); }
    bool validationAvailable() const { return m_capture->available(); }
    QString validationState() const { return m_capture->state(); }
    bool validationActive() const { return m_capture->active(); }
    bool validationRecording() const { return m_capture->recording(); }
    bool validationSaved() const { return m_capture->saved(); }
    QString validationNotice() const { return m_capture->notice(); }
    QString validationError() const { return m_capture->error(); }
    QString validationFeedback() const { return m_capture->feedback(); }
    bool captureCommandBusy() const { return m_capture->commandBusy(); }
    bool markerCommandBusy() const { return m_capture->markerBusy(); }
    bool validationMarkerEnabled() const { return m_capture->markerEnabled(); }
    QString captureActionLabel() const { return m_capture->actionLabel(); }
    bool captureSettingsPending() const
    {
        return !m_pendingCaptureSettings.isEmpty() || m_captureSettingsWritesInFlight > 0;
    }
    QStringList pendingPrivacySettings() const { return m_pendingPrivacySettings; }
    quint64 privacyWriteGeneration() const { return m_privacyWriteGeneration; }
    bool privacySaveFailed() const { return m_privacySaveFailed; }
    bool captureRetryEnabled() const;
    bool captureActionEnabled() const
    {
        return m_capture->actionEnabled() && (!m_syncSessionAdapterOnSave || capturing() || validationActive());
    }
    bool templateObservationActionEnabled() const
    {
        return m_capture->metadataActionEnabled() && (!m_syncSessionAdapterOnSave || validationActive());
    }
    QString captureModeStatusText() const { return m_capture->modeStatusText(); }
    QString captureModeCompactText() const { return m_capture->modeCompactText(); }
    QString captureAdapterId() const { return m_capture->adapterId(); }

    bool captureMidstreamSuspected() const;
    QString captureHint() const;
    bool captureSilent() const;
    QString captureHealthText() const;
    QString captureUnreadConnectionsWarning() const;
    bool captureConnectionsUnread() const;

    QVariantMap captureSettings() const { return m_captureSettings.toVariantMap(); }
    bool captureSettingsLoaded() const { return m_captureSettingsLoaded; }
    bool captureSettingsSupported() const { return m_captureSettingsSupported; }
    QString captureSettingsError() const { return m_captureSettingsError.text(); }
    bool integrityCheckRunning() const;
    QVariantMap integrityCheckResult() const;
    bool backupRunning() const;
    CandidateReviewController *candidates() const { return m_candidates; }
    CalibrationController *calibration() const { return m_calibration; }
    SpeechController *speech() const { return m_speech; }
    UpdateController *update() const { return m_update; }

    bool npcapInstalled() const;
    bool ffxivRunning() const;
    QVariantMap currentRun() const { return m_currentRun.toVariantMap(); }
    QString currentRunState() const;
    QVariant liveElapsedMs() const;

    QVariantMap dashboard() const { return m_statistics->dashboard(); }
    QVariantList achievements() const { return m_statistics->allAchievements(); }
    QVariantList visibleAchievements() const { return m_statistics->achievements(); }
    QString recordRegion() const { return m_statistics->recordRegion(); }
    void setRecordRegion(const QString &region);
    QString baselineRegion() const { return m_statistics->baselineRegion(); }
    void setBaselineRegion(const QString &region) { m_statistics->setBaselineRegion(region); }
    Q_INVOKABLE QVariantMap achievementForRegion(const QString &region) const
    { return m_statistics->achievementForRegion(region); }
    QVariantList characterProfiles() const { return m_statistics->characterProfiles(); }
    bool characterProfilesStale() const { return m_statistics->characterProfilesStale(); }
    /// The profiles of \a region, oldest first.
    Q_INVOKABLE QVariantList characterProfilesForRegion(const QString &region) const
    { return m_statistics->characterProfilesForRegion(region); }
    /// One profile by id; an empty map when it is not known.
    Q_INVOKABLE QVariantMap characterProfile(int profileId) const
    { return m_statistics->characterProfile(profileId); }
    /// True when \a region holds two or more profiles, has runs assigned to none or has an
    /// identity in characterIdentities (for "", when any region does): the switch that keeps
    /// a one-character player's UI as it was.
    Q_INVOKABLE bool characterFeaturesVisible(const QString &region) const
    { return m_statistics->characterFeaturesVisible(region); }
    /// The progress numbers that belong to \a run: its profile's (profile_id), its region's
    /// entry when the run carries no profile_id (older Collector), and an empty map for a
    /// run assigned to no profile - whose result has no progress to show.
    Q_INVOKABLE QVariantMap achievementForRun(const QVariantMap &run) const
    { return m_statistics->achievementForRun(QJsonObject::fromVariantMap(run)); }
    int baselineProfileId() const { return m_statistics->baselineProfileId(); }
    void setBaselineProfileId(int profileId) { m_statistics->setBaselineProfileId(profileId); }
    bool characterProfileSaving() const { return m_statistics->characterProfileSaving(); }
    QVariantList characterIdentities() const { return m_statistics->characterIdentities(); }
    /// The identities of \a region ("" = every region) the dashboard asks about, in the
    /// Collector's order: the PENDING ones, and a bound one whose upgraded profile may be
    /// named, until that offer is put off (dismissCharacterRegistration).
    Q_INVOKABLE QVariantList pendingCharacterIdentities(const QString &region) const;
    /// 以后再说: stops offering to name the upgraded profile of this already bound identity.
    /// Remembered for this database on this machine. The profile can still be named in 设置 › 成就.
    Q_INVOKABLE void dismissCharacterRegistration(int identityId);
    /// How many identities of \a region ("" = every region) are IGNORED.
    Q_INVOKABLE int ignoredCharacterIdentityCount(const QString &region) const
    { return m_statistics->ignoredCharacterIdentityCount(region); }
    /// RegionalAchievement.identification of \a region: "AUTOMATIC", "MANUAL_REGION",
    /// "MANUAL_OFF", or "" when the Collector sent none (older Collector: manual).
    Q_INVOKABLE QString characterIdentification(const QString &region) const
    { return m_statistics->characterIdentification(region); }
    bool characterIdentificationEnabled() const
    { return m_captureSettings.value(QStringLiteral("character_identification_enabled")).toBool(true); }
    /// Writes character_identification_enabled through UpdateCaptureSettings (debounced,
    /// like updateCaptureSetting); the statistics are read again once it is accepted.
    Q_INVOKABLE void setCharacterIdentificationEnabled(bool enabled);
    Q_INVOKABLE QVariantList dutyChoicesForRegion(const QString &region) const;
    QVariantList resultBuckets() const;
    QVariantList statCards() const;
    QVariantList trendBuckets() const;
    QString trendMode() const { return m_statistics->trendMode(); }
    int trendWindowDays() const { return m_statistics->trendWindowDays(); }
    int completedLast7Days() const { return m_statistics->completedLast7Days(); }
    int completedLast30Days() const { return m_statistics->completedLast30Days(); }
    bool dashboardLoaded() const { return m_statistics->dashboardLoaded(); }
    bool dashboardLoadFailed() const { return m_statistics->dashboardLoadFailed(); }
    bool dashboardRetrying() const
    { return m_statistics->dashboardRetrying() || m_identityRead == IdentityRead::Retrying; }
    bool databaseIdentityReadFailed() const { return m_identityRead != IdentityRead::Normal; }
    QStringList failedAchievementRegions() const { return m_statistics->failedAchievementRegions(); }
    QString trendCalendar() const { return m_statistics->trendCalendar(); }
    int goalCount() const;
    int baselineCount() const;
    bool achievementSettingsLoaded() const { return m_statistics->achievementSettingsLoaded(); }
    bool baselineSaving() const { return m_statistics->baselineSaving(); }
    bool runMovesSettling() const { return m_statistics->runMovesSettling(); }
    int pendingReviewCount() const;

    /// TTS template kind for one $defs/Run.state, or an empty string when the
    /// state is deliberately silent. Public and static so the mapping can be
    /// pinned by a table-driven test without a speech engine.
    static QString announcementKind(const QString &state);

    RunListModel *runs() const { return m_history->runs(); }
    DungeonStatsModel *dungeons() const { return m_statistics->dungeons(); }
    JobStatsModel *jobs() const { return m_statistics->jobs(); }
    StatisticsOverlayController *statisticsOverlay() const { return m_statisticsOverlay; }
    DutyCommunityController *dutyCommunity() const { return m_dutyCommunity; }
    MentorPoolController *mentorPool() const { return m_mentorPool; }
    QVariantMap activeCommunityRun() const;
    QVariantMap currentGuideRun() const;
    HistoryColumnsController *historyColumns() const { return m_historyColumns; }
    RecoveryController *recovery() const { return m_recovery; }
    /// 「后台服务不可用，暂时不能自动记录。…」 while the background service is
    /// known not to serve - it refused to start, its executable is missing, or
    /// no connection came up within \ref kServiceNoticeMs - and empty once a
    /// connection is up. TrayController tells it to a player who cannot see the
    /// window (review I1-2).
    QString serviceUnavailableMessage() const { return m_serviceUnavailableMessage; }
    /// Counts the episodes \ref serviceUnavailable was emitted for.
    quint64 serviceNoticeSerial() const { return m_serviceNoticeSerial; }
    void setServiceNoticeDelayForTest(int milliseconds);

    QVariantMap selectedRun() const;
    bool hasSelection() const { return m_history->hasSelection(); }
    QVariantList selectedRunRevisions() const { return m_history->selectedRunRevisions(); }
    QString selectedRunRevisionsState() const { return m_history->revisionsState(); }
    bool selectedRunCanUndo() const;
    QVariantList selectedRunEvents() const { return m_history->selectedRunEvents(); }
    QString runEventsState() const { return m_history->runEventsState(); }
    QString runEventsMessage() const { return m_history->runEventsMessage(); }
    bool firstRun() const { return m_firstRun; }

    QVariantMap reflectionSummary() const { return m_reflectionSummary.toVariantMap(); }
    bool reflectionSaving() const { return m_reflectionSaving; }

    QVariantList dutyOptions() const { return m_statistics->dutyOptions(); }
    QVariantList dutyCatalogOptions() const;
    QVariantList battleJobOptions() const;
    QVariantList recentDuties() const { return m_recentDuties; }
    /// Re-reads 最近打过: QueryRuns, matched_at_utc desc, page 1 of 50.
    Q_INVOKABLE void refreshRecentDuties();
    /// For each region, the first \a limit distinct content_ids of \a runs (in
    /// order) that the run's own region's catalogue knows, as catalogue rows of
    /// that region. Soft-deleted runs and runs without a duty are skipped.
    static QVariantList recentDutiesFromRuns(const QJsonArray &runs, int limit);
    QString appVersion() const { return build::versionLabel(); }
    QString systemVersion() const;
    QVariantList categoryOptions() const;
    QVariantList jobOptions() const;
    QVariantMap historyFilter() const { return m_history->historyFilter(); }
    HistoryFilterFacets *historyFilterFacets() const { return m_history->filterFacets(); }
    QStringList checkedHistoryRunIds() const { return m_history->checkedRunIds(); }
    Q_INVOKABLE bool isHistoryRunChecked(const QString &runId) const { return m_history->isRunChecked(runId); }
    int checkedHistoryRunCount() const { return m_history->checkedRunCount(); }
    int checkedHistoryDeletedCount() const { return m_history->checkedDeletedCount(); }
    bool allCurrentHistoryPageChecked() const { return m_history->allCurrentPageChecked(); }
    bool historyCheckAllLoading() const { return m_history->checkAllLoading(); }
    bool historyBatchRunning() const { return m_history->batchRunning(); }
    QString historyBatchFeedback() const { return m_history->batchFeedback(); }
    QString historyMigrationSource() const { return m_history->checkedMigrationSource(); }
    QString historyCheckedRegion() const { return m_history->checkedRegion(); }
    bool historyMigrationReady() const { return backendConnected() && m_recovery->identityVerified(); }
    QVariantMap historyRegionMigrationPreview() const { return m_history->regionMigrationPreview(); }
    bool historyRegionMigrationLoading() const { return m_history->regionMigrationLoading(); }
    bool historySupersededRegionPreviewPending() const { return m_history->supersededRegionPreviewPending(); }
    QString historyRegionMigrationFeedback() const { return m_history->regionMigrationFeedback(); }
    Q_INVOKABLE void clearHistoryRegionMigrationPreview() { m_history->clearRegionMigrationPreview(); }
    Q_INVOKABLE void previewHistoryRegionMigration(const QString &region, int profileId)
    { if (historyMigrationReady() && !characterProfilesStale()) m_history->previewRegionMigration(region, profileId); }
    Q_INVOKABLE void movePreviewedHistoryRuns(int overlap, const QString &reason)
    { if (historyMigrationReady() && !characterProfilesStale()) m_history->movePreviewedRuns(overlap, reason); }
    bool historyFilterConfirmationPending() const { return m_history->filterConfirmationPending(); }
    int historyRetentionDays() const { return m_history->retentionDays(); }
    bool historyRetentionLoaded() const { return m_history->retentionLoaded(); }
    bool historyRetentionSaving() const { return m_history->retentionSaving(); }
    QString historyRetentionFeedback() const { return m_history->retentionFeedback(); }
    bool historyImageCleanupRunning() const;
    QString historyImageCleanupFeedback() const;
    /// main() 注入既有图片根；测试使用临时根。没有 store 时不消费清理任务。
    void setNoteImageStore(NoteImageStore *store);

    QString toastMessage() const { return m_toastMessage; }

    QVariantList parserErrors() const;
    /// Never "RUNNING": no live capture has been verified against the real
    /// game protocol yet (docs/live-validation-guide.md).
    static QString liveCaptureStatus() { return QStringLiteral("VERIFIED_POP_TO_EXIT"); }
    QString protocolProfileStatus() const;
    static bool publicDistributionReady() { return true; }

    QString collectorState() const;
    QVariantList captureAdapters() const { return m_captureAdapters; }
    QVariantMap adapterInfo() const { return m_adapterInfo.toVariantMap(); }
    QVariantMap protocolProfile() const { return m_capture->protocolProfile(); }
    /// The Collector says no profile fits because this region is not supported at all
    /// (繁中服 / 国际服 without a template), not because a supported region was patched.
    /// Calibration never starts by itself then, so the interface says "region", not
    /// "version", and points at 新区服采证 (owner, 2026-11-20).
    bool regionUnsupported() const;
    bool protocolProfileStale() const { return m_capture->profileStale(); }
    QVariantMap npcapInfo() const;
    QVariantMap gameInfo() const;
    QString oodleMode() const;
    bool readsGameExecutable() const;
    QVariantList collectorWarnings() const;
    bool parserStatsAvailable() const;
    QVariantMap captureCounters() const;

    /// Where the next export goes when the interactive file chooser is
    /// suppressed. Set by main() from --export-target so a test or a
    /// screenshot run never blocks on a modal dialog.
    void setExportTargetOverride(const QString &directory);
    QString exportTargetOverride() const;
    /// What a diagnostics report says about this Desktop: main() supplies the
    /// main window's renderer through ExportController::describeDesktop().
    void setDiagnosticsDesktopState(std::function<QJsonObject()> provider);

    // -- CaptureValidationController::Host ----------------------------------
    bool formalCapturing() const override { return capturing(); }
    QString captureProfileStatus() const override;
    void applyFormalCaptureStatus(const QVariantMap &capture) override;
    quint64 formalCaptureRevision() const override;

    Q_INVOKABLE QString feedbackEmail() const;
    Q_INVOKABLE bool openFeedbackEmail() const;

public Q_SLOTS:
    // Also the two Host members QML calls directly.
    void refreshStatus() override;
    void showToast(const QString &message) override;

    void navigate(int page);
    void setThemeMode(const QString &mode);
    void toggleTheme();
    void setUiScale(int percent);
    void setTrendMode(const QString &mode);
    void setTrendWindowDays(int days);

    void refreshAll();
    void refreshCaptureValidation();
    void refreshDashboard();
    /// 重试 on the overview, 设置 › 成就 and the first-start guide: the overview read again and
    /// every region whose achievement read failed (StatisticsController::retryDashboard), and
    /// the trend. A missing database identity also needs another GetStatus.
    void retryDashboard();
    void refreshTrend();
    void refreshCaptureSettings();

    void toggleCapture();
    void retryFailedCapture();
    /// 玩家显式开始/停止元数据采证，不启动正式记录、不切换维护者模式。
    void toggleTemplateObservation();
    /// 下一轮玩家采证是否为「角色识别」：只影响之后开始的一轮，进行中的一轮以采集器状态为准。
    void setTemplateObservationIdentity(bool identity);
    void addTemplateObservationMarker(const QString &marker);
    void setCaptureAdapterId(const QString &adapterId);
    void addCaptureValidationMarker(const QString &marker);
    void openCaptureValidationFolder();
    /// Write one $defs/CaptureSettings field through UpdateCaptureSettings.
    /// Network consent is sent immediately and confirmed separately. Other
    /// edits are debounced so dragging a spin box does not send every step.
    void updateCaptureSetting(const QString &key, const QVariant &value);
    /// Clear the saved adapter selection without interrupting the current capture.
    void resetCaptureAdapterPreference();
    /// Re-read the game process facts and the protocol profile status from the
    /// Collector, and report what came back rather than claiming a rescan.
    void rescanGame();
    /// Re-enumerate the adapters through ListCaptureAdapters.
    void rescanAdapters();
    /// Write the Collector's sanitized diagnostics report to a real file.
    void exportDiagnosticsReport();

    void selectRun(const QVariantMap &run);
    void clearSelection();
    /// Load $defs/RunEventEntry rows for the current selection.
    void refreshRunEvents();
    /// Read the selected run's revisions again (修改记录's 重试 after a failed read).
    void reloadSelectedRunRevisions();

    /// Write or clear one run's 心得. An empty \a text deletes it.
    void saveReflection(const QString &runId, const QString &mood, const QString &text,
                        const QString &draftToken = {});
    /// Re-read GetReflectionSummary.
    void refreshReflections();
    /// Show \a run on the history page with its detail panel open. Unlike
    /// selectRun() this never toggles the selection off: it is the dashboard's
    /// "open this reflection" jump, which always has to land somewhere.
    void openHistoryForRun(const QVariantMap &run);

    void setHistoryFilter(const QVariantMap &filter);
    void resetHistoryFilter();
    void setHistoryRunChecked(const QVariantMap &run, bool checked);
    void setCurrentHistoryPageChecked(bool checked);
    /// 勾选全部: every record the history filter matches, across pages.
    void checkAllMatchingHistoryRuns();
    /// Drops a 勾选全部 read still on its way, so a dialog asking about the ticks is not
    /// answered for a selection that grows under it (audit 2026-11-20, K3-1).
    void cancelHistoryCheckAll();
    void clearCheckedHistoryRuns();
    void mutateCheckedHistoryRuns(const QString &action, const QString &reason);
    /// 改到角色: files the checked rows under \a profileId, or under no profile for 0,
    /// through the same batch path, feedback and refresh as mutateCheckedHistoryRuns.
    void assignCheckedHistoryRunsToProfile(int profileId, const QString &reason);
    void confirmHistoryFilterChange(bool apply);
    void refreshHistoryRetentionSettings();
    void updateHistoryRetentionSettings(int days);
    void retryHistoryImageCleanup();
    /// Jump to the history page pre-filtered by one duty or one job.
    void showHistoryForContent(const QVariant &contentId, const QString &region = {});
    void showHistoryForJob(const QVariant &jobId);
    /// The completed runs behind one segment of a composition chart: \a constraint
    /// is the bucket's `history_filter` (DungeonStatsModel::categoryBreakdown).
    void showHistoryForCompletions(const QVariantMap &constraint);
    /// The runs behind one segment of the role chart: \a constraint is the
    /// entry's `history_filter` (JobStatsModel::roleBreakdown).
    void showHistoryForJobs(const QVariantMap &constraint);

    void createManualRun(const QVariantMap &fields, const QString &reason);
    void correctSelectedRun(const QVariantMap &changes, const QString &reason,
                            const QString &runId = QString(), int expectedRevision = -1);
    /// The 原因 dialog's actions name the run and the revision it was opened for;
    /// another selected record is refused and that revision is what is sent
    /// (review L1-3, HistoryController).
    void softDeleteSelectedRun(const QString &reason, const QString &runId = QString(),
                               int expectedRevision = -1);
    void restoreSelectedRun(const QString &reason, const QString &runId = QString(),
                            int expectedRevision = -1);
    /// Undo the newest revision of the selected run through UndoRevision.
    void undoSelectedRunRevision(const QString &reason, const QString &runId = QString(),
                                 int expectedRevision = -1);
    /// Clear pending_review on the selected run through CorrectRun, which is
    /// what makes the acknowledgement an audited, append-only revision rather
    /// than a silent flag flip.
    void confirmSelectedRunReview(const QString &reason, const QString &runId = QString(),
                                  int expectedRevision = -1);
    /// Write one run's result through CorrectRun and clear pending_review with
    /// it: the program never decides a result, but a human's answer travels the
    /// ordinary audited correction path. \a result is a $defs/Run.result enum
    /// value; \a revision may be -1, in which case the revision carried by the
    /// run's own record is used. A positive jobId supplements a missing job in
    /// that same revision.
    void resolveRunResult(const QString &runId, int revision, const QString &result,
                          const QString &reason, int jobId = 0);
    /// A job-only correction leaves the outcome and its review flag untouched.
    void supplementRunJob(const QString &runId, int revision, int jobId, const QString &reason);
    void updateAchievementBaseline(int goalCount, int baselineCount, const QString &reason);
    /// 角色档案. Each answers with characterProfileSaved (characterProfiles already holds
    /// the reply's list, and the statistics are read again) or characterProfileFailed.
    /// \a identityId above 0 also binds that PENDING identity to the new profile (identity_id),
    /// which moves its runs there and makes the profile current.
    void createCharacterProfile(const QString &region, const QString &displayName, int goalCount,
                                int baselineCount, bool makeCurrent, int identityId = 0);
    void renameCharacterProfile(int profileId, const QString &displayName);
    /// Makes \a profileId the current profile of its region: new runs are filed under it.
    void selectCharacterProfile(int profileId);
    void deleteCharacterProfile(int profileId);
    /// 自动识别角色. Each answers with characterProfileSaved (action "bind", "register",
    /// "ignore", "ask_again" or "forget"; profileId 0 where there is none) or characterProfileFailed,
    /// and the statistics and the history list are read again after a success.
    /// BIND: \a identityId is the character of \a profileId; its runs move there and the
    /// profile becomes current.
    void bindCharacterIdentity(int identityId, int profileId, const QString &displayName = {});
    /// IGNORE: keep no progress for \a identityId and stop asking.
    void ignoreCharacterIdentity(int identityId);
    /// ASK_AGAIN for every IGNORED identity of \a region ("" = every region), one request
    /// after the other; one characterProfileSaved(0, "ask_again") at the end (also when there
    /// was none), or characterProfileFailed at the first refusal.
    void askAgainAboutCharacterIdentities(const QString &region);
    /// UpdateCharacterProfile forget_identities: the characters bound to \a profileId return
    /// to PENDING.
    void forgetCharacterIdentities(int profileId);
    void completeFirstRun();

    void exportCsv();
    void exportJson();
    void backupDatabase();
    /// 数据 → 完整性校验: a read-only CheckDatabaseIntegrity. The outcome lands
    /// in integrityCheckResult; the button is disabled while it runs.
    Q_INVOKABLE void checkDatabaseIntegrity();
    /// Open the folder holding the database in the system file manager.
    void openDatabaseFolder();
    /// Open the Collector's logs folder (新区服采证 › 停止采证，保存文件).
    void openLogsFolder();
    /// Put a text the page composed itself (the 新区服采证 回传说明) on the
    /// clipboard. Only ever called from an explicit click.
    Q_INVOKABLE void copyToClipboard(const QString &text);
    /// Open the Npcap website or the project's issue templates in the system browser.
    Q_INVOKABLE void openNpcapWebsite();
    Q_INVOKABLE void openFeedbackPage();
    /// One GetCaptureStatus, adopted into the collector status: what a
    /// calibration_changed event, or a shared-calibration request that changed
    /// state, costs. Never a run query, a statistics refresh or an announcement.
    void rereadCaptureStatus();
    /// Run one backup per calendar day while 自动备份 is on. main() calls it
    /// once at start-up for interactive runs; from then on the day is checked
    /// again on every successful connection and every hour, so a Desktop that
    /// stays in the tray for days still backs up daily (review OH-5). A no-op
    /// when the switch is off or that day's backup already ran or was tried.
    /// With no Collector connected, or a duty in progress, it waits for the
    /// next check rather than failing and marking the day attempted.
    void runDailyBackupIfDue();

    /// Told by QML that the 本次导随结果 dialog really opened for \a runId; only
    /// then is the run remembered as asked. The dialog silently drops a request
    /// raised while it is already showing another one.
    Q_INVOKABLE void resultConfirmationShown(const QString &runId);
    /// Delivery to the recovery list consumed this automatic offer without
    /// opening an editor. Keeps the result pending and advances on the next turn.
    Q_INVOKABLE void resultConfirmationDeferred(const QString &runId);
    /// Told by QML that the dialog closed, however it closed. Any question that
    /// was raised while it was busy is asked now.
    Q_INVOKABLE void resultConfirmationClosed();

    /// The same hand-shake for the 心得 prompt (review OH-6): told by QML that
    /// the dialog really opened for \a runId's prompt. Only then is the run
    /// remembered as prompted; a prompt the busy dialog dropped stays queued.
    Q_INVOKABLE void reflectionPromptShown(const QString &runId);
    /// The recovery list retains the note task while this session stops
    /// automatically offering it. Does not acquire the editor's busy state.
    Q_INVOKABLE void reflectionPromptDeferred(const QString &runId);
    /// Told by QML that the dialog closed, however it closed. A prompt raised
    /// while it was busy is offered now.
    Q_INVOKABLE void reflectionPromptClosed();
    /// Read the dashboard once more for the result popup and answer with
    /// \ref goalProgressRead. The read is sent now, so its answer counts every
    /// run that already counted when it was called - unlike a dashboard reply
    /// that was requested earlier and merely arrives later (review L2-1).
    Q_INVOKABLE void readGoalProgress(const QString &runId, const QString &region = {});
    Q_INVOKABLE void refreshAchievementRegions() { m_statistics->refreshAchievementRegions(); }

Q_SIGNALS:
    void currentPageChanged();
    void themeChanged();
    void maintainerToolsChanged();
    void uiScaleChanged();
    void backendChanged();
    void statusChanged();
    void currentRunChanged();
    void dashboardChanged();
    void dashboardLoadStateChanged();
    void achievementSettingsLoadedChanged();
    void baselineSavingChanged();
    void runMovesSettlingChanged();
    void trendChanged();
    void selectionChanged();
    void runEventsChanged();
    void optionsChanged();
    void recentDutiesChanged();
    void historyFilterChanged();
    /// The 显示时区 changed on this side (DisplayTimeZone::notifier()): pages that
    /// turned picked days into UTC instants compute them again.
    void displayTimeZoneChanged();
    void displayTimeZoneRefusedChanged();
    /// The Collector acknowledged the 显示时区 (DisplayTimeZoneSync::applied): what it
    /// computed in days - the history calendar, the history_date order - is read again.
    void displayTimeZoneApplied();
    void checkedHistoryRunsChanged();
    void historyBatchChanged();
    void historyRegionMigrationChanged();
    void historyMigrationReadyChanged();
    void historyFilterConfirmationChanged();
    void historyRetentionChanged();
    void historyImageCleanupChanged();
    /// Once per disconnected episode; see \ref serviceUnavailableMessage.
    void serviceUnavailable();
    void toastChanged();
    void firstRunChanged();
    void adaptersChanged();
    void validationChanged();
    void captureAdapterIdChanged();
    void captureSettingsChanged();
    void integrityCheckChanged();
    void backupRunningChanged();
    void tick();
    void captureHealthTextChanged();
    /// The interface language changed: dutyCatalogOptions and battleJobOptions
    /// carry names in the new language.
    void catalogOptionsChanged();
    /// A mutation was refused. \a kind names the request the way
    /// mutationSucceeded does ("create", "correct", "delete", "restore", "undo",
    /// "review", "supplement_job"), or "baseline" / "validation" for the two
    /// requests that are not about a run; \a runId is the run it was for, empty
    /// for a creation or a request about no run. A dialog takes only the refusal
    /// of the request it sent itself (review DT3-X1). \a neverSent is true when
    /// the request never reached the Collector, so it cannot have been applied
    /// (BackendReply::neverSent; set for 新增 / 修正, review V4-1).
    /// \a uncertain flags a lost response independently of the displayed error code.
    void mutationFailed(const QString &code, const QString &message, const QString &kind,
                        const QString &runId, bool neverSent = false, bool uncertain = false);
    /// Emitted once a mutation is accepted. \a kind is "create", "correct",
    /// "delete", "restore", "undo" or "review"; "review" covers both 确认已复核
    /// and the 本次导随结果 answer, which travel the same audited CorrectRun
    /// path. Dialogs stay open until this arrives, so a refusal can be shown in
    /// the dialog instead of only in a toast.
    void mutationSucceeded(const QString &kind, const QString &runId, int revision,
                           const QString &auditEventId);
    /// UpdateAchievementBaseline refusals, so the settings card can show the
    /// Collector's own Chinese message next to the field instead of only in a
    /// toast that scrolls away.
    void baselineFailed(const QString &code, const QString &message);
    /// UpdateAchievementBaseline was accepted: \a goal and \a baseline are what the
    /// Collector stored. The first-run guide closes on it, and only then marks the
    /// first run complete (audit 2026-10-03, DT6-X1).
    void baselineSaved(int goal, int baseline);
    /// Presentation-only milestone from the statistics snapshot observer.
    void achievementMilestoneReached(int completedLaps);
    void regionalAchievementMilestoneReached(const QString &region, int completedLaps);
    void recordRegionChanged();
    void baselineRegionChanged();
    void characterProfilesChanged();
    void baselineProfileIdChanged();
    void characterProfileSavingChanged();
    void characterIdentitiesChanged();
    /// A profile change was accepted. \a action: "create", "rename", "select", "delete",
    /// "bind", "register", "ignore", "ask_again" or "forget".
    void characterProfileSaved(int profileId, const QString &action);
    /// A profile change was refused or went unanswered; \a message is the Collector's
    /// sentence in the interface language.
    void characterProfileFailed(const QString &action, const QString &code, const QString &message);

    void reflectionsChanged();
    /// \a cleared is true when the text was empty and the reflection was removed.
    void reflectionSaved(const QString &runId, bool cleared);
    void reflectionFailed(const QString &code, const QString &message);
    /// A run just finished and has no 心得 yet; the QML opens the dialog and
    /// acknowledges through \ref reflectionPromptShown. Only while 通关后弹出心得
    /// 窗口 is on; a run is raised again only after a busy dialog closed
    /// without acknowledging it, and never once it was acknowledged.
    void reflectionPromptRequested(const QVariantMap &run);
    /// A mentor duty just finished without an observed result (a CN duty that
    /// ends without the clear signal, docs/protocol-profile-format.md §12), so
    /// only the player knows whether it was a 通关. Emitted at most once per
    /// run_id, only for runs that ended during this session and only while
    /// 结束后询问本次结果 is on.
    void resultConfirmationRequested(const QVariantMap &run);
    /// The read asked for by \ref readGoalProgress has answered; on success
    /// \ref dashboard already holds what it returned.
    void goalProgressRead(const QString &runId, bool ok);
    /// The Collector's own revision for \a runId moved on - because a live
    /// run_updated said so, or because a CorrectRun hit ERR_REVISION_CONFLICT
    /// and the fresh number was read back. Open forms keep their own baseline;
    /// adopting this number alone would bypass their conflict checks.
    void runRevisionChanged(const QString &runId, int revision);

private:
    // Constructor steps, called once and in this order (a signal's slots run in the
    // order they were connected, so the order is part of the behaviour).
    /// The daily backup, the clean-up of purged runs' images and the 显示时区 sync.
    void wireHousekeeping();
    /// What a finished run asks of the window: reads, prompts and announcements.
    void wireRunCompletion();
    /// The recovery journal changing database scope, and its queued prompts.
    void wireRecovery();
    /// The statistics float: its tables, region and attempts.
    void wireStatisticsOverlay();
    /// Capture validation, automatic recording, the game choice and the status sections they read.
    void wireCapture();
    /// 本机校准 and 共享校准 following the capture status.
    void wireCalibration();
    /// 检查新版本, 下载安装包 and 立即安装 (UpdateController).
    void wireUpdates();
    /// Announcements and online speech: the backend, toasts and the tts-cache folder.
    void wireSpeech();
    /// Candidate review sharing the capture settings with the window.
    void wireCandidateReview();
    /// The one validationChanged notifier for the capture projection.
    void wireValidation();
    /// Export, backup and the integrity check.
    void wireExport();
    /// The dashboard, achievements, baseline and character profiles.
    void wireStatistics();
    /// The history page: mutations, batches, filters and the export's view of them.
    void wireHistory();
    /// The theme and first-run state from the settings, and a settings save that failed.
    void initAppearance();
    /// The pipe to the Collector: connecting, losing it, and live events.
    void wireServiceConnection();
    void subscribeLiveEvents();
    void reportLiveEventsUnavailable();
    /// The supervisor of our own Collector child: restarts, refusals and takeovers.
    void wireCollectorSupervision();
    /// IBackend::connectionChanged: a connection, its loss, or another failed reconnect.
    void onBackendConnectionChanged();
    /// One failed connect, as the supervisor of our own Collector counts it: start our
    /// child, or after \ref kReusedTakeoverAttempts take the serve lease over.
    void superviseFailedConnect();
    /// What nothing is known about without a connection: cleared once per disconnection.
    void clearForDisconnect();

    void applySystemTheme();

    void handleLiveEvent(const QVariantMap &event);
    /// What a stats_invalidated event refreshes: statistics, trend, reflections, recovery,
    /// the history list and the per-duty / per-job tables.
    void refreshAfterStatsInvalidated();
    /// Until a region is picked by hand, the record region is the one that holds records:
    /// that region when there is one, every region when there are several, and the
    /// interface language's region only while nothing is recorded at all. A round with a
    /// failed read shows every region and is tried again (\a attempt counts the tries).
    void probeRecordedRegions(int attempt = 0);
    void invalidateRecordedRegions();
    void applyDefaultRecordRegion();
    /// Adopt one accepted SetRunReflection response: selection, list, summary
    /// and the toast that says which of the two things just happened.
    void applySavedReflection(const QString &runId, const QVariantMap &payload,
                              bool cleared, const QString &draftToken);
    /// True when \a event was published before this Desktop started: a replay
    /// of something the window that was open then already saw.
    bool emittedBeforeThisSession(const QVariantMap &event) const;
    /// Adopt \a capture as the collector status's capture snapshot from an
    /// answer to a request, and remember when: a status event published before
    /// that is older than it (see handleLiveEvent).
    void adoptCaptureAnswer(const QJsonObject &capture);
    /// 同连接晚到的回应仍可更新下载等信息，但捕获事实须保留较新的观察。
    void adoptCollectorAnswer(const QVariantMap &payload, quint64 captureRevision, quint64 statusSequence);
    void readCaptureSettings(bool preserveWriteError);
    /// Template values a real announcement would use right now. \a run is the
    /// run the announcement is about; its duty name wins over the (possibly
    /// stale) current-run card.
    QVariantMap announcementValues(const QJsonObject &run = {}) const;
    void announceState(const QString &state, const QJsonObject &run, bool matchFromServer,
                       int matchOffer = 0);
    /// The terminal line for one announcement kind with no counts in it, used
    /// when the dashboard read that would have supplied them failed outright.
    static QString numberlessAnnouncement(const QString &kind);
    /// Adopt the revision a run_created / run_updated / run_finished event
    /// carries into whichever held record is about the same run.
    void adoptRunRevisionFromEvent(const QJsonObject &run);
    /// Speak the terminal line for \a state. Called from run_finished only,
    /// after the dashboard has been re-read, so {progress} is this run's number.
    /// \a numbersKnown false (that re-read failed) keeps an earlier snapshot when
    /// \a snapshotUsable; the line omits counts when no snapshot was ever read, and
    /// when the connection that asked was replaced before the answer, since then
    /// no number counts the run just announced (audit 2026-12-06, I1-1).
    void announceFinished(const QString &state, const QJsonObject &run, bool numbersKnown,
                          bool snapshotUsable);
    /// GetDashboardStats, calling \a then with the reply's own ok once it has
    /// been adopted. A failed read keeps the previous snapshot: the cards are
    /// a moment out of date rather than blanked.
    void requestDashboard(std::function<void(bool ok)> then);
    void refreshCaptureDetail();
    void refreshCurrentRun();
    /// The GetStatus half of refreshStatus(): one read of the Collector status,
    /// adopted as every status is. 下载并安装 re-reads it while a download runs.
    void readCollectorStatus();
    enum class IdentityRead : quint8 { Normal, Failed, Retrying };
    void setIdentityRead(IdentityRead state);
    void finishIdentityRead(quint64 generation, quint64 connection, const QString &path);
    /// Withhold update actions until the Collector has evaluated the new local profiles/settings.
    bool updateEligibilityPending() const;
    /// A profile, the baseline or 检查新版本 is being changed here: withdraw the offer until a
    /// status read after the change has come back.
    void refreshUpdateEligibility();
    /// stats_invalidated: read the status again behind a fence, withdrawing nothing under way.
    void rereadUpdateEligibility();

    /// True when \a event has not been seen before; remembers it if so.
    /// Bounded: only the most recent ids are kept.
    bool adoptLiveEventOnce(const QVariantMap &event);
    void flushCaptureSettings();
    void sendCaptureSettings(const QJsonObject &changes, const QString &privacyKey = {});

    /// QPointer, not a raw pointer: IpcClient fails every in-flight request
    /// from its own destructor, and those callbacks run while the backend is
    /// already half gone. The QPointer is what makes the "!m_backend" guard in
    /// every callback fire (review finding M-1).
    QPointer<IBackend> m_backend;
    AppSettings *m_settings = nullptr;
    /// Regions with live records in the last complete read of the current database.
    QStringList m_recordedRegions;
    /// A failed read or a change of database invalidates any earlier automatic restriction.
    bool m_recordedRegionsInvalid = false;
    quint64 m_recordedRegionsProbe = 0;
    /// Identity ids belong to a single database. Sessions without settings keep the list in memory.
    QStringList m_dismissedRegistrations;
    QString dismissedRegistrationsKey() const;
    /// Optional borrowed process authority, supplied only by composition.
    QPointer<CollectorProcess> m_collector;
    /// Owns daily attempts and duty deferral; the facade supplies current values only.
    DailyBackupScheduler *m_dailyBackup = nullptr;
    /// m_currentRun holds an answer from this connection. Cleared on
    /// disconnect: until it is read again, a duty may be in progress.
    bool m_currentRunKnown = false;
    // The card can retain the last answer while installation and backup wait for a post-event read.
    bool m_runStateDirty = false;
    quint64 m_currentRunReadGeneration = 0;
    quint64 m_reflectionReadGeneration = 0;
    quint64 m_lastUpdateSequence = 0;
    /// The status adopted last carries an update projection read at or after
    /// m_lastUpdateSequence; the next statusChanged hands it on as fresh.
    bool m_updateStatusFresh = false;
    /// Network switches are sent individually and never replayed across a reconnect.
    QStringList m_pendingPrivacySettings;
    quint64 m_privacyWriteGeneration = 0;
    bool m_privacySaveFailed = false;
    /// The window has been cleared for the current disconnection; a reconnect that
    /// fails again changes nothing more on screen.
    bool m_disconnectAdopted = false;
    /// Failed connects in a row while the Collector state is Reused. At
    /// \ref kReusedTakeoverAttempts the serve lease is taken over, instead of a
    /// new child being launched on every attempt.
    int m_reusedConnectFailures = 0;
    /// One immediate relaunch per Reused episode, for a holder that quit and
    /// removed its serve.pid. Without it an old Collector that never wrote one
    /// would have a child launched at it on every reconnect.
    bool m_reusedVacantRelaunch = false;
    /// How many consecutive failed connects a Reused holder gets before
    /// requestServeLeaseTakeover() is asked. Reached while a serve.pid still
    /// names a holder, and also after the one vacant relaunch above exited on a
    /// lease that something holds without a serve.pid (a Collector still
    /// migrating its database, or an older one). CollectorProcess itself starts
    /// a child again sooner once serve.pid shows the holder has gone.
    static constexpr int kReusedTakeoverAttempts = 4;
    HistoryController *m_history = nullptr;
    HistoryImageCleanupController *m_imageCleanup = nullptr;
    DisplayTimeZoneSync *m_displayZoneSync = nullptr;
    /// Re-announces every property whose text is built here, after a language switch.
    void retranslate();
    QVariantList m_recentDuties;
    StatisticsController *m_statistics = nullptr;
    StatisticsOverlayController *m_statisticsOverlay = nullptr;
    DutyCommunityController *m_dutyCommunity = nullptr;
    MentorPoolController *m_mentorPool = nullptr;
    HistoryColumnsController *m_historyColumns = nullptr;
    RecoveryController *m_recovery = nullptr;
    /// Owns completion order, prompt queues and recovery-context tokens; the
    /// facade only supplies model operations and renders its notification signals.
    RunCompletionCoordinator *m_completion = nullptr;
    /// Namespace adoption accepts only the newest GetStatus issued on the
    /// current connection; an older reply must not reopen another journal.
    quint64 m_recoveryStatusReadGeneration = 0;
    IdentityRead m_identityRead = IdentityRead::Normal;
    quint64 m_captureSettingsEditGeneration = 0;
    quint64 m_recoveryConnectionGeneration = 0;
    TtsService *m_tts = nullptr;
    CaptureValidationController *m_capture = nullptr;
    AutomaticRecordingController *m_recording = nullptr;
    GameSelectionController *m_gameSelection = nullptr;
    ExportController *m_export = nullptr;
    CandidateReviewController *m_candidates = nullptr;
    CalibrationController *m_calibration = nullptr;
    SpeechController *m_speech = nullptr;
    UpdateController *m_update = nullptr;

    QJsonObject m_collectorStatus;
    QJsonObject m_currentRun;
    QJsonObject m_adapterInfo;
    QJsonObject m_reflectionSummary;
    QJsonObject m_captureSettings;
    /// Keys still waiting for the debounce timer to send them.
    QJsonObject m_pendingCaptureSettings;
    /// When the capture snapshot in m_collectorStatus last came from an answer
    /// to a request. A collector_status event published before then describes
    /// an older state - one published while that request was being worked on,
    /// say in the middle of a switch to another game client - and must not
    /// replace the answer.
    QDateTime m_captureAnswerAtUtc;
    QVariantList m_captureAdapters;

    QTimer m_tickTimer;
    QTimer m_toastTimer;
    QTimer m_captureSettingsTimer;

    /// How long a missing connection is waited out before it is reported: long
    /// enough for a Collector starting on a busy login, and for one restart.
    static constexpr int kServiceNoticeMs = 60000;
    /// Running while no connection is up and nothing has been reported yet.
    QTimer m_serviceNoticeTimer;
    QString m_serviceUnavailableMessage;
    quint64 m_serviceNoticeSerial = 0;
    /// Records \a reason and emits serviceUnavailable, unless this episode
    /// was already reported or a connection is up.
    void raiseServiceUnavailable(const QString &reason);
    /// A Collector executable that is not there never emits startRefused.
    void noticeMissingCollector();

    /// event_ids already acted on, and the order they arrived in. The bus
    /// replays up to 64 recent events to every new subscriber without marking
    /// them as replays; event_id is stable across that replay and unique per
    /// event, so it is the only identity that survives both a reconnect and a
    /// restart. Bounded at \ref kSeenEventIdLimit, above the replay window.
    QSet<QString> m_seenEventIds;
    QStringList m_seenEventOrder;
    static constexpr int kSeenEventIdLimit = 256;

    /// Highest live-event sequence adopted so far, a second guard for a
    /// Collector that sends no event_id. Deliberately NOT reset on disconnect,
    /// or every reconnect to the same Collector re-processes its whole replay
    /// window; a restarted Collector sends event_ids this process has never
    /// seen, so its events are adopted and pull this watermark back down.
    qint64 m_lastLiveSequence = -1;
    bool m_liveResyncQueued = false;
    bool m_liveEventsUnavailable = false;
    /// A successful ACK alone does not replenish the retry budget.
    int m_liveSubscriptionAttempts = 0;
    QString m_themeMode = QStringLiteral("system");
    bool m_maintainerToolsVisible = false;
    QString m_toastMessage;
    LiveText m_captureSettingsError;
    int m_currentPage = 0;
    bool m_systemDark = true;
    bool m_firstRun = false;
    bool m_reflectionSaving = false;
    bool m_captureSettingsLoaded = false;
    /// How many UpdateCaptureSettings writes are on the wire. The 2 s
    /// automatic-recording poll returns the Collector's *previous* answer;
    /// adopting it while a write is pending or in flight makes a switch the user
    /// just moved snap back (review finding M-8). A count rather than a flag,
    /// because two debounced writes can overlap and the first reply must not
    /// speak for the second: clearing a flag there let the poll in while a write
    /// was still outstanding (审查第 11 条).
    bool m_syncSessionAdapterOnSave = false;
    int m_captureSettingsWritesInFlight = 0;
    bool m_captureSettingsSupported = true;
    quint64 m_candidateSettingsGeneration = 0;
};

} // namespace mr
