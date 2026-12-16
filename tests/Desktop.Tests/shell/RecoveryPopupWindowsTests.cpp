// Where the reminder popup and 待处理 open on the shipping window, and what may not hold them back:
// the float, an editor left in a hidden window or parked on the record page, a lost connection, a
// maximised or minimised main window, and a popup that grows at the edge of the screen. The rest of
// the recovery flows are RecoveryUiTests.cpp.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "ShippingWindowFixture.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "BundledFonts.h"
#include "RecoveryController.h"
#include "StatisticsOverlayController.h"

#include <QApplication>
#include <QDir>
#include <QFont>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScreen>
#include <QStandardPaths>
#include <QTest>

namespace {
class RecoveryPopupWindowsTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void theGrowingPopupStaysOnTheScreen();
    void floatingModeOpensThePopupBesideAVisibleFloat();
    void aNoteEditorLeftInTheHiddenWindowDoesNotHoldPopupsBack();
    void aNoteEditorParkedOnTheRecordPageDoesNotHoldPopupsBack();
    void aQuestionOpenedFromThePendingListDoesNotHoldPopupsBack();
    void theInboxOpensBesideAParkedForm();
    void aLostConnectionPutsThePopupAwayWithANotice();
    void bringingTheWindowForwardKeepsItMaximised();
    void openingAnotherRecordBringsTheOpenEditorForward();
};
} // namespace

void RecoveryPopupWindowsTests::initTestCase()
{
    QVERIFY(QDir().mkpath(evidenceDirectory()));
    QVERIFY(mrtest::registerShippingQml());
}

void RecoveryPopupWindowsTests::theGrowingPopupStaysOnTheScreen()
{
    // Audit 2026-11-03 K1-6: the popup was placed once. Docked at the bottom
    // of the screen, the note field growing while writing pushed the field and
    // 完成 below the screen edge.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.mainWindow()->hide();
    scene.publish(finishedRun());
    QTRY_VERIFY(scene.host()->isVisible() && scene.editor()->property("opened").toBool());
    QScreen *screen = scene.host()->screen();
    QVERIFY(screen);
    const QRect bounds = screen->geometry();
    // The window follows the editor's height; let the first layout settle.
    QTRY_COMPARE(scene.host()->height(), qRound(scene.editor()->property("implicitHeight").toReal()));
    QTest::qWait(200);
    const int before = scene.host()->height();
    scene.host()->setY(bounds.y() + bounds.height() - before - 8);
    QTRY_COMPARE(scene.host()->y(), bounds.y() + bounds.height() - before - 8);
    QVERIFY(scene.enterNote(QStringLiteral("一\n二\n三\n四\n五\n六")));
    // cppcheck-suppress knownConditionTrueFalse ; the window grows with the note in the event loop QTRY waits in
    QTRY_VERIFY_WITH_TIMEOUT(scene.host()->height() > before, 10000);
    QTRY_VERIFY2(scene.host()->y() + scene.host()->height() <= bounds.y() + bounds.height() - 8,
                 qPrintable(QStringLiteral("%1 + %2 > %3").arg(scene.host()->y()).arg(scene.host()->height())
                                .arg(bounds.y() + bounds.height() - 8)));
    QVERIFY(scene.host()->y() >= bounds.y() + 8);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryPopupWindowsTests::floatingModeOpensThePopupBesideAVisibleFloat()
{
    // Review L2-8 / K1-5 / P-6: 浮窗提示 behaved exactly like 仅保留待办. As the
    // setting says, it opens the popup while the float is up; with the float
    // closed the prompt only waits in 待处理 (silentModesAndDisabledPrompts).
    ShippingWindowScene scene;
    scene.settings.setPromptPresentation(QStringLiteral("floating"));
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.app->statisticsOverlay()->show();
    QVERIFY(QTest::qWaitForWindowExposed(scene.floating()));
    const auto run = finishedRun(true, 94);
    scene.publish(run);
    QTRY_VERIFY(scene.host()->isVisible() && scene.editor()->property("opened").toBool());
    QCOMPARE(scene.editor()->property("runId").toString(), run.value(QStringLiteral("run_id")).toString());
    QVERIFY(scene.click(QStringLiteral("deferReflectionButton")));
    QTRY_VERIFY(!scene.host()->isVisible());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryPopupWindowsTests::aNoteEditorLeftInTheHiddenWindowDoesNotHoldPopupsBack()
{
    // Review L2-10: a note editor left open in the main window when it went to
    // the tray stayed "visible", and every automatic popup was dropped until the
    // window came back. Hiding the window puts that editor away, its draft kept.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    const auto old = finishedRun(true, 95);
    scene.store(old);
    QVERIFY(scene.openReflection(old));
    QTRY_VERIFY(scene.workspaceActive());
    scene.note()->setProperty("text", QStringLiteral("half a note"));
    scene.mainWindow()->hide();
    QTRY_VERIFY(!scene.editor()->property("editingActive").toBool());
    QCOMPARE(scene.app->recovery()->draft(old).value(QStringLiteral("text")).toString(), QStringLiteral("half a note"));
    const auto run = finishedRun(true, 96);
    scene.publish(run);
    QTRY_VERIFY(scene.host()->isVisible() && scene.editor()->property("opened").toBool());
    QCOMPARE(scene.editor()->property("runId").toString(), run.value(QStringLiteral("run_id")).toString());
    QVERIFY(scene.click(QStringLiteral("deferReflectionButton")));
    QTRY_VERIFY(!scene.host()->isVisible());
    QCOMPARE(scene.backend.commands.count(QStringLiteral("SetRunReflection")), 0);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryPopupWindowsTests::aNoteEditorParkedOnTheRecordPageDoesNotHoldPopupsBack()
{
    // Audit 2026-11-26 L2-2: a note editor left on the record page with 返回 held every
    // automatic popup, and 本次更新, until it was found again. It is put away like the one
    // left in a hidden window, its draft kept, and the popup opens.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    const auto old = finishedRun(true, 120);
    scene.store(old);
    QVERIFY(scene.openReflection(old));
    QTRY_VERIFY(scene.workspaceActive());
    scene.note()->setProperty("text", QStringLiteral("half a parked note"));
    QVERIFY(scene.click(QStringLiteral("recordWorkspaceBackButton")));
    QTRY_VERIFY(scene.app->currentPage() != 8);
    QVERIFY(scene.editor()->property("editingActive").toBool());
    QVERIFY(!scene.root->property("recordEditorOnScreen").toBool());
    const auto run = finishedRun(true, 121);
    scene.publish(run);
    QTRY_VERIFY(scene.host()->isVisible() && scene.editor()->property("opened").toBool());
    QCOMPARE(scene.editor()->property("runId").toString(), run.value(QStringLiteral("run_id")).toString());
    QCOMPARE(scene.app->recovery()->draft(old).value(QStringLiteral("text")).toString(),
             QStringLiteral("half a parked note"));
    QVERIFY(scene.click(QStringLiteral("deferReflectionButton")));
    QTRY_VERIFY(!scene.host()->isVisible());
    QCOMPARE(scene.backend.commands.count(QStringLiteral("SetRunReflection")), 0);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryPopupWindowsTests::aQuestionOpenedFromThePendingListDoesNotHoldPopupsBack()
{
    // Review 2026-12-16 M17: a 结果待确认 opened by hand from 待处理 was reported to the
    // controller as the automatic question shown. While that editor stayed parked on the record
    // page, no later 通关了吗 or 心得 popup came at all.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.settings.setPromptPresentation(QStringLiteral("inbox"));
    const auto asked = finishedRun(false, 151);
    scene.publish(asked);
    QTRY_COMPARE(scene.app->recovery()->count(), 1);
    QTRY_VERIFY(!scene.app->recovery()->busy());
    scene.settings.setPromptPresentation(QStringLiteral("window"));
    scene.app->recovery()->requestOpen(asked.value(QStringLiteral("run_id")).toString());
    QTRY_VERIFY(scene.workspaceActive());
    QCOMPARE(scene.editor()->property("runId").toString(), asked.value(QStringLiteral("run_id")).toString());
    QVERIFY(scene.editor()->property("askingResult").toBool());
    QVERIFY(scene.click(QStringLiteral("recordWorkspaceBackButton")));
    QTRY_VERIFY(scene.app->currentPage() != 8);
    QVERIFY(scene.editor()->property("editingActive").toBool());

    const auto next = finishedRun(false, 152);
    scene.publish(next);
    QTRY_VERIFY(scene.host()->isVisible() && scene.editor()->property("opened").toBool());
    QCOMPARE(scene.editor()->property("runId").toString(), next.value(QStringLiteral("run_id")).toString());
    QVERIFY(scene.editor()->property("askingResult").toBool());
    QVERIFY(scene.click(QStringLiteral("deferReflectionButton")));
    QTRY_VERIFY(!scene.host()->isVisible());
    QCOMPARE(scene.backend.commands.count(QStringLiteral("CorrectRun")), 0);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryPopupWindowsTests::theInboxOpensBesideAParkedForm()
{
    // Audit 2026-11-26 K1-2: with a 新增记录 form parked by 「返回」, 待处理 showed the form
    // and never opened the inbox, which is only a list and needs no editor.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(QMetaObject::invokeMethod(scene.root.get(), "openCreateDialog"));
    QTRY_VERIFY(scene.inlineSession(scene.manual()));
    QVERIFY(scene.click(QStringLiteral("recordWorkspaceBackButton")));
    QTRY_VERIFY(scene.app->currentPage() != 8);
    QVERIFY(scene.manual()->property("inlineActive").toBool());
    scene.app->recovery()->requestInbox();
    QTRY_VERIFY(scene.inbox()->property("opened").toBool());
    QVERIFY(scene.app->currentPage() != 8);
    QVERIFY(scene.manual()->property("inlineActive").toBool());
    QVERIFY(QMetaObject::invokeMethod(scene.inbox(), "close"));
    QTRY_VERIFY(!scene.inbox()->property("visible").toBool());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryPopupWindowsTests::aLostConnectionPutsThePopupAwayWithANotice()
{
    // Review L2-6: a Collector disconnect closed the popup with no word, and the
    // run was never offered again. It is put away like 收起: the draft is kept
    // and the 「已收起到待处理」 notice says where it went.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.mainWindow()->hide();
    const auto run = finishedRun(true, 97);
    scene.publish(run);
    QTRY_VERIFY(scene.host()->isVisible() && scene.editor()->property("opened").toBool());
    QVERIFY(scene.enterNote(QStringLiteral("typed before the drop")));
    scene.app->recovery()->invalidateIdentity(); // What a reconnect does first.
    QTRY_VERIFY(!scene.host()->isVisible());
    QTRY_VERIFY(scene.item(QStringLiteral("reopenDeferredButton")));
    QCOMPARE(scene.app->recovery()->draft(run).value(QStringLiteral("text")).toString(),
             QStringLiteral("typed before the drop"));
    QCOMPARE(scene.app->recovery()->count(), 1);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryPopupWindowsTests::bringingTheWindowForwardKeepsItMaximised()
{
    // Review K1-6: 查看全部待处理 called showNormal() and un-maximised the window.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.mainWindow()->showMaximized();
    if (!QTest::qWaitFor([&] { return scene.mainWindow()->visibility() == QWindow::Maximized; }))
        QSKIP("This platform plugin does not report a maximised window.");
    scene.app->recovery()->requestInbox();
    QTRY_VERIFY(scene.inbox()->property("opened").toBool());
    QTest::qWait(50);
    QCOMPARE(scene.mainWindow()->visibility(), QWindow::Maximized);
    QVERIFY(QMetaObject::invokeMethod(scene.inbox(), "close"));
    QTRY_VERIFY(!scene.inbox()->property("visible").toBool());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void RecoveryPopupWindowsTests::openingAnotherRecordBringsTheOpenEditorForward()
{
    // Review K1-7: 继续处理 or 重新打开 while the editor was open for another
    // record did nothing at all; the open editor's window is brought forward.
    ShippingWindowScene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    const auto open = finishedRun(true, 98);
    const auto other = finishedRun(true, 99);
    scene.store(open);
    scene.store(other);
    scene.app->recovery()->offer(other, QStringLiteral("reflection"));
    QVERIFY(scene.openReflection(open));
    QTRY_VERIFY(scene.workspaceActive());
    scene.mainWindow()->showMinimized();
    if (!QTest::qWaitFor([&] { return scene.mainWindow()->visibility() == QWindow::Minimized; }))
        QSKIP("This platform plugin does not report a minimised window.");
    scene.app->recovery()->requestOpen(other.value(QStringLiteral("run_id")).toString());
    QTRY_VERIFY(scene.mainWindow()->visibility() != QWindow::Minimized);
    QCOMPARE(scene.editor()->property("runId").toString(), open.value(QStringLiteral("run_id")).toString());
    QVERIFY(scene.workspaceActive());

    // Audit 2026-11-03 K1-5: 总览「补录笔记」, 心得页「编辑心得」 and 「写心得」
    // (openReflection) still did nothing at all in that case.
    scene.mainWindow()->showMinimized();
    QTRY_VERIFY(scene.mainWindow()->visibility() == QWindow::Minimized);
    QVERIFY(scene.openReflection(other));
    QTRY_VERIFY(scene.mainWindow()->visibility() != QWindow::Minimized);
    QCOMPARE(scene.editor()->property("runId").toString(), open.value(QStringLiteral("run_id")).toString());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

MR_DESKTOP_TEST_SUITE(RecoveryPopupWindows)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    RecoveryPopupWindowsTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "RecoveryPopupWindowsTests.moc"
