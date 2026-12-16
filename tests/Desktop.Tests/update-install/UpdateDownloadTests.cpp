// ---------------------------------------------------------------------------
// Update downloads and their controls on the dashboard and settings pages.
//
// What it pins:
//   * a Collector without update.download, or one that refuses
//     StartUpdateDownload as unknown, leaves 下载新版本 to the browser;
//   * 下载安装包 and 重新下载最新正式版 pin the known target via expected_version.
//     Only the maintainer action sends reinstall. 取消 sends CancelUpdateDownload.
//   * while the download is DOWNLOADING or VERIFYING the status is re-read through
//     the application's own status read, and that stops when the state moves on,
//     when the pipe drops and when the application quits;
//   * the progress reads as a percentage when the size is known, in megabytes
//     otherwise; a failure shows the Collector's sentence, 重试 and the browser;
//   * a 下载安装包 / 重试 the Collector answers with the download unchanged
//     (it starts at most one every few seconds) says so, without an error;
//   * the mock backend simulates the whole download offline, and the three
//     places - 总览 banner, 设置 · 通用, 设置 · 关于 - show and drive it.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "UpdateInstallTestSupport.h"

#include <QSignalSpy>

namespace {

constexpr auto kMockInstallerUrl =
    "https://github.com/Harendotes-Tang/MentorRouletteRecorder/releases/download/v99.9.9/"
    "MentorRecorder-99.9.9-setup.exe";
constexpr qint64 kMiB = 1024LL * 1024;

/// One shipping QML page on the mock backend, with nothing ever started.
struct PageScene : UpdatePageScene
{
    QTemporaryDir dataDirectory;
    QStringList launched;
    int quits = 0;

    // The application holds the installer inside dataDirectory: let go of it before the
    // folder is removed.
    ~PageScene() { close(); }

    bool open(const QString &element, const QString &fixture = QString(), bool maintainer = false)
    {
        backend->setLiveMode(mr::MockBackend::LiveMode::None);
        backend->setDataDirectory(dataDirectory.path());
        backend->setUpdateDownloadStepMs(10);
        backend->setUpdateAvailable(true);
        if (!fixture.isEmpty())
            backend->setUpdateDownloadFixture(fixture);
        startApplication();
        app->setMaintainerToolsVisible(maintainer);
        auto *update = app->update();
        update->setInstallerLauncher([this](const QString &path) {
            launched.append(path);
            return true;
        });
        update->setQuitter([this] { ++quits; });
        const QString directory = dataDirectory.path();
        update->setDataDirectoryProvider([directory] { return QString(directory); });
        update->setDownloadPollMs(20);
        return loadPage(element);
    }
};

class UpdateDownloadTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerShippingQml());
    }

    // -- the download ---------------------------------------------------------

    void manualCheckAndAutomaticPollShareTheLatestUpdate()
    {
        Scene scene;
        const QJsonObject initial{{QStringLiteral("enabled"), true}, {QStringLiteral("update_available"), false}};
        scene.open(initial);
        auto *update = scene.update();
        QTRY_VERIFY(update->canCheck());
        QVERIFY(!update->updateAvailable());
        scene.backend->checkAnswer = updateStatus(download(QStringLiteral("IDLE")));
        const auto oldSequence = scene.app->recording()->nextStatusSequence();
        update->checkNow();
        QTRY_VERIFY(update->updateAvailable());
        auto *recording = scene.app->recording();
        const QVariantMap capture{{QStringLiteral("ffxiv_running"), false}};
        Q_EMIT recording->statusSectionsRead({{QStringLiteral("update"), initial.toVariantMap()}}, oldSequence);
        recording->observeCapture(capture);
        QVERIFY(update->updateAvailable());
        QCOMPARE(update->latestVersion(), QLatin1String(kVersion));

        // An actual newer GetStatus, including the automatic poll, can withdraw or restore it.
        scene.backend->capture = QJsonObject::fromVariantMap(capture);
        scene.backend->update = initial;
        recording->refresh();
        QTRY_VERIFY(!update->updateAvailable());
        scene.backend->update = scene.backend->checkAnswer;
        recording->refresh();
        QTRY_VERIFY(update->updateAvailable());
    }

    void aCollectorWithoutTheFeatureKeepsTheBrowserDownload()
    {
        Scene scene;
        scene.open(updateStatus({}));
        auto *update = scene.update();
        QTRY_VERIFY(update->updateAvailable());
        QVERIFY(!update->downloadSupported());
        QCOMPARE(update->downloadPhase(), QStringLiteral("browser"));
        QCOMPARE(update->downloadActionText(), QString::fromUtf8("下载新版本"));
        update->downloadAction();
        QCOMPARE(scene.opened, QStringList{QLatin1String(kInstallerUrl)});
        QTest::qWait(30);
        QCOMPARE(scene.backend->countOf(QStringLiteral("StartUpdateDownload")), 0);
    }

    void downloadAndInstallAsksForTheVersionOnScreen()
    {
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("IDLE"))));
        auto *update = scene.update();
        QTRY_VERIFY(update->downloadSupported());
        QCOMPARE(update->downloadPhase(), QStringLiteral("offer"));
        QCOMPARE(update->downloadActionText(), QString::fromUtf8("下载安装包"));
        QVERIFY(update->downloadActionEnabled());

        scene.backend->startAnswer = updateStatus(download(QStringLiteral("DOWNLOADING"),
            {{QStringLiteral("received_bytes"), 0}, {QStringLiteral("total_bytes"), 60 * kMiB}}));
        update->downloadAction();
        // Held down for the one request in flight.
        QVERIFY(!update->downloadActionEnabled());
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("downloading"));
        QCOMPARE(scene.backend->countOf(QStringLiteral("StartUpdateDownload")), 1);
        QCOMPARE(scene.backend->sent.constFirst().payload,
                 (QJsonObject{{QStringLiteral("expected_version"), QLatin1String(kVersion)}}));
        QCOMPARE(update->downloadActionText(), QString::fromUtf8("取消"));
        QVERIFY(update->downloadActionEnabled());
        // The download is the Collector's; the browser is not involved.
        QVERIFY(scene.opened.isEmpty());
        QVERIFY(scene.launched.isEmpty());
    }

    void reinstallSendsTheReinstallFlag()
    {
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("IDLE"))));
        auto *update = scene.update();
        QTRY_VERIFY(update->canReinstall());
        update->reinstallLatest();
        QTRY_COMPARE(scene.backend->countOf(QStringLiteral("StartUpdateDownload")), 1);
        QCOMPARE(scene.backend->sent.constFirst().payload,
                 (QJsonObject{{QStringLiteral("reinstall"), true},
                              {QStringLiteral("expected_version"), QLatin1String(kVersion)}}));
    }

    void reinstallWaitsForTheVersionEvenIfTheCheckIsAboutToReply()
    {
        Scene scene;
        auto unknown = updateStatus(download(QStringLiteral("IDLE")));
        unknown.remove(QStringLiteral("latest_version"));
        unknown.insert(QStringLiteral("update_available"), false);
        scene.open(unknown);
        auto *update = scene.update();
        QTRY_VERIFY(update->downloadSupported());
        QVERIFY(!update->canReinstall());
        scene.backend->checkAnswer = updateStatus(download(QStringLiteral("IDLE")));
        scene.backend->checkAnswer.insert(QStringLiteral("update_available"), false);
        update->checkNow();
        QVERIFY(update->checking());
        update->reinstallLatest();
        QTRY_VERIFY(update->canReinstall());
        QCOMPARE(scene.backend->countOf(QStringLiteral("StartUpdateDownload")), 0);
        update->reinstallLatest();
        QTRY_COMPARE(scene.backend->countOf(QStringLiteral("StartUpdateDownload")), 1);
        QCOMPARE(scene.backend->sent.constFirst().payload.value(QStringLiteral("expected_version")).toString(),
                 QLatin1String(kVersion));
    }

    void aDifferentApplicableVersionRequiresAnotherClick()
    {
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("IDLE"))));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("offer"));
        auto next = updateStatus(download(QStringLiteral("FAILED"), {{"failure", "NO_UPDATE"}}));
        next.insert(QStringLiteral("latest_version"), QStringLiteral("9.9.8"));
        scene.backend->startAnswer = next;
        update->startDownload();
        QTRY_COMPARE(update->latestVersion(), QStringLiteral("9.9.8"));
        QCOMPARE(update->downloadPhase(), QStringLiteral("offer"));
        QVERIFY(update->downloadStatusText().isEmpty());
        QVERIFY(scene.app->toastMessage().contains(QStringLiteral("重新确认")));
        QCOMPARE(scene.backend->sent.size(), 1);
        QVERIFY(scene.opened.isEmpty());
        QVERIFY(scene.launched.isEmpty());
        update->downloadAction();
        QCOMPARE(scene.backend->sent.size(), 2);
        QCOMPARE(scene.backend->sent.constLast().payload.value(QStringLiteral("expected_version")).toString(),
                 QStringLiteral("9.9.8"));
    }

    void aDelayedRefusalDoesNotDownloadAnotherVersionInTheBrowser()
    {
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("IDLE"))));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("offer"));
        scene.backend->refuseStart = QStringLiteral("ERR_BAD_REQUEST");
        update->startDownload();
        auto next = scene.backend->update;
        next.insert(QStringLiteral("latest_version"), QStringLiteral("9.9.8"));
        update->refreshFromStatus({{"update", next.toVariantMap()}});
        QTRY_VERIFY(update->downloadActionEnabled());
        QVERIFY(scene.opened.isEmpty());
        QVERIFY(update->downloadSupported());
    }

    // A Collector without the message refuses its type (ipc.unknown_message_type), one from before
    // expected_version refuses that field (ipc.field.unknown): either way the click asked for the
    // installer and the browser downloads it. Any other refusal is not an older Collector (review
    // 2026-12-16 M11).
    void aCollectorThatRefusesTheMessageFallsBackToTheBrowser_data()
    {
        QTest::addColumn<QJsonObject>("ref");
        QTest::addColumn<bool>("browser");
        QTest::newRow("unknown message") << QJsonObject{{QStringLiteral("key"), QStringLiteral("ipc.unknown_message_type")}}
                                         << true;
        QTest::newRow("unknown expected_version")
            << QJsonObject{{QStringLiteral("key"), QStringLiteral("ipc.field.unknown")},
                           {QStringLiteral("args"), QJsonObject{{QStringLiteral("field"), QStringLiteral("expected_version")}}}}
            << true;
        QTest::newRow("another refusal") << QJsonObject{{QStringLiteral("key"), QStringLiteral("ipc.field.only_values")}}
                                         << false;
    }

    void aCollectorThatRefusesTheMessageFallsBackToTheBrowser()
    {
        QFETCH(QJsonObject, ref);
        QFETCH(bool, browser);
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("IDLE"))));
        auto *update = scene.update();
        QTRY_VERIFY(update->downloadSupported());
        scene.backend->refuseStart = QStringLiteral("ERR_BAD_REQUEST");
        scene.backend->refuseStartRef = ref;
        update->downloadAction();
        if (!browser) {
            QTRY_VERIFY(update->downloadActionEnabled());
            QVERIFY(scene.opened.isEmpty());
            QVERIFY(update->downloadSupported());
            return;
        }
        // The click asked for the installer: the browser downloads it.
        QTRY_COMPARE(scene.opened, QStringList{QLatin1String(kInstallerUrl)});
        QVERIFY(!update->downloadSupported());
        QCOMPARE(update->downloadPhase(), QStringLiteral("browser"));
        QCOMPARE(update->downloadActionText(), QString::fromUtf8("下载新版本"));
    }

    void theStatusIsReReadWhileDownloadingAndNoLongerOnceItIsReady()
    {
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("IDLE"))));
        auto *update = scene.update();
        QTRY_VERIFY(update->downloadSupported());
        QVERIFY(!update->polling());

        scene.backend->startAnswer = updateStatus(download(QStringLiteral("DOWNLOADING"),
            {{QStringLiteral("received_bytes"), 0}, {QStringLiteral("total_bytes"), 60 * kMiB}}));
        const int before = scene.backend->statusReads;
        update->startDownload();
        QTRY_VERIFY(update->polling());
        QTRY_VERIFY(scene.backend->statusReads >= before + 3);

        // Progress arrives through those reads.
        scene.backend->update = updateStatus(download(QStringLiteral("DOWNLOADING"),
            {{QStringLiteral("received_bytes"), 30 * kMiB}, {QStringLiteral("total_bytes"), 60 * kMiB}}));
        QTRY_VERIFY(update->downloadStatusText().contains(QStringLiteral("50%")));
        scene.backend->update = updateStatus(download(QStringLiteral("VERIFYING"),
            {{QStringLiteral("received_bytes"), 60 * kMiB}, {QStringLiteral("total_bytes"), 60 * kMiB}}));
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("verifying"));
        QVERIFY(update->polling());

        const InstallerFile file = writeInstaller(scene.installerPath());
        scene.backend->update = Scene::ready(file.path, file.sha256);
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        QVERIFY(!update->polling());
        const int settled = scene.backend->statusReads;
        QTest::qWait(150);
        QCOMPARE(scene.backend->statusReads, settled);
    }

    void theReReadStopsWhenThePipeDrops()
    {
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("DOWNLOADING"),
            {{QStringLiteral("received_bytes"), kMiB}})));
        const auto *update = scene.update();
        QTRY_VERIFY(update->polling());
        scene.backend->setConnected(false);
        QVERIFY(!update->polling());
        const int settled = scene.backend->statusReads;
        QTest::qWait(150);
        QCOMPARE(scene.backend->statusReads, settled);
    }

    void aFailedReadKeepsReReadingWhileThePipeIsUp()
    {
        // A read that times out is not the end of the download: the projection
        // goes blank for a moment and the next read brings it back.
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("DOWNLOADING"),
            {{QStringLiteral("received_bytes"), kMiB}})));
        const auto *update = scene.update();
        QTRY_VERIFY(update->polling());
        scene.backend->update = QJsonObject();
        QTRY_VERIFY(!update->available());
        QVERIFY(update->polling());
        scene.backend->update = updateStatus(download(QStringLiteral("DOWNLOADING"),
            {{QStringLiteral("received_bytes"), 2 * kMiB}}));
        QTRY_VERIFY(update->available());
        QVERIFY(update->polling());
    }

    void cancelStopsTheDownload()
    {
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("DOWNLOADING"),
            {{QStringLiteral("received_bytes"), kMiB}})));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("downloading"));
        scene.backend->cancelAnswer = updateStatus(download(QStringLiteral("IDLE")));
        update->downloadAction();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("offer"));
        QCOMPARE(scene.backend->countOf(QStringLiteral("CancelUpdateDownload")), 1);
        QVERIFY(!update->polling());
    }

    void theProgressIsAPercentageOrMegabytes()
    {
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("DOWNLOADING"),
            {{QStringLiteral("received_bytes"), static_cast<qint64>(0.45 * 60 * kMiB)},
             {QStringLiteral("total_bytes"), 60 * kMiB}})));
        const auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("downloading"));
        QCOMPARE(update->downloadStatusText(),
                 QString::fromUtf8("9.9.9 版的安装程序：已下载 45%（27.0 / 60.0 MB）"));
        QVERIFY(qAbs(update->downloadProgress() - 0.45) < 0.001);

        // No declared size: megabytes received, and no percentage invented.
        scene.backend->update = updateStatus(download(QStringLiteral("DOWNLOADING"),
            {{QStringLiteral("received_bytes"), 27 * kMiB}}));
        QTRY_COMPARE(update->downloadStatusText(),
                     QString::fromUtf8("9.9.9 版的安装程序：已下载 27.0 MB"));
        QCOMPARE(update->downloadProgress(), qreal(-1));

        // The version comes from the release: a "%2" in it stays as it is (one QString::arg call,
        // Qt 6.12 adoption; a chained call put the percentage there).
        scene.backend->update = updateStatus(download(QStringLiteral("DOWNLOADING"),
            {{QStringLiteral("version"), QStringLiteral("9.9.9-%2")},
             {QStringLiteral("received_bytes"), static_cast<qint64>(0.45 * 60 * kMiB)},
             {QStringLiteral("total_bytes"), 60 * kMiB}}));
        QTRY_COMPARE(update->downloadStatusText(),
                     QString::fromUtf8("9.9.9-%2 版的安装程序：已下载 45%（27.0 / 60.0 MB）"));
    }

    void aFailureShowsTheCollectorsSentenceRetryAndTheBrowser()
    {
        Scene scene;
        const QString sentence =
            QString::fromUtf8("下载安装程序超时，没有保存任何文件。可以点「重试」，或改用浏览器下载。");
        scene.open(updateStatus(download(QStringLiteral("FAILED"),
            {{QStringLiteral("failure"), QStringLiteral("TIMEOUT")},
             {QStringLiteral("message"), sentence}})));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("failed"));
        QCOMPARE(update->downloadStatusText(), sentence);
        QVERIFY(!update->downloadStatusText().contains(QStringLiteral("TIMEOUT")));
        QCOMPARE(update->downloadActionText(), QString::fromUtf8("重试"));
        QVERIFY(update->browserFallbackOffered());

        scene.backend->startAnswer = updateStatus(download(QStringLiteral("DOWNLOADING")));
        update->downloadAction();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("downloading"));

        // A failure without a sentence still says what to do.
        scene.backend->update = updateStatus(download(QStringLiteral("FAILED"),
            {{QStringLiteral("failure"), QStringLiteral("SOMETHING_NEW")}}));
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("failed"));
        QCOMPARE(update->downloadStatusText(),
                 QString::fromUtf8("下载没有完成。可以点「重试」，或点「在浏览器中下载」改用浏览器下载。"));
    }

    void aStartThatStartsNothingSaysSo()
    {
        // The Collector starts at most one download every few seconds, and none
        // while a cancelled one is still finishing: it then answers with the
        // download as it was - IDLE, or the earlier FAILED. The click must not
        // look ignored, and nothing failed either.
        const QString sentence = QString::fromUtf8("没有开始下载，请稍候几秒再试。");
        const QString timedOut =
            QString::fromUtf8("下载安装程序超时，没有保存任何文件。可以点「重试」，或改用浏览器下载。");
        const QJsonObject idle = updateStatus(download(QStringLiteral("IDLE")));
        const QJsonObject failed = updateStatus(download(QStringLiteral("FAILED"),
            {{QStringLiteral("failure"), QStringLiteral("TIMEOUT")}, {QStringLiteral("message"), timedOut}}));
        for (const QJsonObject &unchanged : {idle, failed}) {
            Scene scene;
            scene.open(unchanged);
            auto *update = scene.update();
            QTRY_VERIFY(update->downloadSupported());
            const QString phase = update->downloadPhase();
            const QString status = update->downloadStatusText();
            QSignalSpy toasts(update, &mr::UpdateController::toastRequested);
            update->downloadAction();
            QTRY_COMPARE(toasts.count(), 1);
            QCOMPARE(toasts.constFirst().constFirst().toString(), sentence);
            QCOMPARE(scene.backend->countOf(QStringLiteral("StartUpdateDownload")), 1);
            QCOMPARE(update->downloadPhase(), phase);
            QCOMPARE(update->downloadStatusText(), status);
            QVERIFY(update->installProblem().isEmpty());
            QVERIFY(update->downloadActionEnabled());
        }
        QVERIFY(readsWithoutLatin(sentence));

        // A download that started, or a failure that is a new one, is no such case.
        Scene scene;
        scene.open(failed);
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("failed"));
        QSignalSpy toasts(update, &mr::UpdateController::toastRequested);
        scene.backend->startAnswer = updateStatus(download(QStringLiteral("FAILED"),
            {{QStringLiteral("failure"), QStringLiteral("NOT_FOUND")},
             {QStringLiteral("message"), QString::fromUtf8("发布页面上暂时找不到该版本的安装程序。")}}));
        update->downloadAction();
        QTRY_VERIFY(update->downloadStatusText().contains(QString::fromUtf8("找不到")));
        QTest::qWait(30);
        QVERIFY(toasts.isEmpty());
        scene.backend->startAnswer = updateStatus(download(QStringLiteral("DOWNLOADING")));
        update->downloadAction();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("downloading"));
        QTest::qWait(30);
        QVERIFY(toasts.isEmpty());
    }

    void everySentenceReadsWithoutInternalNames()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath());
        const QList<QJsonObject> states{
            updateStatus(download(QStringLiteral("IDLE"))),
            updateStatus(download(QStringLiteral("DOWNLOADING"),
                {{QStringLiteral("received_bytes"), kMiB}, {QStringLiteral("total_bytes"), 2 * kMiB}})),
            updateStatus(download(QStringLiteral("DOWNLOADING"), {{QStringLiteral("received_bytes"), kMiB}})),
            updateStatus(download(QStringLiteral("VERIFYING"), {{QStringLiteral("received_bytes"), kMiB}})),
            Scene::ready(file.path, file.sha256),
            updateStatus(download(QStringLiteral("FAILED"), {{QStringLiteral("failure"), QStringLiteral("TIMEOUT")}})),
        };
        scene.open(states.first());
        const auto *update = scene.update();
        for (const QJsonObject &state : states) {
            scene.backend->update = state;
            scene.app->refreshStatus();
            const QString wanted = state.value(QStringLiteral("download")).toObject()
                                       .value(QStringLiteral("state")).toString();
            QTRY_VERIFY(update->downloadPhase().length() > 0
                        && (wanted != QLatin1String("READY") || update->downloadPhase() == QLatin1String("ready")));
            for (const QString &text : {update->downloadStatusText(), update->downloadActionText(),
                                        update->detail()}) {
                QVERIFY2(readsWithoutLatin(text), qPrintable(text));
            }
        }
    }

    // -- the mock -------------------------------------------------------------

    void theMockSimulatesTheWholeDownloadOffline()
    {
        mr::MockBackend backend;
        QTemporaryDir directory;
        backend.setDataDirectory(directory.path());
        backend.setUpdateAvailable(true);
        backend.setUpdateDownloadStepMs(10);
        backend.setLiveMode(mr::MockBackend::LiveMode::None);
        mr::AppController app(&backend, nullptr);
        auto *update = app.update();
        update->setDownloadPollMs(20);
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("offer"));
        update->startDownload();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("downloading"));
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        QVERIFY(!update->polling());
        QCOMPARE(backend.startUpdateDownloadCount(), 1);
        const QJsonObject reported = app.collectorStatus().value(QStringLiteral("update")).toMap()
                                         .value(QStringLiteral("download")).toJsonObject();
        const QString path = reported.value(QStringLiteral("file_path")).toString();
        QFile file(path);
        QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(path));
        QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(file.readAll(),
                                                              QCryptographicHash::Sha256).toHex()),
                 reported.value(QStringLiteral("sha256")).toString());
        QVERIFY(QDir::fromNativeSeparators(path).startsWith(
            QDir::fromNativeSeparators(directory.path()) + QStringLiteral("/updates/")));
    }

    void theMockCancelsAndRefusesLikeTheCollector()
    {
        mr::MockBackend backend;
        QTemporaryDir directory;
        backend.setDataDirectory(directory.path());
        backend.setUpdateAvailable(true);
        backend.setUpdateDownloadFixture(QStringLiteral("downloading"));
        backend.setLiveMode(mr::MockBackend::LiveMode::None);
        mr::AppController app(&backend, nullptr);
        auto *update = app.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("downloading"));
        update->cancelDownload();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("offer"));
        QCOMPARE(backend.cancelUpdateDownloadCount(), 1);

        // No version known: the maintainer cannot consent to an unidentified installer.
        backend.setUpdateAvailable(false);
        app.refreshStatus();
        QTRY_VERIFY(!update->updateAvailable());
        QCOMPARE(update->downloadPhase(), QString());
        update->startDownload();
        QTest::qWait(30);
        QCOMPARE(backend.startUpdateDownloadCount(), 0);
        update->reinstallLatest();
        QVERIFY(!update->canReinstall());
        QCOMPARE(backend.startUpdateDownloadCount(), 0);
        QCOMPARE(update->downloadPhase(), QString());
        QVERIFY(update->canCheck());

        // An old Collector: no download object and the messages refused.
        mr::MockBackend old;
        old.setUpdateAvailable(true);
        old.setUpdateDownloadSupported(false);
        mr::AppController oldApp(&old, nullptr);
        QTRY_COMPARE(oldApp.update()->downloadPhase(), QStringLiteral("browser"));
    }

    // -- the three places -----------------------------------------------------

    void theBannerDownloadsThenInstalls()
    {
        PageScene scene;
        QVERIFY(scene.open(QStringLiteral("DashboardPage")));
        QTRY_VERIFY(scene.shows(QStringLiteral("updateNotice")));
        QTRY_COMPARE(scene.textOf(QStringLiteral("downloadInstallerButton")),
                     QString::fromUtf8("下载安装包"));
        QVERIFY(scene.press(QStringLiteral("downloadInstallerButton")));
        QTRY_COMPARE(scene.textOf(QStringLiteral("downloadInstallerButton")),
                     QString::fromUtf8("立即安装"));
        QVERIFY(scene.opened.isEmpty());
        QVERIFY(scene.shows(QStringLiteral("updateNoticeDownloadStatusText")));
        QVERIFY(scene.textOf(QStringLiteral("updateNoticeDownloadStatusText"))
                    .contains(QString::fromUtf8("请按 Windows 提示完成安装")));
        // Once there is something to install, it is no longer one to ignore.
        QVERIFY(!scene.shows(QStringLiteral("dismissUpdateButton")));
        QVERIFY(scene.shows(QStringLiteral("openReleasePageButton")));

        QVERIFY(scene.press(QStringLiteral("downloadInstallerButton")));
        QTRY_COMPARE(scene.quits, 1);
        QCOMPARE(scene.launched.size(), 1);
        QVERIFY(QDir::fromNativeSeparators(scene.launched.constFirst())
                    .endsWith(QStringLiteral("/updates/MentorRecorder-99.9.9-setup.exe")));
    }

    void theBannerStaysForADownloadAfterIgnore()
    {
        PageScene scene;
        QVERIFY(scene.open(QStringLiteral("DashboardPage"), QStringLiteral("downloading")));
        QTRY_VERIFY(scene.shows(QStringLiteral("updateNotice")));
        scene.app->update()->dismiss();
        QTest::qWait(50);
        QVERIFY(scene.shows(QStringLiteral("updateNotice")));
        scene.settings->setDismissedUpdateVersion(QString());
    }

    void theGeneralTabShowsTheProgressAndCancels()
    {
        PageScene scene;
        QVERIFY(scene.open(QStringLiteral("SettingsGeneralTab"), QStringLiteral("downloading")));
        QTRY_COMPARE(scene.textOf(QStringLiteral("checkUpdateNowButton")), QString::fromUtf8("取消"));
        QVERIFY(scene.shows(QStringLiteral("settingsUpdateDownloadProgress")));
        QVERIFY(scene.textOf(QStringLiteral("settingsUpdateDownloadStatusText"))
                    .contains(QStringLiteral("45%")));
        QVERIFY(scene.press(QStringLiteral("checkUpdateNowButton")));
        QTRY_COMPARE(scene.textOf(QStringLiteral("checkUpdateNowButton")),
                     QString::fromUtf8("下载安装包"));
        QCOMPARE(scene.backend->cancelUpdateDownloadCount(), 1);
        QVERIFY(!scene.shows(QStringLiteral("settingsUpdateDownloadProgress")));
    }

    void theAboutTabOffersRetryAndTheBrowserAfterAFailure()
    {
        PageScene scene;
        QVERIFY(scene.open(QStringLiteral("SettingsAboutTab"), QStringLiteral("failed")));
        QTRY_COMPARE(scene.textOf(QStringLiteral("aboutDownloadInstallerButton")),
                     QString::fromUtf8("重试"));
        QVERIFY(!scene.shows(QStringLiteral("aboutCheckUpdateButton")));
        QVERIFY(scene.shows(QStringLiteral("aboutDownloadStatusText")));
        QVERIFY(scene.shows(QStringLiteral("aboutBrowserDownloadButton")));
        QCOMPARE(scene.textOf(QStringLiteral("aboutBrowserDownloadButton")),
                 QString::fromUtf8("在浏览器中下载"));
        QVERIFY(scene.press(QStringLiteral("aboutBrowserDownloadButton")));
        QTRY_COMPARE(scene.opened, QStringList{QLatin1String(kMockInstallerUrl)});
        QVERIFY(scene.press(QStringLiteral("aboutDownloadInstallerButton")));
        QTRY_COMPARE(scene.backend->startUpdateDownloadCount(), 1);
    }

    /// A 「切换到 GitCode」 that did not happen is said in one sentence under the status;
    /// a switch that happened, a declined offer, none and an unknown value say nothing
    /// (audit 2026-11-20, F-2). The outcome comes only with a download that is over, so no
    /// sentence says it is still downloading, least of all under 「下载没有完成」 (audit
    /// 2026-11-26 I3-3).
    void aSwitchThatDidNotHappenIsSaid_data()
    {
        QTest::addColumn<QString>("fixture");
        QTest::addColumn<QString>("outcome");
        QTest::addColumn<QString>("sentence");
        QTest::newRow("faster primary") << QStringLiteral("ready") << QStringLiteral("not_switched_faster_primary")
            << QString::fromUtf8("没有切换到 GitCode：GitHub 的下载比镜像更快，这次下载继续使用了 GitHub。");
        QTest::newRow("mirror unavailable") << QStringLiteral("failed") << QStringLiteral("not_switched_mirror_unavailable")
            << QString::fromUtf8("没有切换到 GitCode：镜像暂时无法使用，这次下载继续使用了 GitHub。");
        QTest::newRow("primary ended") << QStringLiteral("ready") << QStringLiteral("not_switched_primary_ended")
            << QString::fromUtf8("没有切换到 GitCode：切换生效之前，GitHub 的下载已经结束。");
        QTest::newRow("switched") << QStringLiteral("ready") << QStringLiteral("switched") << QString();
        QTest::newRow("declined") << QStringLiteral("ready") << QStringLiteral("declined") << QString();
        QTest::newRow("unknown") << QStringLiteral("ready") << QStringLiteral("not_switched_later_reason") << QString();
        QTest::newRow("none") << QStringLiteral("failed") << QString() << QString();
    }

    void aSwitchThatDidNotHappenIsSaid()
    {
        QFETCH(QString, fixture);
        QFETCH(QString, outcome);
        QFETCH(QString, sentence);
        PageScene scene;
        scene.backend->setUpdateMirrorOutcome(outcome);
        QVERIFY(scene.open(QStringLiteral("SettingsAboutTab"), fixture));
        QTRY_COMPARE(scene.app->update()->downloadPhase(), fixture);
        const QVariantMap reported = scene.app->collectorStatus().value(QStringLiteral("update")).toMap()
                                         .value(QStringLiteral("download")).toMap();
        QCOMPARE(reported.value(QStringLiteral("mirror_outcome")).toString(), outcome);
        QCOMPARE(scene.app->update()->mirrorNotice(), sentence);
        QTRY_COMPARE(scene.shows(QStringLiteral("aboutMirrorNoticeText")), !sentence.isEmpty());
        if (!sentence.isEmpty())
            QCOMPARE(scene.textOf(QStringLiteral("aboutMirrorNoticeText")), sentence);
        QVERIFY(scene.shows(QStringLiteral("aboutDownloadStatusText")));
    }

    void reinstallIsInTheMaintainerToolsOnly()
    {
        PageScene player;
        QVERIFY(player.open(QStringLiteral("SettingsGeneralTab")));
        QTRY_VERIFY(player.app->update()->downloadSupported());
        QVERIFY(!player.shows(QStringLiteral("reinstallLatestButton")));

        PageScene maintainer;
        QVERIFY(maintainer.open(QStringLiteral("SettingsGeneralTab"), QString(), true));
        QTRY_VERIFY(maintainer.shows(QStringLiteral("reinstallLatestButton")));
        QCOMPARE(maintainer.textOf(QStringLiteral("reinstallLatestButton")),
                 QString::fromUtf8("重新下载最新正式版"));
        QTRY_VERIFY(maintainer.item(QStringLiteral("reinstallLatestButton"))->isEnabled());
        QVERIFY(maintainer.press(QStringLiteral("reinstallLatestButton")));
        QTRY_COMPARE(maintainer.backend->startUpdateDownloadCount(), 1);
        QCOMPARE(maintainer.backend->lastStartUpdateDownload(),
                 (QJsonObject{{QStringLiteral("reinstall"), true},
                              {QStringLiteral("expected_version"), QStringLiteral("99.9.9")}}));
    }

    void anOldCollectorKeepsTheBrowserButtonEverywhere()
    {
        for (const QString &element : {QStringLiteral("DashboardPage"),
                                       QStringLiteral("SettingsGeneralTab"),
                                       QStringLiteral("SettingsAboutTab")}) {
            PageScene scene;
            scene.backend->setUpdateDownloadSupported(false);
            QVERIFY(scene.open(element));
            QString button = QStringLiteral("aboutDownloadInstallerButton");
            if (element == QLatin1String("DashboardPage"))
                button = QStringLiteral("downloadInstallerButton");
            else if (element == QLatin1String("SettingsGeneralTab"))
                button = QStringLiteral("checkUpdateNowButton");
            QTRY_COMPARE(scene.textOf(button), QString::fromUtf8("下载新版本"));
            QVERIFY(scene.press(button));
            QTRY_COMPARE(scene.opened, QStringList{QLatin1String(kMockInstallerUrl)});
        }
    }

    // -- the application quits (last: they emit QCoreApplication::aboutToQuit) --

    void theReReadStopsWhenTheApplicationQuits()
    {
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("DOWNLOADING"),
            {{QStringLiteral("received_bytes"), kMiB}})));
        const auto *update = scene.update();
        QTRY_VERIFY(update->polling());
        QTRY_VERIFY(scene.backend->statusReads >= 3);
        emitAboutToQuit();
        QVERIFY(!update->polling());
        // A read already out may still be answered; none is sent after it.
        QTest::qWait(50);
        const int settled = scene.backend->statusReads;
        QTest::qWait(150);
        QCOMPARE(scene.backend->statusReads, settled);
        QVERIFY(!update->polling());
    }

};
} // namespace

MR_DESKTOP_TEST_SUITE(UpdateDownload)
{
    return runUpdateTests<UpdateDownloadTests>(argc, argv);
}

#include "UpdateDownloadTests.moc"
