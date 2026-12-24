// ---------------------------------------------------------------------------
// 显示时区 (设置 › 通用): the zone record times are shown and typed in.
//
// What it pins:
//   * with a zone chosen, a UTC instant is shown as that zone's wall clock,
//     whatever the machine's own zone; switching the setting re-formats, and
//     an id Qt does not know falls back to the system and is stored as "";
//   * the setting persists, and an unknown id in the file is dropped on load;
//   * across a daylight-saving change (America/New_York) both sides show the
//     right wall clock and offset;
//   * the offered list comes from one place, keeps to ids this machine knows
//     and is ordered by offset;
//   * the settings row lists 跟随系统 first, stores the id chosen, names the
//     zone in force under the row, and a binding that formats through
//     Runtime.fmt re-renders without a restart;
//   * the Collector is told the zone (SetDisplayTimeZone) on every connection
//     and on every change, a Collector older than the message is ignored, and
//     once it acknowledges a change the history list and its calendar of days
//     are read again; a refusal is told apart from attempts nobody answered, and
//     while following the computer a changed computer zone is sent again when the
//     app becomes active;
//   * a date range already applied on the history page keeps its picked days
//     and takes the new zone's bounds for them.
// The machine's zone is never changed; every test leaves DisplayTimeZone on
// the system (the suites of one executable share the process).
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "ControlledWorkflowBackend.h"
#include "EditRunDialogFixture.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "DisplayTimeZone.h"
#include "Formatters.h"
#include "HistoryController.h"
#include "IBackend.h"
#include "JobCatalog.h"
#include "MockBackend.h"
#include "ReflectionLibraryController.h"
#include "RoleCatalog.h"
#include "RunFormValidator.h"
#include "RunListModel.h"
#include "StatisticsController.h"
#include "TtsService.h"
#include "workflows/DisplayTimeZoneSync.h"

#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSettings>
#include <QSignalBlocker>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QTest>
#include <QTimeZone>

#include <algorithm>
#include <limits>
#include <memory>
#include <utility>

namespace {

constexpr auto kInstant = "2026-11-20T16:30:00.000Z";

using mrtest::findVisualItem;

QString systemWallClock(const char *utc)
{
    return QDateTime::fromString(QString::fromLatin1(utc), Qt::ISODateWithMs)
        .toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

/// 设置 › 通用 on the deterministic backend, with a probe that formats one
/// instant through Runtime.fmt the way every page does.
struct SettingsScene
{
    QTemporaryDir directory;
    std::unique_ptr<mr::MockBackend> backend = std::make_unique<mr::MockBackend>();
    std::unique_ptr<mr::AppSettings> settings;
    std::unique_ptr<mr::AppController> app;
    std::unique_ptr<mr::Formatters> formatters;
    std::unique_ptr<mr::JobCatalog> jobs;
    std::unique_ptr<mr::RoleCatalog> roles;
    std::unique_ptr<QQmlEngine> engine;
    std::unique_ptr<QObject> root;

    ~SettingsScene()
    {
        root.reset();
        engine.reset();
        app.reset();
    }

    bool open()
    {
        settings = std::make_unique<mr::AppSettings>(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
        app = std::make_unique<mr::AppController>(backend.get(), settings.get());
        formatters = std::make_unique<mr::Formatters>();
        jobs = std::make_unique<mr::JobCatalog>();
        roles = std::make_unique<mr::RoleCatalog>();
        engine = std::make_unique<QQmlEngine>();
        auto *context = engine->rootContext();
        context->setContextProperty(QStringLiteral("App"), app.get());
        context->setContextProperty(QStringLiteral("Fmt"), formatters.get());
        context->setContextProperty(QStringLiteral("Jobs"), jobs.get());
        context->setContextProperty(QStringLiteral("Roles"), roles.get());
        context->setContextProperty(QStringLiteral("Settings"), settings.get());
        context->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QQmlComponent component(engine.get());
        component.setData(QStringLiteral(R"(import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder
ApplicationWindow {
    width: 1100; height: 900; visible: true
    color: Theme.surface
    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        Text { objectName: "timeProbe"; text: Runtime.fmt.localDateTime("%1") }
        SettingsGeneralTab { objectName: "scenePage"; Layout.fillWidth: true; Layout.fillHeight: true }
    }
})").arg(QLatin1String(kInstant)).toUtf8(), QUrl());
        root.reset(component.create());
        if (!root) {
            qWarning("%s", qPrintable(component.errorString()));
            return false;
        }
        return item(QStringLiteral("scenePage")) != nullptr;
    }

    QQuickItem *item(const QString &name) const
    {
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        return window ? findVisualItem(window->contentItem(), name) : nullptr;
    }
};

/// A Collector connection the test opens and closes. SetDisplayTimeZone is
/// answered on the next turn of the event loop with the zone it was sent, or -
/// as a Collector older than the message does - refused with
/// ipc.unknown_message_type. Nothing else is ever answered.
class ZoneBackend final : public mr::IBackend
{
public:
    bool connected = false;
    bool olderCollector = false;
    /// The next this many requests fail: ERR_INTERNAL as the client's own deadline
    /// (a transport failure), any other code as the Collector's refusal.
    int failuresLeft = 0;
    QString failureCode = QStringLiteral("ERR_INTERNAL");
    QList<QJsonValue> sent;
    QJsonObject historyQuery;
    QJsonObject reflectionQuery;

    QString backendName() const override { return QStringLiteral("zone-backend"); }
    bool isConnected() const override { return connected; }
    void setConnected(bool value)
    {
        connected = value;
        Q_EMIT connectionChanged();
    }
    mr::BackendReply *request(const QString &messageType, const QJsonObject &payload) override
    {
        auto *reply = new mr::BackendReply(QStringLiteral("zone"), messageType, this);
        if (messageType == QLatin1String("QueryRuns")) {
            const auto filter = payload.value(QStringLiteral("filter")).toObject();
            if (filter.value(QStringLiteral("with_reflection")).toBool())
                reflectionQuery = filter;
            else
                historyQuery = filter;
        }
        if (messageType != QLatin1String("SetDisplayTimeZone"))
            return reply;
        sent.append(payload.value(QStringLiteral("time_zone")));
        const QJsonValue zone = payload.value(QStringLiteral("time_zone"));
        const bool refuse = olderCollector;
        const bool failing = !refuse && failuresLeft > 0;
        if (failing)
            --failuresLeft;
        const QString code = failureCode;
        QTimer::singleShot(0, reply, [reply, zone, refuse, failing, code] {
            if (refuse) {
                reply->fail(QStringLiteral("ERR_BAD_REQUEST"), QStringLiteral("unknown"), {},
                            QJsonObject{{QStringLiteral("key"), QStringLiteral("ipc.unknown_message_type")}});
            } else if (failing && code == QLatin1String("ERR_INTERNAL")) {
                reply->failTransport(code, QStringLiteral("timed out"));
            } else if (failing) {
                reply->fail(code, QStringLiteral("refused"));
            } else {
                reply->succeed({{QStringLiteral("time_zone"), zone},
                                {QStringLiteral("utc_offset_minutes"), 0}});
            }
        });
        return reply;
    }
};

/// The offline backend, counting what the Desktop asks for.
class CountingBackend final : public mr::MockBackend
{
public:
    QHash<QString, int> counts;
    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        counts[type] += 1;
        return MockBackend::request(type, payload);
    }
};

/// The offline backend whose Collector refuses every chosen 显示时区 (ERR_BAD_REQUEST), as one
/// whose zone data lacks the id does; following the computer (null) is accepted.
class RefusingZoneBackend final : public mr::MockBackend
{
public:
    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        if (type != QLatin1String("SetDisplayTimeZone") || payload.value(QStringLiteral("time_zone")).isNull())
            return MockBackend::request(type, payload);
        auto *reply = new mr::BackendReply(QStringLiteral("refused-zone"), type, this);
        QTimer::singleShot(0, reply, [reply] {
            reply->fail(QStringLiteral("ERR_BAD_REQUEST"), QStringLiteral("unknown zone"));
        });
        return reply;
    }
};

class DisplayTimeZoneTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerShippingQml());
        for (const char *zone : {"Asia/Taipei", "Asia/Tokyo", "America/New_York"})
            QVERIFY2(QTimeZone(zone).isValid(), zone);
    }

    void cleanup()
    {
        mr::DisplayTimeZone::set(QString());
        QVERIFY(mr::DisplayTimeZone::followsSystem());
    }

    void formattersFollowTheChosenZone()
    {
        QTemporaryDir directory;
        mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
        QSignalSpy changed(mr::DisplayTimeZone::notifier(), &mr::DisplayTimeZone::changed);
        QSignalSpy settingChanged(&settings, &mr::AppSettings::displayTimeZoneChanged);

        QCOMPARE(mr::Formatters::localDateTime(QLatin1String(kInstant)), systemWallClock(kInstant));
        settings.setDisplayTimeZone(QStringLiteral("Asia/Taipei"));
        QCOMPARE(settings.displayTimeZone(), QStringLiteral("Asia/Taipei"));
        QCOMPARE(mr::DisplayTimeZone::id(), QStringLiteral("Asia/Taipei"));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(settingChanged.count(), 1);
        QCOMPARE(mr::Formatters::localDateTime(QLatin1String(kInstant)), QStringLiteral("2026-11-21 00:30:00"));
        QCOMPARE(mr::Formatters::localDate(QLatin1String(kInstant)), QStringLiteral("2026-11-21"));
        QCOMPARE(mr::Formatters::localTime(QLatin1String(kInstant)), QStringLiteral("00:30:00"));
        QCOMPARE(mr::Formatters::localFormat(QLatin1String(kInstant), QStringLiteral("MM-dd HH:mm")),
                 QStringLiteral("11-21 00:30"));
        QCOMPARE(mr::Formatters::localFormat(QStringLiteral("not a time"), QStringLiteral("HH:mm")), QString());
        QCOMPARE(mr::Formatters::localUtcOffset(QLatin1String(kInstant)), QStringLiteral("UTC+08:00"));
        QCOMPARE(mr::Formatters::dateWithWeekday(QLatin1String(kInstant)).left(10), QStringLiteral("2026-11-21"));

        settings.setDisplayTimeZone(QStringLiteral("America/New_York"));
        QCOMPARE(changed.count(), 2);
        QCOMPARE(mr::Formatters::localDateTime(QLatin1String(kInstant)), QStringLiteral("2026-11-20 11:30:00"));

        // Not a zone Qt knows: the system's, and nothing kept.
        settings.setDisplayTimeZone(QStringLiteral("Mars/Olympus_Mons"));
        QCOMPARE(settings.displayTimeZone(), QString());
        QVERIFY(mr::DisplayTimeZone::followsSystem());
        QCOMPARE(mr::Formatters::localDateTime(QLatin1String(kInstant)), systemWallClock(kInstant));
        QVERIFY(!QSettings(settings.instanceFilePath(), QSettings::IniFormat)
                     .contains(QStringLiteral("general/displayTimeZone")));
        mr::DisplayTimeZone::set(QStringLiteral("Mars/Olympus_Mons"));
        QVERIFY(mr::DisplayTimeZone::followsSystem());
        QCOMPARE(mr::DisplayTimeZone::normalized(QStringLiteral("  Asia/Tokyo ")), QStringLiteral("Asia/Tokyo"));
    }

    // Review 2026-12-16 A: the time of a record was written four ways. The 导随心得 card cut any
    // source text at ten characters (2026/10/8 18:00 became 2026/10/8 1), the history page showed
    // a dash for a source time with its clock. One rule now names it on every page.
    void aRunsTimeIsNamedOneWay()
    {
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Taipei"));
        const auto time = [](const QVariantMap &run, bool withTime) {
            const QVariantMap answer = mr::Formatters::runTime(run, withTime);
            return QStringList{answer.value(QStringLiteral("text")).toString(),
                               answer.value(QStringLiteral("source")).toBool() ? QStringLiteral("source") : QString()};
        };
        const auto source = [](const QVariantMap &metadata) {
            return QVariantMap{{QStringLiteral("import_metadata"), metadata}};
        };
        // Played: the match, else the entry, else the end, in the display zone.
        QVariantMap played{{QStringLiteral("matched_at_utc"), QStringLiteral("not a time")},
                           {QStringLiteral("entered_at_utc"), QLatin1String(kInstant)},
                           {QStringLiteral("import_metadata"),
                            QVariantMap{{QStringLiteral("source_recorded_at"), QStringLiteral("1999-01-01")}}}};
        QCOMPARE(time(played, false), (QStringList{QStringLiteral("2026-11-21"), QString()}));
        QCOMPARE(time(played, true), (QStringList{QStringLiteral("2026-11-21 00:30:00"), QString()}));
        // The source site's instant, in the display zone.
        const QVariantMap utc = source({{QStringLiteral("source_recorded_at_utc"), QLatin1String(kInstant)},
                                        {QStringLiteral("source_recorded_at"), QStringLiteral("2026/11/20 16:30")}});
        QCOMPARE(time(utc, false), (QStringList{QStringLiteral("2026-11-21"), QStringLiteral("source")}));
        QCOMPARE(time(utc, true), (QStringList{QStringLiteral("2026-11-21 00:30:00"), QStringLiteral("source")}));
        // The source's own text: its day as the Collector sorts it, or the text as written.
        for (const QString &text : {QStringLiteral("2026/10/8 18:00"), QStringLiteral("2026-10-08"),
                                    QStringLiteral("2026.10.8"), QStringLiteral(" 2026-10-08 18:44:29 ")}) {
            QCOMPARE(time(source({{QStringLiteral("source_recorded_at"), text}}), false),
                     (QStringList{QStringLiteral("2026-10-08"), QStringLiteral("source")}));
            QCOMPARE(time(source({{QStringLiteral("source_recorded_at"), text}}), true),
                     (QStringList{text.trimmed(), QStringLiteral("source")}));
        }
        // No day in it, or none at all: no day to show.
        for (const QString &text : {QStringLiteral("昨天晚上"), QStringLiteral("2026/13/40"), QStringLiteral("2026/10/811")})
            QCOMPARE(time(source({{QStringLiteral("source_recorded_at"), text}}), false), (QStringList{QString(), QString()}));
        QCOMPARE(time({}, true), (QStringList{QString(), QString()}));
    }

    void theChoiceIsKeptAndAnUnknownStoredIdIsDropped()
    {
        QTemporaryDir directory;
        const QString path = directory.filePath(QStringLiteral("desktop.ini"));
        {
            mr::AppSettings settings(path, nullptr);
            QCOMPARE(settings.displayTimeZone(), QString());
            settings.setDisplayTimeZone(QStringLiteral("Asia/Tokyo"));
        }
        mr::DisplayTimeZone::set(QString());
        {
            // Reading the file never puts the zone in force: main() does that once.
            mr::AppSettings reopened(path, nullptr);
            QCOMPARE(reopened.displayTimeZone(), QStringLiteral("Asia/Tokyo"));
            QVERIFY(mr::DisplayTimeZone::followsSystem());
        }
        {
            QSettings raw(path, QSettings::IniFormat);
            raw.setValue(QStringLiteral("general/displayTimeZone"), QStringLiteral("Mars/Olympus_Mons"));
        }
        mr::AppSettings edited(path, nullptr);
        QCOMPARE(edited.displayTimeZone(), QString());
        QVERIFY(!QSettings(path, QSettings::IniFormat).contains(QStringLiteral("general/displayTimeZone")));
    }

    void daylightSavingChangesKeepTheWallClockRight()
    {
        mr::DisplayTimeZone::set(QStringLiteral("America/New_York"));
        // 2026-03-08 02:00 EST springs forward to 03:00 EDT.
        QCOMPARE(mr::Formatters::localDateTime(QStringLiteral("2026-03-08T06:59:00Z")),
                 QStringLiteral("2026-03-08 01:59:00"));
        QCOMPARE(mr::Formatters::localUtcOffset(QStringLiteral("2026-03-08T06:59:00Z")), QStringLiteral("UTC-05:00"));
        QCOMPARE(mr::Formatters::localDateTime(QStringLiteral("2026-03-08T07:00:00Z")),
                 QStringLiteral("2026-03-08 03:00:00"));
        QCOMPARE(mr::Formatters::localUtcOffset(QStringLiteral("2026-03-08T07:00:00Z")), QStringLiteral("UTC-04:00"));
        // 2026-11-01 02:00 EDT falls back to 01:00 EST.
        QCOMPARE(mr::Formatters::localTime(QStringLiteral("2026-11-01T05:59:00Z")), QStringLiteral("01:59:00"));
        QCOMPARE(mr::Formatters::localTime(QStringLiteral("2026-11-01T06:00:00Z")), QStringLiteral("01:00:00"));
        // A typed time on either side is the instant of that side.
        QCOMPARE(mr::Formatters::dayBoundaryUtc(QStringLiteral("2026-03-08"), false),
                 QStringLiteral("2026-03-08T05:00:00.000Z"));
        QCOMPARE(mr::Formatters::dayBoundaryUtc(QStringLiteral("2026-03-08"), true),
                 QStringLiteral("2026-03-09T03:59:59.999Z"));
        QCOMPARE(mr::DisplayTimeZone::fromWallClock(QDate(2026, 7, 1), QTime(12, 0)).toUTC(),
                 QDateTime(QDate(2026, 7, 1), QTime(16, 0), QTimeZone::UTC));
    }

    void theOfferedZonesAreOneOrderedList()
    {
        const QStringList ids = mr::DisplayTimeZone::curatedIds();
        QVERIFY(ids.size() >= 30);
        for (const char *required : {"Asia/Shanghai", "Asia/Taipei", "Asia/Hong_Kong", "Asia/Tokyo", "Asia/Seoul",
                                     "Asia/Singapore", "Europe/London", "America/New_York", "America/Los_Angeles",
                                     "Australia/Sydney", "UTC"}) {
            QVERIFY2(ids.contains(QString::fromLatin1(required)), required);
        }
        const QDateTime now = QDateTime::currentDateTimeUtc();
        int previous = std::numeric_limits<int>::min();
        for (const QString &id : ids) {
            QVERIFY2(QTimeZone(id.toUtf8()).isValid(), qPrintable(id));
            const int offset = now.toTimeZone(QTimeZone(id.toUtf8())).offsetFromUtc();
            QVERIFY2(offset >= previous, qPrintable(id));
            previous = offset;
        }
        const QVariantList options = mr::Formatters::displayTimeZoneOptions();
        QCOMPARE(options.size(), ids.size());
        const auto taipei = std::ranges::find_if(options, [](const QVariant &option) {
            return option.toMap().value(QStringLiteral("value")).toString() == QLatin1String("Asia/Taipei");
        });
        QVERIFY(taipei != options.end());
        QCOMPARE(taipei->toMap().value(QStringLiteral("text")).toString(), QStringLiteral("UTC+08:00 · Asia/Taipei"));
        QCOMPARE(mr::DisplayTimeZone::offsetText(QTimeZone("Asia/Kolkata")), QStringLiteral("+05:30"));
    }

    void windowsRecordingControlsHaveIndependentDefaults()
    {
        SettingsScene scene;
        QVERIFY(scene.open());
        auto *gpu = scene.item(QStringLiteral("preferIntegratedGraphicsToggle"));
        auto *overlay = scene.item(QStringLiteral("excludeStatisticsFromCaptureToggle"));
        QVERIFY(gpu && overlay);
#ifdef Q_OS_WIN
        QTRY_VERIFY(gpu->isVisible() && overlay->isVisible());
        QTRY_VERIFY(gpu->width() > 0 && overlay->width() > 0);
        QTRY_VERIFY(gpu->height() > 0 && overlay->y() >= gpu->y() + gpu->height() - 1);
        QVERIFY(gpu->property("checked").toBool());
        QVERIFY(!overlay->property("checked").toBool());
        QVERIFY(QMetaObject::invokeMethod(overlay, "toggled", Q_ARG(bool, true)));
        QVERIFY(scene.settings->excludeStatisticsFromCapture());
        QVERIFY(scene.settings->preferIntegratedGraphics());
        QVERIFY(QMetaObject::invokeMethod(gpu, "toggled", Q_ARG(bool, false)));
        QVERIFY(!scene.settings->preferIntegratedGraphics());
        QVERIFY(scene.settings->excludeStatisticsFromCapture());
#else
        QVERIFY(!gpu->isVisible() && !overlay->isVisible());
#endif
    }

    void theSettingsRowListsTheSystemFirstAndStoresTheChoice()
    {
        SettingsScene scene;
        QVERIFY(scene.open());
        auto *box = scene.item(QStringLiteral("displayTimeZoneBox"));
        auto *hint = scene.item(QStringLiteral("displayTimeZoneHint"));
        auto *probe = scene.item(QStringLiteral("timeProbe"));
        QVERIFY(box && hint && probe);
        QVERIFY(box->isVisible());
        QTRY_COMPARE(box->property("currentIndex").toInt(), 0);
        QString first;
        QVERIFY(QMetaObject::invokeMethod(box, "textAt", Q_RETURN_ARG(QString, first), Q_ARG(int, 0)));
        QCOMPARE(first, QString::fromUtf8("跟随系统（%1）").arg(mr::Formatters::systemUtcOffset()));
        QVERIFY(!hint->isVisible());
        QCOMPARE(probe->property("text").toString(), systemWallClock(kInstant));

        int taipei = -1;
        QVERIFY(QMetaObject::invokeMethod(box, "indexOfValue", Q_RETURN_ARG(int, taipei),
                                          Q_ARG(QVariant, QVariant(QStringLiteral("Asia/Taipei")))));
        QVERIFY(taipei > 0);
        QString label;
        QVERIFY(QMetaObject::invokeMethod(box, "textAt", Q_RETURN_ARG(QString, label), Q_ARG(int, taipei)));
        QCOMPARE(label, QStringLiteral("UTC+08:00 · Asia/Taipei"));
        QVERIFY(QMetaObject::invokeMethod(box, "activated", Q_ARG(int, taipei)));
        QCOMPARE(scene.settings->displayTimeZone(), QStringLiteral("Asia/Taipei"));
        QCOMPARE(mr::DisplayTimeZone::id(), QStringLiteral("Asia/Taipei"));
        QTRY_COMPARE(box->property("currentIndex").toInt(), taipei);
        QTRY_VERIFY(hint->isVisible());
        QCOMPARE(hint->property("text").toString(), QString::fromUtf8("当前按 UTC+08:00 显示"));
        // Re-rendered in place: no restart, no reload of the page.
        QTRY_COMPARE(probe->property("text").toString(), QStringLiteral("2026-11-21 00:30:00"));

        scene.settings->setDisplayTimeZone(QString());
        QTRY_COMPARE(box->property("currentIndex").toInt(), 0);
        QTRY_VERIFY(!hint->isVisible());
        QTRY_COMPARE(probe->property("text").toString(), systemWallClock(kInstant));
    }

    // A zone the Collector refuses: the sentence under the row names every day the Collector
    // still cuts in the zone it had - the calendar and date-only order, and, now that a trend
    // zone it cannot resolve falls back instead of failing the overview, the completion trend,
    // 近 7 / 30 天 and the CSV date column (audit 2026-12-06, K1-2).
    void aRefusedZoneNamesEveryDayTheCollectorStillCuts()
    {
        SettingsScene scene;
        scene.backend = std::make_unique<RefusingZoneBackend>();
        QVERIFY(scene.open());
        auto *refused = scene.item(QStringLiteral("displayTimeZoneRefusedHint"));
        QVERIFY(refused);
        QVERIFY(!refused->isVisible());
        scene.settings->setDisplayTimeZone(QStringLiteral("Asia/Tokyo"));
        QTRY_VERIFY(refused->isVisible());
        const QString text = refused->property("text").toString();
        for (const char *part : {"日历", "完成趋势", "近 7 天", "近 30 天", "CSV"})
            QVERIFY2(text.contains(QString::fromUtf8(part)), qPrintable(text));
    }

    // The overview's completion trend is read in the 显示时区 (audit 2026-12-06, S3-4d / G2-1 / I2-3):
    // while following the computer the Desktop asks for the Collector's own zone (null), otherwise for
    // the chosen id; an answer cut in a zone left since is dropped; the days are the Collector's
    // start_day. Where a completion near midnight falls is the Collector's (DisplayTimeZoneIpcTests).
    void theTrendIsReadInTheDisplayZone()
    {
        mrtest::ControlledBackend backend;
        mr::StatisticsController statistics(&backend);
        // The overview reads carry trend_time_zone; the achievement reads that follow do not.
        const auto overviewReads = [&backend] {
            QList<mrtest::ControlledBackend::Call> reads;
            for (const auto &call : std::as_const(backend.calls)) {
                if (call.type == QLatin1String("GetDashboardStats")
                    && call.payload.contains(QStringLiteral("trend_time_zone")))
                    reads.append(call);
            }
            return reads;
        };
        const auto zoneOf = [](const mrtest::ControlledBackend::Call &call) {
            return call.payload.value(QStringLiteral("trend_time_zone"));
        };

        statistics.refreshDashboard();
        QCOMPARE(overviewReads().size(), 1);
        QVERIFY(zoneOf(overviewReads().constLast()).isNull());

        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        QCOMPARE(overviewReads().size(), 2);
        const auto tokyo = overviewReads().constLast();
        QCOMPARE(zoneOf(tokyo).toString(), QStringLiteral("Asia/Tokyo"));
        mr::DisplayTimeZone::set(QStringLiteral("America/New_York"));
        QCOMPARE(overviewReads().size(), 3);
        const auto newYork = overviewReads().constLast();
        QCOMPARE(zoneOf(newYork).toString(), QStringLiteral("America/New_York"));

        // Thirty Tokyo days ending 2026-12-06, one completion on each of the last two. Each
        // bucket starts at Tokyo's midnight, which is still the day before in New York.
        const QTimeZone tokyoZone("Asia/Tokyo");
        QJsonArray rows;
        const QDate last{2026, 12, 6};
        for (int i = 29; i >= 0; --i) {
            const QDate day = last.addDays(-i);
            rows.append(QJsonObject{
                {QStringLiteral("start_day"), day.toString(Qt::ISODate)},
                {QStringLiteral("start_utc"), day.startOfDay(tokyoZone).toUTC().toString(Qt::ISODateWithMs)},
                {QStringLiteral("completed_count"), i <= 1 ? 1 : 0}});
        }
        const QJsonObject dashboard{
            {QStringLiteral("trend"), QJsonObject{{QStringLiteral("granularity"), QStringLiteral("day")},
                                                  {QStringLiteral("buckets"), rows}}}};

        // Tokyo's answer arrives after the switch to New York: dropped, nothing shown.
        tokyo.reply->succeed(dashboard);
        QVERIFY(statistics.trendBuckets().isEmpty());
        QCOMPARE(statistics.completedLast7Days(), 0);
        newYork.reply->succeed(dashboard);
        QCOMPARE(statistics.completedLast7Days(), 2);
        QCOMPARE(statistics.completedLast30Days(), 2);

        // The labels are the Collector's days, not the New York date of each bucket's start.
        statistics.setTrendWindowDays(7);
        const QVariantList buckets = statistics.trendBuckets();
        QCOMPARE(buckets.size(), 7);
        const QVariantMap newest = buckets.last().toMap();
        QCOMPARE(newest.value(QStringLiteral("label")).toString(), QStringLiteral("12-06"));
        QCOMPARE(newest.value(QStringLiteral("count")).toInt(), 1);
        QCOMPARE(buckets.at(5).toMap().value(QStringLiteral("label")).toString(), QStringLiteral("12-05"));
        QCOMPARE(mr::DisplayTimeZone::dateOf(QDateTime::fromString(
                     newest.value(QStringLiteral("start_utc")).toString(), Qt::ISODateWithMs)),
                 QDate(2026, 12, 5));

        // Back to following the computer: read again, naming no zone.
        mr::DisplayTimeZone::set(QString());
        QTRY_COMPARE(overviewReads().size(), 4);
        QVERIFY(zoneOf(overviewReads().constLast()).isNull());
    }

    void theCollectorIsToldOnEveryConnectionAndEveryChange()
    {
        ZoneBackend backend;
        mr::DisplayTimeZoneSync sync(&backend);
        QSignalSpy applied(&sync, &mr::DisplayTimeZoneSync::applied);
        QVERIFY(backend.sent.isEmpty());

        // Connected while following the system: null, and nothing to read again.
        backend.setConnected(true);
        QCOMPARE(backend.sent.size(), 1);
        QVERIFY(backend.sent.constLast().isNull());
        QTRY_VERIFY(sync.acknowledged());
        QCOMPARE(sync.acknowledgedZone(), QString());
        QCOMPARE(applied.count(), 0);

        // A zone chosen while connected is sent and, acknowledged, read again.
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        QCOMPARE(backend.sent.size(), 2);
        QCOMPARE(backend.sent.constLast().toString(), QStringLiteral("Asia/Tokyo"));
        QTRY_COMPARE(applied.count(), 1);
        QCOMPARE(sync.acknowledgedZone(), QStringLiteral("Asia/Tokyo"));

        // Disconnected: nothing travels; a change meanwhile goes with the next connection.
        backend.setConnected(false);
        QVERIFY(!sync.acknowledged());
        mr::DisplayTimeZone::set(QStringLiteral("America/New_York"));
        QCOMPARE(backend.sent.size(), 2);
        backend.setConnected(true);
        QCOMPARE(backend.sent.size(), 3);
        QCOMPARE(backend.sent.constLast().toString(), QStringLiteral("America/New_York"));
        QTRY_COMPARE(applied.count(), 2);

        // A Collector older than the message: refused quietly, nothing read again.
        backend.setConnected(false);
        backend.olderCollector = true;
        backend.setConnected(true);
        QCOMPARE(backend.sent.size(), 4);
        mr::DisplayTimeZone::set(QString());
        QCOMPARE(backend.sent.size(), 5);
        QVERIFY(backend.sent.constLast().isNull());
        QTest::qWait(50);
        QCOMPARE(applied.count(), 2);
        QVERIFY(!sync.acknowledged());
        QVERIFY(!sync.refused());
    }

    void aFailedZoneIsTriedAgainAndARefusalIsKept()
    {
        ZoneBackend backend;
        mr::DisplayTimeZoneSync sync(&backend);
        QSignalSpy applied(&sync, &mr::DisplayTimeZoneSync::applied);
        backend.setConnected(true);
        QTRY_VERIFY(sync.acknowledged());

        // Timed out behind a long request: sent again, and once acknowledged what was
        // read in the old zone is read again (audit 2026-11-26, I1-1).
        backend.failuresLeft = 1;
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        QCOMPARE(backend.sent.size(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(backend.sent.size(), 3, mr::DisplayTimeZoneSync::kRetryMs * 3);
        QCOMPARE(backend.sent.constLast().toString(), QStringLiteral("Asia/Tokyo"));
        QTRY_COMPARE(applied.count(), 1);
        QCOMPARE(sync.acknowledgedZone(), QStringLiteral("Asia/Tokyo"));
        QVERIFY(!sync.refused());

        // Refused outright: not tried again, and said, until another zone is taken.
        QSignalSpy refusedChanged(&sync, &mr::DisplayTimeZoneSync::refusedChanged);
        // cppcheck-suppress redundantAssignment ; the code under test reads it through the reference it holds
        backend.failuresLeft = 1;
        backend.failureCode = QStringLiteral("ERR_BAD_REQUEST");
        mr::DisplayTimeZone::set(QStringLiteral("America/New_York"));
        QTRY_VERIFY(sync.refused());
        QCOMPARE(refusedChanged.count(), 1);
        // A refusal is known, not merely unanswered (re-review RD-2).
        QVERIFY(!sync.unconfirmed());
        QTest::qWait(50);
        QCOMPARE(backend.sent.size(), 4);
        QCOMPARE(applied.count(), 1);
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Taipei"));
        QTRY_VERIFY(!sync.refused());
        QTRY_COMPARE(applied.count(), 2);

        // Never answered after every attempt: said as well, as not confirmed - the
        // zone may have been applied - and sent again on the next connection.
        // cppcheck-suppress redundantAssignment ; the code under test reads it through the reference it holds
        backend.failuresLeft = mr::DisplayTimeZoneSync::kAttempts;
        // cppcheck-suppress redundantAssignment ; the code under test reads it through the reference it holds
        backend.failureCode = QStringLiteral("ERR_INTERNAL");
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        QTRY_VERIFY_WITH_TIMEOUT(sync.refused(), mr::DisplayTimeZoneSync::kRetryMs * (mr::DisplayTimeZoneSync::kAttempts + 1));
        QVERIFY(sync.unconfirmed());
        QCOMPARE(backend.sent.size(), 5 + mr::DisplayTimeZoneSync::kAttempts);
        backend.setConnected(false);
        backend.setConnected(true);
        QCOMPARE(backend.sent.size(), 6 + mr::DisplayTimeZoneSync::kAttempts);
        QCOMPARE(backend.sent.constLast().toString(), QStringLiteral("Asia/Tokyo"));
        QTRY_VERIFY(!sync.refused());
        QVERIFY(!sync.unconfirmed());
    }

    // A screenshot run against the real backend shares the player's Collector:
    // it never sends its test-mode zone there (audit 2026-12-02, I1-2).
    void aSyncThatMayNotSendLeavesTheCollectorsZoneAlone()
    {
        ZoneBackend backend;
        mr::DisplayTimeZoneSync sync(&backend);
        sync.disableSending();
        backend.setConnected(true);
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        backend.setConnected(false);
        backend.setConnected(true);
        sync.checkSystemZone();
        QTest::qWait(50);
        QVERIFY(backend.sent.isEmpty());
        QVERIFY(!sync.acknowledged());
        QVERIFY(!sync.refused());
        mr::DisplayTimeZone::set(QString());
    }

    void aComputerZoneChangeIsSentWhenTheAppIsActivated()
    {
        ZoneBackend backend;
        mr::DisplayTimeZoneSync sync(&backend);
        QByteArray computerZone("Asia/Shanghai");
        sync.setSystemZoneIdSource([&computerZone] { return computerZone; });
        QSignalSpy applied(&sync, &mr::DisplayTimeZoneSync::applied);
        backend.setConnected(true);
        QCOMPARE(backend.sent.size(), 1);
        QTRY_VERIFY(sync.acknowledged());
        auto *application = qobject_cast<QGuiApplication *>(QCoreApplication::instance());
        QVERIFY(application);

        // Back in front with the computer's zone as it was: nothing to send.
        Q_EMIT application->applicationStateChanged(Qt::ApplicationActive);
        QCOMPARE(backend.sent.size(), 1);

        // Windows moved to another zone while both ran, 显示时区 following it: the
        // next activation tells the Collector again, and what it computed is read
        // again once acknowledged (re-review RA-5).
        computerZone = QByteArrayLiteral("Asia/Tokyo");
        Q_EMIT application->applicationStateChanged(Qt::ApplicationInactive);
        QCOMPARE(backend.sent.size(), 1);
        Q_EMIT application->applicationStateChanged(Qt::ApplicationActive);
        QCOMPARE(backend.sent.size(), 2);
        QVERIFY(backend.sent.constLast().isNull());
        QTRY_COMPARE(applied.count(), 1);
        Q_EMIT application->applicationStateChanged(Qt::ApplicationActive);
        QCOMPARE(backend.sent.size(), 2);

        // A zone of the player's own does not depend on the computer's.
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Taipei"));
        QCOMPARE(backend.sent.size(), 3);
        // cppcheck-suppress redundantAssignment ; the zone provider lambda reads it
        computerZone = QByteArrayLiteral("Europe/London");
        Q_EMIT application->applicationStateChanged(Qt::ApplicationActive);
        QCOMPARE(backend.sent.size(), 3);
    }

    void systemChangeRebasesBothDayFiltersEvenAcrossReconnect()
    {
        const QString day = QStringLiteral("2026-11-20");
        const auto start = mr::Formatters::dayBoundaryUtc(day, false);
        const auto end = mr::Formatters::dayBoundaryUtc(day, true);
        const auto previous = start == QLatin1String("2026-11-19T15:00:00.000Z")
            ? QStringLiteral("America/New_York") : QStringLiteral("Asia/Tokyo");
        ZoneBackend backend;
        mr::HistoryController history(&backend);
        mr::ReflectionLibraryController library(&backend);
        QByteArray zone = previous.toUtf8();
        mr::DisplayTimeZoneSync sync(&backend);
        sync.setSystemZoneIdSource([&zone] { return zone; });
        backend.setConnected(true);
        QTRY_VERIFY(sync.acknowledged());
        QSignalSpy changed(mr::DisplayTimeZone::notifier(), &mr::DisplayTimeZone::changed);
        QSignalSpy applied(&sync, &mr::DisplayTimeZoneSync::applied);
        for (const bool reconnect : {false, true}) {
            // Seed the bounds as they were before the OS changed, without
            // emitting a settings change or modifying the host time zone.
            {
                const QSignalBlocker blocker(mr::DisplayTimeZone::notifier());
                mr::DisplayTimeZone::set(previous);
                const QVariantMap filter{
                    {QStringLiteral("history_from_day"), day}, {QStringLiteral("history_to_day"), day},
                    {QStringLiteral("from_utc"), mr::Formatters::dayBoundaryUtc(day, false)},
                    {QStringLiteral("to_utc"), mr::Formatters::dayBoundaryUtc(day, true)}};
                history.setHistoryFilter(filter);
                library.setFilter(filter);
                mr::DisplayTimeZone::set(QString());
            }
            QVERIFY(history.historyFilter().value(QStringLiteral("from_utc")).toString() != start);
            backend.historyQuery = {};
            backend.reflectionQuery = {};
            if (reconnect)
                backend.setConnected(false);
            zone = reconnect ? QByteArrayLiteral("Europe/London") : QByteArrayLiteral("Asia/Shanghai");
            if (reconnect)
                backend.setConnected(true);
            sync.checkSystemZone();
            sync.checkSystemZone();
            QCOMPARE(changed.count(), 1);
            for (const auto &filter : {history.historyFilter(), library.filter(),
                                       backend.historyQuery.toVariantMap(), backend.reflectionQuery.toVariantMap()}) {
                QCOMPARE(filter.value(QStringLiteral("from_utc")).toString(), start);
                QCOMPARE(filter.value(QStringLiteral("to_utc")).toString(), end);
            }
            QCOMPARE(backend.sent.size(), reconnect ? 3 : 2);
            QTRY_COMPARE(applied.count(), 1);
            applied.clear();
            changed.clear();
        }
    }

    void theHistoryAndItsCalendarAreReadAgainInTheNewZone()
    {
        QTemporaryDir directory;
        CountingBackend backend;
        mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
        mr::AppController app(&backend, &settings, nullptr, nullptr, mr::TtsService::EngineMode::None);
        QSignalSpy applied(&app, &mr::AppController::displayTimeZoneApplied);
        QSignalSpy changed(&app, &mr::AppController::displayTimeZoneChanged);
        // The offline backend is up from the start: told at once, following the system.
        QTRY_VERIFY(backend.counts.value(QStringLiteral("SetDisplayTimeZone")) >= 1);
        const int toldBefore = backend.counts.value(QStringLiteral("SetDisplayTimeZone"));

        mr::RunListModel *runs = app.runs();
        QVERIFY(runs != nullptr);
        runs->requestCalendarDays(QStringLiteral("2026-09"));
        QTRY_VERIFY(runs->calendarMonthKnown(QStringLiteral("2026-09")));
        QTest::qWait(50);
        const int calendarBefore = backend.counts.value(QStringLiteral("QueryRunCalendarDays"));
        const int queriesBefore = backend.counts.value(QStringLiteral("QueryRuns"));
        QCOMPARE(applied.count(), 0);

        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(backend.counts.value(QStringLiteral("SetDisplayTimeZone")), toldBefore + 1);
        QTRY_COMPARE(applied.count(), 1);
        // The cached days were dropped and the month on screen asked for again,
        // with the list itself: date-only records moved in the history order.
        QTRY_VERIFY(backend.counts.value(QStringLiteral("QueryRunCalendarDays")) > calendarBefore);
        QTRY_VERIFY(runs->calendarMonthKnown(QStringLiteral("2026-09")));
        QVERIFY(backend.counts.value(QStringLiteral("QueryRuns")) > queriesBefore);
    }

    void anAppliedHistoryDateRangeTakesTheNewZonesBounds()
    {
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        QTemporaryDir directory;
        mr::MockBackend backend;
        mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
        mr::AppController app(&backend, &settings, nullptr, nullptr, mr::TtsService::EngineMode::None);
        mr::Formatters formatters;
        mr::JobCatalog jobs;
        mr::RoleCatalog roles;
        mr::RunFormValidator validator;
        QQmlEngine engine;
        auto *context = engine.rootContext();
        context->setContextProperty(QStringLiteral("App"), &app);
        context->setContextProperty(QStringLiteral("Fmt"), &formatters);
        context->setContextProperty(QStringLiteral("Jobs"), &jobs);
        context->setContextProperty(QStringLiteral("Roles"), &roles);
        context->setContextProperty(QStringLiteral("RunForm"), &validator);
        context->setContextProperty(QStringLiteral("Settings"), &settings);
        context->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    visible: true; width: 1280; height: 800; color: Theme.surface
    HistoryPage { objectName: "historyUnderTest"; anchors.fill: parent }
})"), QUrl());
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(window);
        QQuickItem *page = findVisualItem(window->contentItem(), QStringLiteral("historyUnderTest"));
        QVERIFY(page);
        auto *from = page->property("fromField").value<QObject *>();
        auto *to = page->property("toField").value<QObject *>();
        QVERIFY(from && to);

        // 2026-09-15 to 2026-09-15, picked in Tokyo.
        from->setProperty("text", QStringLiteral("2026-09-15"));
        to->setProperty("text", QStringLiteral("2026-09-15"));
        QVERIFY(QMetaObject::invokeMethod(page, "applyFilter"));
        QTRY_COMPARE(app.historyFilter().value(QStringLiteral("from_utc")).toString(),
                     QStringLiteral("2026-09-14T15:00:00.000Z"));
        QCOMPARE(app.historyFilter().value(QStringLiteral("to_utc")).toString(),
                 QStringLiteral("2026-09-15T14:59:59.999Z"));
        // A ticked record: the zone change is no filter change the player made, so it
        // neither asks to clear the ticks nor waits for an answer (audit 2026-11-26, K3-2).
        QTRY_VERIFY(!app.runs()->isLoading());
        QVERIFY(app.runs()->loadError().isEmpty());
        app.setHistoryRunChecked({{QStringLiteral("run_id"), QStringLiteral("10000000-0000-4000-8000-000000000001")},
                                  {QStringLiteral("revision"), 1}}, true);
        QCOMPARE(app.checkedHistoryRunCount(), 1);
        auto *confirmation = root->findChild<QObject *>(QStringLiteral("historyFilterConfirmation"));
        QVERIFY(confirmation);

        // The same days in New York: the fields keep them, the bounds move.
        mr::DisplayTimeZone::set(QStringLiteral("America/New_York"));
        QTRY_COMPARE(app.historyFilter().value(QStringLiteral("from_utc")).toString(),
                     QStringLiteral("2026-09-15T04:00:00.000Z"));
        QCOMPARE(app.historyFilter().value(QStringLiteral("to_utc")).toString(),
                 QStringLiteral("2026-09-16T03:59:59.999Z"));
        QCOMPARE(from->property("text").toString(), QStringLiteral("2026-09-15"));
        QCOMPARE(to->property("text").toString(), QStringLiteral("2026-09-15"));
        QTest::qWait(50);
        QVERIFY(!app.historyFilterConfirmationPending());
        QVERIFY(!confirmation->property("visible").toBool());
        QCOMPARE(app.checkedHistoryRunCount(), 1);
        // The fields and the bounds in force still agree after the next edit.
        QVERIFY(QMetaObject::invokeMethod(page, "applyFilter"));
        QCOMPARE(app.historyFilter().value(QStringLiteral("from_utc")).toString(),
                 QStringLiteral("2026-09-15T04:00:00.000Z"));
        QVERIFY(!app.historyFilterConfirmationPending());
    }

    void aNewRecordFormKeepsTheInstantsTypedInIt()
    {
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QObject *dialog = fixture.dialog();
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "openForCreate"));
        const auto matchedUtc = [dialog] {
            QVariant times;
            QMetaObject::invokeMethod(dialog, "resolvedTimestamps", Q_RETURN_ARG(QVariant, times));
            return mrtest::qmlMap(times).value(QStringLiteral("matched")).toString();
        };
        // 22:10 typed in Tokyo.
        dialog->setProperty("matchedDate", QStringLiteral("2026-11-20"));
        dialog->setProperty("matchedTime", QStringLiteral("22:10"));
        QCOMPARE(matchedUtc(), QStringLiteral("2026-11-20T13:10:00.000Z"));

        // The form stays open while 显示时区 becomes Shanghai: the same instant, now
        // written as Shanghai's 21:10, not 22:10 read again an hour later (audit 2026-11-26, L1-2).
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Shanghai"));
        QTRY_COMPARE(dialog->property("matchedTime").toString(), QStringLiteral("21:10:00"));
        QCOMPARE(dialog->property("matchedDate").toString(), QStringLiteral("2026-11-20"));
        QCOMPARE(matchedUtc(), QStringLiteral("2026-11-20T13:10:00.000Z"));
    }

    void aNewRecordFormForgetsTheLastFormsInstants()
    {
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QObject *dialog = fixture.dialog();
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "openForCreate"));
        const QString today = dialog->property("matchedDate").toString();
        QVERIFY(!today.isEmpty());
        QCOMPARE(dialog->property("matchedTime").toString(), QString());

        // What an earlier form left behind, remembered in a zone no longer in force.
        // The next form's prefilled texts are the same as this one's, so no field
        // change signal replaces it: opening the form must (re-review RD-4).
        dialog->setProperty("typedInstants",
                            QVariantMap{{QStringLiteral("matched"), QStringLiteral("2026-11-20T13:10:00.000Z")},
                                        {QStringLiteral("today"), QStringLiteral("2000-01-01")}});
        QVERIFY(QMetaObject::invokeMethod(dialog, "openForCreate"));
        QCOMPARE(dialog->property("matchedDate").toString(), today);

        mr::DisplayTimeZone::set(QStringLiteral("Asia/Shanghai"));
        QTest::qWait(50);
        QCOMPARE(dialog->property("matchedTime").toString(), QString());
        QVERIFY(!dialog->property("matchedDate").toString().isEmpty());
    }

    void aZoneChangeKeepsTheReflectionSelection()
    {
        mr::DisplayTimeZone::set(QStringLiteral("Asia/Tokyo"));
        mr::MockBackend backend;
        mr::ReflectionLibraryController library(&backend);
        QSignalSpy confirmation(&library, &mr::ReflectionLibraryController::filterChangeNeedsConfirmation);
        library.setFilter({{QStringLiteral("from_utc"), mr::Formatters::dayBoundaryUtc(QStringLiteral("2026-11-20"), false)},
                           {QStringLiteral("to_utc"), mr::Formatters::dayBoundaryUtc(QStringLiteral("2026-11-20"), true)},
                           {QStringLiteral("history_from_day"), QStringLiteral("2026-11-20")},
                           {QStringLiteral("history_to_day"), QStringLiteral("2026-11-20")}});
        QCOMPARE(library.filter().value(QStringLiteral("from_utc")).toString(), QStringLiteral("2026-11-19T15:00:00.000Z"));
        library.toggleSelected({{QStringLiteral("run_id"), QStringLiteral("10000000-0000-4000-8000-000000000002")},
                                {QStringLiteral("reflection"), QVariantMap{{QStringLiteral("text"), QStringLiteral("心得")}}}});
        QCOMPARE(library.selectedCount(), 1);

        // Another zone: the same day, its bounds in the new zone, no question asked and
        // the selection kept (audit 2026-11-26, K1-1).
        mr::DisplayTimeZone::set(QStringLiteral("America/New_York"));
        QCOMPARE(confirmation.count(), 0);
        QCOMPARE(library.selectedCount(), 1);
        QCOMPARE(library.filter().value(QStringLiteral("history_from_day")).toString(), QStringLiteral("2026-11-20"));
        QCOMPARE(library.filter().value(QStringLiteral("from_utc")).toString(), QStringLiteral("2026-11-20T05:00:00.000Z"));
        QCOMPARE(library.filter().value(QStringLiteral("to_utc")).toString(), QStringLiteral("2026-11-21T04:59:59.999Z"));
    }
};

} // namespace

MR_DESKTOP_TEST_SUITE(DisplayTimeZone)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    DisplayTimeZoneTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DisplayTimeZoneTests.moc"
