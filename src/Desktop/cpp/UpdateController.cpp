#include "UpdateController.h"

#include "AppSettings.h"
#include "CollectorProcess.h"
#include "CollectorText.h"
#include "IBackend.h"
#include "TrayController.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QMetaType>
#include <QPointer>
#include <QRegularExpression>

#include <utility>

namespace mr {
namespace {

// $defs/UpdateDownload.state; anything else (IDLE, or a state a later Collector
// adds) reads as nothing under way.
constexpr QLatin1StringView kIdle("IDLE");
constexpr QLatin1StringView kDownloading("DOWNLOADING");
constexpr QLatin1StringView kVerifying("VERIFYING");
constexpr QLatin1StringView kReady("READY");
constexpr QLatin1StringView kFailed("FAILED");
constexpr int kReminderDelayMs = 24 * 60 * 60 * 1000;

bool matchesRelease(const QUrl &url, const QString &version)
{
    if (!UpdateController::isReleaseUrl(url) || url.hasQuery() || url.hasFragment())
        return false;
    const QString path = url.path(QUrl::FullyDecoded).section(QLatin1Char('/'), 3);
    if (url.host() == QLatin1String("gitcode.com"))
        return path == QStringLiteral("releases/v") + version;
    // Collectors predating regional targeting supplied only the latest page.
    return path == QLatin1String("releases/latest") || path == QStringLiteral("releases/tag/v") + version;
}

bool matchesInstaller(const QUrl &url, const QString &version)
{
    return !version.isEmpty() && UpdateController::isInstallerUrl(url)
           && url.path(QUrl::FullyDecoded).endsWith(
               QStringLiteral("/releases/download/v%1/MentorRecorder-%1-setup.exe").arg(version));
}

QString megabytes(qint64 bytes)
{
    return QString::number(static_cast<double>(bytes) / (1024.0 * 1024.0), 'f', 1);
}

} // namespace

UpdateController::UpdateController(QObject *parent)
    : QObject(parent)
    , m_openUrl([](const QUrl &url) { return QDesktopServices::openUrl(url); })
    // The shell opens the file, as it opens an address: the installer's own
    // manifest asks Windows for elevation, and a declined prompt is a failed
    // start (false), never a crash of this process.
    , m_launchInstaller([](const QString &path) {
        return QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    })
    , m_quit([] { TrayController::quitApplication(); })
    , m_errorText([](const QString &message, const QString &) { return message; })
    , m_dataDirectory([] { return CollectorProcess::collectorDataDirectory(); })
{
    m_pollTimer.setSingleShot(true);
    m_pollTimer.setInterval(kDownloadPollMs);
    connect(&m_pollTimer, &QTimer::timeout, this, &UpdateController::statusRefreshRequested);
    m_reminderTimer.setSingleShot(true);
    // A day exceeds the Windows precise timer range. Recheck the UTC deadline on wakeup.
    connect(&m_reminderTimer, &QTimer::timeout, this, [this] {
        refreshSecurityReminder();
        Q_EMIT changed();
    });
    // Nothing is re-read and nothing is hashed once the application is leaving.
    if (auto *application = QCoreApplication::instance())
        connect(application, &QCoreApplication::aboutToQuit, this, &UpdateController::stopForQuit);
    // Every sentence is built when it is read; installProblem is a recipe.
    onLanguageChanged(this, [this] { Q_EMIT changed(); });
}

UpdateController::~UpdateController() = default;

void UpdateController::setSettings(AppSettings *settings)
{
    m_settings = settings;
    refreshSecurityReminder();
    Q_EMIT changed();
}

void UpdateController::setBackend(IBackend *backend)
{
    if (m_backend)
        disconnect(m_backend, nullptr, this, nullptr);
    m_backend = backend;
    if (m_backend) {
        connect(m_backend, &IBackend::connectionChanged, this, [this] {
            if (!m_backend)
                return;
            if (!m_backend->isConnected()) {
                // A dropped pipe ends the re-read; the next connection reads
                // the status again and resumes it if the download still runs.
                stopPolling();
                return;
            }
            // A Collector that comes back may be a newer one.
            m_downloadRefused = false;
        });
    }
    Q_EMIT changed();
}

void UpdateController::setUrlOpener(UrlOpener opener)
{
    if (opener)
        m_openUrl = std::move(opener);
}

void UpdateController::setInstallerLauncher(InstallerLauncher launcher)
{
    if (launcher)
        m_launchInstaller = std::move(launcher);
}

void UpdateController::setQuitter(Quitter quitter)
{
    if (quitter)
        m_quit = std::move(quitter);
}

void UpdateController::setRunProbe(RunProbe probe)
{
    m_runProbe = std::move(probe);
}

void UpdateController::setPrivacySettingsPending(bool pending)
{
    if (m_privacySettingsPending == pending)
        return;
    m_privacySettingsPending = pending;
    if (pending && verifyingInstaller()) {
        releaseInstaller();
        Q_EMIT toastRequested(tr("正在保存联网设置，已停止校验安装包。请在保存后重新点击「立即安装」。"));
    }
    Q_EMIT changed();
}

void UpdateController::setErrorFormatter(ErrorFormatter formatter)
{
    if (formatter)
        m_errorText = std::move(formatter);
}

void UpdateController::setDataDirectoryProvider(DirectoryProvider provider)
{
    if (provider)
        m_dataDirectory = std::move(provider);
}

void UpdateController::setDownloadPollMs(int milliseconds)
{
    m_pollTimer.setInterval(qMax(1, milliseconds));
}

void UpdateController::setHashSliceBytes(qint64 bytes)
{
    m_hashSliceBytes = qMax<qint64>(1, bytes);
}

QString UpdateController::currentVersion()
{
#ifdef MR_APP_VERSION
    return QStringLiteral(MR_APP_VERSION);
#else
    return {};
#endif
}

QString UpdateController::headline() const
{
    if (!updateAvailable() || m_state.latestVersion.isEmpty())
        return {};
    if (securityUpdate() && !dismissed())
        return tr("%1 版包含安全修复，强烈建议尽快更新").arg(m_state.latestVersion);
    return tr("有新版本 %1").arg(m_state.latestVersion);
}

QString UpdateController::detail() const
{
    if (!downloadSupported()) {
        return tr("当前 %1。点「下载新版本」用浏览器下载安装包，再自行运行安装。")
            .arg(currentVersion());
    }
    return tr("当前 %1。点「下载安装包」只下载安装包并校验；"
              "准备好后，再点「立即安装」启动安装程序。")
        .arg(currentVersion());
}

bool UpdateController::dismissed() const
{
    if (m_state.latestVersion.isEmpty())
        return false;
    if (securityUpdate())
        return m_reminderTimer.isActive();
    const QString remembered =
        m_settings ? m_settings->dismissedUpdateVersion() : m_dismissedVersion;
    return remembered == m_state.latestVersion;
}

void UpdateController::refreshSecurityReminder()
{
    m_reminderTimer.stop();
    if (!securityUpdate())
        return;
    if (m_settings) {
        m_snoozedVersion = m_state.securityVersion;
        m_remindAtUtc = m_settings->securityReminderAt(m_snoozedVersion);
    }
    if (m_snoozedVersion != m_state.securityVersion)
        return;
    const qint64 remaining = QDateTime::currentDateTimeUtc().msecsTo(m_remindAtUtc);
    if (remaining > 0 && remaining <= kReminderDelayMs)
        m_reminderTimer.start(static_cast<int>(remaining));
}

bool UpdateController::isReleaseUrl(const QUrl &url)
{
    const bool mirror = url.host() == QLatin1String("gitcode.com");
    if (!url.isValid() || url.scheme() != QLatin1String("https")
        || (url.host() != QLatin1String("github.com") && !mirror) || !url.userInfo().isEmpty()
        || url.port() != -1) {
        return false;
    }
    // github.com serves everybody's releases; only this project's may be
    // offered (review OH-4). Judged on the fully decoded path, segment by
    // segment, so neither "..", an encoded one, nor a look-alike repository
    // name can walk out of it.
    static const QStringList kProject{QStringLiteral("Harendotes-Tang"),
                                      QStringLiteral("MentorRouletteRecorder")};
    const QStringList segments = url.path(QUrl::FullyDecoded).split(QLatin1Char('/'));
    if (segments.size() < 3 || !segments.first().isEmpty())
        return false;
    for (int index = 0; index < kProject.size(); ++index) {
        if (segments.at(index + 1).compare(kProject.at(index), Qt::CaseInsensitive) != 0)
            return false;
    }
    for (const QString &segment : segments) {
        if (segment == QLatin1String(".") || segment == QLatin1String("..")
            || segment.contains(QLatin1Char('\\')))
            return false;
    }
    if (mirror) {
        // Mirror links name a formal version and this project's exact artifact;
        // API/CDN addresses are never opened by the Desktop.
        if (url.hasQuery() || url.hasFragment())
            return false;
        static const QRegularExpression version(QStringLiteral("\\Av[0-9]+\\.[0-9]+\\.[0-9]+\\z"));
        if (segments.size() == 5)
            return segments.at(3) == QLatin1String("releases")
                   && version.match(segments.at(4)).hasMatch();
        return segments.size() == 7 && segments.at(3) == QLatin1String("releases")
               && segments.at(4) == QLatin1String("download")
               && version.match(segments.at(5)).hasMatch()
               && segments.at(6) == QStringLiteral("MentorRecorder-%1-setup.exe")
                                       .arg(segments.at(5).mid(1));
    }
    return true;
}

bool UpdateController::isInstallerUrl(const QUrl &url)
{
    if (!isReleaseUrl(url) || url.hasQuery() || url.hasFragment())
        return false;
    // "", owner, repository, "releases", "download", tag, file - counted on the
    // decoded path, as isReleaseUrl judges it, so an encoded "/" is one more
    // segment and not a way into another directory.
    static const QLatin1String kInstallerSuffix("-setup.exe");
    const QStringList segments = url.path(QUrl::FullyDecoded).split(QLatin1Char('/'));
    return segments.size() == 7 && segments.at(3) == QLatin1String("releases")
           && segments.at(4) == QLatin1String("download") && !segments.at(5).isEmpty()
           && segments.at(6).size() > kInstallerSuffix.size()
           && segments.at(6).endsWith(kInstallerSuffix, Qt::CaseInsensitive);
}

QString UpdateController::downloadMessage(const Download &download)
{
    return collector_text::render(download.messageRef, download.message);
}

UpdateController::Download UpdateController::downloadFrom(const QVariant &raw)
{
    Download download;
    if (raw.typeId() != QMetaType::QVariantMap)
        return download;
    const QVariantMap object = raw.toMap();
    download.present = true;
    download.state = object.value(QStringLiteral("state")).toString();
    download.version = object.value(QStringLiteral("version")).toString();
    download.filePath = object.value(QStringLiteral("file_path")).toString();
    download.sha256 = object.value(QStringLiteral("sha256")).toString();
    download.failure = object.value(QStringLiteral("failure")).toString();
    download.message = object.value(QStringLiteral("message")).toString();
    download.messageRef = object.value(QStringLiteral("message_ref"));
    download.mirrorOfferId = object.value(QStringLiteral("mirror_offer_id")).toString();
    download.mirrorOutcome = object.value(QStringLiteral("mirror_outcome")).toString();
    download.receivedBytes = qMax<qint64>(0, object.value(QStringLiteral("received_bytes")).toLongLong());
    const QVariant total = object.value(QStringLiteral("total_bytes"));
    download.totalBytes = total.isValid() && !total.isNull() ? qMax<qint64>(0, total.toLongLong()) : -1;
    return download;
}

void UpdateController::invalidateEligibility()
{
    ++m_eligibilityGeneration;
    m_checking = false;
    m_downloadRequestOut = false;
    // Keep explicit reinstall consent until the refreshed snapshot identifies the target.
    m_resolvedMirrorOfferId.clear();
    m_mirrorSwitchNeedsConfirmation = false;
    stopPolling();
    stopVerification();
    refreshFromStatus({});
}

void UpdateController::fenceAnswers()
{
    ++m_answerFence;
    m_statusRefreshPending = true;
}

void UpdateController::refreshFromStatus(const QVariantMap &status)
{
    adoptStatus(status, false);
}

void UpdateController::refreshFromFreshStatus(const QVariantMap &status)
{
    adoptStatus(status, true);
}

void UpdateController::adoptStatus(const QVariantMap &status, bool fresh)
{
    const QVariant raw = status.value(QStringLiteral("update"));
    const bool available = raw.typeId() == QMetaType::QVariantMap;
    const QVariantMap update = available ? raw.toMap() : QVariantMap();

    State next;
    next.available = available;
    next.enabled = update.value(QStringLiteral("enabled")).toBool();
    // Only the Collector decides which version is newer and applicable.
    next.latestVersion = update.value(QStringLiteral("latest_version")).toString();
    next.updateAvailable = next.enabled && !next.latestVersion.isEmpty()
                           && update.value(QStringLiteral("update_available")).toBool();
    if (next.updateAvailable)
        next.securityVersion = update.value(QStringLiteral("security_version")).toString();
    next.lastCheckedAtUtc = update.value(QStringLiteral("last_checked_at_utc")).toString();
    // The address is kept only if this process would be willing to open it, so
    // no view can offer a button that leads somewhere else.
    const QString url = update.value(QStringLiteral("release_url")).toString();
    if (next.enabled && matchesRelease(QUrl(url), next.latestVersion))
        next.releaseUrl = url;
    const QString installer = update.value(QStringLiteral("installer_url")).toString();
    if (next.enabled && matchesInstaller(QUrl(installer), next.latestVersion))
        next.installerUrl = installer;
    // The download as the Collector reports it. Nothing here is decided by
    // this process: the file is checked only when 立即安装 is pressed.
    next.download = downloadFrom(update.value(QStringLiteral("download")));

    // An actual update snapshot can withdraw or replace the file while it is held.
    // A status read without the update projection supplies no new decision.
    if (available && (!next.enabled || next.latestVersion != m_reinstallVersion
            || next.download.state == kIdle || next.download.state == kFailed))
        m_reinstallVersion.clear();
    // The file 立即安装 is checking, or has checked and holds until a status read owed
    // since stats_invalidated has answered (m_awaitingStatus).
    const Installer *held = m_awaitingStatus ? &*m_awaitingStatus : nullptr;
    if (m_hasher)
        held = &m_pendingInstaller;
    if (held && available && (!next.readyForInstall(m_reinstallVersion)
            || next.latestVersion != held->version
            || next.download.filePath != held->path || next.download.sha256 != held->sha256))
        stopVerification();
    const bool sameDownload = next.download == m_state.download;
    const bool changedState = !(next == m_state);
    const bool refreshReminder = next.securityVersion != m_state.securityVersion
                                 || (m_reminderTimer.isActive() && QDateTime::currentDateTimeUtc() >= m_remindAtUtc);
    m_state = std::move(next);
    if (refreshReminder)
        refreshSecurityReminder();
    updatePolling(available);
    // A sentence about the last 立即安装 is about that one READY file only.
    const bool problemStale = !m_installProblem.isEmpty()
                              && (!sameDownload || m_state.download.state != kReady);
    if (problemStale)
        m_installProblem.clear();
    if (changedState || problemStale || refreshReminder)
        Q_EMIT changed();

    // The first status read sent after fenceAnswers() ends the wait it began. A file
    // checked meanwhile starts now if that status still offers it (checked above);
    // a status without the update projection decides nothing, so it is let go of.
    if (!fresh || !std::exchange(m_statusRefreshPending, false) || !m_awaitingStatus)
        return;
    if (!available) {
        stopVerification();
        Q_EMIT changed();
        return;
    }
    const Installer checked = std::move(*m_awaitingStatus);
    m_awaitingStatus.reset();
    launchVerified(checked);
}

bool UpdateController::downloadRunning() const
{
    return m_state.download.state == kDownloading || m_state.download.state == kVerifying;
}

void UpdateController::updatePolling(bool projectionAvailable)
{
    // A read that failed leaves the projection blank for a moment; it does not
    // end the download, so the re-read carries on while the pipe is up. Every
    // read that names a state decides afresh.
    if (projectionAvailable)
        m_polling = downloadRunning();
    if (m_quitting || (m_polling && m_backend && !m_backend->isConnected()))
        m_polling = false;
    // At most one read per interval: the single-shot timer is armed again by
    // the next status adopted after it fired, normally that read's answer.
    if (!m_polling)
        m_pollTimer.stop();
    else if (!m_pollTimer.isActive())
        m_pollTimer.start();
}

void UpdateController::stopPolling()
{
    m_polling = false;
    m_pollTimer.stop();
}

void UpdateController::stopForQuit()
{
    m_quitting = true;
    stopPolling();
    const bool wasVerifying = verifyingInstaller();
    releaseInstaller();
    if (wasVerifying)
        Q_EMIT changed();
}

void UpdateController::releaseInstaller()
{
    if (m_hasher) {
        m_hasher->cancel();
        m_hasher.reset();
    }
    m_pendingInstaller = {};
    m_awaitingStatus.reset();
    m_heldInstaller.release();
}

void UpdateController::stopVerification()
{
    const bool wasVerifying = verifyingInstaller();
    releaseInstaller();
    if (wasVerifying)
        Q_EMIT toastRequested(tr("适用版本有变化，已停止校验安装包，没有启动安装程序。"));
}

void UpdateController::showReleasePage(const QString &opened)
{
    const QUrl url(m_state.releaseUrl);
    if (!isReleaseUrl(url)) {
        Q_EMIT toastRequested(tr("后台服务未提供可用的发布页地址，无法打开更新说明。"));
        return;
    }
    if (!m_openUrl(url)) {
        Q_EMIT toastRequested(tr("无法打开浏览器，请自行前往项目发布页下载新版本。"));
        return;
    }
    Q_EMIT toastRequested(opened);
}

bool UpdateController::refusedWhileStatusOwed()
{
    // stats_invalidated may have changed which version applies: no address is handed
    // to the browser until the status read it asked for has answered.
    if (!m_statusRefreshPending)
        return false;
    Q_EMIT toastRequested(tr("正在确认适用的版本，请稍后再试。"));
    return true;
}

void UpdateController::openReleasePage()
{
    if (refusedWhileStatusOwed())
        return;
    showReleasePage(tr("已打开更新说明。"
                       "可在发布页查看详情并自行下载。"));
}

void UpdateController::openInstallerDownload()
{
    if (refusedWhileStatusOwed())
        return;
    if (!updateAvailable() && !m_state.readyForInstall(m_reinstallVersion))
        return;
    const QUrl url(m_state.installerUrl);
    if (!isInstallerUrl(url)) {
        // A Collector that names no installer, or none this process would open:
        // the release page, where the player downloads it by hand.
        showReleasePage(tr("没有可用的安装包地址，已打开发布页。"
                           "请在页面中下载新版本。"));
        return;
    }
    if (!m_openUrl(url)) {
        Q_EMIT toastRequested(tr("无法打开浏览器，请自行前往项目发布页下载新版本。"));
        return;
    }
    // The browser downloads; this process fetched nothing and starts nothing.
    Q_EMIT toastRequested(m_state.latestVersion.isEmpty()
        ? tr("已向浏览器发送新版本的安装包下载请求。"
             "请在浏览器中确认下载结果，下载后自行运行安装包。")
        : tr("已向浏览器发送 %1 版的安装包下载请求。"
             "请在浏览器中确认下载结果，下载后自行运行安装包。")
              .arg(m_state.latestVersion));
}

QString UpdateController::checkSentence(const QVariantMap &payload) const
{
    const QString outcome = payload.value(QStringLiteral("outcome")).toString();
    if (outcome == QLatin1String("DISABLED"))
        return tr("「检查新版本并提示」已关闭，打开后才能检查。");
    if (outcome == QLatin1String("BLOCKED"))
        return tr("此电脑已停用更新检查。");
    if (securityUpdate() && !dismissed())
        return headline();

    // CHECKED: a check ran, and how it ended is the answer's own
    // update.last_outcome. The verdict is read back from the state the answer
    // was just adopted into, so the sentence and the version row cannot
    // disagree.
    if (updateAvailable() && !m_state.latestVersion.isEmpty() && downloadSupported())
        return tr("有新版本 %1，可以点「下载安装包」。").arg(m_state.latestVersion);
    if (updateAvailable() && !m_state.latestVersion.isEmpty())
        return tr("有新版本 %1，可以点「下载新版本」下载。").arg(m_state.latestVersion);
    const QVariantMap update = payload.value(QStringLiteral("update")).toMap();
    if (!updateAvailable()
        && update.value(QStringLiteral("last_outcome")).toString() == QLatin1String("OK")) {
        return tr("已是最新版本（%1）。").arg(currentVersion());
    }
    // NOT_FOUND, TIMEOUT, DNS_OR_CONNECT and anything a later Collector adds:
    // one sentence for all of them, and never the token itself.
    return tr("检查更新失败，网络或发布页暂时不可用，请稍后再试。");
}

void UpdateController::checkNow()
{
    // The same predicate the buttons are enabled by: a Collector that sends no
    // update projection is also too old to answer this message, one that has
    // the setting off would only answer DISABLED, and a request already out is
    // waited for rather than sent twice.
    if (!canCheck())
        return;
    const auto generation = m_eligibilityGeneration;
    const auto fence = m_answerFence;
    m_checking = true;
    Q_EMIT changed();
    m_backend->checkUpdateNow()->whenDone(this,
        [this, generation, fence](bool ok, const QVariantMap &payload, const QString &, const QString &) {
        if (generation != m_eligibilityGeneration)
            return;
        m_checking = false;
        if (!ok) {
            // No reply, a refusal from a Collector too old for the message, or
            // a deadline: one sentence, and nothing about the state changes.
            Q_EMIT changed();
            Q_EMIT toastRequested(tr("检查失败，请稍后再试。"));
            return;
        }
        // The answer carries `update` under exactly the key a status does, so
        // the one projection this class has adopts it unchanged.
        adoptUpdateAnswer(payload, fence);
        Q_EMIT toastRequested(checkSentence(payload));
    });
}

// ---------------------------------------------------------------------------
// 下载安装包
// ---------------------------------------------------------------------------

bool UpdateController::State::readyForInstall(const QString &reinstallVersion) const
{
    return enabled && download.state == kReady && !latestVersion.isEmpty()
           && download.version == latestVersion && (updateAvailable || latestVersion == reinstallVersion);
}

QString UpdateController::downloadPhase() const
{
    if (!m_state.available || !m_state.enabled)
        return {};
    if (!downloadSupported())
        return updateAvailable() ? QStringLiteral("browser") : QString();
    const QString &state = m_state.download.state;
    if (state == kDownloading)
        return QStringLiteral("downloading");
    if (state == kVerifying)
        return QStringLiteral("verifying");
    if (m_state.readyForInstall(m_reinstallVersion))
        return QStringLiteral("ready");
    // A failure is offered a 重试 only while there is something to download;
    // otherwise (重新下载最新正式版 with nothing newer known) it was said once.
    // NO_UPDATE may describe a stale request for a different region's build.
    // A new offer needs a fresh click, not a retry of that old request.
    if (state == kFailed && m_state.download.failure != QLatin1String("NO_UPDATE"))
        return updateAvailable() ? QStringLiteral("failed") : QString();
    // IDLE, or a state a later Collector adds: what there is to offer.
    return updateAvailable() ? QStringLiteral("offer") : QString();
}

QString UpdateController::downloadActionText() const
{
    const QString phase = downloadPhase();
    if (phase == QLatin1String("browser"))
        return tr("下载新版本");
    if (phase == QLatin1String("offer"))
        return tr("下载安装包");
    if (phase == QLatin1String("downloading") || phase == QLatin1String("verifying"))
        return tr("取消");
    // While 立即安装 checks the installer once more the button keeps its label,
    // disabled, and its turning ring (busy on verifyingInstaller) shows the wait.
    if (phase == QLatin1String("ready"))
        return tr("立即安装");
    if (phase == QLatin1String("failed"))
        return tr("重试");
    return {};
}

bool UpdateController::downloadActionEnabled() const
{
    const QString phase = downloadPhase();
    if (phase.isEmpty() || (phase == QLatin1String("ready") && m_privacySettingsPending))
        return false;
    if (phase == QLatin1String("browser"))
        return true;
    return !m_downloadRequestOut && !verifyingInstaller();
}

QString UpdateController::installerName() const
{
    const QString &version = m_state.download.version;
    return version.isEmpty() ? tr("新版本的安装程序") : tr("%1 版的安装程序").arg(version);
}

QString UpdateController::downloadStatusText() const
{
    const QString phase = downloadPhase();
    const Download &download = m_state.download;
    if (phase == QLatin1String("downloading")) {
        if (download.totalBytes > 0) {
            const qint64 percent = qBound(static_cast<qint64>(0), download.receivedBytes * 100 / download.totalBytes,
                                          static_cast<qint64>(100));
            // One arg() call: the version in installerName() comes from the release, and a
            // chained call would also replace a "%2" in it.
            return tr("%1：已下载 %2%（%3 / %4 MB）")
                .arg(installerName(), QString::number(percent), megabytes(download.receivedBytes),
                     megabytes(download.totalBytes));
        }
        return tr("%1：已下载 %2 MB").arg(installerName(), megabytes(download.receivedBytes));
    }
    if (phase == QLatin1String("verifying"))
        return tr("%1：已下载完毕，正在校验安装包…").arg(installerName());
    if (phase == QLatin1String("ready")) {
        if (verifyingInstaller())
            return tr("%1：正在再次校验安装包，通过后启动安装程序并关闭本软件。").arg(installerName());
        return tr("%1：已下载并通过校验，尚未安装。点「立即安装」启动安装程序，本软件随后关闭；"
                  "请按 Windows 提示完成安装。")
            .arg(installerName());
    }
    if (phase == QLatin1String("failed")) {
        // The Collector's own sentence; never the failure token.
        if (!download.message.isEmpty())
            return downloadMessage(download);
        return tr("下载没有完成。可以点「重试」，或点「在浏览器中下载」改用浏览器下载。");
    }
    return {};
}

qreal UpdateController::downloadProgress() const
{
    const Download &download = m_state.download;
    if (download.totalBytes <= 0)
        return -1;
    return qBound(0.0, static_cast<double>(download.receivedBytes) / static_cast<double>(download.totalBytes), 1.0);
}

bool UpdateController::browserFallbackOffered() const
{
    const QString phase = downloadPhase();
    return phase == QLatin1String("failed")
           || (phase == QLatin1String("ready") && !m_installProblem.isEmpty());
}

bool UpdateController::downloadEngaged() const
{
    const QString phase = downloadPhase();
    return phase == QLatin1String("downloading") || phase == QLatin1String("verifying")
           || phase == QLatin1String("ready");
}

bool UpdateController::canReinstall() const
{
    return enabled() && !m_state.latestVersion.isEmpty() && downloadSupported()
           && !downloadRunning() && !m_downloadRequestOut && !verifyingInstaller();
}

void UpdateController::downloadAction()
{
    const QString phase = downloadPhase();
    if (phase == QLatin1String("browser"))
        openInstallerDownload();
    else if (phase == QLatin1String("offer") || phase == QLatin1String("failed"))
        startDownload();
    else if (phase == QLatin1String("downloading") || phase == QLatin1String("verifying"))
        cancelDownload();
    else if (phase == QLatin1String("ready"))
        install();
}

void UpdateController::startDownload()
{
    const QString phase = downloadPhase();
    if (phase != QLatin1String("offer") && phase != QLatin1String("failed"))
        return;
    sendStart(false);
}

void UpdateController::reinstallLatest()
{
    if (!canReinstall())
        return;
    sendStart(true);
}

void UpdateController::sendStart(bool reinstall)
{
    if (!m_backend || m_downloadRequestOut)
        return;
    const QString expectedVersion = latestVersion();
    const auto generation = m_eligibilityGeneration;
    const auto fence = m_answerFence;
    m_downloadRequestOut = true;
    m_installProblem.clear();
    Q_EMIT changed();
    const Download before = m_state.download;
    BackendReply *reply = m_backend->startUpdateDownload(reinstall, expectedVersion);
    const QPointer<BackendReply> guard(reply);
    reply->whenDone(this,
        [this, guard, before, expectedVersion, reinstall, generation, fence](
            bool ok, const QVariantMap &payload, const QString &code, const QString &message) {
        if (generation != m_eligibilityGeneration) {
            // The state it reports predates a change made here and is not adopted.
            // The consent it confirms is kept: refreshFromStatus lets it stand only
            // while a fresh status still offers exactly that version.
            const QString consent = reinstall ? expectedVersion : QString();
            if (ok && consent != m_reinstallVersion) {
                m_reinstallVersion = consent;
                Q_EMIT changed();
            }
            return;
        }
        m_downloadRequestOut = false;
        // A newer status may already have withdrawn the offer while the reply
        // was in flight. Never restore that offer or fall back to its URL.
        if (!enabled() || latestVersion() != expectedVersion) {
            Q_EMIT changed();
            if (enabled())
                Q_EMIT toastRequested(tr("适用版本已变化，请重新确认后再下载。"));
            return;
        }
        if (ok) {
            m_reinstallVersion = reinstall ? expectedVersion : QString();
            adoptUpdateAnswer(payload, fence);
            const Download &after = m_state.download;
            if (latestVersion() != expectedVersion) {
                Q_EMIT toastRequested(tr("适用版本已变化，请重新确认后再下载。"));
                return;
            }
            // No place shows a failure while nothing newer is on offer.
            if (after.state == kFailed && !updateAvailable()) {
                Q_EMIT toastRequested(after.message.isEmpty()
                                          ? tr("没有开始下载，请稍后再试。")
                                          : downloadMessage(after));
            } else if (after.state == kIdle
                       || (after.state == kFailed && before.state == kFailed
                           && after.failure == before.failure)) {
                // The Collector starts at most one download every few seconds,
                // and none while a cancelled one is still finishing; it then
                // answers with the download as it was. Said once, the way a
                // refusal is, and nothing about the state is called failed.
                Q_EMIT toastRequested(tr("没有开始下载，请稍候几秒再试。"));
            }
            return;
        }
        Q_EMIT changed();
        // A Collector without the feature refuses the message; one from before
        // expected_version refuses that field. Any other refusal is reported as it is
        // (review 2026-12-16 M11).
        const bool olderCollector = BackendReply::isUnknownMessage(guard)
            || collector_text::refusesUnknownField(guard, code, message, QStringLiteral("expected_version"));
        if (olderCollector && updateAvailable()) {
            // A Collector without the feature: the click asked for the
            // installer, and the browser is how this build got it before.
            m_downloadRefused = true;
            Q_EMIT changed();
            openInstallerDownload();
            return;
        }
        Q_EMIT toastRequested(m_errorText(tr("暂未确认下载是否开始，请稍后查看进度。"), code));
    });
}

void UpdateController::cancelDownload()
{
    if (!m_backend || m_downloadRequestOut || !downloadRunning())
        return;
    const auto generation = m_eligibilityGeneration;
    const auto fence = m_answerFence;
    m_downloadRequestOut = true;
    Q_EMIT changed();
    m_backend->cancelUpdateDownload()->whenDone(this,
        [this, generation, fence](bool ok, const QVariantMap &payload, const QString &code, const QString &) {
        if (generation != m_eligibilityGeneration)
            return;
        m_downloadRequestOut = false;
        if (ok) {
            adoptUpdateAnswer(payload, fence);
            return;
        }
        Q_EMIT changed();
        Q_EMIT toastRequested(m_errorText(tr("暂未确认下载是否取消，请稍后查看下载状态。"), code));
    });
}

QString UpdateController::mirrorOfferId() const
{
    const auto &download = m_state.download;
    if (!downloadSupported() || !m_backend->isConnected() || !m_state.enabled || download.state != kDownloading
        || download.mirrorOfferId == m_resolvedMirrorOfferId) {
        return {};
    }
    return download.mirrorOfferId;
}

QString UpdateController::mirrorNotice() const
{
    return mirrorNoticeFor(m_state.download.mirrorOutcome);
}

QString UpdateController::mirrorNoticeFor(const QString &outcome)
{
    // Only the not_switched_* outcomes follow a 「切换到 GitCode」 that did not happen;
    // switched, declined, none and any value this build does not know say nothing.
    // The outcome arrives only with the final READY / FAILED snapshot, so the sentences
    // speak of a download that is over (audit 2026-11-26 I3-3).
    if (outcome == QLatin1String("not_switched_faster_primary"))
        return tr("没有切换到 GitCode：GitHub 的下载比镜像更快，这次下载继续使用了 GitHub。");
    if (outcome == QLatin1String("not_switched_mirror_unavailable"))
        return tr("没有切换到 GitCode：镜像暂时无法使用，这次下载继续使用了 GitHub。");
    if (outcome == QLatin1String("not_switched_primary_ended"))
        return tr("没有切换到 GitCode：切换生效之前，GitHub 的下载已经结束。");
    return {};
}

void UpdateController::resolveMirrorOffer(const QString &offerId, bool useGitCode)
{
    if (offerId.isEmpty() || offerId != mirrorOfferId())
        return;

    m_resolvedMirrorOfferId = offerId;
    m_mirrorSwitchNeedsConfirmation = false;
    const QString version = m_state.download.version;
    m_backend->resolveUpdateMirrorOffer(offerId, useGitCode)->whenDone(this,
        [this, offerId, useGitCode, version](bool ok, const QVariantMap &payload, const QString &code, const QString &) {
        if (!useGitCode || offerId != m_resolvedMirrorOfferId)
            return;
        if (ok) {
            // If the offer expired before the request arrived, the answer already shows
            // verification or readiness. Read it without replacing the polled status.
            const Download answer = downloadFrom(payload.value(QStringLiteral("update")).toMap()
                                                        .value(QStringLiteral("download")));
            if (answer.version == version && m_state.download.version == version
                && (answer.state == kVerifying || answer.state == kReady)
                && answer.mirrorOutcome.isEmpty() && m_state.download.mirrorOutcome.isEmpty()) {
                Q_EMIT toastRequested(mirrorNoticeFor(QStringLiteral("not_switched_primary_ended")));
            }
            return;
        }
        if (m_state.download.present && m_state.download.mirrorOfferId != offerId)
            return;
        m_mirrorSwitchNeedsConfirmation = true;
        if (m_backend && m_backend->isConnected())
            Q_EMIT statusRefreshRequested();
        Q_EMIT toastRequested(m_errorText(tr("未能确认是否已切换下载源，请查看下载状态。"), code));
    });
    // GetStatus owns progress. A delayed choice reply must not put a finished download back into DOWNLOADING.
    Q_EMIT changed();
}

void UpdateController::confirmMirrorOfferRetry()
{
    if (!std::exchange(m_mirrorSwitchNeedsConfirmation, false))
        return;
    // Only a fresh GetStatus can reopen a failed switch. Choosing to keep GitHub
    // needs no retry: the primary download continues even if that reply is lost.
    if (m_state.download.state == kDownloading && m_state.download.mirrorOfferId == m_resolvedMirrorOfferId) {
        m_resolvedMirrorOfferId.clear();
        Q_EMIT changed();
    }
}

void UpdateController::adoptUpdateAnswer(const QVariantMap &payload, quint64 fence)
{
    // The answer carries `update` under the key a status does. The holder of
    // the status adopts it too, so the next status change cannot bring back
    // the state from before the click.
    const QVariant update = payload.value(QStringLiteral("update"));
    if (update.typeId() == QMetaType::QVariantMap)
        Q_EMIT updateAnswered(update.toMap());
    // Asked after the last fence, the answer is as fresh as a status read.
    adoptStatus(payload, fence == m_answerFence);
    Q_EMIT changed();
    // Sent before stats_invalidated, the answer may describe what applied before
    // it, and adopting it set aside the status read that event asked for.
    if (fence != m_answerFence)
        Q_EMIT statusRefreshRequested();
}

// ---------------------------------------------------------------------------
// 立即安装
// ---------------------------------------------------------------------------

QString UpdateController::runRefusal() const
{
    const std::optional<bool> inProgress = m_runProbe ? m_runProbe() : std::nullopt;
    if (!inProgress.has_value())
        return QStringLiteral("RUN_STATE_UNKNOWN");
    if (*inProgress)
        return QStringLiteral("RUN_IN_PROGRESS");
    return {};
}

QString UpdateController::runRefusalSentence(bool runInProgress)
{
    if (runInProgress)
        return tr("正在导随（已匹配或已在副本中），现在安装会中断这次记录。"
                  "请在这次导随结束后再点「立即安装」。");
    return tr("尚未确认当前导随是否结束，暂时不能安装，请稍后再试。");
}

void UpdateController::refuseInstall(LiveText sentenceToStore, const QString &code)
{
    // Nothing is started from this attempt: the file is let go of, so the
    // Collector, or the user, may replace or delete it again.
    m_heldInstaller.release();
    m_installProblem = [this, sentence = std::move(sentenceToStore), code] { return m_errorText(sentence.text(), code); };
    Q_EMIT changed();
    Q_EMIT toastRequested(m_installProblem.text());
}

void UpdateController::install()
{
    if (installationBlockedBySettingsOrExit() || downloadPhase() != QLatin1String("ready") || verifyingInstaller())
        return;
    m_installProblem.clear();
    if (const QString code = runRefusal(); !code.isEmpty()) {
        refuseInstall(LiveText([runInProgress = code == QLatin1String("RUN_IN_PROGRESS")] {
            return runRefusalSentence(runInProgress);
        }), code);
        return;
    }

    if (installationBlockedBySettingsOrExit())
        return;
    // Snapshot what was reported when the button was pressed: that file is
    // the one checked, and the one started.
    const Download &download = m_state.download;
    m_pendingInstaller = {.path = download.filePath, .sha256 = download.sha256, .version = download.version};
    if (!installer::isInUpdatesDirectory(download.filePath, m_dataDirectory(), download.version)) {
        refuseInstall(LiveText([] { return tr("安装包不在软件的下载目录中，没有启动安装程序。"
                                              "请点「在浏览器中下载」。"); }),
                      QStringLiteral("INSTALLER_LOCATION"));
        return;
    }
    if (!installer::isRegularFile(download.filePath)) {
        refuseInstall(LiveText([] { return tr("安装包文件不符合安全要求，没有启动安装程序。"
                                              "请点「在浏览器中下载」。"); }),
                      QStringLiteral("INSTALLER_NOT_A_FILE"));
        return;
    }

    // From here the file is held, and others may only read it: the checks just
    // made are made again on what the handle refers to, the hash is read
    // through it, and the shell starts it while it is still held - nothing can
    // be swapped in between. Every give-up releases it (refuseInstall), and so
    // does the application's exit (stopForQuit).
    if (!m_heldInstaller.open(download.filePath)) {
        refuseInstall(LiveText([] { return tr("无法读取安装包，没有启动安装程序。请点「在浏览器中下载」。"); }),
                      QStringLiteral("INSTALLER_UNREADABLE"));
        return;
    }
    if (!m_heldInstaller.isRegularFile()) {
        refuseInstall(LiveText([] { return tr("安装包文件不符合安全要求，没有启动安装程序。"
                                              "请点「在浏览器中下载」。"); }),
                      QStringLiteral("INSTALLER_NOT_A_FILE"));
        return;
    }
    if (!m_heldInstaller.isAt(download.filePath)) {
        // A data directory reached through a link, a SUBST drive or a mapped
        // drive ends here: the path would not be bound to the file that is held.
        refuseInstall(LiveText([] { return tr("无法确认安装包的存放位置是否安全，没有启动安装程序。"
                                              "请点「在浏览器中下载」。"); }),
                      QStringLiteral("INSTALLER_LOCATION"));
        return;
    }

    // The SHA-256 is computed now, a slice per turn of the event loop, while
    // 立即安装 turns its ring and the status line says 正在再次校验; quitting the
    // application stops it (stopForQuit).
    auto hasher = std::make_unique<InstallerHasher>();
    connect(hasher.get(), &InstallerHasher::finished, this, &UpdateController::onInstallerHashed);
    if (!hasher->start(&m_heldInstaller, m_hashSliceBytes)) {
        refuseInstall(LiveText([] { return tr("无法读取安装包，没有启动安装程序。请点「在浏览器中下载」。"); }),
                      QStringLiteral("INSTALLER_UNREADABLE"));
        return;
    }
    m_hasher = std::move(hasher);
    Q_EMIT changed();
}

void UpdateController::onInstallerHashed(bool ok, const QString &sha256)
{
    // Deleted later: this runs inside the hasher's own signal.
    if (m_hasher)
        m_hasher.release()->deleteLater();
    const Installer installer = m_pendingInstaller;
    m_pendingInstaller = {};
    if (!ok) {
        refuseInstall(LiveText([] { return tr("无法读取安装包，没有启动安装程序。请点「在浏览器中下载」。"); }),
                      QStringLiteral("INSTALLER_UNREADABLE"));
        return;
    }
    if (!installer::isSha256(installer.sha256) || sha256 != installer.sha256) {
        refuseInstall(LiveText([] { return tr("安装包未通过校验，为安全起见没有启动安装程序。"
                                              "请点「在浏览器中下载」。"); }),
                      QStringLiteral("INSTALLER_CHECKSUM_MISMATCH"));
        return;
    }
    // stats_invalidated asked for the status again and the answer is not in yet: the
    // file stays held, and starts once that answer still offers it (adoptStatus).
    if (m_statusRefreshPending) {
        m_awaitingStatus = installer;
        Q_EMIT changed();
        return;
    }
    launchVerified(installer);
}

void UpdateController::launchVerified(const Installer &installer)
{
    // A run may have begun while the file was read: asked again right before
    // the start. The file itself cannot have changed - it is still held - and
    // its path still names what is held.
    if (const QString code = runRefusal(); !code.isEmpty()) {
        refuseInstall(LiveText([runInProgress = code == QLatin1String("RUN_IN_PROGRESS")] {
            return runRefusalSentence(runInProgress);
        }), code);
        return;
    }
    // runRefusal() probes the host and may have synchronously triggered an
    // edit. Re-check at the launch boundary too, before handing off to Windows.
    if (installationBlockedBySettingsOrExit()) {
        releaseInstaller();
        Q_EMIT changed();
        return;
    }
    if (!m_heldInstaller.isRegularFile() || !m_heldInstaller.isAt(installer.path)) {
        refuseInstall(LiveText([] { return tr("安装包文件不符合安全要求，没有启动安装程序。"
                                              "请点「在浏览器中下载」。"); }),
                      QStringLiteral("INSTALLER_NOT_A_FILE"));
        return;
    }
    if (!m_launchInstaller(QDir::toNativeSeparators(installer.path))) {
        refuseInstall(LiveText([] { return tr("安装程序没有启动，可能是未通过 Windows 的安装确认。"
                                              "本软件继续运行，可再点「立即安装」，或点「在浏览器中下载」。"); }),
                      QStringLiteral("INSTALLER_NOT_STARTED"));
        return;
    }
    // Only a started installer ends this process, through its normal exit:
    // the Collector is asked to stop politely and the files can be replaced.
    // The installer stays held until then (stopForQuit), a moment after the
    // shell has started it.
    Q_EMIT changed();
    m_quit();
}

void UpdateController::dismiss()
{
    if (!updateAvailable() || dismissed())
        return;
    if (securityUpdate()) {
        m_snoozedVersion = m_state.securityVersion;
        m_remindAtUtc = QDateTime::currentDateTimeUtc().addMSecs(kReminderDelayMs);
        if (m_settings)
            m_settings->setSecurityReminderAt(m_snoozedVersion, m_remindAtUtc);
        refreshSecurityReminder();
        Q_EMIT changed();
        return;
    }
    m_dismissedVersion = m_state.latestVersion;
    if (m_settings)
        m_settings->setDismissedUpdateVersion(m_state.latestVersion);
    Q_EMIT changed();
}

} // namespace mr
