#include "DesktopTestRunner.h"
#include "ControlledWorkflowBackend.h"
#include "DutyCatalog.h"
#include "RunListModel.h"
#include "StatisticsController.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QSignalSpy>
#include <QTest>

namespace {
using mrtest::ControlledBackend;

QJsonObject statsPage(int page, int total, int firstId = 1)
{
    QJsonArray items;
    for (int i = (page - 1) * 200; i < qMin(page * 200, total); ++i)
        items.append(QJsonObject{{QStringLiteral("content_id"), firstId + i},
                                 {QStringLiteral("attempt_count"), 1}});
    return {{QStringLiteral("snapshot_id"), QString(64, u'a')},
            {QStringLiteral("items"), items}, {QStringLiteral("distinct_count"), total},
            {QStringLiteral("page_info"), QJsonObject{{QStringLiteral("page"), page},
                {QStringLiteral("page_size"), 200}, {QStringLiteral("total"), total}}}};
}

QJsonObject mixedRanking(const QString &region, const QJsonValue &content, int completed)
{
    auto page = statsPage(1, 1);
    page.insert("items", QJsonArray{QJsonObject{
        {"content_id", content}, {"region", region}, {"duty_name", QStringLiteral("混合分类副本")},
        {"attempt_count", completed}, {"completed_count", completed}, {"duty_category", QJsonValue::Null}}});
    return page;
}

QJsonObject completedRun(int index, const QString &region, const QJsonValue &content, const QJsonValue &category)
{
    return {{"run_id", QStringLiteral("00000000-0000-0000-0000-%1").arg(index, 12, 10, u'0')},
            {"source", QStringLiteral("MANUAL")}, {"result", QStringLiteral("COMPLETED")},
            {"region", region}, {"content_id", content}, {"duty_category", category}};
}

class StatsRowsModelTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void categoryDetailCountsEachRunAndRejectsPartialOrSupersededReads()
    {
        ControlledBackend backend;
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        const QString ranking = QStringLiteral("GetDungeonStats");
        const QString runs = QStringLiteral("QueryRuns");
        const QString custom = QStringLiteral("自定义");
        const QString alliance = QStringLiteral("团队任务");
        auto load = [&](int completed, const QJsonValue &category = QJsonValue::Null, int mixedDuty = 92) {
            model.setFilter({{QStringLiteral("region"), QStringLiteral("CN")}});
            auto page = statsPage(1, 2);
            page.insert(QStringLiteral("items"), QJsonArray{
                QJsonObject{{QStringLiteral("content_id"), mixedDuty}, {QStringLiteral("region"), QStringLiteral("CN")},
                            {QStringLiteral("duty_category"), category}, {QStringLiteral("attempt_count"), completed},
                            {QStringLiteral("completed_count"), completed}},
                QJsonObject{{QStringLiteral("content_id"), 15}, {QStringLiteral("region"), QStringLiteral("CN")},
                            {QStringLiteral("duty_category"), QStringLiteral("四人迷宫")},
                            {QStringLiteral("attempt_count"), 50000}, {QStringLiteral("completed_count"), 50000}}});
            backend.last(ranking).reply->succeed(page);
            model.ensureCategoryBreakdown(true);
        };
        auto detail = [&](int page, int total, const QString &firstCategory = QStringLiteral("大型任务")) {
            auto result = statsPage(page, total);
            QJsonArray items;
            for (int i = (page - 1) * 200; i < qMin(page * 200, total); ++i)
                items.append(completedRun(i, QStringLiteral("CN"), 92, i == 0 ? firstCategory : custom));
            result.insert(QStringLiteral("items"), items);
            return result;
        };
        auto count = [&](const QString &category) {
            const auto buckets = model.categoryBreakdown();
            for (const auto &bucket : buckets) {
                const auto row = bucket.toMap();
                if (row.value(QStringLiteral("key")).toString() == QStringLiteral("category:") + category)
                    return row.value(QStringLiteral("completed_count")).toInt();
            }
            return -1;
        };

        QSignalSpy published(&model, &mr::DungeonStatsModel::categoryBreakdownChanged);
        load(2, custom);
        QCoreApplication::processEvents();
        QCOMPARE(backend.count(runs), 0);
        QCOMPARE(count(custom), 2);
        QCOMPARE(count(QStringLiteral("四人迷宫")), 50000);
        load(201);
        QTRY_COMPARE(backend.count(runs), 1);
        const auto filter = backend.last(runs).payload.value(QStringLiteral("filter")).toObject();
        QCOMPARE(filter.value(QStringLiteral("region")).toString(), QStringLiteral("CN"));
        QCOMPARE(filter.value(QStringLiteral("result")).toArray(), QJsonArray{QStringLiteral("COMPLETED")});
        QCOMPARE(filter.value(QStringLiteral("content_id")).toArray(), QJsonArray{92});
        backend.last(runs).reply->succeed(detail(1, 201));
        QTRY_COMPARE(backend.count(runs), 2);
        QCOMPARE(published.count(), 0);
        const auto old = backend.last(runs).reply;
        load(2);
        QTRY_COMPARE(backend.count(runs), 3);
        backend.last(runs).reply->succeed(detail(1, 2));
        QCOMPARE(published.count(), 1);
        QCOMPARE(count(alliance), 1);
        QCOMPARE(count(custom), 1);
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(count(QStringLiteral("四人迷宫")), 50000);
        QCOMPARE(model.totalCompletedCount(), 50002);
        old->succeed(detail(2, 201));
        QCOMPARE(published.count(), 1);

        // An unchanged mixed ranking can still have newer per-run facts.
        load(2);
        QTRY_COMPARE(backend.count(runs), 4);
        const QString corrected = QStringLiteral("更正分类");
        backend.last(runs).reply->succeed(detail(1, 2, corrected));
        QCOMPARE(count(alliance), 0);
        QCOMPARE(count(corrected), 1);
        QCOMPARE(count(custom), 1);
        load(2);
        QTRY_COMPARE(backend.count(runs), 5);
        auto duplicate = detail(1, 2);
        const auto first = duplicate.value(QStringLiteral("items")).toArray().first().toObject();
        duplicate.insert(QStringLiteral("items"), QJsonArray{first, first});
        backend.last(runs).reply->succeed(duplicate);
        QCOMPARE(published.count(), 2);
        QVERIFY(model.categoryLoadFailed());
        QCOMPARE(count(custom), 1);
        QCOMPARE(count(corrected), 1);

        // A different mixed duty has the same denominator, but its categories
        // are not known until this new read succeeds.
        load(2, QJsonValue::Null, 102);
        QTRY_COMPARE(backend.count(runs), 6);
        QCOMPARE(model.totalCompletedCount(), 50002);
        QVERIFY(model.categoryBreakdown().isEmpty());
        backend.last(runs).reply->fail(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timeout"));
        QVERIFY(model.categoryLoadFailed());
        QVERIFY(model.categoryBreakdown().isEmpty());

        // The same denominator no longer needs a detail read after correction.
        load(2, alliance);
        QCoreApplication::processEvents();
        QCOMPARE(backend.count(runs), 6);
        QVERIFY(!model.categoryLoadFailed());
        QCOMPARE(count(alliance), 2);
    }

    void sharedMapKeepsItsCommonLabelWithoutOfferingAnInexactHistoryQuery()
    {
        const QString runs = QStringLiteral("QueryRuns");
        for (const auto &region : {QStringLiteral("CN"), QStringLiteral("UNKNOWN")}) {
            for (const int count : {1, 2}) {
                ControlledBackend backend;
                mr::DungeonStatsModel model;
                model.setBackend(&backend);
                model.setFilter({{QStringLiteral("region"), region}});
                backend.last(QStringLiteral("GetDungeonStats")).reply->succeed(
                    mixedRanking(region, QJsonValue::Null, count));
                model.ensureCategoryBreakdown(true);
                QTRY_COMPARE(backend.count(runs), 1);
                auto page = statsPage(1, count);
                QJsonArray items;
                for (int i = 1; i <= count; ++i) {
                    auto run = completedRun(i, region, QJsonValue::Null, QJsonValue::Null);
                    run.insert("territory_id", 792);
                    items.append(run);
                }
                page.insert("items", items);
                backend.last(runs).reply->succeed(page);
                const auto buckets = model.categoryBreakdown();
                bool found = false;
                for (const auto &item : buckets) {
                    const auto bucket = item.toMap();
                    if (bucket.value("key").toString() != QStringLiteral("category:金碟游乐场"))
                        continue;
                    found = true;
                    QCOMPARE(bucket.value("completed_count").toInt(), count);
                    QVERIFY(bucket.value("history_filter").toMap().isEmpty());
                }
                QVERIFY(found);
            }
        }
    }

    void territoryCompletionsUseRankingIdentityAndOnlyExactHistoryFilters_data()
    {
        QTest::addColumn<QString>("region");
        QTest::addColumn<int>("territory");
        QTest::addColumn<int>("contentId");
        QTest::addColumn<QString>("key");
        QTest::addColumn<bool>("filterable");
        QTest::newRow("unknown-region-tc-only-territory")
            << QStringLiteral("UNKNOWN") << 171 << 13 << QStringLiteral("category:四人迷宫") << false;
        QTest::newRow("unknown-region-tc-only-content")
            << QStringLiteral("UNKNOWN") << -1 << 1029 << QStringLiteral("category:讨伐歼灭战") << false;
        QTest::newRow("shared-zone-category-without-duty")
            << QStringLiteral("CN") << 1346 << -1 << QStringLiteral("category:新月岛") << false;
        QTest::newRow("date-only-import-needs-catalogue-fallback")
            << QStringLiteral("CN") << 1037 << 2 << QStringLiteral("category:四人迷宫") << false;
        QTest::newRow("alliance-projection-is-filterable")
            << QStringLiteral("CN") << 174 << 92 << QStringLiteral("category:团队任务") << true;
        QTest::newRow("extreme-with-same-duty-custom-category")
            << QStringLiteral("CN") << 295 << 63 << QStringLiteral("trial:extreme") << false;
    }

    void territoryCompletionsUseRankingIdentityAndOnlyExactHistoryFilters()
    {
        QFETCH(QString, region);
        QFETCH(int, territory);
        QFETCH(int, contentId);
        QFETCH(QString, key);
        QFETCH(bool, filterable);
        const QJsonValue content = contentId < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(contentId);
        const auto *catalogue = mr::DutyCatalog::shared();
        if (region == QLatin1String("UNKNOWN")) {
            QVERIFY(catalogue->uniqueDutyForTerritory(171, QStringLiteral("CN")).isEmpty());
            QVERIFY(catalogue->uniqueDutyForTerritory(1346, region).isEmpty());
        }
        ControlledBackend backend;
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        model.setFilter({{QStringLiteral("region"), region}});
        backend.last(QStringLiteral("GetDungeonStats")).reply->succeed(mixedRanking(region, content, 2));
        model.ensureCategoryBreakdown(true);
        const QString runs = QStringLiteral("QueryRuns");
        QTRY_COMPARE(backend.count(runs), 1);
        const auto call = backend.last(runs);
        QCOMPARE(call.payload.value("filter").toObject().contains("content_id"), contentId >= 0);
        auto imported = completedRun(1, region, territory < 0 ? content : QJsonValue::Null, QJsonValue::Null);
        if (territory >= 0)
            imported.insert("territory_id", territory);
        imported.insert("source", QStringLiteral("IMPORT"));
        imported.insert("import_metadata", QJsonObject{{"mentor_confirmed", true},
                                                       {"source_recorded_at", QStringLiteral("2026-10-10")}});
        auto custom = completedRun(2, region, content, QStringLiteral("自定义"));
        if (content.isNull())
            custom.insert("territory_id", territory);
        auto page = statsPage(1, 2);
        page.insert("items", QJsonArray{imported, custom});
        call.reply->succeed(page);
        QVERIFY(!model.categoryLoadFailed());
        QHash<QString, QVariantMap> buckets;
        const QVariantList breakdown = model.categoryBreakdown();
        for (const auto &entry : breakdown) {
            const auto bucket = entry.toMap();
            buckets.insert(bucket.value("key").toString(), bucket);
        }
        const auto first = buckets.value(key);
        QCOMPARE(first.value("completed_count").toInt(), 1);
        QCOMPARE(first.value("history_filter").toMap().isEmpty(), !filterable);
        const auto other = buckets.value(QStringLiteral("category:自定义"));
        QCOMPARE(other.value("completed_count").toInt(), 1);
        QCOMPARE(other.value("history_filter").toMap().value("duty_category").toList(),
                 QVariantList{QStringLiteral("自定义")});
        QCOMPARE(buckets.value(QStringLiteral("unknown")).value("completed_count").toInt(), 0);
    }

    void oversizedDetailResumesAtRejectedOffsetAndRetriesOnlyOnce()
    {
        ControlledBackend backend;
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        const auto region = QStringLiteral("CN");
        const auto ranking = QStringLiteral("GetDungeonStats");
        const auto runs = QStringLiteral("QueryRuns");
        const QJsonObject reason{{"key", QStringLiteral("ipc.response_too_large")}};
        const auto refuse = [&] {
            backend.last(runs).reply->fail(QStringLiteral("ERR_INTERNAL"), QStringLiteral("4 MiB"), {}, reason);
        };
        const auto accept = [&](int page, int size) {
            const auto call = backend.last(runs);
            QCOMPARE(call.payload.value("page").toInt(), page);
            QCOMPARE(call.payload.value("page_size").toInt(), size);
            QJsonArray items;
            for (int i = (page - 1) * size; i < page * size; ++i)
                items.append(completedRun(i, region, 2, i < 200 ? QStringLiteral("四人迷宫") : QStringLiteral("自定义")));
            call.reply->succeed({{"items", items},
                {"page_info", QJsonObject{{"page", page}, {"page_size", size}, {"total", 400}}}});
        };
        QSignalSpy published(&model, &mr::DungeonStatsModel::categoryBreakdownChanged);
        model.reload();
        backend.last(ranking).reply->succeed(mixedRanking(region, 2, 400));
        model.ensureCategoryBreakdown(true);
        QTRY_COMPARE(backend.count(runs), 1);
        accept(1, 200);
        QTRY_COMPARE(backend.count(runs), 2);
        refuse();
        for (int page = 5; page <= 8; ++page) {
            QTRY_COMPARE(backend.count(runs), page - 2);
            QCOMPARE(published.count(), 0);
            accept(page, 50);
        }
        QCOMPARE(published.count(), 1);
        QVERIFY(!model.categoryLoadFailed());
        model.reload();
        backend.last(ranking).reply->succeed(mixedRanking(region, 2, 400));
        model.ensureCategoryBreakdown(true);
        QTRY_COMPARE(backend.count(runs), 7);
        QCOMPARE(backend.last(runs).payload.value("page_size").toInt(), 200);
        refuse();
        QTRY_COMPARE(backend.count(runs), 8);
        QCOMPARE(backend.last(runs).payload.value("page").toInt(), 1);
        QCOMPARE(backend.last(runs).payload.value("page_size").toInt(), 50);
        refuse();
        QVERIFY(model.categoryLoadFailed());
        QCoreApplication::processEvents();
        QCOMPARE(backend.count(runs), 8);
        QCOMPARE(published.count(), 1);
    }

    void mixedDutyReadsStayScopedAcrossRegionsAndLargeRankings()
    {
        ControlledBackend backend;
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        const QString ranking = QStringLiteral("GetDungeonStats");
        const QString runs = QStringLiteral("QueryRuns");
        const QString cn = QStringLiteral("CN");
        const QString tc = QStringLiteral("TC");
        model.setFilter({{QStringLiteral("profile_id"), 7}, {QStringLiteral("include_deleted"), true}});
        // 501 mixed duties on CN and one on TC. Do not read the 50,000
        // uniformly categorized clears of the same content id on GLOBAL.
        for (int page = 1; page <= 3; ++page) {
            QTRY_COMPARE(backend.count(ranking), page);
            auto response = statsPage(page, 503);
            QJsonArray items;
            for (int i = (page - 1) * 200; i < qMin(page * 200, 503); ++i) {
                const bool uniform = i == 502;
                const QString &mixedRegion = i == 501 ? tc : cn;
                items.append(QJsonObject{{"content_id", i < 501 ? i + 1 : 1},
                    {"region", uniform ? QStringLiteral("GLOBAL") : mixedRegion},
                    {"attempt_count", uniform ? 50000 : 2}, {"completed_count", uniform ? 50000 : 2},
                    {"duty_category", uniform ? QJsonValue(QStringLiteral("四人迷宫")) : QJsonValue::Null}});
            }
            response.insert("items", items);
            backend.last(ranking).reply->succeed(response);
        }
        QCOMPARE(model.totalCompletedCount(), 51004);
        model.ensureCategoryBreakdown(true);
        model.ensureCategoryBreakdown(false);
        QCoreApplication::processEvents();
        QCOMPARE(backend.count(runs), 0);
        model.ensureCategoryBreakdown(true);
        model.ensureCategoryBreakdown(true);
        QSignalSpy published(&model, &mr::DungeonStatsModel::categoryBreakdownChanged);
        int nextId = 0;
        for (int request = 1; request <= 7; ++request) {
            QTRY_COMPARE(backend.count(runs), request);
            QCOMPARE(published.count(), 0);
            const auto &call = backend.last(runs);
            const auto filter = call.payload.value("filter").toObject();
            const auto ids = filter.value("content_id").toArray();
            const auto region = filter.value("region").toString();
            QCOMPARE(region, request == 7 ? tc : cn);
            QCOMPARE(filter.value("profile_id").toInt(), 7);
            QVERIFY(!filter.contains("include_deleted"));
            QCOMPARE(ids.size(), request <= 5 ? 500 : 1);
            QCOMPARE(ids.first().toInt(), request == 6 ? 501 : 1);
            const int page = request <= 5 ? request : 1;
            QCOMPARE(call.payload.value("page").toInt(), page);
            const int total = request <= 5 ? 1000 : 2;
            auto response = statsPage(page, total);
            QJsonArray items;
            for (int i = (page - 1) * 200; i < qMin(page * 200, total); ++i) {
                items.append(completedRun(++nextId, region, ids.at(i / 2),
                                          i % 2 ? QStringLiteral("自定义") : QStringLiteral("行会令")));
            }
            response.insert("items", items);
            call.reply->succeed(response);
        }
        QCOMPARE(published.count(), 1);
        QVERIFY(!model.categoryLoadFailed());
        QHash<QString, int> counts;
        const QVariantList breakdown = model.categoryBreakdown();
        for (const auto &bucket : breakdown) {
            const auto row = bucket.toMap();
            counts.insert(row.value("key").toString(), row.value("completed_count").toInt());
        }
        QCOMPARE(counts.value(QStringLiteral("category:四人迷宫")), 50000);
        QCOMPARE(counts.value(QStringLiteral("category:自定义")), 502);
        QCOMPARE(counts.value(QStringLiteral("category:行会令")), 502);
    }

    void rankingTotalsChangeAtomicallyAndResetOnFailure()
    {
        ControlledBackend backend;
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        const QString ranking = QStringLiteral("GetDungeonStats");
        auto page = statsPage(1, 2);
        page.insert("items", QJsonArray{
            QJsonObject{{"content_id", 15}, {"attempt_count", 4}, {"completed_count", 3}},
            QJsonObject{{"content_id", 16}, {"attempt_count", 9}, {"completed_count", 7}}});
        model.reload();
        backend.last(ranking).reply->succeed(page);
        QCOMPARE(model.maxAttemptCount(), 9);
        QCOMPARE(model.totalAttemptCount(), 13);
        QCOMPARE(model.totalCompletedCount(), 10);
        model.reload();
        backend.last(ranking).reply->succeed(statsPage(1, 201));
        QTRY_COMPARE(backend.count(ranking), 3);
        QCOMPARE(model.maxAttemptCount(), 9);
        QCOMPARE(model.totalAttemptCount(), 13);
        QCOMPARE(model.totalCompletedCount(), 10);
        backend.last(ranking).reply->fail(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timeout"));
        QCOMPARE(model.maxAttemptCount(), 1);
        QCOMPARE(model.totalAttemptCount(), 0);
        QCOMPARE(model.totalCompletedCount(), 0);
    }

    void statisticsLoadsAllPagesBeforePublishingCounts()
    {
        ControlledBackend backend;
        mr::StatisticsController statistics(&backend);
        auto *model = statistics.dungeons();
        QSignalSpy published(model, &mr::StatsRowsModel::countChanged);
        model->reload();
        backend.last(QStringLiteral("GetDungeonStats")).reply->succeed(statsPage(1, 401));
        QVERIFY(model->isLoading());
        QCOMPARE(published.count(), 0);
        QTRY_COMPARE(backend.count(QStringLiteral("GetDungeonStats")), 2);
        QCOMPARE(backend.last(QStringLiteral("GetDungeonStats")).payload.value("page").toInt(), 2);
        backend.last(QStringLiteral("GetDungeonStats")).reply->succeed(statsPage(2, 401));
        QVERIFY(model->isLoading());
        QCOMPARE(published.count(), 0);
        QTRY_COMPARE(backend.count(QStringLiteral("GetDungeonStats")), 3);
        backend.last(QStringLiteral("GetDungeonStats")).reply->succeed(statsPage(3, 401));
        QVERIFY(!model->isLoading());
        QCOMPARE(published.count(), 1);
        QCOMPARE(model->distinctCount(), 401);
        QCOMPARE(model->totalAttemptCount(), 401);
        QCOMPARE(model->topRows(0).size(), 401);
        QCOMPARE(model->topRows(10).size(), 10);
        QCOMPARE(statistics.dutyOptions().size(), 401);
        QCOMPARE(model->rowAt(400).value("content_id").toInt(), 401);
    }

    void supersededStatisticsPagesAndFailuresCannotReplaceNewFilter()
    {
        ControlledBackend backend;
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        QSignalSpy failures(&model, &mr::StatsRowsModel::loadFailed);
        model.reload();
        backend.last(QStringLiteral("GetDungeonStats")).reply->succeed(statsPage(1, 201));
        QTRY_COMPARE(backend.count(QStringLiteral("GetDungeonStats")), 2);
        auto oldPage = backend.last(QStringLiteral("GetDungeonStats")).reply;
        model.setFilter({{QStringLiteral("content_id"), QVariantList{999}}});
        backend.last(QStringLiteral("GetDungeonStats")).reply->succeed(statsPage(1, 1, 999));
        oldPage->succeed(statsPage(2, 201));
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.rowAt(0).value("content_id").toInt(), 999);
        model.reload();
        auto oldFailure = backend.last(QStringLiteral("GetDungeonStats")).reply;
        model.reload();
        oldFailure->fail(QStringLiteral("ERR_TEST"), QStringLiteral("old failure"));
        // A refresh of the same filter is quiet (audit 2026-12-02, I2-1): the
        // superseded failure neither clears the rows nor sets an error.
        QVERIFY(model.loadError().isEmpty());
        QCOMPARE(model.rowAt(0).value("content_id").toInt(), 999);
        QCOMPARE(failures.count(), 0);
        backend.last(QStringLiteral("GetDungeonStats")).reply->succeed(statsPage(1, 1, 998));
        QCOMPARE(model.rowAt(0).value("content_id").toInt(), 998);
    }

    void reorderedStatisticsWithTheSameCountRestartOnce()
    {
        ControlledBackend backend;
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        model.reload();
        const auto type = QStringLiteral("GetDungeonStats");
        backend.last(type).reply->succeed(statsPage(1, 201));
        QTRY_COMPARE(backend.count(type), 2);
        auto changed = statsPage(2, 201);
        changed.insert(QStringLiteral("snapshot_id"), QString(64, u'b'));
        backend.last(type).reply->succeed(changed);
        QTRY_COMPARE(backend.count(type), 3);
        QCOMPARE(backend.last(type).payload.value("page").toInt(), 1);
        QCOMPARE(model.rowCount(), 0);
        backend.last(type).reply->succeed(statsPage(1, 201, 1000));
        QTRY_COMPARE(backend.count(type), 4);
        backend.last(type).reply->succeed(statsPage(2, 201, 1000));
        QCOMPARE(model.rowCount(), 201);
        QCOMPARE(model.rowAt(0).value("content_id").toInt(), 1000);
        QCOMPARE(model.rowAt(200).value("content_id").toInt(), 1200);
    }

    void failedOrChangedStatisticsPageNeverPublishesPartialTotals_data()
    {
        QTest::addColumn<bool>("changed");
        QTest::newRow("failure") << false;
        QTest::newRow("changed-total") << true;
    }

    void failedOrChangedStatisticsPageNeverPublishesPartialTotals()
    {
        QFETCH(bool, changed);
        ControlledBackend backend;
        mr::DungeonStatsModel model;
        model.setBackend(&backend);
        QSignalSpy failures(&model, &mr::StatsRowsModel::loadFailed);
        model.reload();
        backend.last(QStringLiteral("GetDungeonStats")).reply->succeed(statsPage(1, 201));
        QTRY_COMPARE(backend.count(QStringLiteral("GetDungeonStats")), 2);
        if (changed)
            backend.last(QStringLiteral("GetDungeonStats")).reply->succeed(statsPage(2, 202));
        else
            backend.last(QStringLiteral("GetDungeonStats")).reply->fail("ERR_TEST", "failed");
        QVERIFY(!model.isLoading());
        QCOMPARE(model.rowCount(), 0);
        QCOMPARE(model.totalAttemptCount(), 0);
        QCOMPARE(failures.count(), 1);
    }

    // 审查 OD-3 / OI-1：读取失败要有自己的状态，页面据此说「读取失败」，而不是把
    // 清空的模型当成真实的「0 条 / 0 个副本」。下一次成功读取清除它。
    void aFailedLoadIsAStateOfItsOwn()
    {
        ControlledBackend backend;
        mr::RunListModel runs;
        mr::DungeonStatsModel dungeons;
        runs.setBackend(&backend);
        dungeons.setBackend(&backend);
        QVERIFY(runs.loadError().isEmpty());
        QVERIFY(dungeons.loadError().isEmpty());

        runs.reload();
        backend.last(QStringLiteral("QueryRuns")).reply->fail(
            QStringLiteral("ERR_BAD_REQUEST"), QStringLiteral("text 超过 200 个字符的上限。"));
        QCOMPARE(runs.loadError(), QStringLiteral("text 超过 200 个字符的上限。"));
        dungeons.reload();
        backend.last(QStringLiteral("GetDungeonStats")).reply->fail(QStringLiteral("ERR_INTERNAL"), QString());
        QVERIFY(!dungeons.loadError().isEmpty());

        runs.reload();
        backend.last(QStringLiteral("QueryRuns")).reply->succeed(
            {{"items", QJsonArray{}}, {"page_info", QJsonObject{{"page", 1}, {"total", 0}}}});
        QVERIFY(runs.loadError().isEmpty());
        dungeons.reload();
        backend.last(QStringLiteral("GetDungeonStats")).reply->succeed(statsPage(1, 1));
        QVERIFY(dungeons.loadError().isEmpty());
    }

    // 审查 S2-2：副本统计读取失败不得清空历史页的副本选项（副本 chip 会变成「指定副本」）。
    void aFailedDungeonReadKeepsTheDutyOptions()
    {
        ControlledBackend backend;
        mr::StatisticsController statistics(&backend);
        statistics.dungeons()->reload();
        backend.last(QStringLiteral("GetDungeonStats")).reply->succeed(statsPage(1, 3));
        QCOMPARE(statistics.dutyOptions().size(), 3);
        statistics.dungeons()->reload();
        backend.last(QStringLiteral("GetDungeonStats")).reply->fail(QStringLiteral("ERR_INTERNAL"),
                                                                     QStringLiteral("gone"));
        QCOMPARE(statistics.dutyOptions().size(), 3);
    }
};
}

MR_DESKTOP_QTEST_SUITE(StatsRowsModel, StatsRowsModelTests, QCoreApplication)
#include "StatsRowsModelTests.moc"
