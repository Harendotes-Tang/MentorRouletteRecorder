// ---------------------------------------------------------------------------
// Installer validation and launch (docs/privacy-boundary.md §8.6).
//
// What it pins:
//   * 立即安装 starts the file only after this process checked it - where it is,
//     that it is a regular file, its SHA-256 - and each failed check starts
//     nothing; it is refused while a run is in progress or not known; it quits
//     through the injected exit only after the start succeeded, and stays when
//     the start was declined;
//   * the hash is read in slices, visibly (立即安装 disabled and busy), and quitting stops it;
//   * the installer is held from its checksum to its start: while it is read
//     and while the shell is asked to start it, nobody can write to it, rename
//     it, delete it or rename its folder; every attempt that is given up lets
//     go of it, and a started one is let go of when the application quits;
//   * a shipping (IPC) build hands the file to the shell, a mock run starts
//     nothing - both as the library composes them, not as a test replaces them;
//   * a refusal shows a player its sentence only and a maintainer the code too;
//
// No test ever starts a program: every controller gets a launcher that records
// the path, and an exit that records the call - except the one test of the
// shipping launcher, where QDesktopServices hands the file to a stand-in.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "FileTestSupport.h"
#include "IpcBackend.h"
#include "UpdateInstallTestSupport.h"

#include <QDesktopServices>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QUuid>

// Last: it brings <windows.h>.
#include "InstallerTampering.h"

namespace {

QString sha256Of(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QString::fromLatin1(QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex());
}

/// What an AppController with no Collector behind it cannot know, stood in for:
/// where the Collector keeps its data, that no run is in progress, and the
/// exit. The launcher is left as the composition made it.
void standInForTheCollector(mr::UpdateController *update, const QString &dataDirectory, int *quits)
{
    update->setDataDirectoryProvider([dataDirectory] { return dataDirectory; });
    update->setRunProbe([] { return std::optional<bool>(false); });
    update->setQuitter([quits] { ++*quits; });
}

} // namespace

/// Stands in for the system shell: QDesktopServices hands it every file:
/// address instead of opening it (QDesktopServices::setUrlHandler), so the
/// launcher a shipping build uses can be called without starting anything.
namespace {
class ShellStandIn final : public QObject
{
    Q_OBJECT

public:
    QList<QUrl> opened;

public Q_SLOTS:
    void open(const QUrl &url) { opened.append(url); }
};
} // namespace

namespace {
class UpdateInstallTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerShippingQml());
    }

    // -- 立即安装 -------------------------------------------------------------

    void installStartsTheVerifiedInstallerAndThenQuits()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath());
        QVERIFY(!file.sha256.isEmpty());
        scene.open(Scene::ready(file.path, file.sha256));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        QCOMPARE(update->downloadActionText(), QString::fromUtf8("立即安装"));
        QVERIFY(update->downloadStatusText().contains(QString::fromUtf8("本软件随后关闭")));
        QVERIFY(update->downloadStatusText().contains(QString::fromUtf8("请按 Windows 提示完成安装")));

        update->downloadAction();
        QTRY_COMPARE(scene.events, (QStringList{QStringLiteral("launch"), QStringLiteral("quit")}));
        QCOMPARE(QDir::fromNativeSeparators(scene.launched.constFirst()), file.path);
        QVERIFY(update->installProblem().isEmpty());
    }

    void anOlderReadyInstallerRequiresAnExplicitReinstall()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath());
        auto ready = Scene::ready(file.path, file.sha256);
        ready.insert(QStringLiteral("update_available"), false);
        scene.open(ready);
        auto *update = scene.update();
        QTRY_VERIFY(update->canReinstall());
        QVERIFY(update->downloadPhase().isEmpty());
        update->install();
        QVERIFY(!update->verifyingInstaller());
        update->reinstallLatest();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        // A record, a note or an import changes no applicable version: the
        // explicit reinstall stays on offer while the status is read again.
        const int reads = scene.backend->statusReads;
        Q_EMIT scene.backend->liveEvent({{"kind", "stats_invalidated"}});
        QCOMPARE(update->downloadPhase(), QStringLiteral("ready"));
        QTRY_VERIFY(scene.backend->statusReads > reads);
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        QVERIFY(scene.launched.isEmpty());
        update->install();
        QTRY_COMPARE(scene.launched.size(), 1);
    }

    void aWithdrawnOfferCannotLaunchDuringTheFinalChecksum()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath());
        auto ready = Scene::ready(file.path, file.sha256);
        scene.open(ready);
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        QVERIFY(update->verifyingInstaller());
        QSignalSpy toasts(update, &mr::UpdateController::toastRequested);
        ready.insert(QStringLiteral("update_available"), false);
        update->refreshFromStatus({{"update", ready.toVariantMap()}});
        QVERIFY(!update->verifyingInstaller());
        QVERIFY(update->downloadPhase().isEmpty());
        // The ring stopped turning, and the player is told why nothing started.
        QCOMPARE(toasts.count(), 1);
        QVERIFY(toasts.constFirst().constFirst().toString().contains(QString::fromUtf8("已停止校验")));
        QCoreApplication::processEvents();
        QVERIFY(scene.launched.isEmpty());
    }

    void aChecksumThatEndsBeforeTheFreshStatusWaitsForIt_data()
    {
        QTest::addColumn<bool>("stillOffered");
        QTest::newRow("same offer") << true;
        QTest::newRow("offer withdrawn") << false;
    }

    // Clicked after stats_invalidated and before the status it asks for: the checked file
    // stays held and waits for that answer. Still offered, it starts without another
    // click; withdrawn, nothing starts and the player is told why.
    void aChecksumThatEndsBeforeTheFreshStatusWaitsForIt()
    {
        QFETCH(bool, stillOffered);
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath());
        scene.open(Scene::ready(file.path, file.sha256));
        QSignalSpy runRead(scene.app.get(), &mr::AppController::currentRunChanged);
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        QTRY_VERIFY(!runRead.isEmpty());
        scene.backend->holdStatus = true;
        Q_EMIT scene.backend->liveEvent({{"kind", "stats_invalidated"}});
        update->install();
        QTest::qWait(100);
        QVERIFY2(scene.launched.isEmpty(), "started before the status read had answered");
        QVERIFY(update->verifyingInstaller());
        QVERIFY(!update->downloadActionEnabled());
        QVERIFY(!scene.backend->heldStatus.isEmpty());

        QSignalSpy toasts(update, &mr::UpdateController::toastRequested);
        if (!stillOffered)
            scene.backend->update = {{"enabled", true}, {"update_available", false}};
        scene.backend->releaseStatus();
        if (stillOffered) {
            QTRY_COMPARE(scene.events, (QStringList{QStringLiteral("launch"), QStringLiteral("quit")}));
            return;
        }
        QTRY_VERIFY(!update->verifyingInstaller());
        QCOMPARE(toasts.count(), 1);
        QVERIFY(toasts.constFirst().constFirst().toString().contains(QString::fromUtf8("已停止校验")));
        QTest::qWait(50);
        QVERIFY(scene.launched.isEmpty());
        // Given up: the file is let go of, and a clean-up can delete it.
        QVERIFY(QFile::remove(file.path));
    }

    void statsInvalidatedDuringTheChecksumKeepsAnUnchangedOffer()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath(), 512LL * 1024);
        scene.open(Scene::ready(file.path, file.sha256));
        QSignalSpy runRead(scene.app.get(), &mr::AppController::currentRunChanged);
        auto *update = scene.update();
        update->setHashSliceBytes(4096);
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        QTRY_VERIFY(!runRead.isEmpty());
        const int reads = scene.backend->statusReads;
        QSignalSpy toasts(update, &mr::UpdateController::toastRequested);
        update->install();
        QVERIFY(update->verifyingInstaller());
        // An automatic record, a note, an import or a clean-up: the fresh status
        // names the same installer, so the checksum carries on and the file starts.
        Q_EMIT scene.backend->liveEvent({{"kind", "stats_invalidated"}});
        QVERIFY(update->verifyingInstaller());
        QCOMPARE(update->downloadPhase(), QStringLiteral("ready"));
        QTRY_COMPARE(scene.events, (QStringList{QStringLiteral("launch"), QStringLiteral("quit")}));
        QVERIFY(scene.backend->statusReads > reads);
        QVERIFY(toasts.isEmpty());
        QVERIFY(update->installProblem().isEmpty());
    }

    void theInstallerPathMayDifferOnlyInLetterCase()
    {
        // Windows compares paths without regard to case; the file name itself
        // is the Collector's and must match exactly.
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath());
        QString reported = file.path;
        const QString name = QFileInfo(reported).fileName();
        reported = QFileInfo(reported).absolutePath().toUpper() + QLatin1Char('/') + name;
        scene.open(Scene::ready(reported, file.sha256));
        QTRY_COMPARE(scene.update()->downloadPhase(), QStringLiteral("ready"));
        scene.update()->install();
        QTRY_COMPARE(scene.launched.size(), 1);
    }

    void installStartsNothingOutsideTheUpdatesDirectory_data()
    {
        QTest::addColumn<QString>("relative");
        QTest::addColumn<QString>("version");
        QTest::addColumn<bool>("absolute");
        QTest::newRow("another-directory")
            << "elsewhere/MentorRecorder-9.9.9-setup.exe" << "9.9.9" << true;
        QTest::newRow("the-data-directory-itself")
            << "MentorRecorder-9.9.9-setup.exe" << "9.9.9" << true;
        QTest::newRow("another-versions-name")
            << "updates/MentorRecorder-9.9.8-setup.exe" << "9.9.9" << true;
        QTest::newRow("another-name") << "updates/setup.exe" << "9.9.9" << true;
        QTest::newRow("dot-segments")
            << "updates/../updates/MentorRecorder-9.9.9-setup.exe" << "9.9.9" << true;
        QTest::newRow("relative") << "updates/MentorRecorder-9.9.9-setup.exe" << "9.9.9" << false;
        QTest::newRow("not-a-version")
            << "updates/MentorRecorder-..-setup.exe" << ".." << true;
    }

    void installStartsNothingOutsideTheUpdatesDirectory()
    {
        QFETCH(QString, relative);
        QFETCH(QString, version);
        QFETCH(bool, absolute);
        Scene scene;
        // The file is really there and its checksum is right: only where it is
        // can stop it.
        const InstallerFile file =
            writeInstaller(QDir::cleanPath(scene.dataDirectory.filePath(relative)));
        QVERIFY(!file.sha256.isEmpty());
        QString reported = absolute ? scene.dataDirectory.path() + QLatin1Char('/') + relative
                                    : relative;
        QJsonObject status = Scene::ready(reported, file.sha256);
        QJsonObject object = status.value(QStringLiteral("download")).toObject();
        object.insert(QStringLiteral("version"), version);
        status.insert(QStringLiteral("download"), object);
        status.insert(QStringLiteral("latest_version"), version);
        scene.open(status);
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        QTRY_VERIFY(!update->installProblem().isEmpty());
        QTest::qWait(50);
        QVERIFY2(scene.launched.isEmpty(), qPrintable(reported));
        QVERIFY(scene.events.isEmpty());
        QVERIFY(update->installProblem().contains(QString::fromUtf8("没有启动")));
        // The browser download remains.
        QVERIFY(update->browserFallbackOffered());
        QVERIFY(scene.app->toastMessage().contains(QString::fromUtf8("没有启动")));
    }

    void installStartsNothingThatIsNotARegularFile()
    {
        Scene scene;
        // A directory where the installer should be.
        QVERIFY(QDir().mkpath(scene.installerPath()));
        scene.open(Scene::ready(scene.installerPath(), QString(64, QLatin1Char('a'))));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        QTRY_VERIFY(!update->installProblem().isEmpty());
        QTest::qWait(50);
        QVERIFY(scene.launched.isEmpty());
        QVERIFY(scene.events.isEmpty());

        // Nothing there at all.
        QVERIFY(QDir(scene.installerPath()).removeRecursively());
        update->install();
        QTest::qWait(50);
        QVERIFY(scene.launched.isEmpty());
        QVERIFY(scene.events.isEmpty());
    }

    void installStartsNothingThroughALinkedUpdatesDirectory()
    {
        Scene scene;
        QTemporaryDir elsewhere;
        const InstallerFile file =
            writeInstaller(elsewhere.filePath(QStringLiteral("MentorRecorder-9.9.9-setup.exe")));
        const QString link = scene.dataDirectory.filePath(QStringLiteral("updates"));
        // A junction needs no privilege; a test machine that cannot make one
        // still runs every other check.
        if (!mrtest::makeJunction(link, elsewhere.path()) || !QFileInfo::exists(scene.installerPath()))
            QSKIP("this machine cannot create a directory junction");
        scene.open(Scene::ready(scene.installerPath(), file.sha256));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        QTRY_VERIFY(!update->installProblem().isEmpty());
        QTest::qWait(50);
        QVERIFY(scene.launched.isEmpty());
        QVERIFY(scene.events.isEmpty());
        QDir().rmdir(link);
    }

    void installStartsNothingWhoseChecksumDiffers()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath());
        QString other = file.sha256;
        other[0] = other.at(0) == QLatin1Char('0') ? QLatin1Char('1') : QLatin1Char('0');
        scene.open(Scene::ready(file.path, other));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        QTRY_VERIFY(!update->installProblem().isEmpty());
        QVERIFY(!update->verifyingInstaller());
        QTest::qWait(50);
        QVERIFY(scene.launched.isEmpty());
        QVERIFY(scene.events.isEmpty());
        QVERIFY(update->installProblem().contains(QString::fromUtf8("安装包未通过校验")));
        // Given up: the file is let go of, and a clean-up can delete it.
        QVERIFY(QFile::remove(file.path));
    }

    void theChecksumIsReadInSlicesAndShownAsVerifying()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath(), 512LL * 1024);
        scene.open(Scene::ready(file.path, file.sha256));
        auto *update = scene.update();
        update->setHashSliceBytes(4096);
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        // install() returned with the file unread: the window keeps painting.
        QVERIFY(update->verifyingInstaller());
        QCOMPARE(update->downloadActionText(), QString::fromUtf8("立即安装"));
        QVERIFY(!update->downloadActionEnabled());
        QVERIFY(scene.launched.isEmpty());
        QTRY_COMPARE(scene.launched.size(), 1);
        QVERIFY(!update->verifyingInstaller());
    }

    void installWaitsForTheRunToEnd_data()
    {
        QTest::addColumn<QString>("state");
        QTest::newRow("matched") << "MENTOR_MATCHED";
        QTest::newRow("in-the-duty") << "ENTERED_DUTY";
    }

    void installWaitsForTheRunToEnd()
    {
        QFETCH(QString, state);
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath());
        scene.backend->currentRun.insert(QStringLiteral("state"), state);
        scene.open(Scene::ready(file.path, file.sha256));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        QTRY_COMPARE(scene.app->currentRunState(), state);
        update->install();
        QTRY_VERIFY(!update->installProblem().isEmpty());
        QVERIFY(update->installProblem().contains(QString::fromUtf8("导随")));
        QVERIFY(!update->verifyingInstaller());
        QTest::qWait(50);
        QVERIFY(scene.launched.isEmpty());
        QVERIFY(scene.events.isEmpty());
    }

    void installWaitsWhileTheRunIsNotKnown()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath());
        scene.backend->failCurrentRun = true;
        scene.open(Scene::ready(file.path, file.sha256));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        QTRY_VERIFY(!update->installProblem().isEmpty());
        QTest::qWait(50);
        QVERIFY(scene.launched.isEmpty());
    }

    void aDeclinedStartKeepsTheApplicationRunning()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath());
        scene.launchSucceeds = false;
        scene.open(Scene::ready(file.path, file.sha256));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        QTRY_COMPARE(scene.launched.size(), 1);
        QTRY_VERIFY(!update->installProblem().isEmpty());
        QCOMPARE(scene.events, QStringList{QStringLiteral("launch")});
        QCOMPARE(update->downloadPhase(), QStringLiteral("ready"));
        QVERIFY(update->installProblem().contains(QString::fromUtf8("继续运行")));
        QVERIFY(update->browserFallbackOffered());
        // Given up: the file is let go of, and a clean-up can delete it.
        QVERIFY(QFile::remove(file.path));
    }

    void nothingCanReplaceTheInstallerFromItsChecksumToItsStart()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath(), 512LL * 1024);
        mrtest::Tampering atStart;
        scene.duringLaunch = [&atStart](const QString &path) { atStart = mrtest::tryToReplace(path); };
        scene.open(Scene::ready(file.path, file.sha256));
        auto *update = scene.update();
        update->setHashSliceBytes(4096);
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        QVERIFY(update->verifyingInstaller());
        // While it is read for its checksum...
        const mrtest::Tampering whileChecked = mrtest::tryToReplace(file.path);
        QVERIFY2(!whileChecked.any(), qPrintable(whileChecked.describe()));
        // ...and while the shell is asked to start it.
        QTRY_COMPARE(scene.events, (QStringList{QStringLiteral("launch"), QStringLiteral("quit")}));
        QVERIFY2(!atStart.any(), qPrintable(atStart.describe()));
        QCOMPARE(sha256Of(file.path), file.sha256);
        // A started installer stays held until the application has gone, which
        // the recorded exit never makes it do here; then a clean-up can delete it.
        QVERIFY(!QFile::remove(file.path));
        scene.app.reset();
        QVERIFY(QFile::remove(file.path));
    }

    void aRunThatBeginsDuringTheChecksumStartsNothing()
    {
        bool running = false;
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath(), 512LL * 1024);
        scene.open(Scene::ready(file.path, file.sha256));
        auto *update = scene.update();
        update->setRunProbe([&running] { return std::optional<bool>(running); });
        update->setHashSliceBytes(4096);
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        QVERIFY(update->verifyingInstaller());
        running = true;
        QTRY_VERIFY(!update->installProblem().isEmpty());
        QVERIFY(update->installProblem().contains(QString::fromUtf8("导随")));
        QVERIFY(!update->verifyingInstaller());
        QTest::qWait(50);
        QVERIFY(scene.launched.isEmpty());
        QVERIFY(scene.events.isEmpty());
        QVERIFY(QFile::remove(file.path));
    }

    void stateEventInvalidatesIdleDuringChecksum_data()
    {
        QTest::addColumn<bool>("hold");
        QTest::newRow("read-failed-online") << false;
        QTest::newRow("read-still-pending") << true;
    }

    void stateEventInvalidatesIdleDuringChecksum()
    {
        QFETCH(bool, hold);
        Scene scene;
        const auto file = writeInstaller(scene.installerPath(), 512LL * 1024);
        scene.open(Scene::ready(file.path, file.sha256));
        auto *update = scene.update();
        QSignalSpy read(scene.app.get(), &mr::AppController::currentRunChanged);
        QTRY_VERIFY(!read.isEmpty());
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->setHashSliceBytes(4096);
        update->install();
        QVERIFY(update->verifyingInstaller());
        // Queue an older IDLE reply, then invalidate it without losing the pipe.
        scene.app->refreshStatus();
        scene.backend->holdCurrentRun = hold;
        scene.backend->failCurrentRun = !hold;
        Q_EMIT scene.backend->liveEvent({{QStringLiteral("kind"), QStringLiteral("run_state_changed")},
                                         {QStringLiteral("state"), QStringLiteral("MENTOR_MATCHED")}});
        QTRY_VERIFY(!update->verifyingInstaller());
        QVERIFY(!update->installProblem().isEmpty());
        QVERIFY(scene.events.isEmpty());

        scene.backend->holdCurrentRun = false;
        scene.backend->failCurrentRun = false;
        read.clear();
        scene.app->refreshStatus();
        QTRY_VERIFY(!read.isEmpty());
        update->install();
        QTRY_COMPARE(scene.events, (QStringList{QStringLiteral("launch"), QStringLiteral("quit")}));
    }

    void aPipeDropDuringTheChecksumStartsNothing()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath(), 512LL * 1024);
        scene.open(Scene::ready(file.path, file.sha256));
        QSignalSpy runRead(scene.app.get(), &mr::AppController::currentRunChanged);
        auto *update = scene.update();
        update->setHashSliceBytes(4096);
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        // The current run has been read, so without the drop this would start
        // (until it is read, 立即安装 is refused before anything is hashed).
        QTRY_VERIFY(!runRead.isEmpty());
        update->install();
        QVERIFY(update->verifyingInstaller());
        // Reading a local file needs no pipe; what may start is asked again
        // after it, and with the Collector gone the run is no longer known.
        scene.backend->setConnected(false);
        QTRY_VERIFY(!update->installProblem().isEmpty());
        QVERIFY(!update->verifyingInstaller());
        QTest::qWait(50);
        QVERIFY(scene.launched.isEmpty());
        QVERIFY(scene.events.isEmpty());
        QVERIFY(QFile::remove(file.path));
    }

    // -- what starts the installer in a shipping build ------------------------

    void aShippingBuildAsksTheShellAndAMockRunStartsNothing()
    {
        // The launcher the composition installs is called here. QDesktopServices
        // hands every file: address to the stand-in instead of the shell, and on
        // the offscreen platform nothing could be opened even without it.
        if (QGuiApplication::platformName() != QLatin1String("offscreen"))
            QSKIP("calls the shipping launcher: runs on the offscreen platform only");
        ShellStandIn shell;
        QDesktopServices::setUrlHandler(QStringLiteral("file"), &shell, "open");
        const auto restore = qScopeGuard([] { QDesktopServices::unsetUrlHandler(QStringLiteral("file")); });

        // An IPC build, on a pipe no Collector serves; only what needs one is
        // stood in for, never the launcher.
        QTemporaryDir directory;
        const InstallerFile file =
            writeInstaller(directory.filePath(QStringLiteral("updates/MentorRecorder-9.9.9-setup.exe")));
        QVERIFY(!file.sha256.isEmpty());
        mr::IpcBackend ipc(nullptr, QStringLiteral("MentorRecorder-test-%1")
                                        .arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
        mr::AppController shipping(&ipc, nullptr);
        int quits = 0;
        standInForTheCollector(shipping.update(), directory.path(), &quits);
        shipping.update()->refreshFromStatus(
            {{QStringLiteral("update"), Scene::ready(file.path, file.sha256).toVariantMap()}});
        QCOMPARE(shipping.update()->downloadPhase(), QStringLiteral("ready"));
        shipping.update()->install();
        QTRY_COMPARE(quits, 1);
        QCOMPARE(shell.opened.size(), 1);
        QVERIFY(shell.opened.constFirst().isLocalFile());
        QCOMPARE(QDir::fromNativeSeparators(shell.opened.constFirst().toLocalFile()), file.path);

        // A mock run: its "installer" is a text file it wrote itself, and the
        // composition gives it a launcher that starts nothing.
        mr::MockBackend mock;
        QTemporaryDir mockDirectory;
        mock.setDataDirectory(mockDirectory.path());
        mock.setLiveMode(mr::MockBackend::LiveMode::None);
        mock.setUpdateDownloadFixture(QStringLiteral("ready"));
        mr::AppController mockRun(&mock, nullptr);
        int mockQuits = 0;
        standInForTheCollector(mockRun.update(), mockDirectory.path(), &mockQuits);
        QTRY_COMPARE(mockRun.update()->downloadPhase(), QStringLiteral("ready"));
        mockRun.update()->install();
        QTRY_VERIFY(!mockRun.update()->installProblem().isEmpty());
        QVERIFY(mockRun.update()->installProblem().contains(QString::fromUtf8("没有启动")));
        QTest::qWait(50);
        QCOMPARE(mockQuits, 0);
        QCOMPARE(shell.opened.size(), 1);
    }

    void aRefusalShowsAPlayerItsSentenceAndAMaintainerTheCodeToo()
    {
        for (const bool maintainer : {false, true}) {
            Scene scene;
            const InstallerFile file = writeInstaller(scene.installerPath());
            QString other = file.sha256;
            other[0] = other.at(0) == QLatin1Char('0') ? QLatin1Char('1') : QLatin1Char('0');
            scene.open(Scene::ready(file.path, other));
            scene.app->setMaintainerToolsVisible(maintainer);
            auto *update = scene.update();
            QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
            update->install();
            QTRY_VERIFY(!update->installProblem().isEmpty());
            const QString text = update->installProblem();
            static const QRegularExpression code(QStringLiteral("\\([A-Z_]+\\)$"));
            QCOMPARE(text.contains(code), maintainer);
            if (!maintainer)
                QVERIFY2(readsWithoutLatin(text), qPrintable(text));
        }
    }

    // -- the application quits (last: they emit QCoreApplication::aboutToQuit) --

    void quittingStopsTheChecksum()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath(), 512LL * 1024);
        scene.open(Scene::ready(file.path, file.sha256));
        auto *update = scene.update();
        update->setHashSliceBytes(1024);
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        QVERIFY(update->verifyingInstaller());
        emitAboutToQuit();
        QVERIFY(!update->verifyingInstaller());
        QTest::qWait(200);
        QVERIFY(scene.launched.isEmpty());
        QVERIFY(scene.events.isEmpty());
        // And 立即安装 is not taken up again on the way out.
        update->install();
        QTest::qWait(100);
        QVERIFY(scene.launched.isEmpty());
        // Given up: the file is let go of, and a clean-up can delete it.
        QVERIFY(QFile::remove(file.path));
    }

    void aStartedInstallerIsHeldUntilTheApplicationQuits()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath());
        scene.open(Scene::ready(file.path, file.sha256));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        QTRY_COMPARE(scene.events, (QStringList{QStringLiteral("launch"), QStringLiteral("quit")}));
        // The exit has been asked for; until the application leaves, the file
        // the installer was started from stays as it was.
        QVERIFY(!QFile::remove(file.path));
        emitAboutToQuit();
        QVERIFY(QFile::remove(file.path));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(UpdateInstall)
{
    return runUpdateTests<UpdateInstallTests>(argc, argv);
}

#include "UpdateInstallTests.moc"
