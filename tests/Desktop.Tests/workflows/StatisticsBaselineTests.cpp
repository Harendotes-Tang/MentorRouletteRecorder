// ---------------------------------------------------------------------------
// tst_statistics_baseline - StatisticsController's dashboard adoption and the
// achievement baseline save, on a controlled backend. The history, selection and
// revision half of the workflow controllers is in WorkflowControllerTests.cpp.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "CollectorRefusalTestSupport.h"
#include "ControlledWorkflowBackend.h"
#include "StatisticsController.h"
#include "IBackend.h"
#include "WorkflowDashboardAnswer.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QSignalSpy>
#include <QTest>
#include <memory>
#include <utility>

namespace {

using mrtest::ControlledBackend;

/// A dashboard answer carrying the achievement settings and the Collector's progress.
QJsonObject achievement(int goal, int baseline, int progress)
{
    return {{QStringLiteral("goal_count"), goal},
            {QStringLiteral("baseline_completed_count"), baseline},
            {QStringLiteral("achievement_progress"), progress},
            {QStringLiteral("remaining"), qMax(0, goal - progress)}};
}

/// $defs/IpcResponsePayloads.UpdateAchievementBaseline: no achievement_progress.
QJsonObject baselineSaved(int goal, int baseline)
{
    return {{QStringLiteral("goal_count"), goal},
            {QStringLiteral("baseline_completed_count"), baseline},
            {QStringLiteral("baseline_effective_at"), QStringLiteral("2026-10-03T08:00:00.000Z")},
            {QStringLiteral("updated_at_utc"), QStringLiteral("2026-10-03T08:00:00.000Z")},
            {QStringLiteral("audit_event_id"), QStringLiteral("00000000-0000-4000-8000-000000000001")}};
}
} // namespace

namespace {
class StatisticsBaselineTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void statisticsAdoptionPrecedesSignalsAndCompletion()
    {
        ControlledBackend backend;
        mr::StatisticsController statistics(&backend);
        QCOMPARE(statistics.dungeons()->parent(), &statistics);
        QCOMPARE(statistics.jobs()->parent(), &statistics);
        QStringList order;
        connect(&statistics, &mr::StatisticsController::dashboardChanged, this, [&] {
            QCOMPARE(statistics.dashboard().value(QStringLiteral("completed_count")).toInt(), 42);
            QCOMPARE(statistics.completedLast7Days(), 7);
            QCOMPARE(statistics.completedLast30Days(), 10);
            order << QStringLiteral("dashboard");
        });
        connect(&statistics, &mr::StatisticsController::trendChanged, this,
                [&] { order << QStringLiteral("trend"); });
        connect(&statistics, &mr::StatisticsController::dashboardRequestFinished, this,
                [&](bool ok) { QVERIFY(ok); order << QStringLiteral("projection"); });
        statistics.requestDashboard([&](bool ok) {
            QVERIFY(ok);
            QCOMPARE(statistics.trendBuckets().size(), 10);
            order << QStringLiteral("completion");
        });
        backend.last(QStringLiteral("GetDashboardStats")).reply->succeed(dashboard(42));
        QCOMPARE(order, (QStringList{QStringLiteral("dashboard"), QStringLiteral("trend"),
                                    QStringLiteral("projection"), QStringLiteral("completion")}));
        statistics.setTrendWindowDays(7);
        QCOMPARE(statistics.trendBuckets().size(), 7);
        QCOMPARE(backend.count(QStringLiteral("GetDashboardStats")), 1);
    }

    void synchronousStatisticsAndFailedReadRetainSnapshot()
    {
        ControlledBackend backend;
        backend.synchronous = true;
        backend.answer = dashboard(18);
        mr::StatisticsController statistics(&backend);
        int completed = 0;
        statistics.requestDashboard([&](bool ok) { QVERIFY(ok); ++completed; });
        QCOMPARE(completed, 1);
        QSignalSpy changed(&statistics, &mr::StatisticsController::dashboardChanged);
        backend.reject = true;
        statistics.requestDashboard([&](bool ok) { QVERIFY(!ok); ++completed; });
        QCOMPARE(completed, 2);
        QCOMPARE(changed.count(), 0);
        QCOMPARE(statistics.dashboard().value(QStringLiteral("completed_count")).toInt(), 18);
        QCOMPARE(statistics.trendBuckets().size(), 10);
    }

    void baselineFailureSignalOrderAndSuccessfulRefresh()
    {
        ControlledBackend backend;
        mr::StatisticsController statistics(&backend);
        // A save is sent only once the stored settings have been read (CS7-D3).
        statistics.refreshDashboard();
        backend.last(QStringLiteral("GetDashboardStats")).reply->succeed(achievement(2000, 0, 0));
        QStringList order;
        connect(&statistics, &mr::StatisticsController::baselineFailed, this,
                [&] { order << QStringLiteral("baseline"); });
        connect(&statistics, &mr::StatisticsController::mutationFailed, this,
                [&] { order << QStringLiteral("mutation"); });
        connect(&statistics, &mr::StatisticsController::toastRequested, this,
                [&] { order << QStringLiteral("toast"); });
        statistics.updateAchievementBaseline(2000, -1, QStringLiteral("reason"));
        backend.last(QStringLiteral("UpdateAchievementBaseline")).reply->fail(
            QStringLiteral("ERR_BAD_REQUEST"), QStringLiteral("invalid"));
        QCOMPARE(order, (QStringList{QStringLiteral("baseline"), QStringLiteral("mutation"),
                                    QStringLiteral("toast")}));
        QCOMPARE(backend.count(QStringLiteral("GetDashboardStats")), 1);
        statistics.updateAchievementBaseline(2000, 12, QStringLiteral("reason"));
        backend.last(QStringLiteral("UpdateAchievementBaseline")).reply->succeed({});
        QCOMPARE(backend.count(QStringLiteral("GetDashboardStats")), 2);
    }

    // CS7-D1：保存成功后的提示从 UpdateAchievementBaseline 的回应里读进度，可那份回应
    // 不带 achievement_progress（contracts/ipc-v1.schema.json），于是总是「进度 0」。
    // 进度取自保存之后重读的统计；重读失败时提示里不给进度，而不是给一个错的。
    void theSaveToastTakesItsProgressFromTheReReadDashboard()
    {
        ControlledBackend backend;
        mr::StatisticsController statistics(&backend);
        QStringList toasts;
        connect(&statistics, &mr::StatisticsController::toastRequested, this,
                [&](const QString &message) { toasts << message; });
        statistics.refreshDashboard();
        backend.last(QStringLiteral("GetDashboardStats")).reply->succeed(achievement(2000, 100, 104));

        statistics.updateAchievementBaseline(2000, 120, QStringLiteral("reason"));
        backend.last(QStringLiteral("UpdateAchievementBaseline")).reply->succeed(baselineSaved(2000, 120));
        // The reply has no progress to tell; the re-read has.
        QVERIFY2(toasts.isEmpty(), qPrintable(toasts.join(QLatin1Char('\n'))));
        QCOMPARE(backend.count(QStringLiteral("GetDashboardStats")), 2);
        QCOMPARE(backend.last(QStringLiteral("GetDashboardStats")).payload.value(QStringLiteral("filter")).toObject()
                     .value(QStringLiteral("region")).toString(), QStringLiteral("CN"));
        backend.last(QStringLiteral("GetDashboardStats")).reply->succeed(achievement(2000, 120, 131));
        QCOMPARE(toasts, QStringList{QString::fromUtf8("起始次数已设为 120 · 目标 2000 · 总进度 131")});

        // The following page refresh is independent of the read that authored the toast.
        backend.last(QStringLiteral("GetDashboardStats")).reply->succeed(achievement(2000, 120, 131));
        const int readsBeforeNextSave = backend.count(QStringLiteral("GetDashboardStats"));

        // The re-read fails: the save stands, and no figure is made up for it.
        toasts.clear();
        statistics.updateAchievementBaseline(1800, 120, QStringLiteral("reason"));
        backend.last(QStringLiteral("UpdateAchievementBaseline")).reply->succeed(baselineSaved(1800, 120));
        QCOMPARE(backend.count(QStringLiteral("GetDashboardStats")), readsBeforeNextSave + 1);
        backend.last(QStringLiteral("GetDashboardStats")).reply->fail(QStringLiteral("ERR_INTERNAL"),
                                                                      QStringLiteral("gone"));
        QCOMPARE(toasts, QStringList{QString::fromUtf8("起始次数已设为 120 · 目标 1800 · 已保存")});
    }

    void aReadStartedDuringTheSaveCannotReenableAnOldBaseline()
    {
        ControlledBackend backend;
        mr::StatisticsController statistics(&backend);
        const QString read = QStringLiteral("GetDashboardStats");
        const QString update = QStringLiteral("UpdateAchievementBaseline");
        statistics.refreshDashboard();
        backend.last(read).reply->succeed(achievement(2000, 10, 12));
        statistics.updateAchievementBaseline(2000, 100, QStringLiteral("settings"));
        statistics.refreshDashboard();
        const auto oldRead = backend.last(read).reply;
        backend.last(update).reply->succeed(baselineSaved(2000, 100));
        const auto reread = backend.last(read).reply;
        QVERIFY(reread && reread != oldRead);
        QVERIFY(!statistics.achievementSettingsLoaded());
        oldRead->succeed(achievement(2000, 10, 12));
        QVERIFY(!statistics.achievementSettingsLoaded());
        reread->fail(QStringLiteral("ERR_INTERNAL"), QStringLiteral("busy"));
        statistics.updateAchievementBaseline(3000, 10, QStringLiteral("guide"));
        QCOMPARE(backend.count(update), 1);
        backend.last(read).reply->succeed(achievement(2000, 100, 102));
        QVERIFY(statistics.achievementSettingsLoaded());
        QCOMPARE(statistics.baselineCount(), 100);
    }

    // CS7-D3：第一份统计读回之前，目标与基数只是默认值；这时的保存会把基数写成 0。
    // 读回之前不发送；连接断开后，在新连接里重新读回之前同样不发送，断开前发出、断开
    // 之后才回来的读取不算数。
    void aBaselineSaveWaitsForTheStoredSettingsOfThisConnection()
    {
        ControlledBackend backend;
        mr::StatisticsController statistics(&backend);
        QSignalSpy refused(&statistics, &mr::StatisticsController::baselineFailed);
        QSignalSpy loaded(&statistics, &mr::StatisticsController::achievementSettingsLoadedChanged);
        QVERIFY(!statistics.achievementSettingsLoaded());
        statistics.updateAchievementBaseline(1500, 0, QStringLiteral("reason"));
        QCOMPARE(backend.count(QStringLiteral("UpdateAchievementBaseline")), 0);
        QCOMPARE(refused.count(), 1);

        // A failed read tells nothing about what is stored.
        statistics.refreshDashboard();
        backend.last(QStringLiteral("GetDashboardStats")).reply->fail(QStringLiteral("ERR_INTERNAL"),
                                                                      QStringLiteral("gone"));
        QVERIFY(!statistics.achievementSettingsLoaded());

        statistics.refreshDashboard();
        backend.last(QStringLiteral("GetDashboardStats")).reply->succeed(achievement(1000, 640, 650));
        QVERIFY(statistics.achievementSettingsLoaded());
        QCOMPARE(loaded.count(), 1);
        statistics.updateAchievementBaseline(1500, 640, QStringLiteral("reason"));
        QCOMPARE(backend.count(QStringLiteral("UpdateAchievementBaseline")), 1);

        // The connection drops while a read is out; its late answer is not this connection's.
        statistics.refreshDashboard();
        const QPointer<mr::BackendReply> stale = backend.last(QStringLiteral("GetDashboardStats")).reply;
        statistics.forgetAchievementSettings();
        QVERIFY(!statistics.achievementSettingsLoaded());
        QCOMPARE(loaded.count(), 2);
        stale->succeed(achievement(1000, 640, 650));
        QVERIFY(!statistics.achievementSettingsLoaded());
        statistics.updateAchievementBaseline(1500, 640, QStringLiteral("reason"));
        QCOMPARE(backend.count(QStringLiteral("UpdateAchievementBaseline")), 1);
        QCOMPARE(refused.count(), 2);

        statistics.refreshDashboard();
        backend.last(QStringLiteral("GetDashboardStats")).reply->succeed(achievement(1000, 640, 650));
        QVERIFY(statistics.achievementSettingsLoaded());
        QCOMPARE(loaded.count(), 3);
    }
};
} // namespace

MR_DESKTOP_QTEST_SUITE(StatisticsBaseline, StatisticsBaselineTests, QCoreApplication)
#include "StatisticsBaselineTests.moc"
