// AppController's 每日自动备份: taken on the first connection rather than at start-up, again on the
// next day however long the program stays open, and a while after a duty ends rather than during it.
// The schedule on its own is DailyBackupSchedulerTests.cpp; the other AppController suites here are
// AppController*.

#include "DesktopTestRunner.h"
#include "LiveEventFixture.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"

#include <QDate>
#include <QFile>
#include <QGuiApplication>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTest>

namespace {
class AppControllerDailyBackupTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void appController_runsTheDailyBackupOnTheFirstConnection();
    void appController_runsTheDailyBackupAgainOnTheNextDay();
    void appController_leavesTheDailyBackupAWhileAfterADutyEnds();
};
} // namespace

/// A backup needs a Collector, and at start-up there is not one yet: the child
/// has only just been launched. Sending it there fails instantly, burns the one
/// attempt this session gets and puts 「备份失败：Collector 未连接。」 on screen at
/// every launch, while the backup itself never happens.
void AppControllerDailyBackupTests::appController_runsTheDailyBackupOnTheFirstConnection()
{
    QFile::remove(mr::AppSettings::filePath());
    mr::AppSettings settings;
    settings.setAutoBackup(true);
    settings.setLastAutoBackupDate(QString());

    EventOnlyBackend backend;
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
    backend.setConnected(false);
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    // A day of its own: a run across midnight would otherwise see two (review R5 L8).
    controller.setTodayForTest([] { return QDate(2026, 10, 3); });
    QTest::qWait(80);
    backend.resetCounts();

    controller.runDailyBackupIfDue();
    QTest::qWait(80);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 0);
    QVERIFY2(!controller.toastMessage().contains(QString::fromUtf8("备份失败")),
             qPrintable(controller.toastMessage()));

    backend.setConnected(true);
    QTRY_COMPARE_WITH_TIMEOUT(backend.countOf(QStringLiteral("BackupDatabase")), 1, 3000);

    // Still only once that day, however often the pipe comes and goes.
    backend.setConnected(false);
    backend.setConnected(true);
    QTest::qWait(150);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 1);
    QFile::remove(mr::AppSettings::filePath());
}

/// 每日自动备份 is daily, also for a Desktop that lives in the tray for a week:
/// the day is checked again on every connection and periodically while the
/// program runs, not once per process (review OH-5).
void AppControllerDailyBackupTests::appController_runsTheDailyBackupAgainOnTheNextDay()
{
    QFile::remove(mr::AppSettings::filePath());
    mr::AppSettings settings;
    settings.setAutoBackup(true);
    settings.setLastAutoBackupDate(QString());

    EventOnlyBackend backend;
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    QDate today(2026, 10, 3);
    controller.setTodayForTest([&today] { return today; });
    QTest::qWait(80);
    backend.resetCounts();

    controller.runDailyBackupIfDue();
    QTRY_COMPARE_WITH_TIMEOUT(backend.countOf(QStringLiteral("BackupDatabase")), 1, 3000);
    QTRY_COMPARE(settings.lastAutoBackupDate(), QStringLiteral("2026-10-03"));

    // The same day: nothing more.
    backend.setConnected(false);
    backend.setConnected(true);
    QTest::qWait(150);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 1);

    // Past midnight, the next connection takes that day's backup.
    today = today.addDays(1);
    backend.setConnected(false);
    backend.setConnected(true);
    QTRY_COMPARE_WITH_TIMEOUT(backend.countOf(QStringLiteral("BackupDatabase")), 2, 3000);
    QTRY_COMPARE(settings.lastAutoBackupDate(), QStringLiteral("2026-10-04"));

    // And with the pipe up the whole time, the periodic check does - though
    // not in the middle of a duty, where copying the database competes with
    // recording it; it waits for the run to end, and a while longer
    // (appController_leavesTheDailyBackupAWhileAfterADutyEnds).
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("ENTERED_DUTY")}};
    controller.refreshStatus();
    QTRY_COMPARE(controller.currentRunState(), QStringLiteral("ENTERED_DUTY"));
    controller.setDailyBackupCheckMsForTest(50);
    controller.setBackupAfterDutyMsForTest(100);
    today = today.addDays(1);
    QTest::qWait(300);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 2);
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
    controller.refreshStatus();
    QTRY_COMPARE_WITH_TIMEOUT(backend.countOf(QStringLiteral("BackupDatabase")), 3, 3000);
    QTest::qWait(200);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 3);

    // A connection made in the middle of a duty waits as well: until the
    // current run has been read back, it is not known to be over.
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("ENTERED_DUTY")}};
    today = today.addDays(1);
    backend.setConnected(false);
    backend.setConnected(true);
    QTest::qWait(300);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 3);
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
    controller.refreshStatus();
    QTRY_COMPARE_WITH_TIMEOUT(backend.countOf(QStringLiteral("BackupDatabase")), 4, 3000);
    QFile::remove(mr::AppSettings::filePath());
}

/// The Collector answers BackupDatabase on the connection's read loop, so every
/// request sent behind it waits for the whole copy. A backup held back for a
/// duty started the moment that duty ended - just when 本次导随结果, the 心得
/// prompt and the announcement go out on the same connection, under an 8 s
/// deadline (review V4-3). It starts a while after the duty instead.
void AppControllerDailyBackupTests::appController_leavesTheDailyBackupAWhileAfterADutyEnds()
{
    QFile::remove(mr::AppSettings::filePath());
    mr::AppSettings settings;
    settings.setAutoBackup(true);
    settings.setLastAutoBackupDate(QString());

    EventOnlyBackend backend;
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("ENTERED_DUTY")}};
    mr::AppController controller(&backend, &settings, nullptr, nullptr, kSilentSpeech);
    // "A while" is a minute here, far beyond any wait below, so no assertion races the
    // clock (review 2026-12-16 M23). Its end is brought forward by hand: shortening the
    // interval restarts a running wait and leaves a stopped one stopped.
    constexpr int kWhile = 60 * 1000;
    const auto endTheWhile = [&controller] { controller.setBackupAfterDutyMsForTest(1); };
    controller.setBackupAfterDutyMsForTest(kWhile);
    // A day of its own: a run across midnight would otherwise see two (review R5 L1/L8).
    controller.setTodayForTest([] { return QDate(2026, 10, 3); });
    QTRY_COMPARE(controller.currentRunState(), QStringLiteral("ENTERED_DUTY"));
    backend.resetCounts();

    // Due, but in the middle of a duty: held back.
    controller.runDailyBackupIfDue();
    QTest::qWait(100);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 0);

    // The duty ends. Not now...
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
    controller.refreshStatus();
    QTRY_COMPARE(controller.currentRunState(), QStringLiteral("IDLE"));
    QTest::qWait(200);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 0);

    // ...and not while the next duty runs, which holds it back once more, even
    // when the wait it started has ended.
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("MENTOR_MATCHED")}};
    controller.refreshStatus();
    QTRY_COMPARE(controller.currentRunState(), QStringLiteral("MENTOR_MATCHED"));
    endTheWhile();
    QTest::qWait(100);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 0);
    controller.setBackupAfterDutyMsForTest(kWhile);

    // The wait starts again from the end of the last duty, and it runs only when
    // that wait is over.
    backend.currentRun = QJsonObject{{QStringLiteral("state"), QStringLiteral("IDLE")}};
    controller.refreshStatus();
    QTRY_COMPARE(controller.currentRunState(), QStringLiteral("IDLE"));
    QTest::qWait(200);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 0);
    endTheWhile();
    QTRY_COMPARE_WITH_TIMEOUT(backend.countOf(QStringLiteral("BackupDatabase")), 1, 3000);
    QTest::qWait(200);
    QCOMPARE(backend.countOf(QStringLiteral("BackupDatabase")), 1);
    QFile::remove(mr::AppSettings::filePath());
}

MR_DESKTOP_TEST_SUITE(AppControllerDailyBackup)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    // Keep the developer's real desktop.ini untouched.
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    AppControllerDailyBackupTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "AppControllerDailyBackupTests.moc"
