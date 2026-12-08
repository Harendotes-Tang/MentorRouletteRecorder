// Graceful stop, serve-lease identity and takeover of an unresponsive Collector.

#include "DesktopTestRunner.h"
#include "BuildFlavour.h"
#include "CollectorProcess.h"
#include "CollectorStubTestSupport.h"
#include "PipeName.h"
#include "ScopedEnvironmentVariable.h"
#include "TestCollectorGuard.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <utility>

#ifdef Q_OS_WIN
// libstdc++ on MinGW defines NOMINMAX itself; see CollectorProcess.cpp.
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace {

/// A program that stays alive until it is killed, so a stop() that waits can be
/// timed. PAUSE blocks on the standard input QProcess gives it and nothing ever
/// writes to that pipe; it also ignores the WM_CLOSE terminate() sends, which
/// is the worst case stop() has to stay fast through.
QString longLivedProgram(const QString &directory)
{
#ifdef Q_OS_WIN
    return mrtest::writeStubScript(directory, QStringLiteral("long-lived.cmd"),
                                   QByteArrayLiteral("pause > nul\r\n"));
#else
    Q_UNUSED(directory)
    return QStringLiteral("/bin/sleep");
#endif
}

/// A program that exits with the Collector's "the lease is held but the holder
/// is not answering" code.
QString unresponsiveHolderProgram(const QString &directory)
{
#ifdef Q_OS_WIN
    return mrtest::writeStubScript(directory, QStringLiteral("unresponsive-holder.cmd"),
                                   QByteArrayLiteral("exit /b ")
                                       + QByteArray::number(mr::CollectorProcess::kUnresponsiveHolderExitCode)
                                       + QByteArrayLiteral("\r\n"));
#else
    Q_UNUSED(directory)
    return QString();
#endif
}

using mrtest::ageServePid;
using mrtest::servePidName;
using mrtest::writeServePid;

/// One tasklist/taskkill call the takeover made.
struct ToolCall {
    QString tool;
    QStringList arguments;

    bool forced() const { return arguments.contains(QStringLiteral("/F")); }
};

/// Lets \a collector run no tool at all: each tasklist/taskkill call is recorded
/// in \a calls and answered with exit code 0 and no output.
void recordToolCalls(mr::CollectorProcess &collector, QList<ToolCall> &calls)
{
    collector.setToolRunnerForTest([&calls](const QString &tool, const QStringList &arguments) {
        calls.append(ToolCall{.tool=tool, .arguments=arguments});
        return mr::CollectorProcess::ToolResult{.exitCode=0, .output=QString()};
    });
}

/// A stop-event name no Collector is waiting on.
///
/// Every takeover sets the holder's stop event, and the shipping name is
/// derived from the current user's SID - i.e. it is exactly the event the
/// developer's own running Collector is waiting on. A test must never set that
/// one.
QString isolatedStopEventName()
{
    return QStringLiteral("Local\\mr-lifecycle-test-%1.stop")
        .arg(QCoreApplication::applicationPid());
}

class CollectorLeaseTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void anAlreadyRunningExitIsReusedWithoutARestartLoop_data();
    void anAlreadyRunningExitIsReusedWithoutARestartLoop();
    void stopDoesNotBlockTheGuiThreadForSeconds();
    void stopEventIsNamedAfterThePipe();
    void stopAsksThroughTheCollectorsStopEventBeforeKilling();
    void theServeLeasePidIsReadFromTheCollectorsDataDirectory();
    void systemToolsAreJudgedByExitCodeNotByLocalisedOutput();
    void systemToolsComeFromTheSystemDirectoryNotFromTheEnvironment();
    void aFreshServeLeaseHolderIsNeverEnded();
    void aHolderThatLeavesOnItsOwnIsNeverEnded();
    void aWedgedHolderIsForcedOnlyAsALastResort();
    void aChangedLeaseStopsTheTakeover_data();
    void aChangedLeaseStopsTheTakeover();
    void anAbortedTakeoverCannotContinueInsideANewAttempt();
    void anAbortedPoliteKillTimerCannotContinueInsideANewAttempt();
    void aHolderThatRefusesToBeEndedIsReportedRatherThanClaimedEnded();
    void eachTakeoverCountsOnceAgainstTheCap();
    void anUnresponsiveHolderExitAsksBeforeItEndsAnything();
    void aQueuedGraceSignalsOnlyTheSameDisconnectedHolder_data();
    void aQueuedGraceSignalsOnlyTheSameDisconnectedHolder();
    void aVanishedHolderJustLetsOurOwnChildTakeTheLease();
    void stopAsksAChildThatHasNotRecordedItsLeaseYet();
    void stopNeverAsksTheCollectorOfAnotherHolder();
    void theGracefulStopWaitCoversTheCollectorsOwnShutdown();
};
} // namespace

void CollectorLeaseTests::anAlreadyRunningExitIsReusedWithoutARestartLoop_data()
{
    QTest::addColumn<bool>("holderRecorded");
    QTest::newRow("holder still recorded") << true;
    QTest::newRow("holder gone") << false;
}

/// The Collector has its own exit code for "another instance already holds the
/// serve lease", so this does not depend on our pipe having connected first. A
/// child that lost that race must not be read as a crash and restarted forever.
/// A holder that is shutting down keeps serve.pid until it has released the
/// lease: once the file is gone, our own child is started again at once rather
/// than after the owner's reconnect backoff; a child that exits 4 again is followed
/// ever more slowly, inside the window the first exit opened (review RV-DC-3).
void CollectorLeaseTests::anAlreadyRunningExitIsReusedWithoutARestartLoop()
{
    QFETCH(bool, holderRecorded);
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));
    if (holderRecorded)
        QVERIFY(writeServePid(data.path(), 424242));
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub = mrtest::refusingProgram(directory.path(), mr::CollectorProcess::kAlreadyRunningExitCode,
                                                 QByteArrayLiteral("ERR_ALREADY_RUNNING: held"));
    if (stub.isEmpty())
        QSKIP("No way to fake an ERR_ALREADY_RUNNING exit on this machine.");

    // When each launch began and each exit 4 was reported; before the collector, which reports its stop.
    QElapsedTimer clock;
    QList<qint64> starts;
    QList<qint64> exits;
    mr::CollectorProcess collector(stub, nullptr);
    constexpr int kWatchMs = 50;
    constexpr int kWindowMs = 1000;
    collector.setVacantWatchForTest(kWatchMs, kWindowMs);
    QSignalSpy restarts(&collector, &mr::CollectorProcess::restarted);
    QObject::connect(&collector, &mr::CollectorProcess::stateChanged, &collector, [&] {
        if (collector.stateToken() == QLatin1String("starting")) starts.append(clock.elapsed());
        if (collector.stateToken() == QLatin1String("reused")) exits.append(clock.elapsed());
    });
    clock.start();
    // Deliberately NOT connected: the exit code alone has to carry the decision.
    collector.noteBackendConnected(false);
    collector.start();

    QTRY_COMPARE_WITH_TIMEOUT(collector.stateToken(), QStringLiteral("reused"), 10000);
    QVERIFY(collector.statusText().contains(QString::fromUtf8("已有后台服务")));
    if (holderRecorded) {
        QTest::qWait(mr::CollectorProcess::minBackoffMs() * 3);
        QCOMPARE(mrtest::launchesIn(directory.path()), 1);
    } else {
        QTRY_VERIFY_WITH_TIMEOUT(starts.size() >= 2, 10000);
        QTest::qWait(kWindowMs + 1500); // past the window and any child started inside it
        QCOMPARE(collector.stateToken(), QStringLiteral("reused"));
        QCOMPARE(mrtest::launchesIn(directory.path()), static_cast<int>(starts.size()));
        // Relaunch k waits 50 * 2^(k-1) ms after the exit before it, and starts within
        // 1 s of the first exit: four at most (50 + 100 + 200 + 400 < 1000 < 1550).
        QVERIFY2(starts.size() <= 5, qPrintable(QString::number(starts.size())));
        for (int k = 1; k < starts.size(); ++k)
            QVERIFY2(starts.at(k) - exits.at(k - 1) >= (static_cast<unsigned>(kWatchMs) << static_cast<unsigned>(k - 1)) * 9U / 10U, qPrintable(QString::number(k)));
    }
    QCOMPARE(restarts.count(), 0);
    QVERIFY(!collector.restartPending());
}

/// stop() runs from the destructor, on the GUI thread, while the window is
/// already gone. Six seconds of waiting there is six seconds of an application
/// that has visibly stopped existing but has not quit.
void CollectorLeaseTests::stopDoesNotBlockTheGuiThreadForSeconds()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub = longLivedProgram(directory.path());
    if (stub.isEmpty())
        QSKIP("No long-lived stub program available on this machine.");

    mr::CollectorProcess collector(stub, nullptr);
    collector.start();
    QTRY_VERIFY_WITH_TIMEOUT(collector.isRunning(), 10000);

    QElapsedTimer elapsed;
    elapsed.start();
    collector.stop();
    const qint64 blockedMs = elapsed.elapsed();

    QCOMPARE(collector.stateToken(), QStringLiteral("stopped"));
    QVERIFY(!collector.isRunning());
    QVERIFY2(blockedMs < 2000,
             qPrintable(QStringLiteral("stop() blocked the GUI thread for %1 ms")
                            .arg(blockedMs)));
}

/// The Collector derives the name from the pipe, so both ends have to spell it
/// the same way: "Local\\<pipe name>.stop".
void CollectorLeaseTests::stopEventIsNamedAfterThePipe()
{
    QCOMPARE(mr::CollectorProcess::stopEventName(QStringLiteral("MentorRecorder.abc.v1")),
             QStringLiteral("Local\\MentorRecorder.abc.v1.stop"));
    QVERIFY(mr::CollectorProcess::stopEventName(QString()).isEmpty());
}

/// Qt's terminate() posts WM_CLOSE, which a console child launched with
/// CREATE_NO_WINDOW and blocked in ServeAsync() never sees. Without the stop
/// event the quit ends in TerminateProcess, skipping everything the Collector
/// only does on an orderly shutdown: deleting the temporary copy of
/// ffxiv_dx11.exe and closing the capture session row.
void CollectorLeaseTests::stopAsksThroughTheCollectorsStopEventBeforeKilling()
{
#ifndef Q_OS_WIN
    QSKIP("The stop event is a Win32 object.");
#else
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub = longLivedProgram(directory.path());
    if (stub.isEmpty())
        QSKIP("No long-lived stub program available on this machine.");

    // Our own event, never the one a Collector serving the user's real pipe is
    // waiting on: setting that would stop the machine's actual recording.
    const QString name = QStringLiteral("Local\\MentorRecorderTest.%1.stop")
                             .arg(QCoreApplication::applicationPid());
    HANDLE event = ::CreateEventW(nullptr, TRUE, FALSE,
                                  reinterpret_cast<const wchar_t *>(name.utf16()));
    QVERIFY(event != nullptr);
    QCOMPARE(::WaitForSingleObject(event, 0), static_cast<DWORD>(WAIT_TIMEOUT));

    mr::CollectorProcess collector(stub, nullptr);
    collector.setStopEventNameForTest(name);
    // The stub never honours the request; the wait is shortened so the test
    // does not sit out the whole production budget.
    const int budgetMs = 500;
    collector.setGracefulStopMsForTest(budgetMs);
    collector.start();
    QTRY_VERIFY_WITH_TIMEOUT(collector.isRunning(), 10000);

    QElapsedTimer elapsed;
    elapsed.start();
    collector.stop();
    const qint64 blockedMs = elapsed.elapsed();

    // The request was made...
    QCOMPARE(::WaitForSingleObject(event, 0), static_cast<DWORD>(WAIT_OBJECT_0));
    // ...the stub ignored it, so the fallback still ended the child...
    QVERIFY(!collector.isRunning());
    QCOMPARE(collector.stateToken(), QStringLiteral("stopped"));
    QVERIFY(!collector.lastStopWasGraceful());
    // ...and the whole thing stayed bounded.
    QVERIFY2(blockedMs < budgetMs + 2000,
             qPrintable(QStringLiteral("stop() took %1 ms").arg(blockedMs)));
    ::CloseHandle(event);
#endif
}

/// The takeover has to find the holder the same way the Collector records it:
/// serve.pid under MR_DATA_DIR, or under its logs/ folder.
void CollectorLeaseTests::theServeLeasePidIsReadFromTheCollectorsDataDirectory()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(directory.path()));

    QCOMPARE(mr::CollectorProcess::collectorDataDirectory(),
             QDir::cleanPath(QDir(directory.path()).absolutePath()));
    // Nothing recorded yet.
    QCOMPARE(mr::CollectorProcess::readServeLeasePid(), static_cast<qint64>(0));

    QVERIFY(writeServePid(directory.path(), 4242));
    QCOMPARE(mr::CollectorProcess::readServeLeasePid(), static_cast<qint64>(4242));

    // Garbage is not a pid.
    QVERIFY(writeServePid(directory.path(), 0));
    QCOMPARE(mr::CollectorProcess::readServeLeasePid(), static_cast<qint64>(0));

    // And the logs/ layout is looked at as well.
    QFile::remove(QDir(directory.path()).absoluteFilePath(servePidName()));
    QVERIFY(QDir(directory.path()).mkpath(QStringLiteral("logs")));
    QVERIFY(writeServePid(QDir(directory.path()).absoluteFilePath(QStringLiteral("logs")), 77));
    QCOMPARE(mr::CollectorProcess::readServeLeasePid(), static_cast<qint64>(77));

    // A development child serves its own pipe and writes that pipe's file; the bare
    // serve.pid beside a shared MR_DATA_DIR is the installed Collector's, never ours
    // to stop, list or end (review I5-2).
    if (mr::build::isDevelopmentBuild() && !mr::ipc::currentUserPipeName().isEmpty()) {
        QCOMPARE(QFileInfo(mr::CollectorProcess::serveLeasePidPath()).fileName(), servePidName());
        QVERIFY(QFile::remove(QDir(directory.path()).absoluteFilePath(
            QStringLiteral("logs/") + servePidName())));
        QFile installed(QDir(directory.path()).absoluteFilePath(QStringLiteral("logs/serve.pid")));
        QVERIFY(installed.open(QIODevice::WriteOnly | QIODevice::Text));
        installed.write("5151");
        installed.close();
        QCOMPARE(mr::CollectorProcess::readServeLeasePid(), static_cast<qint64>(0));
        QVERIFY(mr::CollectorProcess::serveLeasePidPath().isEmpty());
    }
}

/// taskkill and tasklist are judged by exit code and by parsed fields, never by
/// searching their output for "ERROR".
///
/// This product ships to a Chinese-language audience, and on a Chinese Windows
/// taskkill's failure reads 「错误: 无法终止 PID 为 N 的进程。」 - no ASCII
/// "ERROR" anywhere in it. Searching the output for "ERROR" reads every such
/// failure, an elevated holder refusing access included, as a success and tells
/// the user 「已结束它」 while nothing has happened.
void CollectorLeaseTests::systemToolsAreJudgedByExitCodeNotByLocalisedOutput()
{
    QVERIFY(mr::CollectorProcess::taskkillSucceeded(0));
    QVERIFY(!mr::CollectorProcess::taskkillSucceeded(1));
    QVERIFY(!mr::CollectorProcess::taskkillSucceeded(
        mr::CollectorProcess::kTaskkillNoSuchProcess));
    // "could not be run at all" is not a success either.
    QVERIFY(!mr::CollectorProcess::taskkillSucceeded(-1));

    const QString row = QStringLiteral(
        "\"MentorRecorder.Collector.exe\",\"4242\",\"Console\",\"1\",\"31,204 K\"\r\n");
    QVERIFY(mr::CollectorProcess::tasklistNamesCollector(row, 4242));
    // Right image, wrong pid. A bare substring search would have said yes.
    QVERIFY(!mr::CollectorProcess::tasklistNamesCollector(row, 4243));
    // Right pid, wrong image: serve.pid was stale and Windows reused the number.
    QVERIFY(!mr::CollectorProcess::tasklistNamesCollector(
        QStringLiteral("\"notepad.exe\",\"4242\",\"Console\",\"1\",\"9,001 K\"\r\n"), 4242));
    // Case is not part of the identity of a Windows file name.
    QVERIFY(mr::CollectorProcess::tasklistNamesCollector(
        QStringLiteral("\"mentorrecorder.collector.EXE\",\"4242\",\"Console\",\"1\",\"1 K\""),
        4242));
    // The localised "nothing matched" sentence is not a row, in either language.
    QVERIFY(!mr::CollectorProcess::tasklistNamesCollector(
        QString::fromUtf8("信息: 没有运行的任务匹配指定标准。"), 4242));
    QVERIFY(!mr::CollectorProcess::tasklistNamesCollector(
        QStringLiteral("INFO: No tasks are running which match the specified criteria."), 4242));
    QVERIFY(!mr::CollectorProcess::tasklistNamesCollector(QString(), 4242));
    QVERIFY(!mr::CollectorProcess::tasklistNamesCollector(row, 0));
}

/// Review I1-4: tasklist and taskkill come from the system directory Windows
/// reports, never from %SystemRoot%. The environment is the user's to change
/// (HKCU\Environment), and an elevated Desktop would otherwise start a binary
/// planted there at high integrity when it takes over the serve lease.
void CollectorLeaseTests::systemToolsComeFromTheSystemDirectoryNotFromTheEnvironment()
{
#ifdef Q_OS_WIN
    QTemporaryDir planted;
    QVERIFY(planted.isValid());
    QVERIFY(QDir(planted.path()).mkpath(QStringLiteral("System32")));
    const QStringList tools{QStringLiteral("tasklist.exe"), QStringLiteral("taskkill.exe")};
    for (const QString &tool : tools) {
        QFile file(QDir(planted.path()).absoluteFilePath(QStringLiteral("System32/") + tool));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("MZ");
    }
    const mrtest::ScopedEnvironmentVariable systemRoot("SystemRoot",
                                                       QDir::toNativeSeparators(planted.path()).toLocal8Bit());

    wchar_t buffer[MAX_PATH] = {};
    const UINT length = GetSystemDirectoryW(buffer, MAX_PATH);
    QVERIFY(length > 0 && length < MAX_PATH);
    const QString systemDirectory =
        QDir::cleanPath(QDir::fromNativeSeparators(QString::fromWCharArray(buffer, static_cast<int>(length))));

    for (const QString &tool : tools) {
        const QString path = QDir::cleanPath(mr::CollectorProcess::systemToolPath(tool));
        QVERIFY2(!path.startsWith(QDir::cleanPath(planted.path()), Qt::CaseInsensitive), qPrintable(path));
        QCOMPARE(QFileInfo(path).absolutePath().toLower(), systemDirectory.toLower());
        QCOMPARE(QFileInfo(path).fileName().toLower(), tool);
        QVERIFY(QFileInfo::exists(path));
    }
    // A tool that is not there is not run at all.
    QVERIFY(mr::CollectorProcess::systemToolPath(QStringLiteral("no-such-tool-i1-4.exe")).isEmpty());
#else
    QSKIP("tasklist and taskkill are Windows tools");
#endif
}

/// A Collector that took the lease seconds ago is never ended, however silent
/// it is.
///
/// An instance that new has only just taken the lease and written serve.pid
/// (after its migrations, once its pipe exists); silence that early is a
/// healthy process still settling in, and ending it would only cost a restart.
void CollectorLeaseTests::aFreshServeLeaseHolderIsNeverEnded()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    // Written now, so it is as fresh as a serve.pid ever gets.
    QVERIFY(writeServePid(data.path(), 424242));
    QVERIFY(mr::CollectorProcess::serveLeasePidIsFresh());
    QVERIFY(mr::CollectorProcess::serveLeasePidAgeMs()
            < mr::CollectorProcess::servePidProtectionMs());

    mr::CollectorProcess collector(
        QDir(directory.path()).absoluteFilePath(QStringLiteral("nothing.exe")), nullptr);
    collector.setStopEventNameForTest(isolatedStopEventName());
    collector.setTakeoverTimingsForTest(120, 60);
    QList<ToolCall> calls;
    recordToolCalls(collector, calls);
    QSignalSpy takeovers(&collector, &mr::CollectorProcess::leaseTakeover);

    // The owner's failed-connect counter has tripped. It still may not kill.
    collector.requestServeLeaseTakeover();
    QTest::qWait(400);
    QVERIFY2(calls.isEmpty(), "a fresh serve.pid must not even be listed, let alone killed");
    QCOMPARE(takeovers.count(), 1);
    // serve.pid is written after the migrations: the notice says nothing about the
    // database (review 2026-11-20 I5-1).
    QCOMPARE(takeovers.at(0).at(1).toString(), QString::fromUtf8("采集服务刚刚启动，请稍候。"));

    // Asked again and again while the migration runs: still nothing ended, and
    // not a toast per attempt either.
    for (int attempt = 0; attempt < 5; ++attempt)
        collector.requestServeLeaseTakeover();
    QTest::qWait(300);
    QVERIFY(calls.isEmpty());
    QCOMPARE(takeovers.count(), 1);
}

/// The stop event alone is usually enough, and when it is, nothing is ended.
///
/// The holder is asked through its own graceful-stop event first and then given
/// a grace to act on it. A holder that leaves within that window is picked up by
/// serve.pid disappearing, and our own child takes the freed lease - with no
/// tasklist, no taskkill and nothing for the user to read.
void CollectorLeaseTests::aHolderThatLeavesOnItsOwnIsNeverEnded()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub = longLivedProgram(directory.path());
    if (stub.isEmpty())
        QSKIP("No long-lived stub program available on this machine.");

    QVERIFY(writeServePid(data.path(), 424242));
    QVERIFY(ageServePid(data.path(), 60000));
    QVERIFY(!mr::CollectorProcess::serveLeasePidIsFresh());

    mr::CollectorProcess collector(stub, nullptr);
    collector.setStopEventNameForTest(isolatedStopEventName());
    // A long grace: the point is that the holder leaves inside it.
    collector.setTakeoverTimingsForTest(4000, 60);
    QList<ToolCall> calls;
    recordToolCalls(collector, calls);
    QSignalSpy takeovers(&collector, &mr::CollectorProcess::leaseTakeover);

    collector.requestServeLeaseTakeover();
    QTest::qWait(500);
    // Still inside the grace: asked, not ended, and our child not started yet.
    QVERIFY(calls.isEmpty());
    QVERIFY(!collector.isRunning());

    // The holder acts on the stop event and removes its serve.pid on the way out.
    QVERIFY(QFile::remove(QDir(data.path()).absoluteFilePath(servePidName())));

    QTRY_VERIFY_WITH_TIMEOUT(collector.isRunning(), 5000);
    QVERIFY2(calls.isEmpty(), "the holder left on its own; nothing may have been run at it");
    QCOMPARE(takeovers.count(), 0);

    collector.stop();
}

/// Forcing is the last step of the sequence, never the first.
///
/// Order: list the pid, ask taskkill without /F, wait the grace, list again, and
/// only then /F - never straight to /F on our child's exit code 6.
void CollectorLeaseTests::aWedgedHolderIsForcedOnlyAsALastResort()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub = longLivedProgram(directory.path());
    if (stub.isEmpty())
        QSKIP("No long-lived stub program available on this machine.");

    QVERIFY(writeServePid(data.path(), 424242));
    QVERIFY(ageServePid(data.path(), 60000));

    mr::CollectorProcess collector(stub, nullptr);
    collector.setStopEventNameForTest(isolatedStopEventName());
    collector.setTakeoverTimingsForTest(120, 80);
    QList<ToolCall> calls;
    // A holder that ignores WM_CLOSE - which is what a console Collector with no
    // message loop is - and only goes when it is forced.
    bool holderAlive = true;
    collector.setToolRunnerForTest(
        [&calls, &holderAlive](const QString &tool, const QStringList &arguments) {
            calls.append(ToolCall{.tool=tool, .arguments=arguments});
            if (tool == QStringLiteral("tasklist.exe")) {
                return mr::CollectorProcess::ToolResult{
                    .exitCode=0,
                    .output=holderAlive ? QStringLiteral("\"MentorRecorder.Collector.exe\",\"424242\","
                                                 "\"Console\",\"1\",\"31,204 K\"\r\n")
                                : QString::fromUtf8("信息: 没有运行的任务匹配指定标准。")};
            }
            if (arguments.contains(QStringLiteral("/F")))
                holderAlive = false;
            return mr::CollectorProcess::ToolResult{.exitCode=0, .output=QString()};
        });
    QSignalSpy takeovers(&collector, &mr::CollectorProcess::leaseTakeover);

    collector.requestServeLeaseTakeover();
    QTRY_VERIFY_WITH_TIMEOUT(takeovers.count() >= 1, 8000);

    QCOMPARE(calls.size(), 4);
    QCOMPARE(calls.at(0).tool, QStringLiteral("tasklist.exe"));
    QCOMPARE(calls.at(1).tool, QStringLiteral("taskkill.exe"));
    QVERIFY2(!calls.at(1).forced(), "the first taskkill must be the polite one");
    QCOMPARE(calls.at(2).tool, QStringLiteral("tasklist.exe"));
    QCOMPARE(calls.at(3).tool, QStringLiteral("taskkill.exe"));
    QVERIFY2(calls.at(3).forced(), "/F is only reached after the polite kill was ignored");

    QVERIFY(takeovers.at(0).at(0).toBool());
    QVERIFY(takeovers.at(0).at(1).toString().contains(QString::fromUtf8("已结束它")));
    // One message per takeover, not one per step.
    QTest::qWait(300);
    QCOMPARE(takeovers.count(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(collector.isRunning(), 5000);

    collector.stop();
}

void CollectorLeaseTests::aChangedLeaseStopsTheTakeover_data()
{
    QTest::addColumn<int>("changeAtCall");
    QTest::addColumn<bool>("samePid");
    for (const int call : {1, 2, 3}) {
        const QByteArray phase = QByteArray::number(call);
        QTest::newRow(("new-pid-at-" + phase).constData()) << call << false;
        QTest::newRow(("same-pid-new-lease-at-" + phase).constData()) << call << true;
    }
}

/// Every tool is injected: even the broken implementation cannot end a real process.
/// A lease can change after tasklist started, during its callback, or in the
/// polite-kill grace. A rewritten lease for the same PID is a new holder too.
void CollectorLeaseTests::aChangedLeaseStopsTheTakeover()
{
    QFETCH(int, changeAtCall);
    QFETCH(bool, samePid);
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));
    QVERIFY(writeServePid(data.path(), 424242));
    QVERIFY(ageServePid(data.path(), 60000));

    mr::CollectorProcess collector(data.filePath(QStringLiteral("absent.exe")), nullptr);
    collector.setStopEventNameForTest(isolatedStopEventName());
    collector.setTakeoverTimingsForTest(0, 0);
    QList<ToolCall> calls;
    bool changed = false;
    collector.setToolRunnerForTest([&](const QString &tool, const QStringList &arguments) {
        calls.append({.tool=tool, .arguments=arguments});
        if (calls.size() == changeAtCall) {
            changed = writeServePid(data.path(), samePid ? 424242 : 434343);
        }
        return mr::CollectorProcess::ToolResult{
            .exitCode=0, .output=tool == QStringLiteral("tasklist.exe")
                ? QStringLiteral("\"MentorRecorder.Collector.exe\",\"424242\",\"Console\",\"1\",\"31 K\"\r\n")
                : QString()};
    });
    collector.requestServeLeaseTakeover();
    QTRY_VERIFY_WITH_TIMEOUT(changed, 2000);
    QTest::qWait(80);
    int kills = 0;
    for (const ToolCall &call : std::as_const(calls)) {
        QVERIFY2(!call.forced(), "a replacement lease must never receive a forced kill");
        if (call.tool == QStringLiteral("taskkill.exe"))
            ++kills;
    }
    QCOMPARE(kills, changeAtCall == 1 ? 0 : 1);
}

void CollectorLeaseTests::anAbortedTakeoverCannotContinueInsideANewAttempt()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));
    QVERIFY(writeServePid(data.path(), 424242));
    QVERIFY(ageServePid(data.path(), 60000));
    mr::CollectorProcess collector(data.filePath(QStringLiteral("absent.exe")), nullptr);
    collector.setStopEventNameForTest(isolatedStopEventName());
    collector.setTakeoverTimingsForTest(0, 0);
    QList<ToolCall> calls;
    collector.setToolRunnerForTest([&](const QString &tool, const QStringList &arguments) {
        calls.append({.tool=tool, .arguments=arguments});
        if (calls.size() == 1) {
            collector.noteBackendConnected(true);
            collector.noteBackendConnected(false);
            collector.setTakeoverTimingsForTest(1000, 0);
            collector.requestServeLeaseTakeover();
        }
        return mr::CollectorProcess::ToolResult{
            .exitCode=0, .output=QStringLiteral("\"MentorRecorder.Collector.exe\",\"424242\",\"Console\",\"1\",\"31 K\"\r\n")};
    });
    collector.requestServeLeaseTakeover();
    QTest::qWait(80);
    QCOMPARE(calls.size(), 1);
    collector.noteBackendConnected(true);
}

void CollectorLeaseTests::anAbortedPoliteKillTimerCannotContinueInsideANewAttempt()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));
    QVERIFY(writeServePid(data.path(), 424242));
    QVERIFY(ageServePid(data.path(), 60000));
    mr::CollectorProcess collector(data.filePath(QStringLiteral("absent.exe")), nullptr);
    collector.setStopEventNameForTest(isolatedStopEventName());
    collector.setTakeoverTimingsForTest(0, 80);
    QList<ToolCall> calls;
    collector.setToolRunnerForTest([&](const QString &tool, const QStringList &arguments) {
        calls.append({.tool=tool, .arguments=arguments});
        if (calls.size() == 2) {
            QTimer::singleShot(20, &collector, [&] {
                collector.noteBackendConnected(true);
                collector.noteBackendConnected(false);
                collector.setTakeoverTimingsForTest(1000, 80);
                collector.requestServeLeaseTakeover();
            });
        }
        return mr::CollectorProcess::ToolResult{
            .exitCode=0, .output=QStringLiteral("\"MentorRecorder.Collector.exe\",\"424242\",\"Console\",\"1\",\"31 K\"\r\n")};
    });
    collector.requestServeLeaseTakeover();
    QTRY_COMPARE_WITH_TIMEOUT(calls.size(), 2, 1000);
    QTest::qWait(150);
    QCOMPARE(calls.size(), 2);
    collector.noteBackendConnected(true);
}

/// A taskkill that was refused is reported as a refusal.
///
/// An elevated Collector answers taskkill with exit code 1 and a localised
/// sentence. The user has to be told to end it themselves, never shown a
/// success message.
void CollectorLeaseTests::aHolderThatRefusesToBeEndedIsReportedRatherThanClaimedEnded()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QVERIFY(writeServePid(data.path(), 424242));
    QVERIFY(ageServePid(data.path(), 60000));

    mr::CollectorProcess collector(
        QDir(directory.path()).absoluteFilePath(QStringLiteral("nothing.exe")), nullptr);
    collector.setStopEventNameForTest(isolatedStopEventName());
    collector.setTakeoverTimingsForTest(120, 80);
    collector.setToolRunnerForTest([](const QString &tool, const QStringList &) {
        if (tool == QStringLiteral("tasklist.exe")) {
            return mr::CollectorProcess::ToolResult{
                .exitCode=0, .output=QStringLiteral("\"MentorRecorder.Collector.exe\",\"424242\","
                                  "\"Console\",\"1\",\"31,204 K\"\r\n")};
        }
        // What a Chinese Windows prints when it refuses. No ASCII "ERROR".
        return mr::CollectorProcess::ToolResult{
            .exitCode=1,
            .output=QString::fromUtf8("错误: 无法终止 PID 为 424242 的进程。原因: 拒绝访问。")};
    });
    QSignalSpy takeovers(&collector, &mr::CollectorProcess::leaseTakeover);

    collector.requestServeLeaseTakeover();
    QTRY_VERIFY_WITH_TIMEOUT(takeovers.count() >= 1, 8000);

    QCOMPARE(takeovers.count(), 1);
    QCOMPARE(takeovers.at(0).at(0).toBool(), false);
    const QString message = takeovers.at(0).at(1).toString();
    QVERIFY(message.contains(QString::fromUtf8("无法结束它")));
    QVERIFY(!message.contains(QString::fromUtf8("已结束它")));
}

/// One takeover - list, ask, end, relaunch - is one of the kMaxTakeoverAttempts.
///
/// The child started after a takeover can lose the race for the freed lease, and the
/// ended holder never removed its serve.pid. The next round must then still find the
/// holder gone and start our own child, instead of having spent two attempts on the
/// first round and reporting 「占用者无响应」 with nobody there (review I5-4).
void CollectorLeaseTests::eachTakeoverCountsOnceAgainstTheCap()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));
    QVERIFY(writeServePid(data.path(), 424242));
    QVERIFY(ageServePid(data.path(), 60000));

    // No executable: every relaunch is a start() that changes nothing on the machine.
    mr::CollectorProcess collector(data.filePath(QStringLiteral("absent.exe")), nullptr);
    collector.setStopEventNameForTest(isolatedStopEventName());
    collector.setTakeoverTimingsForTest(0, 0);
    bool holderAlive = true;
    collector.setToolRunnerForTest([&holderAlive](const QString &tool, const QStringList &arguments) {
        if (tool == QStringLiteral("tasklist.exe")) {
            return mr::CollectorProcess::ToolResult{
                .exitCode=0,
                .output=holderAlive ? QStringLiteral("\"MentorRecorder.Collector.exe\",\"424242\","
                                                     "\"Console\",\"1\",\"31 K\"\r\n")
                                    : QString::fromUtf8("信息: 没有运行的任务匹配指定标准。")};
        }
        if (arguments.contains(QStringLiteral("/F")))
            holderAlive = false;
        return mr::CollectorProcess::ToolResult{.exitCode=0, .output=QString()};
    });
    QSignalSpy takeovers(&collector, &mr::CollectorProcess::leaseTakeover);

    // Round 1: the wedged holder is ended and our own child started.
    collector.requestServeLeaseTakeover();
    QTRY_COMPARE_WITH_TIMEOUT(takeovers.count(), 1, 4000);
    QVERIFY(takeovers.at(0).at(1).toString().contains(QString::fromUtf8("已结束它")));

    // Rounds 2 and 3: the stale serve.pid names nobody now, so each relaunches.
    for (int round = 2; round <= mr::CollectorProcess::kMaxTakeoverAttempts; ++round) {
        collector.requestServeLeaseTakeover();
        QTRY_COMPARE_WITH_TIMEOUT(takeovers.count(), round, 4000);
        QVERIFY(takeovers.last().at(0).toBool());
        QVERIFY2(takeovers.last().at(1).toString().contains(QString::fromUtf8("已重新启动采集服务")),
                 qPrintable(takeovers.last().at(1).toString()));
        QVERIFY2(!collector.statusText().contains(QString::fromUtf8("占用者无响应")),
                 qPrintable(collector.statusText()));
    }

    // The cap still bounds it: a fourth request before any connection does nothing.
    collector.requestServeLeaseTakeover();
    QTest::qWait(100);
    QCOMPARE(takeovers.count(), mr::CollectorProcess::kMaxTakeoverAttempts);
}

/// Exit code 6 says the lease holder did not answer a probe. It does not say
/// the holder is dead, and it must not, on its own, end anything.
///
/// What it does is ask: the holder's stop event is set and the holder is watched
/// for. Here serve.pid names this very test process - never a Collector - so the
/// lease reads as vacant and our own child simply takes it, silently and
/// bounded by the attempt cap.
void CollectorLeaseTests::anUnresponsiveHolderExitAsksBeforeItEndsAnything()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub = unresponsiveHolderProgram(directory.path());
    if (stub.isEmpty())
        QSKIP("No way to fake an exit code on this machine.");

    QVERIFY(writeServePid(data.path(), QCoreApplication::applicationPid()));

    mr::CollectorProcess collector(stub, nullptr);
    collector.setStopEventNameForTest(isolatedStopEventName());
    collector.setTakeoverTimingsForTest(200, 80);
    QList<ToolCall> calls;
    recordToolCalls(collector, calls);
    QSignalSpy takeovers(&collector, &mr::CollectorProcess::leaseTakeover);
    collector.start();

    // The child exits 6, the lease reads as vacant, our child is started again -
    // up to the cap, and then the supervisor settles rather than looping. Each
    // cycle is one launch of a batch file, so a few seconds runs it all out.
    QTest::qWait(3000);
    QCOMPARE(collector.stateToken(), QStringLiteral("reused"));
    QVERIFY2(calls.isEmpty(), "exit code 6 alone may not list or kill anything");
    QCOMPARE(takeovers.count(), 0);

    // With the cap spent, nothing is ever listed or ended however often it is
    // asked. The lease still reads vacant, so a request that finds no child
    // running starts one quietly: a holder that leaves after the cap was spent
    // must not leave this Desktop without a Collector (review 2026-12-02 I1-1).
    for (int attempt = 0; attempt < 10; ++attempt)
        collector.requestServeLeaseTakeover();
    QVERIFY(collector.isRunning());
    QTRY_COMPARE_WITH_TIMEOUT(collector.stateToken(), QStringLiteral("reused"), 5000);
    QVERIFY(calls.isEmpty());
    QCOMPARE(takeovers.count(), 0);

    collector.stop();
}

void CollectorLeaseTests::aQueuedGraceSignalsOnlyTheSameDisconnectedHolder_data()
{
    QTest::addColumn<QString>("change");
    QTest::newRow("same holder") << QString();
    QTest::newRow("connection recovered") << QStringLiteral("connected");
    QTest::newRow("recovered then disconnected during probe") << QStringLiteral("earlier");
    QTest::newRow("same pid, new lease") << QStringLiteral("replaced");
    QTest::newRow("just started") << QStringLiteral("fresh");
}

void CollectorLeaseTests::aQueuedGraceSignalsOnlyTheSameDisconnectedHolder()
{
#ifdef Q_OS_WIN
    QFETCH(QString, change);
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));
    QVERIFY(writeServePid(data.path(), 424242));
    if (change != QLatin1String("fresh"))
        QVERIFY(ageServePid(data.path(), 120000));
    const QString stub = unresponsiveHolderProgram(data.path());
    QVERIFY(!stub.isEmpty());
    mr::CollectorProcess collector(stub, nullptr);
    const QString name = isolatedStopEventName();
    collector.setStopEventNameForTest(name);
    HANDLE event = ::CreateEventW(nullptr, TRUE, FALSE, reinterpret_cast<const wchar_t *>(name.utf16()));
    QVERIFY(event);
    bool callbackRan = false;
    connect(&collector, &mr::CollectorProcess::stateChanged, this, [&] {
        if (collector.state() == mr::CollectorProcess::State::Running && change == QLatin1String("earlier")) {
            collector.noteBackendConnected(true);
            collector.noteBackendConnected(false);
        }
        if (collector.state() != mr::CollectorProcess::State::Reused || callbackRan)
            return;
        callbackRan = true;
        if (change == QLatin1String("connected"))
            collector.noteBackendConnected(true);
        else if (change == QLatin1String("replaced"))
            QVERIFY(ageServePid(data.path(), 60000));
    });
    collector.start();
    QTRY_VERIFY_WITH_TIMEOUT(callbackRan, 3000);
    QTest::qWait(100);
    const auto observed = ::WaitForSingleObject(event, 0);
    ::CloseHandle(event);
    QCOMPARE(observed, static_cast<DWORD>(change.isEmpty() ? WAIT_OBJECT_0 : WAIT_TIMEOUT));
    if (change == QLatin1String("connected") || change == QLatin1String("earlier"))
        QCOMPARE(collector.statusText(), mr::CollectorProcess::tr("检测到已有后台服务"));
#else
    QSKIP("Windows named stop event");
#endif
}

/// The ordinary "the first Desktop closed, so this one takes the lease" path
/// must survive the change: with no live holder to end, the takeover simply
/// starts our own child.
void CollectorLeaseTests::aVanishedHolderJustLetsOurOwnChildTakeTheLease()
{
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub = longLivedProgram(directory.path());
    if (stub.isEmpty())
        QSKIP("No long-lived stub program available on this machine.");

    // No serve.pid at all: nothing is holding the lease.
    mr::CollectorProcess collector(stub, nullptr);
    QSignalSpy takeovers(&collector, &mr::CollectorProcess::leaseTakeover);
    collector.noteBackendConnected(true);
    collector.noteBackendConnected(false);
    collector.requestServeLeaseTakeover();

    QCOMPARE(takeovers.count(), 1);
    QVERIFY(takeovers.at(0).at(0).toBool());
    QVERIFY(takeovers.at(0).at(1).toString().contains(QString::fromUtf8("重新启动")));
    // Our own child was launched rather than the takeover merely complaining.
    QVERIFY2(collector.stateToken() == QStringLiteral("starting")
                 || collector.stateToken() == QStringLiteral("running"),
             qPrintable(collector.stateToken()));
    QTRY_VERIFY_WITH_TIMEOUT(collector.isRunning(), 10000);

    collector.stop();
}

/// Quitting while our own Collector is still opening the database - before it
/// writes serve.pid - asks it to stop like any other time, instead of killing
/// it in the middle of a migration (review OH-9).
void CollectorLeaseTests::stopAsksAChildThatHasNotRecordedItsLeaseYet()
{
#ifndef Q_OS_WIN
    QSKIP("The stop event is a Win32 object.");
#else
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub = longLivedProgram(directory.path());
    QVERIFY(!stub.isEmpty());

    const QString name = isolatedStopEventName();
    HANDLE event = ::CreateEventW(nullptr, TRUE, FALSE,
                                  reinterpret_cast<const wchar_t *>(name.utf16()));
    QVERIFY(event != nullptr);
    ::ResetEvent(event);

    mr::CollectorProcess collector(stub, nullptr);
    collector.setStopEventNameForTest(name);
    collector.setGracefulStopMsForTest(300);
    collector.start();
    QTRY_VERIFY_WITH_TIMEOUT(collector.isRunning(), 10000);
    // No serve.pid anywhere: the child has not got as far as writing one.
    QCOMPARE(mr::CollectorProcess::readServeLeasePid(), static_cast<qint64>(0));

    collector.stop();
    const DWORD signalled = ::WaitForSingleObject(event, 0);
    ::CloseHandle(event);
    QCOMPARE(signalled, static_cast<DWORD>(WAIT_OBJECT_0));
    QVERIFY(!collector.isRunning());
#endif
}

/// The stop event is per user. While serve.pid names another Collector, ours is
/// only checking that one before it exits on the lease, and the event belongs
/// to the other one: setting it would stop the instance that is recording.
void CollectorLeaseTests::stopNeverAsksTheCollectorOfAnotherHolder()
{
#ifndef Q_OS_WIN
    QSKIP("The stop event is a Win32 object.");
#else
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));
    QVERIFY(writeServePid(data.path(), 424242));
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString stub = longLivedProgram(directory.path());
    QVERIFY(!stub.isEmpty());

    const QString name = isolatedStopEventName();
    HANDLE event = ::CreateEventW(nullptr, TRUE, FALSE,
                                  reinterpret_cast<const wchar_t *>(name.utf16()));
    QVERIFY(event != nullptr);
    ::ResetEvent(event);

    mr::CollectorProcess collector(stub, nullptr);
    collector.setStopEventNameForTest(name);
    collector.setGracefulStopMsForTest(300);
    collector.start();
    QTRY_VERIFY_WITH_TIMEOUT(collector.isRunning(), 10000);
    collector.stop();

    const DWORD signalled = ::WaitForSingleObject(event, 0);
    ::CloseHandle(event);
    QCOMPARE(signalled, static_cast<DWORD>(WAIT_TIMEOUT));
    QVERIFY(!collector.isRunning());
#endif
}

/// The Collector's own shutdown may legitimately take this long: the pipe
/// drain and the calibration evidence flush wait up to five seconds each, and
/// its watchdog cuts everything at ten. A shorter budget kills it mid-flush.
void CollectorLeaseTests::theGracefulStopWaitCoversTheCollectorsOwnShutdown()
{
    QVERIFY(mr::CollectorProcess::gracefulStopMs() >= 10000);
}

MR_DESKTOP_TEST_SUITE(CollectorLease)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    CollectorLeaseTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "CollectorLeaseTests.moc"
