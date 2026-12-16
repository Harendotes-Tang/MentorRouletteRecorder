// Takeover of an unresponsive serve-lease holder: the grace, listing it, asking it to
// leave, forcing it only as a last resort, and what the user is told. Every system tool
// is answered by a function, so nothing on the machine running the tests is ever ended.

#include "DesktopTestRunner.h"
#include "CollectorProcess.h"
#include "CollectorStubTestSupport.h"
#include "ScopedEnvironmentVariable.h"
#include "TestCollectorGuard.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <utility>

namespace {

using mrtest::ageServePid;
using mrtest::isolatedStopEventName;
using mrtest::longLivedProgram;
using mrtest::servePidName;
using mrtest::unresponsiveHolderProgram;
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

class CollectorTakeoverTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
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
    void aVanishedHolderJustLetsOurOwnChildTakeTheLease();
    void aTaskListThatDoesNotAnswerIsNoEvidence_data();
    void aTaskListThatDoesNotAnswerIsNoEvidence();
    void aTaskListThatAnswersWhenAskedAgainCarriesOn();
};
} // namespace

/// A Collector that took the lease seconds ago is never ended, however silent
/// it is.
///
/// An instance that new has only just taken the lease and written serve.pid
/// (after its migrations, once its pipe exists); silence that early is a
/// healthy process still settling in, and ending it would only cost a restart.
void CollectorTakeoverTests::aFreshServeLeaseHolderIsNeverEnded()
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
void CollectorTakeoverTests::aHolderThatLeavesOnItsOwnIsNeverEnded()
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
void CollectorTakeoverTests::aWedgedHolderIsForcedOnlyAsALastResort()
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

void CollectorTakeoverTests::aChangedLeaseStopsTheTakeover_data()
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
void CollectorTakeoverTests::aChangedLeaseStopsTheTakeover()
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

void CollectorTakeoverTests::anAbortedTakeoverCannotContinueInsideANewAttempt()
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
    // The first call is waited for; the pause after it is for the call that must not come
    // (review R5 L6).
    QTRY_COMPARE(calls.size(), 1);
    QTest::qWait(80);
    QCOMPARE(calls.size(), 1);
    collector.noteBackendConnected(true);
}

void CollectorTakeoverTests::anAbortedPoliteKillTimerCannotContinueInsideANewAttempt()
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
void CollectorTakeoverTests::aHolderThatRefusesToBeEndedIsReportedRatherThanClaimedEnded()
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
void CollectorTakeoverTests::eachTakeoverCountsOnceAgainstTheCap()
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
void CollectorTakeoverTests::anUnresponsiveHolderExitAsksBeforeItEndsAnything()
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

/// The ordinary "the first Desktop closed, so this one takes the lease" path
/// must survive the change: with no live holder to end, the takeover simply
/// starts our own child.
void CollectorTakeoverTests::aVanishedHolderJustLetsOurOwnChildTakeTheLease()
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

void CollectorTakeoverTests::aTaskListThatDoesNotAnswerIsNoEvidence_data()
{
    QTest::addColumn<bool>("afterPoliteKill");
    QTest::addColumn<int>("exitCode");
    QTest::newRow("list-timed-out") << false << -1;
    QTest::newRow("list-failed") << false << 1;
    QTest::newRow("relist-timed-out") << true << -1;
}

/// A tasklist that failed or ran past its deadline (a busy machine, a virus scan)
/// printed nothing, and nothing is not "the holder is no Collector" or "it left".
/// It is asked once more; still no answer gives the attempt up: nothing ended and
/// no child started. Before the holder was asked to leave, the attempt is given back
/// and nothing is said; after, it stays counted and the player is told it is unknown
/// whether the holder left.
void CollectorTakeoverTests::aTaskListThatDoesNotAnswerIsNoEvidence()
{
    QFETCH(bool, afterPoliteKill);
    QFETCH(int, exitCode);
    QTemporaryDir data;
    QVERIFY(data.isValid());
    const mrtest::ScopedEnvironmentVariable dataEnvironment("MR_DATA_DIR", QFile::encodeName(data.path()));
    QVERIFY(writeServePid(data.path(), 424242));
    QVERIFY(ageServePid(data.path(), 60000));

    mr::CollectorProcess collector(data.filePath(QStringLiteral("absent.exe")), nullptr);
    collector.setStopEventNameForTest(isolatedStopEventName());
    collector.setTakeoverTimingsForTest(0, 0);
    QList<ToolCall> calls;
    // The answers tasklist gives, in order; once they run out it reports the pid gone.
    QList<mr::CollectorProcess::ToolResult> lists;
    collector.setToolRunnerForTest([&](const QString &tool, const QStringList &arguments) {
        calls.append({.tool=tool, .arguments=arguments});
        if (tool == QStringLiteral("tasklist.exe") && !lists.isEmpty())
            return lists.takeFirst();
        return mr::CollectorProcess::ToolResult{
            .exitCode=0, .output=tool == QStringLiteral("tasklist.exe")
                ? QString::fromUtf8("信息: 没有运行的任务匹配指定标准。") : QString()};
    });
    QSignalSpy takeovers(&collector, &mr::CollectorProcess::leaseTakeover);
    const mr::CollectorProcess::ToolResult holder{
        .exitCode=0, .output=QStringLiteral("\"MentorRecorder.Collector.exe\",\"424242\",\"Console\",\"1\",\"31 K\"\r\n")};
    const mr::CollectorProcess::ToolResult silent{.exitCode=exitCode, .output=QString()};

    for (int round = 1; round <= mr::CollectorProcess::kMaxTakeoverAttempts; ++round) {
        calls.clear();
        using Answers = QList<mr::CollectorProcess::ToolResult>;
        lists = afterPoliteKill ? Answers{holder, silent, silent} : Answers{silent, silent};
        collector.requestServeLeaseTakeover();
        const qsizetype expected = afterPoliteKill ? 4 : 2;
        QTRY_COMPARE_WITH_TIMEOUT(calls.size(), expected, 3000);
        QTest::qWait(400);
        QCOMPARE(calls.size(), expected);
        QCOMPARE(calls.constLast().tool, QStringLiteral("tasklist.exe"));
        for (const ToolCall &call : std::as_const(calls))
            QVERIFY2(!call.forced(), "an unanswered list never leads to a forced kill");
        // Before anything was asked of the holder nothing is said. Once it was asked to
        // leave, the player hears that whether it did is not known, never that it left.
        QCOMPARE(takeovers.count(), afterPoliteKill ? round : 0);
        if (afterPoliteKill) {
            QVERIFY(!takeovers.last().at(0).toBool());
            QVERIFY(takeovers.last().at(1).toString().contains(QString::fromUtf8("无法确认")));
            QVERIFY(!takeovers.last().at(1).toString().contains(QString::fromUtf8("重新启动采集服务")));
        }
    }

    calls.clear();
    collector.requestServeLeaseTakeover();
    if (afterPoliteKill) {
        // A holder asked to leave counts against the cap: no fourth round is started.
        QTest::qWait(400);
        QVERIFY(calls.isEmpty());
        QCOMPARE(takeovers.count(), mr::CollectorProcess::kMaxTakeoverAttempts);
        return;
    }
    // None of those rounds was spent: once tasklist answers, the holder is found gone.
    QTRY_COMPARE_WITH_TIMEOUT(takeovers.count(), 1, 3000);
    QVERIFY(takeovers.at(0).at(1).toString().contains(QString::fromUtf8("已重新启动采集服务")));
}

/// One slow answer is asked again, and the sequence carries on from the answer.
void CollectorTakeoverTests::aTaskListThatAnswersWhenAskedAgainCarriesOn()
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
    int lists = 0;
    collector.setToolRunnerForTest([&](const QString &tool, const QStringList &arguments) {
        calls.append({.tool=tool, .arguments=arguments});
        if (tool != QStringLiteral("tasklist.exe"))
            return mr::CollectorProcess::ToolResult{.exitCode=0, .output=QString()};
        ++lists;
        if (lists == 1)
            return mr::CollectorProcess::ToolResult{.exitCode=-1, .output=QString()};
        return mr::CollectorProcess::ToolResult{
            .exitCode=0, .output=lists == 2
                ? QStringLiteral("\"MentorRecorder.Collector.exe\",\"424242\",\"Console\",\"1\",\"31 K\"\r\n")
                : QString::fromUtf8("信息: 没有运行的任务匹配指定标准。")};
    });
    QSignalSpy takeovers(&collector, &mr::CollectorProcess::leaseTakeover);

    collector.requestServeLeaseTakeover();
    QTRY_COMPARE_WITH_TIMEOUT(takeovers.count(), 1, 3000);
    QCOMPARE(calls.size(), 4);
    QCOMPARE(calls.at(0).tool, QStringLiteral("tasklist.exe"));
    QCOMPARE(calls.at(1).tool, QStringLiteral("tasklist.exe"));
    QCOMPARE(calls.at(2).tool, QStringLiteral("taskkill.exe"));
    QVERIFY(!calls.at(2).forced());
    QCOMPARE(calls.at(3).tool, QStringLiteral("tasklist.exe"));
    QVERIFY(takeovers.at(0).at(1).toString().contains(QString::fromUtf8("已请求它退出")));
}

MR_DESKTOP_TEST_SUITE(CollectorTakeover)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    CollectorTakeoverTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "CollectorTakeoverTests.moc"
