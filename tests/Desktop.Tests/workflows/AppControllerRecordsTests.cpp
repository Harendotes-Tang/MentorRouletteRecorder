// AppController and the records: the job, recent-duty and category choices of the record form, the
// recorded region read again until the records decide it, a character still awaiting its name, and
// the backup in progress. The capture page is AppControllerCaptureTests.cpp.

#include "DesktopTestRunner.h"
#include "DeferredBackend.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "JobCatalog.h"
#include "MockBackend.h"
#include "TtsService.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {
class AppControllerRecordsTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void appController_mentorJobChoicesExcludeLimitedJobsButKeepTheirNames();
    void appController_recentDutiesKeepEachRunsRegion();
    void appController_offersTheAllianceRaidCategory();
    void appController_forwardsTheBackupInProgress();
    void appController_retriesAFailedRecordedRegionRead();
    void recordedRegionFallsBackAfterAPreviousSuccess();
    void appController_aBoundCharacterAwaitingItsNameIsNoSecondCharacter();
    void dismissedNamingOffersBelongToTheirDatabase();
};
} // namespace

void AppControllerRecordsTests::appController_mentorJobChoicesExcludeLimitedJobsButKeepTheirNames()
{
    mr::MockBackend backend;
    mr::AppController controller(&backend, nullptr);
    QSet<int> choices;
    const QVariantList options = controller.battleJobOptions();
    for (const QVariant &value : options)
        choices.insert(value.toMap().value(QStringLiteral("job_id")).toInt());

    const QSet<int> mentorJobs = {19, 20, 21, 22, 23, 24, 25, 27, 28, 30, 31,
                                 32, 33, 34, 35, 37, 38, 39, 40, 41, 42};
    QCOMPARE(choices, mentorJobs);

    // Old/imported records still need the complete catalogue for display.
    const mr::JobCatalog catalogue;
    QCOMPARE(controller.battleJobOptions(), catalogue.battleJobs());
    QSet<int> catalogueChoices;
    const QVariantList catalogueJobs = catalogue.battleJobs();
    for (const QVariant &value : catalogueJobs)
        catalogueChoices.insert(value.toMap().value(QStringLiteral("job_id")).toInt());
    QCOMPARE(catalogueChoices, mentorJobs);
    QCOMPARE(catalogue.jobName(36), QString::fromUtf8("青魔法师"));
    QCOMPARE(catalogue.jobName(43), QString::fromUtf8("驯兽师"));
}

void AppControllerRecordsTests::appController_recentDutiesKeepEachRunsRegion()
{
    // 最近打过 looks each run up in its own region's catalogue: a duty only TC has
    // is offered to a TC record, a duty played on TC is not a CN chip, and one
    // region's runs never take another region's five places (review I1-4).
    const auto run = [](int contentId, const char *region) {
        return QJsonObject{{QStringLiteral("content_id"), contentId},
                           {QStringLiteral("region"), QString::fromLatin1(region)}};
    };
    QJsonArray runs{run(1029, "TC"), run(4, "TC")};
    for (int id : {4, 2, 3, 11, 15, 239})
        runs.append(run(id, "CN"));
    QStringList got;
    const QVariantList recent = mr::AppController::recentDutiesFromRuns(runs, 5);
    for (const QVariant &value : recent) {
        const QVariantMap row = value.toMap();
        got.append(row.value(QStringLiteral("region")).toString() + QLatin1Char(':')
                   + QString::number(row.value(QStringLiteral("content_id")).toLongLong()));
    }
    QCOMPARE(got, (QStringList{QStringLiteral("TC:1029"), QStringLiteral("TC:4"), QStringLiteral("CN:4"),
                               QStringLiteral("CN:2"), QStringLiteral("CN:3"), QStringLiteral("CN:11"),
                               QStringLiteral("CN:15")}));
}

void AppControllerRecordsTests::appController_offersTheAllianceRaidCategory()
{
    // The Collector files standard 24-player raids under 团队任务 and filters on it;
    // the type pickers offer it next to 大型任务 (review K3-2).
    DeferredBackend backend;
    mr::AppController controller(&backend, nullptr);
    const QVariantList options = controller.categoryOptions();
    const auto alliance = options.indexOf(QString::fromUtf8("团队任务"));
    QVERIFY(alliance > 0);
    QCOMPARE(alliance, options.indexOf(QString::fromUtf8("大型任务")) + 1);
}

void AppControllerRecordsTests::appController_forwardsTheBackupInProgress()
{
    // 设置 · 数据 binds App.backupRunning: a disabled 立即备份 with its turning ring
    // while one backup is on the wire (review K1-8, ExportController's flag).
    DeferredBackend backend;
    backend.setConnected(true);
    mr::AppController controller(&backend, nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(backend.count(QStringLiteral("GetStatus")) >= 1, 3000);
    QTest::qWait(50);
    backend.setAutoRespond(false);
    QSignalSpy changes(&controller, &mr::AppController::backupRunningChanged);
    QVERIFY(!controller.property("backupRunning").toBool());
    controller.backupDatabase();
    QVERIFY(controller.property("backupRunning").toBool());
    QCOMPARE(changes.count(), 1);
    backend.completeNext(QStringLiteral("BackupDatabase"),
                         QJsonObject{{QStringLiteral("backup_path"), QStringLiteral("D:/backups/mentor.db")}});
    QVERIFY(!controller.property("backupRunning").toBool());
    QCOMPARE(changes.count(), 2);
}

void AppControllerRecordsTests::appController_retriesAFailedRecordedRegionRead()
{
    // Review 2026-11-20 I1-1: one failed read of the four recorded-region probes left
    // the interface language's region in force for the session. The failed round shows
    // every region, and the read is tried again until the records decide.
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
    DeferredBackend backend;
    backend.answerRegionProbes = true;
    backend.recordedRuns.insert(QStringLiteral("TC"), 3);
    backend.failRegionOnce = QStringLiteral("GLOBAL");
    mr::AppController controller(&backend, &settings, nullptr, nullptr, mr::TtsService::EngineMode::Mock);
    backend.setConnected(true);
    QTRY_COMPARE(controller.recordRegion(), QString());
    QTRY_COMPARE_WITH_TIMEOUT(controller.recordRegion(), QStringLiteral("TC"), 10000);
    // The automatic default is never stored as a pick.
    QCOMPARE(settings.value(QStringLiteral("dashboard/record_region"), QStringLiteral("AUTO")),
             QStringLiteral("AUTO"));
}

void AppControllerRecordsTests::recordedRegionFallsBackAfterAPreviousSuccess()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
    DeferredBackend backend;
    backend.answerRegionProbes = true;
    backend.setAutoRespond(false);
    backend.recordedRuns.insert(QStringLiteral("TC"), 3);
    backend.setConnected(true);
    mr::AppController app(&backend, &settings, nullptr, nullptr, mr::TtsService::EngineMode::Mock);
    QVERIFY(backend.completeEvery(QStringLiteral("GetStatus"), {{"database_path", directory.filePath("a.db")}}) > 0);
    QCoreApplication::processEvents(); // The initial language default may already be TC.
    QTRY_COMPARE(app.recordRegion(), QStringLiteral("TC"));

    backend.recordedRuns = {{QStringLiteral("CN"), 1}};
    backend.failRegionOnce = QStringLiteral("GLOBAL");
    app.refreshAll();
    QTRY_COMPARE(app.recordRegion(), QString());
    app.refreshAll();
    QTRY_COMPARE(app.recordRegion(), QStringLiteral("CN"));

    // A replacement database invalidates the region read, even on the same connection.
    QVERIFY(backend.recordedRuns.remove(QStringLiteral("CN")));
    backend.recordedRuns.insert(QStringLiteral("TC"), 2);
    QVERIFY(backend.completeEvery(QStringLiteral("GetStatus"), {{"database_path", directory.filePath("b.db")}}) > 0);
    QCOMPARE(app.recordRegion(), QString());
    QTRY_COMPARE(app.recordRegion(), QStringLiteral("TC"));

    backend.setConnected(false);
    backend.failRegionOnce = QStringLiteral("GLOBAL");
    backend.setConnected(true);
    QCOMPARE(app.recordRegion(), QString());
    app.setRecordRegion(QStringLiteral("CN"));
    backend.setConnected(false);
    backend.setConnected(true);
    QCoreApplication::processEvents();
    QCOMPARE(app.recordRegion(), QStringLiteral("CN"));
}

void AppControllerRecordsTests::appController_aBoundCharacterAwaitingItsNameIsNoSecondCharacter()
{
    // Owner decision 2026-11-20 (audit K1-2): a character bound to the region's only
    // profile, whose naming offer is open or put off with 「以后再说」, does not turn on
    // the character column, filter and 改角色; a character bound to no profile does.
    DeferredBackend backend;
    backend.setAutoRespond(false);
    mr::AppController controller(&backend, nullptr);
    backend.setConnected(true);
    const auto identity = [](int id, const QString &state) {
        QJsonObject value{{QStringLiteral("identity_id"), id}, {QStringLiteral("region"), QStringLiteral("CN")},
                          {QStringLiteral("state"), state},
                          {QStringLiteral("first_seen_at_utc"), QStringLiteral("2026-11-01T00:00:00.000Z")},
                          {QStringLiteral("last_seen_at_utc"), QStringLiteral("2026-11-20T00:00:00.000Z")},
                          {QStringLiteral("run_count"), 0}};
        if (state == QLatin1String("BOUND"))
            value.insert(QStringLiteral("registration_profile_id"), 1);
        return value;
    };
    const QJsonArray profiles{QJsonObject{{QStringLiteral("profile_id"), 1}, {QStringLiteral("region"), QStringLiteral("CN")}}};
    QVERIFY(backend.completeEvery(QStringLiteral("GetDashboardStats"),
                                  QJsonObject{{QStringLiteral("profiles"), profiles},
                                              {QStringLiteral("identities"), QJsonArray{identity(5, QStringLiteral("BOUND"))}}}) >= 1);
    QCOMPARE(controller.pendingCharacterIdentities(QStringLiteral("CN")).size(), 1);
    QVERIFY(!controller.characterFeaturesVisible(QStringLiteral("CN")));
    QVERIFY(!controller.characterFeaturesVisible(QString()));
    controller.dismissCharacterRegistration(5);
    QVERIFY(controller.pendingCharacterIdentities(QStringLiteral("CN")).isEmpty());
    QVERIFY(!controller.characterFeaturesVisible(QStringLiteral("CN")));

    controller.refreshDashboard();
    QVERIFY(backend.completeEvery(QStringLiteral("GetDashboardStats"),
                                  QJsonObject{{QStringLiteral("profiles"), profiles},
                                              {QStringLiteral("identities"),
                                               QJsonArray{identity(5, QStringLiteral("BOUND")),
                                                          identity(6, QStringLiteral("PENDING"))}}}) >= 1);
    QVERIFY(controller.characterFeaturesVisible(QStringLiteral("CN")));
    QVERIFY(controller.characterFeaturesVisible(QString()));
}

void AppControllerRecordsTests::dismissedNamingOffersBelongToTheirDatabase()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
    settings.setValue(QStringLiteral("dashboard/dismissed_registrations"), QStringLiteral("5"));
    DeferredBackend backend;
    backend.setAutoRespond(false);
    backend.setConnected(true);
    mr::AppController app(&backend, &settings, nullptr, nullptr, mr::TtsService::EngineMode::Mock);
    const QString region = QStringLiteral("CN");
    const QJsonObject identity{{"identity_id", 5}, {"state", "BOUND"}, {"region", region},
                               {"registration_profile_id", 1}};
    const QJsonObject dashboard{{"identities", QJsonArray{identity}}};
    const auto identify = [&](const QString &name) {
        QVERIFY(backend.completeEvery(QStringLiteral("GetStatus"),
            {{"database_path", directory.filePath(name)}}) > 0);
        QVERIFY(app.recovery()->identityVerified());
    };
    QVERIFY(backend.completeEvery(QStringLiteral("GetDashboardStats"), dashboard) > 0);
    identify(QStringLiteral("a.db"));
    QCOMPARE(app.pendingCharacterIdentities(region).size(), 1);
    app.dismissCharacterRegistration(5);
    QVERIFY(app.pendingCharacterIdentities(region).isEmpty());
    backend.setConnected(false);
    backend.setConnected(true);
    QVERIFY(backend.completeEvery(QStringLiteral("GetDashboardStats"), dashboard) > 0);
    QSignalSpy changed(&app, &mr::AppController::characterIdentitiesChanged);
    identify(QStringLiteral("b.db"));
    QVERIFY(!changed.isEmpty());
    QCOMPARE(app.pendingCharacterIdentities(region).size(), 1);
    app.bindCharacterIdentity(5, 1, QStringLiteral("B"));
    QVERIFY(app.characterProfileSaving());
    QVERIFY(app.runMovesSettling());
    backend.setConnected(false);
    backend.setConnected(true);
    // Status first: a pending offer from B cannot be dismissed on C, even
    // when C later reports a character with the same numeric identity.
    identify(QStringLiteral("c.db"));
    QVERIFY(app.pendingCharacterIdentities(region).isEmpty());
    QCOMPARE(backend.completeEvery(QStringLiteral("ResolveCharacterIdentity"), dashboard), 1);
    QVERIFY(!app.characterProfileSaving());
    QVERIFY(!app.runMovesSettling());
    QVERIFY(app.pendingCharacterIdentities(region).isEmpty());
    app.dismissCharacterRegistration(5);
    QVERIFY(backend.completeEvery(QStringLiteral("GetDashboardStats"), dashboard) > 0);
    QCOMPARE(app.pendingCharacterIdentities(region).size(), 1);
    backend.setConnected(false);
    backend.setConnected(true);
    QVERIFY(backend.completeEvery(QStringLiteral("GetDashboardStats"), dashboard) > 0);
    app.dismissCharacterRegistration(5);
    QCOMPARE(app.pendingCharacterIdentities(region).size(), 1);
    identify(QStringLiteral("a.db"));
    QVERIFY(app.pendingCharacterIdentities(region).isEmpty());
    backend.setConnected(false);
    backend.setConnected(true);
    identify(QStringLiteral("b.db"));
    QVERIFY(backend.completeEvery(QStringLiteral("GetDashboardStats"), dashboard) > 0);
    QCOMPARE(app.pendingCharacterIdentities(region).size(), 1);
}

MR_DESKTOP_TEST_SUITE(AppControllerRecords)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QGuiApplication app(argc, argv);
    AppControllerRecordsTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "AppControllerRecordsTests.moc"
