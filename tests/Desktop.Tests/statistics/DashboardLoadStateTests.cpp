// The overview's own read (StatisticsController / DashboardPage): its trend calendar and time zone,
// the state of a read that failed, the regions whose achievement read failed, and 重试 on the
// overview, in 设置 › 成就 and in the first-start guide. Split from AchievementProgressTests.
#include "DesktopTestRunner.h"
#include "AchievementProgressScene.h"
#include "BundledFonts.h"
#include "DisplayTimeZone.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "workflows/DisplayTimeZoneSync.h"

#include <QDate>
#include <QGuiApplication>
#include <QJsonArray>
#include <QQuickStyle>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <utility>

namespace {
class DashboardLoadStateTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void trendCalendarDegradesInsteadOfFailingTheOverview();
    void monthLabelMatchesTheCalendarThatCutTheBucket();
    void followingTheComputerTellsTheCollectorFirst();
    void aZoneChangeKeepsTheFiguresUntilTheNewAnswer();
    void aFailedOverviewReadIsNotShownAsZeros();
    void dashboardSaysWhenItsReadFailed();
    void aRefusedRegionIsAskedAgainOnlyByHand();
    void theFirstStartGuideSaysWhenItsReadFailed();
};
} // namespace

void DashboardLoadStateTests::initTestCase()
{
    QVERIFY(mrtest::registerShippingQml());
}

namespace {
/// \a days day buckets cut in a named calendar (start_day), \a count completions each.
QJsonObject dayTrend(int days, int count, bool unresolved = false)
{
    QJsonArray buckets;
    for (int day = 1; day <= days; ++day)
        buckets.append(QJsonObject{{QStringLiteral("start_day"), QDate(2026, 12, day).toString(Qt::ISODate)},
                                   {QStringLiteral("start_utc"), QStringLiteral("2026-12-%1T16:00:00.000Z").arg(day, 2, 10, QLatin1Char('0'))},
                                   {QStringLiteral("completed_count"), count}});
    QJsonObject trend{{QStringLiteral("granularity"), QStringLiteral("day")}, {QStringLiteral("buckets"), buckets}};
    if (unresolved) trend.insert(QStringLiteral("time_zone_unresolved"), true);
    return trend;
}

QJsonValue trendZoneOf(const ProgressBackend &backend) { return backend.lastDashboardPayload.value(QStringLiteral("trend_time_zone")); }
} // namespace

// Audit 2026-12-06, G2-1 / I5-1 / D1a-3: following the computer the overview asks for the Collector's
// own zone (null); a chosen zone travels by its id; refusing the field costs only the calendar.
void DashboardLoadStateTests::trendCalendarDegradesInsteadOfFailingTheOverview()
{
    const QString previous = mr::DisplayTimeZone::id();
    const auto restore = qScopeGuard([previous] { mr::DisplayTimeZone::set(previous); });
    mr::DisplayTimeZone::set(QString());
    ProgressBackend backend;
    mr::StatisticsController stats(&backend);
    stats.refreshDashboard();
    QVERIFY(backend.lastDashboardPayload.contains(QStringLiteral("trend_time_zone")) && trendZoneOf(backend).isNull());
    // A released Collector does not know the field: asked once more without it.
    backend.dashboards.takeLast()->fail(
        QStringLiteral("ERR_BAD_REQUEST"), QString::fromUtf8("请求包含契约未声明的字段 trend_time_zone。"), {},
        {{QStringLiteral("key"), QStringLiteral("ipc.field.unknown")},
         {QStringLiteral("args"), QJsonObject{{QStringLiteral("field"), QStringLiteral("trend_time_zone")}}}});
    QCOMPARE(backend.dashboards.size(), 1);
    QVERIFY(trendZoneOf(backend).isUndefined());
    QJsonObject legacy = regionalSnapshot(640, 70);
    legacy.insert(QStringLiteral("trend"), QJsonObject{{QStringLiteral("granularity"), QStringLiteral("day")},
        {QStringLiteral("buckets"), QJsonArray{QJsonObject{{QStringLiteral("start_utc"), QStringLiteral("2026-12-06T00:00:00.000Z")},
                                                            {QStringLiteral("completed_count"), 3}}}}});
    backend.dashboards.takeLast()->succeed(legacy);
    QVERIFY(stats.dashboardLoaded() && !stats.dashboardLoadFailed() && stats.achievementSettingsLoaded());
    QCOMPARE(stats.completedLast7Days(), 3);
    QCOMPARE(stats.trendCalendar(), QStringLiteral("utc"));
    // Not offered again on this connection; the next one may be another Collector.
    stats.refreshDashboard();
    QVERIFY(trendZoneOf(backend).isUndefined());
    stats.forgetAchievementSettings();
    stats.refreshDashboard();
    QVERIFY(trendZoneOf(backend).isNull());
    // A zone the Collector cannot resolve is answered in its own, flagged, not refused.
    mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
    QCOMPARE(trendZoneOf(backend).toString(), QStringLiteral("Asia/Tokyo"));
    QJsonObject fallback = regionalSnapshot(640, 70);
    fallback.insert(QStringLiteral("trend"), dayTrend(6, 1, true));
    backend.dashboards.takeLast()->succeed(fallback);
    QCOMPARE(stats.trendCalendar(), QStringLiteral("unresolved"));
    QCOMPARE(stats.trendBuckets().constLast().toMap().value(QStringLiteral("label")).toString(), QStringLiteral("12-06"));
}

void DashboardLoadStateTests::monthLabelMatchesTheCalendarThatCutTheBucket()
{
    const QString previous = mr::DisplayTimeZone::id();
    const auto restore = qScopeGuard([previous] { mr::DisplayTimeZone::set(previous); });
    const QString westOfUtc = QStringLiteral("America/New_York");
    mr::DisplayTimeZone::set(westOfUtc);
    QCOMPARE(mr::DisplayTimeZone::id(), westOfUtc);
    ProgressBackend backend;
    mr::StatisticsController stats(&backend);
    const auto answer = [&](const QJsonObject &bucket) {
        backend.dashboards.takeLast()->succeed({
            {QStringLiteral("trend"), QJsonObject{{QStringLiteral("granularity"), QStringLiteral("month")},
                                                 {QStringLiteral("buckets"), QJsonArray{bucket}}}},
        });
    };
    const auto bucket = [&] { return stats.trendBuckets().value(0).toMap(); };

    stats.setTrendMode(QStringLiteral("month"));
    QCOMPARE(backend.lastDashboardPayload.value(QStringLiteral("trend_granularity")).toString(),
             QStringLiteral("month"));
    answer({{QStringLiteral("start_utc"), QStringLiteral("2026-12-01T00:00:00.000Z")},
            {QStringLiteral("completed_count"), 3}});
    QCOMPARE(stats.trendCalendar(), QStringLiteral("utc"));
    QCOMPARE(bucket().value(QStringLiteral("label")).toString(), QStringLiteral("2026-12"));
    QCOMPARE(bucket().value(QStringLiteral("count")).toInt(), 3);

    // Newer Collectors carry the day of the calendar that actually cut the bucket.
    stats.refreshTrend();
    answer({{QStringLiteral("start_utc"), QStringLiteral("2026-11-30T15:00:00.000Z")},
            {QStringLiteral("start_day"), QStringLiteral("2026-12-01")},
            {QStringLiteral("completed_count"), 5}});
    QVERIFY(stats.trendCalendar().isEmpty());
    QCOMPARE(bucket().value(QStringLiteral("label")).toString(), QStringLiteral("2026-12"));
    QCOMPARE(bucket().value(QStringLiteral("count")).toInt(), 5);
}

// Audit 2026-12-06, G2-1 / I2-4: a read naming no zone is cut in the Collector's, so SetDisplayTimeZone
// goes first; a new computer zone is read again once the Collector has it (applied).
void DashboardLoadStateTests::followingTheComputerTellsTheCollectorFirst()
{
    const QString previous = mr::DisplayTimeZone::id();
    const auto restore = qScopeGuard([previous] { mr::DisplayTimeZone::set(previous); });
    mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
    ProgressBackend backend;
    mr::StatisticsController stats(&backend); // AppController's order: before the zone sync
    mr::DisplayTimeZoneSync sync(&backend);
    QByteArray computer = QByteArrayLiteral("Asia/Shanghai");
    stats.setSystemZoneIdSource([&computer] { return computer; });
    backend.types.clear();
    mr::DisplayTimeZone::set(QString());
    QTRY_VERIFY(backend.types.contains(QStringLiteral("GetDashboardStats")));
    QCOMPARE(backend.types.first(), QStringLiteral("SetDisplayTimeZone"));
    QVERIFY(trendZoneOf(backend).isNull());
    const qsizetype reads = backend.dashboards.size();
    stats.refreshTrendCalendar();
    QCOMPARE(backend.dashboards.size(), reads);
    computer = QByteArrayLiteral("Europe/Berlin");
    stats.refreshTrendCalendar();
    QCOMPARE(backend.dashboards.size(), reads + 1);
}

// Audit 2026-12-06, I2-3: another 显示时区 keeps 近 7 / 30 天 and the bars until its answer; a failed read, too.
void DashboardLoadStateTests::aZoneChangeKeepsTheFiguresUntilTheNewAnswer()
{
    const QString previous = mr::DisplayTimeZone::id();
    const auto restore = qScopeGuard([previous] { mr::DisplayTimeZone::set(previous); });
    mr::DisplayTimeZone::set(QStringLiteral("Asia/Singapore"));
    ProgressBackend backend;
    mr::StatisticsController stats(&backend);
    const auto answer = [&backend](int count) {
        QJsonObject dashboard = ProgressBackend::snapshot(100);
        dashboard.insert(QStringLiteral("trend"), dayTrend(7, count));
        backend.dashboards.takeLast()->succeed(dashboard);
    };
    stats.refreshDashboard();
    answer(2);
    mr::DisplayTimeZone::set(QStringLiteral("America/New_York"));
    QVERIFY(stats.completedLast7Days() == 14 && stats.trendBuckets().size() == 7);
    backend.dashboards.takeLast()->fail(QStringLiteral("ERR_DB_BUSY"), QStringLiteral("busy"));
    QVERIFY(stats.completedLast7Days() == 14 && stats.completedLast30Days() == 14);
    QVERIFY(stats.dashboardLoaded() && stats.dashboardLoadFailed());
    stats.refreshDashboard();
    answer(1);
    QCOMPARE(stats.completedLast7Days(), 7);
    QVERIFY(!stats.dashboardLoadFailed());
}

// Audit 2026-12-06, K1-1: a failed overview read is a state of its own: no card reads 0, the achievement
// reads go out anyway, and a region whose own read failed is asked for again with the next one.
void DashboardLoadStateTests::aFailedOverviewReadIsNotShownAsZeros()
{
    ProgressBackend backend;
    mr::StatisticsController stats(&backend);
    stats.refreshDashboard();
    backend.dashboards.takeLast()->fail(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timed out"));
    QVERIFY(!stats.dashboardLoaded() && stats.dashboardLoadFailed());
    const QVariantList statCards = stats.statCards();
    for (const QVariant &card : statCards)
        QCOMPARE(card.toMap().value(QStringLiteral("v")).toString(), mr::Formatters::dash());
    const QList<QPointer<mr::BackendReply>> regional = std::exchange(backend.dashboards, {});
    QStringList asked;
    for (const auto &reply : regional)
        asked.append(backend.regionOf(reply));
    asked.sort();
    QCOMPARE(asked, (QStringList{QStringLiteral("CN"), QStringLiteral("GLOBAL"), QStringLiteral("TC")}));
    for (const auto &reply : regional) {
        const QString region = backend.regionOf(reply);
        if (region == QLatin1String("GLOBAL"))
            reply->fail(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timed out"));
        else
            reply->succeed({{QStringLiteral("achievements"), QJsonArray{ProgressBackend::regionSnapshot(region, 70)}}});
    }
    QVERIFY(stats.achievementSettingsLoaded());
    QCOMPARE(stats.achievements().size(), 2);
    QCOMPARE(stats.failedAchievementRegions(), QStringList{QStringLiteral("GLOBAL")});
    stats.refreshDashboard();
    backend.dashboards.takeLast()->fail(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timed out"));
    QCOMPARE(backend.dashboards.size(), 1);
    QVERIFY(stats.failedAchievementRegions().isEmpty()); // being read again
    backend.dashboards.takeFirst()->succeed(
        {{QStringLiteral("achievements"), QJsonArray{ProgressBackend::regionSnapshot(QStringLiteral("GLOBAL"), 5)}}});
    QCOMPARE(stats.achievements().size(), 3);
}

// Audit 2026-12-06, K1-1: the overview says its read failed, shows a dash, and a failed waiting card offers 重试.
void DashboardLoadStateTests::dashboardSaysWhenItsReadFailed()
{
    Scene scene;
    QVERIFY2(scene.create(true, QStringLiteral("classic"), true, true), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *banner = qobject_cast<QQuickItem *>(scene.find("dashboardLoadError"));
    QVERIFY(banner && !banner->isVisible());
    scene.app.refreshDashboard();
    scene.backend.dashboards.takeLast()->fail(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timed out"));
    QTRY_VERIFY(banner->isVisible());
    const auto attempts = [&scene] { QObject *c = scene.find("dashboardStatCard0"); return c ? c->property("value").toString() : QString(); };
    QVERIFY(scene.find("dashboardCompletedLast7Days")); // the cards are statCards delegates, rebuilt per answer: read anew
    QTRY_COMPARE(attempts(), mr::Formatters::dash());
    QCOMPARE(scene.find("dashboardCompletedLast7Days")->property("text").toString(), mr::Formatters::dash());
    const QList<QPointer<mr::BackendReply>> timedOut = std::exchange(scene.backend.dashboards, {});
    for (const auto &reply : timedOut)
        reply->fail(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timed out"));
    QTRY_VERIFY(scene.find("achievementRetry_CN") && qobject_cast<QQuickItem *>(scene.find("achievementRetry_CN"))->isVisible());
    QVERIFY(scene.find("achievementWaitingText_CN")->property("text").toString().contains(QString::fromUtf8("暂时读不到")));
    auto *retry = qobject_cast<QQuickItem *>(scene.find("dashboardRetryButton"));
    QVERIFY(retry && !retry->property("busy").toBool());
    QVERIFY(QMetaObject::invokeMethod(retry, "clicked"));
    QCOMPARE(scene.backend.dashboards.size(), 1);
    // Review RV-QML-5: the buttons turn until the read they started is answered.
    QTRY_VERIFY(retry->property("busy").toBool());
    QVERIFY(scene.find("achievementRetry_CN")->property("busy").toBool());
    QJsonObject answer = regionalSnapshot(640, 70);
    answer.insert(QStringLiteral("attempt_count"), 0);
    scene.backend.dashboards.takeLast()->succeed(answer);
    QTRY_VERIFY(!banner->isVisible());
    QVERIFY(!scene.app.dashboardRetrying());
    QTRY_COMPARE(attempts(), QStringLiteral("0")); // now the Collector's 0
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// Review RV-CPP L-1: a region whose achievement read was refused is not asked for again after
// every overview read, and one put off is asked again three times at most. 重试 asks for both,
// and dashboardRetrying() holds until its overview read is answered (review RV-QML-5).
void DashboardLoadStateTests::aRefusedRegionIsAskedAgainOnlyByHand()
{
    ProgressBackend backend;
    mr::StatisticsController stats(&backend);
    // Fails the overview read, the first one out, and returns the region reads it sent.
    const auto askedAfterOverview = [&backend] {
        backend.dashboards.takeFirst()->fail(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timed out"));
        QStringList asked;
        for (const auto &reply : std::as_const(backend.dashboards))
            asked.append(backend.regionOf(reply));
        asked.sort();
        return asked;
    };
    stats.refreshDashboard();
    QCOMPARE(askedAfterOverview(), (QStringList{QStringLiteral("CN"), QStringLiteral("GLOBAL"), QStringLiteral("TC")}));
    const QList<QPointer<mr::BackendReply>> pending = std::exchange(backend.dashboards, {});
    for (const auto &reply : pending) {
        const QString region = backend.regionOf(reply);
        if (region == QLatin1String("CN"))
            reply->fail(QStringLiteral("ERR_BAD_REQUEST"), QStringLiteral("refused"));
        else if (region == QLatin1String("TC"))
            reply->fail(QStringLiteral("ERR_DB_BUSY"), QStringLiteral("busy"));
        else
            reply->succeed({{QStringLiteral("achievements"), QJsonArray{ProgressBackend::regionSnapshot(region, 5)}}});
    }
    const QStringList failed{QStringLiteral("CN"), QStringLiteral("TC")};
    QCOMPARE(stats.failedAchievementRegions(), failed);
    for (int reask = 1; reask <= 3; ++reask) {
        stats.refreshDashboard();
        QCOMPARE(askedAfterOverview(), QStringList{QStringLiteral("TC")});
        backend.dashboards.takeFirst()->fail(QStringLiteral("ERR_DB_BUSY"), QStringLiteral("busy"));
    }
    stats.refreshDashboard();
    QCOMPARE(askedAfterOverview(), QStringList());
    // Still failed, so the cards and the editors keep offering 重试.
    QCOMPARE(stats.failedAchievementRegions(), failed);

    QSignalSpy loadState(&stats, &mr::StatisticsController::dashboardLoadStateChanged);
    stats.retryDashboard();
    QVERIFY(stats.dashboardRetrying());
    QCOMPARE(loadState.count(), 1);
    QCOMPARE(askedAfterOverview(), failed);
    QVERIFY(!stats.dashboardRetrying());
    QCOMPARE(loadState.count(), 2);
    // Being read again, and no longer asked for by hand at the next overview read.
    QVERIFY(stats.failedAchievementRegions().isEmpty());
    backend.dashboards.clear();
}

// Review RV-QML-1 / RV-QML-5: the first-start guide's wait says when the read failed and offers
// 重试, as 设置 › 成就 does; both 重试 buttons turn until the read they started is answered.
void DashboardLoadStateTests::theFirstStartGuideSaysWhenItsReadFailed()
{
    Scene scene;
    QVERIFY2(scene.create(true, QStringLiteral("classic"), true, false, QByteArray(R"(import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder
ApplicationWindow {
    width: 1100; height: 900; visible: true; color: Theme.contentBackground
    ColumnLayout { width: 1100; SettingsGoalTab {} }
    BaselineDialog {
        objectName: "baselineDialog"
        anchors.centerIn: Overlay.overlay
        settingsLoaded: Runtime.app.achievementSettingsLoaded
        Component.onCompleted: openDialog(false)
    }
})")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    // A failed read asks for the regions it left unread, so refusing one reply can bring the next:
    // refuse until nothing is outstanding.
    const auto refuseAll = [&scene] {
        for (int round = 0; round < 20 && !scene.backend.dashboards.isEmpty(); ++round) {
            const QList<QPointer<mr::BackendReply>> refused = std::exchange(scene.backend.dashboards, {});
            for (const auto &reply : refused)
                reply->fail(QStringLiteral("ERR_BAD_REQUEST"), QStringLiteral("refused"));
        }
        return scene.backend.dashboards.isEmpty();
    };
    QVERIFY(refuseAll()); // whatever the page asked on its own
    scene.app.refreshDashboard();
    QCOMPARE(scene.backend.dashboards.size(), 1);
    scene.backend.dashboards.takeFirst()->fail(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timed out"));
    QVERIFY(refuseAll());
    auto *waiting = qobject_cast<QQuickItem *>(scene.find("baselineWaitingText"));
    QVERIFY(waiting);
    QTRY_VERIFY(waiting->property("text").toString().contains(QString::fromUtf8("暂时读不到")));
    auto *retry = qobject_cast<QQuickItem *>(scene.find("baselineRetryButton"));
    auto *settingsRetry = qobject_cast<QQuickItem *>(scene.find("achievementSettingsRetry"));
    QVERIFY(retry && settingsRetry);
    QTRY_VERIFY(retry->isVisible() && settingsRetry->isVisible());
    QVERIFY(!retry->property("busy").toBool() && !settingsRetry->property("busy").toBool());

    QVERIFY(QMetaObject::invokeMethod(retry, "clicked"));
    QCOMPARE(scene.backend.dashboards.size(), 1);
    QTRY_VERIFY(retry->property("busy").toBool() && settingsRetry->property("busy").toBool());
    // Answered: the refused region is asked for again, and the wait turns while it is read.
    scene.backend.dashboards.takeFirst()->fail(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timed out"));
    QTRY_VERIFY(!settingsRetry->property("busy").toBool());
    QVERIFY(!scene.backend.dashboards.isEmpty());
    QTRY_VERIFY(waiting->property("text").toString().contains(QString::fromUtf8("正在读取")));
    QVERIFY(!retry->isVisible());
    const QList<QPointer<mr::BackendReply>> pending = std::exchange(scene.backend.dashboards, {});
    for (const auto &reply : pending) {
        const QString region = scene.backend.regionOf(reply);
        reply->succeed({{QStringLiteral("achievements"), QJsonArray{ProgressBackend::regionSnapshot(region, 70)}}});
    }
    QTRY_VERIFY(!waiting->isVisible());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

MR_DESKTOP_TEST_SUITE(DashboardLoadState)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    if (!mr::registerBundledFonts())
        return 2;
    DashboardLoadStateTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DashboardLoadStateTests.moc"
