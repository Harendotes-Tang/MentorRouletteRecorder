// 历史记录 (HistoryPage.qml) on source QML over an AppController on a scripted backend: pages sized
// to the window, the filter bar (search, dates, region, 已删除, a retained job) and the detail panel.
// The main-window tests once kept here are SettingsPage, SettingsSpeechTab, ReflectionDialogSave,
// OverviewCards, CalibrationDialogs, StatisticsPages, DisclosureText, MockRunCorrection and
// AchievementSettings.
#include "DesktopTestRunner.h"
#include "TestFonts.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "WorkflowSceneFixture.h"
#include "ShellWindowFixture.h"
#include "AppController.h"
#include "RunListModel.h"

#include <QDateTime>
#include <QDir>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

namespace {
class HistoryPageTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void historyPageSizesItsPagesToTheWindow();
    void historyPagerStaysInsideTheWindow_data();
    void historyPagerStaysInsideTheWindow();
    void historyLoadFailureIsNotShownAsNoMatches();
    void purgeConfirmationWaitsForDatabaseIdentity();
    void assignmentWaitsForProfilesAndKeepsTheSameDatabaseFilter();
    void historyKeepsAHalfTypedDateAndDoesNotQueryWithoutIt();
    void historyRefusesAnInvertedRangeAndCapsTheSearch();
    void historyMirrorsEveryFilterAndClearsStaleControls();
    void historyDeletedMenuUsesExclusiveFilter();
    void historyDatePresetsAndKeyboardKeepTheAppliedRange();
    void cancellingAFilterChangeRestoresAnExplicitFixedRange();
    void historyTourTemporarilyHidesDetailsWithoutClearingSelection();
    void historyRegionMenuUsesKnownRegionsAndRealCountStates();
    void historyRangeStaysAppliedWhenANarrowerFilterReturnsNoRows();
    void historyDetailDropsAnImageRefusalOfAnotherRun();
    void historyRetainsAnUnlistedJobDrillDownUntilExplicitlyCleared_data();
    void historyRetainsAnUnlistedJobDrillDownUntilExplicitlyCleared();
    void externalHistoryFilterCancelsPendingDebounce();
};
} // namespace

void HistoryPageTests::initTestCase()
{
    // charts/ is registered too: DashboardPage draws its trend with TrendChart, which lives
    // there. TrendChart only instantiates the QtGraphs variant when the GraphsAvailable
    // context property says so, and no scene here sets it, so the hand-drawn fallback is what
    // these tests render.
    QVERIFY(mrtest::registerShippingQml());
}

/// 历史记录每页行数随窗口高度：高窗口装得下多少行就取多少，矮窗口也不少于
/// 最小行数；页面自己去抖后写入模型，模型再向后端要那一页。
void HistoryPageTests::historyPageSizesItsPagesToTheWindow()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    QVERIFY(window);
    const auto *runs = fixture.controller.runs();
    const int minimum = fixture.history()->property("minimumRowsPerPage").toInt();
    QVERIFY(minimum >= 3);

    // 720 px: more than the minimum, and the page's own count is what the
    // model was told.
    QTRY_COMPARE_WITH_TIMEOUT(runs->pageSize(), fixture.history()->property("rowsThatFit").toInt(), 3000);
    const int atDefault = runs->pageSize();
    QVERIFY2(atDefault > minimum, qPrintable(QString::number(atDefault)));
    QCOMPARE(atDefault, fixture.history()->property("rowsThatFit").toInt());

    // Taller: more rows. Very short: the minimum, never zero or negative.
    window->setHeight(1400);
    QTRY_VERIFY_WITH_TIMEOUT(runs->property("pageSize").toInt() > atDefault, 3000);
    window->setHeight(300);
    QTRY_COMPARE_WITH_TIMEOUT(runs->pageSize(), minimum, 3000);
    window->setHeight(720);
    QTRY_COMPARE_WITH_TIMEOUT(runs->property("pageSize").toInt(), atDefault, 3000);
}

void HistoryPageTests::historyTourTemporarilyHidesDetailsWithoutClearingSelection()
{
    Shell shell;
    QVERIFY2(shell.create(), qPrintable(shell.errors));
    shell.controller->navigate(1);
    const auto run = selectedRun(QStringLiteral("tour-run"));
    shell.controller->selectRun(run);
    auto *panel = shell.item(QStringLiteral("runDetailPanel"));
    auto *backdrop = shell.item(QStringLiteral("historyDetailBackdrop"));
    QVERIFY(panel && backdrop);
    // MouseArea has its own enabled property in addition to QQuickItem::isEnabled().
    const auto acceptsClicks = [backdrop] { return backdrop->property("enabled").toBool(); };
    QTRY_VERIFY(panel->isVisible() && backdrop->isVisible() && acceptsClicks());
    QVERIFY(shell.openSettingsTab(QStringLiteral("about")));
    QVERIFY(shell.click(QStringLiteral("aboutPageTourButton")));
    QVERIFY(shell.click(QStringLiteral("tourPage_1")));
    QTRY_COMPARE(shell.controller->currentPage(), 1);
    QTRY_VERIFY(!panel->isVisible());
    QVERIFY(!backdrop->isVisible());
    QVERIFY(!acceptsClicks());
    QVERIFY(shell.controller->hasSelection());
    QVERIFY(shell.click(QStringLiteral("tourSkip")));
    QTRY_VERIFY(panel->isVisible() && backdrop->isVisible() && acceptsClicks());
    QCOMPARE(shell.controller->selectedRun().value(QStringLiteral("run_id")), run.value(QStringLiteral("run_id")));
}

void HistoryPageTests::cancellingAFilterChangeRestoresAnExplicitFixedRange()
{
    UiFixture fixture;
    fixture.backend.answers.insert(QStringLiteral("QueryRuns"), emptyRunsPage());
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    auto *range = fixture.history()->findChild<QQuickItem *>(QStringLiteral("historyDateRange"));
    QVERIFY(range);
    QVERIFY(QMetaObject::invokeMethod(range, "choose", Q_ARG(QVariant, QStringLiteral("today"))));
    QTRY_VERIFY(fixture.controller.historyFilter().contains(QStringLiteral("from_utc")));
    // Same dates, different intent. No endpoint changes to trigger another filter request.
    QVERIFY(QMetaObject::invokeMethod(range, "choose", Q_ARG(QVariant, QStringLiteral("custom"))));
    QTRY_VERIFY(!fixture.controller.runs()->isLoading());
    fixture.controller.setHistoryRunChecked(selectedRun(QStringLiteral("pinned")), true);
    QVERIFY(fixture.controller.isHistoryRunChecked(QStringLiteral("pinned")));
    QVERIFY(QMetaObject::invokeMethod(range, "choose", Q_ARG(QVariant, QStringLiteral("last7"))));
    QTRY_VERIFY(fixture.controller.historyFilterConfirmationPending());
    fixture.controller.confirmHistoryFilterChange(false);
    QCOMPARE(range->property("preset").toString(), QStringLiteral("custom"));
    QCOMPARE(range->property("startText").toString(), range->property("endText").toString());
    QVERIFY(fixture.controller.isHistoryRunChecked(QStringLiteral("pinned")));
}

void HistoryPageTests::assignmentWaitsForProfilesAndKeepsTheSameDatabaseFilter()
{
    Shell shell;
    shell.firstStart = true;
    shell.settings.setFirstRunCompleted(true);
    shell.reportDatabase();
    const QString stats = QStringLiteral("GetDashboardStats");
    const QString assign = QStringLiteral("batchAssignCharacterButton");
    const auto overview = [](const QString &name) {
        auto answer = dashboard(2000, 0);
        answer.insert("profiles", QJsonArray{QJsonObject{{"profile_id", 7}, {"region", "CN"},
                                                         {"display_name", name}}});
        // This ignored identity alone makes the character filter available.
        answer.insert("identities", QJsonArray{QJsonObject{{"identity_id", 2}, {"region", "CN"},
                                                           {"state", "IGNORED"}}});
        return answer;
    };
    const auto status = QStringLiteral("GetStatus");
    shell.backend.holdTypes << status;
    shell.backend.answers.insert(stats, overview(QStringLiteral("A")));
    shell.backend.answers.insert(QStringLiteral("QueryRuns"), emptyRunsPage());
    QVERIFY2(shell.create(), qPrintable(shell.errors));
    auto &app = *shell.controller;
    app.navigate(1);
    QTRY_VERIFY(app.characterFeaturesVisible(QStringLiteral("CN")));
    auto *filter = shell.item(QStringLiteral("historyCharacterFilter"));
    QVERIFY(filter && !filter->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(filter, "profilePicked", Q_ARG(int, 7)));
    QVERIFY(!app.historyFilter().contains("profile_id"));
    auto *heldStatus = shell.backend.held(status);
    QVERIFY(heldStatus);
    shell.backend.holdTypes.removeAll(status);
    heldStatus->succeed(shell.backend.answers.value(status));
    QTRY_VERIFY(app.historyMigrationReady() && filter->isEnabled());
    app.setHistoryFilter({{"region", "CN"}, {"profile_id", 7}});
    QTRY_VERIFY(!app.runs()->isLoading());
    // A different directory can arrive before the connection is identified.
    // The original filter must survive edits to other conditions in this gap.
    shell.backend.holdTypes << status;
    shell.backend.setConnected(false);
    auto other = overview(QStringLiteral("temporary"));
    other.insert("identities", QJsonArray{});
    shell.backend.answers[stats] = other;
    shell.backend.setConnected(true);
    QTRY_COMPARE(app.characterProfile(7).value("display_name").toString(), QStringLiteral("temporary"));
    QVERIFY(!app.historyMigrationReady() && !app.characterFeaturesVisible(QStringLiteral("CN")));
    QVERIFY(filter->isVisible() && !filter->isEnabled());
    auto *page = filter->parentItem();
    while (page && !page->property("characterFilter").isValid())
        page = page->parentItem();
    QVERIFY(page && QMetaObject::invokeMethod(page, "applyFilter"));
    QCOMPARE(app.historyFilter().value("profile_id").toInt(), 7);
    shell.backend.setConnected(false);
    shell.backend.holdTypes.removeAll(status);
    shell.backend.answers[stats] = overview(QStringLiteral("A"));
    shell.backend.setConnected(true);
    QTRY_VERIFY(app.historyMigrationReady() && filter->isEnabled() && !app.runs()->isLoading());
    auto record = selectedRun(QStringLiteral("move"));
    record.insert("source", QStringLiteral("MANUAL"));
    record.insert("region", QStringLiteral("CN"));
    app.setHistoryRunChecked(record, true);
    QVERIFY(shell.click(assign));
    auto *dialog = shell.named(QStringLiteral("historyAssignCharacterDialog"));
    QVERIFY(dialog);
    QTRY_VERIFY(dialog->property("opened").toBool());
    auto *picker = shell.item(QStringLiteral("historyAssignCharacterTarget"));
    auto *confirm = shell.item(QStringLiteral("historyAssignCharacterConfirm"));
    QVERIFY(picker && confirm);
    QVERIFY(QMetaObject::invokeMethod(picker, "profilePicked", Q_ARG(int, 7)));
    QTRY_VERIFY(confirm->isEnabled());
    shell.backend.holdTypes << stats;
    shell.backend.setConnected(false);
    shell.backend.setConnected(true);
    QTRY_VERIFY(app.historyMigrationReady() && !app.runs()->isLoading());
    QVERIFY(app.characterProfilesStale());
    QVERIFY(!picker->isEnabled() && !confirm->isEnabled());
    QCOMPARE(dialog->property("target").toInt(), 0);
    QCOMPARE(app.historyFilter().value("profile_id").toInt(), 7);
    shell.backend.holdTypes.removeAll(stats);
    app.refreshDashboard();
    QTRY_VERIFY(!app.characterProfilesStale());
    QTRY_VERIFY(picker->isEnabled());
    QVERIFY(!confirm->isEnabled());
    QCOMPARE(app.historyFilter().value("profile_id").toInt(), 7);
    QVERIFY(!app.historyFilterConfirmationPending());

    // Database B reuses A's profile number. Its status and runs arrive first.
    shell.backend.holdTypes << stats;
    shell.backend.setConnected(false);
    shell.backend.answers[QStringLiteral("GetStatus")].insert("database_path",
        shell.directory.filePath(QStringLiteral("b.db")));
    shell.backend.setConnected(true);
    QTRY_VERIFY(app.historyMigrationReady() && !app.runs()->isLoading());
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QVERIFY(!app.historyFilter().contains("profile_id"));
    app.setHistoryRunChecked(record, true);
    QCOMPARE(app.checkedHistoryRunCount(), 1);
    auto *button = shell.item(assign);
    QVERIFY(button && (!button->isVisible() || !button->isEnabled()));
    auto *migration = shell.item(QStringLiteral("batchMoveRegionButton"));
    QVERIFY(migration && !migration->isEnabled());
    QCOMPARE(app.historyMigrationSource(), QStringLiteral("CN"));
    app.previewHistoryRegionMigration(QStringLiteral("GLOBAL"), 7);
    QVERIFY(shell.backend.callsOf(QStringLiteral("PreviewRunRegionMigration")).isEmpty());
    app.assignCheckedHistoryRunsToProfile(7, QStringLiteral("stale"));
    QVERIFY(shell.backend.callsOf(QStringLiteral("BatchMutateRuns")).isEmpty());
    shell.backend.answers[stats] = overview(QStringLiteral("B"));
    shell.backend.holdTypes.removeAll(stats);
    app.refreshDashboard();
    QTRY_VERIFY(button->isVisible() && button->isEnabled());
    QTRY_VERIFY(migration->isEnabled());
    QCOMPARE(app.characterProfile(7).value("display_name").toString(), QStringLiteral("B"));
}

void HistoryPageTests::purgeConfirmationWaitsForDatabaseIdentity()
{
    Shell shell;
    shell.firstStart = true;
    shell.settings.setFirstRunCompleted(true);
    shell.reportDatabase();
    shell.backend.answers.insert(QStringLiteral("QueryRuns"), emptyRunsPage());
    QVERIFY2(shell.create(), qPrintable(shell.errors));
    shell.controller->navigate(1);
    QTRY_VERIFY(shell.controller->historyMigrationReady() && !shell.controller->runs()->isLoading());
    auto deleted = selectedRun(QStringLiteral("archived"));
    deleted.insert(QStringLiteral("soft_deleted"), true);
    shell.controller->setHistoryRunChecked(deleted, true);
    QCOMPARE(shell.controller->checkedHistoryRunCount(), 1);
    QVERIFY(shell.click(QStringLiteral("batchPurgeButton")));
    auto *dialog = shell.named(QStringLiteral("historyBatchConfirmation"));
    QVERIFY(dialog);
    QTRY_VERIFY(dialog->property("opened").toBool());
    auto *confirm = shell.item(QStringLiteral("historyConfirmBatch"));
    QVERIFY(confirm && confirm->isEnabled());
    const QString status = QStringLiteral("GetStatus");
    shell.backend.holdTypes << status;
    shell.backend.setConnected(false);
    QVERIFY(!confirm->isEnabled());
    // An earlier status poll can still have a queued reply. Only the new
    // connection's replies can establish which database owns this selection.
    const auto before = shell.backend.callsOf(status).size();
    shell.backend.setConnected(true);
    QVERIFY(!confirm->isEnabled());
    shell.backend.holdTypes.removeAll(status);
    const auto reconnect = shell.backend.callsOf(status).sliced(before);
    QVERIFY(!reconnect.isEmpty());
    for (const auto &call : reconnect) {
        QVERIFY(call.reply);
        call.reply->succeed(shell.backend.answers.value(status));
    }
    QTRY_VERIFY(confirm->isEnabled());
    shell.controller->recovery()->setDatabasePath(shell.directory.filePath(QStringLiteral("other.db")));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QCOMPARE(shell.controller->checkedHistoryRunCount(), 0);
    QVERIFY(shell.backend.callsOf(QStringLiteral("BatchMutateRuns")).isEmpty());
}

void HistoryPageTests::historyPagerStaysInsideTheWindow_data()
{
    QTest::addColumn<QString>("style");
    QTest::newRow("classic") << QStringLiteral("classic");
    QTest::newRow("eorzea") << QStringLiteral("eorzea");
}

/// 翻页行在任何窗口高度下都完整留在页面里（含「记录区服」一行，审查 K3-1），
/// 页面底部被「无法自动记录」提示占用的部分也不放翻页按钮。
void HistoryPageTests::historyPagerStaysInsideTheWindow()
{
    QFETCH(QString, style);
    UiFixture fixture;
    // Every page is full, so the pager sits right under the last row.
    fixture.backend.answerFor = [](const QString &type, const QJsonObject &payload) -> QJsonObject {
        if (type != QLatin1String("QueryRuns"))
            return {};
        const int page = payload.value(QStringLiteral("page")).toInt(1);
        const int size = payload.value(QStringLiteral("page_size")).toInt(10);
        QJsonArray items;
        for (int index = 0; index < size; ++index) {
            items.append(QJsonObject{{QStringLiteral("run_id"), QStringLiteral("pager-%1-%2").arg(page).arg(index)},
                                     {QStringLiteral("revision"), 1},
                                     {QStringLiteral("duty_name"), QStringLiteral("fixture duty")},
                                     {QStringLiteral("result"), QStringLiteral("COMPLETED")}});
        }
        return {{QStringLiteral("items"), items},
                {QStringLiteral("page_info"), QJsonObject{{QStringLiteral("page"), page},
                                                          {QStringLiteral("page_size"), size},
                                                          {QStringLiteral("total"), 5000}}}};
    };
    fixture.engine.rootContext()->setContextProperty(QStringLiteral("ForceUiStyle"), style);
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    auto *page = qobject_cast<QQuickItem *>(fixture.history());
    QVERIFY(window && page);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    auto *jump = mrtest::findVisualItem(window->contentItem(), QStringLiteral("historyPageJump"));
    QVERIFY(jump);
    auto *pager = jump->parentItem();
    auto *scroll = mrtest::findVisualItem(page, QStringLiteral("historyScroll"));
    QVERIFY(pager && scroll);
    const auto *runs = fixture.controller.runs();
    for (const int reserved : {0, 64}) {
        page->setProperty("reservedBottom", reserved);
        for (const int height : {560, 640, 700, 720, 777, 860, 1000, 1180, 1400}) {
            window->setHeight(height);
            QTRY_COMPARE_WITH_TIMEOUT(runs->pageSize(), page->property("rowsThatFit").toInt(), 3000);
            QTRY_VERIFY_WITH_TIMEOUT(!runs->isLoading() && runs->rowCount() == runs->pageSize(), 3000);
            window->contentItem()->polish();
            QTest::qWait(30);
            // A minimum-size page may scroll. Even then, the recording
            // notice must not cover the pager at the end of the scroll.
            if (runs->pageSize() == page->property("minimumRowsPerPage").toInt())
                scroll->setProperty("contentY", qMax(0.0, scroll->property("contentHeight").toReal() - scroll->height()));
            const qreal bottom = pager->mapToItem(page, QPointF(0, pager->height())).y();
            QVERIFY2(bottom <= page->height() - reserved + 0.5,
                     qPrintable(QStringLiteral("%1 px window, %2 reserved: pager ends at %3 of %4")
                                    .arg(height).arg(reserved).arg(bottom).arg(page->height())));
            scroll->setProperty("contentY", 0);
        }
    }
    auto *action = mrtest::findShownVisualItem(window->contentItem(), QStringLiteral("historyOpen_pager-1-0"));
    QVERIFY(action);
    action->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(action->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Enter);
    QTRY_VERIFY(window->activeFocusItem() && window->activeFocusItem()->objectName() == QStringLiteral("detailTab_info"));
    QCOMPARE(fixture.controller.selectedRun().value(QStringLiteral("run_id")).toString(), QStringLiteral("pager-1-0"));
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!fixture.controller.hasSelection());
    QTRY_VERIFY(action->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_VERIFY(fixture.controller.hasSelection());
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, QPoint(40, 40));
    QTRY_VERIFY(!fixture.controller.hasSelection());
    QTRY_VERIFY(action->hasActiveFocus());
}

// 审查 OD-3 / OK-4：查询失败时清空的列表不是「没有符合筛选条件的记录」，页头也
// 不能报「0 条匹配」。
void HistoryPageTests::historyLoadFailureIsNotShownAsNoMatches()
{
    UiFixture fixture;
    fixture.backend.failures.insert(QStringLiteral("QueryRuns"), QStringLiteral("ERR_BAD_REQUEST"));
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    fixture.controller.runs()->reload();
    QTRY_VERIFY(!fixture.controller.runs()->loadError().isEmpty());
    auto *empty = fixture.history()->findChild<QObject *>(QStringLiteral("historyEmptyText"));
    auto *header = fixture.history()->findChild<QObject *>(QStringLiteral("historyHeader"));
    QVERIFY(empty);
    QVERIFY(header);
    QVERIFY(empty->property("visible").toBool());
    const QString text = empty->property("text").toString();
    QVERIFY2(!text.contains(QString::fromUtf8("没有符合筛选条件")), qPrintable(text));
    QVERIFY(text.contains(QString::fromUtf8("读取失败")));
    QVERIFY(text.contains(QStringLiteral("fixture refusal")));
    const QString subtitle = header->property("subtitle").toString();
    QVERIFY2(!subtitle.contains(QString::fromUtf8("0 条匹配")), qPrintable(subtitle));

    // The next answer is a result again, even an empty one.
    fixture.backend.failures.remove(QStringLiteral("QueryRuns"));
    fixture.controller.runs()->reload();
    QTRY_VERIFY(fixture.controller.runs()->loadError().isEmpty());
    QCOMPARE(empty->property("text").toString(), QString::fromUtf8("没有符合筛选条件的记录。"));
    QVERIFY(header->property("subtitle").toString().contains(QString::fromUtf8("0 条匹配")));
}

// 审查 OK-5：去抖之后，半截或非法的日期不能被抹掉，也不能不带它就去查询；搜索
// 框末尾的空格不能在输入时被删掉（docs/ui-design.md §4.2）。
void HistoryPageTests::historyKeepsAHalfTypedDateAndDoesNotQueryWithoutIt()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    const auto *runs = fixture.controller.runs();
    QTRY_COMPARE_WITH_TIMEOUT(runs->pageSize(), fixture.history()->property("rowsThatFit").toInt(), 3000);
    QTest::qWait(400);
    auto *from = fixture.history()->findChild<QObject *>(QStringLiteral("fromDateField"));
    auto *search = fixture.history()->findChild<QObject *>(QStringLiteral("historySearchField"));
    auto *range = fixture.history()->findChild<QObject *>(QStringLiteral("historyDateRange"));
    QVERIFY(from);
    QVERIFY(search);
    QVERIFY(range);
    const int queries = fixture.backend.counts.value(QStringLiteral("QueryRuns"));

    from->setProperty("text", QStringLiteral("2026-09-1"));
    QTest::qWait(450);
    QCOMPARE(from->property("text").toString(), QStringLiteral("2026-09-1"));
    QVERIFY(range->property("invalid").toBool());
    QCOMPARE(range->property("text").toString(),
             QCoreApplication::translate("HistoryDateFilter", "日期有误"));
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("QueryRuns")), queries);
    QVERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("from_utc")));

    from->setProperty("text", QStringLiteral("2026-09-10"));
    QTRY_VERIFY(fixture.controller.historyFilter().contains(QStringLiteral("from_utc")));
    QCOMPARE(from->property("text").toString(), QStringLiteral("2026-09-10"));
    QVERIFY(!range->property("invalid").toBool());

    search->setProperty("text", QStringLiteral("fixture "));
    QTRY_COMPARE(fixture.controller.historyFilter().value(QStringLiteral("text")).toString(),
                 QStringLiteral("fixture"));
    QCOMPARE(search->property("text").toString(), QStringLiteral("fixture "));
}

// 审查 OK-4 / OI-1：开始晚于结束、或超过 200 字的搜索，采集服务都会拒绝；页面在
// 本地拦下，不发出注定失败的查询。
void HistoryPageTests::historyRefusesAnInvertedRangeAndCapsTheSearch()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    const auto *runs = fixture.controller.runs();
    QTRY_COMPARE_WITH_TIMEOUT(runs->pageSize(), fixture.history()->property("rowsThatFit").toInt(), 3000);
    QTest::qWait(400);
    auto *from = fixture.history()->findChild<QObject *>(QStringLiteral("fromDateField"));
    auto *to = fixture.history()->findChild<QObject *>(QStringLiteral("toDateField"));
    auto *search = fixture.history()->findChild<QObject *>(QStringLiteral("historySearchField"));
    QVERIFY(from);
    QVERIFY(to);
    QVERIFY(search);
    QCOMPARE(search->property("maximumLength").toInt(), 200);
    const int queries = fixture.backend.counts.value(QStringLiteral("QueryRuns"));

    from->setProperty("text", QStringLiteral("2026-09-10"));
    to->setProperty("text", QStringLiteral("2026-09-01"));
    QTest::qWait(450);
    // The hint below the filter bar takes a row's room, so the page may ask for
    // one row fewer (review K3-1) - with the filter it already had, never with
    // the inverted range.
    QVERIFY(fixture.backend.counts.value(QStringLiteral("QueryRuns")) <= queries + 1);
    QVERIFY(!fixture.backend.lastPayloads.value(QStringLiteral("QueryRuns"))
                 .value(QStringLiteral("filter")).toObject().contains(QStringLiteral("to_utc")));
    QVERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("to_utc")));
    auto *hint = fixture.history()->findChild<QObject *>(QStringLiteral("historyRangeHint"));
    QVERIFY(hint);
    QVERIFY(hint->property("visible").toBool());
    QCOMPARE(from->property("text").toString(), QStringLiteral("2026-09-10"));
    QCOMPARE(to->property("text").toString(), QStringLiteral("2026-09-01"));

    to->setProperty("text", QStringLiteral("2026-09-30"));
    QTRY_VERIFY(fixture.controller.historyFilter().contains(QStringLiteral("to_utc")));
    QVERIFY(fixture.controller.historyFilter().contains(QStringLiteral("from_utc")));
    QVERIFY(!hint->property("visible").toBool());
}

void HistoryPageTests::historyDeletedMenuUsesExclusiveFilter()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    QVERIFY(window);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window));
    auto *mark = fixture.root->findChild<QQuickItem *>(QStringLiteral("historyMarkFilter"));
    QVERIFY(mark);
    mark->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    QObject *popup = mark->property("menu").value<QObject *>();
    QVERIFY(popup);
    QTRY_VERIFY(popup->property("opened").toBool());
    const auto option = [window](const char *name) {
        return mrtest::findShownVisualItem(window->contentItem(), QString::fromLatin1(name));
    };
    auto *deleted = option("historyDeletedFilter");
    auto *corrected = option("historyCorrectedFilter");
    QVERIFY(deleted && corrected);
    QCOMPARE(deleted->property("text").toString(), QString::fromUtf8("已删除"));
    deleted->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(fixture.controller.historyFilter().value(QStringLiteral("deleted_only")).toBool());
    QVERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("include_deleted")));
    QVERIFY(deleted->hasActiveFocus());
    corrected->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(fixture.controller.historyFilter().value(QStringLiteral("corrected_only")).toBool());
    QVERIFY(fixture.controller.historyFilter().value(QStringLiteral("deleted_only")).toBool());
    QVERIFY(corrected->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!popup->property("visible").toBool());
    QTRY_VERIFY(mark->hasActiveFocus());
    fixture.controller.setHistoryFilter({{QStringLiteral("deleted_only"), true}, {QStringLiteral("text"), QStringLiteral("fixture")}});
    QVERIFY(QMetaObject::invokeMethod(fixture.history(), "applyFilter"));
    QCOMPARE(fixture.controller.historyFilter().value(QStringLiteral("text")).toString(), QStringLiteral("fixture"));
    QVERIFY(QMetaObject::invokeMethod(popup, "open"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QVERIFY(deleted->isVisible() && deleted->property("checked").toBool());
    QVERIFY(!corrected->property("checked").toBool());
    const QString evidence = qEnvironmentVariable("MR_HISTORY_REVIEW_EVIDENCE_DIR");
    if (!evidence.isEmpty()) {
        QVERIFY(QDir().mkpath(evidence));
        QTest::qWait(100);
        QVERIFY(window->grabWindow().save(QDir(evidence).filePath(QStringLiteral("history-deleted-filter.png"))));
    }
    QVERIFY(QMetaObject::invokeMethod(fixture.history(), "resetFilter"));
    QVERIFY(!deleted->property("checked").toBool());
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, QPoint(2, 2));
    QTRY_VERIFY(!popup->property("visible").toBool());
    QVERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("deleted_only")));
}

namespace {

void verifyCustomHistoryDateInput(UiFixture &fixture, QQuickItem *range, QQuickItem *from, QQuickItem *to)
{
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    auto *menu = range->property("menu").value<QObject *>();
    const auto applied = fixture.controller.historyFilter();
    // Escape dismisses the menu without changing the active preset or blocking the trigger.
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(menu->property("visible").toBool());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!menu->property("visible").toBool());
    QTRY_VERIFY(range->hasActiveFocus());
    QCOMPARE(fixture.controller.historyFilter(), applied);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(menu->property("visible").toBool());
    auto *custom = mrtest::findVisualItem(window->contentItem(), QStringLiteral("historyDatePreset_custom"));
    QVERIFY(custom);
    custom->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(from->hasActiveFocus());
    from->setProperty("text", QStringLiteral("2026-09-"));
    QTest::qWait(400);
    QCOMPARE(fixture.controller.historyFilter(), applied);
    from->setProperty("text", QStringLiteral("2026-09-28"));
    to->setProperty("text", QStringLiteral("2026-10-03"));
    QTRY_COMPARE(fixture.controller.historyFilter().value(QStringLiteral("from_utc")).toString(),
                 QDateTime(QDate(2026, 9, 28), QTime(0, 0)).toUTC().toString(Qt::ISODateWithMs));
    QCOMPARE(fixture.controller.historyFilter().value(QStringLiteral("to_utc")).toString(),
             QDateTime(QDate(2026, 10, 3), QTime(23, 59, 59, 999)).toUTC().toString(Qt::ISODateWithMs));
    QVERIFY(from->property("valid").toBool());
    QVERIFY(to->property("valid").toBool());
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("QueryRunCalendarDays")), 0);
    const QString evidence = qEnvironmentVariable("MR_HISTORY_FILTER_SCREENSHOT_DIR");
    if (!evidence.isEmpty()) {
        QVERIFY(QDir().mkpath(evidence));
        QTest::qWait(100);
        QVERIFY(window->grabWindow().save(QDir(evidence).filePath(QStringLiteral("history-custom-date.png"))));
    }
}

void verifyHistoryCalendarDismissal(UiFixture &fixture, QQuickItem *range, QQuickItem *from)
{
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    auto *menu = range->property("menu").value<QObject *>();
    // The custom DateField owns a nested popup: Escape closes that layer first,
    // and leaving the outer menu/page must not leave its calendar over the table.
    QVERIFY(QMetaObject::invokeMethod(from, "openCalendar"));
    auto *calendar = from->findChild<QObject *>(QStringLiteral("calendarPopup"));
    QVERIFY(calendar);
    QTRY_VERIFY(calendar->property("visible").toBool());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!calendar->property("visible").toBool());
    QVERIFY(menu->property("visible").toBool());
    QVERIFY(QMetaObject::invokeMethod(from, "openCalendar"));
    QTRY_VERIFY(calendar->property("visible").toBool());
    QVERIFY(QMetaObject::invokeMethod(menu, "close"));
    QTRY_VERIFY(!menu->property("visible").toBool());
    QTRY_VERIFY(!calendar->property("visible").toBool());
    range->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(menu->property("visible").toBool());
    QVERIFY(QMetaObject::invokeMethod(from, "openCalendar"));
    QTRY_VERIFY(calendar->property("visible").toBool());
    fixture.history()->setProperty("visible", false);
    QTRY_VERIFY(!menu->property("visible").toBool());
    QTRY_VERIFY(!calendar->property("visible").toBool());
    fixture.history()->setProperty("visible", true);
    QVERIFY(QMetaObject::invokeMethod(fixture.history(), "resetFilter"));
    QCOMPARE(range->property("preset").toString(), QStringLiteral("all"));
    QVERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("from_utc")));
}

void verifyHistoryRegionErrorAndHelp(UiFixture &fixture, QQuickItem *region, QObject *facets)
{
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    auto *menu = region->property("menu").value<QObject *>();
    QVariant shown;
    fixture.backend.failures.insert(QStringLiteral("QueryRuns"), QStringLiteral("ERR_INTERNAL"));
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(menu->property("visible").toBool());
    QTRY_VERIFY(!facets->property("error").toString().isEmpty());
    QVERIFY(QMetaObject::invokeMethod(region, "countText", Q_RETURN_ARG(QVariant, shown),
                                      Q_ARG(QVariant, QStringLiteral("TC"))));
    QCOMPARE(shown.toString(), QString::fromUtf8("—"));
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!menu->property("visible").toBool());
    QTRY_VERIFY(region->hasActiveFocus());

    fixture.backend.failures.remove(QStringLiteral("QueryRuns"));
    QSignalSpy helpRequested(fixture.history(), SIGNAL(helpAdaptationRequested()));
    QVERIFY(helpRequested.isValid());
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(menu->property("visible").toBool());
    auto *help = mrtest::findVisualItem(window->contentItem(), QStringLiteral("historyRegionHelp"));
    QVERIFY(help);
    help->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_COMPARE(helpRequested.count(), 1);
    QTRY_VERIFY(!menu->property("visible").toBool());
    QTRY_VERIFY(region->hasActiveFocus());
    QCOMPARE(helpRequested.count(), 1);
}

} // namespace

void HistoryPageTests::historyDatePresetsAndKeyboardKeepTheAppliedRange()
{
    UiFixture fixture;
    fixture.backend.answers.insert(QStringLiteral("QueryRuns"), emptyRunsPage());
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    QVERIFY(QTest::qWaitForWindowExposed(window));
    auto *range = fixture.history()->findChild<QQuickItem *>(QStringLiteral("historyDateRange"));
    auto *from = fixture.history()->findChild<QQuickItem *>(QStringLiteral("fromDateField"));
    auto *to = fixture.history()->findChild<QQuickItem *>(QStringLiteral("toDateField"));
    QVERIFY(range);
    QVERIFY(from);
    QVERIFY(to);
    auto *menu = range->property("menu").value<QObject *>();
    QVERIFY(menu);
    QCOMPARE(range->property("preset").toString(), QStringLiteral("all"));
    QVERIFY(from->property("text").toString().isEmpty());
    QVERIFY(to->property("text").toString().isEmpty());
    QVERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("from_utc")));
    QCOMPARE(fixture.controller.historyFilter().value(QStringLiteral("date_field")).toString(),
             QStringLiteral("matched_at_utc"));

    // Traverse the real closed-toolbar focus chain in both directions; activation
    // tests below must not substitute forced focus for Tab reachability.
    auto *search = fixture.history()->findChild<QQuickItem *>(QStringLiteral("historySearchField"));
    auto *region = fixture.history()->findChild<QQuickItem *>(QStringLiteral("historyRegionFilter"));
    QVERIFY(search);
    QVERIFY(region);
    auto *regionMenu = region->property("menu").value<QObject *>();
    QVERIFY(regionMenu);
    search->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY(range->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Tab, Qt::ShiftModifier);
    QTRY_VERIFY(search->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY(range->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY(region->hasActiveFocus());
    QVERIFY(!menu->property("visible").toBool());
    QVERIFY(!regionMenu->property("visible").toBool());
    QTest::keyClick(window, Qt::Key_Tab, Qt::ShiftModifier);
    QTRY_VERIFY(range->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(menu->property("visible").toBool());
    auto *last7 = mrtest::findVisualItem(window->contentItem(), QStringLiteral("historyDatePreset_last7"));
    QVERIFY(last7);
    last7->forceActiveFocus(Qt::TabFocusReason);
    const QDate before = QDate::currentDate();
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(!menu->property("visible").toBool());
    QTRY_VERIFY(range->hasActiveFocus());
    // The day the preset was chosen on, read on both sides of it: a run may cross midnight (review R5 L8).
    const QDate after = QDate::currentDate();
    const QDate today = to->property("text").toString() == after.toString(Qt::ISODate) ? after : before;
    QTRY_COMPARE(from->property("text").toString(), today.addDays(-6).toString(Qt::ISODate));
    QCOMPARE(to->property("text").toString(), today.toString(Qt::ISODate));
    QTRY_COMPARE(fixture.controller.historyFilter().value(QStringLiteral("from_utc")).toString(),
                 QDateTime(today.addDays(-6), QTime(0, 0)).toUTC().toString(Qt::ISODateWithMs));
    QCOMPARE(fixture.controller.historyFilter().value(QStringLiteral("to_utc")).toString(),
             QDateTime(today, QTime(23, 59, 59, 999)).toUTC().toString(Qt::ISODateWithMs));
    QVERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("history_from_day")));
    QVERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("history_to_day")));

    verifyCustomHistoryDateInput(fixture, range, from, to);
    if (QTest::currentTestFailed())
        return;
    verifyHistoryCalendarDismissal(fixture, range, from);
}

void HistoryPageTests::historyRegionMenuUsesKnownRegionsAndRealCountStates()
{
    UiFixture fixture;
    fixture.backend.answers.insert(QStringLiteral("QueryRuns"), emptyRunsPage());
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QTest::qWait(400);
    auto *region = fixture.history()->findChild<QQuickItem *>(QStringLiteral("historyRegionFilter"));
    QVERIFY(region);
    auto *menu = region->property("menu").value<QObject *>();
    QVERIFY(menu);
    auto *facets = fixture.controller.property("historyFilterFacets").value<QObject *>();
    QVERIFY(facets);
    QVERIFY(!facets->property("active").toBool());
    fixture.backend.holdTypes.append(QStringLiteral("QueryRuns"));
    region->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(menu->property("visible").toBool());
    QTRY_VERIFY(facets->property("loading").toBool());
    QVariant shown;
    QVERIFY(QMetaObject::invokeMethod(region, "countText", Q_RETURN_ARG(QVariant, shown),
                                      Q_ARG(QVariant, QStringLiteral("TC"))));
    QCOMPARE(shown.toString(), QString::fromUtf8("…"));
    for (const QString &key : {QStringLiteral("all"), QStringLiteral("CN"),
                              QStringLiteral("TC"), QStringLiteral("GLOBAL")})
        QVERIFY(mrtest::findVisualItem(window->contentItem(), QStringLiteral("historyRegionChoice_") + key));
    QVERIFY(!mrtest::findVisualItem(window->contentItem(), QStringLiteral("historyRegionChoice_UNKNOWN")));
    QTRY_VERIFY(!fixture.backend.pending.isEmpty());
    fixture.backend.holdTypes.removeAll(QStringLiteral("QueryRuns"));
    while (fixture.backend.release(QStringLiteral("QueryRuns"), fixture.backend.answers.value(QStringLiteral("QueryRuns")))) { }
    QTRY_VERIFY(!facets->property("loading").toBool());
    QVERIFY(facets->property("error").toString().isEmpty());
    QVERIFY(QMetaObject::invokeMethod(region, "countText", Q_RETURN_ARG(QVariant, shown),
                                      Q_ARG(QVariant, QStringLiteral("TC"))));
    QCOMPARE(shown.toString(), QStringLiteral("0"));
    const QString evidence = qEnvironmentVariable("MR_HISTORY_FILTER_SCREENSHOT_DIR");
    if (!evidence.isEmpty()) {
        QVERIFY(QDir().mkpath(evidence));
        QTest::qWait(100);
        QVERIFY(window->grabWindow().save(QDir(evidence).filePath(QStringLiteral("history-regions.png"))));
    }
    auto *tc = mrtest::findVisualItem(window->contentItem(), QStringLiteral("historyRegionChoice_TC"));
    tc->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(!menu->property("visible").toBool());
    QTRY_COMPARE(fixture.controller.historyFilter().value(QStringLiteral("region")).toString(), QStringLiteral("TC"));
    QTRY_VERIFY(region->hasActiveFocus());
    QVERIFY(!facets->property("active").toBool());

    // A statistics page under 未知区服 opens the list by that region (K3-2): the menu owns up
    // to the filter while it lasts and drops the row once another region is picked.
    fixture.controller.setHistoryFilter({{QStringLiteral("region"), QStringLiteral("UNKNOWN")}});
    QTRY_COMPARE(region->property("selection").toString(), QStringLiteral("UNKNOWN"));
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(menu->property("visible").toBool());
    auto *unknown = mrtest::findVisualItem(window->contentItem(), QStringLiteral("historyRegionChoice_UNKNOWN"));
    QVERIFY(unknown);
    QVERIFY(unknown->property("checked").toBool());
    auto *cn = mrtest::findVisualItem(window->contentItem(), QStringLiteral("historyRegionChoice_CN"));
    cn->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(!menu->property("visible").toBool());
    QTRY_COMPARE(fixture.controller.historyFilter().value(QStringLiteral("region")).toString(), QStringLiteral("CN"));
    QTRY_VERIFY(!mrtest::findVisualItem(window->contentItem(), QStringLiteral("historyRegionChoice_UNKNOWN")));
    QTRY_VERIFY(region->hasActiveFocus());

    verifyHistoryRegionErrorAndHelp(fixture, region, facets);
}

// A complete range remains applied when another criterion yields no records;
// calendar availability is not a validity constraint on matched-time filtering.
void HistoryPageTests::historyRangeStaysAppliedWhenANarrowerFilterReturnsNoRows()
{
    UiFixture fixture;
    fixture.backend.answers.insert(QStringLiteral("QueryRuns"), emptyRunsPage());
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    QVERIFY(QTest::qWaitForWindowExposed(window));
    auto *range = fixture.history()->findChild<QQuickItem *>(QStringLiteral("historyDateRange"));
    auto *job = fixture.history()->findChild<QObject *>(QStringLiteral("historyJobFilter"));
    QVERIFY(range);
    QVERIFY(job);
    range->setProperty("startText", QStringLiteral("2026-09-07"));
    range->setProperty("endText", QStringLiteral("2026-09-17"));
    QTRY_VERIFY(fixture.controller.historyFilter().contains(QStringLiteral("to_utc")));
    const auto previous = fixture.controller.historyFilter();
    job->setProperty("currentIndex", 1);
    QVERIFY(QMetaObject::invokeMethod(job, "activated", Q_ARG(int, 1)));
    QTRY_VERIFY(fixture.controller.historyFilter().contains(QStringLiteral("job_id")));
    QCOMPARE(fixture.controller.historyFilter().value(QStringLiteral("from_utc")), previous.value(QStringLiteral("from_utc")));
    QCOMPARE(fixture.controller.historyFilter().value(QStringLiteral("to_utc")), previous.value(QStringLiteral("to_utc")));
    QCOMPARE(range->property("startText").toString(), QStringLiteral("2026-09-07"));
    QCOMPARE(range->property("endText").toString(), QStringLiteral("2026-09-17"));
    QCOMPARE(fixture.controller.runs()->total(), 0);
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("QueryRunCalendarDays")), 0);
}

/// 审查 L1-9：详情浮层换到另一条记录时，上一条记录「添加图片」被拒的原因不再
/// 显示在新记录下面；同一条记录刷新时原因仍在。
void HistoryPageTests::historyDetailDropsAnImageRefusalOfAnotherRun()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    QVERIFY(QTest::qWaitForWindowExposed(window));
    auto *panel = mrtest::findVisualItem(window->contentItem(), QStringLiteral("runDetailPanel"));
    QVERIFY(panel);

    fixture.controller.openHistoryForRun(run(QStringLiteral("run-a")));
    QTRY_COMPARE(panel->property("runData").toMap().value(QStringLiteral("run_id")).toString(),
                 QStringLiteral("run-a"));
    const QString refusal = QStringLiteral("图片超过大小上限");
    panel->setProperty("noteImageError", refusal);

    // The same run, read again: its own refusal stays.
    auto refreshed = run(QStringLiteral("run-a"));
    refreshed.insert(QStringLiteral("revision"), 2);
    fixture.controller.openHistoryForRun(refreshed);
    QTRY_COMPARE(panel->property("runData").toMap().value(QStringLiteral("revision")).toInt(), 2);
    QCOMPARE(panel->property("noteImageError").toString(), refusal);

    fixture.controller.openHistoryForRun(run(QStringLiteral("run-b")));
    QTRY_COMPARE(panel->property("runData").toMap().value(QStringLiteral("run_id")).toString(),
                 QStringLiteral("run-b"));
    QCOMPARE(panel->property("noteImageError").toString(), QString());
}

void HistoryPageTests::historyMirrorsEveryFilterAndClearsStaleControls()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    const auto custom = QStringLiteral("自定义");
    fixture.controller.setHistoryFilter({{"duty_category", QVariantList{custom}}});
    auto *picker = fixture.history()->findChild<QObject *>(QStringLiteral("historyCategoryFilter"));
    QVERIFY(picker);
    QTRY_COMPARE(picker->property("currentText").toString(), custom);
    QVERIFY(QMetaObject::invokeMethod(fixture.history(), "applyFilter"));
    QCOMPARE(fixture.controller.historyFilter().value("duty_category").toList(), QVariantList{custom});

    const QString category = QString::fromUtf8("四人迷宫");
    QVariantMap filter{{QStringLiteral("job_id"), QVariantList{19}},
                       {QStringLiteral("duty_category"), QVariantList{category}},
                       {QStringLiteral("result"), QVariantList{QStringLiteral("COMPLETED")}},
                       {QStringLiteral("source"), QVariantList{QStringLiteral("MANUAL")}},
                       {QStringLiteral("content_id"), QVariantList{1}},
                       {QStringLiteral("text"), QStringLiteral("fixture")},
                       {QStringLiteral("corrected_only"), true},
                       {QStringLiteral("pending_review"), true},
                       {QStringLiteral("with_reflection"), true},
                       {QStringLiteral("deleted_only"), true}};
    filter.insert(QStringLiteral("from_utc"),
                  QDateTime(QDate(2026, 9, 7), QTime(0, 0)).toUTC().toString(Qt::ISODateWithMs));
    filter.insert(QStringLiteral("to_utc"),
                  QDateTime(QDate(2026, 9, 8), QTime(23, 59, 59, 999)).toUTC().toString(Qt::ISODateWithMs));
    fixture.controller.setHistoryFilter(filter);
    QVERIFY(QMetaObject::invokeMethod(fixture.history(), "applyFilter"));
    const auto actual = fixture.controller.historyFilter();
    for (auto it = filter.cbegin(); it != filter.cend(); ++it) {
        // IPC normalises numeric array entries to qlonglong; compare their
        // JSON values, which are the filter contract rather than C++ widths.
        const auto got = QJsonValue::fromVariant(actual.value(it.key()));
        const auto expected = QJsonValue::fromVariant(it.value());
        QVERIFY2(got == expected, qPrintable(QStringLiteral("Filter mismatch: %1; actual=%2; expected=%3")
            .arg(it.key(), QString::fromUtf8(QJsonDocument(QJsonArray{got}).toJson(QJsonDocument::Compact)),
                 QString::fromUtf8(QJsonDocument(QJsonArray{expected}).toJson(QJsonDocument::Compact)))));
    }
    fixture.controller.showHistoryForJob(21);
    QVERIFY(QMetaObject::invokeMethod(fixture.history(), "applyFilter"));
    QCOMPARE(fixture.controller.historyFilter().value(QStringLiteral("job_id")).toList().constFirst().toInt(), 21);
    QCOMPARE(fixture.controller.historyFilter().size(), 2); // job_id plus date_field
}

void HistoryPageTests::historyRetainsAnUnlistedJobDrillDownUntilExplicitlyCleared_data()
{
    QTest::addColumn<int>("jobId");
    QTest::addColumn<QString>("jobName");
    QTest::addColumn<bool>("narrow");
    QTest::newRow("blue mage normal") << 36 << QStringLiteral("青魔法师") << false;
    QTest::newRow("beastmaster normal") << 43 << QStringLiteral("驯兽师") << false;
    QTest::newRow("unmapped historical job normal") << 99999 << QStringLiteral("未知") << false;
    QTest::newRow("blue mage narrow") << 36 << QStringLiteral("青魔法师") << true;
    QTest::newRow("beastmaster narrow") << 43 << QStringLiteral("驯兽师") << true;
    QTest::newRow("unmapped historical job narrow") << 99999 << QStringLiteral("未知") << true;
}

void HistoryPageTests::historyRetainsAnUnlistedJobDrillDownUntilExplicitlyCleared()
{
    QFETCH(int, jobId);
    QFETCH(QString, jobName);
    QFETCH(bool, narrow);
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    QVERIFY(window);
    // The compact toolbar keeps all secondary filters through 760 px;
    // exercise the actual overflow layout rather than the former breakpoint.
    if (narrow) window->setWidth(720);
    auto *chip = fixture.history()->findChild<QObject *>(QStringLiteral("retainedJobFilterChip"));
    auto *combo = fixture.history()->findChild<QObject *>(QStringLiteral("historyJobFilter"));
    auto *from = fixture.history()->findChild<QObject *>(QStringLiteral("fromDateField"));
    QVERIFY(chip);
    QVERIFY(combo);
    QVERIFY(from);
    auto *more = fixture.history()->findChild<QObject *>(QStringLiteral("historyMoreFiltersButton"));
    QVERIFY(more);
    QTRY_COMPARE_WITH_TIMEOUT(more->property("visible").toBool(), narrow, 3000);

    fixture.controller.showHistoryForJob(jobId);
    QVERIFY(qobject_cast<QQuickItem *>(chip)->isVisible());
    QCOMPARE(chip->property("text").toString(), QStringLiteral("职业：%1").arg(jobName));
    QCOMPARE(combo->property("currentIndex").toInt(), 0);
    QCOMPARE(combo->property("count").toInt(), 22); // 全部 plus the 21 eligible jobs
    // Changing another control must keep the job constraint and its visible label.
    from->setProperty("text", QStringLiteral("2026-09-01"));
    QTRY_VERIFY(fixture.controller.historyFilter().contains(QStringLiteral("from_utc")));
    QCOMPARE(fixture.controller.historyFilter().value(QStringLiteral("job_id")).toList(), QVariantList{jobId});
    QVERIFY(chip->property("visible").toBool());

    QVERIFY(QMetaObject::invokeMethod(chip, "removed"));
    QTRY_VERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("job_id")));
    QVERIFY(!chip->property("visible").toBool());
    QVERIFY(fixture.controller.historyFilter().contains(QStringLiteral("from_utc")));

    // Selecting 全部 explicitly also removes it even though index 0 was already shown.
    fixture.controller.showHistoryForJob(jobId);
    QVERIFY(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, 0)));
    QTRY_VERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("job_id")));
    QVERIFY(!chip->property("visible").toBool());

    fixture.controller.showHistoryForJob(jobId);
    combo->setProperty("currentIndex", 1);
    QVERIFY(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, 1)));
    QTRY_COMPARE(fixture.controller.historyFilter().value(QStringLiteral("job_id")).toList(), QVariantList{19});
    QVERIFY(!chip->property("visible").toBool());

    // A different external drill-down replaces the complete filter, including the retained job.
    fixture.controller.showHistoryForJob(jobId);
    fixture.controller.showHistoryForContent(70);
    QVERIFY(QMetaObject::invokeMethod(fixture.history(), "applyFilter"));
    QVERIFY(!chip->property("visible").toBool());
    QVERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("job_id")));
    QCOMPARE(fixture.controller.historyFilter().value(QStringLiteral("content_id")).toList(), QVariantList{70});
    fixture.controller.showHistoryForJob(jobId);
    fixture.controller.showHistoryForJob(21);
    QVERIFY(QMetaObject::invokeMethod(fixture.history(), "applyFilter"));
    QVERIFY(!chip->property("visible").toBool());
    QCOMPARE(fixture.controller.historyFilter().value(QStringLiteral("job_id")).toList(), QVariantList{21});

    fixture.controller.showHistoryForJob(jobId);
    QVERIFY(QMetaObject::invokeMethod(fixture.history(), "resetFilter"));
    QVERIFY(!chip->property("visible").toBool());
    QVERIFY(QMetaObject::invokeMethod(fixture.history(), "applyFilter"));
    QVERIFY(!fixture.controller.historyFilter().contains(QStringLiteral("job_id")));
}

void HistoryPageTests::externalHistoryFilterCancelsPendingDebounce()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(QMetaObject::invokeMethod(fixture.history(), "scheduleFilter"));
    QSignalSpy changes(&fixture.controller, &mr::AppController::historyFilterChanged);
    fixture.controller.showHistoryForJob(19);
    QCOMPARE(changes.count(), 1);
    QTest::qWait(360);
    QCOMPARE(changes.count(), 1);
    QCOMPARE(fixture.controller.historyFilter().value(QStringLiteral("job_id")).toList().constFirst().toInt(), 19);
}

MR_DESKTOP_TEST_SUITE(HistoryPage)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR", "C:/Windows/Fonts");
    QGuiApplication app(argc, argv);
    mrtest::useScreenshotFontStack();
    HistoryPageTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "HistoryPageTests.moc"
