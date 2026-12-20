#include "DesktopTestRunner.h"
#include "TestFonts.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "HistoryController.h"
#include "HistoryBatchTestSupport.h"
#include "MockBackend.h"
#include "MockBackendTestSupport.h"
#include "Formatters.h"
#include "JobCatalog.h"
#include "RoleCatalog.h"
#include "RunFormValidator.h"
#include "StatisticsController.h"

#include <QDir>
#include <QGuiApplication>
#include <QJsonArray>
#include <QSignalSpy>
#include <QTest>
#include <QTimeZone>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QQuickStyle>
#include <algorithm>
#include <memory>

namespace {
using mrtest::findVisualItem;
void clickItem(QQuickWindow *window, QQuickItem *item) {
    const QPoint point = item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
}
}

namespace {
class HistoryBatchTests final : public QObject {
    Q_OBJECT
private:
    template <typename Reveal>
    static void exerciseFilterConfirmationAndDelete(QQuickWindow *window, mr::AppController &app,
                                                    QQuickItem *page, QQuickItem *mark,
                                                    const Reveal &reveal, const QStringList &warnings)
    {
        const auto pending = [window] { return mrtest::findShownVisualItem(window->contentItem(), QStringLiteral("pendingReviewChip")); };
        const QString directory = qEnvironmentVariable("MR_HISTORY_UI_EVIDENCE_DIR", QDir::currentPath());
        QVERIFY(QDir().mkpath(directory));
        QTest::qWait(50);
        QVERIFY(window->grabWindow().save(directory + QStringLiteral("/history-") + QString::fromLatin1(QTest::currentDataTag()) + QStringLiteral(".png")));
        QVERIFY(reveal(mark));
        clickItem(window, mark);
        QTRY_VERIFY(pending());
        clickItem(window, pending());
        QTRY_VERIFY(app.historyFilterConfirmationPending());
        auto *keep = findVisualItem(window->contentItem(), QStringLiteral("historyKeepSelection"));
        QTRY_VERIFY(keep && keep->isVisible());
        QVERIFY(keep->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!app.historyFilterConfirmationPending());
        QCOMPARE(app.checkedHistoryRunCount(), 1);
        QVERIFY(!app.historyFilter().value(QStringLiteral("pending_review")).toBool());
        QVERIFY(reveal(mark));
        clickItem(window, mark);
        QTRY_VERIFY(pending());
        clickItem(window, pending());
        QTRY_VERIFY(app.historyFilterConfirmationPending());
        auto *accept = findVisualItem(window->contentItem(), QStringLiteral("historyConfirmFilter"));
        QVERIFY(accept);
        clickItem(window, accept);
        QTRY_COMPARE(app.checkedHistoryRunCount(), 0);
        QTRY_VERIFY(app.historyFilter().value(QStringLiteral("pending_review")).toBool());
        app.resetHistoryFilter();
        QTRY_VERIFY(!app.runs()->isLoading() && app.runs()->rowCount() > 0);
        app.setHistoryRunChecked(app.runs()->runAt(0), true);
        QVERIFY(QMetaObject::invokeMethod(page, "requestBatch", Q_ARG(QVariant, QStringLiteral("soft_delete"))));
        auto *confirm = findVisualItem(window->contentItem(), QStringLiteral("historyConfirmBatch"));
        QTRY_VERIFY(confirm && confirm->isVisible());
        QVERIFY(window->grabWindow().save(directory + QStringLiteral("/history-confirm-") + QString::fromLatin1(QTest::currentDataTag()) + QStringLiteral(".png")));
        clickItem(window, confirm);
        // While the batch runs, 全选当前页 waits with the rows' own boxes (review 2026-12-14, #32).
        // The page may already be reloading: the Collector announces the batch as stale
        // statistics before it answers it (MessageDispatcher.BatchMutateRuns).
        QVERIFY(app.historyBatchRunning());
        auto *selectAll = findVisualItem(window->contentItem(), QStringLiteral("selectCurrentHistoryPage"));
        QVERIFY(selectAll);
        QVERIFY(!selectAll->isEnabled());
        QTRY_VERIFY(!app.historyBatchRunning() && app.checkedHistoryRunCount() == 0);
        QTRY_VERIFY(selectAll->isEnabled());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
    }

    static void exerciseSelectionAndFilterConfirmation(QQuickWindow *window, mr::AppController &app, QQuickItem *page, QQuickItem *checkbox, QQuickItem *selectAll, QQuickItem *mark, const QStringList &warnings)
    {
        clickItem(window, checkbox);
        QTRY_COMPARE(app.checkedHistoryRunCount(), 1);
        QVERIFY(!app.hasSelection()); // 勾选不应打开详情遮住批量操作。
        clickItem(window, selectAll);
        QTRY_COMPARE(app.checkedHistoryRunCount(), app.runs()->rowCount());
        QVERIFY(app.checkedHistoryRunCount() < app.runs()->total());
        clickItem(window, selectAll);
        QTRY_COMPARE(app.checkedHistoryRunCount(), 0);
        clickItem(window, checkbox);
        QTRY_COMPARE(app.checkedHistoryRunCount(), 1);
        const auto filterBeforeJump = app.historyFilter();
        auto *jump = findVisualItem(window->contentItem(), QStringLiteral("historyPageJump"));
        QVERIFY(jump);
        auto *number = findVisualItem(jump, QStringLiteral("pageNumberField"));
        QVERIFY(number);
        auto *viewport = jump->parentItem();
        while (viewport && viewport->metaObject()->indexOfProperty("contentY") < 0)
            viewport = viewport->parentItem();
        QVERIFY(viewport);
        // A page of rows is sized to the window (review K3-1): the jump at the bottom and the
        // filter bar at the top are both on screen without scrolling, once a change in the
        // bar above the table (a filter chip appearing) has resized the page.
        // Wait for the model too: the debounced size change can still disable the pager,
        // reset its draft or move the navigation anchor to a different page.
        const auto reveal = [&](QQuickItem *item) {
            return QTest::qWaitFor([&] {
                const QRectF area(viewport->mapToScene(QPointF()), viewport->size());
                return app.runs()->pageSize() == page->property("rowsThatFit").toInt()
                    && !app.runs()->isLoading() && !viewport->property("moving").toBool()
                    && qFuzzyIsNull(viewport->property("contentY").toReal())
                    && area.contains(QRectF(item->mapToScene(QPointF()), item->size()));
            }, 3000);
        };
        for (const auto key : {Qt::Key_2, Qt::Key_1}) {
            const int expectedPage = (key == Qt::Key_2) ? 2 : 1;
            QVERIFY(reveal(jump));
            number->forceActiveFocus();
            QTRY_VERIFY(number->hasActiveFocus());
            QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
            QTest::keyClick(window, key);
            QCOMPARE(number->property("text").toString(), QString::number(expectedPage));
            QTest::keyClick(window, Qt::Key_Return);
            QTRY_VERIFY(!app.runs()->isLoading());
            QCOMPARE(app.runs()->page(), expectedPage);
            QCOMPARE(app.checkedHistoryRunCount(), 1);
            QCOMPARE(app.historyFilter(), filterBeforeJump);
        }
        QVERIFY(reveal(jump));
        exerciseFilterConfirmationAndDelete(window, app, page, mark, reveal, warnings);
        QVERIFY(!QTest::currentTestFailed());
    }

private Q_SLOTS:
    void regionMoveRetryKeepsPreviewAndRequestAfterReconnect()
    {
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        QVariantMap selected = row(firstId(), 3);
        selected.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
        selected.insert(QStringLiteral("region"), QStringLiteral("CN"));
        history.setRunChecked(selected, true);
        history.previewRegionMigration(QStringLiteral("GLOBAL"), 4);
        const auto preview = backend.last(QStringLiteral("PreviewRunRegionMigration"));
        QCOMPARE(preview.payload.value(QStringLiteral("profile_id")).toInt(), 4);
        preview.reply->succeed({{QStringLiteral("target_baseline"), 1444},
                                {QStringLiteral("contributing_count"), 1}});
        QTRY_VERIFY(!history.regionMigrationPreview().isEmpty());
        const QString reason = QStringLiteral("正确区服");
        history.movePreviewedRuns(1, reason);
        const auto first = backend.last(QStringLiteral("BatchMutateRuns"));
        QCOMPARE(first.payload.value(QStringLiteral("action")).toString(), QStringLiteral("move_region"));
        QCOMPARE(first.payload.value(QStringLiteral("baseline_overlap")).toInt(), 1);
        QCOMPARE(first.payload.value(QStringLiteral("expected_baseline")).toInt(), 1444);
        first.reply->fail(QStringLiteral("ERR_PIPE_CLOSED"), QStringLiteral("disconnected"));
        QTRY_VERIFY(!history.batchRunning());
        Q_EMIT backend.connectionChanged();
        history.movePreviewedRuns(1, reason);
        const auto retry = backend.last(QStringLiteral("BatchMutateRuns"));
        QVERIFY(retry.reply != first.reply);
        QCOMPARE(retry.id, first.id);
        QCOMPARE(retry.payload, first.payload);
        retry.reply->succeed({{QStringLiteral("changed_count"), 1}});
        QTRY_VERIFY(history.checkedRunIds().isEmpty());
    }

    // A preview cleared while it runs (the dialog closed, another region picked) still
    // runs to the end on the Collector, which refuses the next one until then: 预览
    // waits for it (audit 2026-12-02, X1).
    void aClearedRegionPreviewHoldsTheNextOneUntilItIsAnswered()
    {
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        QVariantMap selected = row(firstId(), 3);
        selected.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
        selected.insert(QStringLiteral("region"), QStringLiteral("CN"));
        history.setRunChecked(selected, true);
        history.previewRegionMigration(QStringLiteral("GLOBAL"), 4);
        const auto first = backend.last(QStringLiteral("PreviewRunRegionMigration"));
        QVERIFY(history.regionMigrationLoading());
        QVERIFY(!history.supersededRegionPreviewPending());
        history.clearRegionMigrationPreview();
        QVERIFY(history.supersededRegionPreviewPending());
        history.previewRegionMigration(QStringLiteral("TC"), 4);
        const auto second = backend.last(QStringLiteral("PreviewRunRegionMigration"));
        QVERIFY(second.reply != first.reply);
        QVERIFY(history.supersededRegionPreviewPending());
        // The old answer only lifts the hold; it is not taken for the new preview.
        first.reply->succeed({{QStringLiteral("target_baseline"), 7}, {QStringLiteral("contributing_count"), 1}});
        QVERIFY(!history.supersededRegionPreviewPending());
        QVERIFY(history.regionMigrationLoading());
        QVERIFY(history.regionMigrationPreview().isEmpty());
        second.reply->succeed({{QStringLiteral("target_baseline"), 1444}, {QStringLiteral("contributing_count"), 1}});
        QCOMPARE(history.regionMigrationPreview().value(QStringLiteral("target_baseline")).toInt(), 1444);
        QVERIFY(!history.supersededRegionPreviewPending());
    }

    // Moving one automatic record to another region and character (CorrectRun with
    // region_assignment) raises that character's progress by a completion no duty just
    // reached: like a batch move, the read after it only primes the milestone (audit
    // 2026-12-06, I2-1). Wired as AppController wires the two controllers.
    void aSingleRegionCorrectionReachesNoLap()
    {
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        mr::StatisticsController statistics(&backend);
        QObject::connect(&history, &mr::HistoryController::regionMovePendingChanged,
                         &statistics, &mr::StatisticsController::setHistoryRegionMovePending);
        QSignalSpy reached(&statistics, &mr::StatisticsController::regionalAchievementMilestoneReached);
        // Answers every dashboard read still open: CN untouched, GLOBAL at \a progress of 100.
        const auto answerReads = [&backend](int progress) {
            const QJsonArray achievements{
                QJsonObject{{"region", "CN"}, {"goal_count", 2000}, {"baseline_completed_count", 0},
                            {"achievement_progress", 0}, {"remaining", 2000}},
                QJsonObject{{"region", "GLOBAL"}, {"goal_count", 100}, {"baseline_completed_count", 0},
                            {"achievement_progress", progress}, {"remaining", 100 - progress}}};
            // By index: answering a read may queue the next one.
            // NOLINTNEXTLINE(modernize-loop-convert)
            for (qsizetype index = 0; index < backend.calls.size(); ++index) {
                const QPointer<mr::BackendReply> reply = backend.calls.at(index).reply;
                if (backend.calls.at(index).type == QLatin1String("GetDashboardStats") && reply && !reply->isFinished())
                    reply->succeed({{QStringLiteral("achievements"), achievements}});
            }
        };
        statistics.refreshDashboard();
        answerReads(99);

        QVariantMap record = row(firstId(), 2);
        record.insert(QStringLiteral("source"), QStringLiteral("AUTO_NETWORK"));
        record.insert(QStringLiteral("region"), QStringLiteral("CN"));
        history.selectRun(record);
        const QVariantMap assignment{{QStringLiteral("region"), QStringLiteral("GLOBAL")},
                                     {QStringLiteral("profile_id"), 4}, {QStringLiteral("expected_baseline"), 0},
                                     {QStringLiteral("baseline_overlap"), 0}};
        history.correctSelectedRun({{QStringLiteral("region_assignment"), assignment}},
                                   QString::fromUtf8("改正区服"), firstId(), 2);
        const auto correction = backend.last(QStringLiteral("CorrectRun"));
        QVERIFY(correction.reply);
        QVERIFY(correction.payload.value(QStringLiteral("changes")).toObject().contains(QStringLiteral("region_assignment")));
        QVERIFY(statistics.runMovesSettling());

        record.insert(QStringLiteral("revision"), 3);
        record.insert(QStringLiteral("region"), QStringLiteral("GLOBAL"));
        correction.reply->succeed({{QStringLiteral("run_id"), firstId()}, {QStringLiteral("revision"), 3},
                                   {QStringLiteral("run"), QJsonObject::fromVariantMap(record)}});
        // Answered: the read that follows (AppController::refreshAll) is still owed.
        QVERIFY(statistics.runMovesSettling());
        statistics.refreshDashboard();
        answerReads(100);
        QVERIFY(reached.isEmpty());
        QTRY_VERIFY(!statistics.runMovesSettling());

        // The observation is armed again: a real completion after it is celebrated.
        statistics.refreshDashboard();
        answerReads(200);
        QCOMPARE(reached.size(), 1);
    }

    // A revision read the Collector put off (ERR_DB_BUSY while a purge or a backup holds the
    // database) is not an empty chain: it is asked again. A refusal stands as an error until a
    // reconnect reads the chain once more (audit 2026-12-06, I2-2).
    void aFailedRevisionReadIsNotAnEmptyChain()
    {
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        const auto revisionReads = [&backend] {
            return static_cast<int>(std::ranges::count_if(backend.calls, [](const ControlledBackend::Call &call) {
                return call.type == QLatin1String("GetRunRevisions");
            }));
        };
        history.selectRun(row(firstId(), 2));
        QCOMPARE(history.revisionsState(), QStringLiteral("loading"));
        QCOMPARE(revisionReads(), 1);
        backend.last(QStringLiteral("GetRunRevisions")).reply->fail(QStringLiteral("ERR_DB_BUSY"),
                                                                    QString::fromUtf8("数据库正忙"));
        QCOMPARE(history.revisionsState(), QStringLiteral("loading"));
        QVERIFY(history.selectedRunRevisions().isEmpty());
        QTRY_COMPARE(revisionReads(), 2);
        const QJsonArray chain{
            QJsonObject{{"revision", 1}, {"actor", "SYSTEM"}},
            QJsonObject{{"revision", 2}, {"actor", "USER"},
                        {"changes", QJsonArray{QJsonObject{{"field", "result"}}}}}};
        backend.last(QStringLiteral("GetRunRevisions")).reply->succeed(
            {{QStringLiteral("items"), chain},
             {QStringLiteral("page_info"), QJsonObject{{"page", 1}, {"total", 2}}}});
        QCOMPARE(history.revisionsState(), QStringLiteral("ready"));
        QCOMPARE(history.selectedRunRevisions().size(), 2);
        QVERIFY(history.selectedRunCanUndo());

        history.selectRun(row(secondId(), 2));
        backend.last(QStringLiteral("GetRunRevisions")).reply->fail(QStringLiteral("ERR_NOT_FOUND"),
                                                                    QString::fromUtf8("找不到该记录"));
        QCOMPARE(history.revisionsState(), QStringLiteral("error"));
        QVERIFY(history.selectedRunRevisions().isEmpty());
        const int before = revisionReads();
        Q_EMIT backend.connectionChanged();
        QCOMPARE(revisionReads(), before + 1);
        QCOMPARE(history.revisionsState(), QStringLiteral("loading"));
        backend.last(QStringLiteral("GetRunRevisions")).reply->succeed(
            {{QStringLiteral("items"), chain},
             {QStringLiteral("page_info"), QJsonObject{{"page", 1}, {"total", 2}}}});
        QCOMPARE(history.revisionsState(), QStringLiteral("ready"));
        QCOMPARE(history.selectedRunRevisions().size(), 2);

        // A read put off every time is asked kRevisionReadAttempts times in all, then stands as an
        // error: the 1 s retry never turns into an endless poll (review RV-CPP L-3).
        history.selectRun(row(firstId(), 2));
        const int first = revisionReads();
        for (int read = 1; read <= 4; ++read) {
            QTRY_COMPARE(revisionReads(), first + read - 1);
            QCOMPARE(history.revisionsState(), QStringLiteral("loading"));
            backend.last(QStringLiteral("GetRunRevisions")).reply->fail(QStringLiteral("ERR_DB_BUSY"),
                                                                        QString::fromUtf8("数据库正忙"));
        }
        QCOMPARE(history.revisionsState(), QStringLiteral("error"));
        // Two retry periods, so a retry that comes late is still seen (review R5 L6).
        QTest::qWait(2100);
        QCOMPARE(revisionReads(), first + 3);
        QCOMPARE(history.revisionsState(), QStringLiteral("error"));
    }

    // The detail panel's 修改记录 reads that state: a failed read says so and offers 重试 instead of
    // 「尚无修改记录。」, which only an answered, empty chain shows (audit 2026-12-06, I2-2).
    void aFailedRevisionReadSaysSoOnTheDetailPanel()
    {
        ControlledBackend backend;
        mr::AppController app(&backend, nullptr);
        mr::Formatters formatters; mr::JobCatalog jobs; mr::RoleCatalog roles; mr::RunFormValidator validator;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("App"), &app);
        engine.rootContext()->setContextProperty(QStringLiteral("Fmt"), &formatters);
        engine.rootContext()->setContextProperty(QStringLiteral("Jobs"), &jobs);
        engine.rootContext()->setContextProperty(QStringLiteral("Roles"), &roles);
        engine.rootContext()->setContextProperty(QStringLiteral("RunForm"), &validator);
        engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    visible: true; width: 1140; height: 790
    HistoryPage { objectName: "historyUnderTest"; anchors.fill: parent; detailTab: "revs" }
})", QUrl());
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(QTest::qWaitForWindowExposed(window));
        const auto revisionReads = [&backend] {
            return static_cast<int>(std::ranges::count_if(backend.calls, [](const ControlledBackend::Call &call) {
                return call.type == QLatin1String("GetRunRevisions");
            }));
        };
        const auto shown = [window](const char *name) {
            return mrtest::findShownVisualItem(window->contentItem(), QString::fromLatin1(name));
        };

        app.selectRun(row(firstId(), 2));
        QTRY_VERIFY(shown("runDetailPanel"));
        QCOMPARE(app.property("selectedRunRevisionsState").toString(), QStringLiteral("loading"));
        // Still being read: neither an empty chain nor a failure.
        QVERIFY(!shown("noRevisionsText"));
        QVERIFY(!shown("revisionsReadFailed"));

        const int reads = revisionReads();
        backend.last(QStringLiteral("GetRunRevisions")).reply->fail(QStringLiteral("ERR_NOT_FOUND"),
                                                                    QString::fromUtf8("找不到该记录"));
        QCOMPARE(app.property("selectedRunRevisionsState").toString(), QStringLiteral("error"));
        QTRY_VERIFY(shown("revisionsReadFailed"));
        QVERIFY(!shown("noRevisionsText"));
        QVERIFY(mrtest::findVisualItem(shown("revisionsReadFailed"), QStringLiteral("retryRevisionsButton")));

        // 重试 reads the chain again.
        clickItem(window, shown("retryRevisionsButton"));
        QTRY_COMPARE(revisionReads(), reads + 1);
        QCOMPARE(app.property("selectedRunRevisionsState").toString(), QStringLiteral("loading"));
        QTRY_VERIFY(!shown("revisionsReadFailed"));

        // Answered and empty: only now 尚无修改记录.
        backend.last(QStringLiteral("GetRunRevisions")).reply->succeed(
            {{QStringLiteral("items"), QJsonArray{}},
             {QStringLiteral("page_info"), QJsonObject{{"page", 1}, {"total", 0}}}});
        QCOMPARE(app.property("selectedRunRevisionsState").toString(), QStringLiteral("ready"));
        QTRY_VERIFY(shown("noRevisionsText"));
        QVERIFY(!shown("revisionsReadFailed"));
    }

    void initTestCase() {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
        qmlRegisterType(QUrl::fromLocalFile(mrtest::qmlSourceRoot() + QStringLiteral("/pages/HistoryPage.qml")), "MentorRecorder", 1, 0, "HistoryPage");
    }
    void crossPageSelectionKeepsOriginalRevisionsAndConflictKeepsSelection() {
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        history.runs()->setPageSize(1);
        QCOMPARE(backend.last(QStringLiteral("QueryRuns")).payload.value(QStringLiteral("sort")).toObject().value(QStringLiteral("field")).toString(), QStringLiteral("history_date"));
        backend.completePage(row(firstId(), 4));
        history.setCurrentPageChecked(true);
        QVERIFY(history.allCurrentPageChecked());
        history.runs()->nextPage();
        backend.completePage(row(secondId(), 7), 2);
        history.setCurrentPageChecked(true);
        QCOMPARE(history.checkedRunIds(), QStringList({firstId(), secondId()}));
        history.adoptRunRevisionFromEvent(QJsonObject::fromVariantMap(row(firstId(), 9)));
        history.mutateCheckedRuns(QStringLiteral("soft_delete"), QStringLiteral("清理记录"));
        const auto sent = backend.last(QStringLiteral("BatchMutateRuns"));
        const auto targets = sent.payload.value(QStringLiteral("runs")).toArray();
        QCOMPARE(targets.size(), 2);
        QCOMPARE(targets[0].toObject().value(QStringLiteral("expected_revision")).toInt(), 4);
        QCOMPARE(targets[1].toObject().value(QStringLiteral("expected_revision")).toInt(), 7);
        history.clearCheckedRuns();
        QCOMPARE(history.checkedRunCount(), 2); // 请求进行中不允许选择变化。
        sent.reply->fail(QStringLiteral("ERR_REVISION_CONFLICT"), QStringLiteral("记录已更新"));
        QVERIFY(!history.batchRunning());
        QCOMPARE(history.checkedRunCount(), 2);
        QVERIFY(history.batchFeedback().contains(QStringLiteral("重新勾选")));
    }
    // 勾选全部 reads every matching record instead of a tick per page. A row checked
    // before keeps the revision it was checked with; a failed or abandoned read
    // changes nothing.
    void checkAllMatchingReadsTheWholeFilterAndKeepsEarlierRevisions() {
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        history.runs()->setPageSize(1);
        backend.completePage(row(firstId(), 4));
        history.setCurrentPageChecked(true);
        const QJsonObject everything{
            {QStringLiteral("selection_id"), QStringLiteral("8367ddf3-2401-477f-b450-fb98a296bdb5")},
            {QStringLiteral("items"), QJsonArray{QJsonObject::fromVariantMap(row(firstId(), 9)),
                                                 QJsonObject::fromVariantMap(row(secondId(), 7))}},
            {QStringLiteral("page_info"), QJsonObject{{QStringLiteral("page"), 1}, {QStringLiteral("page_size"), 200},
                                                        {QStringLiteral("total"), 2}}}};

        history.checkAllMatchingRuns();
        QVERIFY(history.checkAllLoading());
        QCOMPARE(backend.last(QStringLiteral("QueryHistorySelection")).payload.value(QStringLiteral("page")).toInt(), 1);
        QCOMPARE(backend.last(QStringLiteral("QueryHistorySelection")).payload.value(QStringLiteral("filter")).toObject(),
                 QJsonObject::fromVariantMap(history.historyFilter()));
        backend.last(QStringLiteral("QueryHistorySelection")).reply->fail(QStringLiteral("ERR_INTERNAL"), QStringLiteral("读取失败"));
        QVERIFY(!history.checkAllLoading());
        QCOMPARE(history.checkedRunIds(), QStringList({firstId()}));

        // 取消勾选 while the read is on its way: its late answer checks nothing.
        history.checkAllMatchingRuns();
        const auto abandoned = backend.last(QStringLiteral("QueryHistorySelection"));
        history.clearCheckedRuns();
        QVERIFY(!history.checkAllLoading());
        abandoned.reply->succeed(everything);
        QCOMPARE(history.checkedRunCount(), 0);

        // Unchecking one row, or a batch sent meanwhile, drops the read as well: its rows
        // would come back checked, with the revisions from before the batch.
        history.setCurrentPageChecked(true);
        history.checkAllMatchingRuns();
        const auto afterUncheck = backend.last(QStringLiteral("QueryHistorySelection"));
        history.setRunChecked(row(firstId(), 4), false);
        QVERIFY(!history.checkAllLoading());
        afterUncheck.reply->succeed(everything);
        QCOMPARE(history.checkedRunCount(), 0);
        history.setCurrentPageChecked(true);
        history.checkAllMatchingRuns();
        const auto duringBatch = backend.last(QStringLiteral("QueryHistorySelection"));
        history.mutateCheckedRuns(QStringLiteral("soft_delete"), QStringLiteral("清理记录"));
        QVERIFY(!history.checkAllLoading());
        backend.last(QStringLiteral("BatchMutateRuns")).reply->fail(QStringLiteral("ERR_REVISION_CONFLICT"), QStringLiteral("记录已更新"));
        duringBatch.reply->succeed(everything);
        QCOMPARE(history.checkedRunIds(), QStringList({firstId()}));
        history.clearCheckedRuns();

        history.setCurrentPageChecked(true);
        history.checkAllMatchingRuns();
        backend.last(QStringLiteral("QueryHistorySelection")).reply->succeed(everything);
        QVERIFY(!history.checkAllLoading());
        QCOMPARE(history.checkedRunIds(), QStringList({firstId(), secondId()}));
        history.mutateCheckedRuns(QStringLiteral("soft_delete"), QStringLiteral("清理记录"));
        const auto targets = backend.last(QStringLiteral("BatchMutateRuns")).payload.value(QStringLiteral("runs")).toArray();
        QCOMPARE(targets.size(), 2);
        QCOMPARE(targets[0].toObject().value(QStringLiteral("expected_revision")).toInt(), 4);
        QCOMPARE(targets[1].toObject().value(QStringLiteral("expected_revision")).toInt(), 7);
    }
    void filterChangesRequireExplicitConfirmation() {
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        history.setRunChecked(row(firstId(), 2), true);
        history.setHistoryFilter({{QStringLiteral("pending_review"), true}});
        QVERIFY(history.filterConfirmationPending());
        QCOMPARE(history.checkedRunCount(), 1);
        QVERIFY(backend.calls.isEmpty());
        history.confirmHistoryFilterChange(false);
        QVERIFY(!history.historyFilter().contains(QStringLiteral("pending_review")));
        QCOMPARE(history.checkedRunCount(), 1);
        history.setHistoryFilter({{QStringLiteral("pending_review"), true}});
        history.confirmHistoryFilterChange(true);
        QCOMPARE(history.checkedRunCount(), 0);
        QCOMPARE(history.historyFilter().value(QStringLiteral("date_field")).toString(), QStringLiteral("matched_at_utc"));
        QVERIFY(history.historyFilter().value(QStringLiteral("pending_review")).toBool());
        QVERIFY(backend.last(QStringLiteral("QueryRuns")).reply);
    }
    void purgeAndRestoreRefuseLiveOrMixedSelectionBeforeSending() {
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        history.setRunChecked(row(firstId(), 1), true);
        history.setRunChecked(row(secondId(), 2, true), true);
        history.mutateCheckedRuns(QStringLiteral("purge"), QStringLiteral("原因"));
        history.mutateCheckedRuns(QStringLiteral("restore"), QStringLiteral("原因"));
        history.mutateCheckedRuns(QStringLiteral("soft_delete"), QStringLiteral("原因"));
        QVERIFY(backend.calls.isEmpty());
        history.setRunChecked(row(firstId(), 1), false);
        history.mutateCheckedRuns(QStringLiteral("purge"), QStringLiteral("原因"));
        QVERIFY(backend.last(QStringLiteral("BatchMutateRuns")).reply);
    }
    void retentionNeedsAValidReadAfterReconnect()
    {
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        const QString read = QStringLiteral("GetHistoryRetentionSettings");
        const QString write = QStringLiteral("UpdateHistoryRetentionSettings");
        const QString days = QStringLiteral("retention_days");
        history.refreshRetentionSettings();
        backend.last(read).reply->succeed({{days, 90}});
        QVERIFY(history.retentionLoaded());
        history.refreshRetentionSettings();
        const auto stale = backend.last(read).reply;
        backend.online = false;
        Q_EMIT backend.connectionChanged();
        QVERIFY(!history.retentionLoaded());
        QCOMPARE(history.retentionDays(), -1);
        backend.online = true;
        Q_EMIT backend.connectionChanged();
        const auto current = backend.last(read).reply;
        QVERIFY(current && current != stale);
        stale->succeed({{days, 90}});
        QVERIFY(!history.retentionLoaded());
        history.updateRetentionSettings(90);
        QVERIFY(!backend.last(write).reply);
        current->fail(QStringLiteral("ERR_TIMEOUT"), QStringLiteral("timeout"));
        QVERIFY(!history.retentionLoaded());
        history.updateRetentionSettings(0);
        QVERIFY(!backend.last(write).reply);
        history.refreshRetentionSettings();
        backend.last(read).reply->succeed({});
        QVERIFY(!history.retentionLoaded()); // Missing days must not mean "never purge".
        history.refreshRetentionSettings();
        backend.last(read).reply->succeed({{days, 7}});
        QCOMPARE(history.retentionDays(), 7);
        history.updateRetentionSettings(14);
        QCOMPARE(backend.last(write).payload.value(days).toInt(), 14);
    }

    void staleRetentionSaveCannotFinishANewDatabasesSave()
    {
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        const QString read = QStringLiteral("GetHistoryRetentionSettings");
        const QString write = QStringLiteral("UpdateHistoryRetentionSettings");
        const QString days = QStringLiteral("retention_days");
        history.refreshRetentionSettings();
        backend.last(read).reply->succeed({{days, 30}});
        history.updateRetentionSettings(0);
        const auto previous = backend.last(write).reply;
        QVERIFY(previous && history.retentionSaving());
        history.invalidateDatabaseScope();
        QVERIFY(!history.retentionSaving());
        QVERIFY(!history.retentionLoaded());
        backend.last(read).reply->succeed({{days, 60}});
        history.updateRetentionSettings(45);
        const auto current = backend.last(write).reply;
        QVERIFY(current && current != previous);
        previous->succeed({{days, 0}});
        QVERIFY(history.retentionSaving());
        QCOMPARE(history.retentionDays(), 60);
        QVERIFY(history.retentionFeedback().isEmpty());
        current->succeed({{days, 45}});
        QVERIFY(!history.retentionSaving());
        QCOMPARE(history.retentionDays(), 45);
    }

    void retentionOnlyChangesAfterCollectorConfirmation() {
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        history.refreshRetentionSettings();
        backend.last(QStringLiteral("GetHistoryRetentionSettings")).reply->succeed({{QStringLiteral("retention_days"), 30}});
        QCOMPARE(history.retentionDays(), 30);
        history.updateRetentionSettings(0);
        QCOMPARE(history.retentionDays(), 30);
        QVERIFY(history.retentionSaving());
        backend.last(QStringLiteral("UpdateHistoryRetentionSettings")).reply->succeed({{QStringLiteral("retention_days"), 0}});
        QCOMPARE(history.retentionDays(), 0);
        QVERIFY(!history.retentionSaving());
    }
    void sourceCalendarDayFilterKeepsAllRawDateFormatsInNegativeTimezone() {
        mr::MockBackend backend;
        QJsonArray fixtures;
        for (const QString &raw : {QStringLiteral("2024-09-24"), QStringLiteral("2024/9/24"), QStringLiteral("2024.9.24")}) {
            QString id = firstId();
            if (raw.contains(QLatin1Char('.'))) id = QStringLiteral("00000000-0000-0000-0000-000000000004");
            else if (raw.contains(QLatin1Char('/'))) id = secondId();
            QJsonObject run = QJsonObject::fromVariantMap(row(id, 1));
            run.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
            run.insert(QStringLiteral("import_metadata"), QJsonObject{{QStringLiteral("source_recorded_at"), raw}});
            fixtures.append(run);
        }
        QJsonObject instant = QJsonObject::fromVariantMap(row(QStringLiteral("00000000-0000-0000-0000-000000000003"), 1));
        instant.insert(QStringLiteral("matched_at_utc"), QStringLiteral("2024-09-24T02:00:00.000Z")); // UTC−4: Sep 23.
        fixtures.append(instant);
        backend.resetRuns(fixtures);
        QJsonObject filter{{QStringLiteral("date_field"), QStringLiteral("history_date")},
            {QStringLiteral("from_utc"), QStringLiteral("2024-09-24T04:00:00.000Z")},
            {QStringLiteral("to_utc"), QStringLiteral("2024-09-25T03:59:59.999Z")},
            {QStringLiteral("history_from_day"), QStringLiteral("2024-09-24")},
            {QStringLiteral("history_to_day"), QStringLiteral("2024-09-24")}};
        const auto all = mrtest::ask(backend, QStringLiteral("QueryRuns"), {{QStringLiteral("filter"), filter}});
        QVERIFY(all.ok);
        QCOMPARE(all.payload.value(QStringLiteral("items")).toArray().size(), 3);
        filter.insert(QStringLiteral("run_id"), QJsonArray{secondId()});
        const auto one = mrtest::ask(backend, QStringLiteral("QueryRuns"), {{QStringLiteral("filter"), filter}});
        const QJsonArray items = one.payload.value(QStringLiteral("items")).toArray();
        QCOMPARE(items.size(), 1);
        QCOMPARE(items.first().toObject().value(QStringLiteral("run_id")).toString(), secondId());
    }
    void importedMaintenanceRevisionCannotUndoEvenWithOnlyPendingFlagChange() {
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        history.selectRun(row(firstId(), 2));
        const QJsonObject revision{{QStringLiteral("revision"), 2}, {QStringLiteral("actor"), QStringLiteral("SYSTEM")},
            {QStringLiteral("reason"), QStringLiteral("依据导入来源审计维护历史身份；缺游戏时间保留待补充，不作为采集结果待复核。")},
            {QStringLiteral("changes"), QJsonArray{QJsonObject{{QStringLiteral("field"), QStringLiteral("pending_review")}}}}};
        backend.last(QStringLiteral("GetRunRevisions")).reply->succeed({{QStringLiteral("items"), QJsonArray{revision}}});
        QVERIFY(!history.selectedRunCanUndo());
    }
    // 撤销 is offered only where RunMutationService.UndoRevision takes it back: never for the
    // system revision that settled an unfinished run (crash recovery), the one that turned a run
    // that never entered its duty into 进本前取消, or an older duty revision that kept no duty
    // identity. Each was offered and always refused (review 2026-12-16, 4.2).
    void undoIsOfferedOnlyWhereTheCollectorTakesItBack_data() {
        QTest::addColumn<QJsonObject>("current");
        QTest::addColumn<QJsonObject>("revision");
        QTest::addColumn<bool>("undoable");
        const auto change = [](const char *field, const QJsonValue &oldValue, const QJsonValue &newValue) {
            return QJsonObject{{QStringLiteral("field"), QLatin1String(field)},
                               {QStringLiteral("old_value"), oldValue}, {QStringLiteral("new_value"), newValue}};
        };
        const auto revisionBy = [](const char *actor, const QJsonArray &changes) {
            return QJsonObject{{QStringLiteral("revision"), 2}, {QStringLiteral("actor"), QLatin1String(actor)},
                               {QStringLiteral("reason"), QStringLiteral("reason")}, {QStringLiteral("changes"), changes}};
        };
        const QJsonValue null(QJsonValue::Null);
        const QJsonObject settled{{QStringLiteral("source"), QStringLiteral("AUTO_NETWORK")},
                                  {QStringLiteral("result"), QStringLiteral("INTERRUPTED")},
                                  {QStringLiteral("ended_at_utc"), QStringLiteral("2026-12-01T10:00:00.000Z")},
                                  {QStringLiteral("pending_review"), true}};
        const QJsonArray settling{change("result", QStringLiteral("UNKNOWN"), QStringLiteral("INTERRUPTED")),
                                  change("ended_at_utc", null, QStringLiteral("2026-12-01T10:00:00.000Z")),
                                  change("pending_review", false, true)};
        QTest::newRow("system settlement") << settled << revisionBy("SYSTEM", settling) << false;
        QJsonObject flagged = settled;
        flagged.insert(QStringLiteral("result"), QStringLiteral("COMPLETED"));
        QTest::newRow("system review flag") << flagged
            << revisionBy("SYSTEM", {change("pending_review", false, true)}) << true;
        const QJsonObject cancelled{{QStringLiteral("source"), QStringLiteral("AUTO_NETWORK")},
                                    {QStringLiteral("result"), QStringLiteral("CANCELLED_BEFORE_ENTRY")},
                                    {QStringLiteral("entered_at_utc"), null},
                                    {QStringLiteral("ended_at_utc"), QStringLiteral("2026-12-01T10:00:00.000Z")}};
        QTest::newRow("system entry repair") << cancelled
            << revisionBy("SYSTEM", {change("result", QStringLiteral("COMPLETED"), QStringLiteral("CANCELLED_BEFORE_ENTRY"))})
            << false;
        QTest::newRow("legacy duty revision") << QJsonObject{{QStringLiteral("content_id"), 2}}
            << revisionBy("USER", {change("content_id", 1, 2)}) << false;
        QTest::newRow("duty revision with its identity") << QJsonObject{{QStringLiteral("content_id"), 2}}
            << revisionBy("USER", {change("content_id", 1, 2), change("duty_identity", QJsonObject{}, QJsonObject{})})
            << true;
    }
    void undoIsOfferedOnlyWhereTheCollectorTakesItBack() {
        QFETCH(QJsonObject, current);
        QFETCH(QJsonObject, revision);
        QFETCH(bool, undoable);
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        QVariantMap selected = row(firstId(), 2);
        for (auto it = current.constBegin(); it != current.constEnd(); ++it)
            selected.insert(it.key(), it.value().toVariant());
        history.selectRun(selected);
        backend.last(QStringLiteral("GetRunRevisions")).reply->succeed({{QStringLiteral("items"), QJsonArray{revision}}});
        QCOMPARE(history.selectedRunCanUndo(), undoable);
    }
    // 区服迁移 with no reason, or a reason past 500 characters, says why it was not sent
    // instead of doing nothing (review 2026-12-16, B).
    void aRegionMoveWithoutAValidReasonSaysWhy() {
        ControlledBackend backend;
        mr::HistoryController history(&backend);
        QVariantMap selected = row(firstId(), 3);
        selected.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
        selected.insert(QStringLiteral("region"), QStringLiteral("CN"));
        history.setRunChecked(selected, true);
        history.previewRegionMigration(QStringLiteral("GLOBAL"), 4);
        backend.last(QStringLiteral("PreviewRunRegionMigration")).reply->succeed(
            {{QStringLiteral("target_baseline"), 1444}, {QStringLiteral("contributing_count"), 1}});
        for (const QString &reason : {QStringLiteral("   "), QString(mr::RunFormValidator::kMaxReasonLength + 1, QLatin1Char('x'))}) {
            history.movePreviewedRuns(0, reason);
            QVERIFY(backend.last(QStringLiteral("BatchMutateRuns")).type.isEmpty());
            QVERIFY(!history.batchRunning());
            QVERIFY2(!history.batchFeedback().isEmpty(), qPrintable(reason.left(8)));
        }
        history.movePreviewedRuns(0, QString(mr::RunFormValidator::kMaxReasonLength, QLatin1Char('x')));
        QVERIFY(history.batchRunning());
    }
    void sourceCalendarDaySortUsesLocalMidnightWithoutChangingFilters_data() {
        QTest::addColumn<int>("dayOffset");
        QTest::addColumn<int>("hour");
        QTest::addColumn<bool>("sourceFirst");
        QTest::newRow("same-day-two-am") << 0 << 2 << true;
        QTest::newRow("previous-day-eleven-pm") << -1 << 23 << false;
        QTest::newRow("following-day-one-am") << 1 << 1 << true;
    }
    void sourceCalendarDaySortUsesLocalMidnightWithoutChangingFilters() {
        QFETCH(int, dayOffset);
        QFETCH(int, hour);
        QFETCH(bool, sourceFirst);
        mr::MockBackend backend;
        const QDate sourceDay(2024, 9, 24);
        QJsonObject source = QJsonObject::fromVariantMap(row(firstId(), 1));
        source.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
        source.insert(QStringLiteral("import_metadata"), QJsonObject{{QStringLiteral("source_recorded_at"), QStringLiteral("2024/9/24")}});
        QJsonObject actual = QJsonObject::fromVariantMap(row(secondId(), 1));
        actual.insert(QStringLiteral("entered_at_utc"), QDateTime(sourceDay.addDays(dayOffset), QTime(hour, 0),
            QTimeZone::systemTimeZone()).toUTC().toString(Qt::ISODateWithMs));
        backend.resetRuns({actual, source});
        for (bool ascending : {true, false}) {
            const QJsonObject sort{{QStringLiteral("field"), QStringLiteral("history_date")},
                {QStringLiteral("direction"), ascending ? QStringLiteral("asc") : QStringLiteral("desc")}};
            const auto sorted = mrtest::ask(backend, QStringLiteral("QueryRuns"), {{QStringLiteral("sort"), sort}});
            QVERIFY(sorted.ok);
            const QJsonArray rows = sorted.payload.value(QStringLiteral("items")).toArray();
            QCOMPARE(rows.size(), 2);
            QCOMPARE(rows.first().toObject().value(QStringLiteral("run_id")).toString(), sourceFirst == ascending ? firstId() : secondId());
        }
        // The default instant filter remains UTC-day based; only the comparison
        // key used by ORDER BY treats a raw calendar day as local midnight.
        const QJsonObject filter{{QStringLiteral("date_field"), QStringLiteral("history_date")},
            {QStringLiteral("run_id"), QJsonArray{firstId()}},
            {QStringLiteral("from_utc"), QStringLiteral("2024-09-24T00:00:00.000Z")},
            {QStringLiteral("to_utc"), QStringLiteral("2024-09-24T00:00:00.000Z")}};
        const auto filtered = mrtest::ask(backend, QStringLiteral("QueryRuns"), {{QStringLiteral("filter"), filter}});
        QVERIFY(filtered.ok);
        QCOMPARE(filtered.payload.value(QStringLiteral("items")).toArray().size(), 1);
    }
    void nativeFiltersConfirmationSelectionAndDateProjection_data() {
        QTest::addColumn<bool>("dark"); QTest::addColumn<bool>("narrow");
        QTest::newRow("normal-light") << false << false;
        QTest::newRow("normal-dark") << true << false;
        QTest::newRow("narrow-light") << false << true;
        QTest::newRow("narrow-dark") << true << true;
    }
    void nativeFiltersConfirmationSelectionAndDateProjection() {
        QFETCH(bool, dark); QFETCH(bool, narrow);
        mr::MockBackend backend;
        mr::AppController app(&backend, nullptr);
        app.setThemeMode(dark ? QStringLiteral("dark") : QStringLiteral("light"));
        mr::Formatters formatters; mr::JobCatalog jobs; mr::RoleCatalog roles; mr::RunFormValidator validator;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("App"), &app);
        engine.rootContext()->setContextProperty(QStringLiteral("Fmt"), &formatters);
        engine.rootContext()->setContextProperty(QStringLiteral("Jobs"), &jobs);
        engine.rootContext()->setContextProperty(QStringLiteral("Roles"), &roles);
        engine.rootContext()->setContextProperty(QStringLiteral("RunForm"), &validator);
        engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) { for (const auto &error : errors) warnings.append(error.toString()); });
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    visible: true; width: 1140; height: 790; color: Theme.windowBackground
    HistoryPage { objectName: "historyUnderTest"; anchors.fill: parent; anchors.margins: 24 }
    RunDetailPanel { objectName: "detailFacts"; visible: false; width: 380; height: 600 }
})", QUrl());
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        window->resize(narrow ? QSize(720, 760) : QSize(1140, 790));
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        QTRY_VERIFY(!app.runs()->isLoading() && app.runs()->rowCount() > 0);
        auto *page = findVisualItem(window->contentItem(), QStringLiteral("historyUnderTest"));
        QVERIFY(page);
        auto *detail = findVisualItem(window->contentItem(), QStringLiteral("detailFacts"));
        QVERIFY(detail);
        for (const QString &source : {QStringLiteral("IMPORT"), QStringLiteral("AUTO_NETWORK")}) {
            const QVariantMap missing{{QStringLiteral("source"), source}, {QStringLiteral("result"), QStringLiteral("COMPLETED")}};
            // The 标记 column and the detail ask the same rule (Theme.importIncomplete).
            QVariant returned;
            const QVariant input = missing;
            QVERIFY(QMetaObject::invokeMethod(page, "runMarks", Q_RETURN_ARG(QVariant, returned), Q_ARG(QVariant, input)));
            const QVariantList marks = mrtest::qmlList(returned);
            QCOMPARE(std::ranges::any_of(marks, [](const QVariant &mark) {
                return mark.toMap().value(QStringLiteral("label")).toString() == QString::fromUtf8("待补充");
            }), source == QLatin1String("IMPORT"));
            detail->setProperty("runData", missing);
            QCOMPARE(detail->property("importIncomplete").toBool(), source == QLatin1String("IMPORT"));
            bool hasSupplement = false;
            const QVariantList infoFields = mrtest::qmlList(detail->property("infoFields"));
            for (const QVariant &field : infoFields)
                hasSupplement |= field.toMap().value(QStringLiteral("v")).toString() == QStringLiteral("待补充");
            QCOMPARE(hasSupplement, source == QLatin1String("IMPORT"));
        }
        // 标记: every word of the column comes with the sentence that explains it (a tester
        // did not know what 待补充 and 已确认 meant, 2026-11-20).
        {
            const auto marksOf = [page](const QVariantMap &run) {
                QVariant returned;
                QMetaObject::invokeMethod(page, "runMarks", Q_RETURN_ARG(QVariant, returned), Q_ARG(QVariant, QVariant(run)));
                QStringList labels;
                const QVariantList marks = mrtest::qmlList(returned);
                for (const QVariant &mark : marks) {
                    const QVariantMap entry = mark.toMap();
                    if (entry.value(QStringLiteral("tip")).toString().size() < 6) return QStringList{QStringLiteral("(no tip)")};
                    labels.append(entry.value(QStringLiteral("label")).toString());
                }
                return labels;
            };
            QCOMPARE(marksOf({{QStringLiteral("source"), QStringLiteral("IMPORT")}, {QStringLiteral("result"), QStringLiteral("UNKNOWN")}}),
                     QStringList{QString::fromUtf8("待补充")});
            // Answered or filled in without overruling anything: 已确认, only when the
            // Collector says so (review_confirmed). Overruled: 已修正, never both.
            QCOMPARE(marksOf({{QStringLiteral("source"), QStringLiteral("AUTO_NETWORK")}, {QStringLiteral("revision"), 2},
                              {QStringLiteral("review_confirmed"), true}}),
                     QStringList{QString::fromUtf8("已确认")});
            // A later revision that confirmed nothing - moved to another character or
            // region, deleted and restored - and a Collector that does not send the
            // field show no mark (audit 2026-11-26, K3-1).
            QVERIFY(marksOf({{QStringLiteral("source"), QStringLiteral("AUTO_NETWORK")}, {QStringLiteral("revision"), 3},
                             {QStringLiteral("review_confirmed"), false}}).isEmpty());
            QVERIFY(marksOf({{QStringLiteral("source"), QStringLiteral("AUTO_NETWORK")}, {QStringLiteral("revision"), 2}}).isEmpty());
            QCOMPARE(marksOf({{QStringLiteral("source"), QStringLiteral("AUTO_NETWORK")}, {QStringLiteral("revision"), 3},
                              {QStringLiteral("manually_corrected"), true}}),
                     QStringList{QString::fromUtf8("已修正")});
            // A record whose recognised region was moved is 已修正 (audit 2026-12-06, L1-1). A
            // row that ever carries both flags shows 已修正 alone: 已确认 says nothing was overruled.
            QCOMPARE(marksOf({{QStringLiteral("source"), QStringLiteral("AUTO_NETWORK")}, {QStringLiteral("revision"), 2},
                              {QStringLiteral("manually_corrected"), true}, {QStringLiteral("review_confirmed"), true}}),
                     QStringList{QString::fromUtf8("已修正")});
            QCOMPARE(marksOf({{QStringLiteral("source"), QStringLiteral("AUTO_NETWORK")}, {QStringLiteral("pending_review"), true},
                              {QStringLiteral("revision"), 2}, {QStringLiteral("joined_in_progress"), true}}),
                     (QStringList{QString::fromUtf8("待复核"), QString::fromUtf8("中途加入")}));
            QVERIFY(marksOf({{QStringLiteral("source"), QStringLiteral("AUTO_NETWORK")}}).isEmpty());
        }
        // 迁移区服 greyed for an automatic record points to 手动修正, which changes such a record's
        // region one record at a time; it no longer says the region cannot change (audit 2026-12-06, K3-1).
        {
            auto *moveHint = root->findChild<QObject *>(QStringLiteral("batchMoveRegionHint"));
            QVERIFY(moveHint);
            const QString hint = moveHint->property("text").toString();
            QVERIFY2(hint.contains(QString::fromUtf8("手动修正")), qPrintable(hint));
            QVERIFY2(!hint.contains(QString::fromUtf8("不能迁移")), qPrintable(hint));
        }
        // A source time with its clock names the same day; it showed a dash (review 2026-12-16 A).
        for (const QString &raw : {QStringLiteral("2024-09-24"), QStringLiteral("2024/9/24"), QStringLiteral("2024.9.24"),
                                   QStringLiteral("2024/9/24 18:00"), QStringLiteral("2024-09-24 18:44:29")}) {
            const QVariantMap source{{QStringLiteral("source_recorded_at"), raw}};
            const QVariant input = QVariantMap{{QStringLiteral("import_metadata"), source}};
            QVariant returned;
            QVERIFY(QMetaObject::invokeMethod(page, "dateLabel", Q_RETURN_ARG(QVariant, returned), Q_ARG(QVariant, input)));
            QCOMPARE(returned.toString(), QStringLiteral("原站\n2024-09-24"));
        }
        auto *more = findVisualItem(window->contentItem(), QStringLiteral("historyMoreFiltersButton"));
        QVERIFY(more);
        QCOMPARE(more->isVisible(), narrow);
        auto *mark = findVisualItem(window->contentItem(), QStringLiteral("historyMarkFilter"));
        auto *selectAll = findVisualItem(window->contentItem(), QStringLiteral("selectCurrentHistoryPage"));
        auto *count = findVisualItem(window->contentItem(), QStringLiteral("historyCheckedCount"));
        auto *previous = findVisualItem(window->contentItem(), QStringLiteral("historyPreviousPage"));
        QVERIFY(mark && selectAll && count && previous);
        QTRY_VERIFY(mark->isVisible() && selectAll->isVisible());
        auto *tableHeader = root->findChild<QQuickItem *>(QStringLiteral("historyTableHeader"));
        QVERIFY(tableHeader);
        QCOMPARE(selectAll->parentItem()->parentItem(), tableHeader);
        QVERIFY(selectAll->parentItem() != mark->parentItem());
        QCOMPARE(count->parentItem(), previous->parentItem()->parentItem());
        QVERIFY(count->mapToScene(QPointF(count->width(), 0)).x() <= previous->mapToScene(QPointF()).x());
        QVERIFY(!mrtest::findShownVisualItem(window->contentItem(), QStringLiteral("pendingReviewChip")));
        const QVariantMap run = app.runs()->runAt(0);
        auto *checkbox = findVisualItem(window->contentItem(), QStringLiteral("historyRunCheck_") + run.value(QStringLiteral("run_id")).toString());
        QVERIFY(checkbox);
        QCOMPARE(selectAll->mapToScene(QPointF()).x(), checkbox->mapToScene(QPointF()).x());
        // The batch delete at the end stays under way long enough to look at the page meanwhile.
        backend.setReplyDelay(300, QStringLiteral("BatchMutateRuns"));
        exerciseSelectionAndFilterConfirmation(window, app, page, checkbox, selectAll, mark, warnings);
        QVERIFY(!QTest::currentTestFailed());
    }

    // Review 2026-12-16 M18: in a narrow window the first tick showed the batch actions, which
    // wrapped the filter row; 150 ms later every page lost a row and the page was read again, so
    // the rows moved and the next tick could land on another record. The rows per page follow the
    // window alone, and the rows stay under the pointer.
    void tickingARowKeepsTheRowsWhereTheyAre()
    {
        mr::MockBackend backend;
        mr::AppController app(&backend, nullptr);
        mr::Formatters formatters; mr::JobCatalog jobs; mr::RoleCatalog roles; mr::RunFormValidator validator;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("App"), &app);
        engine.rootContext()->setContextProperty(QStringLiteral("Fmt"), &formatters);
        engine.rootContext()->setContextProperty(QStringLiteral("Jobs"), &jobs);
        engine.rootContext()->setContextProperty(QStringLiteral("Roles"), &roles);
        engine.rootContext()->setContextProperty(QStringLiteral("RunForm"), &validator);
        engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) { for (const auto &error : errors) warnings.append(error.toString()); });
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    visible: true; width: 720; height: 760; color: Theme.windowBackground
    HistoryPage { objectName: "historyUnderTest"; anchors.fill: parent; anchors.margins: 24 }
})", QUrl());
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *page = findVisualItem(window->contentItem(), QStringLiteral("historyUnderTest"));
        QVERIFY(page);
        QTRY_VERIFY(!app.runs()->isLoading() && app.runs()->rowCount() > 2);
        QTRY_COMPARE(app.runs()->pageSize(), page->property("rowsThatFit").toInt());
        QTRY_VERIFY(!app.runs()->isLoading());
        const int pageSize = app.runs()->pageSize();
        const QString secondId = app.runs()->runAt(1).value(QStringLiteral("run_id")).toString();
        auto *first = findVisualItem(window->contentItem(), QStringLiteral("historyRunCheck_")
                                     + app.runs()->runAt(0).value(QStringLiteral("run_id")).toString());
        auto *second = findVisualItem(window->contentItem(), QStringLiteral("historyRunCheck_") + secondId);
        QVERIFY(first && second);
        // Once laid out: the second row below the first.
        QTRY_VERIFY(second->mapToScene(QPointF()).y() - first->mapToScene(QPointF()).y()
                    >= page->property("rowHeight").toReal() - 1);
        const QPointF secondAt = second->mapToScene(QPointF());
        // Laid out but unseen, its buttons are not offered to a screen reader either (CR Q2).
        auto *batchBar = findVisualItem(window->contentItem(), QStringLiteral("historyBatchBar"));
        QVERIFY(batchBar);
        const auto offeredButtons = [batchBar] {
            QStringList offered;
            const QList<QQuickItem *> items = batchBar->findChildren<QQuickItem *>();
            for (QQuickItem *item : items)
                if (item->inherits("QQuickAbstractButton") && item->isVisible()
                    && !QQmlProperty(item, QStringLiteral("Accessible.ignored"), qmlContext(item)).read().toBool())
                    offered.append(item->property("text").toString());
            return offered;
        };
        QVERIFY2(offeredButtons().isEmpty(), qPrintable(offeredButtons().join(u',')));

        clickItem(window, first);
        QTRY_COMPARE(app.checkedHistoryRunCount(), 1);
        QTRY_VERIFY(batchBar->isVisible() && qFuzzyCompare(batchBar->opacity(), 1.0) && batchBar->isEnabled());
        QVERIFY(offeredButtons().contains(QString::fromUtf8("删除记录")) && offeredButtons().contains(QString::fromUtf8("迁移区服")));
        QTest::qWait(400); // Past the page size's debounce.
        QCOMPARE(app.runs()->pageSize(), pageSize);
        QVERIFY(!app.runs()->isLoading());
        QCOMPARE(app.runs()->runAt(1).value(QStringLiteral("run_id")).toString(), secondId);
        QCOMPARE(second->mapToScene(QPointF()), secondAt);
        clickItem(window, second);
        QTRY_COMPARE(app.checkedHistoryRunCount(), 2);

        // The window still decides: a taller one takes more rows, with the ticks kept.
        window->resize(720, 900);
        // cppcheck-suppress knownConditionTrueFalse ; the resize changes it in the event loop QTRY_VERIFY waits in
        QTRY_VERIFY(app.runs()->pageSize() > pageSize);
        QTRY_VERIFY(!app.runs()->isLoading());
        QCOMPARE(app.checkedHistoryRunCount(), 2);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
    }
};
} // namespace
MR_DESKTOP_TEST_SUITE(HistoryBatch) {
    mrtest::disableCollectorLaunch();
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR", "C:/Windows/Fonts");
    QGuiApplication app(argc, argv);
    mrtest::useScreenshotFontStack();
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    HistoryBatchTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "HistoryBatchTests.moc"
