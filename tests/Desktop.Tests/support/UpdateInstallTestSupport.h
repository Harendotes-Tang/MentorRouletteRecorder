#pragma once

// Scripted Collector replies and a temporary installer shared by download and installation tests.
#include "DesktopTestRunner.h"
#include "IBackend.h"
#include "TestCollectorGuard.h"
#include "TestFonts.h"
#include "UpdatePageScene.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPointer>
#include <QQuickStyle>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <functional>
#include <memory>
#include <utility>

namespace {

constexpr auto kVersion = "9.9.9";

/// $defs/UpdateDownload.
QJsonObject download(const QString &state, const QJsonObject &extra = {})
{
    QJsonObject object{{QStringLiteral("state"), state}};
    if (state != QLatin1String("IDLE"))
        object.insert(QStringLiteral("version"), QLatin1String(kVersion));
    for (auto it = extra.begin(); it != extra.end(); ++it)
        object.insert(it.key(), it.value());
    return object;
}

/// $defs/UpdateStatus with a newer version on offer, and \a downloadObject when
/// it is not empty - a Collector that knows the feature always sends one.
QJsonObject updateStatus(const QJsonObject &downloadObject)
{
    QJsonObject status{{QStringLiteral("enabled"), true},
                       {QStringLiteral("update_available"), true},
                       {QStringLiteral("latest_version"), QLatin1String(kVersion)},
                       {QStringLiteral("release_url"), QLatin1String(kReleaseUrl)},
                       {QStringLiteral("installer_url"), QLatin1String(kInstallerUrl)},
                       {QStringLiteral("last_checked_at_utc"), QStringLiteral("2026-10-04T02:00:00.000Z")},
                       {QStringLiteral("last_outcome"), QStringLiteral("OK")}};
    if (!downloadObject.isEmpty())
        status.insert(QStringLiteral("download"), downloadObject);
    return status;
}

/// Answers GetStatus with `update`, StartUpdateDownload / CancelUpdateDownload
/// with the next `update` the test names, and GetCurrentRun with `currentRun`.
/// Every answer arrives on the next turn of the event loop, as the pipe's do.
class DownloadBackend final : public mr::IBackend
{
public:
    QJsonObject update;
    /// What StartUpdateDownload answers with; also becomes `update`.
    QJsonObject startAnswer;
    QJsonObject cancelAnswer;
    /// Refuse StartUpdateDownload with this code and message_ref (a Collector that does
    /// not know the message answers ERR_BAD_REQUEST with ipc.unknown_message_type).
    QString refuseStart;
    QJsonObject refuseStartRef;
    QJsonObject currentRun{{QStringLiteral("state"), QStringLiteral("IDLE")},
                           {QStringLiteral("run"), QJsonValue::Null},
                           {QStringLiteral("elapsed_ms"), QJsonValue::Null}};
    bool failCurrentRun = false;
    bool holdCurrentRun = false;
    bool holdPrivacyWrite = false;
    QPointer<mr::BackendReply> heldPrivacyWrite;
    QJsonObject checkAnswer;
    QJsonObject capture;
    bool connected = true;
    int statusReads = 0;
    /// GetStatus is answered only when the test calls releaseStatus(), with `update` as
    /// it is then: the window between a status read and its answer.
    bool holdStatus = false;
    QList<QPointer<mr::BackendReply>> heldStatus;
    struct Sent {
        QString type;
        QJsonObject payload;
    };
    QList<Sent> sent;

    QString backendName() const override { return QStringLiteral("scripted"); }
    bool isConnected() const override { return connected; }

    void setConnected(bool value)
    {
        connected = value;
        Q_EMIT connectionChanged();
    }

    /// $defs/GetStatusResponse as far as these tests need it.
    QJsonObject statusAnswer() const
    {
        QJsonObject answer{{QStringLiteral("database_ready"), true}};
        if (!update.isEmpty())
            answer.insert(QStringLiteral("update"), update);
        if (!capture.isEmpty())
            answer.insert(QStringLiteral("capture"), capture);
        return answer;
    }

    /// Answers every held GetStatus now.
    void releaseStatus()
    {
        holdStatus = false;
        const auto held = std::exchange(heldStatus, {});
        for (const auto &reply : held) {
            if (reply)
                reply->succeed(statusAnswer());
        }
    }

    int countOf(const QString &type) const
    {
        int count = 0;
        for (const Sent &entry : sent)
            count += entry.type == type ? 1 : 0;
        return count;
    }

    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        auto *reply = new mr::BackendReply(type, type, this);
        if (!connected) {
            reply->failUnsent(QStringLiteral("ERR_INTERNAL"), QString::fromUtf8("未连接。"));
            return reply;
        }
        bool ok = true;
        QString code;
        QJsonObject ref;
        QJsonObject answer;
        if (type == QLatin1String("GetStatus")) {
            ++statusReads;
            if (holdStatus) {
                heldStatus.append(reply);
                return reply;
            }
            answer = statusAnswer();
        } else if (type == QLatin1String("UpdateCaptureSettings")) {
            if (holdPrivacyWrite) {
                heldPrivacyWrite = reply;
                return reply;
            }
            answer = payload;
        } else if (type == QLatin1String("CheckUpdateNow")) {
            update = checkAnswer;
            answer = {{QStringLiteral("update"), update}};
        } else if (type == QLatin1String("GetCurrentRun")) {
            if (holdCurrentRun)
                return reply;
            ok = !failCurrentRun;
            code = QStringLiteral("ERR_INTERNAL");
            answer = currentRun;
        } else if (type == QLatin1String("StartUpdateDownload")) {
            sent.append({.type=type, .payload=payload});
            if (!refuseStart.isEmpty()) {
                ok = false;
                code = refuseStart;
                ref = refuseStartRef;
            } else {
                if (!startAnswer.isEmpty())
                    update = startAnswer;
                answer = {{QStringLiteral("update"), update}};
            }
        } else if (type == QLatin1String("CancelUpdateDownload")) {
            sent.append({.type=type, .payload=payload});
            if (!cancelAnswer.isEmpty())
                update = cancelAnswer;
            answer = {{QStringLiteral("update"), update}};
        }
        QTimer::singleShot(0, reply, [reply, ok, code, answer, ref] {
            if (ok)
                reply->succeed(answer);
            else
                reply->fail(code, QString::fromUtf8("当前采集器不支持该消息。"), {}, ref);
        });
        return reply;
    }
};

/// A file standing in for the installer, and its SHA-256.
struct InstallerFile
{
    QString path;
    QString sha256;
};

InstallerFile writeInstaller(const QString &path, qint64 size = 64LL * 1024)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QByteArray bytes;
    bytes.reserve(static_cast<int>(size));
    for (qint64 index = 0; index < size; ++index)
        bytes.append(static_cast<char>('a' + (index % 23)));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return {};
    file.write(bytes);
    file.close();
    return {.path=path, .sha256=QString::fromLatin1(
                      QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())};
}

/// One AppController on the scripted backend; the update controller's launcher
/// and exit only record what they were asked to do.
struct Scene
{
    std::unique_ptr<DownloadBackend> backend = std::make_unique<DownloadBackend>();
    std::unique_ptr<mr::AppController> app;
    QTemporaryDir dataDirectory;
    QStringList opened;
    QStringList events;
    QStringList launched;
    bool launchSucceeds = true;
    /// Runs inside the launcher, while the installer is being started.
    std::function<void(const QString &path)> duringLaunch;

    ~Scene() { app.reset(); }

    mr::UpdateController *update() const { return app->update(); }

    void open(const QJsonObject &updateObject)
    {
        backend->update = updateObject;
        app = std::make_unique<mr::AppController>(backend.get(), nullptr);
        auto *controller = update();
        controller->setUrlOpener([this](const QUrl &url) {
            opened.append(url.toString());
            return true;
        });
        controller->setInstallerLauncher([this](const QString &path) {
            if (duringLaunch)
                duringLaunch(path);
            launched.append(path);
            events.append(QStringLiteral("launch"));
            return launchSucceeds;
        });
        controller->setQuitter([this] { events.append(QStringLiteral("quit")); });
        const QString directory = dataDirectory.path();
        controller->setDataDirectoryProvider([directory] { return QString(directory); });
        controller->setDownloadPollMs(20);
    }

    /// The installer where the Collector puts it.
    QString installerPath() const
    {
        return dataDirectory.filePath(QStringLiteral("updates/MentorRecorder-9.9.9-setup.exe"));
    }

    /// READY, reporting \a path (native separators, as the Collector writes it)
    /// and \a sha256.
    static QJsonObject ready(const QString &path, const QString &sha256)
    {
        return updateStatus(download(QStringLiteral("READY"),
            {{QStringLiteral("received_bytes"), 64 * 1024},
             {QStringLiteral("total_bytes"), 64 * 1024},
             {QStringLiteral("file_path"), QDir::toNativeSeparators(path)},
             {QStringLiteral("sha256"), sha256}}));
    }
};

/// Everything a player reads in \a text once the version numbers it quotes and
/// the megabyte unit are taken out: it must hold no Latin letter at all.
bool readsWithoutLatin(QString text)
{
    // This build's own version carries a Latin prerelease label on a test build.
    for (const QString &allowed : {mr::UpdateController::currentVersion(), QStringLiteral("99.9.9"),
                                   QString::fromLatin1(kVersion), QStringLiteral("MB"),
                                   QStringLiteral("Windows")}) {
        text.remove(allowed);
    }
    static const QRegularExpression latin(QStringLiteral("[A-Za-z]"));
    return !text.contains(latin);
}

void emitAboutToQuit()
{
    QVERIFY(QMetaObject::invokeMethod(QCoreApplication::instance(), "aboutToQuit",
                                      Qt::DirectConnection));
}

template <typename Suite>
int runUpdateTests(int argc, char **argv)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    // The offscreen platform finds no system fonts; the copy under test is CJK.
    mrtest::useWindowsFonts({"Fonts/msyh.ttc", "Fonts/simhei.ttf"});
    Suite tests;
    return QTest::qExec(&tests, argc, argv);
}

} // namespace
