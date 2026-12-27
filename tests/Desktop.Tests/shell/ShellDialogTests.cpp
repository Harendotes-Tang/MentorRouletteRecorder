// The shell's own dialogs and headers, in the shipping Main.qml.
//
// Main.qml owns the 原因 dialog (软删除 / 恢复 / 撤销修正 / 确认复核), the first-run
// baseline guide and the wiring between the record wizard and AppController. All
// three answer to replies that carry little identity - a kind and a run id - so
// these tests drive the real window on a scripted backend whose replies the test
// releases, and check that each dialog acts only on its own.
//
// Also here, because they need the whole shell rather than one page: the 总览 date
// in a tray app that stays up for days, the 职业占比 donut after a style switch and
// the 关于 tab's Oodle facts.

#include "DesktopTestRunner.h"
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

#include <QDateTime>
#include <QDir>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <functional>
#include <memory>
#include <utility>
#include "ShellWindowFixture.h"

namespace {
class ShellDialogTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerShippingQml());
    }

    void importDialogIsCreatedOnFirstUseAndReopens()
    {
        Shell shell;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        const auto name = QStringLiteral("importRecordsDialog");
        QVERIFY(!shell.named(name));
        QVERIFY(shell.call("openImportDialog"));
        const QPointer<QObject> dialog = shell.named(name);
        QTRY_VERIFY(dialog && dialog->property("opened").toBool());
        QVERIFY(dialog->property("width").toReal() > 0);
        QTest::keyClick(shell.window(), Qt::Key_Escape);
        QTRY_VERIFY(dialog && !dialog->property("visible").toBool());
        QVERIFY(shell.call("openImportDialog"));
        QCOMPARE(shell.named(name), dialog.data());
        QTRY_VERIFY(dialog && dialog->property("opened").toBool());
        QVERIFY2(shell.errors.isEmpty(), qPrintable(shell.errors));
    }

    void reflectionDetailsNavigationKeepsTheSameRunSelected()
    {
        Shell shell;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        const auto run = selectedRun(QStringLiteral("00000000-0000-0000-0000-000000000001"));
        shell.controller->selectRun(run);
        auto *page = shell.named(QStringLiteral("reflectionsPage"));
        QVERIFY(page);
        // Exercise the shipping Main.qml signal handler, including a second
        // visit from the library while history still has this run selected.
        for (int visit = 0; visit < 2; ++visit) {
            shell.controller->navigate(7);
            QVERIFY(QMetaObject::invokeMethod(page, "openRunRequested", Q_ARG(QVariant, QVariant(run))));
            QCOMPARE(shell.controller->currentPage(), 1);
            QCOMPARE(shell.controller->selectedRun().value(QStringLiteral("run_id")), run.value(QStringLiteral("run_id")));
            QQmlExpression tab(qmlContext(shell.root.get()), shell.root.get(), QStringLiteral("historyPage.detailTab"));
            QCOMPARE(tab.evaluate().toString(), QStringLiteral("refl"));
            QVERIFY2(!tab.hasError(), qPrintable(tab.error().toString()));
        }
    }

    // 审查 OK-6 / OL-5：原因对话框此前认领任何一条修改回应——别处（本次导随结果）
    // 的「通关」成功会把它关掉、丢掉写了一半的原因；别处的失败写进它的错误栏；请求
    // 在途时 Esc 与「取消」都能关掉它，迟到的回应随后落在重开的窗口上。
    void aReasonDialogActsOnlyOnTheReplyToItsOwnRequest()
    {
        Shell shell;
        shell.backend.holdTypes << QStringLiteral("SoftDeleteRun");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        shell.controller->selectRun(selectedRun(QStringLiteral("run-a")));
        QVERIFY(shell.controller->hasSelection());

        QVERIFY(shell.call("openReasonDialog", QStringLiteral("delete")));
        auto *dialog = shell.named(QStringLiteral("reasonDialog"));
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("visible").toBool());
        auto *field = shell.item(QStringLiteral("reasonField"));
        QVERIFY(field);
        auto *confirm = shell.item(QStringLiteral("reasonConfirmButton"));
        QVERIFY(confirm);
        const QString limit(mr::RunFormValidator::maxReasonLength(), QLatin1Char('a'));
        field->setProperty("text", limit + QLatin1Char('b'));
        QVERIFY(!confirm->isEnabled());
        QVERIFY(shell.backend.callsOf(QStringLiteral("SoftDeleteRun")).isEmpty());
        field->setProperty("text", QLatin1Char(' ') + limit + QLatin1Char(' '));
        QVERIFY(confirm->isEnabled());
        field->setProperty("text", QString::fromUtf8("重复记录"));

        // The user is still typing. A 通关 answered in the result window and a refusal
        // from somewhere else must leave this window, its text and its banner alone.
        Q_EMIT shell.controller->mutationSucceeded(QStringLiteral("review"), QStringLiteral("run-b"),
                                                   2, QStringLiteral("audit-b"));
        Q_EMIT shell.controller->mutationFailed(QStringLiteral("ERR_REVISION_CONFLICT"),
                                                QString::fromUtf8("别处的拒绝"),
                                                QStringLiteral("review"), QStringLiteral("run-b"));
        QVERIFY(dialog->property("visible").toBool());
        QCOMPARE(field->property("text").toString(), QString::fromUtf8("重复记录"));
        QVERIFY(shell.root->property("reasonDialogError").toString().isEmpty());

        const int closeOnEscape = dialog->property("closePolicy").toInt();
        QVERIFY(shell.click(QStringLiteral("reasonConfirmButton")));
        QCOMPARE(shell.backend.callsOf(QStringLiteral("SoftDeleteRun")).size(), 1);
        QVERIFY(shell.root->property("reasonSubmitting").toBool());

        QVERIFY(field->property("readOnly").toBool());
        // In flight: neither Esc nor 取消 closes it.
        QVERIFY(dialog->property("closePolicy").toInt() != closeOnEscape);
        QTest::keyClick(shell.window(), Qt::Key_Escape);
        QVERIFY(dialog->property("visible").toBool());
        QVERIFY(!shell.item(QStringLiteral("reasonCancelButton"))->isEnabled());

        // Another kind, or the same kind for another run, is still not this reply.
        Q_EMIT shell.controller->mutationSucceeded(QStringLiteral("review"), QStringLiteral("run-a"),
                                                   4, QStringLiteral("audit-r"));
        Q_EMIT shell.controller->mutationSucceeded(QStringLiteral("delete"), QStringLiteral("run-b"),
                                                   4, QStringLiteral("audit-d"));
        QVERIFY(dialog->property("visible").toBool());
        QVERIFY(shell.root->property("reasonSubmitting").toBool());

        // Its own reply closes it.
        auto *reply = shell.backend.held(QStringLiteral("SoftDeleteRun"));
        QVERIFY(reply);
        reply->succeed({{QStringLiteral("run_id"), QStringLiteral("run-a")},
                        {QStringLiteral("revision"), 4},
                        {QStringLiteral("audit_event_id"), QStringLiteral("audit-own")},
                        {QStringLiteral("run"), QJsonObject::fromVariantMap(selectedRun(QStringLiteral("run-a")))}});
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(!shell.root->property("reasonSubmitting").toBool());
    }

    // DT3-X1：mutationFailed 既不说是哪一种请求、也不说是哪条记录。原因对话框与「本次
    // 导随结果」各有一个请求在途时，任何一条拒绝都会同时落到两个窗口里；设置里基数
    // 被拒，也会写进原因对话框。每个窗口只认领自己那一次请求的拒绝。
    void eachDialogTakesOnlyTheRefusalOfItsOwnRequest()
    {
        Shell shell;
        shell.backend.holdTypes << QStringLiteral("SoftDeleteRun") << QStringLiteral("CorrectRun")
                                << QStringLiteral("UpdateAchievementBaseline");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        shell.controller->selectRun(selectedRun(QStringLiteral("run-a")));

        // 原因: 软删除 run-a, in flight.
        QVERIFY(shell.call("openReasonDialog", QStringLiteral("delete")));
        auto *reason = shell.named(QStringLiteral("reasonDialog"));
        QVERIFY(reason);
        QTRY_VERIFY(reason->property("visible").toBool());
        shell.item(QStringLiteral("reasonField"))->setProperty("text", QString::fromUtf8("重复记录"));
        QVERIFY(shell.click(QStringLiteral("reasonConfirmButton")));
        QTRY_COMPARE(shell.backend.callsOf(QStringLiteral("SoftDeleteRun")).size(), 1);

        // 本次导随结果: 通关 for run-b, in flight. The 原因 window stays modal on top;
        // the question is driven through its own functions.
        auto *result = shell.named(QStringLiteral("reflectionDialog"));
        QVERIFY(result);
        QVariantMap runB = selectedRun(QStringLiteral("run-b"));
        runB.insert(QStringLiteral("job_id"), 24);
        QVERIFY(QMetaObject::invokeMethod(result, "openForResult", Q_ARG(QVariant, runB)));
        QTRY_VERIFY(result->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(result, "resolveWith",
                                          Q_ARG(QVariant, QStringLiteral("COMPLETED")),
                                          Q_ARG(QVariant, QString::fromUtf8("用户确认通关"))));
        QTRY_COMPARE(shell.backend.callsOf(QStringLiteral("CorrectRun")).size(), 1);
        QVERIFY(result->property("resolving").toBool());

        // A refusal from 设置 · 目标 is neither window's.
        shell.controller->updateAchievementBaseline(2000, 10, QString::fromUtf8("设置"));
        auto *baseline = shell.backend.held(QStringLiteral("UpdateAchievementBaseline"));
        QVERIFY(baseline);
        baseline->fail(QStringLiteral("ERR_BAD_REQUEST"), QString::fromUtf8("基数被拒"));
        QTest::qWait(50);
        QVERIFY(shell.root->property("reasonSubmitting").toBool());
        QVERIFY(shell.root->property("reasonDialogError").toString().isEmpty());
        QVERIFY(result->property("resolving").toBool());
        QVERIFY(result->property("errorText").toString().isEmpty());

        // The 原因 dialog's own refusal: shown there, and only there.
        shell.backend.held(QStringLiteral("SoftDeleteRun"))
            ->fail(QStringLiteral("ERR_REVISION_CONFLICT"), QString::fromUtf8("删除被拒"));
        QTRY_VERIFY(!shell.root->property("reasonSubmitting").toBool());
        QVERIFY(shell.root->property("reasonDialogError").toString().contains(QString::fromUtf8("删除被拒")));
        auto *field = shell.item(QStringLiteral("reasonField"));
        QVERIFY(field && !field->property("readOnly").toBool());
        QCOMPARE(field->property("text").toString(), QStringLiteral("重复记录"));
        QVERIFY(result->property("resolving").toBool());
        QVERIFY(result->property("errorText").toString().isEmpty());

        // The result window's own refusal: shown there, and only there.
        shell.backend.held(QStringLiteral("CorrectRun"))
            ->fail(QStringLiteral("ERR_BAD_REQUEST"), QString::fromUtf8("结果被拒"));
        QTRY_VERIFY(!result->property("resolving").toBool());
        QVERIFY(result->property("errorText").toString().contains(QString::fromUtf8("结果被拒")));
        QVERIFY(!shell.root->property("reasonDialogError").toString().contains(QString::fromUtf8("结果被拒")));
    }

    // CS5-D1：采集服务拒绝撤销程序为未完结记录写下的修订（ERR_UNDO_NOT_ALLOWED）。桌面端
    // 没有可靠的依据预先判断，所以按钮照常提供；拒绝必须留在原因对话框里显示，且不
    // 留下「提交中」。
    void aRefusedUndoIsShownInTheReasonDialog()
    {
        Shell shell;
        shell.backend.holdTypes << QStringLiteral("UndoRevision");
        // The newest revision is the program's own: the restart that closed the run.
        QJsonArray chain;
        for (int revision = 1; revision <= 3; ++revision) {
            chain.append(QJsonObject{{QStringLiteral("revision"), revision},
                                     {QStringLiteral("actor"), revision == 2 ? QStringLiteral("USER")
                                                                             : QStringLiteral("SYSTEM")},
                                     {QStringLiteral("change_kind"), revision == 1
                                                                         ? QStringLiteral("CREATE_AUTO")
                                                                         : QStringLiteral("CORRECT")}});
        }
        shell.backend.answers.insert(
            QStringLiteral("GetRunRevisions"),
            QJsonObject{{QStringLiteral("items"), chain},
                        {QStringLiteral("page_info"), QJsonObject{{QStringLiteral("page"), 1},
                                                                  {QStringLiteral("page_size"), 50},
                                                                  {QStringLiteral("total"), 3}}}});
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        shell.controller->selectRun(selectedRun(QStringLiteral("run-a")));
        // The button is offered: nothing the Desktop holds says this undo is refused.
        QTRY_VERIFY(shell.controller->selectedRunCanUndo());
        QVERIFY(QMetaObject::invokeMethod(shell.root.get(), "openReasonDialog",
                                          Q_ARG(QVariant, QStringLiteral("undo"))));
        auto *dialog = shell.named(QStringLiteral("reasonDialog"));
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("visible").toBool());
        shell.item(QStringLiteral("reasonField"))->setProperty("text", QString::fromUtf8("判断有误"));
        QVERIFY(shell.click(QStringLiteral("reasonConfirmButton")));
        QCOMPARE(shell.backend.callsOf(QStringLiteral("UndoRevision")).size(), 1);
        QVERIFY(shell.root->property("reasonSubmitting").toBool());

        const QString refusal = QString::fromUtf8(
            "这条修订是程序为未完结的记录自动写下的。撤销它会让记录回到无法统计、也无法确认的状态，"
            "因此不能撤销；如果判断有误，请直接更正这条记录。");
        shell.backend.held(QStringLiteral("UndoRevision"))
            ->fail(QStringLiteral("ERR_UNDO_NOT_ALLOWED"), refusal);
        QTRY_VERIFY(!shell.root->property("reasonSubmitting").toBool());
        QVERIFY(dialog->property("visible").toBool());
        QVERIFY(shell.root->property("reasonDialogError").toString().contains(refusal));
        QVERIFY(shell.item(QStringLiteral("reasonConfirmButton"))->isEnabled());
        QVERIFY(shell.item(QStringLiteral("reasonCancelButton"))->isEnabled());
        QCOMPARE(shell.controller->toastMessage(), refusal);
    }

    // DT2-X1：新增记录超时而采集服务其实已写入时，再按「保存」若带着改过的内容，
    // 就换了新的 request_id，于是多出第二条记录。超时之后窗口只能原样重试（同一个
    // request_id，由采集服务的幂等回答）或关闭。
    void aSubmissionWithoutAnAnswerIsRetriedUnchangedUnderItsRequestId()
    {
        Shell shell;
        shell.reportDatabase();
        shell.backend.holdTypes << QStringLiteral("CreateManualRun");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QTRY_VERIFY(!shell.controller->recovery()->databaseKey().isEmpty());
        auto *dialog = shell.named(QStringLiteral("editRunDialog"));
        QVERIFY(dialog);
        QVERIFY(shell.call("openCreateDialog"));
        QTRY_VERIFY(shell.manualWorkspaceActive(dialog));
        dialog->setProperty("matchedTime", QStringLiteral("20:00:00"));
        dialog->setProperty("enteredTime", QStringLiteral("20:01:00"));
        dialog->setProperty("endedTime", QStringLiteral("20:20:00"));
        dialog->setProperty("noteText", QString::fromUtf8("第一次填写"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "submit"));
        QCOMPARE(shell.backend.callsOf(QStringLiteral("CreateManualRun")).size(), 1);

        // The client stops waiting (IpcClient's timeout); the Collector may have saved it.
        auto *first = shell.backend.held(QStringLiteral("CreateManualRun"));
        QVERIFY(first);
        first->fail(QStringLiteral("ERR_INTERNAL"), QString::fromUtf8("后台服务暂时没有响应，操作结果还未确认。请稍后检查结果。"));
        QTRY_VERIFY(!dialog->property("submitting").toBool());
        QVERIFY(shell.manualWorkspaceActive(dialog));
        // DT-10：同一句话也用于采集服务自己答复了内部错误的情形，所以它说的是「发出了、结果不明」，
        // 而不是「没有回应」。
        const QString shown = dialog->property("errorText").toString();
        QVERIFY2(shown.contains(QString::fromUtf8(
                     "尚未确认保存结果，记录可能已经保存。为避免重复，只能原样重试或关闭窗口；关闭后请先在历史记录中确认，再决定是否重新填写。")),
                 qPrintable(shown));
        QVERIFY2(!shown.contains(QString::fromUtf8("没有收到采集服务的回应")), qPrintable(shown));

        // The user changes the note and presses 保存 again.
        dialog->setProperty("noteText", QString::fromUtf8("改过的备注"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "submit"));
        const auto creates = shell.backend.callsOf(QStringLiteral("CreateManualRun"));
        QCOMPARE(creates.size(), 2);
        // The same request, under the same id: the Collector answers it once.
        QCOMPARE(creates.at(1).requestId, creates.at(0).requestId);
        QCOMPARE(creates.at(1).payload, creates.at(0).payload);

        // The Collector had saved it: its idempotent answer closes the wizard.
        creates.at(1).reply->succeed({{QStringLiteral("run_id"), QStringLiteral("created-run")},
                                      {QStringLiteral("revision"), 1},
                                      {QStringLiteral("audit_event_id"), QStringLiteral("audit-1")}});
        QTRY_VERIFY(!dialog->property("editingActive").toBool());

        // A fresh wizard is a fresh form again.
        QVERIFY(shell.call("openCreateDialog"));
        QTRY_VERIFY(shell.manualWorkspaceActive(dialog));
        QVERIFY(!dialog->property("awaitingRetry").toBool());
    }

    // 审查 V4-1：管道没连上时，「保存」根本没有发出去（IpcClient 当场以 ERR_INTERNAL 拒绝），
    // 向导却和超时一样冻结表单，并说记录「可能已经保存」。没发出的提交不可能已经保存：表单
    // 照常可改，提示如实说明；之前那次已发出却没有回应的提交，仍然让表单保持冻结。
    void aSubmissionThatNeverLeftTheDesktopLeavesTheFormEditable()
    {
        Shell shell;
        shell.reportDatabase();
        shell.backend.holdTypes << QStringLiteral("CreateManualRun");
        shell.backend.unsentTypes << QStringLiteral("CreateManualRun");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QTRY_VERIFY(!shell.controller->recovery()->databaseKey().isEmpty());
        auto *dialog = shell.named(QStringLiteral("editRunDialog"));
        QVERIFY(dialog);
        QVERIFY(shell.call("openCreateDialog"));
        QTRY_VERIFY(shell.manualWorkspaceActive(dialog));
        dialog->setProperty("matchedTime", QStringLiteral("20:00:00"));
        dialog->setProperty("enteredTime", QStringLiteral("20:01:00"));
        dialog->setProperty("endedTime", QStringLiteral("20:20:00"));
        dialog->setProperty("noteText", QString::fromUtf8("第一次填写"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "submit"));
        QCOMPARE(shell.backend.callsOf(QStringLiteral("CreateManualRun")).size(), 1);

        // Refused before it was written: nothing can have been saved, and the form stays a form.
        QVERIFY(!dialog->property("submitting").toBool());
        QVERIFY(!dialog->property("awaitingRetry").toBool());
        QString shown = dialog->property("errorText").toString();
        QVERIFY2(shown.contains(QString::fromUtf8("后台服务尚未连接。")), qPrintable(shown));
        QVERIFY2(shown.contains(QString::fromUtf8("这次提交未能发给后台服务，记录尚未保存。连接恢复后可重试。")),
                 qPrintable(shown));
        QVERIFY2(!shown.contains(QString::fromUtf8("可能已经保存")), qPrintable(shown));

        // Edited and saved again, it goes out as what it now says.
        shell.backend.unsentTypes.clear();
        dialog->setProperty("noteText", QString::fromUtf8("改过的备注"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "submit"));
        auto creates = shell.backend.callsOf(QStringLiteral("CreateManualRun"));
        QCOMPARE(creates.size(), 2);
        QCOMPARE(creates.at(1).payload.value(QStringLiteral("note")).toString(),
                 QString::fromUtf8("改过的备注"));

        // That one went out and got no answer: now it may have been saved, so the form freezes.
        creates.at(1).reply->fail(QStringLiteral("ERR_INTERNAL"),
                                  QString::fromUtf8("后台服务暂时没有响应，操作结果还未确认。请稍后检查结果。"));
        QTRY_VERIFY(dialog->property("awaitingRetry").toBool());

        // 原样重试 while the pipe is down again tells nothing about the earlier request: still frozen.
        shell.backend.unsentTypes << QStringLiteral("CreateManualRun");
        QVERIFY(QMetaObject::invokeMethod(dialog, "submit"));
        creates = shell.backend.callsOf(QStringLiteral("CreateManualRun"));
        QCOMPARE(creates.size(), 3);
        QCOMPARE(creates.at(2).requestId, creates.at(1).requestId);
        QVERIFY(!dialog->property("submitting").toBool());
        QVERIFY(dialog->property("awaitingRetry").toBool());
        shown = dialog->property("errorText").toString();
        QVERIFY2(shown.contains(QString::fromUtf8("可能已经保存")), qPrintable(shown));
        QVERIFY2(!shown.contains(QString::fromUtf8("记录没有保存")), qPrintable(shown));
    }

    // 审查 V4-1：修正走的是同一条路，没发出的修正同样不冻结表单。
    void aCorrectionThatNeverLeftTheDesktopLeavesTheFormEditable()
    {
        Shell shell;
        shell.backend.unsentTypes << QStringLiteral("CorrectRun");
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QVariantMap run = selectedRun(QStringLiteral("run-a"));
        run.insert(QStringLiteral("matched_at_utc"), QStringLiteral("2026-10-01T12:00:00.000Z"));
        run.insert(QStringLiteral("entered_at_utc"), QStringLiteral("2026-10-01T12:01:00.000Z"));
        run.insert(QStringLiteral("ended_at_utc"), QStringLiteral("2026-10-01T12:20:00.000Z"));
        shell.controller->selectRun(run);
        auto *dialog = shell.named(QStringLiteral("editRunDialog"));
        QVERIFY(dialog);
        QVERIFY(shell.call("openCorrectDialog"));
        QTRY_VERIFY(dialog->property("visible").toBool());
        dialog->setProperty("noteText", QString::fromUtf8("补一句备注"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "submit"));
        QVERIFY2(shell.backend.callsOf(QStringLiteral("CorrectRun")).size() == 1,
                 qPrintable(dialog->property("errorText").toString()));

        QVERIFY(!dialog->property("submitting").toBool());
        QVERIFY(!dialog->property("awaitingRetry").toBool());
        const QString shown = dialog->property("errorText").toString();
        QVERIFY2(shown.contains(QString::fromUtf8("这次提交未能发给后台服务，记录尚未保存。连接恢复后可重试。")),
                 qPrintable(shown));
        QVERIFY2(!shown.contains(QString::fromUtf8("可能已经保存")), qPrintable(shown));
    }

    // DT-10：拒绝的机器码（ERR_…）是给维护者看的。原因对话框、新增记录向导、首次引导、
    // 成就卡片与「本次导随结果」此前在那句话后面一律加上括号里的错误码，普通用户也看得到。
    // 维护者工具没有打开时，每一处只显示那句话。
    void aRefusalShowsAPlayerOnlyItsSentence()
    {
        QHash<QString, QString> shown;
        refuseEverywhere(false, shown);
        if (QTest::currentTestFailed())
            return;
        for (const Refusal &refusal : kRefusals) {
            QCOMPARE(shown.value(QString::fromLatin1(refusal.place)), refusalSentence(refusal.place));
        }
    }

    // DT-10：维护者工具打开时，同样每一处都在那句话之后用括号附上机器码。
    void aRefusalShowsAMaintainerItsCodeAfterTheSentence()
    {
        QHash<QString, QString> shown;
        refuseEverywhere(true, shown);
        if (QTest::currentTestFailed())
            return;
        for (const Refusal &refusal : kRefusals) {
            QCOMPARE(shown.value(QString::fromLatin1(refusal.place)),
                     refusalSentence(refusal.place) + QStringLiteral(" (")
                         + QString::fromLatin1(refusal.code) + QLatin1Char(')'));
        }
    }

    // DT-10：一句没有说明原因的拒绝不会把机器码当作说明交给普通用户。
    void aRefusalWithoutASentenceShowsNoCodeToAPlayer()
    {
        mr::AppSettings settings;
        ShellBackend backend;
        mr::AppController controller(&backend, &settings);
        QCOMPARE(controller.errorText(QString::fromUtf8("该记录已被修改，请刷新后重试。"),
                                      QStringLiteral("ERR_REVISION_CONFLICT")),
                 QString::fromUtf8("该记录已被修改，请刷新后重试。"));
        QCOMPARE(controller.errorText(QString(), QStringLiteral("ERR_INTERNAL")),
                 QString::fromUtf8("操作没有完成，原因不明。"));
        controller.setMaintainerToolsVisible(true);
        QCOMPARE(controller.errorText(QString(), QStringLiteral("ERR_INTERNAL")),
                 QString::fromUtf8("操作没有完成，原因不明。 (ERR_INTERNAL)"));
        QCOMPARE(controller.errorText(QString::fromUtf8("与采集服务的连接已断开。"), QString()),
                 QString::fromUtf8("与采集服务的连接已断开。"));
    }

    // DT-10：采集服务不认识读取捕获设置的请求时，设置页「校准」一栏说明开关不可用，此前句中
    // 总带着机器码（当前采集器不支持捕获设置（ERR_UNKNOWN_MESSAGE）……）。采集服务对不认识的
    // 消息类型答 ERR_BAD_REQUEST 与 ipc.unknown_message_type（review R5 L11）。
    void aCollectorWithoutCaptureSettingsIsExplainedWithTheCodeForAMaintainerOnly()
    {
        for (const bool maintainer : {false, true}) {
            ShellBackend backend;
            backend.holdTypes << QStringLiteral("GetCaptureSettings");
            mr::AppController controller(&backend, nullptr);
            controller.setMaintainerToolsVisible(maintainer);
            controller.refreshCaptureSettings();
            QVERIFY(backend.held(QStringLiteral("GetCaptureSettings")));
            while (mr::BackendReply *reply = backend.held(QStringLiteral("GetCaptureSettings")))
                mrtest::refuseUnknownMessageType(reply, QStringLiteral("GetCaptureSettings"));
            QTRY_VERIFY(!controller.captureSettingsError().isEmpty());
            QVERIFY(!controller.captureSettingsSupported());
            const QString sentence = QString::fromUtf8("当前后台服务不支持这些设置，请更新软件后重试。");
            QCOMPARE(controller.captureSettingsError(),
                     maintainer ? sentence + QStringLiteral(" (ERR_BAD_REQUEST)") : sentence);
        }
    }

    // 审查 OK-9：总览页头的日期只在启动时算一次，托盘里挂到第二天仍显示昨天。
    void theDashboardDateFollowsTheCalendar()
    {
        Shell shell;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        auto *header = shell.item(QStringLiteral("dashboardHeader"));
        QVERIFY(header);
        // Read again at each comparison: a run that crosses midnight changes the day (review R5 L8).
        const auto today = [] {
            return mr::Formatters::dateWithWeekday(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
        };
        QTRY_COMPARE(header->property("subtitle").toString(), today());

        // The page computed its date yesterday; the next refresh replaces it.
        auto *page = shell.named(QStringLiteral("dashboardPage"));
        QVERIFY(page);
        QVERIFY(page->setProperty("todayText", QString::fromUtf8("2000-01-01 周六")));
        QCOMPARE(header->property("subtitle").toString(), QString::fromUtf8("2000-01-01 周六"));
        auto *timer = shell.named(QStringLiteral("dashboardDateTimer"));
        QVERIFY(timer);
        QVERIFY(timer->property("running").toBool());
        QVERIFY(QMetaObject::invokeMethod(timer, "triggered"));
        QCOMPARE(header->property("subtitle").toString(), today());
    }

    // Audit 2026-11-03 K1-7: the sidebar's 捕获 row said 「检查中」 while the page
    // said the path was being looked for, and while the player's own 采证 ran.
    void theSidebarNamesPathRecoveryAndTheEvidenceRound()
    {
        Shell shell;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        const auto badge = [&shell] {
            QVariant text;
            QMetaObject::invokeMethod(shell.root.get(), "captureBadgeText", Q_RETURN_ARG(QVariant, text));
            return text.toString();
        };
        const QJsonObject recovering{
            {QStringLiteral("state"), QStringLiteral("STARTING")}, {QStringLiteral("ffxiv_running"), true},
            {QStringLiteral("ffxiv_process_id"), 8544}, {QStringLiteral("npcap_installed"), true},
            {QStringLiteral("profile_status"), QStringLiteral("UNSUPPORTED_BUILD")},
            {QStringLiteral("region"), QStringLiteral("CN")},
            {QStringLiteral("game_build"), QStringLiteral("2026.10.06.0000.0000")},
            {QStringLiteral("last_error_code"), QStringLiteral("ERR_INTERNAL")},
            {QStringLiteral("path_recovery"), QJsonObject{{QStringLiteral("state"), QStringLiteral("RECOVERING")}}},
            {QStringLiteral("calibration"), QJsonObject{{QStringLiteral("state"), QStringLiteral("OBSERVING")},
                                                        {QStringLiteral("game_build"), QStringLiteral("2026.10.06.0000.0000")}}}};
        shell.controller->recording()->observeCapture(recovering.toVariantMap());
        QVERIFY(shell.controller->recording()->recovering());
        QCOMPARE(badge(), QString::fromUtf8("自动寻找网络路径"));

        shell.controller->recording()->setUserObservation(true);
        QTRY_COMPARE(shell.controller->recording()->state(), QStringLiteral("observing"));
        QCOMPARE(badge(), QString::fromUtf8("采证中"));
        shell.controller->recording()->setUserObservation(false);
    }

    // 审查 OK-9：职能占比的圆环曾只在深浅色切换时重画，换界面风格后仍是旧配色。
    // 现在分段的颜色随数据绑定：换风格后图例色块是新配色，圆环分段按同一颜色重画。
    void theJobDonutRepaintsWhenTheStyleChanges()
    {
        Shell shell;
        shell.settings.setUiStyle(QStringLiteral("classic"));
        shell.backend.answers.insert(QStringLiteral("GetJobStats"), QJsonObject{
            {QStringLiteral("items"), QJsonArray{QJsonObject{
                {QStringLiteral("job_id"), 19}, {QStringLiteral("job_name"), QString::fromUtf8("骑士")},
                {QStringLiteral("attempt_count"), 3}, {QStringLiteral("completed_count"), 3}}}},
            {QStringLiteral("distinct_count"), 1},
            {QStringLiteral("page_info"), QJsonObject{{QStringLiteral("page"), 1},
                {QStringLiteral("page_size"), 200}, {QStringLiteral("total"), 1}}}});
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        shell.controller->navigate(3);
        shell.controller->jobs()->reload();
        auto *donut = shell.item(QStringLiteral("jobsDonut"));
        QVERIFY(donut);
        QTRY_VERIFY(donut->isVisible());
        const auto tone = [&](const char *name, const char *property) {
            auto *found = findVisualItem(donut, QString::fromLatin1(name));
            return found ? found->property(property).value<QColor>() : QColor();
        };
        QTRY_VERIFY(tone("shareDonutSwatch0", "color").isValid());
        const QColor classic = tone("shareDonutSwatch0", "color");
        QCOMPARE(tone("shareDonutSegment0", "tone"), classic);

        shell.settings.setUiStyle(QStringLiteral("eorzea"));
        QTRY_VERIFY_WITH_TIMEOUT(tone("shareDonutSwatch0", "color").isValid()
                                 && tone("shareDonutSwatch0", "color") != classic, 2000);
        QTRY_COMPARE(tone("shareDonutSegment0", "tone"), tone("shareDonutSwatch0", "color"));
    }

    // The explanation is an ordinary information window opened from 设置 · 关于:
    // no switch to tick, nothing to confirm, one 关闭. The tab no longer reports a
    // confirmation either.
    void theExplanationIsAnInformationWindowInTheAboutTab()
    {
        Shell shell;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QVERIFY(shell.openSettingsTab(QStringLiteral("about")));
        QTRY_VERIFY(shell.item(QStringLiteral("aboutExplanationButton"))
                    && shell.item(QStringLiteral("aboutExplanationButton"))->isVisible());
        const QString about = shell.visibleTexts().join(QLatin1Char('\n'));
        QVERIFY2(!about.contains(QString::fromUtf8("首次运行说明")), qPrintable(about));
        QVERIFY2(!about.contains(QString::fromUtf8("已确认 ·")), qPrintable(about));
        QVERIFY2(!about.contains(QString::fromUtf8("未确认")), qPrintable(about));

        QVERIFY(shell.click(QStringLiteral("aboutExplanationButton")));
        QObject *explanation = shell.named(QStringLiteral("disclosureDialog"));
        QVERIFY(explanation);
        QTRY_VERIFY(explanation->property("visible").toBool());
        const QString window = shell.visibleTexts().join(QLatin1Char('\n'));
        QVERIFY2(window.contains(QString::fromUtf8("这个软件做什么、不做什么")), qPrintable(window));
        QVERIFY2(!window.contains(QString::fromUtf8("我已阅读并理解")), qPrintable(window));
        QVERIFY2(!window.contains(QString::fromUtf8("我已了解")), qPrintable(window));
        QVERIFY2(!window.contains(QString::fromUtf8("请先读完")), qPrintable(window));
        // It names the place it is opened from, not one that does not exist.
        QVERIFY2(window.contains(QString::fromUtf8("「设置 → 关于」中点「查看软件说明」")), qPrintable(window));
        QVERIFY2(!window.contains(QString::fromUtf8("设置 → 隐私与边界")), qPrintable(window));
        QQuickItem *close = shell.item(QStringLiteral("disclosureCloseButton"));
        QVERIFY(close);
        QVERIFY(close->property("text").toString().isEmpty());
        QCOMPARE(close->property("iconName").toString(), QStringLiteral("x"));
        auto *content = explanation->property("contentItem").value<QQuickItem *>();
        QVERIFY(content);
        const QRectF closeRect = close->mapRectToItem(content, close->boundingRect());
        QVERIFY(qAbs(closeRect.top()) < 1);
        QVERIFY(qAbs(closeRect.right() - content->width()) < 1);
        QVERIFY(close->isEnabled());
        QVERIFY(shell.click(QStringLiteral("disclosureCloseButton")));
        QTRY_VERIFY(!explanation->property("visible").toBool());
        QVERIFY(shell.click(QStringLiteral("aboutExplanationButton")));
        QTRY_VERIFY(explanation->property("visible").toBool());
        QTest::keyClick(shell.window(), Qt::Key_Tab);
        for (int step = 0; step < 20 && !close->hasActiveFocus(); ++step)
            QTest::keyClick(shell.window(), Qt::Key_Tab);
        QTRY_VERIFY(close->hasActiveFocus());
        QTest::keyClick(shell.window(), Qt::Key_Return);
        QTRY_VERIFY(!explanation->property("visible").toBool());
        QVERIFY(shell.click(QStringLiteral("aboutExplanationButton")));
        QTRY_VERIFY(explanation->property("visible").toBool());
        QTest::keyClick(shell.window(), Qt::Key_Escape);
        QTRY_VERIFY(!explanation->property("visible").toBool());
    }

    // 审查 OK-8：关于页把 C# 枚举名 FfxivTcp 与决策编号 DEC-OODLE-01 直接给玩家看。
    void theAboutTabNamesTheOodleModeInWords()
    {
        Shell shell;
        shell.backend.answers.insert(QStringLiteral("GetStatus"),
                                     QJsonObject{{QStringLiteral("oodle_mode"), QStringLiteral("FfxivTcp")},
                                                 {QStringLiteral("reads_game_executable"), true}});
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QTRY_COMPARE(shell.controller->oodleMode(), QStringLiteral("FfxivTcp"));
        QVERIFY(shell.openSettingsTab(QStringLiteral("about")));
        QTRY_VERIFY(shell.item(QStringLiteral("readsGameExecutableTile"))
                    && shell.item(QStringLiteral("readsGameExecutableTile"))->isVisible());
        const QString page = shell.visibleTexts().join(QLatin1Char('\n'));
        QVERIFY2(!page.contains(QStringLiteral("FfxivTcp")), qPrintable(page));
        QVERIFY2(!page.contains(QStringLiteral("DEC-OODLE")), qPrintable(page));
        QVERIFY2(page.contains(QString::fromUtf8("游戏自带的解压函数")), qPrintable(page));
    }

    // The fact tiles' small labels are quieter by colour in the gilded styles, never faded:
    // text at rest keeps full opacity (audit 2026-12-06, S3-1).
    void theAboutTabFadesNoTextInTheGildedStyles()
    {
        Shell shell;
        shell.settings.setUiStyle(QStringLiteral("eorzea"));
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QVERIFY(shell.openSettingsTab(QStringLiteral("about")));
        QTRY_VERIFY(shell.item(QStringLiteral("readsGameExecutableTile"))
                    && shell.item(QStringLiteral("readsGameExecutableTile"))->isVisible());
        QStringList faded;
        int texts = 0;
        const auto visit = [&](const auto &self, QQuickItem *item) -> void {
            if (item->inherits("QQuickText") && item->isVisible()) {
                ++texts;
                if (item->opacity() < 1.0)
                    faded.append(item->property("text").toString());
            }
            const auto children = item->childItems();
            for (auto *child : children)
                self(self, child);
        };
        visit(visit, shell.item(QStringLiteral("readsGameExecutableTile")));
        QVERIFY(texts >= 2); // the label and the value
        QVERIFY2(faded.isEmpty(), qPrintable(faded.join(QLatin1Char('\n'))));
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(ShellDialog)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    // 离屏平台不枚举 Windows 字体；显式加载系统中文字体用于长正文截图验收。
    mrtest::useWindowsFonts({"Fonts/msyh.ttc"});
    ShellDialogTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ShellDialogTests.moc"
