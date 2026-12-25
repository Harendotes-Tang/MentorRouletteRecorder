// The dungeon statistics page on the shipping QML: the page readable at every width, theme and top-N,
// hidden zero placeholders, job and role rings, the joined-in-progress column and the empty and
// read-failure states. The composition model itself is DungeonCompositionTests.cpp.

#include "DesktopTestRunner.h"
#include "DungeonCompositionFixture.h"
#include "CollectorRefusalTestSupport.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "DutyCatalog.h"
#include "Formatters.h"
#include "GameNames.h"
#include "IBackend.h"
#include "JobCatalog.h"
#include "LanguageManager.h"
#include "RoleCatalog.h"
#include "StatsModels.h"

#include <QDir>
#include <QFile>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <QTimer>
#include <algorithm>
#include <limits>
#include <memory>
#include <tuple>
#include <utility>

namespace {
class DungeonStatisticsPageTests : public QObject
{
    Q_OBJECT

private:
    static void verifyJobPlaceholderProjection(Scene &scene, const mr::LanguageManager &language, QQuickItem *page, int unknown)
    {
        QTRY_COMPARE(scene.controller.jobs()->totalAttemptCount(), 6 + unknown);
        QTRY_COMPARE(qmlList(page->property("rowsCache")).size(), unknown ? 6 : 5);
        QTRY_COMPARE(scene.repeaterCount("jobsTableRows"), unknown ? 6 : 5);
        QTRY_COMPARE(qmlList(page->property("rolesCache")).size(), unknown ? 7 : 6);
        // The ring's legend: a row for 坦克, 治疗, 其他 and, when it counts
        // something, 未知; the three roles nobody played share the folded row.
        const int legendRows = unknown ? 4 : 3;
        QTRY_VERIFY(scene.item(QStringLiteral("shareDonutRow") + QString::number(legendRows - 1)));
        QTRY_VERIFY(!scene.item(QStringLiteral("shareDonutRow") + QString::number(legendRows)));
        QCOMPARE(scene.item(QStringLiteral("shareDonutNumber"))->property("text").toString(),
                 QString::number(6 + unknown));
        QCOMPARE(scene.item(QStringLiteral("shareDonutZeroLabel"))->property("text").toString()
                     .split(QStringLiteral(" · ")).size(), 3);
        QCOMPARE(scene.controller.jobs()->topRows(0).size(), 8);
        const auto rawRoles = scene.controller.jobs()->roleBreakdown();
        QCOMPARE(rawRoles.size(), 7);
        QCOMPARE(rawRoles.last().toMap().value("attempt_count").toInt(), unknown);
        QCOMPARE(rawRoles[1].toMap().value("attempt_count").toInt(), 3);
        QCOMPARE(rawRoles[5].toMap().value("attempt_count").toInt(), 2);
        int roleTotal = 0;
        for (const QVariant &role : rawRoles) roleTotal += role.toMap().value("attempt_count").toInt();
        QCOMPARE(roleTotal, scene.controller.jobs()->totalAttemptCount());
        const auto shown = qmlList(page->property("rowsCache"));
        QVERIFY(std::ranges::any_of(shown, [](const QVariant &row) {
            return row.toMap().value("job_name").toString() == QString::fromUtf8("未收录职业名称");
        }));
        const auto nameOnly = shown[shown.size() - 2].toMap();
        QCOMPARE(nameOnly.value("job_name").toString(), QString::fromUtf8("白魔法师"));
        QVERIFY(nameOnly.value("job_id").isNull());
        QCOMPARE(nameOnly.value("role_group").toString(), QString::fromUtf8("治疗"));
        auto *tableRow = scene.item(QStringLiteral("jobsTableRow") + QString::number(shown.size() - 2));
        QVERIFY(tableRow);
        auto *role = findVisualItem(tableRow, QStringLiteral("jobRowRole"));
        QVERIFY(role);
        QCOMPARE(role->property("role").toString(), QString::fromUtf8("治疗"));
        auto *header = scene.item(QStringLiteral("jobsHeader"));
        QVERIFY(header);
        QCOMPARE(header->property("subtitle").toString().isEmpty(), unknown == 0);
        if (unknown)
            QCOMPARE(header->property("subtitle").toString(), language.code() == QLatin1String("en")
                     ? QStringLiteral("Runs with an unknown job: 2") : QString::fromUtf8("未知职业 2 次"));
        QCOMPARE(page->property("unknownCount").toInt(), unknown);
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(QFile::exists(QStringLiteral(":/i18n/mentor_recorder_en.qm")));
        QVERIFY(mrtest::registerShippingQml());
    }

    void realPageIsReadableAndTopNIndependent_data()
    {
        QTest::addColumn<QString>("theme");
        QTest::addColumn<QString>("style");
        QTest::addColumn<int>("width");
        QTest::addColumn<bool>("graphs");
        for (const QString &theme : {QStringLiteral("light"), QStringLiteral("dark")}) {
            for (const QString &style : {QStringLiteral("classic"), QStringLiteral("eorzea"), QStringLiteral("harendotes")}) {
                for (const int width : {1280, 720}) {
                    for (const bool graphs : {true, false}) {
                        const QByteArray name = (theme + QLatin1Char('-') + style + QLatin1Char('-')
                                                 + QString::number(width) + (graphs ? "-graphs" : "-fallback")).toUtf8();
                        QTest::newRow(name.constData()) << theme << style << width << graphs;
                    }
                }
            }
        }
    }

    void realPageIsReadableAndTopNIndependent()
    {
        QFETCH(QString, theme);
        QFETCH(QString, style);
        QFETCH(int, width);
        QFETCH(bool, graphs);
        Scene scene;
        scene.backend.rows[2] = duty(63, QString::fromUtf8("讨伐歼灭战"), 5);
        // Identical content IDs from two regions remain distinct in both the
        // ranking and the detail table, including when their recorded names match.
        auto cn = scene.backend.rows[0].toObject();
        cn.insert("region", "CN");
        auto tc = cn;
        tc.insert("region", "TC");
        tc.insert("completed_count", 2);
        scene.backend.rows[0] = cn;
        scene.backend.rows[1] = tc;
        QVERIFY2(scene.create(theme, style, width, graphs), qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        QTRY_COMPARE(scene.controller.dungeons()->totalCompletedCount(), static_cast<qint64>(42));
        auto *page = scene.item(QStringLiteral("dungeonsPage"));
        auto *category = scene.item(QStringLiteral("dungeonCategoryPie"));
        auto *special = scene.item(QStringLiteral("dungeonSpecialPie"));
        auto *grid = scene.item(QStringLiteral("dungeonCompositionGrid"));
        QVERIFY(page && category && special && grid);
        QTRY_COMPARE(category->property("completedTotal").toDouble(), 42.0);
        const auto labelledCount = [&](const QString &region) {
            int found = 0;
            const QString suffix = QStringLiteral(" · ") + mr::Formatters::regionLabel(region);
            const auto visit = [&](const auto &self, QQuickItem *item) -> void {
                if (item->property("text").toString().endsWith(suffix)) ++found;
                const QList<QQuickItem *> children = item->childItems();
                for (auto *child : children) self(self, child);
            };
            visit(visit, scene.window()->contentItem());
            return found;
        };
        QTRY_VERIFY(labelledCount(QStringLiteral("CN")) >= 2);
        QTRY_VERIFY(labelledCount(QStringLiteral("TC")) >= 2);
        QCOMPARE(special->property("completedTotal").toDouble(), 42.0);
        QCOMPARE(grid->property("columns").toInt(), width >= 1000 ? 2 : 1);
        auto *charts = scene.item(QStringLiteral("dungeonChartsColumn"));
        auto *attempts = scene.item(QStringLiteral("dungeonAttemptsCard"));
        auto *table = scene.item(QStringLiteral("dungeonTableCard"));
        QVERIFY(charts && attempts && table);
        QCOMPARE(category->parentItem(), charts);
        QCOMPARE(special->parentItem(), charts);
        QCOMPARE(attempts->parentItem(), charts);
        QTRY_VERIFY(special->y() >= category->y() + category->height());
        QTRY_VERIFY(attempts->y() >= special->y() + special->height());
        if (grid->property("columns").toInt() == 2) {
            QTRY_VERIFY(table->mapToItem(page, QPointF()).x()
                        >= charts->mapToItem(page, QPointF()).x() + charts->width());
            QVERIFY(qAbs(charts->mapToItem(page, QPointF()).y()
                         - table->mapToItem(page, QPointF()).y()) <= 0.5);
        } else {
            QTRY_VERIFY(table->mapToItem(page, QPointF()).y()
                        >= charts->mapToItem(page, QPointF()).y() + charts->height());
        }
        const QVariantList before = qmlList(special->property("buckets"));
        const QVariantList categoriesBefore = qmlList(category->property("buckets"));
        QCOMPARE(count(categoriesBefore, "极神"), static_cast<qint64>(5));
        QCOMPARE(before.size(), 4);
        QVERIFY(page->setProperty("topLimit", 0));
        QCOMPARE(qmlList(special->property("buckets")), before);
        QCOMPARE(qmlList(category->property("buckets")), categoriesBefore);
        QVERIFY(page->setProperty("topLimit", 20));
        QCOMPARE(qmlList(special->property("buckets")), before);
        QCOMPARE(qmlList(category->property("buckets")), categoriesBefore);
        // Both cards and every legend cell must fit the page/card at minimum width.
        for (QQuickItem *chart : {category, special}) {
            QTRY_VERIFY(chart->width() > 0 && chart->height() > 0);
            const QPointF position = chart->mapToItem(page, QPointF());
            QVERIFY(position.x() >= -0.5);
            QVERIFY(position.x() + chart->width() <= page->width() + 0.5);
            // The ring, and the legend row of every type that was cleared (the
            // rest share one folded row), stay inside the card.
            QVERIFY(findVisualItem(chart, QStringLiteral("shareDonutLegend")));
            int rows = 0;
            while (findVisualItem(chart, QStringLiteral("shareDonutRow") + QString::number(rows)))
                ++rows;
            QVERIFY(rows > 0);
            auto *folded = findVisualItem(chart, QStringLiteral("shareDonutZeroRow"));
            QVERIFY(folded);
            // 副本类型 has types nobody cleared here; every 主线 / 行会令 group has runs.
            QCOMPARE(rows, chart == category ? 5 : 4);
            QCOMPARE(folded->isVisible(), rows < qmlList(chart->property("visibleBuckets")).size());
            QCOMPARE(folded->isVisible(), chart == category);
            QList<QQuickItem *> cells{findVisualItem(chart, QStringLiteral("shareDonutRing")), folded};
            for (int index = 0; index < rows; ++index) {
                auto *count = findVisualItem(chart, QStringLiteral("shareDonutCount") + QString::number(index));
                auto *share = findVisualItem(chart, QStringLiteral("shareDonutShare") + QString::number(index));
                QVERIFY(count && share);
                QTRY_VERIFY(count->width() > 0 && share->width() > 0);
                const QPointF countEnd = count->mapToItem(chart, QPointF(count->width(), 0));
                const QPointF shareStart = share->mapToItem(chart, QPointF());
                QVERIFY2(shareStart.x() - countEnd.x() <= 12.0,
                         "Completion count and percentage must stay together, not at opposite card edges");
                cells << findVisualItem(chart, QStringLiteral("shareDonutSwatch") + QString::number(index))
                      << findVisualItem(chart, QStringLiteral("shareDonutLabel") + QString::number(index))
                      << count << share;
            }
            for (QQuickItem *cell : std::as_const(cells)) {
                QVERIFY(cell);
                const QPointF cellPosition = cell->mapToItem(chart, QPointF());
                QVERIFY2(cellPosition.x() >= -0.5
                         && cellPosition.x() + cell->width() <= chart->width() + 0.5,
                         qPrintable(cell->objectName()));
            }
        }
        QTest::qWait(80); // Allow the actual Canvas scene graph to paint, then inspect the PNG.
        const QImage image = scene.window()->grabWindow();
        QVERIFY(!image.isNull());
        const QString evidence = qEnvironmentVariable("MR_COMPOSITION_SCREENSHOT_DIR");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            QVERIFY(image.save(QDir(evidence).absoluteFilePath(
                QString::fromLatin1(QTest::currentDataTag()) + QStringLiteral(".png"))));
        }
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }

    void keyboardOpensTheSameHistoryAsTheStatisticsRow_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<int>("key");
        QTest::newRow("ranking") << QStringLiteral("dungeonAttemptRow0") << static_cast<int>(Qt::Key_Return);
        QTest::newRow("detail") << QStringLiteral("dungeonTableRow0") << static_cast<int>(Qt::Key_Enter);
        QTest::newRow("job") << QStringLiteral("jobsTableRow0") << static_cast<int>(Qt::Key_Space);
    }

    void keyboardOpensTheSameHistoryAsTheStatisticsRow()
    {
        QFETCH(QString, name);
        QFETCH(int, key);
        Scene scene;
        const bool job = name.startsWith(QStringLiteral("jobs"));
        auto row = duty(15, QStringLiteral("四人迷宫"), 3);
        row.insert("region", "TC");
        scene.backend.rows = {row};
        scene.backend.jobRows = {QJsonObject{{"job_id", 19}, {"job_name", QStringLiteral("骑士")},
                                            {"attempt_count", 3}, {"completed_count", 3}}};
        QVERIFY2(scene.create(QStringLiteral("light"), QStringLiteral("classic"), 720, false,
                              job ? QStringLiteral("JobsPage") : QStringLiteral("DungeonsPage")), qPrintable(scene.errors));
        auto *window = scene.window();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        QTRY_VERIFY(scene.item(name) && scene.item(name)->width() > 0);
        auto *target = scene.item(name);
        auto *previous = target->nextItemInFocusChain(false);
        QVERIFY(previous && previous != target);
        previous->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(target->hasActiveFocus());
        QTRY_VERIFY(target->mapToScene(QPointF(0, target->height())).y() <= window->height());
        QSignalSpy clicked(target, SIGNAL(clicked()));
        QTest::keyClick(window, static_cast<Qt::Key>(key));
        QCOMPARE(clicked.count(), 1);
        const auto filter = scene.controller.historyFilter();
        const auto ids = filter.value(job ? QStringLiteral("job_id") : QStringLiteral("content_id")).toList();
        QCOMPARE(ids, QVariantList{job ? 19 : 15});
        if (!job)
            QCOMPARE(filter.value(QStringLiteral("region")).toString(), QStringLiteral("TC"));
    }

    void zeroUnknownDutyIsHiddenWithoutChangingStatistics()
    {
        Scene scene;
        scene.backend.rows = {
            duty(15, QString::fromUtf8("四人迷宫"), 1, 1),
            duty(16, QString::fromUtf8("四人迷宫"), 0, 0),
            duty(QJsonValue::Null, QJsonValue::Null, 0, 0, QString::fromUtf8("未知副本")),
            duty(QJsonValue::Null, QJsonValue::Null, 0, 0, QString::fromUtf8("已识别区域名称")),
            duty(999999, QJsonValue::Null, 0, 0, QString::fromUtf8("未知副本")),
            duty(QJsonValue::Null, QJsonValue::Null, 0, 0, QString())};
        QVERIFY2(scene.create(QStringLiteral("light"), QStringLiteral("classic"), 1280, false), qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        QTRY_COMPARE(scene.controller.dungeons()->rowCount(), 6);
        auto *page = scene.item(QStringLiteral("dungeonsPage"));
        QVERIFY(page);
        QTRY_COMPARE(qmlList(page->property("rowsCache")).size(), 3);
        const auto shown = qmlList(page->property("rowsCache"));
        QCOMPARE(shown[1].toMap().value(QStringLiteral("content_id")).toInt(), 16);
        QCOMPARE(shown[2].toMap().value(QStringLiteral("duty_name")).toString(), QString::fromUtf8("已识别区域名称"));
        QCOMPARE(scene.controller.dungeons()->topRows(0).size(), 6);
        QCOMPARE(scene.controller.dungeons()->totalAttemptCount(), 1);

        QVERIFY(scene.capture(QStringLiteral("unknown-zero-hidden.png")));

        scene.backend.rows[2] = duty(QJsonValue::Null, QJsonValue::Null, 0, 2, QString::fromUtf8("未知副本"));
        scene.controller.dungeons()->reload();
        QTRY_COMPARE(scene.controller.dungeons()->totalAttemptCount(), 3);
        QTRY_COMPARE(qmlList(page->property("rowsCache")).size(), 4);
        QVERIFY(scene.capture(QStringLiteral("unknown-nonzero-shown.png")));

        scene.backend.rows[2] = duty(QJsonValue::Null, QJsonValue::Null, 0, 0, QString::fromUtf8("未知副本"));
        scene.controller.dungeons()->reload();
        QTRY_COMPARE(scene.controller.dungeons()->totalAttemptCount(), 1);
        QTRY_COMPARE(qmlList(page->property("rowsCache")).size(), 3);
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }

    void recognizedJobNamesResolveRolesWithoutReplacingIds()
    {
        mr::JobCatalog catalogue;
        const QVariantList jobs = catalogue.allJobs();
        for (const QVariant &value : jobs) {
            const auto job = value.toMap();
            const auto id = job.value("job_id");
            const auto expected = catalogue.roleGroup(id);
            for (const char *code : {"zh-CN", "zh-TW", "en", "ja"}) {
                const auto name = mr::GameNames::shared()->jobIn(QString::fromLatin1(code), id, job.value("job_name").toString());
                QVERIFY(!name.isEmpty());
                QCOMPARE(catalogue.roleGroup(QVariant(), name), expected);
                QCOMPARE(mr::JobStatsModel::roleGroupOf({{"job_id", QJsonValue::Null}, {"job_name", name},
                                                       {"role_group", QString::fromUtf8("未知")}}), expected);
            }
        }
        QCOMPARE(catalogue.roleGroup(QVariant(), QStringLiteral("  WHITE MAGE  ")), QString::fromUtf8("治疗"));
        QCOMPARE(catalogue.roleGroup(999999, QStringLiteral("Samurai")), QString::fromUtf8("近战"));
        QCOMPARE(catalogue.roleGroup(19, QStringLiteral("White Mage")), QString::fromUtf8("坦克"));
        QCOMPARE(catalogue.roleGroup(QVariant(), QString::fromUtf8("白魔")), QString::fromUtf8("未知"));
        QCOMPARE(catalogue.roleGroup(QVariant(), QString::fromUtf8("未收录职业名称")), QString::fromUtf8("未知"));
        QCOMPARE(catalogue.roleGroup(QVariant(), QString()), QString::fromUtf8("未知"));

        StatisticsBackend backend;
        backend.jobRows = {QJsonObject{{"job_id", QJsonValue::Null}, {"job_name", "Carpenter"}, {"attempt_count", 2}}};
        mr::JobStatsModel model;
        model.setBackend(&backend);
        model.reload();
        QTRY_COMPARE(model.totalAttemptCount(), 2);
        auto roles = model.roleBreakdown();
        QCOMPARE(roles.size(), 7);
        QCOMPARE(roles[5].toMap().value("role_group").toString(), QString::fromUtf8("其他"));
        QCOMPARE(roles[5].toMap().value("attempt_count").toInt(), 2);
        // A group known by name only has no job number to list its runs by.
        QVERIFY(roles[5].toMap().contains("history_filter"));
        QVERIFY(roles[5].toMap().value("history_filter").toMap().isEmpty());
        int sum = 0;
        for (const QVariant &role : std::as_const(roles)) sum += role.toMap().value("attempt_count").toInt();
        QCOMPARE(sum, model.totalAttemptCount());
        QVERIFY(model.topRows(0).constFirst().toMap().value("job_id").isNull());
        backend.jobRows[0] = QJsonObject{{"job_id", QJsonValue::Null}, {"job_name", "Carpenter"}, {"attempt_count", 0}};
        model.reload();
        QTRY_COMPARE(model.totalAttemptCount(), 0);
        QCOMPARE(model.roleBreakdown().size(), 7); // Known other category retains zero.
    }

    // 职能占比 is the same ring as the two duty charts (docs/ui-design.md §4.3):
    // attempts in the middle, a row per role that was played with the game's
    // role glyph, the rest folded, and a click opening the role's played jobs.
    void roleRingPicksOutARoleAndOpensItsJobs()
    {
        mr::LanguageManager language(nullptr);
        language.initialize(QStringLiteral("zh-CN"));
        Scene scene;
        const auto job = [](const QJsonValue &id, const char *name, int attempts) {
            return QJsonObject{{"job_id", id}, {"job_name", QString::fromUtf8(name)},
                               {"attempt_count", attempts}, {"completed_count", attempts}};
        };
        // 坦克 6 over two jobs (and a third nobody played), 治疗 3 of which 1 is
        // known by name only, 未知 1.
        scene.backend.jobRows = {job(21, "战士", 2), job(19, "骑士", 4), job(32, "暗黑骑士", 0),
                                 job(24, "白魔法师", 2), job(QJsonValue::Null, "白魔法师", 1),
                                 job(QJsonValue::Null, "未知", 1)};
        QVERIFY2(scene.create(QStringLiteral("dark"), QStringLiteral("harendotes"), 1280, false, QStringLiteral("JobsPage")),
                 qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        QTRY_COMPARE(scene.controller.jobs()->totalAttemptCount(), 10);
        const auto roles = scene.controller.jobs()->roleBreakdown();
        const auto jobIds = [&](int index) {
            return QJsonValue::fromVariant(roles[index].toMap().value("history_filter").toMap().value("job_id"));
        };
        QCOMPARE(jobIds(0), QJsonValue(QJsonArray{19, 21}));
        QCOMPARE(jobIds(1), QJsonValue(QJsonArray{24}));
        QVERIFY(roles[2].toMap().value("history_filter").toMap().isEmpty());
        QVERIFY(roles.last().toMap().value("history_filter").toMap().isEmpty());

        auto *ring = scene.item(QStringLiteral("jobsDonut"));
        QVERIFY(ring);
        const auto text = [&](const char *name) {
            auto *found = scene.item(QString::fromLatin1(name));
            return found ? found->property("text").toString() : QStringLiteral("<missing>");
        };
        const auto centre = [](QQuickItem *control) {
            return control->mapToScene(QPointF(control->width() / 2, control->height() / 2)).toPoint();
        };
        QTRY_COMPARE(text("shareDonutLabel0"), QString::fromUtf8("坦克"));
        QCOMPARE(text("shareDonutCount0"), QString::fromUtf8("6 次"));
        QCOMPARE(text("shareDonutShare0"), QStringLiteral("60.0%"));
        QCOMPARE(text("shareDonutLabel1"), QString::fromUtf8("治疗"));
        QCOMPARE(text("shareDonutLabel2"), QString::fromUtf8("未知"));
        QVERIFY(!scene.item(QStringLiteral("shareDonutRow3")));
        QCOMPARE(text("shareDonutZeroLabel"), QString::fromUtf8("近战 · 远程物理 · 魔法"));
        QCOMPARE(text("shareDonutNumber"), QStringLiteral("10"));
        QCOMPARE(text("shareDonutCaption"), QString::fromUtf8("导随次数"));
        auto *glyph = scene.item(QStringLiteral("shareDonutRole0"));
        QVERIFY(glyph && glyph->isVisible());
        QCOMPARE(glyph->property("role").toString(), QString::fromUtf8("坦克"));
        // The ring sits above its legend in the 320 px card.
        auto *art = scene.item(QStringLiteral("shareDonutRing"));
        auto *legend = scene.item(QStringLiteral("shareDonutLegend"));
        QVERIFY(art && legend);
        QTRY_VERIFY(legend->mapToScene(QPointF()).y() >= art->mapToScene(QPointF(0, art->height())).y());

        // 治疗 picked out by the pointer: its attempts and share in the middle.
        QTest::mouseMove(scene.window(), centre(scene.item(QStringLiteral("shareDonutRow1"))));
        QTRY_COMPARE(ring->property("hotKey").toString(), QString::fromUtf8("治疗"));
        QCOMPARE(text("shareDonutNumber"), QStringLiteral("3"));
        QCOMPARE(text("shareDonutShare"), QStringLiteral("30.0%"));
        QTRY_COMPARE(scene.item(QStringLiteral("shareDonutSegment0"))->opacity(), 0.28);
        // 未知 is the neutral remainder and stays as it is.
        QCOMPARE(scene.item(QStringLiteral("shareDonutSegment2"))->opacity(), 1.0);
        QVERIFY(scene.capture(QStringLiteral("role-ring-hover.png")));

        // 未知 names no job, so a click on it stays here; 坦克 opens its two jobs.
        QTest::mouseClick(scene.window(), Qt::LeftButton, Qt::NoModifier, centre(scene.item(QStringLiteral("shareDonutRow2"))));
        QCOMPARE(scene.controller.currentPage(), 0);
        QVERIFY(!scene.controller.historyFilter().contains(QStringLiteral("job_id")));
        QTest::mouseClick(scene.window(), Qt::LeftButton, Qt::NoModifier, centre(scene.item(QStringLiteral("shareDonutRow0"))));
        QTRY_COMPARE(scene.controller.currentPage(), 1);
        const QVariantMap filter = scene.controller.historyFilter();
        QCOMPARE(QJsonValue::fromVariant(filter.value(QStringLiteral("job_id"))), QJsonValue(QJsonArray{19, 21}));
        QVERIFY(!filter.contains(QStringLiteral("result")));
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }

    void statisticsHideOnlyZeroPlaceholders_data()
    {
        QTest::addColumn<QString>("pageType");
        QTest::addColumn<QString>("languageCode");
        for (const QString &page : {QStringLiteral("DungeonsPage"), QStringLiteral("JobsPage"), QStringLiteral("DashboardPage")}) {
            for (const QString &language : {QStringLiteral("zh-CN"), QStringLiteral("en")})
                QTest::newRow((page + QLatin1Char('-') + language).toUtf8().constData()) << page << language;
        }
    }

    void statisticsHideOnlyZeroPlaceholders()
    {
        QFETCH(QString, pageType);
        QFETCH(QString, languageCode);
        mr::LanguageManager language(nullptr);
        language.initialize(languageCode);
        Scene scene;
        scene.backend.rows = {duty(15, QString::fromUtf8("四人迷宫"), 1, 1),
                              duty(16, QString::fromUtf8("四人迷宫"), 0, 0),
                              duty(QJsonValue::Null, QJsonValue::Null, 0, 0, QString::fromUtf8("未知副本"))};
        const auto job = [](const QJsonValue &id, const QString &name, int attempts) {
            return QJsonObject{{"job_id", id}, {"job_name", name}, {"attempt_count", attempts}, {"completed_count", 0}};
        };
        scene.backend.jobRows = {job(19, QString::fromUtf8("骑士"), 1), job(21, QString::fromUtf8("战士"), 0),
                                job(QJsonValue::Null, QString::fromUtf8("未知"), 0),
                                job(QJsonValue::Null, QString::fromUtf8("未收录职业名称"), 0),
                                job(999999, QString::fromUtf8("未知"), 0), job(QJsonValue::Null, QString(), 0),
                                job(QJsonValue::Null, QString::fromUtf8("白魔法师"), 3),
                                job(QJsonValue::Null, QStringLiteral("Carpenter"), 2)};
        const auto dashboard = [](int unknown) {
            QJsonArray buckets;
            for (const char *code : {"COMPLETED", "LEFT_OR_ABANDONED", "CANCELLED_BEFORE_ENTRY", "DISCONNECTED", "INTERRUPTED", "UNKNOWN"}) {
                int count = 0;
                if (QByteArray(code) == "COMPLETED") count = 1;
                else if (QByteArray(code) == "UNKNOWN") count = unknown;
                buckets.append(QJsonObject{{"result", QString::fromLatin1(code)}, {"count", count},
                                           {"share", static_cast<double>(count) / (1 + unknown)}});
            }
            return QJsonObject{{"attempt_count", 1 + unknown}, {"completed_count", 1},
                               {"result_breakdown", QJsonObject{{"buckets", buckets}}}};
        };
        scene.backend.dashboard = dashboard(0);
        QVERIFY2(scene.create(QStringLiteral("light"), QStringLiteral("classic"), 1280, false, pageType), qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        auto *page = scene.item(QStringLiteral("dungeonsPage"));
        QVERIFY(page);
        int phase = 0;
        for (const int unknown : {0, 2, 0}) {
            // Check the same fixture before and after translation without another read.
            for (int translated = 0; translated < 2; ++translated) {
                if (translated) language.setLanguage(language.code() == QLatin1String("en") ? QStringLiteral("zh-CN") : QStringLiteral("en"));
                if (pageType == QLatin1String("DungeonsPage")) {
                    if (!translated) {
                        scene.backend.rows[2] = duty(QJsonValue::Null, QJsonValue::Null, unknown, unknown, QString::fromUtf8("未知副本"));
                        scene.controller.dungeons()->reload();
                    }
                    QTRY_COMPARE(scene.controller.dungeons()->totalCompletedCount(), static_cast<qint64>(1 + unknown));
                    QTRY_COMPARE(qmlList(page->property("rowsCache")).size(), unknown ? 3 : 2);
                    QCOMPARE(scene.controller.dungeons()->topRows(0).size(), 3);
                    for (const QString &chartName : {QStringLiteral("dungeonCategoryPie"), QStringLiteral("dungeonSpecialPie")}) {
                        auto *chart = scene.item(chartName);
                        QVERIFY(chart);
                        const int rawSize = chartName == QLatin1String("dungeonCategoryPie") ? 7 : 4;
                        QTRY_COMPARE(qmlList(chart->property("visibleBuckets")).size(), rawSize - (unknown == 0 ? 1 : 0));
                        const auto raw = qmlList(chart->property("buckets"));
                        QCOMPARE(raw.size(), rawSize);
                        QCOMPARE(raw.last().toMap().value("is_unknown").toBool(), true);
                        QCOMPARE(raw.last().toMap().value("completed_count").toInt(), unknown);
                        QCOMPARE(raw.last().toMap().value("label").toString(), language.code() == QLatin1String("en")
                                 ? QStringLiteral("Unrecognized") : QString::fromUtf8("未识别"));
                        QCOMPARE(total(raw), static_cast<qint64>(1 + unknown));
                        for (qsizetype i = 0; i < raw.size() - 1; ++i)
                            QVERIFY(!raw[i].toMap().value("is_unknown").toBool());
                        // One legend row per bucket that counts something; the
                        // known buckets at zero share the folded row, and a
                        // zero 未识别 is in neither.
                        const int shown = 1 + (unknown == 0 ? 0 : 1);
                        QTRY_VERIFY(findVisualItem(chart, QStringLiteral("shareDonutRow") + QString::number(shown - 1)));
                        QTRY_VERIFY(!findVisualItem(chart, QStringLiteral("shareDonutRow") + QString::number(shown)));
                        auto *folded = findVisualItem(chart, QStringLiteral("shareDonutZeroLabel"));
                        QVERIFY(folded && folded->isVisible());
                        QCOMPARE(folded->property("text").toString().split(QStringLiteral(" · ")).size(), rawSize - 2);
                        QVERIFY(!folded->property("text").toString().contains(raw.last().toMap().value("label").toString()));
                    }
                } else if (pageType == QLatin1String("JobsPage")) {
                    if (!translated) {
                        scene.backend.jobRows[2] = job(QJsonValue::Null, QString::fromUtf8("未知"), unknown);
                        scene.controller.jobs()->reload();
                    }
                    verifyJobPlaceholderProjection(scene, language, page, unknown);
                    QVERIFY(!QTest::currentTestFailed());
                } else {
                    if (!translated) {
                        scene.backend.dashboard = dashboard(unknown);
                        scene.controller.refreshDashboard();
                    }
                    QTRY_COMPARE(page->property("resultTotal").toInt(), 1 + unknown);
                    QTRY_COMPARE(scene.repeaterCount("dashboardResultLegend"), unknown ? 6 : 5);
                    QTRY_COMPARE(scene.repeaterCount("dashboardStatCards"), unknown ? 8 : 7);
                    const auto raw = scene.controller.resultBuckets();
                    QCOMPARE(raw.size(), 6);
                    QCOMPARE(raw.last().toMap().value("result").toString(), QStringLiteral("UNKNOWN"));
                    QCOMPARE(raw.last().toMap().value("count").toInt(), unknown);
                    QCOMPARE(scene.controller.dashboard().value("attempt_count").toInt(), 1 + unknown);
                    if (unknown) {
                        auto *card = scene.item(QStringLiteral("dashboardStatCard7"));
                        QVERIFY(card);
                        QCOMPARE(card->property("title").toString(), language.code() == QLatin1String("en")
                                 ? QStringLiteral("Unknown result") : QString::fromUtf8("未知结果"));
                    }
                }
            }
            QVERIFY(scene.capture(pageType + QLatin1Char('-') + language.code() + QStringLiteral("-%1.png").arg(phase++)));
        }
        if (pageType == QLatin1String("JobsPage")) {
            scene.backend.jobRows = {};
            scene.controller.jobs()->reload();
            QTRY_COMPARE(scene.controller.jobs()->rowCount(), 0);
            // No rows at all: the five roles are known, nothing is drawn for them.
            QTRY_COMPARE(qmlList(page->property("rolesCache")).size(), 5);
            QTRY_VERIFY(!scene.item(QStringLiteral("shareDonutRow0")));
            QVERIFY(scene.item(QStringLiteral("shareDonutEmpty"))->isVisible());
            QVERIFY(scene.item(QStringLiteral("shareDonutTrack"))->isVisible());
            QCOMPARE(scene.item(QStringLiteral("shareDonutNumber"))->property("text").toString(), QStringLiteral("0"));
            scene.backend.fail = true;
            scene.controller.jobs()->reload();
            QTRY_VERIFY(!scene.controller.jobs()->loadError().isEmpty());
            QVERIFY(scene.item(QStringLiteral("jobsLoadError"))->isVisible());
            QVERIFY(!scene.item(QStringLiteral("jobsHeader"))->property("subtitle").toString().isEmpty());
        }
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }

    void joinedInProgressColumnReadsCountAndStaysAligned_data()
    {
        QTest::addColumn<QString>("pageType");
        QTest::addColumn<QString>("languageCode");
        QTest::addColumn<int>("width");
        // This scene has no sidebar: 900 px leaves the tables about the width
        // they get in the real window at its 1100 px minimum; 1280 is the default.
        for (const char *page : {"DungeonsPage", "JobsPage"})
            for (const char *language : {"zh-CN", "en"})
                for (const int width : {900, 1280})
                    QTest::addRow("%s-%s-%d", page, language, width)
                        << QString::fromLatin1(page) << QString::fromLatin1(language) << width;
    }

    // The 中途加入 column (docs/ui-design.md §4.3): the count as sent, 0 when an
    // older Collector sends no joined_in_progress_count, a header that is never
    // narrower than its own title, and header and cells on one vertical line
    // at every width. In the narrow jobs view the chart moves above the
    // table, leaving room for both the job name and the full count bar.
    void joinedInProgressColumnReadsCountAndStaysAligned()
    {
        QFETCH(QString, pageType);
        QFETCH(QString, languageCode);
        QFETCH(int, width);
        mr::LanguageManager language(nullptr);
        language.initialize(languageCode);
        Scene scene;
        QJsonObject joinedDuty = duty(15, QString::fromUtf8("四人迷宫"), 11, 12);
        joinedDuty.insert(QStringLiteral("joined_in_progress_count"), 3);
        scene.backend.rows = {joinedDuty, duty(16, QString::fromUtf8("四人迷宫"), 7, 7)};
        scene.backend.jobRows = {
            QJsonObject{{"job_id", 19}, {"job_name", QString::fromUtf8("骑士")}, {"attempt_count", 13},
                        {"completed_count", 11}, {"joined_in_progress_count", 4}},
            QJsonObject{{"job_id", 21}, {"job_name", QString::fromUtf8("战士")}, {"attempt_count", 4},
                        {"completed_count", 4}}};
        const bool jobs = pageType == QLatin1String("JobsPage");
        QVERIFY2(scene.create(QStringLiteral("dark"), QStringLiteral("eorzea"), width, false, pageType),
                 qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        auto *page = scene.item(QStringLiteral("dungeonsPage"));
        QVERIFY(page);
        QTRY_COMPARE(qmlList(page->property("rowsCache")).size(), 2);

        const QString cellName = jobs ? QStringLiteral("jobRowJoinedInProgress")
                                      : QStringLiteral("dungeonRowJoinedInProgress");
        QList<QQuickItem *> cells;
        const auto refreshCells = [&] {
            cells = findVisualItems(scene.window()->contentItem(), cellName);
            return cells.size();
        };
        QTRY_COMPARE(refreshCells(), 2);
        QCOMPARE(cells[0]->property("text").toString(), jobs ? QStringLiteral("4") : QStringLiteral("3"));
        QCOMPARE(cells[1]->property("text").toString(), QStringLiteral("0"));

        auto *header = scene.item(jobs ? QStringLiteral("jobsTableHeaderJoined")
                                       : QStringLiteral("dungeonTableHeader3"));
        QVERIFY(header);
        QCOMPARE(header->property("text").toString(), languageCode == QLatin1String("en")
                 ? QStringLiteral("Mid-run join") : QString::fromUtf8("中途加入"));
        const int columnWidth = page->property("joinedColumnWidth").toInt();
        QVERIFY2(columnWidth >= 58, qPrintable(QString::number(columnWidth)));
        QTRY_VERIFY(header->width() > 0 && cells[0]->width() > 0);
        QVERIFY2(header->implicitWidth() <= header->width() + 0.5,
                 qPrintable(QStringLiteral("title %1 px in a %2 px column")
                            .arg(header->implicitWidth()).arg(header->width())));

        const auto aligned = [](QQuickItem *a, QQuickItem *b) {
            return qAbs(sceneLeft(a) - sceneLeft(b)) < 1.0 && qAbs(a->width() - b->width()) < 1.0;
        };
        QTRY_VERIFY(aligned(header, cells[0]));
        QVERIFY(aligned(header, cells[1]));
        QVERIFY2(childrenRight(header->parentItem()) <= header->parentItem()->width() + 0.5,
                 qPrintable(QStringLiteral("header row %1 px wide holds %2 px")
                            .arg(header->parentItem()->width()).arg(childrenRight(header->parentItem()))));
        for (QQuickItem *cell : std::as_const(cells)) {
            QVERIFY2(childrenRight(cell->parentItem()) <= cell->parentItem()->width() + 0.5,
                     qPrintable(QStringLiteral("row %1 px wide holds %2 px")
                                .arg(cell->parentItem()->width()).arg(childrenRight(cell->parentItem()))));
        }
        if (jobs) {
            auto *row = scene.item(QStringLiteral("jobsTableRow0"));
            QVERIFY(row);
            // Both test widths have space for the full bar in their respective layouts.
            for (const auto &[headerName, rowCellName, minimum]
                 : {std::tuple{"jobsTableHeaderJob", "jobRowJob", 150},
                    std::tuple{"jobsTableHeaderRuns", "jobRowRuns", 48}}) {
                auto *columnHeader = scene.item(QString::fromLatin1(headerName));
                auto *cell = findVisualItem(row, QString::fromLatin1(rowCellName));
                QVERIFY(columnHeader);
                QVERIFY(cell);
                QVERIFY2(aligned(columnHeader, cell),
                         qPrintable(QStringLiteral("%1: header x %2 w %3, cell x %4 w %5")
                                    .arg(QLatin1String(rowCellName)).arg(sceneLeft(columnHeader))
                                    .arg(columnHeader->width()).arg(sceneLeft(cell)).arg(cell->width())));
                QVERIFY2(cell->width() >= minimum - 0.5,
                         qPrintable(QStringLiteral("%1 is %2 px").arg(QLatin1String(rowCellName)).arg(cell->width())));
            }
            auto *runs = findVisualItem(row, QStringLiteral("jobRowRuns"));
            QCOMPARE(qRound(runs->width()), page->property("runsColumnWidth").toInt());
            QCOMPARE(page->property("runsColumnWidth").toInt(), 180);
            auto *chart = scene.item(QStringLiteral("jobsRoleCard"));
            QVERIFY(chart);
            if (width == 900)
                QVERIFY(chart->mapToScene(QPointF(0, chart->height())).y() <= header->mapToScene(QPointF()).y());
            else
                QVERIFY(sceneLeft(chart) + chart->width() <= sceneLeft(scene.item(QStringLiteral("jobsTableHeaderJob"))));
        }
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }

    void pageDistinguishesEmptyFromReadFailure()
    {
        Scene scene;
        scene.backend.rows = {};
        QVERIFY2(scene.create(QStringLiteral("light"), QStringLiteral("classic"), 720, false), qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        QTRY_VERIFY(!scene.controller.dungeons()->isLoading());
        auto *chart = scene.item(QStringLiteral("dungeonSpecialPie"));
        QVERIFY(chart);
        QTRY_COMPARE(chart->property("completedTotal").toDouble(), 0.0);
        // Nothing cleared: the bare track around a 0, the reason in the legend,
        // and neither a row nor the folded row of zeros.
        auto *empty = findVisualItem(chart, QStringLiteral("shareDonutEmpty"));
        QVERIFY(empty && empty->isVisible());
        QVERIFY(findVisualItem(chart, QStringLiteral("shareDonutTrack"))->isVisible());
        QCOMPARE(findVisualItem(chart, QStringLiteral("shareDonutNumber"))->property("text").toString(), QStringLiteral("0"));
        QVERIFY(!findVisualItem(chart, QStringLiteral("shareDonutRow0")));
        QVERIFY(!findVisualItem(chart, QStringLiteral("shareDonutZeroRow"))->isVisible());
        QCOMPARE(qmlList(chart->property("buckets")).size(), 4);
        QCOMPARE(qmlList(chart->property("visibleBuckets")).size(), 3);
        scene.backend.fail = true;
        scene.controller.dungeons()->reload();
        QTRY_VERIFY(!scene.controller.dungeons()->loadError().isEmpty());
        QVERIFY(!chart->isVisible());
        QVERIFY(scene.item(QStringLiteral("dungeonsLoadError"))->isVisible());
        QVERIFY2(scene.warnings.isEmpty(), qPrintable(scene.warnings.join(QLatin1Char('\n'))));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(DungeonStatisticsPage)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
#ifdef Q_OS_WIN
    // Offscreen Qt does not enumerate the Windows CJK fallback fonts reliably.
    // Register the real system fonts, as the production screenshot harness does.
    const QString windowsDir = qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows"));
    QStringList cjkFamilies;
    for (const char *file : {"Fonts/msyh.ttc", "Fonts/simhei.ttf", "Fonts/simsun.ttc", "Fonts/consola.ttf"}) {
        const int fontId = QFontDatabase::addApplicationFont(
            QDir(windowsDir).filePath(QString::fromLatin1(file)));
        if (fontId >= 0 && cjkFamilies.isEmpty() && QByteArray(file).contains("msyh"))
            cjkFamilies = QFontDatabase::applicationFontFamilies(fontId);
    }
    QFont::insertSubstitutions(QStringLiteral("Noto Serif SC"),
                              {QStringLiteral("SimSun"), QStringLiteral("NSimSun")});
    if (!cjkFamilies.isEmpty()) {
        QFont font = QGuiApplication::font();
        font.setFamilies(cjkFamilies);
        QGuiApplication::setFont(font);
    }
#endif
    DungeonStatisticsPageTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DungeonStatisticsPageTests.moc"
