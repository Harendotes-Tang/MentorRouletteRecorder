#include "DesktopTestRunner.h"
#include "StatisticsSceneFixture.h"
#include <QGuiApplication>
#include "AppSettings.h"
#include "BundledFonts.h"
#include "DisplayTimeZone.h"
#include "IBackend.h"
#include "StatisticsOverlayController.h"

#include <QDateTime>
#include <QFont>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QQuickStyle>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTimeZone>
#include <algorithm>
#include <memory>

namespace {
class RangeBackend final : public mr::IBackend
{
public:
    QString backendName() const override { return QStringLiteral("range-fixture"); }
    bool isConnected() const override { return connected; }
    mr::BackendReply *request(const QString &type, const QJsonObject &payload) override
    {
        auto *reply = new mr::BackendReply(QString::number(requests.size()), type, this);
        requests.append(payload);
        types.append(type);
        replies.append(reply);
        return reply;
    }
    void setConnected(bool value) { connected = value; Q_EMIT connectionChanged(); }
    bool connected = true;
    QList<QJsonObject> requests;
    QStringList types;
    QList<QPointer<mr::BackendReply>> replies;
};

QStringList legacyModules()
{
    return {QStringLiteral("progress"), QStringLiteral("current_duty"), QStringLiteral("elapsed"),
            QStringLiteral("dungeons"), QStringLiteral("jobs"), QStringLiteral("pending_work")};
}

void tick(mr::StatisticsOverlayController &overlay)
{
    auto *timer = overlay.findChild<QTimer *>(QStringLiteral("statisticsOverlayCalendarTimer"));
    QVERIFY(timer);
    QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
}
class StatisticsOverlayRangeTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase()
    {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
        QVERIFY(mr::registerBundledFonts());
        QGuiApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    }

    // Only the highest-ranked jobs that fit are displayed, even when the float is resized or locked.
    void showsPlayedJobsInOneRow()
    {
        registerSceneQmlTypes();
        QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence()));
        Scene scene;
        scene.backend.setCalibrationFixture(QStringLiteral("observing"));
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        scene.overlay()->setModules({QStringLiteral("jobs")});
        scene.overlay()->setGeometry(QRect(80, 80, 240, 380));
        scene.overlay()->setLabels(true);
        scene.backend.holdRows = true;
        QVERIFY(scene.showFloating());
        QTRY_VERIFY(!scene.backend.pendingRows.isEmpty());
        const auto job = [&scene](const QJsonValue &id, int attempts) {
            return QJsonObject{{QStringLiteral("job_id"), id},
                               {QStringLiteral("job_name"), scene.jobs.jobName(id.toVariant())},
                               {QStringLiteral("attempt_count"), attempts},
                               {QStringLiteral("completed_count"), attempts},
                               {QStringLiteral("role"), id.isNull() ? QStringLiteral("UNKNOWN") : QStringLiteral("TANK")}};
        };
        scene.backend.pendingRows.last()->succeed({
            {QStringLiteral("items"), QJsonArray{job(19, 13), job(21, 12), job(32, 11), job(37, 10), job(24, 9),
                                               job(28, 8), job(33, 7), job(20, 6), job(22, 5), job(23, 4),
                                               job(25, 3), job(QJsonValue::Null, 2)}}});
        auto *module = scene.item(QStringLiteral("floatingJobStatistics"), true);
        QVERIFY(module);
        QTRY_COMPARE(qmlList(module->property("columns")).size(), 4);
        const auto columns = qmlList(module->property("columns"));
        QCOMPARE(columns.at(0).toMap().value(QStringLiteral("job_id")).toInt(), 19);
        QCOMPARE(columns.at(0).toMap().value(QStringLiteral("count")).toInt(), 13);
        QCOMPARE(columns.last().toMap().value(QStringLiteral("job_id")).toInt(), 37);
        QCOMPARE(columns.last().toMap().value(QStringLiteral("count")).toInt(), 10);
        QCOMPARE(columns.at(0).toMap().value(QStringLiteral("share")).toDouble(), 13.0 / 90.0);
        auto *icon = scene.item(QStringLiteral("floatingJobIcon"), true);
        QVERIFY(icon);
        QCOMPARE(icon->property("jobId").toInt(), 19);
        QVERIFY(!scene.textItemsContaining(scene.jobs.jobName(19)).isEmpty());
        QVERIFY(!scene.textItemsContaining(scene.jobs.jobName(37)).isEmpty());
        QVERIFY(scene.textItemsContaining(scene.jobs.jobName(24)).isEmpty());
        auto *row = scene.item(QStringLiteral("floatingJobState"), true);
        QVERIFY(row);
        const auto fitsInOneRow = [row](int expected) {
            int count = 0;
            const auto columns = row->childItems();
            for (const auto *column : columns) {
                if (column->objectName() != QStringLiteral("floatingJobColumn"))
                    continue;
                if (column->y() != 0 || column->x() < 0 || column->x() + column->width() > row->width()
                    || column->height() > row->height())
                    return false;
                ++count;
            }
            return count == expected;
        };
        QTRY_COMPARE(scene.floating()->width(), 240);
        QTRY_VERIFY(fitsInOneRow(4));
        scene.overlay()->setLabels(false);
        QTRY_VERIFY(fitsInOneRow(7));
        QVERIFY(scene.textItemsContaining(scene.jobs.jobName(19)).isEmpty());
        scene.floating()->setWidth(320);
        QTRY_VERIFY(fitsInOneRow(10));
        const auto wider = qmlList(module->property("columns"));
        QCOMPARE(wider.last().toMap().value(QStringLiteral("job_id")).toInt(), 23);
        QVERIFY(scene.textItemsContaining(QString::fromUtf8("其余")).isEmpty());
        scene.overlay()->setLocked(true);
        QTRY_VERIFY(scene.overlay()->locked());
        QTRY_VERIFY(fitsInOneRow(10));
        QTRY_VERIFY(scene.item(QStringLiteral("floatingCalibrationProgress"), true));
        const auto calibrationCount = [&scene] {
            auto *count = scene.item(QStringLiteral("floatingCalibrationCount"), true);
            return count ? count->property("text").toString() : QString();
        };
        QTRY_COMPARE(calibrationCount(), QStringLiteral("1 / 4"));
        const QString evidenceDir = qEnvironmentVariable("MR_CALIBRATION_UI_EVIDENCE");
        if (!evidenceDir.isEmpty())
            QVERIFY(scene.floating()->grabWindow().save(QDir(evidenceDir).filePath(QStringLiteral("overlay-calibrating.png"))));
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    void periodPreferencesAndReset()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("overlay.ini"));
        {
            mr::AppSettings settings(path, nullptr);
            mr::StatisticsOverlayController overlay(&settings);
            QCOMPARE(overlay.attemptPeriod(), QStringLiteral("all"));
            QCOMPARE(overlay.attemptPeriodOptions().size(), 4);
            overlay.setAttemptPeriod(QStringLiteral("last7"));
            QCOMPARE(settings.statisticsOverlayAttemptPeriod(), QStringLiteral("last7"));
        }
        {
            mr::AppSettings settings(path, nullptr);
            mr::StatisticsOverlayController overlay(&settings);
            QCOMPARE(overlay.attemptPeriod(), QStringLiteral("last7"));
            overlay.reset();
            QCOMPARE(overlay.attemptPeriod(), QStringLiteral("all"));
            settings.setStatisticsOverlayAttemptPeriod(QStringLiteral("today"));
        }
        {
            mr::AppSettings settings(path, nullptr);
            mr::StatisticsOverlayController upgraded(&settings);
            QCOMPARE(upgraded.attemptPeriod(), QStringLiteral("sinceStart"));
            QCOMPARE(settings.statisticsOverlayAttemptPeriod(), QStringLiteral("sinceStart"));
            settings.setStatisticsOverlayAttemptPeriod(QStringLiteral("corrupt"));
        }
        mr::AppSettings settings(path, nullptr);
        mr::StatisticsOverlayController invalid(&settings);
        QCOMPARE(invalid.attemptPeriod(), QStringLiteral("all"));
    }

    void legacySelectionMigration_data()
    {
        QTest::addColumn<QStringList>("enabled");
        QTest::addColumn<bool>("gainsAttempts");
        QTest::newRow("complete") << legacyModules() << true;
        QTest::newRow("subset") << QStringList{QStringLiteral("jobs"), QStringLiteral("progress")} << false;
        QTest::newRow("empty") << QStringList{} << false;
    }
    void legacySelectionMigration()
    {
        QFETCH(QStringList, enabled);
        QFETCH(bool, gainsAttempts);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        mr::AppSettings settings(directory.filePath(QStringLiteral("overlay.ini")), nullptr);
        QStringList order = legacyModules();
        std::ranges::reverse(order);
        settings.setStatisticsOverlayModules(enabled);
        settings.setStatisticsOverlayModuleOrder(order);
        {
            mr::StatisticsOverlayController overlay(&settings);
            QCOMPARE(overlay.modules().contains(QStringLiteral("attempts")), gainsAttempts);
            QVERIFY(!overlay.modules().contains(QStringLiteral("duty_notes")));
            const QVariantList rows = overlay.moduleRows();
            QCOMPARE(rows.first().toMap().value(QStringLiteral("key")).toString(), QStringLiteral("attempts"));
            QStringList actual;
            const QVariantList laterRows = rows.mid(1);
            for (const QVariant &row : laterRows)
                actual.append(row.toMap().value(QStringLiteral("key")).toString());
            QCOMPARE(actual, order + QStringList{QStringLiteral("duty_notes")});
            if (gainsAttempts)
                overlay.toggleModule(QStringLiteral("attempts"));
        }
        // Once migrated, explicitly disabling only the new module stays disabled.
        mr::StatisticsOverlayController reopened(&settings);
        QVERIFY(!reopened.modules().contains(QStringLiteral("attempts")));
    }

    void localCalendarBoundaries_data()
    {
        QTest::addColumn<QString>("period");
        QTest::addColumn<QDate>("today");
        QTest::addColumn<QByteArray>("zoneId");
        QTest::addColumn<QString>("first");
        QTest::addColumn<QString>("from");
        QTest::addColumn<QString>("to");
        QTest::newRow("week-with-23-hour-day") << QStringLiteral("last7") << QDate(2026, 3, 8) << QByteArray("America/New_York")
            << QStringLiteral("2026-03-02") << QStringLiteral("2026-03-02T05:00:00.000Z") << QStringLiteral("2026-03-09T03:59:59.999Z");
        QTest::newRow("week-with-25-hour-day") << QStringLiteral("last7") << QDate(2026, 11, 1) << QByteArray("America/New_York")
            << QStringLiteral("2026-10-26") << QStringLiteral("2026-10-26T04:00:00.000Z") << QStringLiteral("2026-11-02T04:59:59.999Z");
        QTest::newRow("seven-cross-month") << QStringLiteral("last7") << QDate(2026, 3, 3) << QByteArray("Asia/Singapore")
            << QStringLiteral("2026-02-25") << QStringLiteral("2026-02-24T16:00:00.000Z") << QStringLiteral("2026-03-03T15:59:59.999Z");
        QTest::newRow("thirty-cross-year") << QStringLiteral("last30") << QDate(2026, 1, 2) << QByteArray("Asia/Singapore")
            << QStringLiteral("2025-12-04") << QStringLiteral("2025-12-03T16:00:00.000Z") << QStringLiteral("2026-01-02T15:59:59.999Z");
    }
    void localCalendarBoundaries()
    {
        QFETCH(QString, period);
        QFETCH(QDate, today);
        QFETCH(QByteArray, zoneId);
        QFETCH(QString, first);
        QFETCH(QString, from);
        QFETCH(QString, to);
        const QTimeZone zone(zoneId);
        QVERIFY(zone.isValid());
        const QDateTime now(today, QTime(12, 0), zone);
        const auto filter = mr::StatisticsOverlayController::attemptFilter(period, now, now.toUTC());
        QCOMPARE(filter.value(QStringLiteral("date_field")).toString(), QStringLiteral("history_date"));
        QCOMPARE(filter.value(QStringLiteral("from_utc")).toString(), from);
        QCOMPARE(filter.value(QStringLiteral("to_utc")).toString(), to);
        // The paired day literals keep source-date-only imports on their own history day.
        QCOMPARE(filter.value(QStringLiteral("history_from_day")).toString(), first);
        QCOMPARE(filter.value(QStringLiteral("history_to_day")).toString(), today.toString(Qt::ISODate));
        QVERIFY(mr::StatisticsOverlayController::attemptFilter(QStringLiteral("all"), now, now.toUTC()).isEmpty());
    }

    void independentRepliesFailureAndLifecycle()
    {
        RangeBackend backend;
        mr::StatisticsOverlayController overlay(nullptr);
        overlay.setModules({QStringLiteral("attempts")});
        overlay.setBackend(&backend);
        overlay.refreshAttempts();
        QCOMPARE(backend.requests.size(), 0);
        overlay.show();
        QCOMPARE(backend.requests.size(), 1);
        QVERIFY(backend.requests.first().value(QStringLiteral("filter")).toObject().isEmpty());
        QVERIFY(overlay.attemptsLoading());
        QVERIFY(!overlay.attemptsKnown());
        overlay.setAttemptPeriod(QStringLiteral("last7"));
        QCOMPARE(backend.requests.size(), 2);
        backend.replies.at(1)->succeed({{QStringLiteral("attempt_count"), 0}, {QStringLiteral("achievement_progress"), 987}});
        QVERIFY(overlay.attemptsKnown());
        QCOMPARE(overlay.attemptCount(), 0);
        QVERIFY(!overlay.attemptsLoading());
        backend.replies.at(0)->succeed({{QStringLiteral("attempt_count"), 100}});
        QCOMPARE(overlay.attemptCount(), 0);
        overlay.refreshAttempts();
        backend.replies.last()->fail(QStringLiteral("ERR_TEST"), QStringLiteral("fixture"));
        QVERIFY(!overlay.attemptsKnown());
        QVERIFY(!overlay.attemptsLoading());
        QVERIFY(!overlay.attemptsError().isEmpty());
        overlay.refreshAttempts();
        QVERIFY(overlay.attemptsError().isEmpty());
        backend.replies.last()->succeed({{QStringLiteral("attempt_count"), 7}});
        QCOMPARE(overlay.attemptCount(), 7);
        overlay.refreshAttempts();
        auto *late = backend.replies.last().data();
        overlay.hide();
        late->succeed({{QStringLiteral("attempt_count"), 999}});
        QVERIFY(!overlay.attemptsKnown());
        const qsizetype hiddenRequests = backend.requests.size();
        overlay.refreshAttempts();
        QCOMPARE(backend.requests.size(), hiddenRequests);
        overlay.show();
        overlay.setForm(QStringLiteral("mini"));
        const qsizetype miniRequests = backend.requests.size();
        overlay.refreshAttempts();
        QCOMPARE(backend.requests.size(), miniRequests);
        overlay.setForm(QStringLiteral("full"));
        QCOMPARE(backend.requests.size(), miniRequests + 1);
        overlay.toggleModule(QStringLiteral("attempts"));
        const qsizetype disabledRequests = backend.requests.size();
        overlay.refreshAttempts();
        QCOMPARE(backend.requests.size(), disabledRequests);
        overlay.toggleModule(QStringLiteral("attempts"));
        QCOMPARE(backend.requests.size(), disabledRequests + 1);
    }

    // A dashboard refresh during a run re-reads the count. The figure on the float
    // stays until the new one arrives instead of blanking to 「—」 with a 「读取中…」
    // line; another period or region is another figure and is read afresh (review I2-4).
    void refreshKeepsTheKnownCountUntilTheNewOneArrives()
    {
        RangeBackend backend;
        mr::StatisticsOverlayController overlay(nullptr);
        overlay.setModules({QStringLiteral("attempts")});
        overlay.setBackend(&backend);
        overlay.show();
        backend.replies.last()->succeed({{QStringLiteral("attempt_count"), 5}});
        QVERIFY(overlay.attemptsKnown());
        overlay.refreshAttempts();
        QCOMPARE(backend.requests.size(), 2);
        QVERIFY(overlay.attemptsKnown());
        QVERIFY(!overlay.attemptsLoading());
        QCOMPARE(overlay.attemptCount(), 5);
        backend.replies.last()->succeed({{QStringLiteral("attempt_count"), 6}});
        QVERIFY(overlay.attemptsKnown());
        QCOMPARE(overlay.attemptCount(), 6);
        overlay.setRecordRegion(QStringLiteral("TC"));
        QVERIFY(!overlay.attemptsKnown());
        QVERIFY(overlay.attemptsLoading());
        backend.replies.last()->succeed({{QStringLiteral("attempt_count"), 2}});
        QCOMPARE(overlay.attemptCount(), 2);
        overlay.setAttemptPeriod(QStringLiteral("last7"));
        QVERIFY(!overlay.attemptsKnown());
        QVERIFY(overlay.attemptsLoading());
    }

    void malformedBackendAndDestruction()
    {
        auto backend = std::make_unique<RangeBackend>();
        mr::StatisticsOverlayController overlay(nullptr);
        overlay.setModules({QStringLiteral("attempts")});
        overlay.setBackend(backend.get());
        overlay.show();
        backend->replies.last()->succeed({});
        QVERIFY(!overlay.attemptsKnown());
        QVERIFY(!overlay.attemptsError().isEmpty());
        overlay.refreshAttempts();
        backend->replies.last()->succeed({{QStringLiteral("attempt_count"), -1}});
        QVERIFY(!overlay.attemptsKnown());
        overlay.refreshAttempts();
        backend->replies.last()->succeed({{QStringLiteral("attempt_count"), 1.25}});
        QVERIFY(!overlay.attemptsKnown());
        backend->setConnected(false);
        QVERIFY(!overlay.attemptsLoading());
        backend->setConnected(true);
        QVERIFY(overlay.attemptsLoading());
        backend.reset();
        QVERIFY(!overlay.attemptsLoading());
        QVERIFY(!overlay.attemptsKnown());
        QVERIFY(!overlay.attemptsError().isEmpty());
        overlay.refreshAttempts();
    }

    void sinceStartSurvivesMidnightAndReconnectionButNotRestart()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        mr::AppSettings settings(directory.filePath(QStringLiteral("overlay.ini")), nullptr);
        RangeBackend backend;
        const QDateTime start(QDate(2026, 12, 23), QTime(23, 0, 0, 123), QTimeZone("Asia/Shanghai"));
        QDateTime now = start.addSecs(60);
        const auto clock = [&now] { return now; };
        const auto checkRange = [&backend, &now](const QString &from) {
            const QJsonObject expected{{"date_field", "history_date"}, {"from_utc", from},
                                       {"to_utc", now.toUTC().toString(Qt::ISODateWithMs)}, {"region", "CN"}};
            QVERIFY(backend.requests.size() >= 3);
            const auto recent = backend.requests.last(3);
            for (const auto &request : recent)
                QCOMPARE(request.value(QStringLiteral("filter")).toObject(), expected);
        };
        const QString first = QStringLiteral("2026-12-23T15:00:00.123Z");
        {
            mr::StatisticsOverlayController overlay(&settings, nullptr, clock, start.toUTC());
            overlay.setRecordRegion(QStringLiteral("CN"));
            overlay.setBackend(&backend);
            overlay.setAttemptPeriod(QStringLiteral("sinceStart"));
            overlay.show();
            QCOMPARE(backend.replies.size(), 3);
            checkRange(first);
            const QJsonObject empty{{"items", QJsonArray{}}, {"page_info", QJsonObject{{"total", 0}}}};
            backend.replies.at(0)->succeed(empty);
            backend.replies.at(1)->succeed(empty);
            backend.replies.at(2)->succeed({{"attempt_count", 0}});
            now = start.addSecs(7200);
            tick(overlay);
            checkRange(first);
            QVERIFY(overlay.attemptsKnown());
            QVERIFY(!overlay.dungeons()->isLoading());
            QVERIFY(!overlay.jobs()->isLoading());
            overlay.hide();
            now = now.addSecs(10).toTimeZone(QTimeZone("America/New_York"));
            overlay.show();
            checkRange(first);
            backend.setConnected(false);
            now = now.addSecs(30);
            backend.setConnected(true);
            checkRange(first);
            overlay.setAttemptPeriod(QStringLiteral("last7"));
            now = now.addSecs(60);
            overlay.setAttemptPeriod(QStringLiteral("sinceStart"));
            checkRange(first);
        }
        const auto nextStart = now.toUTC();
        mr::StatisticsOverlayController restarted(&settings, nullptr, clock);
        QCOMPARE(restarted.attemptPeriod(), QStringLiteral("sinceStart"));
        restarted.setRecordRegion(QStringLiteral("CN"));
        restarted.setBackend(&backend);
        now = now.addSecs(120);
        restarted.show();
        checkRange(nextStart.toString(Qt::ISODateWithMs));
    }

    void dateAndTimeZoneRefreshOnlyWhileApplicable()
    {
        QDateTime now(QDate(2026, 10, 21), QTime(23, 59), QTimeZone("Asia/Singapore"));
        RangeBackend backend;
        mr::StatisticsOverlayController overlay(nullptr, nullptr, [&now] { return now; });
        overlay.setModules({QStringLiteral("attempts")});
        overlay.setBackend(&backend);
        overlay.setAttemptPeriod(QStringLiteral("last7"));
        overlay.show();
        QCOMPARE(backend.requests.size(), 1);
        tick(overlay);
        QCOMPARE(backend.requests.size(), 1);
        now = now.addSecs(120);
        tick(overlay);
        QCOMPARE(backend.requests.size(), 2);
        QCOMPARE(backend.requests.last().value(QStringLiteral("filter")).toObject()
                     .value(QStringLiteral("history_from_day")).toString(), QStringLiteral("2026-10-16"));
        now = now.toTimeZone(QTimeZone("America/New_York"));
        tick(overlay);
        QCOMPARE(backend.requests.size(), 3);
        overlay.hide();
        now = now.addDays(1);
        tick(overlay);
        QCOMPARE(backend.requests.size(), 3);
        overlay.show();
        QCOMPARE(backend.requests.size(), 4);
    }

    // The last seven days end on the current day of the chosen zone. At 2026-11-20T16:30:00Z that is the
    // 21st in Tokyo and the 20th in New York, and a change of zone asks again at once.
    void lastWeekFollowsTheDisplayTimeZone()
    {
        const auto restore = qScopeGuard([] { mr::DisplayTimeZone::set(QString()); });
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        QCOMPARE(mr::DisplayTimeZone::now().timeZone().id(), QByteArray("Asia/Tokyo"));
        const QDateTime instant(QDate(2026, 11, 20), QTime(16, 30), QTimeZone::UTC);
        RangeBackend backend;
        // The default clock with the instant pinned: now, in the zone in force.
        mr::StatisticsOverlayController overlay(nullptr, nullptr, [&instant] {
            return mr::DisplayTimeZone::toDisplay(instant);
        });
        overlay.setModules({QStringLiteral("attempts")});
        overlay.setBackend(&backend);
        overlay.setAttemptPeriod(QStringLiteral("last7"));
        overlay.show();
        QCOMPARE(backend.requests.size(), 1);
        const auto filter = [&backend] { return backend.requests.last().value(QStringLiteral("filter")).toObject(); };
        QCOMPARE(filter().value(QStringLiteral("history_from_day")).toString(), QStringLiteral("2026-11-15"));
        QCOMPARE(filter().value(QStringLiteral("from_utc")).toString(), QStringLiteral("2026-11-14T15:00:00.000Z"));
        QCOMPARE(filter().value(QStringLiteral("to_utc")).toString(), QStringLiteral("2026-11-21T14:59:59.999Z"));
        mr::DisplayTimeZone::set(QStringLiteral("America/New_York"));
        QCOMPARE(backend.requests.size(), 2);
        QCOMPARE(filter().value(QStringLiteral("history_from_day")).toString(), QStringLiteral("2026-11-14"));
        QCOMPARE(filter().value(QStringLiteral("from_utc")).toString(), QStringLiteral("2026-11-14T05:00:00.000Z"));
        QCOMPARE(filter().value(QStringLiteral("to_utc")).toString(), QStringLiteral("2026-11-21T04:59:59.999Z"));
    }

    void periodModelsShareFiltersAndRejectLateReplies()
    {
        RangeBackend backend;
        QDateTime now(QDate(2026, 10, 22), QTime(12, 0), QTimeZone("Asia/Singapore"));
        mr::StatisticsOverlayController overlay(nullptr, nullptr, [&now] { return now; });
        overlay.setBackend(&backend);
        overlay.show();
        QCOMPARE(backend.requests.size(), 3);
        const auto rows = [](int count) {
            return QJsonObject::fromVariantMap({{QStringLiteral("items"), QVariantList{QVariantMap{
                {QStringLiteral("content_id"), 1}, {QStringLiteral("duty_name"), QStringLiteral("fixture")},
                {QStringLiteral("job_id"), 19}, {QStringLiteral("attempt_count"), count},
                {QStringLiteral("completed_count"), count}}}},
                {QStringLiteral("page_info"), QVariantMap{{QStringLiteral("total"), 1},
                    {QStringLiteral("page"), 1}, {QStringLiteral("page_size"), 200}}}});
        };
        const QStringList types{QStringLiteral("GetDungeonStats"), QStringLiteral("GetJobStats"), QStringLiteral("GetDashboardStats")};
        for (const auto &period : {QStringLiteral("sinceStart"), QStringLiteral("last7"), QStringLiteral("last30"), QStringLiteral("all")}) {
            const qsizetype first = backend.requests.size();
            overlay.setAttemptPeriod(period);
            QCOMPARE(backend.requests.size(), first + 3);
            const auto filter = mr::StatisticsOverlayController::attemptFilter(period, now, now.toUTC());
            for (int i = 0; i < 3; ++i) {
                QCOMPARE(backend.types.at(first + i), types.at(i));
                QCOMPARE(backend.requests.at(first + i).value(QStringLiteral("filter")).toObject(), filter);
            }
        }
        const qsizetype last = backend.requests.size() - 3;
        backend.replies.at(last)->succeed(rows(8));
        backend.replies.at(last + 1)->succeed(rows(8));
        backend.replies.at(last + 2)->succeed({{QStringLiteral("attempt_count"), 8}});
        QCOMPARE(overlay.dungeons()->totalAttemptCount(), 8);
        QCOMPARE(overlay.jobs()->totalAttemptCount(), 8);
        backend.replies.at(0)->succeed(rows(99));
        backend.replies.at(1)->fail(QStringLiteral("OLD"), QStringLiteral("old"));
        QCOMPARE(overlay.dungeons()->totalAttemptCount(), 8);
        QCOMPARE(overlay.jobs()->totalAttemptCount(), 8);
        QVERIFY(overlay.jobs()->loadError().isEmpty());

        overlay.setModules({QStringLiteral("dungeons"), QStringLiteral("jobs")});
        QVERIFY(overlay.hasPeriodStatistics());
        const qsizetype pending = backend.requests.size() - 2;
        overlay.hide();
        backend.replies.at(pending)->succeed(rows(77));
        backend.replies.at(pending + 1)->succeed(rows(77));
        QCOMPARE(overlay.dungeons()->totalAttemptCount(), 8);
        QCOMPARE(overlay.jobs()->totalAttemptCount(), 8);
        const qsizetype hidden = backend.requests.size();
        tick(overlay);
        QCOMPARE(backend.requests.size(), hidden);
        overlay.show();
        QCOMPARE(backend.requests.size(), hidden + 2);
        now = now.addDays(1);
        tick(overlay);
        QCOMPARE(backend.requests.size(), hidden + 4);
        overlay.setModules({QStringLiteral("jobs")});
        const qsizetype onlyJobs = backend.requests.size();
        overlay.refreshAttempts();
        QCOMPARE(backend.requests.size(), onlyJobs + 1);
        QCOMPARE(backend.types.last(), QStringLiteral("GetJobStats"));
        backend.replies.last()->fail(QStringLiteral("ERR_TEST"), QStringLiteral("current failure"));
        QVERIFY(!overlay.jobs()->loadError().isEmpty());
        QCOMPARE(overlay.jobs()->rowCount(), 0);
        overlay.setModules({QStringLiteral("progress")});
        QVERIFY(!overlay.hasPeriodStatistics());
        const qsizetype stopped = backend.requests.size();
        overlay.refreshAttempts();
        tick(overlay);
        QCOMPARE(backend.requests.size(), stopped);
    }
};
} // namespace

MR_DESKTOP_QTEST_SUITE(StatisticsOverlayRange, StatisticsOverlayRangeTests, QGuiApplication)
#include "StatisticsOverlayRangeTests.moc"
