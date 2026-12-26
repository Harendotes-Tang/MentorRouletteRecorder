#include "DesktopTestRunner.h"
#include "CollectorRefusalTestSupport.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "Formatters.h"
#include "GameNames.h"
#include "IBackend.h"
#include "JobCatalog.h"
#include "LanguageManager.h"
#include "MentorPoolController.h"
#include "RecordingBackend.h"
#include "RoleCatalog.h"
#include "StatsModels.h"

#include <QDir>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QJsonArray>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <memory>

namespace {

class ChartBackend final : public mr::IBackend
{
public:
    QJsonArray rows{
        QJsonObject{{"content_id", 15}, {"duty_category", QString::fromUtf8("四人迷宫")}, {"completed_count", 60}, {"attempt_count", 60}},
        QJsonObject{{"content_id", 42}, {"duty_category", QString::fromUtf8("行会令")}, {"completed_count", 30}, {"attempt_count", 30}},
        QJsonObject{{"content_id", 1}, {"duty_category", QString::fromUtf8("四人迷宫")}, {"completed_count", 10}, {"attempt_count", 10}}};
    /// GetJobStats rows; while empty, GetJobStats answers `rows` like the other statistics.
    QJsonArray jobRows;
    QString backendName() const override { return QStringLiteral("chart-test"); }
    bool isConnected() const override { return true; }
    QHash<QString, QJsonObject> regionFilters;
    /// Live records per region, as QueryRuns counts them; a region not named has none.
    QHash<QString, int> recordedRuns;
    QList<QJsonObject> poolRequests;
    QList<mr::BackendReply *> poolReplies;
    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        if (payload.contains(QStringLiteral("filter")))
            regionFilters.insert(type, payload.value(QStringLiteral("filter")).toObject());
        auto *reply = new mr::BackendReply(QString::number(++serial), type, this);
        if (type == QLatin1String("MentorPool")) {
            poolRequests.append(payload);
            poolReplies.append(reply);
            return reply;
        }
        const bool runs = type == QLatin1String("QueryRuns");
        const QJsonArray &items = type == QLatin1String("GetJobStats") && !jobRows.isEmpty() ? jobRows : rows;
        const int total = runs ? recordedRuns.value(payload.value(QStringLiteral("filter")).toObject()
                                                       .value(QStringLiteral("region")).toString())
                               : static_cast<int>(items.size());
        const QJsonObject result{{"items", runs ? QJsonArray() : items}, {"distinct_count", items.size()},
            {"page_info", QJsonObject{{"page", 1}, {"page_size", 200}, {"total", total}}}};
        QTimer::singleShot(0, reply, [reply, result, type] { mrtest::answerUnmodelled(reply, type, result); });
        return reply;
    }

    // Keep local reads pending to exercise changing region before an older answer arrives.
    void answerPool(const QString &region, const QString &action, const QString &consent,
                    const QString &status, int index = 0)
    {
        QTRY_VERIFY(index < poolRequests.size());
        const QJsonObject request = poolRequests.takeAt(index);
        QCOMPARE(request.value("region").toString(), region);
        QCOMPARE(request.value("action").toString(), action);
        QJsonArray duties{
            QJsonObject{{"content_id", 944}, {"name", region + QStringLiteral(" Summer")}},
            QJsonObject{{"content_id", 50002}, {"name", QString(150, u'W')}}};
        for (int id = 100010; id < 100040; ++id)
            duties.append(QJsonObject{{"content_id", id}, {"name", QStringLiteral("Sample %1").arg(id)}});
        poolReplies.takeAt(index)->succeed({{"region", region}, {"consent", consent}, {"status", status},
            {"source", status == QLatin1String("ready") ? "cache" : "bundled"},
            {"game_version", region + QStringLiteral(" 7.5")}, {"generation", 1234}, {"duties", duties}});
    }
private:
    int serial = 0;
};

using mrtest::findVisualItem;
using mrtest::qmlList;

struct ChartScene {
    QTemporaryDir directory;
    ChartBackend backend;
    mr::AppSettings settings;
    mr::AppController controller;
    mr::Formatters formatters;
    mr::JobCatalog jobs;
    mr::RoleCatalog roles;
    QString errors;
    QStringList warnings;
    QQmlEngine engine;
    std::unique_ptr<QObject> root;

    explicit ChartScene(const QString &settingsPath = {})
        : settings(settingsPath.isEmpty() ? directory.filePath(QStringLiteral("desktop.ini")) : settingsPath, nullptr)
        , controller(&backend, settingsPath.isEmpty() ? nullptr : &settings)
    {}

    bool create(const QString &theme = QStringLiteral("light"), int width = 1280,
                const QString &style = QStringLiteral("classic"),
                const QString &pageType = QStringLiteral("DungeonsPage"))
    {
        controller.setThemeMode(theme);
        auto *context = engine.rootContext();
        context->setContextProperty(QStringLiteral("App"), &controller);
        context->setContextProperty(QStringLiteral("Settings"), &settings);
        context->setContextProperty(QStringLiteral("Fmt"), &formatters);
        context->setContextProperty(QStringLiteral("Jobs"), &jobs);
        context->setContextProperty(QStringLiteral("Roles"), &roles);
        context->setContextProperty(QStringLiteral("Names"), mr::GameNames::shared());
        context->setContextProperty(QStringLiteral("ReduceMotion"), true);
        context->setContextProperty(QStringLiteral("ForceUiStyle"), style);
        context->setContextProperty(QStringLiteral("GraphsAvailable"), false);
        if (auto *language = mr::LanguageManager::instance()) {
            context->setContextProperty(QStringLiteral("Lang"), language);
            language->attachEngine(&engine);
        }
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &values) {
            for (const auto &value : values)
                warnings.append(value.toString());
        });
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral("import QtQuick\nimport QtQuick.Controls\nimport MentorRecorder\nApplicationWindow { width: ")
            + QByteArray::number(width) + QByteArrayLiteral("; height: 1100; visible: true; color: Theme.windowBackground\n")
            + pageType.toUtf8() + QByteArrayLiteral(" { objectName: \"chartPage\"; anchors.fill: parent; anchors.margins: 24 } }"), QUrl());
        root.reset(component.create());
        const auto componentErrors = component.errors();
        for (const auto &error : componentErrors)
            errors += error.toString() + QLatin1Char('\n');
        controller.dungeons()->reload();
        if (pageType == QLatin1String("JobsPage"))
            controller.jobs()->reload();
        return root != nullptr;
    }
    QQuickWindow *window() const { return qobject_cast<QQuickWindow *>(root.get()); }
    QQuickItem *find(const QString &name) const { return findVisualItem(window()->contentItem(), name); }
    bool click(const QString &name, bool keyboard = false) const
    {
        // Expanding the panel and changing languages rebuild its layouts. Wait
        // for a frame, then polish ancestors before mapping native coordinates.
        QTest::qWait(40);
        QQuickItem *control = nullptr;
        QPoint position;
        QRectF clickable;
        if (!QTest::qWaitFor([&] {
            control = find(name);
            if (!control || !control->isVisible() || !control->isEnabled())
                return false;
            QList<QQuickItem *> ancestors;
            for (auto *parent = control; parent; parent = parent->parentItem())
                ancestors.prepend(parent);
            for (auto *parent : ancestors)
                parent->ensurePolished();
            position = control->mapToScene(QPointF(control->width() / 2, control->height() / 2)).toPoint();
            clickable = QRectF(QPointF(), window()->size());
            for (auto *parent = control->parentItem(); parent; parent = parent->parentItem())
                if (parent->clip())
                    clickable = clickable.intersected(parent->mapRectToScene(QRectF(0, 0, parent->width(), parent->height())));
            return control->width() > 0 && control->height() > 0 && clickable.contains(position);
        }, 1500)) {
            qWarning().noquote() << "Unreachable control" << name << "center" << position << "ancestor clip intersection" << clickable;
            capture(QStringLiteral("unreachable-%1-%2.png").arg(QString::fromLatin1(QTest::currentDataTag()), name));
            return false;
        }
        const bool customize = name == QLatin1String("customizeDungeonCharts");
        const bool toggle = name.endsWith(QLatin1String("ChartVisibility")) || name.startsWith(QLatin1String("specialBucket:"));
        const bool before = customize ? find(QStringLiteral("chartPage"))->property("customizingCharts").toBool()
                                      : control->property("checked").toBool();
        if (keyboard) {
            control->forceActiveFocus(Qt::TabFocusReason);
            QTest::keyClick(window(), Qt::Key_Space);
        } else {
            QTest::mouseClick(window(), Qt::LeftButton, Qt::NoModifier, position);
        }
        QCoreApplication::processEvents();
        const bool after = customize ? find(QStringLiteral("chartPage"))->property("customizingCharts").toBool()
                                     : control->property("checked").toBool();
        if ((customize || toggle) && before == after) {
            qWarning().noquote() << "Control did not change" << name << "checked/customizingCharts" << before << after
                                 << "center" << position << "ancestor clip intersection" << clickable;
            return false;
        }
        return true;
    }
    bool capture(const QString &name) const
    {
        const QString path = qEnvironmentVariable("MR_COMPOSITION_SCREENSHOT_DIR");
        if (path.isEmpty())
            return true;
        QTest::qWait(80);
        return QDir().mkpath(path) && window()->grabWindow().save(QDir(path).filePath(name));
    }
};

/// The text of the item named \a name in \a chart.
QString chartText(QQuickItem *chart, const char *name)
{
    auto *found = findVisualItem(chart, QString::fromLatin1(name));
    return found ? found->property("text").toString() : QStringLiteral("<missing>");
}

QPoint sceneCentre(QQuickItem *control)
{
    return control->mapToScene(QPointF(control->width() / 2, control->height() / 2)).toPoint();
}

/// The second ring of ringPicksOutOneItemAndOpensItsRuns, on the statistics page.
void checkRingSegmentsOpenTheirRuns(ChartScene &scene, QQuickItem *special)
{
    // On the ring itself: 主线副本 is the first 60 %, so 3 o'clock is inside it.
    // It is a list of duties, and that list is what the click opens.
    scene.controller.navigate(0);
    auto *ring = findVisualItem(special, QStringLiteral("shareDonutRing"));
    QVERIFY(ring);
    const QPoint threeOClock = ring->mapToScene(QPointF((ring->width() / 2) + 65, ring->height() / 2)).toPoint();
    QTest::mouseMove(scene.window(), threeOClock);
    QTRY_COMPARE(special->property("highlightedKey").toString(), QStringLiteral("main-scenario"));
    QCOMPARE(chartText(special, "shareDonutNumber"), QStringLiteral("60"));
    QCOMPARE(chartText(special, "shareDonutShare"), QStringLiteral("60.0%"));
    // The hole in the middle belongs to no segment.
    QTest::mouseMove(scene.window(), sceneCentre(ring));
    QTRY_COMPARE(special->property("highlightedKey").toString(), QString());
    QTest::mouseClick(scene.window(), Qt::LeftButton, Qt::NoModifier, sceneCentre(ring));
    QCOMPARE(scene.controller.currentPage(), 0);
    QTest::mouseClick(scene.window(), Qt::LeftButton, Qt::NoModifier, threeOClock);
    QTRY_COMPARE(scene.controller.currentPage(), 1);
    const QVariantMap filter = scene.controller.historyFilter();
    QCOMPARE(filter.value(QStringLiteral("content_id")).toList().size(), 1);
    QCOMPARE(filter.value(QStringLiteral("content_id")).toList().constFirst().toInt(), 15);
    QCOMPARE(filter.value(QStringLiteral("result")).toList(), QVariantList{QStringLiteral("COMPLETED")});
    QVERIFY(!filter.contains(QStringLiteral("duty_category")));

    // 其他副本 is "neither of the two", which no filter says: it is picked
    // out like any item, never faded by another, and a click stays here.
    scene.controller.navigate(0);
    scene.controller.resetHistoryFilter();
    auto *other = findVisualItem(special, QStringLiteral("shareDonutRow2"));
    QVERIFY(other);
    QCOMPARE(chartText(special, "shareDonutLabel2"), QString::fromUtf8("其他副本"));
    QTest::mouseMove(scene.window(), sceneCentre(other));
    QTRY_COMPARE(special->property("highlightedKey").toString(), QStringLiteral("other"));
    QTRY_COMPARE(findVisualItem(special, QStringLiteral("shareDonutSegment0"))->opacity(), 0.28);
    QTest::mouseClick(scene.window(), Qt::LeftButton, Qt::NoModifier, sceneCentre(other));
    QTest::mouseMove(scene.window(), sceneCentre(findVisualItem(special, QStringLiteral("shareDonutRow0"))));
    QTRY_COMPARE(special->property("highlightedKey").toString(), QStringLiteral("main-scenario"));
    QTRY_COMPARE(findVisualItem(special, QStringLiteral("shareDonutSegment1"))->opacity(), 0.28);
    QCOMPARE(findVisualItem(special, QStringLiteral("shareDonutSegment2"))->opacity(), 1.0);
    QCOMPARE(scene.controller.currentPage(), 0);
    QVERIFY(!scene.controller.historyFilter().contains(QStringLiteral("result")));
}

class DungeonChartDisplayTests final : public QObject
{
    Q_OBJECT
private slots:
    void mentorPoolReconnectReloadsOnlyTheOpenRegionAndIgnoresLateReplies()
    {
        mrtest::RecordingBackend backend;
        mr::MentorPoolController pool(&backend);
        const QJsonObject offline{{"region", "TC"}, {"consent", "disabled"}, {"duties", QJsonArray{42}}};
        pool.browse(QStringLiteral("TC"));
        backend.last().reply->succeed(offline);
        QVERIFY(!pool.busy() && !pool.unavailable());
        backend.setConnected(false);
        QVERIFY(pool.unavailable() && !pool.busy());
        QVERIFY(pool.snapshot().isEmpty());
        QVERIFY(pool.duties().isEmpty());
        backend.setConnected(true);
        QVERIFY(pool.busy() && pool.snapshot().isEmpty());
        QCOMPARE(backend.calls.size(), 2);
        QCOMPARE(backend.last().payload.value("region").toString(), QStringLiteral("TC"));
        QCOMPARE(backend.last().payload.value("action").toString(), QStringLiteral("browse"));
        const auto old = backend.last().reply;
        backend.setConnected(false);
        QVERIFY(pool.unavailable() && !pool.busy());
        backend.setConnected(true);
        QCOMPARE(backend.calls.size(), 3);
        backend.last().reply->succeed({{"region", "TC"}, {"consent", "enabled"}, {"status", "blocked"},
                                      {"duties", QJsonArray{32}}});
        old->succeed(offline);
        QVERIFY(!pool.unavailable() && !pool.busy());
        QCOMPARE(pool.snapshot().value("consent").toString(), QStringLiteral("enabled"));
        QCOMPARE(pool.duties(), QVariantList{32});
        backend.setConnected(false);
        backend.setConnected(true);
        backend.last().reply->fail(QStringLiteral("ERR_INTERNAL"), QStringLiteral("read failed"));
        QVERIFY(pool.unavailable() && pool.snapshot().isEmpty() && pool.duties().isEmpty());
        backend.setConnected(false);
        pool.stopPolling();
        backend.setConnected(true);
        QCOMPARE(backend.calls.size(), 4);
    }

    void mentorPoolSearchAndRegionAreIndependentOfStatistics()
    {
        mr::LanguageManager language(nullptr);
        language.initialize(QStringLiteral("en"));
        ChartScene scene;
        QVERIFY2(scene.create(QStringLiteral("light"), 760), qPrintable(scene.errors));
        scene.window()->resize(760, 560);
        scene.controller.setRecordRegion(QStringLiteral("CN"));
        QVERIFY(scene.backend.poolRequests.isEmpty());
        QVERIFY(scene.click(QStringLiteral("openMentorPool"), true));
        scene.backend.answerPool("CN", "browse", "ask", "idle");
        auto *search = scene.find(QStringLiteral("mentorPoolSearch"));
        auto *list = scene.find(QStringLiteral("mentorPoolList"));
        auto *version = scene.find(QStringLiteral("mentorPoolVersion"));
        QVERIFY(search && list && version);
        QTRY_VERIFY(search->hasActiveFocus());
        QTRY_COMPARE(list->property("count").toInt(), 32);
        QTRY_COMPARE(chartText(list, "mentorPoolDuty"), mr::GameNames::shared()->duty(944, "CN Summer"));
        QVERIFY(list->height() > 80);
        QVERIFY(scene.capture(QStringLiteral("mentor-pool-consent.png")));
        QVERIFY(scene.click(QStringLiteral("mentorPoolDisable")));
        scene.backend.answerPool("CN", "disable", "disabled", "idle");
        QVERIFY(scene.click(QStringLiteral("mentorPoolTC")));
        QVERIFY(scene.click(QStringLiteral("mentorPoolGLOBAL")));
        scene.backend.answerPool("GLOBAL", "browse", "disabled", "idle", 1);
        scene.backend.answerPool("TC", "browse", "disabled", "idle");
        QTRY_VERIFY(version->property("text").toString().contains(QStringLiteral("GLOBAL 7.5")));
        QCOMPARE(scene.controller.recordRegion(), QStringLiteral("CN"));
        QVERIFY(search->setProperty("text", QStringLiteral(" global SuM ")));
        QTRY_COMPARE(list->property("count").toInt(), 1);
        QTRY_COMPARE(chartText(list, "mentorPoolDuty"), QStringLiteral("GLOBAL Summer"));
        QVERIFY(search->setProperty("text", QStringLiteral("50002")));
        QTRY_COMPARE(list->property("count").toInt(), 1);
        QTRY_COMPARE(chartText(list, "mentorPoolDuty"), QString(150, u'W'));
        QVERIFY(scene.capture(QStringLiteral("mentor-pool-search.png")));
        QVERIFY(search->setProperty("text", QStringLiteral("50003")));
        QTRY_COMPARE(list->property("count").toInt(), 0);
        QVERIFY(scene.find(QStringLiteral("mentorPoolEmpty"))->isVisible());
        QTest::keyClick(scene.window(), Qt::Key_Escape);
        QTRY_VERIFY(scene.find(QStringLiteral("openMentorPool"))->hasActiveFocus());
        QVERIFY(scene.backend.poolRequests.isEmpty());
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }

    void mentorPoolPollsOnlyWhileOpenAndAllowsRevocation()
    {
        ChartScene scene;
        QVERIFY2(scene.create(QStringLiteral("dark"), 980), qPrintable(scene.errors));
        scene.controller.setRecordRegion(QStringLiteral("TC"));
        QVERIFY(scene.click(QStringLiteral("openMentorPool")));
        scene.backend.answerPool("TC", "browse", "ask", "idle");
        auto *list = scene.find(QStringLiteral("mentorPoolList"));
        auto *search = scene.find(QStringLiteral("mentorPoolSearch"));
        QVERIFY(search && list);
        QVERIFY(search->setProperty("text", QStringLiteral("Sample")));
        QTRY_COMPARE(list->property("count").toInt(), 30);
        QVERIFY(list->setProperty("contentY", 120.0));
        QVERIFY(scene.click(QStringLiteral("mentorPoolEnable"), true));
        scene.backend.answerPool("TC", "enable", "enabled", "refreshing");
        auto *refresh = scene.find(QStringLiteral("mentorPoolRefresh"));
        auto *status = scene.find(QStringLiteral("mentorPoolStatus"));
        QVERIFY(refresh && status);
        QVERIFY(!refresh->isEnabled());
        scene.backend.answerPool("TC", "browse", "enabled", "failed");
        QTRY_VERIFY(status->property("text").toString().contains(QStringLiteral("失败")));
        QCOMPARE(list->property("count").toInt(), 30);
        QCOMPARE(list->property("contentY").toDouble(), 120.0);
        QVERIFY(scene.capture(QStringLiteral("mentor-pool-failure.png")));
        QVERIFY(scene.click(QStringLiteral("mentorPoolRefresh")));
        scene.backend.answerPool("TC", "refresh", "enabled", "refreshing");
        QVERIFY(scene.click(QStringLiteral("mentorPoolDisable")));
        scene.backend.answerPool("TC", "disable", "disabled", "idle");
        QVERIFY(!refresh->isVisible());
        QVERIFY(scene.click(QStringLiteral("mentorPoolCN")));
        scene.backend.answerPool("CN", "browse", "enabled", "blocked");
        QVERIFY(!refresh->isVisible());
        QVERIFY(!scene.find(QStringLiteral("mentorPoolEnable"))->isVisible());
        QVERIFY(scene.click(QStringLiteral("mentorPoolDisable"), true));
        scene.backend.answerPool("CN", "disable", "disabled", "blocked");
        QVERIFY(scene.click(QStringLiteral("mentorPoolTC")));
        scene.backend.answerPool("TC", "browse", "enabled", "refreshing");
        QVERIFY(scene.click(QStringLiteral("mentorPoolClose")));
        QTest::qWait(1150);
        QVERIFY(scene.backend.poolRequests.isEmpty());
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }

    void regionFilterFollowsLanguageUntilPicked_data()
    {
        QTest::addColumn<int>("index");
        QTest::addColumn<QString>("selection");
        QTest::newRow("all-regions") << 0 << QString();
        QTest::newRow("same-as-default") << 3 << QStringLiteral("GLOBAL");
        QTest::newRow("unknown-region") << 4 << QStringLiteral("UNKNOWN");
    }

    void regionFilterFollowsLanguageUntilPicked()
    {
        QFETCH(int, index);
        QFETCH(QString, selection);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("desktop.ini"));
        mr::LanguageManager language(nullptr);
        language.initialize(QStringLiteral("en"));
        {
            ChartScene scene(path);
            QCOMPARE(scene.controller.recordRegion(), QStringLiteral("GLOBAL"));
            for (const auto *request : {"GetDashboardStats", "GetDungeonStats", "GetJobStats"}) {
                QCOMPARE(scene.backend.regionFilters.value(QLatin1String(request)).value(QStringLiteral("region")).toString(),
                         QStringLiteral("GLOBAL"));
            }
            QVERIFY2(scene.create(), qPrintable(scene.errors));
            auto *selector = scene.find(QStringLiteral("statisticsRegionFilter"));
            QVERIFY(selector);
            QCOMPARE(selector->property("currentValue").toString(), QStringLiteral("GLOBAL"));

            const QList<QPair<QString, QString>> defaults{{"zh-CN", "CN"}, {"zh-TW", "TC"}, {"ja", "GLOBAL"}};
            for (const auto &[code, region] : defaults) {
                language.setLanguage(code);
                QCoreApplication::processEvents();
                QCOMPARE(scene.controller.recordRegion(), region);
                QTRY_COMPARE(selector->property("currentValue").toString(), region);
            }

            QVERIFY(QMetaObject::invokeMethod(selector, "activated", index));
            QCOMPARE(scene.controller.recordRegion(), selection);
            language.setLanguage(QStringLiteral("zh-CN"));
            QCoreApplication::processEvents();
            QCOMPARE(scene.controller.recordRegion(), selection);
            QTRY_COMPARE(selector->property("currentValue").toString(), selection);
            scene.controller.setRecordRegion(QStringLiteral("invalid"));
            QCOMPARE(scene.controller.recordRegion(), selection);
        }

        ChartScene restarted(path);
        QCOMPARE(restarted.controller.recordRegion(), selection);
        const auto filter = restarted.backend.regionFilters.value(QStringLiteral("GetDashboardStats"));
        QCOMPARE(filter.contains(QStringLiteral("region")), !selection.isEmpty());
        QCOMPARE(filter.value(QStringLiteral("region")).toString(), selection);
    }

    // Owner decision 2026-11-19 (audit I1-1): the language only decides for an installation
    // with no records. One recorded region is shown, several mean every region, and a region
    // picked by hand is never replaced.
    void regionFilterFollowsTheRecordedRegionsBeforeTheLanguage_data()
    {
        QTest::addColumn<QStringList>("recorded");
        QTest::addColumn<QString>("expected");
        QTest::newRow("none") << QStringList() << QStringLiteral("GLOBAL");
        QTest::newRow("one") << QStringList{QStringLiteral("CN")} << QStringLiteral("CN");
        QTest::newRow("several") << QStringList{QStringLiteral("CN"), QStringLiteral("TC")} << QString();
    }

    void regionFilterFollowsTheRecordedRegionsBeforeTheLanguage()
    {
        QFETCH(QStringList, recorded);
        QFETCH(QString, expected);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        mr::LanguageManager language(nullptr);
        language.initialize(QStringLiteral("en"));
        ChartScene scene(directory.filePath(QStringLiteral("desktop.ini")));
        for (const QString &region : recorded)
            scene.backend.recordedRuns.insert(region, 3);
        QCOMPARE(scene.controller.recordRegion(), QStringLiteral("GLOBAL")); // nothing read yet
        scene.controller.refreshAll();
        QTRY_COMPARE(scene.controller.recordRegion(), expected);
        // Another interface language does not move a region that records decided.
        language.setLanguage(QStringLiteral("zh-TW"));
        QCoreApplication::processEvents();
        QCOMPARE(scene.controller.recordRegion(), recorded.isEmpty() ? QStringLiteral("TC") : expected);

        scene.controller.setRecordRegion(QStringLiteral("UNKNOWN"));
        scene.backend.recordedRuns.insert(QStringLiteral("GLOBAL"), 1);
        scene.controller.refreshAll();
        QTest::qWait(50);
        QCOMPARE(scene.controller.recordRegion(), QStringLiteral("UNKNOWN"));
    }

    void initTestCase()
    {
        QVERIFY(mrtest::registerShippingQml());
    }
    void preferencesPersistAndResetOnlyMainPage()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("desktop.ini"));
        {
            mr::AppSettings settings(path, nullptr);
            QVERIFY(settings.dungeonCategoryChartVisible());
            QVERIFY(settings.dungeonSpecialChartVisible());
            QVERIFY(settings.dungeonCategoryHiddenBuckets().isEmpty());
            QVERIFY(settings.dungeonSpecialHiddenBuckets().isEmpty());
            settings.setDungeonCategoryChartVisible(false);
            settings.setDungeonSpecialChartVisible(false);
            settings.setDungeonCategoryHiddenBuckets({QStringLiteral("trial:extreme"), QStringLiteral("trial:extreme"), QString()});
            settings.setDungeonSpecialHiddenBuckets({QStringLiteral("main-scenario"), QStringLiteral("future-category")});
        }
        mr::AppSettings restored(path, nullptr);
        QVERIFY(!restored.dungeonCategoryChartVisible());
        QVERIFY(!restored.dungeonSpecialChartVisible());
        QCOMPARE(restored.dungeonCategoryHiddenBuckets(), QStringList{QStringLiteral("trial:extreme")});
        QVERIFY(restored.dungeonSpecialHiddenBuckets().contains(QStringLiteral("future-category")));
        QSignalSpy changed(&restored, &mr::AppSettings::dungeonChartsChanged);
        restored.resetDungeonCharts();
        QCOMPARE(changed.size(), 1);
        QVERIFY(restored.dungeonCategoryChartVisible() && restored.dungeonSpecialChartVisible());
        QVERIFY(restored.dungeonCategoryHiddenBuckets().isEmpty() && restored.dungeonSpecialHiddenBuckets().isEmpty());
    }
    void selectionRecalculatesWithoutChangingCanonicalSnapshot()
    {
        mr::LanguageManager language{nullptr};
        language.initialize(QStringLiteral("zh-CN"));
        ChartScene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        QTRY_COMPARE(scene.controller.dungeons()->totalCompletedCount(), 100);
        const auto raw = scene.controller.dungeons()->specialDutyBreakdown();
        auto *chart = scene.find(QStringLiteral("dungeonSpecialPie"));
        QVERIFY(chart);
        QVERIFY(scene.click(QStringLiteral("customizeDungeonCharts")));
        QVERIFY(scene.click(QStringLiteral("specialBucket:main-scenario"), true));
        QTRY_COMPARE(chart->property("completedTotal").toDouble(), 40.0);
        const auto selected = qmlList(chart->property("selectedBuckets"));
        QCOMPARE(selected.size(), 3);
        QCOMPARE(selected[0].toMap().value("share").toDouble(), 0.75);
        QCOMPARE(selected[1].toMap().value("share").toDouble(), 0.25);
        QCOMPARE(scene.controller.dungeons()->specialDutyBreakdown(), raw);
        QCOMPARE(qmlList(chart->property("buckets")), raw);
        QCOMPARE(scene.find(QStringLiteral("dungeonCategoryPie"))->property("completedTotal").toDouble(), 100.0);
        QCOMPARE(chart->property("totalCaption").toString(), QString::fromUtf8("所选通关 40 次"));
        QVERIFY(scene.find(QStringLiteral("chartPage"))->setProperty("topLimit", 1));
        QCOMPARE(chart->property("completedTotal").toDouble(), 40.0);
        QCOMPARE(scene.controller.dungeons()->specialDutyBreakdown(), raw);
        auto updated = scene.backend.rows[1].toObject();
        updated[QStringLiteral("completed_count")] = 20;
        scene.backend.rows[1] = updated;
        scene.controller.dungeons()->reload();
        QTRY_COMPARE(chart->property("completedTotal").toDouble(), 30.0);
        QCOMPARE(scene.settings.dungeonSpecialHiddenBuckets(), QStringList{QStringLiteral("main-scenario")});
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }
    void hiddenStatisticsCatchUpOnceWithoutReplayingBars_data()
    {
        QTest::addColumn<bool>("jobs");
        QTest::newRow("dungeons") << false;
        QTest::newRow("jobs") << true;
    }

    void hiddenStatisticsCatchUpOnceWithoutReplayingBars()
    {
        QFETCH(bool, jobs);
        ChartScene scene;
        scene.backend.jobRows = {
            QJsonObject{{"job_id", 19}, {"attempt_count", 60}, {"completed_count", 60}},
            QJsonObject{{"job_id", 24}, {"attempt_count", 40}, {"completed_count", 40}}};
        const auto type = jobs ? QStringLiteral("JobsPage") : QStringLiteral("DungeonsPage");
        QVERIFY2(scene.create(QStringLiteral("light"), 1280, QStringLiteral("classic"), type),
                 qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        auto *page = scene.find(QStringLiteral("chartPage"));
        QVERIFY(page);
        mr::StatsRowsModel *model = jobs ? static_cast<mr::StatsRowsModel *>(scene.controller.jobs())
                                        : scene.controller.dungeons();
        QTRY_COMPARE(model->totalAttemptCount(), 100);
        QTRY_COMPARE(page->property("maxAttempts").toInt(), 60);
        const auto chartTotal = [&scene, jobs] {
            auto *chart = scene.find(jobs ? QStringLiteral("jobsDonut") : QStringLiteral("dungeonCategoryPie"));
            return chart ? chart->property(jobs ? "total" : "completedTotal").toInt() : -1;
        };
        QTRY_COMPARE(chartTotal(), 100);
        QSignalSpy rowsChanged(page, SIGNAL(rowsCacheChanged()));
        QSignalSpy breakdownChanged(page, jobs ? SIGNAL(rolesCacheChanged()) : SIGNAL(categoriesCacheChanged()));
        QVERIFY(rowsChanged.isValid() && breakdownChanged.isValid());
        QVERIFY(page->setProperty("presentationActive", false));
        if (!jobs)
            QVERIFY(page->setProperty("topLimit", 1));
        auto &rows = jobs ? scene.backend.jobRows : scene.backend.rows;
        for (const int count : {75, 90}) {
            auto row = rows.at(0).toObject();
            row.insert("attempt_count", count);
            row.insert("completed_count", count);
            rows[0] = row;
            model->reload();
            QTRY_COMPARE(model->maxAttemptCount(), count);
            QCOMPARE(page->property("maxAttempts").toInt(), 60);
            QCOMPARE(chartTotal(), 100);
            QCOMPARE(rowsChanged.count(), 0);
            QCOMPARE(breakdownChanged.count(), 0);
        }
        QVERIFY(page->setProperty("presentationActive", true));
        QTRY_COMPARE(chartTotal(), 130);
        QCOMPARE(page->property("maxAttempts").toInt(), 90);
        QCOMPARE(qmlList(page->property("rowsCache")).size(), jobs ? 2 : 1);
        if (!jobs) {
            QCOMPARE(page->property("totalAttempts").toInt(), 130);
            QCOMPARE(scene.find(QStringLiteral("dungeonSpecialPie"))->property("completedTotal").toInt(), 130);
        }
        QVERIFY(!page->property("barsEntering").toBool());
        QVERIFY(page->setProperty("presentationActive", false));
        QVERIFY(page->setProperty("presentationActive", true));
        QCOMPARE(rowsChanged.count(), 1);
        QCOMPARE(breakdownChanged.count(), 1);
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }

    // Audit 2026-12-02, K3-3: the 出现次数 bars rise when the page is entered, the whole column
    // within the list's reveal (400 ms, each rise 300 ms), and bars a reload builds take their
    // length at once instead of rising again.
    void attemptBarsRiseOnEntryNotOnEveryReload()
    {
        ChartScene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        QTRY_COMPARE(scene.controller.dungeons()->totalCompletedCount(), 100);
        auto *page = scene.find(QStringLiteral("chartPage"));
        QVERIFY(page);
        // Motion on from here: whether a bar rises is decided as it is built.
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), false);
        const auto bars = [&scene] {
            return mrtest::findVisualItems(scene.window()->contentItem(), QStringLiteral("dungeonAttemptBar"));
        };
        QTRY_COMPARE(bars().size(), 3);
        // A reload builds the rows again, here as a shorter list: nothing rises.
        QVERIFY(page->setProperty("topLimit", 2));
        QTRY_COMPARE(bars().size(), 2);
        const auto reloaded = bars();
        for (auto *bar : reloaded) {
            QVERIFY(!bar->property("growing").toBool());
            QCOMPARE(bar->property("grown").toReal(), 1.0);
        }
        // Entering the page: every bar rises, top first, the last one starting early enough to
        // end within the reveal.
        QVERIFY(QMetaObject::invokeMethod(page, "enterBars"));
        const auto entered = bars();
        for (auto *bar : entered)
            QVERIFY(bar->property("growing").toBool());
        QVERIFY(entered[0]->property("delay").toInt() < entered[1]->property("delay").toInt());
        QVERIFY(entered[1]->property("delay").toInt() <= 100);
        QTRY_VERIFY(!entered[1]->property("growing").toBool());
        QCOMPARE(entered[1]->property("grown").toReal(), 1.0);
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }
    // The same for the 职业统计 page's 次数 bars (JobsPage carries its own copy of the 12-02 K3-3
    // fix; audit 2026-12-06, K3-4).
    void jobAttemptBarsRiseOnEntryNotOnEveryReload()
    {
        ChartScene scene;
        scene.backend.jobRows = {
            QJsonObject{{"job_id", 19}, {"job_name", QString::fromUtf8("骑士")}, {"attempt_count", 13}, {"completed_count", 12}},
            QJsonObject{{"job_id", 21}, {"job_name", QString::fromUtf8("战士")}, {"attempt_count", 4}, {"completed_count", 3}}};
        QVERIFY2(scene.create(QStringLiteral("light"), 1280, QStringLiteral("classic"), QStringLiteral("JobsPage")),
                 qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        auto *page = scene.find(QStringLiteral("chartPage"));
        QVERIFY(page);
        const auto bars = [&scene] {
            return mrtest::findVisualItems(scene.window()->contentItem(), QStringLiteral("jobAttemptBar"));
        };
        QTRY_COMPARE(bars().size(), 2);
        // Motion on from here: whether a bar rises is decided as it is built.
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), false);
        // A reload builds the rows again, here with a third job, so at least one bar is new whether
        // or not the Repeater keeps the delegates of unchanged rows: none takes its length rising.
        scene.backend.jobRows.append(QJsonObject{{"job_id", 24}, {"job_name", QString::fromUtf8("白魔法师")},
                                                 {"attempt_count", 2}, {"completed_count", 2}});
        scene.controller.jobs()->reload();
        QTRY_COMPARE(bars().size(), 3);
        const auto reloaded = bars();
        for (auto *bar : reloaded) {
            QVERIFY(!bar->property("growing").toBool());
            QCOMPARE(bar->property("grown").toReal(), 1.0);
        }
        // Entering the page: both bars rise, the top one first.
        QVERIFY(QMetaObject::invokeMethod(page, "enterBars"));
        const auto entered = bars();
        QCOMPARE(entered.size(), 3);
        for (auto *bar : entered)
            QVERIFY(bar->property("growing").toBool());
        QVERIFY(entered[0]->property("delay").toInt() < entered[1]->property("delay").toInt());
        QTRY_VERIFY(!entered[1]->property("growing").toBool());
        QCOMPARE(entered[1]->property("grown").toReal(), 1.0);
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }
    void typeColoursAreTheDarkSetInBothThemes_data()
    {
        // 四人迷宫 / 讨伐歼灭战 / 极神 / 大型任务 / 团队任务 / 行会令 / 主线副本: the dark
        // column of the prototype's 副本类型配色 table, per style.
        QTest::addColumn<QStringList>("tones");
        QTest::newRow("classic") << QStringList{"#6195f8", "#dc7401", "#d11929", "#037da1", "#7954d1", "#2ca656", "#e0b242"};
        QTest::newRow("eorzea") << QStringList{"#5e8fcf", "#d67f35", "#c63944", "#63c9e6", "#9353b1", "#52d47f", "#dbb611"};
        QTest::newRow("harendotes") << QStringList{"#66b4e3", "#ef5925", "#b71910", "#009390", "#9577cf", "#7dcf92", "#c3990a"};
    }
    void typeColoursAreTheDarkSetInBothThemes()
    {
        QFETCH(QStringList, tones);
        mr::LanguageManager language{nullptr};
        language.initialize(QStringLiteral("zh-CN"));
        ChartScene scene;
        // Only a type that was cleared has a swatch, so every type is: 四人迷宫
        // (two duties, one of them 主线副本), 讨伐歼灭战, 极神 (content 63), 大型任务,
        // 团队任务 and 行会令, in falling counts, which is the legend's order.
        const auto cleared = [](const QJsonValue &id, const char *category, int completions) {
            return QJsonObject{{"content_id", id}, {"duty_category", QString::fromUtf8(category)},
                               {"completed_count", completions}, {"attempt_count", completions}};
        };
        scene.backend.rows = {cleared(15, "四人迷宫", 20), cleared(1, "四人迷宫", 10), cleared(999999, "讨伐歼灭战", 9),
                              cleared(63, "讨伐歼灭战", 8), cleared(QJsonValue::Null, "大型任务", 7),
                              cleared(QJsonValue::Null, "团队任务", 6), cleared(42, "行会令", 5)};
        QVERIFY2(scene.create(QStringLiteral("dark"), 1280, QString::fromLatin1(QTest::currentDataTag())),
                 qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        QTRY_COMPARE(scene.controller.dungeons()->totalCompletedCount(), 65);
        auto *types = scene.find(QStringLiteral("dungeonCategoryPie"));
        auto *special = scene.find(QStringLiteral("dungeonSpecialPie"));
        QVERIFY(types && special);
        const auto swatch = [](QQuickItem *chart, int row) {
            auto *found = findVisualItem(chart, QStringLiteral("shareDonutSwatch%1").arg(row));
            return found ? found->property("color").value<QColor>().name() : QString();
        };
        QString quietInDark;
        for (const QString &theme : {QStringLiteral("dark"), QStringLiteral("light")}) {
            scene.controller.setThemeMode(theme);
            QTRY_COMPARE(scene.controller.isDark(), theme == QLatin1String("dark"));
            for (int row = 0; row < 6; ++row)
                QTRY_COMPARE(swatch(types, row), tones.at(row));
            QTRY_COMPARE(swatch(special, 0), tones.at(6));
            // 行会令 is the same colour in both charts.
            QTRY_COMPARE(swatch(special, 1), tones.at(5));
            // 其他副本 is the quiet neutral, which follows the theme.
            const QString quiet = swatch(special, 2);
            QVERIFY(!quiet.isEmpty() && !tones.contains(quiet));
            if (theme == QLatin1String("dark"))
                quietInDark = quiet;
            else
                QVERIFY(quiet != quietInDark);
            QVERIFY(scene.capture(QString::fromLatin1(QTest::currentDataTag()) + QLatin1Char('-') + theme
                                  + QStringLiteral("-type-colours.png")));
        }
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }
    // The ring (docs/ui-design.md §4.3): the total in the middle, a legend row
    // per type that was cleared in falling order with the rest folded into one
    // row, the item under the pointer or the keyboard focus picked out, and a
    // click or Enter opening that item's completed runs in 历史记录.
    void ringPicksOutOneItemAndOpensItsRuns()
    {
        mr::LanguageManager language{nullptr};
        language.initialize(QStringLiteral("zh-CN"));
        ChartScene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        QTRY_COMPARE(scene.controller.dungeons()->totalCompletedCount(), 100);
        auto *types = scene.find(QStringLiteral("dungeonCategoryPie"));
        auto *special = scene.find(QStringLiteral("dungeonSpecialPie"));
        QVERIFY(types && special);
        const QString guildhests = QString::fromUtf8("行会令");

        // 四人迷宫 70 and 行会令 30 of 100; the four types nobody cleared share a row.
        QTRY_COMPARE(chartText(types, "shareDonutLabel0"), QString::fromUtf8("四人迷宫"));
        QCOMPARE(chartText(types, "shareDonutCount0"), QString::fromUtf8("70 次"));
        QCOMPARE(chartText(types, "shareDonutShare0"), QStringLiteral("70.0%"));
        QCOMPARE(chartText(types, "shareDonutLabel1"), guildhests);
        QVERIFY(!findVisualItem(types, QStringLiteral("shareDonutRow2")));
        QCOMPARE(chartText(types, "shareDonutZeroLabel"), QString::fromUtf8("讨伐歼灭战 · 极神 · 大型任务 · 团队任务"));
        QCOMPARE(chartText(types, "shareDonutNumber"), QStringLiteral("100"));
        QCOMPARE(chartText(types, "shareDonutCaption"), QString::fromUtf8("通关次数"));
        QVERIFY(!findVisualItem(types, QStringLiteral("shareDonutShare"))->isVisible());
        QVERIFY(findVisualItem(types, QStringLiteral("compositionHint"))->isVisible());
        QVERIFY(!findVisualItem(types, QStringLiteral("shareDonutTrack"))->isVisible());

        // The pointer on a legend row: that item in the middle, the other segment faded.
        auto *first = findVisualItem(types, QStringLiteral("shareDonutSegment0"));
        auto *second = findVisualItem(types, QStringLiteral("shareDonutSegment1"));
        QVERIFY(first && second);
        QTest::mouseMove(scene.window(), sceneCentre(findVisualItem(types, QStringLiteral("shareDonutRow1"))));
        QTRY_COMPARE(types->property("highlightedKey").toString(), QString::fromUtf8("category:行会令"));
        QCOMPARE(chartText(types, "shareDonutNumber"), QStringLiteral("30"));
        // The figure is the rolling one (ControlMotionTests covers its roll); this
        // scene reduces motion, so here it is simply there.
        const QVariant rolling = findVisualItem(types, QStringLiteral("shareDonutNumber"))->property("rolling");
        QVERIFY(rolling.isValid() && !rolling.toBool());
        QCOMPARE(chartText(types, "shareDonutCaption"), guildhests);
        QVERIFY(findVisualItem(types, QStringLiteral("shareDonutShare"))->isVisible());
        QCOMPARE(chartText(types, "shareDonutShare"), QStringLiteral("30.0%"));
        QTRY_COMPARE(first->opacity(), 0.28);
        QCOMPARE(second->opacity(), 1.0);
        QTRY_COMPARE(second->property("strokeWidth").toDouble(), 23.0);
        QCOMPARE(first->property("strokeWidth").toDouble(), 18.0);
        QCOMPARE(special->property("highlightedKey").toString(), QString());
        QVERIFY(scene.capture(QStringLiteral("ring-row-hover.png")));
        QTest::mouseMove(scene.window(), QPoint(2, 2));
        QTRY_COMPARE(types->property("highlightedKey").toString(), QString());
        QCOMPARE(chartText(types, "shareDonutNumber"), QStringLiteral("100"));
        QTRY_COMPARE(first->opacity(), 1.0);

        // Keyboard focus does the same, Tab moves on, and Enter opens the runs:
        // the type, 通关, and the statistics pages' region.
        scene.controller.setRecordRegion(QStringLiteral("CN"));
        QTRY_COMPARE(scene.controller.dungeons()->totalCompletedCount(), 100);
        QTRY_VERIFY(findVisualItem(types, QStringLiteral("shareDonutRow0")));
        findVisualItem(types, QStringLiteral("shareDonutRow0"))->forceActiveFocus(Qt::TabFocusReason);
        QTRY_COMPARE(types->property("highlightedKey").toString(), QString::fromUtf8("category:四人迷宫"));
        QCOMPARE(chartText(types, "shareDonutNumber"), QStringLiteral("70"));
        QTest::keyClick(scene.window(), Qt::Key_Tab);
        QTRY_COMPARE(types->property("highlightedKey").toString(), QString::fromUtf8("category:行会令"));
        QVERIFY(scene.capture(QStringLiteral("ring-keyboard-focus.png")));
        QCOMPARE(scene.controller.currentPage(), 0);
        QTest::keyClick(scene.window(), Qt::Key_Return);
        QTRY_COMPARE(scene.controller.currentPage(), 1);
        QVariantMap filter = scene.controller.historyFilter();
        QCOMPARE(filter.value(QStringLiteral("duty_category")).toList(), QVariantList{guildhests});
        QCOMPARE(filter.value(QStringLiteral("result")).toList(), QVariantList{QStringLiteral("COMPLETED")});
        QCOMPARE(filter.value(QStringLiteral("region")).toString(), QStringLiteral("CN"));
        QVERIFY(!filter.contains(QStringLiteral("content_id")));

        checkRingSegmentsOpenTheirRuns(scene, special);
        if (QTest::currentTestFailed())
            return;
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }
    void controlsRemainReachableAndLabelsFollowLanguage_data()
    {
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("theme");
        QTest::addColumn<int>("width");
        QTest::newRow("zh-light-wide") << QStringLiteral("zh-CN") << QStringLiteral("light") << 1280;
        QTest::newRow("en-dark-narrow") << QStringLiteral("en") << QStringLiteral("dark") << 720;
        QTest::newRow("ja-light-narrow") << QStringLiteral("ja") << QStringLiteral("light") << 720;
        QTest::newRow("tw-dark-wide") << QStringLiteral("zh-TW") << QStringLiteral("dark") << 1280;
    }
    void zeroSelectedCompletionsAndNewBucketsStayDefined()
    {
        ChartScene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QTRY_COMPARE(scene.controller.dungeons()->totalCompletedCount(), 100);
        const auto raw = scene.controller.dungeons()->categoryBreakdown();
        QStringList hidden;
        QSet<QString> keys;
        for (const auto &value : raw) {
            const auto bucket = value.toMap();
            const QString key = bucket.value("key").toString();
            QVERIFY(!key.isEmpty() && !keys.contains(key));
            keys.insert(key);
            if (bucket.value("completed_count").toInt() > 0)
                hidden.append(key);
        }
        scene.settings.setDungeonCategoryHiddenBuckets(hidden);
        auto *chart = scene.find(QStringLiteral("dungeonCategoryPie"));
        QVERIFY(chart);
        QTRY_COMPARE(chart->property("completedTotal").toDouble(), 0.0);
        const auto zeroSelection = qmlList(chart->property("selectedBuckets"));
        QVERIFY(!zeroSelection.isEmpty());
        for (const auto &value : zeroSelection)
            QVERIFY(value.toMap().value("share").isNull());
        // Nothing left to draw: no rows, the reason instead, and a 0 in the ring.
        QTRY_VERIFY(!findVisualItem(chart, QStringLiteral("shareDonutRow0")));
        QVERIFY(findVisualItem(chart, QStringLiteral("shareDonutEmpty"))->isVisible());
        QCOMPARE(findVisualItem(chart, QStringLiteral("shareDonutNumber"))->property("text").toString(), QStringLiteral("0"));
        scene.backend.rows.append(QJsonObject{{"content_id", QJsonValue::Null},
            {"duty_category", QString::fromUtf8("新增分类")}, {"completed_count", 5}, {"attempt_count", 5}});
        scene.controller.dungeons()->reload();
        QTRY_COMPARE(chart->property("completedTotal").toDouble(), 5.0);
        QCOMPARE(scene.settings.dungeonCategoryHiddenBuckets().size(), hidden.size());
        const auto selected = qmlList(chart->property("selectedBuckets"));
        bool foundNewBucket = false;
        for (const auto &value : selected) {
            const auto bucket = value.toMap();
            if (bucket.value("key").toString() == QString::fromUtf8("category:新增分类")) {
                foundNewBucket = true;
                QCOMPARE(bucket.value("share").toDouble(), 1.0);
            }
        }
        QVERIFY(foundNewBucket);
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }
    void controlsRemainReachableAndLabelsFollowLanguage()
    {
        QFETCH(QString, code);
        QFETCH(QString, theme);
        QFETCH(int, width);
        mr::LanguageManager language{nullptr};
        language.initialize(code);
        ChartScene scene;
        QVERIFY2(scene.create(theme, width), qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        QTRY_COMPARE(scene.controller.dungeons()->totalCompletedCount(), 100);
        QVERIFY(scene.click(QStringLiteral("customizeDungeonCharts")));
        auto *chart = scene.find(QStringLiteral("dungeonSpecialPie"));
        QVERIFY(scene.click(QStringLiteral("specialBucket:main-scenario")));
        QTRY_COMPARE(chart->property("completedTotal").toDouble(), 40.0);
        const QString originalLabel = scene.find(QStringLiteral("specialBucket:main-scenario"))->property("text").toString();
        QVERIFY(!originalLabel.isEmpty());
        language.setLanguage(code == QLatin1String("en") ? QStringLiteral("ja") : QStringLiteral("en"));
        QTRY_VERIFY(scene.find(QStringLiteral("specialBucket:main-scenario"))->property("text").toString() != originalLabel);
        QVERIFY(!scene.find(QStringLiteral("specialBucket:main-scenario"))->property("checked").toBool());
        QTRY_COMPARE(chart->property("completedTotal").toDouble(), 40.0);
        language.setLanguage(code);
        QTRY_COMPARE(scene.find(QStringLiteral("specialBucket:main-scenario"))->property("text").toString(), originalLabel);
        QVERIFY(scene.capture(QString::fromLatin1(QTest::currentDataTag()) + QStringLiteral("-customized.png")));
        QVERIFY(scene.click(QStringLiteral("categoryChartVisibility")));
        QVERIFY(scene.click(QStringLiteral("customizeDungeonCharts")));
        QVERIFY(scene.capture(QString::fromLatin1(QTest::currentDataTag()) + QStringLiteral("-selected-view.png")));
        QVERIFY(scene.click(QStringLiteral("customizeDungeonCharts")));
        QVERIFY(scene.click(QStringLiteral("categoryChartVisibility")));
        const QVariantList breakdown = scene.controller.dungeons()->specialDutyBreakdown();
        for (const auto &value : breakdown) {
            const QString key = value.toMap().value("key").toString();
            if (key != QLatin1String("main-scenario"))
                QVERIFY(scene.click(QStringLiteral("specialBucket:") + key));
        }
        QTRY_COMPARE(qmlList(chart->property("selectedBuckets")).size(), 0);
        QCOMPARE(chart->property("completedTotal").toDouble(), 0.0);
        QVERIFY(findVisualItem(chart, QStringLiteral("shareDonutEmpty"))->isVisible());
        QVERIFY(scene.capture(QString::fromLatin1(QTest::currentDataTag()) + QStringLiteral("-empty.png")));
        QVERIFY(scene.click(QStringLiteral("categoryChartVisibility")));
        QVERIFY(scene.click(QStringLiteral("customizeDungeonCharts")));
        QVERIFY(scene.capture(QString::fromLatin1(QTest::currentDataTag()) + QStringLiteral("-empty-view.png")));
        QVERIFY(scene.click(QStringLiteral("customizeDungeonCharts")));
        QVERIFY(scene.click(QStringLiteral("categoryChartVisibility")));
        // Reset restores chart bindings after a language retranslation destroyed
        // and recreated the category delegates.
        QVERIFY(scene.click(QStringLiteral("categoryChartVisibility")));
        QVERIFY(scene.click(QStringLiteral("specialChartVisibility")));
        QVERIFY(!scene.find(QStringLiteral("dungeonCategoryPie"))->isVisible() && !chart->isVisible());
        QVERIFY(scene.find(QStringLiteral("customizeDungeonCharts"))->isVisible());
        QVERIFY(scene.find(QStringLiteral("resetDungeonCharts"))->isVisible());
        QVERIFY(scene.capture(QString::fromLatin1(QTest::currentDataTag()) + QStringLiteral("-hidden.png")));
        QVERIFY(scene.click(QStringLiteral("resetDungeonCharts"), true));
        QTRY_VERIFY(scene.find(QStringLiteral("dungeonCategoryPie"))->isVisible() && chart->isVisible());
        QTRY_COMPARE(chart->property("completedTotal").toDouble(), 100.0);
        QVERIFY(scene.settings.dungeonSpecialHiddenBuckets().isEmpty());
        QVERIFY(scene.capture(QString::fromLatin1(QTest::currentDataTag()) + QStringLiteral("-restored.png")));
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(DungeonChartDisplay)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
#ifdef Q_OS_WIN
    const int fontId = QFontDatabase::addApplicationFont(QDir(qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows"))).filePath(QStringLiteral("Fonts/msyh.ttc")));
    if (fontId >= 0) {
        QFont font = QGuiApplication::font();
        font.setFamilies(QFontDatabase::applicationFontFamilies(fontId));
        QGuiApplication::setFont(font);
    }
#endif
    DungeonChartDisplayTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DungeonChartDisplayTests.moc"
