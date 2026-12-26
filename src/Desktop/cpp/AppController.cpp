#include "AppController.h"
#include "workflows/UtcTimestamp.h"

#include "AppSettings.h"
#include "GameNames.h"
#include "CollectorProcess.h"
#include "CollectorText.h"
#include "DutyCatalog.h"
#include "ExportController.h"
#include "Formatters.h"
#include "IBackend.h"
#include "JobCatalog.h"
#include "NoteImageStore.h"
#include "RunListModel.h"
#include "StatsModels.h"
#include "TtsService.h"
#include "workflows/RunCompletionCoordinator.h"
#include "workflows/DailyBackupScheduler.h"
#include "workflows/HistoryImageCleanupController.h"
#include "workflows/DisplayTimeZoneSync.h"
#include "DisplayTimeZone.h"

#include <QDate>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonValue>
#include <QStandardPaths>
#include <QStyleHints>
#include <QSysInfo>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <memory>
#include <utility>

namespace {

constexpr int kToastMs = 3200;
/// How long ordinary settings wait before they are written. Long enough that a
/// spin box being dragged sends one message, short enough to feel immediate.
constexpr int kCaptureSettingsDebounceMs = 400;
constexpr auto kRecordRegionKey = "dashboard/record_region";
/// A recorded-region read that failed is tried again after this long, at most
/// kRecordedRegionsProbeAttempts times in all for one refresh (review 2026-11-20 I1-1).
constexpr int kRecordedRegionsRetryMs = 3000;
constexpr int kRecordedRegionsProbeAttempts = 3;

bool captureRecoveryInProgress(const QJsonObject &capture)
{
    return capture.value(QStringLiteral("path_recovery")).toObject().value(QStringLiteral("state"))
        .toString() == QLatin1String("RECOVERING");
}

/// True once the person has picked a region; an empty saved value is the explicit
/// "all regions" selection.
bool recordRegionPicked(const mr::AppSettings &settings)
{
    return mr::StatisticsController::isRecordRegion(
        settings.value(QLatin1String(kRecordRegionKey), QStringLiteral("AUTO")));
}

/// The region a fresh installation starts on, before anything is recorded: the one the
/// interface language suggests. Region and language are otherwise independent, so existing
/// records decide as soon as they are known (AppController::applyDefaultRecordRegion).
QString preferredRecordRegion(const mr::AppSettings &settings)
{
    if (recordRegionPicked(settings))
        return settings.value(QLatin1String(kRecordRegionKey), QString());

    const auto *language = mr::LanguageManager::instance();
    const QString code = language ? language->code() : mr::LanguageManager::defaultCode();
    if (code == QLatin1String("zh-CN"))
        return QStringLiteral("CN");
    if (code == QLatin1String("zh-TW"))
        return QStringLiteral("TC");
    return QStringLiteral("GLOBAL");
}

bool dutyInProgress(const QString &state)
{
    return state == QLatin1String("MENTOR_MATCHED") || state == QLatin1String("ENTERED_DUTY");
}

/// The keys $defs/UpdateCaptureSettingsRequest accepts. An unknown key is
/// dropped rather than sent into an additionalProperties:false schema, which
/// would be refused outright.
bool isCaptureSettingKey(const QString &key)
{
    static const char *kKeys[] = {"follow_game", "autostart", "adapter_id",
                                  "log_retention_days", "allow_without_profile",
                                  "region_override", "auto_calibration_enabled",
                                  "shared_calibration_enabled", "update_check_enabled",
                                  "character_identification_enabled"};
    return std::ranges::any_of(kKeys, [&key](const char *name) {
        return key == QLatin1String(name);
    });
}

} // namespace

namespace mr {

AppController::AppController(IBackend *backend, AppSettings *settings, QObject *parent,
                             CollectorProcess *collector, TtsService::EngineMode speechEngine,
                             const QDateTime &desktopStartedUtc)
    : QObject(parent)
    , m_backend(backend)
    , m_settings(settings)
    , m_collector(collector)
    , m_history(new HistoryController(backend, this))
    , m_statistics(new StatisticsController(backend, this, settings ? preferredRecordRegion(*settings) : QString()))
    , m_statisticsOverlay(new StatisticsOverlayController(settings, this, {}, desktopStartedUtc))
    , m_dutyCommunity(new DutyCommunityController(backend, this))
    , m_mentorPool(new MentorPoolController(backend, this))
    , m_historyColumns(new HistoryColumnsController(settings, this))
    , m_recovery(new RecoveryController(backend, settings, this))
    , m_tts(new TtsService(settings, this, speechEngine))
{
    wireHousekeeping();
    wireRunCompletion();
    m_capture = new CaptureValidationController(this, this);
    wireRecovery();
    wireStatisticsOverlay();
    wireCapture();
    m_export = new ExportController(this);
    m_export->setBackend(backend);
    m_candidates = new CandidateReviewController(this);
    m_candidates->setSettings(settings);
    m_candidates->setBackend(backend);
    m_calibration = new CalibrationController(this);
    m_calibration->setBackend(backend);
    wireCalibration();
    // 在线语音: the Collector synthesizes, TtsService plays the file it wrote
    // into <dir of database_path>\tts-cache\, and a fallback is one toast.
    m_speech = new SpeechController(this);
    m_speech->setBackend(backend);
    wireUpdates();
    wireSpeech();
    wireCandidateReview();
    wireValidation();
    wireExport();
    wireStatistics();
    wireHistory();
    initAppearance();
    wireServiceConnection();
    wireCollectorSupervision();
    if (m_collector) {
        // Seeded before the first launch: the client may already have reached
        // an existing Collector before this object was built, and our child
        // would then exit on the serve lease without that ever being a fault.
        m_collector->noteBackendConnected(m_backend->isConnected());
        if (!m_backend->isConnected())
            m_collector->start();
    }
    if (!m_backend->isConnected()) {
        m_serviceNoticeTimer.start();
        noticeMissingCollector();
    }
    if (m_backend->isConnected())
        subscribeLiveEvents();

    // A one-second heartbeat drives the "已进行" counter on the dashboard.
    m_tickTimer.setInterval(1000);
    connect(&m_tickTimer, &QTimer::timeout, this, &AppController::tick);
    m_tickTimer.start();

    m_toastTimer.setSingleShot(true);
    connect(&m_toastTimer, &QTimer::timeout, this, [this] {
        m_toastMessage.clear();
        Q_EMIT toastChanged();
    });

    m_captureSettingsTimer.setSingleShot(true);
    m_captureSettingsTimer.setInterval(kCaptureSettingsDebounceMs);
    connect(&m_captureSettingsTimer, &QTimer::timeout,
            this, &AppController::flushCaptureSettings);

    m_history->runs()->setPageSize(10);
    refreshAll();
    // The daily backup is started by main() for interactive runs only, so a
    // screenshot or a test never writes a file behind the user's back.
}

// The constructor's steps. They run in the constructor's order: a signal's slots are
// called in the order they were connected, so that order is part of the behaviour.

void AppController::wireHousekeeping()
{
    m_dailyBackup = new DailyBackupScheduler([this] {
        const QString state = currentRunState();
        return DailyBackupScheduler::Context{
            .enabled = m_settings && m_settings->autoBackup(),
            .lastBackupDate = m_settings ? m_settings->lastAutoBackupDate() : QString(),
            .connected = m_backend && m_backend->isConnected(),
            .runKnown = m_currentRunKnown && !m_runStateDirty,
            .dutyInProgress = dutyInProgress(state),
        };
    }, this);
    connect(m_dailyBackup, &DailyBackupScheduler::backupRequested, this, &AppController::backupDatabase);
    connect(m_dailyBackup, &DailyBackupScheduler::backupRecorded, this, [this](const QString &date) {
        if (m_settings)
            m_settings->setLastAutoBackupDate(date);
    });
    m_imageCleanup = new HistoryImageCleanupController(m_backend, this);
    connect(m_imageCleanup, &HistoryImageCleanupController::changed, this, &AppController::historyImageCleanupChanged);
    connect(m_imageCleanup, &HistoryImageCleanupController::toastRequested, this, &AppController::showToast);
    // 显示时区: the Collector cuts its calendar days in it too. The history list
    // reloads with its calendar once the Collector has the zone; the history page
    // recomputes a picked date range on the change itself (HistoryPage.qml).
    if (DisplayTimeZone *zone = DisplayTimeZone::notifier())
        connect(zone, &DisplayTimeZone::changed, this, &AppController::displayTimeZoneChanged);
    m_displayZoneSync = new DisplayTimeZoneSync(m_backend, this);
    connect(m_displayZoneSync, &DisplayTimeZoneSync::refusedChanged, this,
            &AppController::displayTimeZoneRefusedChanged);
    connect(m_displayZoneSync, &DisplayTimeZoneSync::applied, this, [this] {
        m_history->runs()->reload();
        m_statistics->refreshTrendCalendar();
        Q_EMIT displayTimeZoneApplied();
    });
}

void AppController::wireRunCompletion()
{
    m_completion = new RunCompletionCoordinator({
        .refreshHistory = [this] { m_history->runs()->reload(); },
        .refreshCurrentRun = [this] { refreshCurrentRun(); },
        .refreshReflections = [this] { refreshReflections(); },
        .refreshRecovery = [this] { m_recovery->refresh(); },
        .adoptRunRevision = [this](const QJsonObject &run) { adoptRunRevisionFromEvent(run); },
        .requestDashboard = [this](RunCompletionCoordinator::DashboardDone done) {
            requestDashboard(std::move(done));
        },
        .requestRegionalAchievement = [this](const QString &region, RunCompletionCoordinator::DashboardDone done) {
            m_statistics->requestRegionalAchievement(region, std::move(done));
        },
        .databaseKey = [this] { return m_recovery->databaseKey(); },
        .identityVerified = [this] { return m_recovery->identityVerified(); },
        .reflectionPromptEnabled = [this] { return !m_settings || m_settings->reflectPrompt(); },
        .resultPromptEnabled = [this] { return !m_settings || m_settings->confirmPrompt(); },
        .offerRecovery = [this](const QVariantMap &run, const QString &kind) { m_recovery->offer(run, kind); },
    }, this);
    connect(m_completion, &RunCompletionCoordinator::reflectionPromptRequested,
            this, &AppController::reflectionPromptRequested);
    connect(m_completion, &RunCompletionCoordinator::resultConfirmationRequested,
            this, &AppController::resultConfirmationRequested);
    connect(m_completion, &RunCompletionCoordinator::announcementRequested,
            this, &AppController::announceFinished);
}

void AppController::wireRecovery()
{
    connect(m_recovery, &RecoveryController::scopeChanged, this, [this] {
        // Legacy global ids cannot be attributed to a particular database.
        m_dismissedRegistrations = m_settings
            ? m_settings->value(dismissedRegistrationsKey(), QString()).split(QLatin1Char(','), Qt::SkipEmptyParts)
            : QStringList{};
        Q_EMIT characterIdentitiesChanged();
    });
    connect(m_recovery, &RecoveryController::scopeChanging, this, [this] {
        // QML closes the old editor before the recovery journal changes.
        // Its close callbacks must not re-offer a queued run from that scope.
        m_completion->invalidateContext(true);
        // Only an established database being replaced emits scopeChanging.
        // A named profile belongs to that database, even when the new
        // database uses the same number in the same region.
        m_statistics->setBaselineProfileId(0);
        // A reconnect may already have requested a summary under the previous
        // key. Replace that request once the new key has actually been installed.
        invalidateRecordedRegions();
        connect(m_recovery, &RecoveryController::scopeChanged, this, [this] {
            refreshReflections();
            applyDefaultRecordRegion();
            probeRecordedRegions();
        }, Qt::SingleShotConnection);
        if (!m_reflectionSummary.isEmpty()) {
            m_reflectionSummary = {};
            Q_EMIT reflectionsChanged();
        }
        m_history->invalidateDatabaseScope();
    });
    connect(m_recovery, &RecoveryController::promptReady, this,
            [this](const QVariantMap &run, const QString &kind) {
        const QJsonObject record = QJsonObject::fromVariantMap(run);
        if (kind == QLatin1String("reflection"))
            m_completion->offerReflection(record);
        else if (kind == QLatin1String("result"))
            m_completion->offerResult(QStringLiteral("UNKNOWN_FINAL_STATE"), record);
    });
}

void AppController::wireStatisticsOverlay()
{
    connect(m_statisticsOverlay, &StatisticsOverlayController::opened, this, [this] {
        m_statistics->dungeons()->reload();
        m_statistics->jobs()->reload();
    });
    m_statisticsOverlay->setRecordRegion(m_statistics->recordRegion());
    m_statisticsOverlay->setBackend(m_backend);
    // After a dashboard read that answered, not on every dashboardChanged: a
    // region pick or a regional read changes no attempt (review I2-4).
    connect(m_statistics, &StatisticsController::dashboardRequestFinished, m_statisticsOverlay, [this](bool ok) {
        if (ok)
            m_statisticsOverlay->refreshAttempts();
    });
}

void AppController::wireCapture()
{
    m_capture->setBackend(m_backend);
    m_recording = new AutomaticRecordingController(m_backend, this);
    connect(m_capture, &CaptureValidationController::metadataOwnershipChanged,
            m_recording, &AutomaticRecordingController::setUserObservation);
    m_gameSelection = new GameSelectionController(m_backend, this);
    connect(this, &AppController::statusChanged, this,
            [this] { m_gameSelection->observe(captureStatus()); });
    // The poll's whole status: Npcap and the game belong to the same snapshot as
    // the capture that follows, or a repaired Npcap keeps reading as missing
    // until some other status read (review K2-1).
    connect(m_recording, &AutomaticRecordingController::statusSectionsRead,
            this, [this](const QVariantMap &sections, quint64 sequence) {
        for (auto it = sections.cbegin(); it != sections.cend(); ++it) {
            if (it.key() == QLatin1String("update")) {
                if (sequence < m_lastUpdateSequence)
                    continue;
                m_lastUpdateSequence = sequence;
                m_updateStatusFresh = true;
            }
            m_collectorStatus.insert(it.key(), QJsonValue::fromVariant(it.value()));
        }
    });
    connect(m_recording, &AutomaticRecordingController::captureObserved,
            this, [this](const QVariantMap &capture) {
        m_collectorStatus.insert(QStringLiteral("capture"), QJsonObject::fromVariantMap(capture));
        m_captureAnswerAtUtc = QDateTime::currentDateTimeUtc();
        Q_EMIT statusChanged();
    });
    connect(m_gameSelection, &GameSelectionController::selected, this,
            [this](const QVariantMap &capture) {
        adoptCaptureAnswer(QJsonObject::fromVariantMap(capture));
        m_recording->refresh();
    });
    connect(m_recording, &AutomaticRecordingController::settingsConfirmed, this,
            [this](const QVariantMap &settings) {
        // A confirmation of what the Collector had when the poll asked, two
        // seconds ago. Adopting it while the user's own edit is still waiting
        // out the debounce, or is on the wire, snaps the switch back.
        if (!m_pendingCaptureSettings.isEmpty() || m_captureSettingsTimer.isActive()
            || m_captureSettingsWritesInFlight > 0) {
            return;
        }
        m_captureSettings = QJsonObject::fromVariantMap(settings);
        m_captureSettingsLoaded = true;
        Q_EMIT captureSettingsChanged();
    });
}

void AppController::wireCalibration()
{
    // Every capture status this object adopts - poll, event or reply - lands
    // in m_collectorStatus and emits statusChanged, so calibration is read from
    // one place and cannot go stale behind a single path.
    connect(this, &AppController::statusChanged, this,
            [this] { m_calibration->refreshFromCaptureStatus(captureStatus()); });
    // Recording polls enter the same statusChanged path as every other accepted capture.
    connect(m_calibration, &CalibrationController::confirmed, this,
            [this](const QString &, bool) {
        // The Collector has written and bound the profile; the projection the
        // user sees next must come from it, not from this optimism.
        refreshStatus();
        if (m_recording)
            m_recording->refresh();
    });
    // 重新校准 stopped the profile that was recording; which profile is in force now, and
    // whether the calibration card comes back, are the Collector's to say.
    connect(m_calibration, &CalibrationController::refreshRequested, this,
            &AppController::rereadCaptureStatus);
    // 共享校准: every answer is a toast, and a request that changed shared state is
    // followed by one capture-status read so the card does not wait for the next poll.
    connect(m_calibration->shared(), &SharedCalibrationController::notice, this,
            [this](const QString &message) { showToast(message); });
    connect(m_calibration->shared(), &SharedCalibrationController::refreshRequested, this,
            &AppController::rereadCaptureStatus);
}

void AppController::wireUpdates()
{
    // 检查新版本: the Collector decides whether one exists and names the page it
    // lives on; this object shows that decision and acts only on a click. It
    // rides the same single status adoption path as calibration, so it cannot go
    // stale behind one of them.
    m_update = new UpdateController(this);
    m_update->setSettings(m_settings);
    // The requests it sends: CheckUpdateNow (检查更新, outside the daily throttle,
    // still behind the setting and the kill switch), StartUpdateDownload and
    // CancelUpdateDownload (下载并安装 / 取消, docs/privacy-boundary.md §8.6).
    m_update->setBackend(m_backend);
    // Launching the installer exits the application. A shared-calibration
    // write must hold that action too, without cancelling unrelated downloads.
    connect(this, &AppController::captureSettingsChanged, this, [this] {
        m_update->setPrivacySettingsPending(!m_pendingPrivacySettings.isEmpty()
                                            || (m_privacySaveFailed && !m_captureSettingsLoaded));
    });
    connect(this, &AppController::statusChanged, this, [this] {
        if (updateEligibilityPending())
            return;
        // A status read sent after the last fence ends the wait stats_invalidated began.
        if (std::exchange(m_updateStatusFresh, false))
            m_update->refreshFromFreshStatus(collectorStatus());
        else
            m_update->refreshFromStatus(collectorStatus());
    });
    connect(m_update, &UpdateController::toastRequested, this, &AppController::showToast);
    // 下载并安装: while the download runs, its progress comes from the status
    // read every other part of the window uses. Manual checks and download
    // replies update that same status ahead of any older poll still in flight.
    connect(m_update, &UpdateController::statusRefreshRequested, this,
            &AppController::readCollectorStatus);
    connect(m_update, &UpdateController::updateAnswered, this, [this](const QVariantMap &update) {
        if (m_collectorStatus.isEmpty())
            return;
        m_lastUpdateSequence = m_recording->nextStatusSequence();
        m_collectorStatus.insert(QStringLiteral("update"), QJsonObject::fromVariantMap(update));
        Q_EMIT statusChanged();
    });
    // 立即安装 waits for a run to end: matched or in the duty is a run in
    // progress, and until the current run has been read it is not known.
    m_update->setRunProbe([this]() -> std::optional<bool> {
        if (!backendConnected())
            return std::nullopt;
        if (!m_currentRunKnown || m_runStateDirty) {
            refreshCurrentRun();
            return std::nullopt;
        }
        return dutyInProgress(currentRunState());
    });
    m_update->setErrorFormatter(
        [this](const QString &message, const QString &code) { return errorText(message, code); });
    // The mock's "installer" is a text file it wrote itself: a mock run starts
    // no program, whatever 立即安装's checks find. Every other backend keeps
    // the shell, which UpdateController starts with.
    if (usingMockData())
        m_update->setInstallerLauncher([](const QString &) { return false; });
}

void AppController::wireSpeech()
{
    m_tts->setBackend(m_backend);
    m_tts->setSpeech(m_speech);
    connect(m_tts, &TtsService::toastRequested, this, &AppController::showToast);
    connect(this, &AppController::statusChanged, this, [this] {
        // One failed GetStatus on a live pipe does not move the data directory.
        const QString path = m_collectorStatus.value(QStringLiteral("database_path")).toString();
        if (!path.isEmpty() || !m_backend || !m_backend->isConnected())
            m_tts->setCollectorDatabasePath(path);
    });
}

void AppController::wireCandidateReview()
{
    connect(m_candidates, &CandidateReviewController::captureSettingsApplied, this,
            [this](const QVariantMap &settings) {
        ++m_candidateSettingsGeneration;
        m_captureSettings = QJsonObject::fromVariantMap(settings);
        m_captureSettingsLoaded = true;
        m_captureSettingsSupported = true;
        m_captureSettingsError.clear();
        Q_EMIT captureSettingsChanged();
    });
    connect(this, &AppController::captureSettingsChanged, m_candidates, [this] {
        if (m_captureSettingsLoaded)
            m_candidates->adoptCaptureSettings(captureSettings());
    });
    connect(m_candidates, &CandidateReviewController::captureSettingsRefreshRequested,
            this, &AppController::refreshCaptureSettings);
    connect(m_candidates, &CandidateReviewController::captureStatusRefreshRequested,
            this, &AppController::rereadCaptureStatus);
}

void AppController::wireValidation()
{
    // QML and the tray consume the unified capture projection through
    // validationChanged, but it depends on both validation and formal capture
    // state, so every formal status mutation is forwarded to the same notifier.
    // A stop can finish after the preference save. Apply the confirmed default once both settle.
    connect(this, &AppController::validationChanged, this, [this] {
        if (m_syncSessionAdapterOnSave && !captureSettingsPending() && !captureCommandBusy() && !validationActive())
            setCaptureAdapterId(m_captureSettings.value(QStringLiteral("adapter_id")).toString());
    });
    connect(this, &AppController::statusChanged,
            this, &AppController::validationChanged);
    connect(this, &AppController::captureSettingsChanged,
            this, &AppController::validationChanged);
    connect(m_capture, &CaptureValidationController::changed,
            this, &AppController::validationChanged);
    connect(m_capture, &CaptureValidationController::changed, this,
            [this] { m_recording->setRegionUnsupported(regionUnsupported()); });
    connect(m_capture, &CaptureValidationController::mutationFailed, this,
            [this](const QString &code, const QString &message) {
        Q_EMIT mutationFailed(code, message, QStringLiteral("validation"), QString());
    });
}

void AppController::wireExport()
{
    connect(m_export, &ExportController::toastRequested,
            this, &AppController::showToast);
    connect(m_export, &ExportController::integrityCheckChanged,
            this, &AppController::integrityCheckChanged);
    connect(m_export, &ExportController::backupRunningChanged,
            this, &AppController::backupRunningChanged);
    connect(m_export, &ExportController::backupSucceeded, m_dailyBackup, &DailyBackupScheduler::recordSuccess);
}

void AppController::wireStatistics()
{
    connect(m_statistics, &StatisticsController::dashboardChanged, this, &AppController::dashboardChanged);
    connect(m_statistics, &StatisticsController::achievementMilestoneReached,
            this, &AppController::achievementMilestoneReached);
    connect(m_statistics, &StatisticsController::regionalAchievementMilestoneReached,
            this, &AppController::regionalAchievementMilestoneReached);
    connect(m_statistics, &StatisticsController::recordRegionChanged, this, [this] {
        m_statisticsOverlay->setRecordRegion(m_statistics->recordRegion());
        Q_EMIT recordRegionChanged();
    });
    connect(m_statistics, &StatisticsController::baselineRegionChanged, this, &AppController::baselineRegionChanged);
    connect(this, &AppController::statusChanged, this, &AppController::captureHealthTextChanged);
    connect(m_recording, &AutomaticRecordingController::changed, this, &AppController::captureHealthTextChanged);
    onLanguageChanged(this, [this] {
        applyDefaultRecordRegion();
        retranslate();
    });
    connect(m_statistics, &StatisticsController::achievementSettingsLoadedChanged, this,
            &AppController::achievementSettingsLoadedChanged);
    connect(m_statistics, &StatisticsController::trendChanged, this, &AppController::trendChanged);
    connect(m_statistics, &StatisticsController::dashboardLoadStateChanged, this,
            &AppController::dashboardLoadStateChanged);
    connect(m_statistics, &StatisticsController::optionsChanged, this, &AppController::optionsChanged);
    connect(m_statistics, &StatisticsController::baselineFailed, this, &AppController::baselineFailed);
    connect(m_statistics, &StatisticsController::baselineSavingChanged, this,
            &AppController::refreshUpdateEligibility);
    connect(m_statistics, &StatisticsController::baselineSavingChanged, this,
            &AppController::baselineSavingChanged);
    connect(m_statistics, &StatisticsController::runMovesSettlingChanged, this,
            &AppController::runMovesSettlingChanged);
    connect(m_statistics, &StatisticsController::baselineSaved, this, &AppController::baselineSaved);
    connect(m_statistics, &StatisticsController::mutationFailed, this,
            [this](const QString &code, const QString &message) {
        Q_EMIT mutationFailed(code, message, QStringLiteral("baseline"), QString());
    });
    connect(m_statistics, &StatisticsController::toastRequested, this, &AppController::showToast);
    connect(m_statistics, &StatisticsController::characterProfilesChanged, this,
            &AppController::characterProfilesChanged);
    connect(m_statistics, &StatisticsController::baselineProfileIdChanged, this,
            &AppController::baselineProfileIdChanged);
    connect(m_statistics, &StatisticsController::characterProfileSavingChanged, this,
            &AppController::refreshUpdateEligibility);
    connect(m_statistics, &StatisticsController::characterProfileSavingChanged, this,
            &AppController::characterProfileSavingChanged);
    connect(m_statistics, &StatisticsController::characterProfileFailed, this,
            [this](const QString &action, const QString &code, const QString &message) {
        Q_EMIT characterProfileFailed(action, code, message);
        // A refusal of an identity answer usually means the lists here are out of date (the
        // identity is gone or already bound): read them again, or every retry fails alike.
        static const QStringList kStaleAware{QStringLiteral("bind"), QStringLiteral("ignore"),
                                             QStringLiteral("ask_again"), QStringLiteral("forget"),
                                             QStringLiteral("create"), QStringLiteral("register")};
        if (kStaleAware.contains(action)
            && (code == QLatin1String("ERR_NOT_FOUND") || code == QLatin1String("ERR_BAD_REQUEST")))
            refreshAfterStatsInvalidated();
    });
    connect(m_statistics, &StatisticsController::characterIdentitiesChanged, this,
            &AppController::characterIdentitiesChanged);
    connect(m_statistics, &StatisticsController::characterProfileSaved, this,
            [this](int profileId, const QString &action) {
        Q_EMIT characterProfileSaved(profileId, action);
        // The Collector publishes stats_invalidated for the change as well; reading now
        // keeps the pages right without waiting for it.
        refreshAfterStatsInvalidated();
    });
}

void AppController::wireHistory()
{
    connect(m_history, &HistoryController::selectionChanged, this, &AppController::selectionChanged);
    connect(m_history, &HistoryController::runEventsChanged, this, &AppController::runEventsChanged);
    connect(m_history, &HistoryController::runRevisionChanged, this, &AppController::runRevisionChanged);
    connect(m_history, &HistoryController::mutationFailed, this, &AppController::mutationFailed);
    connect(m_history, &HistoryController::mutationSucceeded, this, &AppController::mutationSucceeded);
    connect(m_history, &HistoryController::mutationSucceeded, this,
            [this](const QString &kind, const QString &runId, int, const QString &) {
        // An answer given anywhere - the popup's pager, the history page -
        // settles the run's automatic prompts: a queued question is not asked
        // again when the popup closes (review L2-2).
        if (kind == QLatin1String("review"))
            m_completion->runReviewed(runId);
        // A mutation reply carries no submitting database identity, and a
        // correction can leave pending_review unchanged. Only a fresh read
        // in the recovery controller's current scope decides what remains.
        m_recovery->refresh();
    });
    connect(m_history, &HistoryController::toastRequested, this, &AppController::showToast);
    connect(m_history, &HistoryController::refreshRequested, this, &AppController::refreshAll);
    connect(m_history, &HistoryController::checkedRunsChanged, this, [this] {
        if (m_export)
            m_export->setCheckedRunIds(m_history->checkedRunIds());
        Q_EMIT checkedHistoryRunsChanged();
    });
    connect(m_history, &HistoryController::batchChanged, this, &AppController::historyBatchChanged);
    connect(m_history, &HistoryController::regionMigrationChanged, this, &AppController::historyRegionMigrationChanged);
    connect(m_recovery, &RecoveryController::changed, this, &AppController::historyMigrationReadyChanged);
    connect(this, &AppController::backendChanged, this, &AppController::historyMigrationReadyChanged);
    connect(m_history, &HistoryController::regionMovePendingChanged,
            m_statistics, &StatisticsController::setHistoryRegionMovePending);
    connect(m_history, &HistoryController::filterConfirmationChanged, this, &AppController::historyFilterConfirmationChanged);
    connect(m_history, &HistoryController::retentionChanged, this, &AppController::historyRetentionChanged);
    connect(m_history, &HistoryController::batchSucceeded, this, [this](const QString &action, const QStringList &) {
        if (action == QLatin1String("purge"))
            retryHistoryImageCleanup();
    });
    connect(m_history, &HistoryController::historyFilterChanged, this, [this] {
        if (m_export)
            m_export->setHistoryFilter(QJsonObject::fromVariantMap(m_history->historyFilter()));
        Q_EMIT historyFilterChanged();
    });
    if (m_export)
        m_export->setHistoryFilter(QJsonObject::fromVariantMap(m_history->historyFilter()));
    // An export reads top to bottom the way the list does: the sort a column header is
    // showing travels with ExportCsv / ExportJson (contracts/CHANGELOG.md 2026-11-03), so
    // 最早在前 on screen is earliest first in the file.
    const auto pushHistorySort = [this] {
        if (m_export)
            m_export->setHistorySort(m_history->runs()->sortField(), m_history->runs()->sortAscending());
    };
    connect(m_history->runs(), &RunListModel::sortChanged, this, pushHistorySort);
    pushHistorySort();
    connect(m_statistics, &StatisticsController::dashboardRequestFinished, this, [this](bool) {
        if (m_tts)
            m_tts->setContextValues(announcementValues());
    });
}

void AppController::initAppearance()
{
    if (m_settings) {
        m_themeMode = m_settings->themeMode();
        m_firstRun = !m_settings->firstRunCompleted();
        connect(m_settings, &AppSettings::saveFailed, this, [this] {
            showToast(tr("设置没能保存到磁盘，刚才的更改在重启后可能丢失。请确认数据目录可以写入。"));
        });
    }
    applySystemTheme();
    if (auto *hints = QGuiApplication::styleHints()) {
        connect(hints, &QStyleHints::colorSchemeChanged, this, [this](Qt::ColorScheme) {
            applySystemTheme();
            Q_EMIT themeChanged();
        });
    }
}

void AppController::wireServiceConnection()
{
    // Started in the tray at login, the window is hidden: a service that cannot
    // start is reported where the player can see it (review I1-2). A refusal and
    // a missing executable are reported at once; a crash loop, or a holder that
    // never answers, once no connection has come up for a while.
    m_serviceNoticeTimer.setSingleShot(true);
    m_serviceNoticeTimer.setInterval(kServiceNoticeMs);
    // A fixed sentence, not the supervisor's live status: that one carries an exit
    // code and a retry countdown frozen the moment the balloon shows, and the
    // service may be running but still busy (review RV3-3).
    connect(&m_serviceNoticeTimer, &QTimer::timeout, this, [this] {
        raiseServiceUnavailable(tr("已经一分钟没有连上后台服务，软件会继续自动重试。"));
    });

    connect(m_backend, &IBackend::connectionChanged, this, &AppController::onBackendConnectionChanged);
    connect(m_backend, &IBackend::liveEvent, this, &AppController::handleLiveEvent);
    connect(m_backend, &IBackend::liveEventsStalled, this, [this] {
        if (!backendConnected())
            return;
        reportLiveEventsUnavailable();
        subscribeLiveEvents();
    });
}

void AppController::reportLiveEventsUnavailable()
{
    if (m_liveEventsUnavailable)
        return;
    m_liveEventsUnavailable = true;
    Q_EMIT backendChanged();
    showToast(collectorStatusText());
}

void AppController::subscribeLiveEvents()
{
    // A healthy GetStatus reply only proves that the pipe works. A rejected
    // subscription needs its own recovery without tearing down pending writes.
    constexpr int maxAttempts = 3;
    if (m_liveSubscriptionAttempts >= maxAttempts || !backendConnected())
        return;
    const int attempt = ++m_liveSubscriptionAttempts;
    const auto generation = m_recoveryConnectionGeneration;
    m_backend->subscribeLiveEvents()->whenDone(
        this, [this, generation, attempt](bool ok, const QVariantMap &, const QString &, const QString &) {
            if (ok || generation != m_recoveryConnectionGeneration || !backendConnected()
                || attempt != m_liveSubscriptionAttempts)
                return;
            if (attempt < maxAttempts) {
                QTimer::singleShot(500 * attempt, this, [this, generation, attempt] {
                    if (generation == m_recoveryConnectionGeneration && attempt == m_liveSubscriptionAttempts)
                        subscribeLiveEvents();
                });
                return;
            }
            reportLiveEventsUnavailable();
        });
}

void AppController::onBackendConnectionChanged()
{
    const bool connected = m_backend->isConnected();
    // The pipe client reports every reconnect that fails. After the first one
    // nothing on screen changes: only the Collector supervision counts it.
    const bool failedAgain = !connected && m_disconnectAdopted;
    if (!failedAgain) {
        ++m_recoveryConnectionGeneration;
        setIdentityRead(IdentityRead::Normal);
        m_liveEventsUnavailable = false;
        m_liveSubscriptionAttempts = 0;
        m_completion->invalidateContext(false);
    }
    Q_EMIT backendChanged();
    if (m_collector)
        m_collector->noteBackendConnected(connected);

    if (!connected) {
        superviseFailedConnect();
        if (m_serviceUnavailableMessage.isEmpty() && !m_serviceNoticeTimer.isActive())
            m_serviceNoticeTimer.start();
        noticeMissingCollector();
        if (failedAgain)
            return;
        m_disconnectAdopted = true;
        clearForDisconnect();
        return;
    }

    if (m_disconnectAdopted)
        applyDefaultRecordRegion();
    m_disconnectAdopted = false;
    m_reusedConnectFailures = 0;
    m_reusedVacantRelaunch = false;
    m_serviceNoticeTimer.stop();
    m_serviceUnavailableMessage.clear();
    retryHistoryImageCleanup();
    subscribeLiveEvents();
    // The daily backup needs a Collector: due at start-up, when there was
    // none yet, or on a day that began while the pipe was down, it runs
    // once the current-run read this refresh starts has come back - not
    // now, while a duty may still be in progress (refreshCurrentRun).
    refreshAll();
}

void AppController::superviseFailedConnect()
{
    if (!m_collector)
        return;
    if (m_collector->state() == CollectorProcess::State::Reused) {
        if (!m_reusedVacantRelaunch && m_collector->serveLeaseLooksVacant()) {
            // Ordinary hand-off: the reused Collector quit and
            // removed its serve.pid after releasing the lease.
            // There is nothing to take over - start our own
            // child on the first failed connect, silently.
            m_reusedVacantRelaunch = true;
            m_reusedConnectFailures = 0;
            if (!m_collector->isRunning() && !m_collector->restartPending())
                m_collector->start();
        } else if (++m_reusedConnectFailures >= kReusedTakeoverAttempts) {
            // The holder is still there and still not answering;
            // launching our own child would only exit with
            // ERR_ALREADY_RUNNING. This is the one branch that may
            // end another process, so it requires both halves of
            // the test: the failed connects counted above, and the
            // holder ignoring its own stop event.
            m_reusedConnectFailures = 0;
            m_collector->requestServeLeaseTakeover();
        }
    } else if (!m_collector->isRunning() && !m_collector->restartPending()
               && !m_collector->isStartRefused()) {
        // A second Desktop may have reused another instance's
        // Collector; when that owner exits, the per-user serve
        // lease lets this process take over on the next reconnect.
        // isRunning() prevents a duplicate launch while it boots.
        // A Collector that refused to start (its database, its
        // data folder) is not launched again on every failed
        // connect: the reason is on screen instead (review OH-3).
        m_collector->start();
    }
}

void AppController::clearForDisconnect()
{
    // Keep the dashboard visible offline, but never reuse its restriction on reconnect.
    invalidateRecordedRegions();
    m_collectorStatus = QJsonObject();
    m_captureAnswerAtUtc = QDateTime();
    m_currentRun = QJsonObject();
    m_currentRunKnown = false;
    ++m_currentRunReadGeneration;
    // The live-event watermark is deliberately NOT reset here: every
    // reconnect to the same Collector replays the same events. Identity
    // comes from event_id, which is stable across that replay and
    // different for a Collector that really restarted (see
    // adoptLiveEventOnce).
    m_capture->reset();
    // The dashboard numbers stay on screen, but the goal and baseline a
    // save would send are unknown until the next connection re-reads them.
    m_statistics->forgetAchievementSettings();
    m_captureSettingsLoaded = false;
    m_syncSessionAdapterOnSave = false;
    m_captureSettingsTimer.stop();
    m_pendingCaptureSettings = QJsonObject();
    ++m_captureSettingsEditGeneration;
    m_captureSettingsWritesInFlight = 0;
    if (!m_pendingPrivacySettings.isEmpty()) {
        m_privacySaveFailed = true;
        m_pendingPrivacySettings.clear();
        m_captureSettingsError = [] { return tr("联网设置尚未确认，请在连接恢复后检查。"); };
        showToast(m_captureSettingsError.text());
    }
    Q_EMIT statusChanged();
    Q_EMIT currentRunChanged();
    Q_EMIT captureSettingsChanged();
}

void AppController::wireCollectorSupervision()
{
    if (m_collector) {
        connect(m_collector, &CollectorProcess::leaseTakeover, this,
                [this](bool, const QString &message) { showToast(message); });
        connect(m_collector, &CollectorProcess::stateChanged, this, &AppController::backendChanged);
        // Our own child has just started: connect soon, rather than after the
        // reconnect backoff grown while nobody served the pipe (review
        // 2026-12-02 I5-1).
        connect(m_collector, &CollectorProcess::stateChanged, this, [this] {
            if (m_collector && m_collector->state() == CollectorProcess::State::Running
                && m_backend && !m_backend->isConnected()) {
                m_backend->reconnectSoon();
            }
        });
        connect(m_collector, &CollectorProcess::restarted, this, [this](int attempt, int) {
            showToast(tr("后台服务已退出，已自动重启（第 %1 次）").arg(attempt));
        });
        // The Collector's own explanation, once, in place of a restart loop.
        connect(m_collector, &CollectorProcess::startRefused, this, [this](const QString &reason) {
            showToast(tr("后台服务无法启动：%1").arg(reason));
            raiseServiceUnavailable(reason);
        });
        connect(m_collector, &CollectorProcess::stateChanged, this, &AppController::noticeMissingCollector);
    }
}

AppController::~AppController() = default;

void AppController::setReflectionPromptCutoffForTest(const QDateTime &utc)
{
    m_completion->setCutoffForTest(utc);
}

CollectorProcess *AppController::collectorForTest() const
{
    return m_collector.data();
}

// ---------------------------------------------------------------------------
// Appearance
// ---------------------------------------------------------------------------

void AppController::applySystemTheme()
{
    if (auto *hints = QGuiApplication::styleHints())
        m_systemDark = hints->colorScheme() != Qt::ColorScheme::Light;
}

bool AppController::isDark() const
{
    if (m_themeMode == QLatin1String("dark"))
        return true;
    if (m_themeMode == QLatin1String("light"))
        return false;
    return m_systemDark;
}

void AppController::setThemeMode(const QString &mode)
{
    const QString normalised =
        (mode == QLatin1String("dark") || mode == QLatin1String("light"))
            ? mode
            : QStringLiteral("system");
    if (normalised == m_themeMode)
        return;
    m_themeMode = normalised;
    if (m_settings)
        m_settings->setThemeMode(normalised);
    Q_EMIT themeChanged();
}

void AppController::toggleTheme()
{
    setThemeMode(isDark() ? QStringLiteral("light") : QStringLiteral("dark"));
}

int AppController::uiScale() const
{
    return m_settings ? m_settings->uiScale() : 100;
}

void AppController::setUiScale(int percent)
{
    if (!m_settings || m_settings->uiScale() == percent)
        return;
    m_settings->setUiScale(percent);
    Q_EMIT uiScaleChanged();
    // QT_SCALE_FACTOR is injected before QApplication exists (main.cpp), so the
    // new value cannot take effect in this process.
    showToast(tr("界面缩放已设为 %1%，重启后生效。").arg(uiScale()));
}

void AppController::navigate(int page)
{
    if (page == 6 && !m_maintainerToolsVisible) return;
    const int clamped = qBound(0, page, 8);
    if (clamped == m_currentPage)
        return;
    m_currentPage = clamped;
    m_candidates->setActive(clamped == 6);
    Q_EMIT currentPageChanged();
}

// ---------------------------------------------------------------------------
// Backend surface
// ---------------------------------------------------------------------------

QString AppController::backendName() const
{
    return m_backend ? m_backend->backendName() : QString();
}

bool AppController::displayTimeZoneRefused() const
{
    return m_displayZoneSync && m_displayZoneSync->refused();
}

bool AppController::displayTimeZoneUnconfirmed() const
{
    return m_displayZoneSync && m_displayZoneSync->unconfirmed();
}

bool AppController::backendConnected() const
{
    return m_backend && m_backend->isConnected();
}

QString AppController::backendDetail() const
{
    return m_backend ? m_backend->connectionDetail() : QString();
}

bool AppController::usingMockData() const
{
    return backendName() == QLatin1String("mock");
}

QString AppController::collectorStatusText() const
{
    if (m_liveEventsUnavailable)
        return tr("实时通知暂不可用，可能收不到匹配提醒。请重启软件。");
    if (usingMockData())
        return tr("模拟数据");
    if (!m_collector)
        return tr("未连接");
    // A live pipe is the ground truth: our own child may have exited because
    // another instance already holds the per-user serve lease.
    if (backendConnected() && m_collector->state() != CollectorProcess::State::Running)
        return tr("后台服务运行中（沿用之前启动的）");
    return m_collector->statusText();
}

QString AppController::collectorState() const
{
    if (usingMockData())
        return QStringLiteral("mock");
    if (!m_collector)
        return QStringLiteral("missing");
    if (backendConnected() && m_collector->state() != CollectorProcess::State::Running)
        return QStringLiteral("reused");
    return m_collector->stateToken();
}

QVariantMap AppController::captureStatus() const
{
    return m_collectorStatus.value(QStringLiteral("capture")).toObject().toVariantMap();
}

bool AppController::capturing() const
{
    const QString state = m_collectorStatus.value(QStringLiteral("capture"))
                              .toObject()
                              .value(QStringLiteral("state"))
                              .toString();
    return state == QLatin1String("RUNNING") || state == QLatin1String("DEGRADED");
}

QString AppController::captureProfileStatus() const
{
    return m_collectorStatus.value(QStringLiteral("capture"))
        .toObject()
        .value(QStringLiteral("profile_status"))
        .toString();
}

void AppController::applyFormalCaptureStatus(const QVariantMap &capture)
{
    adoptCaptureAnswer(QJsonObject::fromVariantMap(capture));
}

quint64 AppController::formalCaptureRevision() const
{
    return m_recording->captureRevision();
}

void AppController::adoptCaptureAnswer(const QJsonObject &capture)
{
    m_recording->observeCapture(capture.toVariantMap());
}

void AppController::adoptCollectorAnswer(const QVariantMap &payload, quint64 captureRevision, quint64 statusSequence)
{
    const auto previous = m_collectorStatus;
    m_collectorStatus = QJsonObject::fromVariantMap(payload);
    if (statusSequence < m_lastUpdateSequence) {
        m_collectorStatus.insert(QStringLiteral("update"), previous.value(QStringLiteral("update")));
    } else {
        m_lastUpdateSequence = statusSequence;
        m_updateStatusFresh = true;
    }
    auto capture = m_collectorStatus.value(QStringLiteral("capture")).toObject();
    const auto game = m_collectorStatus.value(QStringLiteral("game")).toObject();
    if (game.contains(QStringLiteral("install_path_readable")))
        capture.insert(QStringLiteral("install_path_readable"), game.value(QStringLiteral("install_path_readable")));
    const bool currentCapture = captureRevision == m_recording->captureRevision();
    if (currentCapture) {
        m_recording->observeStatusWarnings(payload);
    } else {
        // A poll or live event overtook this read. Keep its warning text
        // and catalogue references together with the newer capture.
        for (const auto *name : {"warnings", "warning_refs"}) {
            const auto key = QString::fromLatin1(name);
            m_collectorStatus.insert(key, previous.value(key));
        }
    }
    if (currentCapture && capture.value(QStringLiteral("ffxiv_running")).isBool()) {
        adoptCaptureAnswer(capture);
    } else {
        // 下载进度等非捕获信息仍然有效；game 与 capture 来自同一快照，须一起保留。
        for (const auto *name : {"capture", "game"}) {
            const auto key = QString::fromLatin1(name);
            if (previous.contains(key)) m_collectorStatus.insert(key, previous.value(key));
            else m_collectorStatus.remove(key);
        }
        Q_EMIT statusChanged();
    }
    m_update->confirmMirrorOfferRetry();
}

// ---------------------------------------------------------------------------
// Capture health
//
// A running listener can still have no usable game data. Keep the Collector's
// diagnosis separate from the measured zero output and decode-failure count.
// ---------------------------------------------------------------------------

bool AppController::captureMidstreamSuspected() const
{
    return m_collectorStatus.value(QStringLiteral("capture"))
        .toObject()
        .value(QStringLiteral("midstream_suspected"))
        .toBool(false);
}

QString AppController::captureHint() const
{
    // In the interface language when the Collector also sent hint_ref
    // (contracts/collector-texts.md); its Chinese otherwise.
    const QJsonObject capture = m_collectorStatus.value(QStringLiteral("capture")).toObject();
    return collector_text::render(capture.value(QStringLiteral("hint_ref")).toVariant(),
                                  capture.value(QStringLiteral("hint")).toString());
}

bool AppController::captureSilent() const
{
    if (!capturing())
        return false;
    const QJsonObject capture =
        m_collectorStatus.value(QStringLiteral("capture")).toObject();
    const QJsonValue decoded = capture.value(QStringLiteral("messages_decoded"));
    const QJsonValue errors = capture.value(QStringLiteral("decode_errors"));
    // Only a measured zero counts. An absent counter means "not measured", and
    // this page never turns that into a claim.
    if (!decoded.isDouble())
        return false;
    if (decoded.toDouble() > 0)
        return false;
    return errors.isDouble() && errors.toDouble() > 0;
}

QString AppController::captureHealthText() const
{
    const auto capture = m_collectorStatus.value(QStringLiteral("capture")).toObject();
    if (captureRecoveryInProgress(capture))
        return collector_text::render(collector_text::textRef("capture.hint.path_recovering"));

    const bool decodeFailed = captureSilent();
    if (!captureMidstreamSuspected() && !m_recording->silent() && !decodeFailed)
        return {};
    QString hint = captureHint();
    if (!hint.isEmpty())
        return hint;
    if (m_recording->silent())
        return m_recording->message();
    if (decodeFailed) {
        // Game traffic arrives and none of it reads, and the Collector has not given its
        // verdict yet. Logging in again is offered only when the game already had
        // connections as listening began, which is when it helps (audit 2026-12-06, I1-3).
        const bool connectedBeforeListening = capture.value(QStringLiteral("preexisting_connections")).toDouble() > 0;
        return connectedBeforeListening
            ? tr("已收到游戏网络数据，但还读不出内容，暂时不能自动记录。开始监听时游戏已有连接，请保持本软件开启，回到游戏标题画面重新登录。请查看「捕获诊断」。")
            : tr("已收到游戏网络数据，但还读不出内容，暂时不能自动记录。软件正在确认原因，请稍候。请查看「捕获诊断」。");
    }
    return tr("暂时读不到可识别的游戏数据。");
}

QString AppController::captureUnreadConnectionsWarning() const
{
    // A recovery under way makes the warning stale (collectorWarnings drops it then too).
    if (!capturing() || captureRecoveryInProgress(m_collectorStatus.value(QStringLiteral("capture")).toObject()))
        return {};
    static constexpr const char *kKey = "capture.warning.preexisting";
    const QVariantList refs = m_collectorStatus.value(QStringLiteral("warning_refs")).toVariant().toList();
    const QVariantList texts = m_collectorStatus.value(QStringLiteral("warnings")).toVariant().toList();
    // warning_refs parallels warnings; a list of another length is not trusted, and a
    // Collector without refs is recognised by the catalogue's Chinese.
    if (refs.size() == texts.size()) {
        for (qsizetype index = 0; index < refs.size(); ++index) {
            if (refs.at(index).toMap().value(QStringLiteral("key")).toString() == QLatin1String(kKey))
                return collector_text::render(refs.at(index), texts.at(index).toString());
        }
        if (!refs.isEmpty())
            return {};
    }
    const QVariantMap ref = collector_text::textRef(kKey);
    const QString chinese = collector_text::chinese(ref);
    for (const QVariant &text : texts) {
        if (!chinese.isEmpty() && text.toString() == chinese)
            return collector_text::render(ref, chinese);
    }
    return {};
}

bool AppController::captureConnectionsUnread() const
{
    if (captureUnreadConnectionsWarning().isEmpty())
        return false;
    // ipc_decoded counts the game data decoded in this capture session (the Collector's own
    // test for the warning); a Collector without it is read by parse_ok_count, as
    // AutomaticRecordingController::receivedGameDataSinceWarning does.
    const QJsonObject capture = m_collectorStatus.value(QStringLiteral("capture")).toObject();
    const QString counter = capture.contains(QStringLiteral("ipc_decoded")) ? QStringLiteral("ipc_decoded")
                                                                              : QStringLiteral("parse_ok_count");
    return capture.value(counter).toDouble() > 0;
}

// ---------------------------------------------------------------------------
// Capture settings
// ---------------------------------------------------------------------------

void AppController::refreshCaptureSettings()
{
    readCaptureSettings(false);
}

void AppController::readCaptureSettings(bool preserveWriteError)
{
    // A read issued now could finish *after* the write with the old value.
    // Failed writes request a single read-back when the last write settles.
    if (!m_backend || captureSettingsPending())
        return;
    const auto candidateGeneration = m_candidateSettingsGeneration;
    const auto editGeneration = m_captureSettingsEditGeneration;
    BackendReply *reply = m_backend->getCaptureSettings();
    const QPointer<BackendReply> guard(reply);
    reply->whenDone(
        this, [this, guard, candidateGeneration, editGeneration, preserveWriteError](bool ok, const QVariantMap &payload, const QString &code,
                     const QString &message) {
            if (candidateGeneration != m_candidateSettingsGeneration
                || editGeneration != m_captureSettingsEditGeneration
                || !m_pendingCaptureSettings.isEmpty() || m_captureSettingsWritesInFlight > 0)
                return;
            if (ok) {
                m_captureSettings = QJsonObject::fromVariantMap(payload);
                m_captureSettingsLoaded = true;
                m_captureSettingsSupported = true;
                if (!preserveWriteError) m_captureSettingsError.clear();
            } else if (BackendReply::isUnknownMessage(guard)) {
                // An older Collector. The switches are disabled and say so;
                // they are never shown as if they did something.
                m_captureSettings = QJsonObject();
                m_captureSettingsLoaded = false;
                m_captureSettingsSupported = false;
                m_captureSettingsError = [this, code] {
                    return errorText(tr("当前后台服务不支持这些设置，请更新软件后重试。"), code);
                };
            } else {
                m_captureSettingsError = [code, message] {
                    return message.isEmpty() ? tr("没能读取自动记录设置：%1").arg(code) : message;
                };
            }
            {
                Q_EMIT captureSettingsChanged();
            }
        });
}

void AppController::updateCaptureSetting(const QString &key, const QVariant &value)
{
    if (key == QLatin1String("follow_game") && !m_maintainerToolsVisible) return;
    if (!m_backend || !m_captureSettingsSupported || !isCaptureSettingKey(key)
        || m_pendingPrivacySettings.contains(key))
        return;

    // Switches respond immediately. Only a confirmed adapter may become a session default.
    if (key == QLatin1String("adapter_id")) {
        if (captureSettingsPending())
            return;
        m_syncSessionAdapterOnSave = true;
    } else {
        m_captureSettings.insert(key, QJsonValue::fromVariant(value));
    }
    ++m_captureSettingsEditGeneration;
    if (key == QLatin1String("update_check_enabled") || key == QLatin1String("shared_calibration_enabled")) {
        // Never tie consent to a debounced edit: that write could be rejected
        // for an unrelated field, or the user could close the window first.
        if (m_pendingPrivacySettings.isEmpty())
            m_privacySaveFailed = false;
        m_privacyWriteGeneration = m_captureSettingsEditGeneration;
        m_pendingPrivacySettings.append(key);
        sendCaptureSettings({{key, m_captureSettings.value(key)}}, key);
        return;
    }
    m_pendingCaptureSettings.insert(key, QJsonValue::fromVariant(value));
    Q_EMIT captureSettingsChanged();
    m_captureSettingsTimer.start();
}

void AppController::resetCaptureAdapterPreference()
{
    const auto key = QStringLiteral("adapter_id");
    if (!backendConnected() || !m_captureSettingsSupported || !m_captureSettingsLoaded
        || m_captureSettings.value(key).toString().isEmpty() || validationActive() || captureCommandBusy())
        return;
    updateCaptureSetting(key, QVariant());
}

void AppController::setCharacterIdentificationEnabled(bool enabled)
{
    updateCaptureSetting(QStringLiteral("character_identification_enabled"), enabled);
}

void AppController::flushCaptureSettings()
{
    if (!m_backend || m_pendingCaptureSettings.isEmpty())
        return;
    const QJsonObject changes = m_pendingCaptureSettings;
    m_pendingCaptureSettings = QJsonObject();
    sendCaptureSettings(changes);
}

void AppController::sendCaptureSettings(const QJsonObject &changes, const QString &privacyKey)
{
    const auto candidateGeneration = m_candidateSettingsGeneration;
    const auto editGeneration = m_captureSettingsEditGeneration;
    const auto connectionGeneration = m_recoveryConnectionGeneration;
    ++m_captureSettingsWritesInFlight;
    if (!privacyKey.isEmpty()) {
        if (privacyKey == QLatin1String("update_check_enabled"))
            refreshUpdateEligibility();
        Q_EMIT captureSettingsChanged();
        if (connectionGeneration != m_recoveryConnectionGeneration)
            return;
    }

    m_backend->updateCaptureSettings(changes)->whenDone(
        this, [this, candidateGeneration, editGeneration, connectionGeneration, privacyKey, changes](bool ok, const QVariantMap &payload,
                     const QString &code, const QString &message) {
            if (connectionGeneration != m_recoveryConnectionGeneration)
                return;
            if (m_captureSettingsWritesInFlight > 0)
                --m_captureSettingsWritesInFlight;
            if (!privacyKey.isEmpty()) {
                m_pendingPrivacySettings.removeOne(privacyKey);
                if (!ok || QJsonValue::fromVariant(payload.value(privacyKey)) != changes.value(privacyKey)) {
                    ok = false;
                    m_privacySaveFailed = true;
                    m_captureSettingsLoaded = false;
                }
                if (privacyKey == QLatin1String("update_check_enabled"))
                    refreshUpdateEligibility();
            }
            const auto adapterKey = QStringLiteral("adapter_id");
            if (changes.contains(adapterKey) && (!ok || !payload.contains(adapterKey)))
                m_syncSessionAdapterOnSave = false;
            if (!ok) {
                m_captureSettingsError = [code, message, privacyKey] {
                    if (!privacyKey.isEmpty() && message.isEmpty())
                        return tr("联网设置尚未确认，请在连接恢复后检查。");
                    return message.isEmpty() ? tr("没能保存自动记录设置：%1").arg(code) : message;
                };
                showToast(m_captureSettingsError.text());
                Q_EMIT captureSettingsChanged();
                // Re-read, so the page shows what the Collector actually has
                // rather than the value this process optimistically wrote.
                if (backendConnected())
                    readCaptureSettings(true);
                return;
            }
            auto confirmed = QJsonObject::fromVariantMap(payload);
            if (candidateGeneration != m_candidateSettingsGeneration) {
                // The debounced request owns ordinary settings only. A delayed reply must
                // not overwrite newer confirmed candidate consent or its whitelist.
                for (const auto *name : {"candidate_validation_enabled", "research_payload_opcodes",
                                         "candidate_round_id", "candidate_round_profile_id"}) {
                    const auto key = QString::fromLatin1(name);
                    if (m_captureSettings.contains(key)) confirmed.insert(key, m_captureSettings.value(key));
                }
            }
            // Another write is still outstanding, or a newer edit is waiting out
            // the debounce: this reply describes the Collector as it was before
            // those, so only the fields this write itself sent may be adopted.
            // Taking the whole object would bounce the switch the user moved
            // second back to its old value (审查第 11 条).
            if (captureSettingsPending() || editGeneration != m_captureSettingsEditGeneration) {
                for (auto it = confirmed.begin(); it != confirmed.end(); ++it) {
                    if (!changes.contains(it.key()) && m_captureSettings.contains(it.key()))
                        *it = m_captureSettings.value(it.key());
                }
            }
            m_captureSettings = confirmed;
            // A concurrent success says nothing about another switch that
            // failed. Keep its error and re-read once no writes can race it.
            if (m_privacySaveFailed && !m_captureSettingsLoaded) {
                if (backendConnected())
                    readCaptureSettings(true);
            } else {
                m_captureSettingsLoaded = true;
                m_captureSettingsError.clear();
            }
            if (changes.value(adapterKey).isNull() && confirmed.value(adapterKey).isNull()
                && !m_pendingCaptureSettings.contains(adapterKey))
                showToast(tr("已改回自动选择网卡"));
            Q_EMIT captureSettingsChanged();
            if (changes.contains(QStringLiteral("character_identification_enabled"))) {
                // Every region's identification follows the switch: read them all again.
                refreshAfterStatsInvalidated();
                m_statistics->requestRegionalAchievement(QString());
            }
            if (changes.contains(QStringLiteral("region_override"))) {
                // 保存确认后才重查；选择区服本身既不启动正式捕获，也不启动采证。
                refreshStatus();
                m_recording->refresh();
            } else if (changes.contains(QStringLiteral("follow_game"))) {
                // Read back by the next full read, not after the steady poll's
                // confirmation window (AutomaticRecordingController::poll).
                m_recording->refresh();
            }
        });
}

bool AppController::npcapInstalled() const
{
    return m_collectorStatus.value(QStringLiteral("capture"))
        .toObject()
        .value(QStringLiteral("npcap_installed"))
        .toBool(false);
}

bool AppController::ffxivRunning() const
{
    return m_collectorStatus.value(QStringLiteral("capture"))
        .toObject()
        .value(QStringLiteral("ffxiv_running"))
        .toBool(false);
}

QVariantMap AppController::activeCommunityRun() const
{
    return currentRunState() == QLatin1String("ENTERED_DUTY") ? currentGuideRun() : QVariantMap{};
}

QVariantMap AppController::currentGuideRun() const
{
    const auto state = currentRunState();
    if (!m_currentRunKnown || !backendConnected()
        || !dutyInProgress(state))
        return {};
    return currentRun().value(QStringLiteral("run")).toMap();
}

QString AppController::currentRunState() const
{
    return m_currentRun.value(QStringLiteral("state")).toString(QStringLiteral("IDLE"));
}

QVariant AppController::liveElapsedMs() const
{
    const QJsonObject run = m_currentRun.value(QStringLiteral("run")).toObject();
    const QDateTime entered = parseUtcTimestamp(run.value(QStringLiteral("entered_at_utc")));
    if (!entered.isValid())
        return {};

    // The base elapsed value comes from the Collector; we only extrapolate the
    // wall-clock seconds since the answer arrived.
    const QJsonValue reported = m_currentRun.value(QStringLiteral("elapsed_ms"));
    if (reported.isNull() || !reported.isDouble())
        return {};
    const qint64 base = static_cast<qint64>(reported.toDouble());
    const qint64 sinceFetch =
        m_currentRun.value(QStringLiteral("_fetched_at_ms")).toVariant().toLongLong();
    if (sinceFetch <= 0)
        return QVariant::fromValue(base);
    const qint64 drift = QDateTime::currentMSecsSinceEpoch() - sinceFetch;
    return QVariant::fromValue(base + qMax<qint64>(0, drift));
}

// ---------------------------------------------------------------------------
// Refresh
// ---------------------------------------------------------------------------

void AppController::refreshAll()
{
    m_completion->takePendingRefresh();
    refreshStatus();
    refreshCaptureSettings();
    refreshDashboard();
    refreshTrend();
    refreshReflections();
    m_recovery->refresh();
    m_history->runs()->reload();
    m_statistics->dungeons()->reload();
    m_statistics->jobs()->reload();
    probeRecordedRegions();
}

void AppController::refreshStatus()
{
    if (!m_backend)
        return;

    readCollectorStatus();
    refreshCurrentRun();
    refreshCaptureDetail();
    refreshCaptureValidation();
}

bool AppController::updateEligibilityPending() const
{
    return m_pendingPrivacySettings.contains(QStringLiteral("update_check_enabled")) || m_statistics->characterProfileSaving()
           || m_statistics->baselineSaving();
}

void AppController::refreshUpdateEligibility()
{
    // A status sent before the mutation must not re-enable its old URL or installer.
    // Fence off reads both when the write starts and when the final reply arrives.
    m_lastUpdateSequence = m_recording->nextStatusSequence();
    m_collectorStatus.remove(QStringLiteral("update"));
    m_update->invalidateEligibility();
    if (!updateEligibilityPending() && backendConnected())
        readCollectorStatus();
}

void AppController::rereadUpdateEligibility()
{
    // stats_invalidated follows bindings, imports and profile changes outside this
    // window, but far more often an automatic record, a note or a clean-up, none of
    // which changes what applies. Nothing under way is withdrawn: the status read
    // here decides, and refreshFromStatus stops a checksum whose file it no longer
    // offers. Reads sent before the event cannot restore an older offer.
    m_lastUpdateSequence = m_recording->nextStatusSequence();
    m_update->fenceAnswers();
    if (!updateEligibilityPending() && backendConnected())
        readCollectorStatus();
}

void AppController::setIdentityRead(IdentityRead state)
{
    if (m_identityRead == state)
        return;
    m_identityRead = state;
    Q_EMIT dashboardLoadStateChanged();
}

void AppController::finishIdentityRead(quint64 generation, quint64 connection, const QString &path)
{
    // Either a status read or a rescan can supersede the retry. Only the
    // newest one may identify the database or settle its pending indicator.
    const auto current = [&] {
        return generation == m_recoveryStatusReadGeneration && connection == m_recoveryConnectionGeneration;
    };
    if (!current())
        return;
    if (!path.isEmpty())
        m_recovery->setDatabasePath(path);
    if (current())
        setIdentityRead(backendConnected() && !m_recovery->identityVerified()
                            ? IdentityRead::Failed : IdentityRead::Normal);
}

void AppController::readCollectorStatus()
{
    if (!m_backend)
        return;
    const quint64 generation = ++m_recoveryStatusReadGeneration;
    const quint64 connectionGeneration = m_recoveryConnectionGeneration;
    const auto captureRevision = m_recording->captureRevision();
    const auto statusSequence = m_recording->nextStatusSequence();
    m_backend->getStatus()->whenDone(
        this, [this, generation, connectionGeneration, captureRevision, statusSequence]
                    (bool ok, const QVariantMap &payload, const QString &,
                     const QString &) {
            if (generation != m_recoveryStatusReadGeneration
                || connectionGeneration != m_recoveryConnectionGeneration)
                return;
            if (ok) {
                adoptCollectorAnswer(payload, captureRevision, statusSequence);
            } else {
                // One failed read on a live pipe (one queued behind a long
                // BackupDatabase, say) says nothing about the capture: its last
                // answer stays, with the time it was given, as the speech hookup
                // keeps database_path. Calibration, shared calibration and an
                // evidence preview would otherwise see the capture drop to idle
                // although nothing stopped it (review I4-3). Npcap and the
                // game come from the same snapshot and stay with it, or an
                // installed Npcap that cannot be used would read as ready
                // (review RV3-2 / RV5-7). Without a pipe nothing is known.
                const QJsonObject previous = m_collectorStatus;
                m_collectorStatus = QJsonObject();
                if (backendConnected() && statusSequence < m_lastUpdateSequence)
                    m_collectorStatus.insert(QStringLiteral("update"), previous.value(QStringLiteral("update")));
                if (m_backend && m_backend->isConnected()
                    && previous.value(QStringLiteral("capture")).isObject()) {
                    for (const auto *name : {"capture", "npcap", "game", "warnings", "warning_refs"}) {
                        const auto key = QString::fromLatin1(name);
                        if (previous.contains(key))
                            m_collectorStatus.insert(key, previous.value(key));
                    }
                } else {
                    m_captureAnswerAtUtc = QDateTime();
                }
                Q_EMIT statusChanged();
            }
            finishIdentityRead(generation, connectionGeneration,
                               ok ? payload.value(QStringLiteral("database_path")).toString() : QString());
            Q_EMIT backendChanged();
        });
}

void AppController::refreshCaptureValidation()
{
    m_capture->refreshStatusSnapshot();
}

void AppController::refreshCurrentRun()
{
    if (!m_backend)
        return;
    const auto generation = ++m_currentRunReadGeneration;
    m_backend->getCurrentRun()->whenDone(
        this, [this, generation](bool ok, const QVariantMap &payload, const QString &,
                                 const QString &) {
            if (generation != m_currentRunReadGeneration)
                return;
            if (ok)
                m_runStateDirty = payload.value(QStringLiteral("state")).toString().isEmpty();
            // One failed read on a live pipe (a deadline behind a long database
            // request) says nothing about the duty: the last answer stays, as the
            // capture status does. A lost connection clears it in the connection
            // handler (audit 2026-12-02, I1-3).
            if (!ok && m_backend && m_backend->isConnected())
                return;
            m_currentRun = ok ? QJsonObject::fromVariantMap(payload) : QJsonObject();
            m_currentRunKnown = ok;
            if (ok) {
                m_currentRun.insert(QStringLiteral("_fetched_at_ms"),
                                    static_cast<double>(QDateTime::currentMSecsSinceEpoch()));
            }
            Q_EMIT currentRunChanged();
            // The daily backup waits for a run to end; this is where it learns
            // one has, or that none was going on after a (re)connect.
            if (ok)
                m_dailyBackup->checkIfActive();
        });
}

void AppController::refreshCaptureDetail()
{
    if (!m_backend)
        return;

    // The adapter list and the profile status are separate messages in ipc-v1;
    // GetStatus carries neither. The diagnostics page needs both, so they are
    // fetched alongside it rather than being invented from the status object.
    m_backend->listCaptureAdapters()->whenDone(
        this, [this](bool ok, const QVariantMap &payload, const QString &,
                     const QString &) {
            // A failed listing says nothing about the adapters: the last list
            // stays, or a chosen adapter would read as gone (「已选网卡不可用」)
            // until the next listing that answers.
            if (!ok)
                return;
            const QJsonObject object = QJsonObject::fromVariantMap(payload);
            m_captureAdapters =
                object.value(QStringLiteral("adapters")).toArray().toVariantList();
            m_adapterInfo = object;
            m_adapterInfo.remove(QStringLiteral("adapters"));
            Q_EMIT adaptersChanged();
        });

    m_capture->refreshProfile();
}

void AppController::refreshDashboard()
{
    m_statistics->refreshDashboard();
}

void AppController::retryDashboard()
{
    if (backendConnected() && !m_recovery->identityVerified() && m_identityRead != IdentityRead::Retrying) {
        setIdentityRead(IdentityRead::Retrying);
        readCollectorStatus();
    }
    m_statistics->retryDashboard();
    refreshTrend();
}

void AppController::requestDashboard(std::function<void(bool ok)> then)
{
    // The workflow emits its adopted snapshot first; our connected projection
    // updates dependent review state and speech context before this callback.
    QPointer<AppController> guard(this);
    m_statistics->requestDashboard([guard, then = std::move(then)](bool ok) {
        if (guard && then)
            then(ok);
    });
}

void AppController::refreshTrend()
{
    m_statistics->refreshTrend();
}

QString AppController::dismissedRegistrationsKey() const
{
    return QStringLiteral("dashboard/dismissed_registrations/") + m_recovery->databaseKey();
}

QVariantList AppController::pendingCharacterIdentities(const QString &region) const
{
    QVariantList asked = m_statistics->pendingCharacterIdentities(region);
    // Only the naming of a character that is already bound can be put off: a character
    // without a profile holds its runs back until it is answered.
    asked.removeIf([this](const QVariant &value) {
        const QVariantMap identity = value.toMap();
        return identity.value(QStringLiteral("state")).toString() == QLatin1String("BOUND")
            && m_dismissedRegistrations.contains(QString::number(identity.value(QStringLiteral("identity_id")).toInt()));
    });
    return asked;
}

void AppController::dismissCharacterRegistration(int identityId)
{
    const QString id = QString::number(identityId);
    if (!m_recovery->identityVerified() || identityId <= 0 || m_dismissedRegistrations.contains(id))
        return;
    // GetStatus may precede the new connection's first list of naming offers.
    if (!std::ranges::any_of(m_statistics->pendingCharacterIdentities({}), [identityId](const QVariant &value) {
            const QVariantMap identity = value.toMap();
            return identity.value(QStringLiteral("identity_id")).toInt() == identityId
                && identity.value(QStringLiteral("state")).toString() == QLatin1String("BOUND");
        }))
        return;
    m_dismissedRegistrations.append(id);
    // Bounded: a machine sees a handful of characters, and an old id is only ever stale.
    while (m_dismissedRegistrations.size() > 32)
        m_dismissedRegistrations.removeFirst();
    if (m_settings)
        m_settings->setValue(dismissedRegistrationsKey(),
                             m_dismissedRegistrations.join(QLatin1Char(',')));
    Q_EMIT characterIdentitiesChanged();
}

void AppController::invalidateRecordedRegions()
{
    ++m_recordedRegionsProbe;
    m_recordedRegions.clear();
    m_recordedRegionsInvalid = true;
}

void AppController::applyDefaultRecordRegion()
{
    if (!m_settings || recordRegionPicked(*m_settings))
        return;
    QString region; // every region
    if (m_recordedRegions.size() == 1) {
        region = m_recordedRegions.first();
    } else if (m_recordedRegions.isEmpty() && !m_recordedRegionsInvalid) {
        // Nothing recorded, or nothing read yet: the interface language's region. A read
        // that failed leaves the records unknown, not absent, so it keeps every region
        // rather than a guess that could hide all of them (review 2026-11-20 I1-1).
        region = preferredRecordRegion(*m_settings);
    }
    m_statistics->setRecordRegion(region);
}

void AppController::probeRecordedRegions(int attempt)
{
    if (!m_backend || !m_backend->isConnected() || !m_settings || recordRegionPicked(*m_settings))
        return;
    static const QStringList kRegions{QStringLiteral("CN"), QStringLiteral("TC"), QStringLiteral("GLOBAL"),
                                      QStringLiteral("UNKNOWN")};
    struct Probe { QStringList recorded; int remaining = 0; bool failed = false; };
    const auto probe = std::make_shared<Probe>(Probe{.recorded = {}, .remaining = static_cast<int>(kRegions.size())});
    const quint64 generation = ++m_recordedRegionsProbe;
    for (const QString &region : kRegions) {
        m_backend->queryRuns(QJsonObject{{QStringLiteral("region"), region}}, 1, 1)->whenDone(this,
            [this, generation, probe, region, attempt](bool ok, const QVariantMap &payload, const QString &,
                                                       const QString &) {
            const QVariant total = payload.value(QStringLiteral("page_info")).toMap().value(QStringLiteral("total"));
            if (!ok || !total.isValid())
                probe->failed = true;
            else if (total.toInt() > 0)
                probe->recorded.append(region);
            if (--probe->remaining != 0 || generation != m_recordedRegionsProbe)
                return;
            if (probe->failed) {
                // A guess from part of the records could hide the rest: nothing is taken
                // from this round. Until a read answers, every region is shown, and the
                // read is tried again; a newer probe supersedes the retry.
                invalidateRecordedRegions();
                if (attempt + 1 < kRecordedRegionsProbeAttempts) {
                    QTimer::singleShot(kRecordedRegionsRetryMs, this, [this, retry = m_recordedRegionsProbe, attempt] {
                        if (retry == m_recordedRegionsProbe)
                            probeRecordedRegions(attempt + 1);
                    });
                }
                applyDefaultRecordRegion();
                return;
            }
            probe->recorded.sort();
            m_recordedRegions = probe->recorded;
            m_recordedRegionsInvalid = false;
            applyDefaultRecordRegion();
        });
    }
}

void AppController::setRecordRegion(const QString &region)
{
    if (!StatisticsController::isRecordRegion(region))
        return;
    if (m_settings)
        m_settings->setValue(QLatin1String(kRecordRegionKey), region);
    m_statistics->setRecordRegion(region);
}

void AppController::setTrendMode(const QString &mode)
{
    m_statistics->setTrendMode(mode);
}

void AppController::setTrendWindowDays(int days)
{
    m_statistics->setTrendWindowDays(days);
}

QVariantList AppController::trendBuckets() const
{
    return m_statistics->trendBuckets();
}

// ---------------------------------------------------------------------------
// Derived dashboard values
// ---------------------------------------------------------------------------

QVariantList AppController::resultBuckets() const
{
    return m_statistics->resultBuckets();
}

QVariantList AppController::statCards() const
{
    return m_statistics->statCards();
}

QVariantList AppController::dutyChoicesForRegion(const QString &region) const
{
    return DutyCatalog::shared()->allDuties(region);
}

int AppController::goalCount() const
{
    return m_statistics->goalCount();
}

int AppController::baselineCount() const
{
    return m_statistics->baselineCount();
}

int AppController::pendingReviewCount() const
{
    return m_statistics->pendingReviewCount();
}

// ---------------------------------------------------------------------------
// Capture diagnostics
// ---------------------------------------------------------------------------

QVariantList AppController::parserErrors() const
{
    return m_collectorStatus.value(QStringLiteral("capture"))
        .toObject()
        .value(QStringLiteral("recent_parser_errors"))
        .toArray()
        .toVariantList();
}

QString AppController::protocolProfileStatus() const
{
    // The contract status only: $defs/CaptureStatus carries no label of its own.
    const QString effective = m_capture->effectiveProfileStatus();
    return effective.isEmpty() ? QStringLiteral("NONE") : effective;
}

bool AppController::regionUnsupported() const
{
    const QVariantMap profile = protocolProfile();
    return profile.value(QStringLiteral("status")).toString() == QLatin1String("UNSUPPORTED_BUILD")
        && profile.value(QStringLiteral("message_ref")).toMap().value(QStringLiteral("key")).toString()
               == QLatin1String("profile.unavailable.region_unsupported");
}

QVariantMap AppController::npcapInfo() const
{
    return m_collectorStatus.value(QStringLiteral("npcap")).toObject().toVariantMap();
}

QVariantMap AppController::gameInfo() const
{
    return m_collectorStatus.value(QStringLiteral("game")).toObject().toVariantMap();
}

QString AppController::oodleMode() const
{
    return m_collectorStatus.value(QStringLiteral("oodle_mode")).toString();
}

bool AppController::readsGameExecutable() const
{
    return m_collectorStatus.value(QStringLiteral("reads_game_executable")).toBool(false);
}

QVariantList AppController::collectorWarnings() const
{
    // warning_refs parallels warnings (contracts/collector-texts.md §2): each line in
    // the interface language where it can be, the Collector's Chinese otherwise.
    const QVariant refs = m_collectorStatus.value(QStringLiteral("warning_refs")).toVariant();
    const QStringList lines = collector_text::renderList(refs, m_collectorStatus.value(QStringLiteral("warnings")).toVariant());
    const QVariantList recoveryRefs = captureRecoveryInProgress(m_collectorStatus.value(QStringLiteral("capture")).toObject())
        ? refs.toList() : QVariantList();
    QVariantList rows;
    rows.reserve(lines.size());
    for (qsizetype index = 0; index < lines.size(); ++index) {
        // Capture events can report recovery before the next full GetStatus clears the old warning.
        if (recoveryRefs.size() == lines.size()) {
            const QString key = recoveryRefs.at(index).toMap().value(QStringLiteral("key")).toString();
            if (key == QLatin1String("capture.warning.preexisting"))
                continue;
        }
        rows.append(lines.at(index));
    }
    return rows;
}

bool AppController::parserStatsAvailable() const
{
    // $defs/CaptureStatus has carried the counters since contracts/CHANGELOG.md
    // entry 14, but they stay optional: a disconnected or older Collector sends
    // none. Presence is the only thing that licenses the page to print a number.
    const QJsonObject capture =
        m_collectorStatus.value(QStringLiteral("capture")).toObject();
    return capture.contains(QStringLiteral("parse_ok_count"))
        || capture.contains(QStringLiteral("parse_success_rate"));
}

QVariantMap AppController::captureCounters() const
{
    // A counter is copied only when the Collector sent it: a missing key reaches
    // QML as undefined, which CapturePage renders as an em dash. A 0 here would
    // turn "not measured" into "measured, and it is zero".
    const QJsonObject capture =
        m_collectorStatus.value(QStringLiteral("capture")).toObject();

    QVariantMap counters;
    const auto copy = [&capture, &counters](const char *name) {
        const QJsonValue value = capture.value(QLatin1String(name));
        if (!value.isUndefined() && !value.isNull())
            counters.insert(QString::fromLatin1(name), value.toVariant());
    };

    for (const char *name : {"packets_observed", "packets_dropped", "queue_depth",
                             "queue_capacity", "connection_count", "messages_decoded",
                             "decode_errors", "parse_ok_count", "parse_fail_count",
                             "duplicate_count", "ignored_count", "message_rate_per_second", "uptime_ms",
                             "last_valid_event_at_utc", "last_valid_event_kind"}) {
        copy(name);
    }

    // The mock backend reports a rate under its own older name; keep reading it
    // so the offline UI review still shows a number rather than a dash.
    if (!counters.contains(QStringLiteral("message_rate_per_second")))
        copy("message_rate_per_s");

    // Derived, not transmitted: the success rate is ok / (ok + failed), and it
    // is undefined rather than 1.0 when the parser has seen nothing at all.
    const QJsonValue ok = capture.value(QStringLiteral("parse_ok_count"));
    const QJsonValue failed = capture.value(QStringLiteral("parse_fail_count"));
    if (ok.isDouble() && failed.isDouble()) {
        const double total = ok.toDouble() + failed.toDouble();
        if (total > 0)
            counters.insert(QStringLiteral("parse_success_rate"), ok.toDouble() / total);
    } else if (capture.contains(QStringLiteral("parse_success_rate"))) {
        counters.insert(QStringLiteral("parse_success_rate"),
                        capture.value(QStringLiteral("parse_success_rate")).toVariant());
    }

    return counters;
}

// ---------------------------------------------------------------------------
// Live events and announcements
// ---------------------------------------------------------------------------

void AppController::handleLiveEvent(const QVariantMap &event)
{
    // "kind" is the finer-grained token (LiveEventBus.KindToken); "event_type"
    // is the coarse contract bucket. Keying on kind keeps stats_invalidated
    // apart from the other DiagnosticsMessage events.
    const QString kind = event.value(QStringLiteral("kind")).toString();
    const QString type = event.value(QStringLiteral("event_type")).toString();

    // Heartbeats share the bus sequence space. Observe them before returning:
    // they may be the only surviving notification after a subscriber overflows.
    if (!adoptLiveEventOnce(event))
        return;
    // A replacement pump replays retained events before it sends new ones.
    // Only a new event or heartbeat proves recovery and resets the retry budget.
    m_liveSubscriptionAttempts = 0;
    if (m_liveEventsUnavailable) {
        m_liveEventsUnavailable = false;
        Q_EMIT backendChanged();
    }
    if (kind == QLatin1String("heartbeat") || type == QLatin1String("Heartbeat"))
        return;

    if (kind == QLatin1String("candidate_observed") || type == QLatin1String("CandidateObserved")) {
        m_candidates->observeLiveEvent(event);
        return;
    }

    if (kind == QLatin1String("calibration_changed") || type == QLatin1String("CalibrationChanged")) {
        // The event carries a state token, never the timeline; the contract
        // says to re-read it. One request, and nothing else: a calibration
        // state change invalidates no run, no statistic and no announcement.
        rereadCaptureStatus();
        return;
    }

    if (kind == QLatin1String("run_phase_changed")) {
        refreshCurrentRun();
        return;
    }

    if (kind == QLatin1String("run_state_changed")
        || type == QLatin1String("StateChanged")) {
        m_runStateDirty = true;
        const QString state = event.value(QStringLiteral("state")).toString();
        if (!state.isEmpty() && state != QLatin1String("IDLE") && !dutyInProgress(state)) {
            // Finish clears the machine's run id before this event is published.
            // Reject a pre-transition answer even while the new read is queued.
            ++m_currentRunReadGeneration;
            m_completion->deferTerminalRefresh();
        } else {
            refreshCurrentRun();
            m_recovery->refresh();
        }
        const QJsonObject run =
            QJsonObject::fromVariantMap(event.value(QStringLiteral("run")).toMap());
        // Only the two in-progress states are announced from here. Terminal
        // states are spoken from run_finished instead: StateChanged can skip a
        // terminal state entirely when one duty pop follows another, and
        // announcing from both would say the same thing twice.
        // A transition the bus replays from before this Desktop started was
        // announced by whoever was listening then; saying it again at launch
        // is a false 「匹配成功」 (review OH-1).
        const QJsonValue matchFromQueue = QJsonValue::fromVariant(event.value(QStringLiteral("match_from_queue")));
        if (!emittedBeforeThisSession(event)) {
            announceState(state, run, matchFromQueue.isBool() && !matchFromQueue.toBool(),
                          event.value(QStringLiteral("match_offer")).toInt());
        }
        m_completion->stateChanged(state, run);
        return;
    }

    if (kind == QLatin1String("collector_status")
        || type == QLatin1String("CaptureStatusChanged")) {
        const QVariantMap capture = event.value(QStringLiteral("capture")).toMap();
        // Published before the answer the shell already holds - typically
        // while that very request was being worked on, and written to the pipe
        // after its answer - it describes an older state and is not adopted.
        // The re-read below brings whatever is newer.
        const QDateTime emitted =
            parseUtcTimestamp(QJsonValue::fromVariant(event.value(QStringLiteral("emitted_at_utc"))));
        const bool olderThanAnswer =
            emitted.isValid() && m_captureAnswerAtUtc.isValid() && emitted < m_captureAnswerAtUtc;
        if (!capture.isEmpty() && !olderThanAnswer) {
            const auto previousAnswerAt = m_captureAnswerAtUtc;
            const auto previousRevision = m_recording->captureRevision();
            adoptCaptureAnswer(QJsonObject::fromVariantMap(capture));
            // 事件的产生时刻不是请求的完成时刻；保留原有时间线语义。
            // 同步监听器若已接纳另一份新快照，不能把它的时间戳退回。
            if (m_recording->captureRevision() == previousRevision + 1)
                m_captureAnswerAtUtc = emitted.isValid()
                    && (!previousAnswerAt.isValid() || emitted > previousAnswerAt)
                    ? emitted : previousAnswerAt;
        }
        refreshStatus();
        // Published when the capture state changes, which is what happens the
        // moment the game starts; without this the automatic-recording card
        // waits out the 10 s idle poll. A poll, not a full refresh: a steady
        // recording reads its prerequisites again on its own schedule.
        if (m_recording)
            m_recording->poll();
        return;
    }

    if (kind == QLatin1String("stats_invalidated")) {
        rereadUpdateEligibility();
        refreshAfterStatsInvalidated();
        return;
    }

    const bool finished =
        kind == QLatin1String("run_finished") || type == QLatin1String("RunFinished");
    if (kind == QLatin1String("run_created") || kind == QLatin1String("run_updated")
        || finished) {
        const QJsonObject run =
            QJsonObject::fromVariantMap(event.value(QStringLiteral("run")).toMap());
        // A changed row can arrive without StateChanged. Its reads may also
        // wait for the end of the batch; older replies must not win that race.
        ++m_currentRunReadGeneration;
        ++m_reflectionReadGeneration;
        m_completion->runChanged(event.value(QStringLiteral("state")).toString(), run, finished);
        return;
    }

    // Anything this build does not name yet: a cheap status refresh, never a
    // silent drop.
    refreshStatus();
}

/// True when \a event is new, in which case it is remembered as seen.
///
/// Every (re)connect replays up to 64 recent events without marking them as
/// replays, so identity comes from the event itself: event_id is unique per
/// event, stable across that replay, and a restarted Collector issues ids this
/// process has never seen. The sequence is a second guard, for an event that
/// carries no id.
bool AppController::adoptLiveEventOnce(const QVariantMap &event)
{
    const QString eventId = event.value(QStringLiteral("event_id")).toString();
    if (!eventId.isEmpty() && m_seenEventIds.contains(eventId))
        return false;

    const QVariant sequenceValue = event.value(QStringLiteral("sequence"));
    if (sequenceValue.isValid() && !sequenceValue.isNull()) {
        bool sequenceParsed = false;
        const qint64 sequence = sequenceValue.toLongLong(&sequenceParsed);
        if (sequenceParsed) {
            // Without an id the watermark is the only thing that can spot a
            // replay. With one, a low sequence means the Collector restarted
            // and is counting again, so the watermark follows it down.
            if (eventId.isEmpty() && sequence <= m_lastLiveSequence)
                return false;
            if (m_lastLiveSequence >= 0 && sequence > m_lastLiveSequence
                && sequence - m_lastLiveSequence > 1 && !m_liveResyncQueued) {
                m_liveResyncQueued = true;
                m_runStateDirty = true;
                ++m_currentRunReadGeneration;
                const auto connectionGeneration = m_recoveryConnectionGeneration;
                QTimer::singleShot(0, this, [this, connectionGeneration] {
                    m_liveResyncQueued = false;
                    // Reconnect already refreshes everything. Do not let an old
                    // stream schedule work against a different connection.
                    if (!m_backend || !m_backend->isConnected()
                        || connectionGeneration != m_recoveryConnectionGeneration)
                        return;
                    refreshAll();
                    retryHistoryImageCleanup();
                });
            }
            m_lastLiveSequence = sequence;
        }
    }

    // The server never replays heartbeats. Keep their sequence watermark, but
    // do not let hours of idle heartbeats evict identities of replayable events.
    const bool heartbeat = event.value(QStringLiteral("kind")).toString() == QLatin1String("heartbeat")
        || event.value(QStringLiteral("event_type")).toString() == QLatin1String("Heartbeat");
    if (!eventId.isEmpty() && !heartbeat) {
        m_seenEventIds.insert(eventId);
        m_seenEventOrder.append(eventId);
        while (m_seenEventOrder.size() > kSeenEventIdLimit)
            m_seenEventIds.remove(m_seenEventOrder.takeFirst());
    }
    return true;
}

void AppController::refreshAfterStatsInvalidated()
{
    // This hint also covers unrelated edits and carries no run id. Always
    // query after it, absorbing only work that has not yet been sent.
    if (m_completion->takePendingRefresh()) {
        const QPointer<AppController> guard(this);
        const auto context = m_completion->captureContext();
        refreshCurrentRun();
        if (guard.isNull() || !m_completion->isCurrentContext(context))
            return;
    }
    refreshDashboard();
    refreshTrend();
    refreshReflections();
    m_recovery->refresh();
    m_history->runs()->reload();
    retryHistoryImageCleanup();
    m_statistics->dungeons()->reload();
    m_statistics->jobs()->reload();
    probeRecordedRegions();
}

QString AppController::announcementKind(const QString &state)
{
    return RunCompletionCoordinator::announcementKind(state);
}

QVariantMap AppController::announcementValues(const QJsonObject &run) const
{
    QVariantMap values;
    // The run the announcement is about wins: the current-run card is fetched
    // asynchronously and, for a run that just ended, is already stale or empty.
    QString dutyName = run.value(QStringLiteral("duty_name")).toString();
    if (dutyName.isEmpty()) {
        dutyName = m_currentRun.value(QStringLiteral("run"))
                       .toObject()
                       .value(QStringLiteral("duty_name"))
                       .toString();
    }
    // {duty} is read in the interface language, as the template around it is.
    QVariant contentId = run.value(QStringLiteral("content_id")).toVariant();
    if ((!contentId.isValid() || contentId.isNull())
        && run.value(QStringLiteral("duty_name")).toString().isEmpty()) {
        contentId = m_currentRun.value(QStringLiteral("run"))
                        .toObject()
                        .value(QStringLiteral("content_id"))
                        .toVariant();
    }
    const QString spokenDuty = GameNames::shared()->duty(contentId, dutyName);
    values.insert(QStringLiteral("duty"),
                  spokenDuty.isEmpty() ? tr("未知副本") : spokenDuty);
    QString region = run.value(QStringLiteral("region")).toString();
    if (region.isEmpty()) region = m_currentRun.value(QStringLiteral("run")).toObject()
        .value(QStringLiteral("region")).toString();
    // The run's own character profile when it names one; a run without the field (an
    // older Collector) counts for its region. An unassigned run counts for no one, and the
    // terminal line then omits the numbers (announceFinished); a match or entry line
    // keeps the region's, as it did before profiles.
    QVariantMap achievement = run.value(QStringLiteral("profile_id")).isDouble()
        ? m_statistics->achievementForRun(run) : QVariantMap();
    if (!achievement.contains(QStringLiteral("achievement_progress")))
        achievement = m_statistics->achievementForRegion(region.isEmpty() ? QStringLiteral("CN") : region);
    values.insert(QStringLiteral("progress"), achievement.value(QStringLiteral("achievement_progress"), 0));
    values.insert(QStringLiteral("remaining"), achievement.value(QStringLiteral("remaining"), 2000));
    return values;
}

void AppController::announceState(const QString &state, const QJsonObject &run, bool matchFromServer,
                                  int matchOffer)
{
    // Only the two in-progress states. Terminal states arrive here as well
    // (StateChanged publishes them when it can), but they are announced from
    // run_finished so the numbers are fresh and nothing is said twice.
    if (state != QLatin1String("MENTOR_MATCHED") && state != QLatin1String("ENTERED_DUTY"))
        return;
    if (!m_tts)
        return;

    const QString kind = announcementKind(state);
    // Only the event's explicit source can establish a server match: calibration may be
    // idle after a restart, or ready with an upgrade while the queue-based parser still
    // runs. A queue-inferred MENTOR_MATCHED fires when the player presses "join", so
    // announcing it would be a false alarm; an event without a source stays silent.
    // Checked before the claim below: a silent queue match must not use up the line
    // the server's own match for the same offer still has to say.
    if (kind == QLatin1String("matched") && !matchFromServer)
        return;

    // A repeated transition for the same run says the same thing twice; a
    // replayed one after a reconnect would say it again a third time.
    const QString runId = run.value(QStringLiteral("run_id")).toString();
    if (!m_completion->claimAnnouncement(runId, state, matchOffer))
        return;

    const QVariantMap values = announcementValues(run);
    m_tts->setContextValues(values);
    m_tts->announce(kind, values);
}

/// The terminal line for \a kind with no counts in it. Used when the dashboard
/// read that should have supplied {progress} and {remaining} failed and there is
/// no earlier snapshot, or was lost with its connection, so no wrong total is spoken.
QString AppController::numberlessAnnouncement(const QString &kind)
{
    if (kind == QLatin1String("completed"))
        return tr("导随完成");
    if (kind == QLatin1String("finished"))
        return tr("导随结束，请确认是否通关");
    if (kind == QLatin1String("aborted"))
        return tr("导随异常结束");
    return {};
}

void AppController::announceFinished(const QString &state, const QJsonObject &run,
                                     bool numbersKnown, bool snapshotUsable)
{
    if (!m_tts) return;
    const QString kind = announcementKind(state);
    if (kind.isEmpty()) return;
    // A run assigned to no character counts in no one's progress, so its line names no
    // count; neither does one whose numbers were never read, nor one whose read was lost
    // with its connection: the snapshot from before the run does not count it.
    if (StatisticsController::runIsUnassigned(run)
        || (!numbersKnown && (!snapshotUsable || !m_statistics->achievementForRun(run)
                .contains(QStringLiteral("achievement_progress"))))) {
        m_tts->announceText(kind, numberlessAnnouncement(kind));
        return;
    }
    const QVariantMap values = announcementValues(run);
    m_tts->setContextValues(values);
    m_tts->announce(kind, values);
}

/// Refresh the selected record from a live event. Open forms keep the revision
/// they displayed so a later save still checks for intervening changes.
void AppController::adoptRunRevisionFromEvent(const QJsonObject &run)
{
    m_history->adoptRunRevisionFromEvent(run);
}

// ---------------------------------------------------------------------------
// Selection
// ---------------------------------------------------------------------------

QVariantMap AppController::selectedRun() const
{
    return m_history->selectedRun();
}

bool AppController::selectedRunCanUndo() const
{
    return m_history->selectedRunCanUndo();
}

void AppController::selectRun(const QVariantMap &run)
{
    m_history->selectRun(run);
}

void AppController::clearSelection()
{
    m_history->clearSelection();
}

void AppController::refreshRunEvents()
{
    m_history->refreshRunEvents();
}

void AppController::reloadSelectedRunRevisions()
{
    m_history->reloadRevisions();
}

// ---------------------------------------------------------------------------
// 导随心得
//
// The summary is a read model: it is re-fetched after anything that can change
// a run or a reflection, never patched by hand here, so the panel cannot show
// a count this process computed instead of one the Collector did.
// ---------------------------------------------------------------------------

void AppController::refreshReflections()
{
    if (!m_backend)
        return;
    const auto generation = ++m_reflectionReadGeneration;
    const auto context = m_completion->captureContext();
    m_backend->getReflectionSummary(3)->whenDone(
        this, [this, generation, context](bool ok, const QVariantMap &payload, const QString &,
                     const QString &) {
            if (generation != m_reflectionReadGeneration || !m_completion->isCurrentContext(context))
                return;
            m_reflectionSummary = ok ? QJsonObject::fromVariantMap(payload) : QJsonObject();
            Q_EMIT reflectionsChanged();
        });
}

void AppController::saveReflection(const QString &runId, const QString &mood,
                                   const QString &text, const QString &draftToken)
{
    // A second click while the first request is in flight would race two
    // writes for the same run_id; the later response is not guaranteed to
    // be the later edit, so the second call is dropped instead.
    if (!m_backend || runId.isEmpty())
        return;
    if (m_reflectionSaving) {
        Q_EMIT reflectionFailed(QStringLiteral("ERR_BUSY"),
                                tr("上一条笔记仍在保存中，请稍候再试。"));
        return;
    }

    const bool cleared = text.trimmed().isEmpty();
    const auto completionContext = m_completion->captureContext();
    m_reflectionSaving = true;
    Q_EMIT reflectionsChanged();

    m_backend->setRunReflection(runId, mood, text.trimmed())
        ->whenDone(this, [this, runId, cleared, draftToken, completionContext]
                   (bool ok, const QVariantMap &payload,
                                                const QString &code,
                                                const QString &message) {
            m_reflectionSaving = false;
            if (!m_completion->isCurrentContext(completionContext)
                || !m_recovery->identityVerified()) {
                // The request can already have been applied to the original
                // database. Do not adopt its row, clear another scope's draft
                // or signal a success that could advance a new result form.
                const QString scopeMessage = tr("记录库连接已变化，本次笔记的保存结果尚未在当前页面确认。请从待处理重新打开。");
                Q_EMIT reflectionsChanged();
                Q_EMIT reflectionFailed(QStringLiteral("ERR_RECOVERY_SCOPE_CHANGED"), scopeMessage);
                showToast(scopeMessage);
                return;
            }
            if (!ok) {
                Q_EMIT reflectionsChanged();
                Q_EMIT reflectionFailed(code, message);
                showToast(message.isEmpty() ? code : message);
                return;
            }
            applySavedReflection(runId, payload, cleared, draftToken);
        });
}

void AppController::applySavedReflection(const QString &runId, const QVariantMap &payload,
                                         bool cleared, const QString &draftToken)
{
    // The dialog can be opened from the dashboard as well as from the detail
    // panel, so the selected run is only touched when it is the very same run.
    const QJsonObject run =
        QJsonObject::fromVariantMap(payload.value(QStringLiteral("run")).toMap());
    m_history->adoptReflection(runId, run.isEmpty()
        ? QJsonValue::fromVariant(payload.value(QStringLiteral("reflection")))
        : run.value(QStringLiteral("reflection")));

    // 通关后弹出：a run whose 心得 was just written - or deliberately cleared -
    // must never make the prompt pop up again in this session.
    m_completion->reflectionSaved(runId);

    m_history->runs()->reload();
    // The just-finished run is usually still the dashboard's current run when
    // the completion prompt is answered; re-read it so its card carries the
    // reflection without waiting for the next unrelated live event.
    refreshCurrentRun();
    refreshReflections();
    // An editor may already contain a newer unsaved draft when this reply
    // arrives. The submitted token clears only its own draft, never that edit.
    m_recovery->markReflectionSaved(runId, draftToken);
    m_recovery->refresh();
    Q_EMIT reflectionsChanged();
    Q_EMIT reflectionSaved(runId, cleared);

    if (cleared) {
        showToast(tr("已清空该记录的笔记"));
        return;
    }
    const QString dutyName = GameNames::shared()->duty(
        run.value(QStringLiteral("content_id")).toVariant(),
        run.value(QStringLiteral("duty_name")).toString());
    showToast(tr("笔记已保存 · %1")
                  .arg(dutyName.isEmpty() ? tr("未知副本") : dutyName));
}

bool AppController::emittedBeforeThisSession(const QVariantMap &event) const
{
    return m_completion->emittedBeforeThisSession(event);
}

void AppController::reflectionPromptShown(const QString &runId)
{
    m_completion->reflectionPromptShown(runId);
}

void AppController::reflectionPromptClosed()
{
    m_completion->reflectionPromptClosed();
}

void AppController::reflectionPromptDeferred(const QString &runId)
{
    m_completion->reflectionPromptDeferred(runId);
}

void AppController::resultConfirmationShown(const QString &runId)
{
    m_completion->resultConfirmationShown(runId);
}

void AppController::resultConfirmationClosed()
{
    m_completion->resultConfirmationClosed();
}

void AppController::resultConfirmationDeferred(const QString &runId)
{
    m_completion->resultConfirmationDeferred(runId);
}

void AppController::readGoalProgress(const QString &runId, const QString &region)
{
    if (runId.isEmpty())
        return;
    m_statistics->requestRegionalAchievement(region.isEmpty() ? QStringLiteral("CN") : region,
        [this, runId](bool ok) { Q_EMIT goalProgressRead(runId, ok); });
}

void AppController::openHistoryForRun(const QVariantMap &run)
{
    if (run.value(QStringLiteral("run_id")).toString().isEmpty())
        return;
    m_history->openRun(run);
    navigate(1);
}

// ---------------------------------------------------------------------------
// Filters
// ---------------------------------------------------------------------------

QVariantList AppController::categoryOptions() const
{
    // $defs/Run.duty_category values: sent back as RunFilter.duty_category, so
    // they stay the Collector's words in every interface language.
    // 团队任务: the category the Collector files and filters standard 24-player
    // raids under (review K3-2).
    return {QStringLiteral("四人迷宫"), QStringLiteral("讨伐歼灭战"),
            QStringLiteral("大型任务"), QStringLiteral("团队任务"),
            QStringLiteral("行会令")};
}

QVariantList AppController::jobOptions() const
{
    return JobCatalog().allJobs();
}

QVariantList AppController::battleJobOptions() const
{
    return JobCatalog().battleJobs();
}

QVariantList AppController::dutyCatalogOptions() const
{
    return DutyCatalog::shared()->allDuties();
}

// 最近打过: one page of the latest runs is plenty for five distinct duties.
// Soft-deleted runs are excluded by the Collector's default filter and skipped again.
void AppController::refreshRecentDuties()
{
    if (!m_backend)
        return;
    QJsonObject sort;
    sort.insert(QStringLiteral("field"), QStringLiteral("matched_at_utc"));
    sort.insert(QStringLiteral("direction"), QStringLiteral("desc"));
    m_backend->queryRuns(QJsonObject(), 1, 50, sort)
        ->whenDone(this, [this](bool ok, const QVariantMap &payload, const QString &,
                                const QString &) {
            // A failed query keeps whatever was shown: the chips are a shortcut,
            // and the list below them still has every duty.
            if (!ok)
                return;
            const QVariantList next = recentDutiesFromRuns(
                QJsonObject::fromVariantMap(payload).value(QStringLiteral("items")).toArray(), 5);
            if (next == m_recentDuties)
                return;
            m_recentDuties = next;
            Q_EMIT recentDutiesChanged();
        });
}

QVariantList AppController::recentDutiesFromRuns(const QJsonArray &runs, int limit)
{
    // Each run is looked up in its own region's catalogue, and the row keeps
    // that region: the dialog offers a record only its own region's duties, so
    // each region has its own \a limit places (review I1-4).
    QVariantList out;
    QSet<QString> seen;
    QHash<QString, int> perRegion;
    for (const auto &value : runs) {
        const QJsonObject run = value.toObject();
        if (run.value(QStringLiteral("soft_deleted")).toBool(false))
            continue;
        const QJsonValue id = run.value(QStringLiteral("content_id"));
        if (!id.isDouble())
            continue;
        const qint64 contentId = static_cast<qint64>(id.toDouble());
        const QVariantMap row = DutyCatalog::shared()->lookup(contentId, run.value(QStringLiteral("region")).toString());
        if (row.isEmpty())
            continue;
        const QString region = row.value(QStringLiteral("region")).toString();
        const QString key = region + QLatin1Char(':') + QString::number(contentId);
        if (seen.contains(key) || perRegion.value(region) >= limit)
            continue;
        seen.insert(key);
        ++perRegion[region];
        out.append(row);
    }
    return out;
}

void AppController::setHistoryFilter(const QVariantMap &filter)
{
    m_history->setHistoryFilter(filter);
}

void AppController::resetHistoryFilter()
{
    m_history->resetHistoryFilter();
}

void AppController::setHistoryRunChecked(const QVariantMap &run, bool checked)
{
    if (!checked || historyMigrationReady())
        m_history->setRunChecked(run, checked);
}
void AppController::setCurrentHistoryPageChecked(bool checked)
{
    if (!checked || historyMigrationReady())
        m_history->setCurrentPageChecked(checked);
}
void AppController::checkAllMatchingHistoryRuns()
{
    if (historyMigrationReady())
        m_history->checkAllMatchingRuns();
}
void AppController::cancelHistoryCheckAll()
{ m_history->cancelCheckAll(); }
void AppController::clearCheckedHistoryRuns()
{ m_history->clearCheckedRuns(); }
void AppController::mutateCheckedHistoryRuns(const QString &action, const QString &reason)
{
    if (historyMigrationReady())
        m_history->mutateCheckedRuns(action, reason);
}
void AppController::assignCheckedHistoryRunsToProfile(int profileId, const QString &reason)
{
    if (historyMigrationReady() && (profileId == 0 || !characterProfilesStale()))
        m_history->assignCheckedRunsToProfile(profileId, reason);
}
void AppController::confirmHistoryFilterChange(bool apply)
{ m_history->confirmHistoryFilterChange(apply); }
void AppController::refreshHistoryRetentionSettings()
{ m_history->refreshRetentionSettings(); }
void AppController::updateHistoryRetentionSettings(int days)
{ m_history->updateRetentionSettings(days); }

void AppController::setNoteImageStore(NoteImageStore *store)
{
    m_imageCleanup->setStore(store);
}

void AppController::retryHistoryImageCleanup()
{
    m_imageCleanup->retry();
}

bool AppController::historyImageCleanupRunning() const
{
    return m_imageCleanup->running();
}

QString AppController::historyImageCleanupFeedback() const
{
    return m_imageCleanup->feedback();
}

void AppController::retranslate()
{
    // Sub-controllers re-announce their own text; these properties are built
    // here, or read from a model this object owns.
    Q_EMIT backendChanged();
    Q_EMIT captureHealthTextChanged();
    Q_EMIT captureSettingsChanged();
    Q_EMIT dashboardChanged();
    Q_EMIT catalogOptionsChanged();
    // 试听 reads the current run's {duty}: in the new language from now on.
    if (m_tts)
        m_tts->setContextValues(announcementValues());
}

// A statistics row without a duty or job identity (未知副本, a zone several
// duties share, 未知职业) has no filter key: RunFilter cannot say "is null", and
// an empty filter would open every run under that row's numbers. Such a row
// stays where it is and says why (review OD-4).
void AppController::showHistoryForContent(const QVariant &contentId, const QString &region)
{
    if (!contentId.isValid() || contentId.isNull()) {
        showToast(tr("这一行的记录没有确定的副本，历史记录无法单独列出它们。"));
        return;
    }
    QVariantMap filter;
    filter.insert(QStringLiteral("content_id"), QVariantList{contentId});
    const QString scope = region.isEmpty() ? recordRegion() : region;
    if (!scope.isEmpty()) filter.insert(QStringLiteral("region"), scope);
    setHistoryFilter(filter);
    clearSelection();
    navigate(1);
}

void AppController::showHistoryForJob(const QVariant &jobId)
{
    if (!jobId.isValid() || jobId.isNull()) {
        showToast(tr("这一行的记录没有识别出职业，历史记录无法单独列出它们。"));
        return;
    }
    QVariantMap filter;
    filter.insert(QStringLiteral("job_id"), QVariantList{jobId});
    if (!recordRegion().isEmpty()) filter.insert(QStringLiteral("region"), recordRegion());
    setHistoryFilter(filter);
    clearSelection();
    navigate(1);
}

// A chart segment counts completions under the statistics pages' region, so
// the list it opens is those runs: the segment's own constraint, 通关, and the
// same region. A segment no filter can name (未识别, 其他副本) sends nothing
// and the chart does not offer the jump.
void AppController::showHistoryForCompletions(const QVariantMap &constraint)
{
    QVariantMap filter;
    for (const QString &key : {QStringLiteral("duty_category"), QStringLiteral("content_id")}) {
        const QVariantList values = constraint.value(key).toList();
        if (!values.isEmpty())
            filter.insert(key, values);
    }
    if (filter.isEmpty())
        return;
    filter.insert(QStringLiteral("result"), QVariantList{QStringLiteral("COMPLETED")});
    if (!recordRegion().isEmpty()) filter.insert(QStringLiteral("region"), recordRegion());
    setHistoryFilter(filter);
    clearSelection();
    navigate(1);
}

// The role chart counts attempts, as the job rows do, so its jump is the
// row's (showHistoryForJob) for several jobs at once.
void AppController::showHistoryForJobs(const QVariantMap &constraint)
{
    const QVariantList jobIds = constraint.value(QStringLiteral("job_id")).toList();
    if (jobIds.isEmpty())
        return;
    QVariantMap filter;
    filter.insert(QStringLiteral("job_id"), jobIds);
    if (!recordRegion().isEmpty()) filter.insert(QStringLiteral("region"), recordRegion());
    setHistoryFilter(filter);
    clearSelection();
    navigate(1);
}

// ---------------------------------------------------------------------------
// Capture commands
// ---------------------------------------------------------------------------

void AppController::setCaptureAdapterId(const QString &adapterId)
{
    // An explicit choice for evidence takes precedence over an outstanding preference save.
    const bool wasPending = m_syncSessionAdapterOnSave;
    m_syncSessionAdapterOnSave = false;
    const QString before = m_capture->adapterId();
    m_capture->setAdapterId(adapterId);
    if (m_capture->adapterId() != before)
        Q_EMIT captureAdapterIdChanged();
    else if (wasPending)
        Q_EMIT validationChanged();
}

void AppController::toggleCapture()
{
    if (!m_maintainerToolsVisible || !captureActionEnabled()) return;
    m_capture->toggle();
}

bool AppController::captureRetryEnabled() const
{
    // StartCapture reads the persisted preference. Wait through the debounce and acknowledgement.
    return captureStatus().value(QStringLiteral("state")).toString() == QLatin1String("FAILED")
        && ffxivRunning() && npcapInstalled() && backendConnected()
        && !captureSettingsPending()
        && m_capture->canRetryFormalCapture();
}

void AppController::retryFailedCapture()
{
    if (captureRetryEnabled())
        m_capture->retryFormalCapture();
}

void AppController::toggleTemplateObservation()
{
    if (templateObservationActionEnabled())
        m_capture->toggleMetadataObservation();
}

void AppController::setTemplateObservationIdentity(bool identity)
{
    m_capture->setIdentityProbe(identity);
}

void AppController::addTemplateObservationMarker(const QString &marker)
{
    m_capture->addMarker(marker);
}

void AppController::addCaptureValidationMarker(const QString &marker)
{
    if (!m_maintainerToolsVisible) return;
    m_capture->addMarker(marker);
}

void AppController::openCaptureValidationFolder()
{
    const QString tracePath =
        m_capture->status().value(QStringLiteral("trace_path")).toString();
    if (tracePath.isEmpty()) {
        showToast(tr("当前验证状态没有 Collector 返回的取证路径。"));
        Q_EMIT mutationFailed(QStringLiteral("ERR_OUTPUT_UNAVAILABLE"),
                              tr("当前验证状态没有 Collector 返回的取证路径。"),
                              QStringLiteral("validation"), QString());
        return;
    }
    const QString directory = QFileInfo(tracePath).absolutePath();
    if (!QDir(directory).exists()) {
        // Folded for display: the raw value carries the account name
        // (docs/privacy-boundary.md section 5).
        showToast(tr("取证文件所在目录已不存在：%1")
                      .arg(Formatters::foldUserPath(directory)));
        return;
    }
    // The second and last shell hand-off in this application; the first is
    // ExportController::openDatabaseFolder(). Both point at a local directory and
    // are built with QUrl::fromLocalFile, which backend data cannot re-scheme.
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(directory))) {
        showToast(tr("无法打开取证文件所在目录：%1")
                      .arg(Formatters::foldUserPath(directory)));
    }
}

void AppController::rescanGame()
{
    if (!m_backend)
        return;
    // The profile status and the validation snapshot are re-read as well: they are
    // the only user-reachable way out of a transient failure, and the exhausted-hint
    // tells the player to 「点重新检测游戏再试」.
    m_capture->refreshProfile();
    m_capture->refreshStatusSnapshot();

    const auto generation = ++m_recoveryStatusReadGeneration;
    const auto connectionGeneration = m_recoveryConnectionGeneration;
    const auto captureRevision = m_recording->captureRevision();
    const auto statusSequence = m_recording->nextStatusSequence();
    m_backend->getStatus()->whenDone(
        this, [this, generation, connectionGeneration, captureRevision, statusSequence]
              (bool ok, const QVariantMap &payload, const QString &code, const QString &message) {
            if (connectionGeneration != m_recoveryConnectionGeneration)
                return;
            // Only the newest status read is adopted. A rescan a later read has
            // superseded still answers the button the player pressed (review I1-5).
            const bool current = generation == m_recoveryStatusReadGeneration;
            if (!ok) {
                if (current) {
                    finishIdentityRead(generation, connectionGeneration, {});
                    showToast(message.isEmpty() ? code : message);
                }
                return;
            }
            if (current) {
                adoptCollectorAnswer(payload, captureRevision, statusSequence);
                // It may have superseded the read that would have named the
                // database, so it names it itself (review I1-5).
                finishIdentityRead(generation, connectionGeneration, payload.value(QStringLiteral("database_path")).toString());
                Q_EMIT backendChanged();
            }
            const QJsonObject status = current ? m_collectorStatus : QJsonObject::fromVariantMap(payload);
            const QJsonObject game = status.value(QStringLiteral("game")).toObject();
            const QJsonObject capture = status.value(QStringLiteral("capture")).toObject();
            // Only a listed client can be chosen; with none listed this is the
            // "nothing running" answer below (review OD-1).
            if (capture.value(QStringLiteral("game_selection_required")).toBool()
                && !capture.value(QStringLiteral("game_processes")).toArray().isEmpty()) {
                showToast(tr("已重新扫描，请在记录对象中选择要记录的游戏窗口。"));
                return;
            }
            if (!game.value(QStringLiteral("running")).toBool(false)) {
                showToast(tr("已重新检测，未找到正在运行的 FF14。"));
                return;
            }
            // The process id, instance count and build are shown in the
            // maintainer section; the player only needs the answer.
            showToast(tr("已重新检测，找到正在运行的 FF14。"));
        });
}

void AppController::rescanAdapters()
{
    if (!m_backend)
        return;
    // The button used to list the cards and nothing else, so pressed while the
    // capture could not read the game it changed nothing (owner 2026-12-03).
    // The Collector now looks at its network paths again and retries a
    // recovery that ran out. Its answer is the capture status the listing's
    // readCollectorStatus() below reads anyway, so a refusal (an older
    // Collector) only leaves the listing to do what it always did.
    m_backend->rescanCapturePaths();
    m_backend->listCaptureAdapters()->whenDone(
        this, [this](bool ok, const QVariantMap &payload, const QString &code,
                     const QString &message) {
            // 「重新检测」 is what the Npcap card says to press after installing
            // or repairing it: the Npcap verdict is part of GetStatus, not of
            // this listing, so it is read again as well (review K2-1).
            readCollectorStatus();
            if (!ok) {
                showToast(message.isEmpty() ? code : message);
                return;
            }
            const QJsonObject object = QJsonObject::fromVariantMap(payload);
            m_captureAdapters =
                object.value(QStringLiteral("adapters")).toArray().toVariantList();
            m_adapterInfo = object;
            m_adapterInfo.remove(QStringLiteral("adapters"));
            Q_EMIT adaptersChanged();

            showToast(object.value(QStringLiteral("npcap_installed")).toBool(false)
                          ? tr("已重新检测到 %1 张网卡")
                                .arg(m_captureAdapters.size())
                          : tr("已重新检测到 %1 张网卡"
                               "（尚未安装 Npcap，暂时不能自动记录）")
                                .arg(m_captureAdapters.size()));
        });
}

// ---------------------------------------------------------------------------
// Mutations
// ---------------------------------------------------------------------------

void AppController::createManualRun(const QVariantMap &fields, const QString &reason)
{
    m_history->createManualRun(fields, reason);
}

void AppController::correctSelectedRun(const QVariantMap &changes, const QString &reason,
                                      const QString &runId, int expectedRevision)
{
    m_history->correctSelectedRun(changes, reason, runId, expectedRevision);
}

void AppController::resolveRunResult(const QString &runId, int revision,
                                    const QString &result, const QString &reason, int jobId)
{
    m_history->resolveRunResult(runId, revision, result, reason, jobId);
}

void AppController::confirmSelectedRunReview(const QString &reason, const QString &runId,
                                             int expectedRevision)
{
    m_history->confirmSelectedRunReview(reason, runId, expectedRevision);
}

void AppController::supplementRunJob(const QString &runId, int revision, int jobId, const QString &reason)
{
    m_history->supplementRunJob(runId, revision, jobId, reason);
}

void AppController::undoSelectedRunRevision(const QString &reason, const QString &runId,
                                            int expectedRevision)
{
    m_history->undoSelectedRunRevision(reason, runId, expectedRevision);
}

void AppController::softDeleteSelectedRun(const QString &reason, const QString &runId,
                                          int expectedRevision)
{
    m_history->softDeleteSelectedRun(reason, runId, expectedRevision);
}

void AppController::restoreSelectedRun(const QString &reason, const QString &runId,
                                       int expectedRevision)
{
    m_history->restoreSelectedRun(reason, runId, expectedRevision);
}

void AppController::updateAchievementBaseline(int goal, int baseline, const QString &reason)
{
    m_statistics->updateAchievementBaseline(goal, baseline, reason);
}

void AppController::createCharacterProfile(const QString &region, const QString &displayName,
                                           int goalCount, int baselineCount, bool makeCurrent,
                                           int identityId)
{
    m_statistics->createCharacterProfile(region, displayName, goalCount, baselineCount, makeCurrent,
                                         identityId);
}

void AppController::bindCharacterIdentity(int identityId, int profileId, const QString &displayName)
{
    m_statistics->bindCharacterIdentity(identityId, profileId, displayName);
}

void AppController::ignoreCharacterIdentity(int identityId)
{
    m_statistics->ignoreCharacterIdentity(identityId);
}

void AppController::askAgainAboutCharacterIdentities(const QString &region)
{
    m_statistics->askAgainAboutCharacterIdentities(region);
}

void AppController::forgetCharacterIdentities(int profileId)
{
    m_statistics->forgetCharacterIdentities(profileId);
}

void AppController::renameCharacterProfile(int profileId, const QString &displayName)
{
    m_statistics->renameCharacterProfile(profileId, displayName);
}

void AppController::selectCharacterProfile(int profileId)
{
    m_statistics->selectCharacterProfile(profileId);
}

void AppController::deleteCharacterProfile(int profileId)
{
    m_statistics->deleteCharacterProfile(profileId);
}

void AppController::completeFirstRun()
{
    if (m_settings)
        m_settings->setFirstRunCompleted(true);
    m_firstRun = false;
    Q_EMIT firstRunChanged();
}

// ---------------------------------------------------------------------------
// Export - delegated to ExportController
// ---------------------------------------------------------------------------

void AppController::setExportTargetOverride(const QString &directory)
{
    m_candidates->setTargetOverride(directory);
    m_export->setTargetOverride(directory);
}

QString AppController::exportTargetOverride() const
{
    return m_export->targetOverride();
}

namespace {
bool canExportHistory(const AppController &app)
{
    if (app.historyCheckAllLoading() || app.historyBatchRunning())
        return false;
    if (app.historyMigrationReady())
        return true;
    // The save dialog freezes these database-local ids before asking for a path.
    const auto filter = app.historyFilter();
    return app.checkedHistoryRunCount() == 0 && !filter.contains(QStringLiteral("profile_id"))
        && !filter.value(QStringLiteral("profile_unassigned")).toBool();
}
} // namespace

void AppController::exportCsv()
{
    if (canExportHistory(*this))
        m_export->exportCsv(m_history->largeCheckedBatchTargets());
}

void AppController::exportJson()
{
    if (canExportHistory(*this))
        m_export->exportJson(m_history->largeCheckedBatchTargets());
}

void AppController::backupDatabase()
{
    m_export->backupDatabase();
}

void AppController::checkDatabaseIntegrity()
{
    m_export->checkDatabaseIntegrity();
}

bool AppController::integrityCheckRunning() const
{
    return m_export->integrityCheckRunning();
}

bool AppController::backupRunning() const
{
    return m_export->backupRunning();
}

QVariantMap AppController::integrityCheckResult() const
{
    return m_export->integrityCheckResult();
}

void AppController::exportDiagnosticsReport()
{
    m_export->exportDiagnosticsReport();
}

void AppController::setDiagnosticsDesktopState(std::function<QJsonObject()> provider)
{
    m_export->setDesktopStateProvider(std::move(provider));
}

void AppController::openDatabaseFolder()
{
    m_export->openDatabaseFolder(
        m_collectorStatus.value(QStringLiteral("database_path")).toString());
}

void AppController::openLogsFolder()
{
    m_export->openLogsFolder();
}

void AppController::copyToClipboard(const QString &text)
{
    auto *clipboard = QGuiApplication::clipboard();
    if (!clipboard) {
        showToast(tr("无法访问剪贴板。"));
        return;
    }
    clipboard->setText(text);
}

QString AppController::systemVersion() const
{
    return QStringLiteral("%1 (%2)").arg(QSysInfo::prettyProductName(), QSysInfo::kernelVersion());
}

void AppController::rereadCaptureStatus()
{
    if (!m_backend)
        return;
    const auto revision = m_recording->captureRevision();
    const auto connectionGeneration = m_recoveryConnectionGeneration;
    m_backend->getCaptureStatus()->whenDone(this,
        [this, revision, connectionGeneration](bool ok, const QVariantMap &payload, const QString &, const QString &) {
            if (!ok || connectionGeneration != m_recoveryConnectionGeneration
                || revision != m_recording->captureRevision()) return;
            adoptCaptureAnswer(QJsonObject::fromVariantMap(payload));
        });
}

void AppController::openNpcapWebsite()
{
    static const QUrl kNpcapUrl(QStringLiteral("https://npcap.com/"));
    if (QDesktopServices::openUrl(kNpcapUrl)) {
        showToast(tr("已打开 Npcap 官方网站，请在浏览器中下载驱动。"));
    } else {
        showToast(tr("没能打开浏览器，请手动访问 https://npcap.com 下载驱动。"));
    }
}

void AppController::openFeedbackPage()
{
    static const QUrl feedbackUrl(
        QStringLiteral("https://github.com/Harendotes-Tang/MentorRouletteRecorder/issues/new/choose"));
    if (!QDesktopServices::openUrl(feedbackUrl))
        showToast(tr("没能打开浏览器，请在 GitHub 的 MentorRouletteRecorder 仓库中提交反馈。"));
}

QString AppController::feedbackEmail() const
{
    return QStringLiteral("mentorrecorder@gmail.com");
}

bool AppController::openFeedbackEmail() const
{
    QUrl url(QStringLiteral("mailto:") + feedbackEmail());
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("subject"), tr("导随记录器意见反馈"));
    url.setQuery(query);
    return QDesktopServices::openUrl(url);
}

void AppController::runDailyBackupIfDue()
{
    m_dailyBackup->runIfDue();
}

void AppController::setTodayForTest(std::function<QDate()> today)
{
    m_dailyBackup->setTodayForTest(std::move(today));
}

void AppController::setDailyBackupCheckMsForTest(int milliseconds)
{
    m_dailyBackup->setCheckIntervalForTest(milliseconds);
}

void AppController::setBackupAfterDutyMsForTest(int milliseconds)
{
    m_dailyBackup->setAfterDutyIntervalForTest(milliseconds);
}

void AppController::showToast(const QString &message)
{
    m_toastMessage = message;
    Q_EMIT toastChanged();
    m_toastTimer.start(kToastMs);
}

void AppController::raiseServiceUnavailable(const QString &reason)
{
    if ((m_backend && m_backend->isConnected()) || !m_serviceUnavailableMessage.isEmpty())
        return;
    m_serviceNoticeTimer.stop();
    // Neutral: true of a refused start, a missing program and a service that is
    // running but not answering alike; the reason sentence says which.
    m_serviceUnavailableMessage = tr("后台服务不可用，暂时不能自动记录。%1").arg(reason);
    ++m_serviceNoticeSerial;
    Q_EMIT serviceUnavailable();
}

void AppController::noticeMissingCollector()
{
    if (m_collector && m_collector->state() == CollectorProcess::State::Missing)
        raiseServiceUnavailable(m_collector->statusText());
}

void AppController::setServiceNoticeDelayForTest(int milliseconds)
{
    m_serviceNoticeTimer.setInterval(milliseconds);
    if (m_serviceNoticeTimer.isActive())
        m_serviceNoticeTimer.start();
}

QString AppController::errorText(const QString &message, const QString &code) const
{
    QString sentence =
        message.isEmpty() ? tr("操作没有完成，原因不明。") : message;
    if (!m_maintainerToolsVisible || code.isEmpty())
        return sentence;
    return sentence + QStringLiteral(" (") + code + QLatin1Char(')');
}

} // namespace mr
