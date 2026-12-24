// Statistics float attempt periods: shared snapshots, attempt counts, period selector, loading and failure
// states and range evidence. The rest of the float's tests live in StatisticsOverlayTests.cpp,
// OverlayPreferencesTests.cpp, OverlayMiniBarTests.cpp and OverlayRunRowsTests.cpp.

#include "DesktopTestRunner.h"
#include "StatisticsSceneFixture.h"
#include "StatisticsOverlayRuns.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "BundledFonts.h"
#include "DutyCatalog.h"
#include "MockBackend.h"
#include "RecoveryController.h"
#include "StatsModels.h"
#include "StatisticsOverlayController.h"
#include "TrayController.h"

#include <QAction>
#include <QApplication>
#include <QAnimationDriver>
#include <QColor>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QMenu>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QPointer>
#include <QSettings>
#include <QScreen>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTimeZone>
#include <QVariantAnimation>
#include <algorithm>
#include <bit>
#include <limits>
#include <memory>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {
/// Four finished attempts spanning the calendar ranges and an older record.
QJsonArray datedAttemptRuns()
{
    QJsonArray runs;
    int sequence = 1;
    const QStringList categories{QStringLiteral("四人迷宫"), QStringLiteral("讨伐歼灭战"),
                                 QStringLiteral("大型任务"), QStringLiteral("行会令")};
    const QList<int> jobs{19, 24, 20, 23};
    for (const int daysAgo : {0, 3, 14, 45}) {
        QVariantMap run = completedRun(sequence++);
        run.insert(QStringLiteral("duty_name"), QStringLiteral("时段验证副本 %1").arg(sequence - 1));
        run.insert(QStringLiteral("duty_category"), categories.at(sequence - 2));
        run.insert(QStringLiteral("job_id"), jobs.at(sequence - 2));
        // Statistics group by observed identity; free-text names alone are one unknown duty.
        const QVariantList duties = mr::DutyCatalog::shared()->allDuties();
        for (const auto &entry : duties) {
            const QVariantMap duty = entry.toMap();
            if (duty.value(QStringLiteral("duty_category")).toString() == categories.at(sequence - 2)) {
                run.insert(QStringLiteral("content_id"), duty.value(QStringLiteral("content_id")));
                break;
            }
        }
        const QString timestamp = QDateTime(QDate::currentDate().addDays(-daysAgo), QTime(12, 0),
                                            QTimeZone::systemTimeZone()).toUTC().toString(Qt::ISODateWithMs);
        for (const auto &field : {QStringLiteral("created_at_utc"), QStringLiteral("matched_at_utc"),
                                  QStringLiteral("entered_at_utc"), QStringLiteral("ended_at_utc")})
            run.insert(field, timestamp);
        runs.append(QJsonObject::fromVariantMap(run));
    }
    return runs;
}

class OverlayAttemptPeriodsTests : public QObject
{
    Q_OBJECT
private:
    static void verifyAttemptPeriodStatistics(const Scene &scene, int count)
    {
        QTRY_COMPARE(scene.overlay()->dungeons()->totalAttemptCount(), count);
        QTRY_COMPARE(scene.overlay()->dungeons()->totalCompletedCount(), count);
        QTRY_COMPARE(scene.overlay()->jobs()->totalAttemptCount(), count);
        QTRY_COMPARE(scene.item(QStringLiteral("floatingDungeonState"))->property("text").toString(),
                     QStringLiteral("%1/%1").arg(count));
        QTRY_VERIFY(!qmlList(scene.item(QStringLiteral("floatingDungeonStatistics"))->property("buckets")).isEmpty());
        QTRY_VERIFY(!qmlList(scene.item(QStringLiteral("floatingJobStatistics"))->property("columns")).isEmpty());
        const QVariantList buckets = qmlList(scene.item(QStringLiteral("floatingDungeonStatistics"))->property("buckets"));
        const QVariantList columns = qmlList(scene.item(QStringLiteral("floatingJobStatistics"))->property("columns"));
        int clears = 0;
        int attempts = 0;
        for (const auto &bucket : buckets) clears += bucket.toMap().value(QStringLiteral("completed_count")).toInt();
        for (const auto &column : columns) attempts += column.toMap().value(QStringLiteral("count")).toInt();
        QCOMPARE(clears, count);
        QCOMPARE(attempts, count);
    }

    static void verifyAttemptPeriodKeyboard(const Scene &scene)
    {
        scene.floating()->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(scene.floating()));
        auto *all = scene.item(QStringLiteral("floatingAttemptPeriod_all"), true);
        QVERIFY(all);
        all->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(scene.floating(), Qt::Key_Left);
        QTRY_COMPARE(scene.overlay()->attemptPeriod(), QStringLiteral("last30"));
        QTRY_VERIFY(scene.item(QStringLiteral("floatingAttemptPeriod_last30"))->hasActiveFocus());
        QTest::keyClick(scene.floating(), Qt::Key_Right);
        QTRY_COMPARE(scene.overlay()->attemptPeriod(), QStringLiteral("all"));
        QTest::keyClick(scene.floating(), Qt::Key_Right);
        QTRY_COMPARE(scene.overlay()->attemptPeriod(), QStringLiteral("sinceStart"));
        QTRY_VERIFY(scene.item(QStringLiteral("floatingAttemptPeriod_sinceStart"))->hasActiveFocus());
        QVERIFY(!scene.item(QStringLiteral("floatingAttemptPeriod_today")));
        QTest::keyClick(scene.floating(), Qt::Key_Space);
        QVERIFY(scene.item(QStringLiteral("floatingAttemptPeriod_sinceStart"))->property("checked").toBool());
    }

private Q_SLOTS:
    void initTestCase();
    void sharedSnapshotsRefreshWithoutOpeningTheMainPage();
    void attemptCountRefreshesWithDashboardChanges();
    void attemptPeriodsUsePointerKeyboardAndKeepOtherStatistics();
    void sinceStartCountsOnlyRunsInThisWindow();
    void periodStatisticsHideOldChartsWhileLoadingAndOnFailure();
    void attemptCountDistinguishesLoadingFailureAndZero();
    void attemptRangeRenderedEvidence_data();
    void attemptRangeRenderedEvidence();
};
} // namespace

void OverlayAttemptPeriodsTests::initTestCase()
{
    initOverlayEvidenceSuite();
}

void OverlayAttemptPeriodsTests::sharedSnapshotsRefreshWithoutOpeningTheMainPage()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.overlay()->show();
    QTRY_VERIFY(scene.overlay()->dungeons()->rowCountProperty() > 0 && scene.overlay()->jobs()->rowCountProperty() > 0);
    auto *state = scene.item(QStringLiteral("floatingDungeonState"));
    QVERIFY(state);
    QTRY_COMPARE(state->property("text").toString(), QStringLiteral("%1/%2")
                 .arg(scene.overlay()->dungeons()->totalCompletedCount()).arg(scene.overlay()->dungeons()->totalAttemptCount()));
    // New records reach the floating window's shared snapshot on a dashboard refresh. An answer
    // identical to the rows held is quiet (no reset, no countChanged), so the records change first.
    const int attemptsBefore = scene.overlay()->dungeons()->totalAttemptCount();
    scene.backend.resetRuns(datedAttemptRuns());
    QVERIFY(attemptsBefore != 4);
    QSignalSpy refreshed(scene.overlay()->dungeons(), &mr::StatsRowsModel::countChanged);
    scene.app->refreshDashboard();
    QTRY_COMPARE(scene.overlay()->dungeons()->totalAttemptCount(), 4);
    QVERIFY(refreshed.count() > 0);
    QTRY_COMPARE(state->property("text").toString(), QStringLiteral("%1/%2")
                 .arg(scene.overlay()->dungeons()->totalCompletedCount()).arg(4));
    scene.overlay()->setModules({"current_duty", "elapsed", "progress"});
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::Entered);
    QTRY_VERIFY(!scene.app->currentRun().value(QStringLiteral("run")).toMap().isEmpty());
    QTRY_VERIFY(scene.item(QStringLiteral("floatingCurrentDuty"), true));
    auto *elapsed = scene.item(QStringLiteral("floatingElapsed"), true);
    QVERIFY(elapsed);
    QVERIFY(elapsed->property("text").toString().contains(QLatin1Char(':')));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayAttemptPeriodsTests::attemptCountRefreshesWithDashboardChanges()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    scene.backend.resetRuns(datedAttemptRuns());
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.overlay()->setAttemptPeriod(QStringLiteral("last7"));
    scene.overlay()->show();
    QTRY_VERIFY(scene.overlay()->attemptsKnown());
    QTRY_COMPARE(scene.overlay()->attemptCount(), 2);
    scene.backend.resetRuns({});
    scene.app->refreshDashboard();
    QTRY_VERIFY(scene.overlay()->attemptsKnown());
    QTRY_COMPARE(scene.overlay()->attemptCount(), 0);
    QCOMPARE(scene.overlay()->attemptPeriod(), QStringLiteral("last7"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayAttemptPeriodsTests::attemptPeriodsUsePointerKeyboardAndKeepOtherStatistics()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    scene.backend.resetRuns(datedAttemptRuns());
    QVERIFY2(scene.create(QStringLiteral("workbench"), false), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.overlay()->attemptsKnown());
    QTRY_COMPARE(scene.app->dungeons()->totalAttemptCount(), 4);
    QTRY_COMPARE(scene.app->jobs()->totalAttemptCount(), 4);
    const QVariantMap dashboard = scene.app->dashboard();
    auto *progressItem = scene.item(QStringLiteral("floatingAchievementProgress"));
    QVERIFY(progressItem);
    const auto progress = progressItem->property("text");
    const struct { const char *key; int count; } periods[] = {
        {.key="last7", .count=2}, {.key="last30", .count=3}, {.key="all", .count=4}};
    for (const auto &period : periods) {
        const QString key = QString::fromLatin1(period.key);
        QVERIFY(scene.click(QStringLiteral("floatingAttemptPeriod_") + key));
        QTRY_COMPARE(scene.overlay()->attemptPeriod(), key);
        QTRY_VERIFY(scene.overlay()->attemptsKnown());
        QTRY_COMPARE(scene.item(QStringLiteral("floatingAttemptCount"))->property("text").toString(), QString::number(period.count));
        verifyAttemptPeriodStatistics(scene, period.count);
        QVERIFY(!QTest::currentTestFailed());
        QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + QStringLiteral("/artifacts/overlay-statistics-periods-20261022"));
        QVERIFY(scene.floating()->grabWindow().save(QString::fromUtf8(MR_SOURCE_DIR)
                + QStringLiteral("/artifacts/overlay-statistics-periods-20261022/") + key + QStringLiteral(".png")));
        QCOMPARE(scene.app->dashboard(), dashboard);
        QCOMPARE(scene.item(QStringLiteral("floatingAchievementProgress"))->property("text"), progress);
        QCOMPARE(scene.app->dungeons()->totalAttemptCount(), 4);
        QCOMPARE(scene.app->jobs()->totalAttemptCount(), 4);
        QVERIFY(scene.item(QStringLiteral("floatingAttemptPeriod_") + key)->property("checked").toBool());
        QVERIFY(scene.click(QStringLiteral("floatingAttemptPeriod_") + key));
        QVERIFY(scene.item(QStringLiteral("floatingAttemptPeriod_") + key)->property("checked").toBool());
    }
    verifyAttemptPeriodKeyboard(scene);
    QVERIFY(!QTest::currentTestFailed());
    scene.overlay()->hide();
    scene.overlay()->show();
    QTRY_COMPARE(scene.overlay()->attemptPeriod(), QStringLiteral("sinceStart"));
    scene.overlay()->setModules({QStringLiteral("progress")});
    QTRY_VERIFY(!scene.item(QStringLiteral("floatingAttemptPeriods"), true));
    QVERIFY(!scene.item(QStringLiteral("floatingModule_attempts"), true));
    for (const auto &module : {QStringLiteral("dungeons"), QStringLiteral("jobs")}) {
        scene.overlay()->setModules({module});
        QTRY_VERIFY(scene.item(QStringLiteral("floatingAttemptPeriods"), true));
        QVERIFY(scene.click(QStringLiteral("floatingAttemptPeriod_last7")));
        if (module == QLatin1String("dungeons"))
            QTRY_COMPARE(scene.overlay()->dungeons()->totalAttemptCount(), 2);
        else
            QTRY_COMPARE(scene.overlay()->jobs()->totalAttemptCount(), 2);
        QVERIFY(scene.click(QStringLiteral("floatingAttemptPeriod_sinceStart")));
    }
    scene.overlay()->setModules({QStringLiteral("attempts"), QStringLiteral("progress")});
    QTRY_VERIFY(scene.item(QStringLiteral("floatingAttemptPeriods"), true));
    scene.overlay()->setForm(QStringLiteral("mini"));
    QTRY_VERIFY(!scene.item(QStringLiteral("floatingAttemptPeriods"), true));
    QVERIFY(scene.item(QStringLiteral("floatingMiniProgress"), true));
    QCOMPARE(scene.app->dashboard(), dashboard);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayAttemptPeriodsTests::periodStatisticsHideOldChartsWhileLoadingAndOnFailure()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    scene.backend.resetRuns(datedAttemptRuns());
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.overlay()->setModules({QStringLiteral("dungeons"), QStringLiteral("jobs")});
    scene.overlay()->show();
    QTRY_COMPARE(scene.item(QStringLiteral("floatingDungeonState"))->property("text").toString(), QStringLiteral("4/4"));
    scene.backend.holdRows = true;
    scene.overlay()->setAttemptPeriod(QStringLiteral("sinceStart"));
    QTRY_COMPARE(scene.backend.pendingRows.size(), 2);
    QTRY_COMPARE(scene.item(QStringLiteral("floatingDungeonState"))->property("text").toString(), QString::fromUtf8("读取中…"));
    QTRY_COMPARE(scene.item(QStringLiteral("floatingJobMessage"))->property("text").toString(), QString::fromUtf8("读取中…"));
    QVERIFY(!scene.item(QStringLiteral("floatingDungeonStatistics"))->property("ready").toBool());
    QVERIFY(!scene.item(QStringLiteral("floatingJobStatistics"))->property("ready").toBool());
    QVERIFY(qmlList(scene.item(QStringLiteral("floatingDungeonStatistics"))->property("buckets")).isEmpty());
    QVERIFY(qmlList(scene.item(QStringLiteral("floatingJobStatistics"))->property("columns")).isEmpty());
    // A second selection invalidates both pending model requests.
    scene.overlay()->setAttemptPeriod(QStringLiteral("last7"));
    QCOMPARE(scene.backend.pendingRows.size(), 4);
    scene.backend.pendingRows.at(0)->fail(QStringLiteral("OLD"), QStringLiteral("stale failure"));
    QVERIFY(scene.overlay()->dungeons()->loadError().isEmpty());
    QVERIFY(scene.overlay()->dungeons()->isLoading());
    scene.backend.pendingRows.at(2)->fail(QStringLiteral("ERR_TEST"), QStringLiteral("current failure"));
    scene.backend.pendingRows.at(3)->fail(QStringLiteral("ERR_TEST"), QStringLiteral("current failure"));
    QTRY_COMPARE(scene.item(QStringLiteral("floatingDungeonState"))->property("text").toString(), QStringLiteral("current failure"));
    QTRY_COMPARE(scene.item(QStringLiteral("floatingJobMessage"))->property("text").toString(), QStringLiteral("current failure"));
    QVERIFY(qmlList(scene.item(QStringLiteral("floatingDungeonStatistics"))->property("buckets")).isEmpty());
    QVERIFY(qmlList(scene.item(QStringLiteral("floatingJobStatistics"))->property("columns")).isEmpty());
    scene.backend.holdRows = false;
    scene.backend.resetRuns({});
    scene.overlay()->refreshAttempts();
    QTRY_COMPARE(scene.item(QStringLiteral("floatingDungeonState"))->property("text").toString(), QStringLiteral("0/0"));
    QTRY_COMPARE(scene.item(QStringLiteral("floatingJobMessage"))->property("text").toString(), QString::fromUtf8("暂无统计"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayAttemptPeriodsTests::attemptCountDistinguishesLoadingFailureAndZero()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    // Keep the failed request in view while checking its translation.
    scene.app->setRecordRegion(QStringLiteral("CN"));
    QTRY_VERIFY(scene.app->achievementSettingsLoaded());
    scene.backend.holdDashboard = true;
    QVERIFY(scene.showFloating());
    QTRY_COMPARE(scene.backend.pending.size(), 1);
    QTRY_VERIFY(scene.item(QStringLiteral("floatingAttemptsLoading"), true));
    QVERIFY(!scene.overlay()->attemptsKnown());
    QVERIFY(scene.item(QStringLiteral("floatingAttemptCount"))->property("text").toString() != QLatin1String("0"));
    QVERIFY(scene.grabAttempts(QStringLiteral("loading")));
    auto pending = scene.backend.pending.takeFirst();
    QVERIFY(pending);
    pending->fail(QStringLiteral("ERR_TEST"), QStringLiteral("Test connection failed"));
    QTRY_VERIFY(scene.item(QStringLiteral("floatingAttemptsError"), true));
    QVERIFY(scene.item(QStringLiteral("floatingAttemptsRetry"), true));
    QVERIFY(!scene.item(QStringLiteral("floatingAttemptsLoading"), true));
    QVERIFY(scene.grabAttempts(QStringLiteral("loading-failure")));
    const struct { const char *language; const char *message; } failures[] = {
        {.language="en", .message="Could not load attempts. Try again."},
        {.language="ja", .message="挑戦回数を読み込めませんでした。もう一度お試しください。"},
        {.language="zh-TW", .message="排本次數讀取失敗，請重試。"},
        {.language="zh-CN", .message="排本次数读取失败，请重试"}};
    for (const auto &failure : failures) {
        scene.language.setLanguage(QString::fromLatin1(failure.language));
        QTRY_COMPARE(scene.item(QStringLiteral("floatingAttemptsError"))->property("text").toString(),
                     QString::fromUtf8(failure.message));
        QVERIFY(scene.grabAttempts(QStringLiteral("failure-") + QString::fromLatin1(failure.language)));
    }
    QVERIFY(scene.click(QStringLiteral("floatingAttemptsRetry")));
    QTRY_COMPARE(scene.backend.pending.size(), 1);
    QTRY_VERIFY(scene.item(QStringLiteral("floatingAttemptsLoading"), true));
    pending = scene.backend.pending.takeFirst();
    QVERIFY(pending);
    pending->succeed({{QStringLiteral("attempt_count"), 0}});
    QTRY_COMPARE(scene.item(QStringLiteral("floatingAttemptCount"))->property("text").toString(), QStringLiteral("0"));
    QVERIFY(scene.overlay()->attemptsKnown());
    QVERIFY(!scene.item(QStringLiteral("floatingAttemptsError"), true));
    QVERIFY(!scene.item(QStringLiteral("floatingAttemptsRetry"), true));
    QVERIFY(!scene.item(QStringLiteral("floatingAttemptsLoading"), true));
    QVERIFY(scene.grabAttempts(QStringLiteral("known-zero")));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayAttemptPeriodsTests::sinceStartCountsOnlyRunsInThisWindow()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(QStringLiteral("workbench"), false), qPrintable(scene.errors));
    const auto now = QDateTime::currentDateTimeUtc();
    QJsonArray runs = datedAttemptRuns();
    const QList<int> offsets{-3600, 0, 3600, -7200};
    for (int i = 0; i < runs.size(); ++i) {
        auto run = runs.at(i).toObject();
        const auto timestamp = now.addSecs(offsets.at(i)).toString(Qt::ISODateWithMs);
        for (const auto &key : {"matched_at_utc", "entered_at_utc", "ended_at_utc"})
            run.insert(QLatin1String(key), timestamp);
        runs[i] = run;
    }
    scene.backend.resetRuns(runs);
    QVERIFY(scene.showFloating());
    QTRY_COMPARE(scene.overlay()->attemptCount(), 4);
    const auto progress = scene.item(QStringLiteral("floatingAchievementProgress"))->property("text");
    QVERIFY(scene.click(QStringLiteral("floatingAttemptPeriod_sinceStart")));
    QTRY_COMPARE(scene.overlay()->attemptCount(), 1);
    verifyAttemptPeriodStatistics(scene, 1);
    QCOMPARE(scene.item(QStringLiteral("floatingAchievementProgress"))->property("text"), progress);
    QVERIFY(scene.grabAttempts(QStringLiteral("since-start")));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayAttemptPeriodsTests::attemptRangeRenderedEvidence_data()
{
    QTest::addColumn<QString>("style");
    QTest::addColumn<bool>("dark");
    QTest::addColumn<QString>("language");
    for (const auto &style : {QStringLiteral("classic"), QStringLiteral("eorzea"), QStringLiteral("harendotes")})
        for (bool dark : {false, true})
            for (const auto &language : {QStringLiteral("zh-CN"), QStringLiteral("en"), QStringLiteral("ja"), QStringLiteral("zh-TW")})
                QTest::newRow(qPrintable(style + (dark ? "-dark-" : "-light-") + language)) << style << dark << language;
}

void OverlayAttemptPeriodsTests::attemptRangeRenderedEvidence()
{
    QFETCH(QString, style);
    QFETCH(bool, dark);
    QFETCH(QString, language);
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(style, dark), qPrintable(scene.errors));
    scene.language.setLanguage(language);
    scene.overlay()->setGeometry(QRect(80, 80, 240, 560));
    QVERIFY(scene.showFloating());
    QTRY_COMPARE(scene.floating()->width(), 240);
    QTRY_VERIFY(scene.overlay()->attemptsKnown());
    QVERIFY(scene.click(QStringLiteral("floatingAttemptPeriod_sinceStart")));
    QTRY_COMPARE(scene.overlay()->attemptPeriod(), QStringLiteral("sinceStart"));
    const QVariantList periodOptions = scene.overlay()->attemptPeriodOptions();
    for (const QVariant &entry : periodOptions) {
        const QVariantMap period = entry.toMap();
        const QString name = QStringLiteral("floatingAttemptPeriod_") + period.value(QStringLiteral("key")).toString();
        QQuickItem *button = scene.item(name, true);
        QQuickItem *label = scene.item(name + QStringLiteral("Label"), true);
        QVERIFY(button && label);
        QTRY_VERIFY(button->width() > 0 && label->height() >= label->property("contentHeight").toReal());
        QVERIFY2(label->property("contentWidth").toReal() <= label->width() + 0.5, qPrintable(name));
        const QRectF bounds(button->mapToScene(QPointF()), button->size());
        QVERIFY2(QRectF(QPointF(), scene.floating()->size()).contains(bounds), qPrintable(name));
        QCOMPARE(button->property("text").toString(), period.value(QStringLiteral("title")).toString());
    }
    const QString prefix = QStringLiteral("240-%1-%2-%3").arg(style, dark ? QStringLiteral("dark") : QStringLiteral("light"), language);
    QVERIFY(scene.grabAttempts(prefix));
    // At the float's default width every period fits one line (English "Last 30 days" wrapped
    // in the 1.10.0 video).
    scene.floating()->resize(300, 560);
    QTRY_COMPARE(scene.floating()->contentItem()->width(), 300);
    const QVariantList widePeriodOptions = scene.overlay()->attemptPeriodOptions();
    for (const QVariant &entry : widePeriodOptions) {
        const QString name = QStringLiteral("floatingAttemptPeriod_")
                             + entry.toMap().value(QStringLiteral("key")).toString() + QStringLiteral("Label");
        QQuickItem *label = scene.item(name, true);
        QVERIFY(label);
        QTRY_VERIFY2(label->property("lineCount").toInt() == 1, qPrintable(label->property("text").toString()));
    }
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

MR_DESKTOP_TEST_SUITE(OverlayAttemptPeriods)
{
    // The threaded loop owns a competing GUI animation driver. Capture-only
    // basic rendering permits our manual clock; normal validation is unchanged.
    if (qEnvironmentVariableIsSet("MR_OVERLAY_CAPTURE_FRAMES"))
        qputenv("QSG_RENDER_LOOP", "basic");
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    OverlayAttemptPeriodsTests tests;
    const int result = QTest::qExec(&tests, argc, argv);
    return result;
}

#include "OverlayAttemptPeriodsTests.moc"
