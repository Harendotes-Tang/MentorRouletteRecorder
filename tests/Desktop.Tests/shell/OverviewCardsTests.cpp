// 总览 (DashboardPage.qml) cards on source QML: 待处理 counts and opens what the recovery snapshot
// holds and goes once it is empty, and 当前导随 keeps its values inside while a notice wraps. Split
// from HistoryPageTests.cpp; the recovery flows behind the card are RecoveryUiTests.cpp.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "TestFonts.h"
#include "WorkflowSceneFixture.h"
#include "AppController.h"
#include "RecoveryController.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QQuickItem>
#include <QQuickStyle>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

namespace {
class OverviewCardsTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void overviewPendingPreviewOnlyRequestsSharedEditor();
    void overviewPendingCountComesFromRecoverySnapshot();
    void overviewPendingCardHidesWhenRecoveryEmpty();
    void theCurrentRunCardKeepsItsValuesInsideWhileANoticeShows();
};
} // namespace

void OverviewCardsTests::initTestCase()
{
    // charts/ is registered too: DashboardPage draws its trend with TrendChart, which lives
    // there. TrendChart only instantiates the QtGraphs variant when the GraphsAvailable
    // context property says so, and no scene here sets it, so the hand-drawn fallback is what
    // these tests render.
    QVERIFY(mrtest::registerShippingQml());
}

// The overview opens the shared editor instead of writing a result directly.
void OverviewCardsTests::overviewPendingPreviewOnlyRequestsSharedEditor()
{
    ShellScene scene;
    QVariantMap pending = run(QStringLiteral("pending-run"));
    pending.insert(QStringLiteral("source"), QStringLiteral("MANUAL"));
    pending.insert(QStringLiteral("pending_review"), true);
    pending.insert(QStringLiteral("result"), QStringLiteral("UNKNOWN"));
    scene.backend.answers.insert(QStringLiteral("QueryRuns"),
        QJsonObject{{QStringLiteral("items"), QJsonArray{QJsonObject::fromVariantMap(pending)}},
                    {QStringLiteral("page_info"), QJsonObject{{QStringLiteral("total"), 1}}}});
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.controller.recovery()->offer(pending, QStringLiteral("result"));
    scene.controller.recovery()->refresh();
    QTRY_COMPARE(scene.controller.recovery()->count(), 1);
    QTRY_VERIFY(!scene.controller.recovery()->busy()
                && scene.controller.recovery()->error().isEmpty());
    auto *button = scene.item(QStringLiteral("openPendingWork_pending-run"));
    QVERIFY(button && button->isVisible());
    QSignalSpy requested(scene.controller.recovery(), &mr::RecoveryController::openRequested);
    QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
    QTRY_COMPARE(requested.count(), 1);
    QCOMPARE(requested.first().at(0).toMap().value(QStringLiteral("run_id")).toString(),
             QStringLiteral("pending-run"));
    QCOMPARE(scene.backend.counts.value(QStringLiteral("CorrectRun")), 0);
    QCOMPARE(scene.backend.counts.value(QStringLiteral("SetRunReflection")), 0);
}

// A different dashboard statistics count must not become a second pending inbox.
void OverviewCardsTests::overviewPendingCountComesFromRecoverySnapshot()
{
    ShellScene scene;
    scene.backend.answers.insert(QStringLiteral("QueryRuns"), emptyRunsPage());
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.backend.answers.insert(QStringLiteral("GetDashboardStats"),
        QJsonObject{{QStringLiteral("unfinished_pending_review"), 7}});
    auto draftRun = run(QStringLiteral("draft-only"));
    draftRun.insert(QStringLiteral("result"), QStringLiteral("COMPLETED"));
    scene.controller.recovery()->saveDraft(draftRun, {{QStringLiteral("text"), QStringLiteral("local draft")},
        {QStringLiteral("mood"), QStringLiteral("good")}, {QStringLiteral("jobId"), 24}});
    scene.controller.refreshDashboard();
    scene.controller.recovery()->refresh();
    QTRY_COMPARE(scene.controller.pendingReviewCount(), 7);
    QTRY_COMPARE(scene.controller.recovery()->count(), 1);
    QTRY_VERIFY(!scene.controller.recovery()->busy()
                && scene.controller.recovery()->error().isEmpty());
    auto *card = scene.item(QStringLiteral("dashboardPendingWorkCard"));
    QVERIFY(card && card->isVisible());
    QCOMPARE(textStartingWith(card, QString::fromUtf8("待处理 ·")), QString::fromUtf8("待处理 · 1"));
    QVERIFY(!scene.item(QStringLiteral("pendingReviewCompletedButton")));
    QVERIFY(!scene.item(QStringLiteral("pendingReviewLeftButton")));
}

// A completed recovery task removes the overview card as well as its count.
void OverviewCardsTests::overviewPendingCardHidesWhenRecoveryEmpty()
{
    ShellScene scene;
    scene.backend.answers.insert(QStringLiteral("QueryRuns"), emptyRunsPage());
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.controller.recovery()->refresh();
    QTRY_VERIFY(!scene.controller.recovery()->busy()
                && scene.controller.recovery()->error().isEmpty());
    auto *card = scene.item(QStringLiteral("dashboardPendingWorkCard"));
    QVERIFY(card);
    QTRY_VERIFY(!card->isVisible());
    auto task = run(QStringLiteral("deferred-note"));
    task.insert(QStringLiteral("source"), QStringLiteral("MANUAL"));
    task.insert(QStringLiteral("result"), QStringLiteral("COMPLETED"));
    scene.controller.recovery()->offer(task, QStringLiteral("reflection"));
    QTRY_VERIFY(card->isVisible());
    scene.controller.recovery()->markReflectionSaved(QStringLiteral("deferred-note"));
    QTRY_COMPARE(scene.controller.recovery()->count(), 0);
    QTRY_VERIFY(!card->isVisible());
}

// 业主反馈（2026-10-09）：没有导随、采集又在等待重新登录时，「当前导随」卡片里的
// 提示占两行，卡片所在的行高度固定，六个「—」被挤到卡片边框之外。卡片必须装下
// 自己的全部内容。
void OverviewCardsTests::theCurrentRunCardKeepsItsValuesInsideWhileANoticeShows()
{
    ShellScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.backend.answers.insert(QStringLiteral("GetCaptureSettings"),
                                 QJsonObject{{QStringLiteral("follow_game"), true}});
    scene.backend.answers.insert(QStringLiteral("GetCaptureValidationStatus"),
                                 QJsonObject{{QStringLiteral("active"), false}});
    scene.backend.answers.insert(
        QStringLiteral("GetStatus"),
        QJsonObject{{QStringLiteral("capture"),
                     QJsonObject{{QStringLiteral("state"), QStringLiteral("RUNNING")},
                                 {QStringLiteral("npcap_installed"), true},
                                 {QStringLiteral("ffxiv_running"), true},
                                 {QStringLiteral("region"), QStringLiteral("CN")},
                                 {QStringLiteral("profile_status"), QStringLiteral("VERIFIED")},
                                 {QStringLiteral("last_error_code"), QStringLiteral("NONE")},
                                 {QStringLiteral("messages_decoded"), 0},
                                 {QStringLiteral("uptime_ms"), 4000},
                                 {QStringLiteral("midstream_suspected"), true},
                                 {QStringLiteral("silent_reason"), QStringLiteral("MIDSTREAM")},
                                 {QStringLiteral("hint"),
                                  QStringLiteral("已连接游戏，但一直读不到有效数据，可能漏掉了连接开始时的信息。可在方便时登出到标题画面再重新登录（不用关闭游戏），让软件尝试捕获新连接。若仍无记录，请导出诊断报告。")}}}});
    scene.controller.recording()->refresh();

    auto *status = scene.item(QStringLiteral("currentRunCaptureStatus"));
    QVERIFY(status);
    QTRY_VERIFY2(status->property("text").toString().contains(QString::fromUtf8("标题画面")),
                 qPrintable(status->property("text").toString()));
    QTRY_VERIFY2(status->property("lineCount").toInt() >= 2, "the notice must wrap to show the overflow");

    // The card is the status text's grandparent (Card body → Card); the value grid is
    // the body child after the status text.
    QQuickItem *body = status->parentItem();
    QVERIFY(body);
    QQuickItem *card = body->parentItem();
    QVERIFY(card);
    QQuickItem *grid = nullptr;
    const auto siblings = body->childItems();
    for (int index = 0; index < siblings.size(); ++index) {
        if (siblings[index] == status && index + 1 < siblings.size())
            grid = siblings[index + 1];
    }
    if (!grid) {
        QTest::qFail("the value grid follows the notice", __FILE__, __LINE__);
        return;
    }
    QCOMPARE(grid->property("columns").toInt(), 6);
    QTRY_VERIFY(grid->height() > 0);
    const qreal gridBottom = grid->mapToItem(card, QPointF(0, grid->height())).y();
    // Inside the card means above its bottom padding, not merely above its border.
    const qreal inner = card->height() - card->property("verticalPadding").toReal();
    QVERIFY2(gridBottom <= inner + 0.5,
             qPrintable(QStringLiteral("grid bottom %1 exceeds the card's inner height %2")
                            .arg(gridBottom).arg(inner)));
    // And the row above did not simply hide the overflow by clipping.
    QVERIFY(!card->clip());
}

MR_DESKTOP_TEST_SUITE(OverviewCards)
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
    OverviewCardsTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "OverviewCardsTests.moc"
