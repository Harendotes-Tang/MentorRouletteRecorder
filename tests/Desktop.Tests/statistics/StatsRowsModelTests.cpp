#include "DesktopTestRunner.h"
#include "ControlledWorkflowBackend.h"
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

class StatsRowsModelTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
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
