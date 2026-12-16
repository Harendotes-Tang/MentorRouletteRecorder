// ReflectionDialog beside HistoryPage on source QML: what confirming a result and 保存 write and in
// which order (the reflection first, then the result with a job that was missing), what a refusal
// keeps for a retry, and what a save that is out locks. Split from HistoryPageTests.cpp.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "TestFonts.h"
#include "WorkflowSceneFixture.h"
#include "AppController.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTest>

namespace {
class ReflectionDialogSaveTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void reflectionFailurePreservesTextAndDoesNotConfirmResult();
    void resultFailureAfterSavedReflectionCanBeRetried();
    void aLiveRevisionCannotBypassResultConflictChecks();
    void resultWithoutTextNeedsNoReflectionWrite();
    void missingJobIsSavedWithTheResultAndRetainedAfterFailure();
    void completedRunCanSupplementJobWithoutAReflection();
    void supplementingJobAlsoKeepsAnExplicitReflectionClear();
    void pendingReflectionLocksEscapeAndRunSelection();
    void ordinaryReflectionSaveStillWaitsForItsReply();
    void unrelatedReflectionReplyDoesNotCloseAnIdleDialog();
};
} // namespace

void ReflectionDialogSaveTests::initTestCase()
{
    QVERIFY(mrtest::registerShippingQml());
}

void ReflectionDialogSaveTests::reflectionFailurePreservesTextAndDoesNotConfirmResult()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(fixture.openResult());
    QTRY_VERIFY(fixture.dialog()->property("visible").toBool());
    const QString overLimit(2100, QLatin1Char('x'));
    fixture.textArea()->setProperty("text", overLimit);
    QVERIFY(fixture.resolve());
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("SetRunReflection")), 1);
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("CorrectRun")), 0);
    QVERIFY(fixture.backend.finish(QStringLiteral("SetRunReflection"), false));
    QVERIFY(fixture.dialog()->property("visible").toBool());
    QVERIFY(!fixture.dialog()->property("busy").toBool());
    QVERIFY(!fixture.dialog()->property("errorText").toString().isEmpty());
    QCOMPARE(fixture.textArea()->property("text").toString(), overLimit);
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("CorrectRun")), 0);
    fixture.textArea()->setProperty("text", QStringLiteral("shortened reflection"));
    QVERIFY(fixture.resolve());
    QVERIFY(fixture.backend.finish(QStringLiteral("SetRunReflection"), true));
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("CorrectRun")), 1);
    QVERIFY(fixture.backend.finish(QStringLiteral("CorrectRun"), true));
    QTRY_VERIFY(!fixture.dialog()->property("visible").toBool());
}

void ReflectionDialogSaveTests::resultFailureAfterSavedReflectionCanBeRetried()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(fixture.openResult());
    QTRY_VERIFY(fixture.dialog()->property("visible").toBool());
    fixture.textArea()->setProperty("text", QStringLiteral("keep this reflection"));
    QVERIFY(fixture.resolve());
    QVERIFY(fixture.backend.finish(QStringLiteral("SetRunReflection"), true));
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("CorrectRun")), 1);
    QVERIFY(fixture.dialog()->property("visible").toBool());
    QVERIFY(fixture.backend.finish(QStringLiteral("CorrectRun"), false));
    QVERIFY(fixture.dialog()->property("visible").toBool());
    QVERIFY(!fixture.dialog()->property("busy").toBool());
    QCOMPARE(fixture.textArea()->property("text").toString(), QStringLiteral("keep this reflection"));
    QVERIFY(fixture.resolve());
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("CorrectRun")), 1);
    QVERIFY(fixture.backend.finish(QStringLiteral("SetRunReflection"), true));
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("CorrectRun")), 2);
    QVERIFY(fixture.backend.finish(QStringLiteral("CorrectRun"), true));
    QTRY_VERIFY(!fixture.dialog()->property("visible").toBool());
}

void ReflectionDialogSaveTests::aLiveRevisionCannotBypassResultConflictChecks()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    fixture.backend.holdTypes.append(QStringLiteral("GetRunRevisions"));
    QVERIFY(fixture.openResult());
    Q_EMIT fixture.controller.runRevisionChanged(QStringLiteral("fixture-run"), 2);
    QVERIFY(fixture.resolve());
    QCOMPARE(fixture.backend.pending.last().payload.value("expected_revision").toInt(), 1);
    const auto correction = fixture.backend.pending.takeLast();
    QCOMPARE(correction.type, QStringLiteral("CorrectRun"));
    correction.reply->fail("ERR_REVISION_CONFLICT", "changed elsewhere");
    QVERIFY(fixture.backend.release(QStringLiteral("GetRunRevisions"),
        {{"items", QJsonArray{QJsonObject{{"revision", 2},
            {"changes", QJsonArray{QJsonObject{{"field", "result"}}}}}}},
         {"page_info", QJsonObject{{"total", 2}}}}));
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("CorrectRun")), 1);
    QVERIFY(fixture.dialog()->property("visible").toBool());
    QVERIFY(!fixture.dialog()->property("busy").toBool());
    QVERIFY(!fixture.dialog()->property("errorText").toString().isEmpty());
    // Clicking again without inspecting a fresh record must remain subject
    // to the same conflict, rather than silently adopting the new revision.
    QVERIFY(fixture.resolve());
    QCOMPARE(fixture.backend.pending.last().payload.value("expected_revision").toInt(), 1);
}

void ReflectionDialogSaveTests::missingJobIsSavedWithTheResultAndRetainedAfterFailure()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(fixture.openResult());
    QVERIFY(fixture.dialog()->property("needsJob").toBool());
    fixture.dialog()->setProperty("jobIndex", 1);
    const int jobId = fixture.dialog()->property("selectedJobId").toInt();
    QVERIFY(jobId > 0);
    QVERIFY(fixture.resolve());
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("SetRunReflection")), 0);
    QCOMPARE(fixture.backend.pending.last().payload.value(QStringLiteral("changes")).toObject(),
             (QJsonObject{{QStringLiteral("result"), QStringLiteral("COMPLETED")},
                          {QStringLiteral("job_id"), jobId}}));
    QVERIFY(fixture.backend.finish(QStringLiteral("CorrectRun"), false));
    QVERIFY(fixture.dialog()->property("visible").toBool());
    QCOMPARE(fixture.dialog()->property("selectedJobId").toInt(), jobId);
    QVERIFY(fixture.resolve());
    QCOMPARE(fixture.backend.pending.last().payload.value(QStringLiteral("changes")).toObject()
                 .value(QStringLiteral("job_id")).toInt(), jobId);
    QVERIFY(fixture.backend.finish(QStringLiteral("CorrectRun"), true));
    QTRY_VERIFY(!fixture.dialog()->property("visible").toBool());

    auto known = run(QStringLiteral("known-job"));
    known.insert(QStringLiteral("job_id"), 24);
    QVERIFY(fixture.openResult(known));
    QVERIFY(!fixture.dialog()->property("needsJob").toBool());
    QCOMPARE(fixture.dialog()->property("selectedJobId").toInt(), 0);
    QVERIFY(fixture.openResult(run(QStringLiteral("another-run"))));
    QCOMPARE(fixture.dialog()->property("jobIndex").toInt(), 0);
}

void ReflectionDialogSaveTests::completedRunCanSupplementJobWithoutAReflection()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    auto value = run();
    value.insert(QStringLiteral("result"), QStringLiteral("COMPLETED"));
    value.insert(QStringLiteral("pending_review"), true);
    QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForRun",
                                     Q_ARG(QVariant, QVariant(value)),
                                     Q_ARG(QVariant, QVariant(QStringLiteral("刚刚完成")))));
    fixture.dialog()->setProperty("jobIndex", 1);
    auto *save = fixture.dialog()->findChild<QObject *>(QStringLiteral("saveReflectionButton"));
    QVERIFY(save);
    QVERIFY(QMetaObject::invokeMethod(save, "clicked"));
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("SetRunReflection")), 0);
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("CorrectRun")), 1);
    QVERIFY(fixture.backend.pending.last().payload.value(QStringLiteral("changes")).toObject()
                .value(QStringLiteral("job_id")).toInt() > 0);
    QCOMPARE(fixture.backend.pending.last().payload.value(QStringLiteral("changes")).toObject().size(), 1);
    QVERIFY(fixture.backend.finish(QStringLiteral("CorrectRun"), true));
    QTRY_VERIFY(!fixture.dialog()->property("visible").toBool());
}

void ReflectionDialogSaveTests::supplementingJobAlsoKeepsAnExplicitReflectionClear()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    auto value = run();
    value.insert(QStringLiteral("result"), QStringLiteral("COMPLETED"));
    value.insert(QStringLiteral("reflection"), QVariantMap{{QStringLiteral("text"), QStringLiteral("old note")}});
    QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForRun",
                                     Q_ARG(QVariant, QVariant(value)), Q_ARG(QVariant, QVariant(QString()))));
    fixture.dialog()->setProperty("jobIndex", 1);
    fixture.textArea()->setProperty("text", QString());
    auto *save = fixture.dialog()->findChild<QObject *>(QStringLiteral("saveReflectionButton"));
    QVERIFY(save);
    QVERIFY(QMetaObject::invokeMethod(save, "clicked"));
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("SetRunReflection")), 1);
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("CorrectRun")), 0);
    QVERIFY(fixture.backend.pending.last().payload.value(QStringLiteral("text")).toString().isEmpty());
    QVERIFY(fixture.backend.finish(QStringLiteral("SetRunReflection"), true));
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("CorrectRun")), 1);
    QVERIFY(fixture.backend.finish(QStringLiteral("CorrectRun"), true));
    QTRY_VERIFY(!fixture.dialog()->property("visible").toBool());
}

void ReflectionDialogSaveTests::resultWithoutTextNeedsNoReflectionWrite()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(fixture.openResult());
    QTRY_VERIFY(fixture.dialog()->property("visible").toBool());
    QVERIFY(fixture.resolve());
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("SetRunReflection")), 0);
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("CorrectRun")), 1);
    QVERIFY(fixture.backend.finish(QStringLiteral("CorrectRun"), true));
    QTRY_VERIFY(!fixture.dialog()->property("visible").toBool());
}

void ReflectionDialogSaveTests::pendingReflectionLocksEscapeAndRunSelection()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(fixture.openResult());
    QTRY_VERIFY(fixture.dialog()->property("opened").toBool());
    fixture.textArea()->setProperty("text", QStringLiteral("original input"));
    QVERIFY(fixture.resolve());
    QVERIFY(fixture.textArea()->property("readOnly").toBool());
    auto *window = qobject_cast<QQuickWindow *>(fixture.root.get());
    QVERIFY(window);
    QTest::keyClick(window, Qt::Key_Escape);
    QVERIFY(fixture.dialog()->property("visible").toBool());
    QVERIFY(fixture.openResult(run(QStringLiteral("other-run"))));
    QCOMPARE(fixture.dialog()->property("runId").toString(), QStringLiteral("fixture-run"));
    QCOMPARE(fixture.textArea()->property("text").toString(), QStringLiteral("original input"));
    QVERIFY(fixture.backend.finish(QStringLiteral("SetRunReflection"), false));
    QVERIFY(!fixture.textArea()->property("readOnly").toBool());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!fixture.dialog()->property("visible").toBool());
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("CorrectRun")), 0);
}

void ReflectionDialogSaveTests::ordinaryReflectionSaveStillWaitsForItsReply()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForRun",
                                     Q_ARG(QVariant, QVariant(run())), Q_ARG(QVariant, QVariant(QString()))));
    QTRY_VERIFY(fixture.dialog()->property("visible").toBool());
    fixture.textArea()->setProperty("text", QStringLiteral("ordinary reflection"));
    auto *button = fixture.dialog()->findChild<QObject *>(QStringLiteral("saveReflectionButton"));
    QVERIFY(button);
    QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
    QVERIFY(fixture.dialog()->property("submitting").toBool());
    QVERIFY(fixture.backend.finish(QStringLiteral("SetRunReflection"), false));
    QVERIFY(fixture.dialog()->property("visible").toBool());
    QCOMPARE(fixture.textArea()->property("text").toString(), QStringLiteral("ordinary reflection"));
    QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
    QVERIFY(fixture.backend.finish(QStringLiteral("SetRunReflection"), true));
    QTRY_VERIFY(!fixture.dialog()->property("visible").toBool());
    QCOMPARE(fixture.backend.counts.value(QStringLiteral("CorrectRun")), 0);
}

void ReflectionDialogSaveTests::unrelatedReflectionReplyDoesNotCloseAnIdleDialog()
{
    UiFixture fixture;
    QVERIFY2(fixture.create(), qPrintable(fixture.errors));
    QVERIFY(fixture.openResult());
    QTRY_VERIFY(fixture.dialog()->property("visible").toBool());
    fixture.textArea()->setProperty("text", QStringLiteral("unsent draft"));
    Q_EMIT fixture.controller.reflectionSaved(QStringLiteral("fixture-run"), false);
    Q_EMIT fixture.controller.reflectionFailed(QStringLiteral("ERR_BUSY"), QStringLiteral("unrelated refusal"));
    QVERIFY(fixture.dialog()->property("visible").toBool());
    QVERIFY(fixture.dialog()->property("errorText").toString().isEmpty());
    QCOMPARE(fixture.textArea()->property("text").toString(), QStringLiteral("unsent draft"));
}

MR_DESKTOP_TEST_SUITE(ReflectionDialogSave)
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
    ReflectionDialogSaveTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ReflectionDialogSaveTests.moc"
