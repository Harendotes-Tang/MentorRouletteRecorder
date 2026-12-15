// ---------------------------------------------------------------------------
// 下载并安装 fixtures.
//
// StartUpdateDownload and CancelUpdateDownload against a download that is only
// simulated: this backend has no network client. The rules are the Collector's
// (docs/privacy-boundary.md §8.6) - the setting turns it off, nothing newer
// means NO_UPDATE, one download at a time, a READY file is reported again - and
// so are the shapes ($defs/UpdateDownload). The "installer" written at the end
// is a few kilobytes of text under <dataDirectory()>/updates/, never a program;
// the Desktop's own check refuses it there unless a test names that folder as
// the Collector's data directory.
// ---------------------------------------------------------------------------

#include "MockBackend.h"
#include "MockData.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTimer>

namespace mr {
namespace {

struct UpdateFixtureTokens {
    QString idle = QStringLiteral("IDLE");
    QString downloading = QStringLiteral("DOWNLOADING");
    QString verifying = QStringLiteral("VERIFYING");
    QString ready = QStringLiteral("READY");
    QString failed = QStringLiteral("FAILED");
    /// The version the mock's update check reports (MockBackend::collectorStatus).
    QString latestVersion = QStringLiteral("99.9.9");
};

const UpdateFixtureTokens &updateFixtureTokens()
{
    static const UpdateFixtureTokens tokens;
    return tokens;
}

/// The simulated download arrives in this many steps.
constexpr int kMockDownloadSteps = 8;

} // namespace

bool MockBackend::isUpdateDownloadFixture(const QString &state)
{
    return state == QLatin1String("downloading") || state == QLatin1String("verifying")
           || state == QLatin1String("ready") || state == QLatin1String("failed");
}

void MockBackend::setUpdateDownloadStepMs(int milliseconds)
{
    m_updateDownloadStepMs = qMax(1, milliseconds);
    if (m_updateDownloadTimer)
        m_updateDownloadTimer->setInterval(m_updateDownloadStepMs);
}

void MockBackend::setUpdateDownloadFixture(const QString &state)
{
    if (!isUpdateDownloadFixture(state))
        return;
    m_updateAvailable = true;
    if (m_updateDownloadTimer)
        m_updateDownloadTimer->stop();
    m_updateFailure.clear();
    m_updateMessage.clear();
    m_updateMessageRef = {};
    if (state == QLatin1String("downloading")) {
        m_updateDownloadState = updateFixtureTokens().downloading;
        m_updateReceivedBytes = kMockInstallerBytes * 45 / 100;
    } else if (state == QLatin1String("verifying")) {
        m_updateDownloadState = updateFixtureTokens().verifying;
        m_updateReceivedBytes = kMockInstallerBytes;
    } else if (state == QLatin1String("ready")) {
        finishUpdateDownload();
    } else {
        failUpdateDownload(QStringLiteral("TIMEOUT"), "update.download.timeout");
    }
}

bool MockBackend::isUpdateDownloadMessage(const QString &messageType)
{
    return messageType == QLatin1String("StartUpdateDownload")
           || messageType == QLatin1String("CancelUpdateDownload")
           || messageType == QLatin1String("ResolveUpdateMirrorOffer");
}

QString MockBackend::mockInstallerPath() const
{
    return QDir::toNativeSeparators(
        dataDirectory() + QStringLiteral("/updates/MentorRecorder-%1-setup.exe").arg(updateFixtureTokens().latestVersion));
}

QJsonObject MockBackend::updateDownload() const
{
    QJsonObject download{{QStringLiteral("state"), m_updateDownloadState}};
    if (m_updateDownloadState == updateFixtureTokens().idle)
        return download;
    download.insert(QStringLiteral("version"), updateFixtureTokens().latestVersion);
    // Like the Collector, on the attempt's final snapshot only.
    if (!m_updateMirrorOutcome.isEmpty() && (m_updateDownloadState == updateFixtureTokens().failed
                                             || m_updateDownloadState == updateFixtureTokens().ready))
        download.insert(QStringLiteral("mirror_outcome"), m_updateMirrorOutcome);
    if (m_updateDownloadState == updateFixtureTokens().failed) {
        download.insert(QStringLiteral("failure"), m_updateFailure);
        download.insert(QStringLiteral("message"), m_updateMessage);
        download.insert(QStringLiteral("message_ref"), m_updateMessageRef);
        return download;
    }
    download.insert(QStringLiteral("received_bytes"), static_cast<double>(m_updateReceivedBytes));
    download.insert(QStringLiteral("total_bytes"), static_cast<double>(kMockInstallerBytes));
    if (m_updateDownloadState == updateFixtureTokens().ready) {
        download.insert(QStringLiteral("file_path"), m_updateFilePath);
        download.insert(QStringLiteral("sha256"), m_updateSha256);
    }
    return download;
}

QJsonObject MockBackend::applyUpdateDownload(const QString &messageType, const QJsonObject &payload,
                                             QString *errorCode, QString *errorMessage, QJsonObject *errorDetails)
{
    if (messageType == QLatin1String("ResolveUpdateMirrorOffer")) {
        const QString offerField = QStringLiteral("offer_id");
        const QString choiceField = QStringLiteral("use_gitcode");
        const auto refuse = [&](const QString &field, const char *key, QVariantMap args = {}) {
            errorDetails->insert(QStringLiteral("field"), QStringLiteral("payload.") + field);
            args.insert(QStringLiteral("field"), field);
            return refuseWith(errorCode, errorMessage, QStringLiteral("ERR_BAD_REQUEST"), key, args);
        };
        for (auto it = payload.begin(); it != payload.end(); ++it) {
            if (it.key() != offerField && it.key() != choiceField)
                return refuse(it.key(), "ipc.field.unknown");
        }
        const auto offer = payload.value(offerField);
        if (offer.isNull() || offer.isUndefined() || (offer.isString() && offer.toString().isEmpty()))
            return refuse(offerField, "ipc.field.missing");
        if (!offer.isString())
            return refuse(offerField, "ipc.field.not_string");
        if (offer.toString().size() > 64)
            return refuse(offerField, "ipc.field.too_long", {{QStringLiteral("max"), 64}});
        if (offer.toString().size() != 36 || !mock::isUuid(offer))
            return refuse(offerField, "ipc.field.not_uuid");
        const auto choice = payload.value(choiceField);
        if (choice.isUndefined() || choice.isNull())
            return refuse(choiceField, "ipc.field.missing");
        if (!choice.isBool())
            return refuse(choiceField, "ipc.field.not_boolean");
        // This fixture never probes a mirror, so every valid offer ID is stale.
        return {{QStringLiteral("update"), collectorStatus().value(QStringLiteral("update"))}};
    }
    const bool running = m_updateDownloadState == updateFixtureTokens().downloading || m_updateDownloadState == updateFixtureTokens().verifying;
    if (messageType == QLatin1String("CancelUpdateDownload")) {
        ++m_cancelUpdateDownloadCount;
        if (running) {
            if (m_updateDownloadTimer)
                m_updateDownloadTimer->stop();
            m_updateDownloadState = updateFixtureTokens().idle;
            m_updateReceivedBytes = 0;
        }
        return {{QStringLiteral("update"), collectorStatus().value(QStringLiteral("update"))}};
    }

    ++m_startUpdateDownloadCount;
    m_lastStartUpdateDownload = payload;
    if (!captureSettings().value(QStringLiteral("update_check_enabled")).toBool(true)) {
        // DISABLED because of the setting (UpdateDownloadMessages.SettingOff).
        failUpdateDownload(QStringLiteral("DISABLED"), "update.download.setting_off");
    } else if (!m_updateAvailable
               || payload.value(QStringLiteral("expected_version")).toString(updateFixtureTokens().latestVersion)
                      != updateFixtureTokens().latestVersion) {
        // The mock only knows 99.9.9 while it says there is an update, so even
        // reinstall has nothing to fetch otherwise.
        failUpdateDownload(QStringLiteral("NO_UPDATE"), "update.download.no_update");
    } else if (!running && !(m_updateDownloadState == updateFixtureTokens().ready && QFileInfo::exists(m_updateFilePath))) {
        // Start only when no download is running and no verified installer is already present.
        m_updateDownloadState = updateFixtureTokens().downloading;
        m_updateReceivedBytes = 0;
        m_updateFailure.clear();
        m_updateMessage.clear();
        m_updateMessageRef = {};
        m_updateMirrorOutcome.clear();
        if (!m_updateDownloadTimer) {
            m_updateDownloadTimer = new QTimer(this);
            connect(m_updateDownloadTimer, &QTimer::timeout, this,
                    &MockBackend::advanceUpdateDownload);
        }
        m_updateDownloadTimer->setInterval(m_updateDownloadStepMs);
        m_updateDownloadTimer->start();
    }
    return {{QStringLiteral("update"), collectorStatus().value(QStringLiteral("update"))}};
}

void MockBackend::advanceUpdateDownload()
{
    if (m_updateDownloadState == updateFixtureTokens().downloading) {
        m_updateReceivedBytes =
            qMin(kMockInstallerBytes, m_updateReceivedBytes + (kMockInstallerBytes / kMockDownloadSteps));
        if (m_updateReceivedBytes >= kMockInstallerBytes)
            m_updateDownloadState = updateFixtureTokens().verifying;
        return;
    }
    if (m_updateDownloadTimer)
        m_updateDownloadTimer->stop();
    if (m_updateDownloadState == updateFixtureTokens().verifying)
        finishUpdateDownload();
}

void MockBackend::finishUpdateDownload()
{
    // A recognisable text file standing in for the installer: it is hashed
    // like the real one, and it is no program anybody could start.
    QByteArray content;
    const QByteArray line =
        QByteArrayLiteral("MentorRecorder mock installer - not a program, nothing to run.\n");
    for (int index = 0; index < 1024; ++index)
        content.append(line);
    const QString path = mockInstallerPath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size() || !file.commit()) {
        failUpdateDownload(QStringLiteral("DISK_FAILED"), "update.download.disk_failed");
        return;
    }
    m_updateDownloadState = updateFixtureTokens().ready;
    m_updateReceivedBytes = kMockInstallerBytes;
    m_updateFilePath = path;
    m_updateSha256 = QString::fromLatin1(
        QCryptographicHash::hash(content, QCryptographicHash::Sha256).toHex());
}

void MockBackend::failUpdateDownload(const QString &failure, const char *key)
{
    if (m_updateDownloadTimer)
        m_updateDownloadTimer->stop();
    m_updateDownloadState = updateFixtureTokens().failed;
    m_updateReceivedBytes = 0;
    m_updateFailure = failure;
    // The Collector's sentence for this failure (UpdateDownloadMessages) and its
    // catalogue reference.
    const CollectorSentence sentence = collectorSentence(key);
    m_updateMessage = sentence.chinese;
    m_updateMessageRef = sentence.ref;
}

} // namespace mr
