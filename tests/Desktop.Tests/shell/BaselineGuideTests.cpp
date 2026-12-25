// The first-run baseline guide and the 成就 card's baseline field, in the shipping Main.qml: the
// guide follows the stored settings and the goal, finishes only on its own save, and the card
// shows only the refusal of its own save. The rest of the shell's dialogs are ShellDialogTests.cpp.

#include "DesktopTestRunner.h"
#include "ShellWindowFixture.h"
#include "CollectorRefusalTestSupport.h"
#include "TestFonts.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "ReleaseNotesController.h"
#include "LanguageManager.h"
#include "Formatters.h"
#include "IBackend.h"
#include "JobCatalog.h"
#include "RoleCatalog.h"
#include "RunFormValidator.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QPointer>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

namespace {
QRectF rect(QQuickItem *item) { return item->mapRectToScene(item->boundingRect()); }

void checkPageTour(Shell &shell, QObject *tour, int page, const QString &style,
                   const QString &evidence, QQuickItem *settings, QQuickItem *customize)
{
    auto *window = shell.window();
    auto *choiceIcon = shell.item(QStringLiteral("tourPageIcon_%1").arg(page));
    QVERIFY(choiceIcon);
    const auto expectedIcon = choiceIcon->property("source").toUrl();
    QVERIFY(shell.click(QStringLiteral("tourPage_%1").arg(page)));
    QTRY_COMPARE(shell.controller->currentPage(), page);
    QCOMPARE(tour->property("position").toInt(), 0);
    auto *next = shell.item(QStringLiteral("tourNext"));
    auto *frame = shell.item(QStringLiteral("tourHighlight"));
    auto *panel = shell.item(QStringLiteral("tourPanel"));
    auto *back = shell.item(QStringLiteral("tourBack"));
    auto *heading = shell.item(QStringLiteral("tourHeading"));
    auto *progress = shell.item(QStringLiteral("tourProgress"));
    auto *icon = shell.item(QStringLiteral("tourStepIcon"));
    auto *skip = shell.item(QStringLiteral("tourSkip"));
    QVERIFY(next && back && frame && panel && heading && progress && icon && skip);
    QTRY_COMPARE(icon->property("status").toInt(), 1); // Image.Ready
    QCOMPARE(icon->property("source").toUrl(), expectedIcon);
    QVERIFY(icon->isVisible() && skip->isVisible());
    if (shell.enableLanguage && page == 0)
        QCOMPARE(heading->property("text").toString(), QStringLiteral("Check automatic recording status"));
    QTRY_VERIFY(next->hasActiveFocus());
    QKeyEvent repeat(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, {}, true);
    QGuiApplication::sendEvent(window, &repeat);
    QCOMPARE(tour->property("position").toInt(), 0);
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_COMPARE(tour->property("position").toInt(), 1);
    QTest::keyClick(window, Qt::Key_Backtab, Qt::ShiftModifier);
    QTRY_VERIFY(back->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_COMPARE(tour->property("position").toInt(), 0);
    if (style == "eorzea") window->resize(1440, 960);
    int index = 0;
    QString previousTitle;
    for (;;) {
        QCOMPARE(tour->property("position").toInt(), index);
        const auto title = heading->property("text").toString();
        QVERIFY(!title.isEmpty() && title != previousTitle);
        previousTitle = title;
        QVERIFY(progress->isVisible());
        QVERIFY(progress->property("text").toString().contains(QStringLiteral(" %1 / ").arg(index + 1)));
        auto *target = tour->property("target").value<QQuickItem *>();
        QVERIFY(target && target->isVisible() && target->width() > 0 && target->height() > 0);
        // The chooser and the walkthrough share a header. Wait for Qt Quick
        // to lay out the newly visible icon and skip button around the title.
        QTRY_VERIFY(rect(icon).right() < rect(heading).left()
                    && rect(heading).right() < rect(skip).left());
        QTRY_VERIFY(rect(frame).contains(rect(target)));
        QTRY_VERIFY(frame->width() <= target->width() + 10 && frame->height() <= target->height() + 10);
        QTRY_VERIFY(!rect(panel).intersects(rect(frame)));
        const QRectF viewport(0, 0, window->width(), window->height());
        QVERIFY(viewport.contains(rect(panel)));
        QVERIFY(viewport.contains(rect(frame)));
        QVERIFY(rect(panel).contains(rect(icon)));
        QVERIFY(heading->isVisible() && rect(panel).contains(rect(heading)));
        QVERIFY(rect(panel).contains(rect(next)));
        QVERIFY(!heading->property("truncated").toBool());
        if (!evidence.isEmpty()) {
            QTest::qWait(80);
            QVERIFY(window->grabWindow().save(evidence + "/tour-" + style
                                              + QStringLiteral("-%1-%2.png").arg(page).arg(index)));
        }
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, rect(target).center().toPoint());
        QCOMPARE(shell.controller->currentPage(), page);
        QCOMPARE(tour->property("position").toInt(), index);
        if (page == 5)
            QCOMPARE(settings->property("currentTab").toString(), QStringLiteral("about"));
        if (page == 2)
            QVERIFY(!customize->property("checked").toBool());
        if (tour->property("last").toBool()) break;
        ++index;
        QVERIFY(index < 10);
        QVERIFY(shell.click(QStringLiteral("tourNext")));
    }
    QVERIFY(index >= 2);
    QVERIFY(shell.click(page == 5 ? QStringLiteral("tourNext") : QStringLiteral("tourChoose")));
}

class BaselineGuideTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerShippingQml());
    }
    // 审查 OL-1 / OK-7：引导窗的「保存并开始」把 goalCount 绑定写断了，之后在设置
    // 里改过目标，再从设置重开引导，预填的还是旧目标，保存就悄悄改回去；从设置重开
    // 时也没有「取消」，只能二选一，「从 0 开始」连基数一起清零。
    void theBaselineGuideFollowsTheCurrentGoalAndCanBeCancelledFromSettings()
    {
        Shell shell;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        auto *dialog = shell.named(QStringLiteral("baselineDialog"));
        QVERIFY(dialog);
        // 2000 is also the default before any answer: wait for the answer itself.
        QTRY_VERIFY(shell.controller->achievementSettingsLoaded());
        QCOMPARE(shell.controller->goalCount(), 2000);

        // First run: the guide is answered with the goal it showed.
        QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog", Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QCOMPARE(dialog->property("goalText").toString(), QStringLiteral("2000"));
        // The first run has to be answered: no 取消 there.
        QVERIFY(!shell.item(QStringLiteral("baselineCancelButton"))->isVisible());
        dialog->setProperty("baselineText", QStringLiteral("120"));
        QVERIFY(shell.click(QStringLiteral("baselineSaveButton")));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        auto updates = shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline"));
        QCOMPARE(updates.size(), 1);
        QCOMPARE(updates.last().payload.value(QStringLiteral("goal_count")).toInt(), 2000);
        QCOMPARE(updates.last().payload.value(QStringLiteral("baseline_completed_count")).toInt(), 120);

        // The goal is changed in 设置 · 目标 afterwards.
        shell.backend.answers.insert(QStringLiteral("GetDashboardStats"), dashboard(1000, 120));
        shell.controller->refreshDashboard();
        QTRY_COMPARE(shell.controller->goalCount(), 1000);

        // Reopened from settings: it shows the goal in force and can be left unchanged.
        QVERIFY(shell.openSettingsTab(QStringLiteral("goal")));
        QTRY_VERIFY(shell.itemWithText(QString::fromUtf8("重新打开首次引导")));
        QQuickItem *reopen = shell.itemWithText(QString::fromUtf8("重新打开首次引导"));
        QVERIFY(QMetaObject::invokeMethod(reopen, "clicked"));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QCOMPARE(dialog->property("goalText").toString(), QStringLiteral("1000"));
        QCOMPARE(dialog->property("baselineText").toString(), QStringLiteral("120"));
        QVERIFY(shell.click(QStringLiteral("baselineCancelButton")));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 1);

        // Saved untouched from settings: the goal stays 1000, it is not reverted to 2000.
        QVERIFY(QMetaObject::invokeMethod(reopen, "clicked"));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QVERIFY(shell.click(QStringLiteral("baselineSaveButton")));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        updates = shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline"));
        QCOMPARE(updates.size(), 2);
        QCOMPARE(updates.last().payload.value(QStringLiteral("goal_count")).toInt(), 1000);
        QCOMPARE(updates.last().payload.value(QStringLiteral("baseline_completed_count")).toInt(), 120);
    }

    // CS7-D3：第一份统计读回之前，「设置 · 成就」与引导窗里的目标与基数只是默认的 2000 与 0。
    // 这时保存，只改目标也会把 0 当作新基数发出去，抹掉采集服务里已存的基数。读回之前
    // 不能保存，读回之后显示读到的值；连接断开后，在重新读回之前同样不能保存。
    void achievementSettingsCannotBeSavedBeforeTheyHaveBeenRead()
    {
        Shell shell;
        shell.backend.holdTypes << QStringLiteral("GetDashboardStats");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QVERIFY(shell.openSettingsTab(QStringLiteral("goal")));
        QTRY_VERIFY(shell.item(QStringLiteral("saveAchievementButton")) && shell.item(QStringLiteral("saveAchievementButton"))->isVisible());
        QQuickItem *save = shell.item(QStringLiteral("saveAchievementButton"));
        auto *goal = shell.item(QStringLiteral("goalField"));
        auto *baseline = shell.item(QStringLiteral("baselineField"));
        auto *reason = shell.item(QStringLiteral("baselineReasonField"));
        if (!goal || !baseline || !reason) {
            QTest::qFail("The achievement settings omit a goal, baseline or reason field", __FILE__, __LINE__);
            return;
        }

        // Nothing read yet: the fields hold defaults, so a goal-only save must not go out.
        reason->setProperty("text", QString::fromUtf8("只改目标"));
        shell.click(QStringLiteral("saveAchievementButton"));
        // Nor does a direct call put the default on the wire.
        shell.controller->updateAchievementBaseline(1500, 0, QString::fromUtf8("只改目标"));
        QTest::qWait(50);
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 0);
        auto *waiting = shell.item(QStringLiteral("achievementSettingsWaiting"));
        QVERIFY(waiting);
        QVERIFY(waiting->isVisible());
        QVERIFY(!save->isEnabled());
        QVERIFY(!goal->isEnabled());
        QVERIFY(!baseline->isEnabled());

        // The guide reopened from settings waits as well; 从 0 开始 is a save too.
        auto *dialog = shell.named(QStringLiteral("baselineDialog"));
        QVERIFY(dialog);
        QTRY_VERIFY(shell.itemWithText(QString::fromUtf8("重新打开首次引导")));
        QQuickItem *reopen = shell.itemWithText(QString::fromUtf8("重新打开首次引导"));
        QVERIFY(QMetaObject::invokeMethod(reopen, "clicked"));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QVERIFY(!shell.click(QStringLiteral("baselineSaveButton")));
        QVERIFY(!shell.click(QStringLiteral("baselineSkipButton")));
        QVERIFY(shell.item(QStringLiteral("baselineWaitingText")));
        QVERIFY(shell.item(QStringLiteral("baselineWaitingText"))->isVisible());
        QVERIFY(shell.click(QStringLiteral("baselineCancelButton")));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 0);

        // The stored settings arrive: the fields show them, and 保存 sends them.
        shell.backend.held(QStringLiteral("GetDashboardStats"))->succeed(dashboard(1000, 640));
        QTRY_VERIFY(save->isEnabled());
        QVERIFY(!waiting->isVisible());
        QCOMPARE(goal->property("text").toString(), QStringLiteral("1000"));
        QCOMPARE(baseline->property("text").toString(), QStringLiteral("640"));
        QVERIFY(shell.click(QStringLiteral("saveAchievementButton")));
        auto updates = shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline"));
        QCOMPARE(updates.size(), 1);
        QCOMPARE(updates.last().payload.value(QStringLiteral("goal_count")).toInt(), 1000);
        QCOMPARE(updates.last().payload.value(QStringLiteral("baseline_completed_count")).toInt(), 640);
        updates.last().reply->succeed({{QStringLiteral("goal_count"), 1000},
                                       {QStringLiteral("baseline_completed_count"), 640}});
        QTRY_VERIFY(shell.backend.held(QStringLiteral("GetDashboardStats")));
        shell.backend.held(QStringLiteral("GetDashboardStats"))->succeed(dashboard(1000, 640));

        // The page refresh after the targeted save read still belongs to the old connection.
        QPointer<mr::BackendReply> oldConnectionRead = shell.backend.held(QStringLiteral("GetDashboardStats"));
        QVERIFY(oldConnectionRead);
        // The pipe drops: what is stored is unknown again until it has been re-read.
        shell.backend.setConnected(false);
        QTRY_VERIFY(!save->isEnabled());
        QVERIFY(waiting->isVisible());
        QVERIFY(!baseline->isEnabled());
        shell.backend.setConnected(true);
        QTRY_VERIFY(shell.backend.held(QStringLiteral("GetDashboardStats")));
        QTest::qWait(50);
        QVERIFY(!save->isEnabled());
        oldConnectionRead->succeed(dashboard(1000, 640));
        QTest::qWait(20);
        QVERIFY(!save->isEnabled()); // A stale read must not authorize saving on the new connection.
        QTRY_VERIFY(shell.backend.held(QStringLiteral("GetDashboardStats")));
        shell.backend.held(QStringLiteral("GetDashboardStats"))->succeed(dashboard(1200, 700));
        QTRY_VERIFY(save->isEnabled());
        QCOMPARE(goal->property("text").toString(), QStringLiteral("1200"));
        QCOMPARE(baseline->property("text").toString(), QStringLiteral("700"));
    }

    // B3-1（用户报告）：基数从 227 改成 229 时，卡片的算式仍是已保存的「227 + 18 = 245」，
    // 看不出保存后会得到什么。算式改为预览：填入的基数 + 软件记录（achievement_progress
    // − 已存基数）。框空着时显示已保存的值，「保存」也不会把空框当成 0。
    // B3-2（用户要求）：修改原因的提示是示例，空框按 Tab 填入它，保存照常带上这个原因。
    void theAchievementCardPreviewsTheTypedBaselineAndTabEntersTheReasonExample()
    {
        Shell shell;
        shell.backend.holdTypes << QStringLiteral("UpdateAchievementBaseline");
        // 227 before installing, 20 completions recorded since.
        QJsonObject recorded = dashboard(2000, 227);
        recorded.insert(QStringLiteral("achievement_progress"), 247);
        recorded.insert(QStringLiteral("remaining"), 1753);
        shell.backend.answers.insert(QStringLiteral("GetDashboardStats"), recorded);
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QTRY_VERIFY(shell.controller->achievementSettingsLoaded());
        QVERIFY(shell.openSettingsTab(QStringLiteral("goal")));
        QTRY_VERIFY(shell.item(QStringLiteral("progressFormulaFigures")) && shell.item(QStringLiteral("progressFormulaFigures"))->isVisible());
        QQuickItem *figures = shell.item(QStringLiteral("progressFormulaFigures"));
        QTRY_COMPARE(figures->property("text").toString(), QStringLiteral("227 + 20 = 247"));
        auto *baseline = shell.item(QStringLiteral("baselineField"));
        auto *reason = shell.item(QStringLiteral("baselineReasonField"));
        auto *error = shell.item(QStringLiteral("baselineErrorText"));
        QVERIFY(baseline && reason && error);

        // Typed the way the owner did: the figures show what 保存 would give.
        QVERIFY(shell.click(QStringLiteral("baselineField")));
        QTRY_VERIFY(baseline->hasActiveFocus());
        QTest::keyClick(shell.window(), Qt::Key_A, Qt::ControlModifier);
        for (const char digit : {'2', '2', '9'})
            QTest::keyClick(shell.window(), digit);
        QCOMPARE(baseline->property("text").toString(), QStringLiteral("229"));
        QCOMPARE(figures->property("text").toString(), QStringLiteral("229 + 20 = 249"));
        // Audit 2026-12-02 K1-1: each figure is its own RollingNumber, so a changed
        // baseline rolls its own figure and the total, never 「+」, 「=」 or the
        // unchanged recorded count. The whole formula stays readable as one text.
        auto *baselineFigure = shell.item(QStringLiteral("progressFormulaBaseline"));
        auto *recordedFigure = shell.item(QStringLiteral("progressFormulaRecorded"));
        auto *totalFigure = shell.item(QStringLiteral("progressFormulaTotal"));
        QVERIFY(baselineFigure && recordedFigure && totalFigure);
        QCOMPARE(baselineFigure->property("text").toString(), QStringLiteral("229"));
        QCOMPARE(recordedFigure->property("text").toString(), QStringLiteral("20"));
        QCOMPARE(totalFigure->property("text").toString(), QStringLiteral("249"));
        QVERIFY(!recordedFigure->property("rolling").toBool());

        // Emptied: the stored figures, and 保存 refuses rather than sending 0.
        QTest::keyClick(shell.window(), Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(shell.window(), Qt::Key_Backspace);
        QCOMPARE(baseline->property("text").toString(), QString());
        QCOMPARE(figures->property("text").toString(), QStringLiteral("227 + 20 = 247"));
        reason->setProperty("text", QString::fromUtf8("核对"));
        QVERIFY(shell.click(QStringLiteral("saveAchievementButton")));
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 0);
        QCOMPARE(error->property("text").toString(), QString::fromUtf8("「起始次数」请填写 0 或正整数。"));

        // The reason's placeholder is an example, and says that Tab enters it.
        reason->setProperty("text", QString());
        const QString example = QString::fromUtf8("调整开始记录前已完成的导随次数");
        QCOMPARE(reason->property("placeholderText").toString(),
                 QString::fromUtf8("例如：调整开始记录前已完成的导随次数（按 Tab 填入）"));
        QVERIFY(shell.click(QStringLiteral("baselineReasonField")));
        QTRY_VERIFY(reason->hasActiveFocus());
        QTest::keyClick(shell.window(), Qt::Key_Tab);
        QCOMPARE(reason->property("text").toString(), example);
        QVERIFY(reason->hasActiveFocus());

        QVERIFY(shell.click(QStringLiteral("baselineField")));
        QTRY_VERIFY(baseline->hasActiveFocus());
        for (const char digit : {'2', '2', '9'})
            QTest::keyClick(shell.window(), digit);
        QCOMPARE(figures->property("text").toString(), QStringLiteral("229 + 20 = 249"));
        QVERIFY(shell.click(QStringLiteral("saveAchievementButton")));
        const auto updates = shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline"));
        QCOMPARE(updates.size(), 1);
        QCOMPARE(updates.last().payload.value(QStringLiteral("baseline_completed_count")).toInt(), 229);
        QCOMPARE(updates.last().payload.value(QStringLiteral("reason")).toString(), example);
    }

    // CS7-D3：首次启动时引导窗在启动那一刻打开，通常早于第一份统计。读回之前不能保存，
    // 也不能把首次启动答成「从 0 开始」；连不上采集服务时，它也不能把整个窗口锁住。
    void theFirstRunGuideWaitsForTheStoredSettings()
    {
        Shell shell;
        shell.backend.holdTypes << QStringLiteral("GetDashboardStats");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        auto *dialog = shell.named(QStringLiteral("baselineDialog"));
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog", Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(dialog->property("visible").toBool());
        shell.click(QStringLiteral("baselineSaveButton"));
        shell.click(QStringLiteral("baselineSkipButton"));
        QTest::qWait(50);
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 0);
        QVERIFY(dialog->property("visible").toBool());
        QVERIFY(shell.item(QStringLiteral("baselineWaitingText")));
        QVERIFY(shell.item(QStringLiteral("baselineWaitingText"))->isVisible());

        // It can be left for later; nothing is saved and the guide comes back.
        auto *later = shell.item(QStringLiteral("baselineCancelButton"));
        QVERIFY(later);
        QCOMPARE(later->property("text").toString(), QString::fromUtf8("稍后填写"));
        QVERIFY(shell.click(QStringLiteral("baselineCancelButton")));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 0);

        // Opened again, it takes the stored settings when they arrive and is the
        // first-run guide once more: answered, not cancelled.
        QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog", Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(dialog->property("visible").toBool());
        shell.backend.held(QStringLiteral("GetDashboardStats"))->succeed(dashboard(1000, 640));
        QTRY_VERIFY(shell.item(QStringLiteral("baselineSaveButton"))->isEnabled());
        QCOMPARE(dialog->property("baselineText").toString(), QStringLiteral("640"));
        QCOMPARE(dialog->property("goalText").toString(), QStringLiteral("1000"));
        QVERIFY(!shell.item(QStringLiteral("baselineWaitingText"))->isVisible());
        QVERIFY(!shell.item(QStringLiteral("baselineCancelButton"))->isVisible());
        QVERIFY(shell.click(QStringLiteral("baselineSaveButton")));
        const auto updates = shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline"));
        QCOMPARE(updates.size(), 1);
        QCOMPARE(updates.last().payload.value(QStringLiteral("goal_count")).toInt(), 1000);
        QCOMPARE(updates.last().payload.value(QStringLiteral("baseline_completed_count")).toInt(), 640);
    }

    // B3-1（用户报告，撤回 CS7-D2）：基数是安装本软件之前已完成的次数，软件记录的每一次
    // 计入进度的通关都加在它之上，不论何时结束。引导窗此前按「生效时间」说明哪些记录
    // 「不会重复计入」，说的是已撤回的规则。现在它说明基数是什么；软件已有记录时（晚些
    // 才打开引导的人），预览填入的基数会得到的进度，并提醒游戏内的完成数已含这些记录，
    // 照填会重复计算。空着或不是数字时显示已保存的值，保存也不会把空框当成 0。
    void theBaselineGuidePreviewsTheProgressAndWarnsAgainstCountingTwice()
    {
        Shell shell;
        shell.backend.holdTypes << QStringLiteral("UpdateAchievementBaseline");
        // 227 before installing, 20 completions recorded since.
        QJsonObject recorded = dashboard(2000, 227);
        recorded.insert(QStringLiteral("achievement_progress"), 247);
        recorded.insert(QStringLiteral("remaining"), 1753);
        shell.backend.answers.insert(QStringLiteral("GetDashboardStats"), recorded);
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QTRY_COMPARE(shell.controller->baselineCount(), 227);
        auto *dialog = shell.named(QStringLiteral("baselineDialog"));
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog", Q_ARG(QVariant, true)));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QVERIFY(shell.itemWithText(QString::fromUtf8("起始次数")));

        auto *line = shell.item(QStringLiteral("baselinePreviewText"));
        QVERIFY(line);
        QTRY_VERIFY(line->isVisible());
        QString text = line->property("text").toString();
        QVERIFY2(text.contains(QStringLiteral("227 + 20 = 247")), qPrintable(text));
        QVERIFY2(text.contains(QString::fromUtf8("重复计算")), qPrintable(text));

        // The number typed is what the line adds up.
        dialog->setProperty("baselineText", QStringLiteral("229"));
        text = line->property("text").toString();
        QVERIFY2(text.contains(QStringLiteral("229 + 20 = 249")), qPrintable(text));

        // Nothing in the guide still speaks of an effective time.
        const QStringList visibleTexts = shell.visibleTexts();
        for (const QString &shown : visibleTexts) {
            QVERIFY2(!shown.contains(QString::fromUtf8("生效时间")), qPrintable(shown));
            QVERIFY2(!shown.contains(QString::fromUtf8("不会重复计入")), qPrintable(shown));
        }

        // An empty field shows the stored figures, and is not saved as 0.
        dialog->setProperty("baselineText", QString());
        text = line->property("text").toString();
        QVERIFY2(text.contains(QStringLiteral("227 + 20 = 247")), qPrintable(text));
        QVERIFY(shell.click(QStringLiteral("baselineSaveButton")));
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 0);
        QCOMPARE(dialog->property("errorText").toString(), QString::fromUtf8("起始次数必须是大于等于 0 的整数。"));

        // Nothing recorded yet - a real first run: there is nothing to preview or subtract.
        shell.backend.answers.insert(QStringLiteral("GetDashboardStats"), dashboard(2000, 227));
        shell.controller->refreshDashboard();
        QTRY_VERIFY(!line->isVisible());
    }

    // DT6-X1：引导窗按下「保存并开始」，请求刚发出就把首次启动记为完成并关窗。保存若
    // 失败（读完之后连接断开，或采集服务拒绝），首次启动照样算完成，填好的基数只剩一条
    // 提示。引导只在自己那次保存成功后结束：在途时 Esc、点窗外都关不掉它；失败时留着
    // 填好的内容并说明原因；别处的拒绝不算它的回答。
    void theBaselineGuideFinishesOnlyWhenItsOwnSaveSucceeds()
    {
        Shell shell;
        shell.backend.holdTypes << QStringLiteral("UpdateAchievementBaseline");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QTRY_VERIFY(shell.controller->achievementSettingsLoaded());
        auto *dialog = shell.named(QStringLiteral("baselineDialog"));
        QVERIFY(dialog);
        QSignalSpy completed(shell.controller.get(), &mr::AppController::firstRunChanged);

        QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog", Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(dialog->property("visible").toBool());
        dialog->setProperty("baselineText", QStringLiteral("1374"));
        dialog->setProperty("goalText", QStringLiteral("1500"));
        QVERIFY(shell.click(QStringLiteral("baselineSaveButton")));
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 1);

        // In flight: the first run is not answered yet, and neither Esc nor a click
        // outside the window closes it; nothing can be sent twice.
        QTest::qWait(50);
        QVERIFY(dialog->property("visible").toBool());
        QCOMPARE(completed.count(), 0);
        QTest::keyClick(shell.window(), Qt::Key_Escape);
        QTest::mouseClick(shell.window(), Qt::LeftButton, Qt::NoModifier, QPoint(40, 760));
        QTest::qWait(50);
        QVERIFY(dialog->property("visible").toBool());
        QVERIFY(!shell.item(QStringLiteral("baselineSaveButton"))->isEnabled());
        QVERIFY(!shell.item(QStringLiteral("baselineSkipButton"))->isEnabled());

        // A refusal of another request is not its answer.
        Q_EMIT shell.controller->mutationFailed(QStringLiteral("ERR_REVISION_CONFLICT"),
                                                QString::fromUtf8("别处的拒绝"),
                                                QStringLiteral("review"), QStringLiteral("run-b"));
        QVERIFY(dialog->property("errorText").toString().isEmpty());
        QVERIFY(!shell.item(QStringLiteral("baselineSaveButton"))->isEnabled());

        // Its own save fails: it stays open with what was typed and says why.
        shell.backend.held(QStringLiteral("UpdateAchievementBaseline"))
            ->fail(QStringLiteral("ERR_INTERNAL"), QString::fromUtf8("与采集服务的连接已断开。"));
        QTRY_VERIFY(dialog->property("errorText").toString().contains(
            QString::fromUtf8("与采集服务的连接已断开。")));
        QVERIFY(dialog->property("visible").toBool());
        QCOMPARE(completed.count(), 0);
        QCOMPARE(dialog->property("baselineText").toString(), QStringLiteral("1374"));
        QCOMPARE(dialog->property("goalText").toString(), QStringLiteral("1500"));
        QVERIFY(shell.item(QStringLiteral("baselineSaveButton"))->isEnabled());

        // Sent again and accepted: now it closes and the first run is complete.
        QVERIFY(shell.click(QStringLiteral("baselineSaveButton")));
        auto updates = shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline"));
        QCOMPARE(updates.size(), 2);
        QCOMPARE(updates.last().payload.value(QStringLiteral("goal_count")).toInt(), 1500);
        QCOMPARE(updates.last().payload.value(QStringLiteral("baseline_completed_count")).toInt(), 1374);
        QTest::qWait(50);
        QVERIFY(dialog->property("visible").toBool());
        updates.last().reply->succeed({{QStringLiteral("goal_count"), 1500},
                                       {QStringLiteral("baseline_completed_count"), 1374}});
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(completed.count(), 1);

        // Reopened from settings it can be left with Esc or 取消 - but not while its save is out.
        QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog", Q_ARG(QVariant, true)));
        QTRY_VERIFY(dialog->property("visible").toBool());
        const int closeOnEscape = dialog->property("closePolicy").toInt();
        QVERIFY(shell.click(QStringLiteral("baselineSaveButton")));
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 3);
        QVERIFY(dialog->property("closePolicy").toInt() != closeOnEscape);
        QVERIFY(!shell.item(QStringLiteral("baselineCancelButton"))->isEnabled());
        QTest::keyClick(shell.window(), Qt::Key_Escape);
        QTest::qWait(50);
        QVERIFY(dialog->property("visible").toBool());
        shell.backend.held(QStringLiteral("UpdateAchievementBaseline"))
            ->fail(QStringLiteral("ERR_BAD_REQUEST"), QString::fromUtf8("基数被拒"));
        QTRY_VERIFY(shell.item(QStringLiteral("baselineCancelButton"))->isEnabled());
        QCOMPARE(dialog->property("closePolicy").toInt(), closeOnEscape);
        QVERIFY(dialog->property("errorText").toString().contains(QString::fromUtf8("基数被拒")));
        QCOMPARE(completed.count(), 1);
        QVERIFY(shell.click(QStringLiteral("baselineCancelButton")));
        QTRY_VERIFY(!dialog->property("visible").toBool());
    }

    // 审查 V4-2：首次启动、已读到已存的目标与基数后，引导窗不提供「稍后填写」。保存一直
    // 失败（连接还在，采集服务却一再拒绝）时，模态的引导窗就再也关不掉，只能从托盘退出。
    // 保存失败过一次后，「稍后填写」重新出现：不保存就关闭，下次启动时再问。
    void aFirstRunGuideWhoseSaveFailedCanBeLeftForLater()
    {
        Shell shell;
        shell.backend.holdTypes << QStringLiteral("UpdateAchievementBaseline");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QTRY_VERIFY(shell.controller->achievementSettingsLoaded());
        auto *dialog = shell.named(QStringLiteral("baselineDialog"));
        QVERIFY(dialog);
        QSignalSpy completed(shell.controller.get(), &mr::AppController::firstRunChanged);
        QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog", Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(dialog->property("visible").toBool());
        auto *later = shell.item(QStringLiteral("baselineCancelButton"));
        QVERIFY(later);
        // The stored values are read and nothing has failed: a first run is answered.
        QVERIFY(!later->isVisible());

        dialog->setProperty("baselineText", QStringLiteral("1374"));
        QVERIFY(shell.click(QStringLiteral("baselineSaveButton")));
        shell.backend.held(QStringLiteral("UpdateAchievementBaseline"))
            ->fail(QStringLiteral("ERR_DB_BUSY"), QString::fromUtf8("本地数据库正忙。"));
        QTRY_VERIFY(dialog->property("errorText").toString().contains(QString::fromUtf8("本地数据库正忙。")));

        // Now there is a way out, and it stays while the answer is edited.
        QTRY_VERIFY(later->isVisible());
        QCOMPARE(later->property("text").toString(), QString::fromUtf8("稍后填写"));
        dialog->setProperty("baselineText", QStringLiteral("1375"));
        QVERIFY(dialog->property("errorText").toString().isEmpty());
        QVERIFY(later->isVisible());

        // It closes without saving, and the first run is not answered: the guide comes back.
        QVERIFY(shell.click(QStringLiteral("baselineCancelButton")));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 1);
        QCOMPARE(completed.count(), 0);

        // Asked again on the next start, it is a first run once more.
        QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog", Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QVERIFY(!later->isVisible());
    }

    // DT6-X1：设置里的一次保存还在途时从设置重开引导，那一次的回答也是「基数」的回答。
    // 引导不在它旁边发出自己的保存，所以它等到的回答只会是自己的。
    void theBaselineGuideDoesNotSaveBesideAnotherBaselineSave()
    {
        Shell shell;
        shell.backend.holdTypes << QStringLiteral("UpdateAchievementBaseline");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QTRY_VERIFY(shell.controller->achievementSettingsLoaded());
        shell.controller->updateAchievementBaseline(2000, 10, QString::fromUtf8("设置"));
        QVERIFY(shell.controller->baselineSaving());

        auto *dialog = shell.named(QStringLiteral("baselineDialog"));
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog", Q_ARG(QVariant, true)));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QVERIFY(!shell.click(QStringLiteral("baselineSaveButton")));
        QVERIFY(!shell.click(QStringLiteral("baselineSkipButton")));
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 1);

        // That save's refusal is not the guide's: nothing is shown in it, and it may send now.
        shell.backend.held(QStringLiteral("UpdateAchievementBaseline"))
            ->fail(QStringLiteral("ERR_BAD_REQUEST"), QString::fromUtf8("基数被拒"));
        QTRY_VERIFY(!shell.controller->baselineSaving());
        QVERIFY(dialog->property("visible").toBool());
        QVERIFY(dialog->property("errorText").toString().isEmpty());
        QVERIFY(shell.click(QStringLiteral("baselineSaveButton")));
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 2);
        QVERIFY(dialog->property("saving").toBool());
    }

    // S33-4：设置 · 成就卡片的错误行显示每一次基数保存的拒绝，连从设置重开的首次引导自己那次
    // 保存的拒绝也显示：同一个原因同时出现在引导窗和它背后的卡片上。卡片只显示它自己那次
    // 保存的拒绝；引导窗照旧认领自己的拒绝。
    void theAchievementCardShowsOnlyTheRefusalOfItsOwnSave()
    {
        Shell shell;
        shell.backend.holdTypes << QStringLiteral("UpdateAchievementBaseline");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QTRY_VERIFY(shell.controller->achievementSettingsLoaded());
        QVERIFY(shell.openSettingsTab(QStringLiteral("goal")));
        QTRY_VERIFY(shell.item(QStringLiteral("baselineErrorText")));
        QQuickItem *line = shell.item(QStringLiteral("baselineErrorText"));
        auto *dialog = shell.named(QStringLiteral("baselineDialog"));
        QVERIFY(dialog);

        // The guide, reopened from the card, saves and is refused: its own refusal.
        QTRY_VERIFY(shell.itemWithText(QString::fromUtf8("重新打开首次引导")));
        QQuickItem *reopen = shell.itemWithText(QString::fromUtf8("重新打开首次引导"));
        QVERIFY(QMetaObject::invokeMethod(reopen, "clicked"));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QVERIFY(shell.click(QStringLiteral("baselineSaveButton")));
        shell.backend.held(QStringLiteral("UpdateAchievementBaseline"))
            ->fail(QStringLiteral("ERR_BAD_REQUEST"), QString::fromUtf8("引导的保存被拒"));
        QTRY_VERIFY(dialog->property("errorText").toString().contains(QString::fromUtf8("引导的保存被拒")));
        QVERIFY2(line->property("text").toString().isEmpty(), qPrintable(line->property("text").toString()));
        QVERIFY(!line->isVisible());
        QVERIFY(shell.click(QStringLiteral("baselineCancelButton")));
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // A save the card did not send is not the card's either.
        shell.controller->updateAchievementBaseline(2000, 10, QString::fromUtf8("别处"));
        shell.backend.held(QStringLiteral("UpdateAchievementBaseline"))
            ->fail(QStringLiteral("ERR_BAD_REQUEST"), QString::fromUtf8("别处的保存被拒"));
        QTRY_VERIFY(!shell.controller->baselineSaving());
        QVERIFY(line->property("text").toString().isEmpty());

        // The card's own save is refused: shown on the card, and only there.
        shell.item(QStringLiteral("baselineReasonField"))->setProperty("text", QString::fromUtf8("核对"));
        QVERIFY(shell.click(QStringLiteral("saveAchievementButton")));
        shell.backend.held(QStringLiteral("UpdateAchievementBaseline"))
            ->fail(QStringLiteral("ERR_DB_BUSY"), QString::fromUtf8("卡片的保存被拒"));
        QTRY_VERIFY(line->property("text").toString().contains(QString::fromUtf8("卡片的保存被拒")));
        QVERIFY(line->isVisible());
        QVERIFY(!dialog->property("errorText").toString().contains(QString::fromUtf8("卡片的保存被拒")));

        // Accepted the next time: what the card waits for is answered, so a later guide's
        // refusal is the guide's again.
        QVERIFY(shell.click(QStringLiteral("saveAchievementButton")));
        shell.backend.held(QStringLiteral("UpdateAchievementBaseline"))
            ->succeed({{QStringLiteral("goal_count"), 2000}, {QStringLiteral("baseline_completed_count"), 0}});
        QTRY_VERIFY(!shell.controller->baselineSaving());
        QVERIFY(QMetaObject::invokeMethod(reopen, "clicked"));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QVERIFY(shell.click(QStringLiteral("baselineSaveButton")));
        shell.backend.held(QStringLiteral("UpdateAchievementBaseline"))
            ->fail(QStringLiteral("ERR_BAD_REQUEST"), QString::fromUtf8("又一次引导的保存被拒"));
        QTRY_VERIFY(dialog->property("errorText").toString().contains(QString::fromUtf8("又一次引导的保存被拒")));
        QVERIFY(!line->property("text").toString().contains(QString::fromUtf8("又一次引导的保存被拒")));
    }

    // DT6-X2：「从 0 开始」发出的是已存的目标，引导窗里改过的目标被悄悄丢掉。它发出的
    // 应是窗里显示的目标，并像「保存并开始」一样先校验。
    void startingFromZeroSendsTheGoalTheGuideShows()
    {
        Shell shell;
        shell.backend.holdTypes << QStringLiteral("UpdateAchievementBaseline");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QTRY_VERIFY(shell.controller->achievementSettingsLoaded());
        QCOMPARE(shell.controller->goalCount(), 2000);
        auto *dialog = shell.named(QStringLiteral("baselineDialog"));
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "openDialog", Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(dialog->property("visible").toBool());

        // A goal the save path refuses is refused here as well, and nothing goes out.
        dialog->setProperty("goalText", QString());
        QVERIFY(shell.click(QStringLiteral("baselineSkipButton")));
        QTest::qWait(50);
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).size(), 0);
        QCOMPARE(dialog->property("errorText").toString(), QString::fromUtf8("目标值必须是大于 0 的整数。"));

        dialog->setProperty("baselineText", QStringLiteral("640"));
        dialog->setProperty("goalText", QStringLiteral("1200"));
        QVERIFY(shell.click(QStringLiteral("baselineSkipButton")));
        const auto updates = shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline"));
        QCOMPARE(updates.size(), 1);
        QCOMPARE(updates.last().payload.value(QStringLiteral("goal_count")).toInt(), 1200);
        QCOMPARE(updates.last().payload.value(QStringLiteral("baseline_completed_count")).toInt(), 0);
    }

    // 业主要求（2026-10-04）：总览成就卡片上的「修改」此前只打开设置的第一页（通用）。
    // 要改的是安装前已完成次数，所以它打开 设置 · 成就，并把光标放进那个输入框，
    // 已有的数字被选中，直接输入即可替换。
    void editOnTheAchievementCardPutsTheCursorInTheBaselineField()
    {
        Shell shell;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QVERIFY(QTest::qWaitForWindowExposed(shell.window()));
        QTRY_VERIFY(shell.controller->achievementSettingsLoaded());
        QCOMPARE(shell.controller->currentPage(), 0);
        QTRY_VERIFY(shell.itemWithText(QString::fromUtf8("修改")));
        QQuickItem *edit = shell.itemWithText(QString::fromUtf8("修改"));
        const QPointF centre = edit->mapToScene(QPointF(edit->width() / 2, edit->height() / 2));
        QTest::mouseClick(shell.window(), Qt::LeftButton, Qt::NoModifier, centre.toPoint());

        QTRY_COMPARE(shell.controller->currentPage(), 5);
        QQuickItem *goalTab = shell.item(QStringLiteral("settingsTab_goal"));
        QVERIFY(goalTab);
        QTRY_VERIFY(goalTab->property("current").toBool());
        QQuickItem *field = shell.item(QStringLiteral("baselineField"));
        QVERIFY(field);
        QTRY_VERIFY(field->hasActiveFocus());
        QCOMPARE(field->property("selectedText").toString(), QStringLiteral("0"));

        // Ready to type: what is typed replaces the stored figure.
        for (const char digit : {'1', '3', '7', '4'})
            QTest::keyClick(shell.window(), digit);
        QTRY_COMPARE(field->property("text").toString(), QStringLiteral("1374"));
    }

    // While the stored figures are still being read the field cannot take a value
    // (CS7-D3); the cursor goes into it as soon as they have arrived.
    void editBeforeTheFiguresArriveFocusesTheFieldOnceTheyHave_data()
    {
        QTest::addColumn<QString>("scope");
        QTest::addColumn<QString>("owner");
        QTest::newRow("all-CN") << QString() << QStringLiteral("CN");
        QTest::newRow("TC") << QStringLiteral("TC") << QStringLiteral("TC");
    }

    void editBeforeTheFiguresArriveFocusesTheFieldOnceTheyHave()
    {
        QFETCH(QString, scope);
        QFETCH(QString, owner);
        Shell shell;
        shell.backend.holdTypes << QStringLiteral("GetDashboardStats");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QVERIFY(QTest::qWaitForWindowExposed(shell.window()));
        shell.controller->setRecordRegion(scope);
        QVERIFY(!shell.controller->achievementSettingsLoaded());
        QTRY_VERIFY(shell.itemWithText(QString::fromUtf8("修改")));
        QQuickItem *edit = shell.itemWithText(QString::fromUtf8("修改"));
        const QPointF centre = edit->mapToScene(QPointF(edit->width() / 2, edit->height() / 2));
        QTest::mouseClick(shell.window(), Qt::LeftButton, Qt::NoModifier, centre.toPoint());
        QTRY_VERIFY(shell.item(QStringLiteral("settingsTab_goal"))->property("current").toBool());
        QQuickItem *field = shell.item(QStringLiteral("baselineField"));
        QVERIFY(field);
        QVERIFY(!field->isEnabled());
        QCOMPARE(shell.controller->baselineRegion(), owner);

        QJsonObject stored = dashboard(2000, 640);
        stored.insert(QStringLiteral("region"), owner);
        // Deliver all held snapshots, including superseded scope reads. The owner entry
        // must arrive explicitly before its fields can become editable.
        const auto dashboardCalls = shell.backend.callsOf(QStringLiteral("GetDashboardStats"));
        for (const auto &call : dashboardCalls)
            if (call.reply && !call.reply->isFinished()) call.reply->succeed({{"achievements", QJsonArray{stored}}});
        QTRY_VERIFY(field->isEnabled());
        QTRY_VERIFY(field->hasActiveFocus());
        QCOMPARE(field->property("selectedText").toString(), QStringLiteral("640"));
    }

    void dashboardTourWaitsForSaveAndPrecedesReleaseNotes_data()
    {
        QTest::addColumn<bool>("navigateAway");
        QTest::newRow("stay-on-dashboard") << false;
        QTest::newRow("go-to-diagnostics") << true;
    }

    void dashboardTourWaitsForSaveAndPrecedesReleaseNotes()
    {
        QFETCH(bool, navigateAway);
        Shell shell;
        shell.firstStart = true;
        mr::ReleaseNotesController notes(&shell.settings, "1.7.2", "## [1.7.2]\n- Offline notes");
        shell.releaseNotes = &notes;
        shell.reportDatabase();
        shell.backend.holdTypes << QStringLiteral("UpdateAchievementBaseline");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        auto *tour = shell.named(QStringLiteral("pageTour"));
        auto *release = shell.named(QStringLiteral("releaseNotesDialog"));
        auto *baseline = shell.named(QStringLiteral("baselineDialog"));
        QVERIFY(tour && release && baseline);
        QTRY_VERIFY(baseline->property("settingsLoaded").toBool());
        QVERIFY(shell.click(QStringLiteral("baselineSkipButton")));
        auto *reply = shell.backend.held(QStringLiteral("UpdateAchievementBaseline"));
        QVERIFY(reply);
        reply->fail(QStringLiteral("ERR_INTERNAL"), QStringLiteral("offline"));
        QTRY_VERIFY(!shell.controller->baselineSaving());
        QVERIFY(!shell.root->property("dashboardTourWaiting").toBool());
        QVERIFY(!tour->property("visible").toBool());

        QVERIFY(shell.click(navigateAway ? QStringLiteral("baselineSkipButton") : QStringLiteral("baselineSaveButton")));
        auto *retry = shell.backend.held(QStringLiteral("UpdateAchievementBaseline"));
        QVERIFY(retry);
        shell.window()->hide();
        retry->succeed({{QStringLiteral("goal_count"), 2000},
                        {QStringLiteral("baseline_completed_count"), 0}});
        QTRY_VERIFY(shell.settings.firstRunCompleted());
        QVERIFY(shell.root->property("dashboardTourWaiting").toBool());
        QVERIFY(!tour->property("visible").toBool());
        if (navigateAway)
            shell.controller->navigate(4);
        shell.window()->show();
        if (navigateAway) {
            QTRY_VERIFY(release->property("opened").toBool());
            QVERIFY(!tour->property("visible").toBool());
            QVERIFY(!shell.root->property("dashboardTourWaiting").toBool());
            QCOMPARE(shell.controller->currentPage(), 4);
            return;
        }
        QTRY_VERIFY(tour->property("opened").toBool());
        QCOMPARE(shell.controller->currentPage(), 0);
        QTest::qWait(350);
        QVERIFY(!release->property("visible").toBool());
        QVERIFY(notes.pending());
        QTest::keyClick(shell.window(), Qt::Key_Escape);
        QTRY_VERIFY(!tour->property("visible").toBool());
        QTRY_VERIFY(release->property("opened").toBool());
        QVERIFY(shell.click(QStringLiteral("releaseNotesAcknowledge")));
        QTRY_VERIFY(!notes.pending());
        QVERIFY(!shell.root->property("dashboardTourWaiting").toBool());
    }

    void independentPageTours_data()
    {
        QTest::addColumn<QString>("style");
        QTest::addColumn<QString>("theme");
        QTest::newRow("compact") << "classic" << "light";
        QTest::newRow("wide") << "eorzea" << "dark";
        QTest::newRow("english") << "harendotes" << "dark";
    }

    void independentPageTours()
    {
        QFETCH(QString, style);
        QFETCH(QString, theme);
        Shell shell;
        shell.firstStart = true;
        shell.settings.setFirstRunCompleted(true);
        shell.settings.setUiStyle(style);
        shell.enableLanguage = style == "harendotes";
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        if (shell.enableLanguage)
            shell.language->setLanguage(QStringLiteral("en"));
        shell.controller->setThemeMode(theme);
        auto *window = shell.window();
        window->resize(1100, 720);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *tour = shell.named(QStringLiteral("pageTour"));
        QVERIFY(tour);
        QVERIFY(shell.openSettingsTab(QStringLiteral("about")));
        QTRY_VERIFY(shell.item(QStringLiteral("aboutPageTourButton")));
        QVERIFY(!tour->property("visible").toBool());
        QVERIFY(shell.click(QStringLiteral("aboutPageTourButton")));
        QTRY_VERIFY(tour->property("opened").toBool());
        auto *first = shell.item(QStringLiteral("tourPage_0"));
        auto *second = shell.item(QStringLiteral("tourPage_1"));
        auto *closeButton = shell.item(QStringLiteral("tourClose"));
        auto *settings = shell.item(QStringLiteral("settingsPage"));
        auto *customize = shell.item(QStringLiteral("customizeDungeonCharts"));
        QVERIFY(first && second && closeButton && settings && customize);
        QTRY_VERIFY(first->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(second->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_VERIFY(first->hasActiveFocus());
        if (shell.enableLanguage) {
            QCOMPARE(closeButton->property("tip").toString(), QStringLiteral("Close"));
            QVERIFY(shell.visibleTexts().contains(QStringLiteral("Check capture status, add past runs and track achievement progress")));
        }
        auto *chooser = shell.item(QStringLiteral("tourPanel"));
        QVERIFY(chooser && closeButton->isVisible());
        QVERIFY(QRectF(0, 0, window->width(), window->height()).contains(rect(chooser)));
        auto *previous = closeButton;
        constexpr int pages[] = {0, 1, 7, 2, 3, 4, 5};
        for (int page : pages) {
            auto *row = shell.item(QStringLiteral("tourPage_%1").arg(page));
            QVERIFY(row && row->isVisible());
            QTRY_VERIFY(rect(row).top() >= rect(previous).bottom());
            QVERIFY(rect(chooser).contains(rect(row)));
            QVERIFY(row->height() >= 48);
            previous = row;
            for (auto *image : {shell.item(QStringLiteral("tourPageIcon_%1").arg(page)),
                                shell.item(QStringLiteral("tourPageArrow_%1").arg(page))}) {
                QVERIFY(image && image->isVisible());
                QTRY_COMPARE(image->property("status").toInt(), 1); // Image.Ready
                QVERIFY(rect(row).contains(rect(image)));
            }
        }
        const QString evidence = qEnvironmentVariable("MR_TOUR_SCREENSHOTS");
        if (!evidence.isEmpty())
            QVERIFY(window->grabWindow().save(evidence + "/pages-" + style + ".png"));

        QVERIFY(shell.click(QStringLiteral("tourClose")));
        QTRY_VERIFY(!tour->property("visible").toBool());
        QTRY_VERIFY(shell.item(QStringLiteral("aboutPageTourButton"))->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(first->hasActiveFocus());
        for (int page : pages) {
            checkPageTour(shell, tour, page, style, evidence, settings, customize);
            if (QTest::currentTestFailed()) return;
        }
        QTRY_VERIFY(!tour->property("visible").toBool());
        QTRY_VERIFY(shell.item(QStringLiteral("aboutPageTourButton"))->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(tour->property("opened").toBool());
        QTRY_VERIFY(first->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(shell.controller->currentPage(), 0);
        QCOMPARE(tour->property("position").toInt(), 0);
        QVERIFY(shell.click(QStringLiteral("tourSkip")));
        QTRY_VERIFY(!tour->property("visible").toBool());
        QVERIFY(shell.click(QStringLiteral("mainNavPage_1")));
        QCOMPARE(shell.controller->currentPage(), 1);
        QVERIFY(shell.openSettingsTab(QStringLiteral("about")));
        QVERIFY(shell.click(QStringLiteral("aboutPageTourButton")));
        QVERIFY(shell.click(QStringLiteral("tourPage_1")));
        shell.controller->navigate(4);
        QTRY_VERIFY(!tour->property("visible").toBool());
        QCOMPARE(shell.controller->currentPage(), 4);
        QVERIFY(shell.backend.callsOf(QStringLiteral("UpdateAchievementBaseline")).isEmpty());
    }

    void theFirstStartGoesStraightToTheBaselineGuide_data() { independentPageTours_data(); }

    // 业主决定（2026-10-04）：首次启动直接进入基数引导，「这个软件做什么、不做什么」
    // 不再在启动时弹出，也不再需要勾选确认。设置文件里留着旧的确认记录（或没有）都
    // 不影响这一点。
    void theFirstStartGoesStraightToTheBaselineGuide()
    {
        QFETCH(QString, style);
        QFETCH(QString, theme);
        Shell shell;
        shell.firstStart = true;
        shell.settings.setUiStyle(style);
        shell.enableLanguage = style == "harendotes";
        // Keep one first launch with the database path still unknown.
        if (style != "eorzea")
            shell.reportDatabase();
        // What a settings file that never confirmed the explanation holds.
        shell.settings.setValue(QStringLiteral("ui/disclosure_acknowledged_version"), 0);
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        if (shell.enableLanguage)
            shell.language->setLanguage(QStringLiteral("en"));
        shell.controller->setThemeMode(theme);
        auto *window = shell.window();
        window->resize(1100, 720);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *guide = shell.named(QStringLiteral("baselineDialog"));
        QObject *explanation = shell.named(QStringLiteral("disclosureDialog"));
        QVERIFY(guide && explanation);
        QTRY_VERIFY(guide->property("opened").toBool());
        auto *count = shell.item(QStringLiteral("baselineCountField"));
        auto *goal = shell.item(QStringLiteral("baselineGoalField"));
        auto *save = shell.item(QStringLiteral("baselineSaveButton"));
        auto *icon = shell.item(QStringLiteral("baselineGuideIcon"));
        QVERIFY(count && goal && save && icon);
        auto *arrow = save->findChild<QQuickItem *>(QStringLiteral("buttonIcon"));
        QVERIFY(arrow);
        QTRY_COMPARE(arrow->property("status").toInt(), 1);
        QTRY_COMPARE(icon->property("status").toInt(), 1);
        if (style != "eorzea")
            QTRY_VERIFY(save->isEnabled());
        QVERIFY(qAbs(count->width() - goal->width()) <= 1);
        QVERIFY(count->mapToScene({count->width(), 0}).x() < goal->mapToScene({0, 0}).x());
        QVERIFY(guide->property("height").toReal() <= window->height());
        const QString evidence = qEnvironmentVariable("MR_TOUR_SCREENSHOTS");
        if (!evidence.isEmpty())
            QVERIFY(window->grabWindow().save(evidence + "/baseline-" + style + ".png"));
        QVERIFY(!explanation->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(guide->property("opened").toBool());
        QVERIFY(!guide->property("reopened").toBool());
    }

};
} // namespace

MR_DESKTOP_TEST_SUITE(BaselineGuide)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    // 离屏平台不枚举 Windows 字体；显式加载系统中文字体用于长正文截图验收。
    mrtest::useWindowsFonts({"Fonts/msyh.ttc"});
    BaselineGuideTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "BaselineGuideTests.moc"
