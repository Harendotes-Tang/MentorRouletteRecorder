// The reminder popup's 通关了吗 on the shipping window: an answer keeps the popup open for the note,
// a job picked in it goes with the answer, a question answered in the pager or elsewhere is not asked
// again, and the count it shows is the Collector's, claimed only for a run that counts. The rest of
// the recovery flows are RecoveryUiTests.cpp.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "ShippingWindowFixture.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "BundledFonts.h"
#include "RecoveryController.h"

#include <QApplication>
#include <QDir>
#include <QFont>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

namespace {
class RecoveryResultQuestionTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void answerStaysOpenForTheNote();
    void answerWithAJobThenFinishClosesCleanly();
    void aJobOnlyFinishLeavesNothingPending();
    void aPageRequestOvertakenByAnAnswerLeavesTheNoteEditable();
    void aRefusedNoteAfterTheAnswerStillCollapses();
    void aQuestionAnsweredInThePagerIsNotAskedAgain();
    void aQuestionAnsweredElsewhereIsNotAskedAgain();
    void anAutomaticClearShowsTheCollectorsCountBeforeAndAfter();
    void anAnsweredClearClaimsTheCountOnlyWhenTheRunContributes_data();
    void anAnsweredClearClaimsTheCountOnlyWhenTheRunContributes();
};
} // namespace

void RecoveryResultQuestionTests::initTestCase()
{
    QVERIFY(QDir().mkpath(evidenceDirectory()));
    QVERIFY(mrtest::registerShippingQml());
}

void RecoveryResultQuestionTests::answerStaysOpenForTheNote()
{
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.mainWindow()->hide();
    const auto run = finishedRun();
    scene.publish(run);
    QTRY_VERIFY(scene.host()->isVisible() && scene.editor()->property("opened").toBool());
    QVERIFY(scene.editor()->property("askingResult").toBool());
    QVERIFY(scene.item(QStringLiteral("confirmCompletedButton")));
    QVERIFY(!scene.item(QStringLiteral("saveReflectionButton")));
    QVERIFY(scene.click(QStringLiteral("confirmCompletedButton")));
    QTRY_COMPARE(scene.backend.commands.count(QStringLiteral("CorrectRun")), 1);
    QTRY_VERIFY(scene.editor()->property("answered").toBool());
    QVERIFY(scene.host()->isVisible());
    QVERIFY(!scene.editor()->property("askingResult").toBool());
    QVERIFY(scene.item(QStringLiteral("popupResultBox")));
    QVERIFY(!scene.item(QStringLiteral("confirmCompletedButton")));
    QCOMPARE(scene.backend.commands.count(QStringLiteral("SetRunReflection")), 0);
    QVERIFY(scene.enterNote(QStringLiteral("answered first, noted after")));
    QVERIFY(scene.click(QStringLiteral("popupMood_ok")));
    QCOMPARE(scene.editor()->property("mood").toString(), QStringLiteral("ok"));
    QVERIFY(scene.click(QStringLiteral("saveReflectionButton")));
    QTRY_VERIFY(!scene.host()->isVisible());
    QCOMPARE(scene.backend.commands.count(QStringLiteral("SetRunReflection")), 1);
    QTRY_VERIFY(scene.app->recovery()->draft(run).isEmpty());
    // No reminder pill: the record was finished, not put aside.
    QVERIFY(!scene.item(QStringLiteral("reopenDeferredButton")));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryResultQuestionTests::answerWithAJobThenFinishClosesCleanly()
{
    // A run without a job: the job picked in the popup goes with the answer,
    // and 完成 afterwards neither resends it nor gets stuck on ERR_NO_CHANGES.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.mainWindow()->hide();
    auto run = finishedRun();
    run.insert(QStringLiteral("job_id"), 0);
    run.insert(QStringLiteral("job_name"), QString::fromUtf8("未知"));
    scene.publish(run);
    QTRY_VERIFY(scene.host()->isVisible() && scene.editor()->property("opened").toBool());
    QVERIFY(scene.editor()->property("needsJob").toBool());
    QVERIFY(scene.item(QStringLiteral("completedJobComboCompact")));
    scene.editor()->setProperty("jobIndex", 1);
    QVERIFY(scene.editor()->property("selectedJobId").toInt() > 0);
    QVERIFY(scene.click(QStringLiteral("confirmCompletedButton")));
    QTRY_COMPARE(scene.backend.commands.count(QStringLiteral("CorrectRun")), 1);
    QTRY_VERIFY(scene.editor()->property("answered").toBool());
    QVERIFY(!scene.editor()->property("needsJob").toBool());
    QCOMPARE(scene.editor()->property("selectedJobId").toInt(), 0);
    QVERIFY(scene.click(QStringLiteral("saveReflectionButton")));
    QTRY_VERIFY(!scene.host()->isVisible());
    QCOMPARE(scene.backend.commands.count(QStringLiteral("CorrectRun")), 1);
    QCOMPARE(scene.backend.commands.count(QStringLiteral("SetRunReflection")), 0);
    QVERIFY(scene.editor()->property("errorText").toString().isEmpty());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryResultQuestionTests::aJobOnlyFinishLeavesNothingPending()
{
    // Audit 2026-11-03 L2-2: a cleared run without a job, the job picked in
    // the note popup and 完成 pressed without a note. The job was saved, but the
    // draft holding it and the 待补笔记 reminder stayed, so the run was still
    // listed as pending with a draft.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.mainWindow()->hide();
    auto run = finishedRun(true);
    run.insert(QStringLiteral("job_id"), 0);
    run.insert(QStringLiteral("job_name"), QString::fromUtf8("未知"));
    scene.publish(run);
    QTRY_VERIFY(scene.host()->isVisible() && scene.editor()->property("opened").toBool());
    QVERIFY(!scene.editor()->property("askingResult").toBool());
    QVERIFY(scene.editor()->property("needsJob").toBool());
    scene.editor()->setProperty("jobIndex", 1);
    QVERIFY(scene.editor()->property("selectedJobId").toInt() > 0);
    // The 250 ms draft timer has written the job down.
    QTRY_VERIFY(!scene.app->recovery()->draft(run).isEmpty());
    QVERIFY(scene.click(QStringLiteral("saveReflectionButton")));
    QTRY_VERIFY(!scene.host()->isVisible());
    QCOMPARE(scene.backend.commands.count(QStringLiteral("CorrectRun")), 1);
    QCOMPARE(scene.backend.commands.count(QStringLiteral("SetRunReflection")), 0);
    QTRY_VERIFY(scene.app->recovery()->draft(run).isEmpty());
    QTRY_COMPARE(scene.app->recovery()->count(), 0);
    QTest::qWait(400); // No late draft brings the entry back.
    QCOMPARE(scene.app->recovery()->count(), 0);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryResultQuestionTests::aPageRequestOvertakenByAnAnswerLeavesTheNoteEditable()
{
    // Audit 2026-11-03 L2-4: 「下一条」 and then 「通关 +1」 before the page read
    // came back. The busy popup dropped the page, but kept waiting for it: the
    // note field stayed read-only and the image controls locked.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.mainWindow()->hide();
    scene.settings.setPromptPresentation(QStringLiteral("inbox"));
    const auto first = finishedRun(false, 91);
    const auto second = finishedRun(false, 92);
    scene.publish(first);
    scene.publish(second);
    QTRY_COMPARE(scene.app->recovery()->count(), 2);
    scene.settings.setPromptPresentation(QStringLiteral("window"));
    // Exercise the retained compact editor API directly; explicit recovery uses a page.
    QVERIFY(QMetaObject::invokeMethod(scene.root.get(), "prepareReflection",
        Q_ARG(QVariant, QVariant(true)), Q_ARG(QVariant, QVariant(false))));
    QVERIFY(QMetaObject::invokeMethod(scene.editor(), "openForResult", Q_ARG(QVariant, QVariant(first))));
    QTRY_VERIFY(scene.host()->isVisible() && scene.editor()->property("opened").toBool());
    QTRY_VERIFY(scene.editor()->property("askingResult").toBool());
    QTRY_VERIFY(scene.item(QStringLiteral("popupNextButton")) || scene.item(QStringLiteral("popupPreviousButton")));
    const QString shown = scene.editor()->property("runId").toString();
    const int direction = scene.editor()->property("queueIndex").toInt() == 0 ? 1 : -1;
    // Both before the event loop runs again: the page read is still out when
    // the answer makes the popup busy.
    QVERIFY(QMetaObject::invokeMethod(scene.editor(), "pageQueue", Q_ARG(QVariant, QVariant(direction))));
    QVERIFY(QMetaObject::invokeMethod(scene.editor(), "resolveWith",
                                      Q_ARG(QVariant, QVariant(QStringLiteral("COMPLETED"))),
                                      Q_ARG(QVariant, QVariant(QStringLiteral("用户确认通关")))));
    QTRY_VERIFY(scene.editor()->property("answered").toBool());
    QTest::qWait(300); // The page read has been answered meanwhile.
    QCOMPARE(scene.editor()->property("runId").toString(), shown);
    QCOMPARE(scene.editor()->property("pendingSwitchId").toString(), QString());
    QVERIFY(!scene.note()->property("readOnly").toBool());
    QVERIFY(scene.enterNote(QStringLiteral("still writable")));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryResultQuestionTests::aRefusedNoteAfterTheAnswerStillCollapses()
{
    // 收起 after an answer saves like 完成; when that save is refused, the next
    // 收起 closes the ordinary way and the draft is kept.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.mainWindow()->hide();
    const auto run = finishedRun();
    scene.publish(run);
    QTRY_VERIFY(scene.host()->isVisible() && scene.editor()->property("opened").toBool());
    QVERIFY(scene.click(QStringLiteral("confirmLeftButton")));
    QTRY_VERIFY(scene.editor()->property("answered").toBool());
    QVERIFY(scene.enterNote(QStringLiteral("kept after a refusal")));
    scene.backend.refuseNextReflection = true;
    QVERIFY(scene.click(QStringLiteral("deferReflectionButton")));
    QTRY_VERIFY(!scene.editor()->property("errorText").toString().isEmpty());
    QVERIFY(scene.host()->isVisible());
    QCOMPARE(scene.backend.commands.count(QStringLiteral("SetRunReflection")), 1);
    QVERIFY(scene.click(QStringLiteral("deferReflectionButton")));
    QTRY_VERIFY(!scene.host()->isVisible());
    QCOMPARE(scene.backend.commands.count(QStringLiteral("SetRunReflection")), 1);
    QCOMPARE(scene.app->recovery()->draft(run).value(QStringLiteral("text")).toString(), QStringLiteral("kept after a refusal"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

namespace {
/// A note reminder opened by hand from 待处理, then a duty that ends without a
/// clear signal while it is on screen: the question is queued, not shown.
struct QueuedQuestion {
    QVariantMap note = finishedRun(true, 81);
    QVariantMap question = finishedRun(false, 82);
};

bool openNoteThenQueueQuestion(ShippingWindowScene &scene, const QueuedQuestion &runs, QSignalSpy &offers, bool compact)
{
    scene.settings.setPromptPresentation(QStringLiteral("inbox"));
    scene.publish(runs.note);
    if (!QTest::qWaitFor([&] { return scene.app->recovery()->count() == 1; })) return false;
    scene.settings.setPromptPresentation(QStringLiteral("window"));
    if (compact) {
        if (!QMetaObject::invokeMethod(scene.root.get(), "prepareReflection",
                Q_ARG(QVariant, QVariant(true)), Q_ARG(QVariant, QVariant(false)))) return false;
        if (!QMetaObject::invokeMethod(scene.editor(), "openForRun", Q_ARG(QVariant, QVariant(runs.note)),
                Q_ARG(QVariant, QVariant(QString())))) return false;
        if (!QTest::qWaitFor([&] { return scene.host()->isVisible() && scene.editor()->property("opened").toBool(); }))
            return false;
    } else {
        scene.app->recovery()->requestOpen(runs.note.value(QStringLiteral("run_id")).toString());
        if (!QTest::qWaitFor([&] { return scene.workspaceActive(); })) return false;
    }
    scene.publish(runs.question);
    if (!QTest::qWaitFor([&] { return offers.count() == 1 && scene.app->recovery()->count() == 2; })) return false;
    return scene.editor()->property("runId").toString() == runs.note.value(QStringLiteral("run_id")).toString();
}
} // namespace

void RecoveryResultQuestionTests::aQuestionAnsweredInThePagerIsNotAskedAgain()
{
    // Review L2-2: paging to a queued question and answering it there left it in
    // the automatic queue, so closing the popup asked 「通关了吗？」 again.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QSignalSpy offers(scene.app.get(), &mr::AppController::resultConfirmationRequested);
    const QueuedQuestion runs;
    QVERIFY(openNoteThenQueueQuestion(scene, runs, offers, true));
    const QString questionId = runs.question.value(QStringLiteral("run_id")).toString();
    // The live offer can precede the refresh that replaces the queue and determines paging order.
    QTRY_VERIFY(!scene.app->recovery()->busy() && scene.editor()->property("queueCount").toInt() == 2);
    QTRY_VERIFY(scene.item(QStringLiteral("popupNextButton")));
    // The pager has just become visible. Let its row finish layout before mapping the real mouse click.
    QVERIFY(QTest::qWaitForWindowExposed(scene.host()));
    bool rendered = false;
    QObject frameReceiver;
    connect(scene.host(), &QQuickWindow::frameSwapped, &frameReceiver,
            [&rendered] { rendered = true; }, Qt::QueuedConnection);
    scene.host()->update();
    QVERIFY(QTest::qWaitFor([&] { return rendered; }));
    const bool questionFirst = scene.editor()->property("queueIndex").toInt() == 1;
    const int reads = scene.backend.freshReads;
    QVERIFY(scene.click(questionFirst ? QStringLiteral("popupPreviousButton") : QStringLiteral("popupNextButton")));
    QTRY_VERIFY(scene.backend.freshReads > reads);
    QTRY_COMPARE(scene.editor()->property("runId").toString(), questionId);
    QVERIFY(scene.editor()->property("askingResult").toBool());
    QVERIFY(scene.click(QStringLiteral("confirmCompletedButton")));
    QTRY_VERIFY(scene.editor()->property("answered").toBool());
    QVERIFY(scene.click(QStringLiteral("saveReflectionButton")));
    QTRY_VERIFY(!scene.host()->isVisible());
    QTest::qWait(300);
    QVERIFY(!scene.host()->isVisible());
    QCOMPARE(offers.count(), 1);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryResultQuestionTests::aQuestionAnsweredElsewhereIsNotAskedAgain()
{
    // Review L2-2: a queued question answered somewhere else (here: directly,
    // as the history page would) is dropped from the automatic queue.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QSignalSpy offers(scene.app.get(), &mr::AppController::resultConfirmationRequested);
    QSignalSpy reviewed(scene.app.get(), &mr::AppController::mutationSucceeded);
    const QueuedQuestion runs;
    QVERIFY(openNoteThenQueueQuestion(scene, runs, offers, false));
    scene.app->resolveRunResult(runs.question.value(QStringLiteral("run_id")).toString(), 1,
                                QStringLiteral("COMPLETED"), QStringLiteral("answered on the history page"));
    QTRY_COMPARE(reviewed.count(), 1);
    QVERIFY(scene.click(QStringLiteral("deferReflectionButton")));
    QTRY_VERIFY(!scene.editor()->property("editingActive").toBool() && !scene.host()->isVisible());
    QTest::qWait(300);
    QVERIFY(!scene.host()->isVisible());
    QCOMPARE(offers.count(), 1);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryResultQuestionTests::anAutomaticClearShowsTheCollectorsCountBeforeAndAfter()
{
    // Review L2-1 / I2-2 / P-3: the prompt opens on the run's own events, before
    // the dashboard has read the run; the popup shows the Collector's count from
    // before the run and the one read after it - never a number computed here.
    ShippingWindowScene scene;
    scene.backend.setAchievement(2000, 10);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QTRY_COMPARE(scene.app->dashboard().value(QStringLiteral("achievement_progress")).toInt(), 10);
    scene.mainWindow()->hide();
    scene.publish(finishedRun(true));
    QTRY_VERIFY(scene.host()->isVisible() && scene.editor()->property("opened").toBool());
    QTRY_COMPARE(scene.editor()->property("progressTo").toInt(), 11);
    QCOMPARE(scene.editor()->property("progressFrom").toInt(), 10);
    const QStringList texts = scene.hostTexts();
    QVERIFY2(texts.contains(QString::fromUtf8("已计入导随次数")), qPrintable(texts.join(QLatin1Char('|'))));
    QVERIFY2(texts.contains(QStringLiteral("10")), qPrintable(texts.join(QLatin1Char('|'))));
    QVERIFY2(texts.contains(QStringLiteral("11")), qPrintable(texts.join(QLatin1Char('|'))));
    // The two counts are one face, size and weight; only the colour differs.
    auto *from = scene.item(QStringLiteral("popupProgressFrom"));
    auto *to = scene.item(QStringLiteral("popupProgressTo"));
    QVERIFY(from && to);
    QCOMPARE(from->property("font").value<QFont>(), to->property("font").value<QFont>());
    QVERIFY(from->property("color") != to->property("color"));
    QVERIFY(scene.click(QStringLiteral("deferReflectionButton")));
    QTRY_VERIFY(!scene.host()->isVisible());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryResultQuestionTests::anAnsweredClearClaimsTheCountOnlyWhenTheRunContributes_data()
{
    QTest::addColumn<bool>("contributes");
    QTest::addColumn<bool>("unassigned");
    QTest::newRow("contributes") << true << false;
    QTest::newRow("excluded from the goal") << false << false;
    // Audit 2026-11-20 L1-2: a record assigned to no character counts in no one's progress.
    QTest::newRow("assigned to no character") << true << true;
}

void RecoveryResultQuestionTests::anAnsweredClearClaimsTheCountOnlyWhenTheRunContributes()
{
    // Review L2-1 second path: answering 通关 must not print 「已计入导随次数」 and
    // "N → N+1" for a run the Collector does not count towards the goal.
    QFETCH(bool, contributes);
    QFETCH(bool, unassigned);
    const bool counted = contributes && !unassigned;
    ShippingWindowScene scene;
    scene.backend.setAchievement(2000, 10);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QTRY_COMPARE(scene.app->dashboard().value(QStringLiteral("achievement_progress")).toInt(), 10);
    scene.mainWindow()->hide();
    auto run = finishedRun();
    run.insert(QStringLiteral("contributes_to_goal"), contributes);
    if (unassigned) run.insert(QStringLiteral("profile_id"), QVariant::fromValue(nullptr));
    scene.publish(run);
    QTRY_VERIFY(scene.host()->isVisible() && scene.editor()->property("opened").toBool());
    auto *confirm = scene.item(QStringLiteral("confirmCompletedButton"));
    QVERIFY(confirm);
    QCOMPARE(confirm->property("text").toString(),
             unassigned ? QString::fromUtf8("通关") : QString::fromUtf8("通关 +1"));
    QVERIFY(scene.click(QStringLiteral("confirmCompletedButton")));
    QTRY_VERIFY(scene.editor()->property("answered").toBool());
    if (unassigned) {
        auto *resultText = scene.item(QStringLiteral("popupResultText"));
        QVERIFY(resultText);
        QTRY_COMPARE(resultText->property("text").toString(),
                     QString::fromUtf8("已记为通关；还没有分配角色，暂不计入进度"));
    }
    if (counted) {
        QTRY_COMPARE(scene.editor()->property("progressTo").toInt(), 11);
        QCOMPARE(scene.editor()->property("progressFrom").toInt(), 10);
    } else {
        QTest::qWait(300);
        QTRY_COMPARE(scene.app->dashboard().value(QStringLiteral("achievement_progress")).toInt(), 10);
    }
    const QStringList texts = scene.hostTexts();
    QCOMPARE(texts.contains(QString::fromUtf8("已计入导随次数")), counted);
    QCOMPARE(texts.contains(QStringLiteral("10")), counted);
    QCOMPARE(texts.contains(QStringLiteral("11")), counted);
    QVERIFY(scene.click(QStringLiteral("saveReflectionButton")));
    QTRY_VERIFY(!scene.host()->isVisible());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

MR_DESKTOP_TEST_SUITE(RecoveryResultQuestion)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    RecoveryResultQuestionTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "RecoveryResultQuestionTests.moc"
