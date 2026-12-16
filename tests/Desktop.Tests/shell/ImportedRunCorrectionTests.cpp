// EditRunDialog's corrections of imported runs: the progress preview and the 修正 sent for runs
// whose facts are incomplete or still pending review, and how confirming their result counts. The
// rest of the dialog is EditRunDialogBindingTests.cpp.

#include "DesktopTestRunner.h"
#include "EditRunDialogBindingRuns.h"
#include "EditRunDialogFixture.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "DutyCatalog.h"
#include "JobCatalog.h"
#include "NoteImageStore.h"
#include <initializer_list>

#include <QDateTime>
#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QQuickItem>
#include <QQuickStyle>
#include <QScopeGuard>
#include <QSet>
#include <QSignalSpy>
#include <QTest>
#include <QTemporaryDir>
#include <QTranslator>
#include <QVariantList>
#include <QVariantMap>

namespace {

QVariantMap incompleteImportedRun(const QString &result = QStringLiteral("UNKNOWN"))
{
    auto value = run(QStringLiteral("91d54163-c7af-4cb9-aeb2-7da4bcd1c37a"), 70, 19, result);
    const auto null = QVariant::fromValue(nullptr);
    for (const auto *key : {"matched_at_utc", "entered_at_utc", "ended_at_utc", "duration_ms"})
        value.insert(QString::fromLatin1(key), null);
    value.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
    value.insert(QStringLiteral("pending_review"), true);
    value.insert(QStringLiteral("import_metadata"), QVariantMap{{QStringLiteral("incomplete"), true}});
    value.insert(QStringLiteral("duty_name"), QStringLiteral("伊库拉尔堡垒"));
    value.insert(QStringLiteral("job_name"), QStringLiteral("骑士"));
    return value;
}

} // namespace

namespace {
class ImportedRunCorrectionTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
    }

    void progressPreviewCountsOnlyCompletedContributingRuns()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(fixture.openForRun(run(QStringLiteral("cancelled"), 70, 19,
                                       QStringLiteral("CANCELLED_BEFORE_ENTRY"))));
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 0);
        QVERIFY(fixture.dialog()->property("progressExplanation").toString().contains(QStringLiteral("进本前取消")));
        QVERIFY(fixture.item(QStringLiteral("markCompletedButton"))->isVisible());
        QCOMPARE(fixture.item(QStringLiteral("markCompletedButton"))->property("text").toString(),
                 QStringLiteral("已通关，计入进度"));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "markCompleted"));
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 1);
        QVERIFY(!fixture.item(QStringLiteral("markCompletedButton"))->isVisible());
        QCOMPARE(fixture.item(QStringLiteral("progressPreview"))->property("text").toString(),
                 QStringLiteral("保存后，成就进度 +1"));
        // The goal switch is the player's way to take it back.
        QVERIFY(fixture.click(QStringLiteral("goalToggle")));
        QVERIFY(!fixture.dialog()->property("contributesToGoal").toBool());
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 0);

        QVERIFY(fixture.openForRun(run(QStringLiteral("completed"), 70, 19,
                                       QStringLiteral("COMPLETED"))));
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 0);
        fixture.dialog()->setProperty("contributesToGoal", false);
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), -1);

        auto deleted = run(QStringLiteral("deleted"), 70, 19, QStringLiteral("COMPLETED"));
        deleted.insert(QStringLiteral("soft_deleted"), true);
        QVERIFY(fixture.openForRun(deleted));
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 0);
        QVERIFY(fixture.dialog()->property("progressExplanation").toString().contains(QStringLiteral("先恢复")));

        // A record assigned to no character counts for nobody, before and after (audit L1-1).
        auto unassigned = run(QStringLiteral("unassigned"), 70, 19, QStringLiteral("CANCELLED_BEFORE_ENTRY"));
        unassigned.insert(QStringLiteral("profile_id"), QVariant::fromValue(nullptr));
        QVERIFY(fixture.openForRun(unassigned));
        // Neither the button nor the switch promises progress for it (audit 2026-11-20 L1-1).
        QCOMPARE(fixture.item(QStringLiteral("markCompletedButton"))->property("text").toString(),
                 QStringLiteral("已通关"));
        QVERIFY(fixture.item(QStringLiteral("goalToggleCaption"))->property("text").toString()
                    .contains(QStringLiteral("还没有分配角色")));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "markCompleted"));
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 0);
        QVERIFY(fixture.dialog()->property("progressExplanation").toString().contains(QStringLiteral("还没有分配角色")));
        auto unassignedDone = run(QStringLiteral("unassigned-done"), 70, 19, QStringLiteral("COMPLETED"));
        unassignedDone.insert(QStringLiteral("profile_id"), QVariant::fromValue(nullptr));
        QVERIFY(fixture.openForRun(unassignedDone));
        fixture.dialog()->setProperty("contributesToGoal", false);
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 0);
    }

    void importedNoteOnlyEditsRetainUnknownFactsAndReview_data()
    {
        QTest::addColumn<QString>("result");
        QTest::addColumn<bool>("hasTimes");
        QTest::newRow("unknown-no-times") << QStringLiteral("UNKNOWN") << false;
        QTest::newRow("default-completed-no-times") << QStringLiteral("COMPLETED") << false;
        QTest::newRow("completed-pending-with-times") << QStringLiteral("COMPLETED") << true;
    }

    void importedNoteOnlyEditsRetainUnknownFactsAndReview()
    {
        QFETCH(QString, result);
        QFETCH(bool, hasTimes);
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = incompleteImportedRun(result);
        if (hasTimes) {
            const auto timed = run(QStringLiteral("unused"), 70, 19, result);
            for (const auto *key : {"matched_at_utc", "entered_at_utc", "ended_at_utc"})
                value.insert(QString::fromLatin1(key), timed.value(QString::fromLatin1(key)));
            value.insert(QStringLiteral("duration_ms"), 1120422);
        }
        QVERIFY(fixture.openForRun(value));
        fixture.dialog()->setProperty("noteText", QStringLiteral("仅补充备注，时间仍不详"));
        const auto changes = fixture.submitCorrection();
        QCOMPARE(fixture.dialog()->property("errorCode").toString(), QString());
        QVERIFY(!changes.isEmpty());
        QCOMPARE(changes.keys(), QStringList{QStringLiteral("note")});
        QCOMPARE(changes.value(QStringLiteral("note")).toString(), QStringLiteral("仅补充备注，时间仍不详"));
        QVERIFY(!fixture.dialog()->property("confirmsImportedFacts").toBool());
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 0);
        QCOMPARE(qmlMap(fixture.dialog()->property("runData")), value);
    }

    void anIncompleteImportCanSaveAnImageWithoutCreatingACorrection()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        mr::NoteImageStore images(root.path());
        EditRunDialogFixture fixture;
        fixture.imageStore = &images;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        const auto value = incompleteImportedRun();
        QVERIFY(fixture.openForRun(value));
        QImage image(24, 18, QImage::Format_RGB32);
        image.fill(Qt::blue);
        const auto file = root.filePath(QStringLiteral("synthetic.png"));
        QVERIFY(image.save(file));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "stageNoteImage", Q_ARG(QVariant, file)));
        QVERIFY(fixture.dialog()->property("imagesDirty").toBool());
        QSignalSpy corrections(fixture.dialog(), SIGNAL(correctRequested(QVariant,QString)));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(fixture.dialog()->property("errorCode").toString(), QString());
        QCOMPARE(corrections.count(), 0);
        QCOMPARE(images.imagesFor(value.value(QStringLiteral("run_id")).toString()).size(), 1);
        QVERIFY(!fixture.dialog()->property("imagesDirty").toBool());
        QVERIFY(!fixture.dialog()->property("visible").toBool());
        QCOMPARE(qmlMap(fixture.dialog()->property("runData")), value);
    }

    void importedProgressPreviewUsesMentorQualification_data()
    {
        QTest::addColumn<bool>("hasFlag");
        QTest::addColumn<bool>("confirmed");
        QTest::addColumn<bool>("hasRoulette");
        QTest::addColumn<bool>("eligible");
        QTest::newRow("unconfirmed-import") << true << false << false << false;
        QTest::newRow("identified-roulette") << true << false << true << true;
        QTest::newRow("confirmed-import") << true << true << false << true;
        QTest::newRow("legacy-projection") << false << false << false << true;
    }

    void importedProgressPreviewUsesMentorQualification()
    {
        QFETCH(bool, hasFlag);
        QFETCH(bool, confirmed);
        QFETCH(bool, hasRoulette);
        QFETCH(bool, eligible);
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        const auto metadata = [hasFlag, confirmed](bool incomplete) {
            QVariantMap value{{QStringLiteral("incomplete"), incomplete}};
            if (hasFlag) value.insert(QStringLiteral("mentor_confirmed"), confirmed);
            return value;
        };
        auto settled = run(QStringLiteral("settled-import-qualification"), 70, 19, QStringLiteral("COMPLETED"));
        settled.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
        settled.insert(QStringLiteral("pending_review"), false);
        settled.insert(QStringLiteral("import_metadata"), metadata(false));
        settled.insert(QStringLiteral("mentor_roulette_id"), hasRoulette ? QVariant(9) : QVariant::fromValue(nullptr));
        QVERIFY(fixture.openForRun(settled));
        QCOMPARE(fixture.dialog()->property("countedBefore").toBool(), eligible);
        QCOMPARE(fixture.dialog()->property("countsAfterSave").toBool(), eligible);
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 0);
        fixture.dialog()->setProperty("contributesToGoal", false);
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), eligible ? -1 : 0);

        auto pending = incompleteImportedRun(QStringLiteral("COMPLETED"));
        pending.insert(QStringLiteral("import_metadata"), metadata(true));
        pending.insert(QStringLiteral("mentor_roulette_id"), settled.value(QStringLiteral("mentor_roulette_id")));
        QVERIFY(fixture.openForRun(pending));
        for (const char *key : {"matchedDate", "enteredDate", "endedDate"})
            fixture.dialog()->setProperty(key, QStringLiteral("2026-10-09"));
        fixture.dialog()->setProperty("matchedTime", QStringLiteral("09:00:00"));
        fixture.dialog()->setProperty("enteredTime", QStringLiteral("09:02:00"));
        fixture.dialog()->setProperty("endedTime", QStringLiteral("09:30:00"));
        QVERIFY(fixture.dialog()->property("confirmsImportedFacts").toBool());
        QCOMPARE(fixture.dialog()->property("countsAfterSave").toBool(), eligible);
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), eligible ? 1 : 0);
        if (!eligible)
            QVERIFY(fixture.dialog()->property("progressExplanation").toString().contains(QStringLiteral("还未确认是指导者任务")));
        const auto changes = fixture.submitCorrection();
        QVERIFY(!changes.isEmpty());
        QCOMPARE(changes.value(QStringLiteral("result")).toString(), QStringLiteral("COMPLETED"));
        QVERIFY(!changes.contains(QStringLiteral("import_metadata")));
    }

    void incompleteImportStillRejectsInvalidTimesAndResultConfirmation_data()
    {
        QTest::addColumn<QVariantMap>("edits");
        QTest::addColumn<QString>("code");
        QTest::newRow("invalid-match-date") << QVariantMap{{"matchedDate", "2026-02-30"}, {"matchedTime", "09:00:00"}} << QStringLiteral("ERR_BAD_REQUEST");
        QTest::newRow("invalid-match-time") << QVariantMap{{"matchedDate", "2026-10-09"}, {"matchedTime", "not-a-time"}} << QStringLiteral("ERR_BAD_REQUEST");
        QTest::newRow("invalid-entry-date") << QVariantMap{{"enteredDate", "2026-02-30"}, {"enteredTime", "09:00:00"}} << QStringLiteral("ERR_BAD_REQUEST");
        QTest::newRow("invalid-entry-time") << QVariantMap{{"enteredDate", "2026-10-09"}, {"enteredTime", "25:00:00"}} << QStringLiteral("ERR_BAD_REQUEST");
        QTest::newRow("invalid-end-date") << QVariantMap{{"endedDate", "2026-02-30"}, {"endedTime", "10:00:00"}} << QStringLiteral("ERR_BAD_REQUEST");
        QTest::newRow("invalid-end-time") << QVariantMap{{"endedDate", "2026-10-09"}, {"endedTime", "10:99:00"}} << QStringLiteral("ERR_BAD_REQUEST");
        QTest::newRow("entry-before-match") << QVariantMap{{"matchedDate", "2026-10-09"}, {"matchedTime", "10:00:00"}, {"enteredDate", "2026-10-09"}, {"enteredTime", "09:00:00"}} << QStringLiteral("ERR_TIME_ORDER");
        QTest::newRow("end-before-entry") << QVariantMap{{"enteredDate", "2026-10-09"}, {"enteredTime", "10:00:00"}, {"endedDate", "2026-10-09"}, {"endedTime", "09:00:00"}} << QStringLiteral("ERR_NEGATIVE_DURATION");
        QTest::newRow("end-before-match") << QVariantMap{{"matchedDate", "2026-10-09"}, {"matchedTime", "10:00:00"}, {"endedDate", "2026-10-09"}, {"endedTime", "09:00:00"}} << QStringLiteral("ERR_TIME_ORDER");
    }

    void incompleteImportStillRejectsInvalidTimesAndResultConfirmation()
    {
        QFETCH(QVariantMap, edits);
        QFETCH(QString, code);
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(fixture.openForRun(incompleteImportedRun()));
        for (auto it = edits.cbegin(); it != edits.cend(); ++it)
            fixture.dialog()->setProperty(it.key().toLatin1().constData(), it.value());
        fixture.dialog()->setProperty("noteText", QStringLiteral("不能掩盖非法时间"));
        QSignalSpy corrections(fixture.dialog(), SIGNAL(correctRequested(QVariant,QString)));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 0);
        QCOMPARE(fixture.dialog()->property("errorCode").toString(), code);
        QVERIFY(!fixture.dialog()->property("submitting").toBool());
    }

    void incompleteImportContextDoesNotRelaxOtherRunSources_data()
    {
        QTest::addColumn<QString>("source");
        QTest::addColumn<bool>("metadata");
        QTest::newRow("automatic") << QStringLiteral("AUTO_NETWORK") << false;
        QTest::newRow("manual") << QStringLiteral("MANUAL") << false;
    }

    void incompleteImportContextDoesNotRelaxOtherRunSources()
    {
        QFETCH(QString, source);
        QFETCH(bool, metadata);
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = incompleteImportedRun();
        value.insert(QStringLiteral("source"), source);
        if (!metadata)
            value.remove(QStringLiteral("import_metadata"));
        QVERIFY(fixture.openForRun(value));
        fixture.dialog()->setProperty("noteText", QStringLiteral("备注"));
        QSignalSpy corrections(fixture.dialog(), SIGNAL(correctRequested(QVariant,QString)));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 0);
        QCOMPARE(fixture.dialog()->property("errorCode").toString(), QStringLiteral("ERR_BAD_REQUEST"));
    }

    void reviewedImportedCompletionCountsWhileTimeGapsRemainInformational()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = incompleteImportedRun(QStringLiteral("COMPLETED"));
        value.insert(QStringLiteral("pending_review"), false);
        value.insert(QStringLiteral("import_metadata"), QVariantMap{{QStringLiteral("incomplete"), true}, {QStringLiteral("mentor_confirmed"), true}});
        QVERIFY(fixture.openForRun(value));
        QVERIFY(fixture.dialog()->property("countedBefore").toBool());
        QVERIFY(fixture.dialog()->property("countsAfterSave").toBool());
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 0);
        fixture.dialog()->setProperty("noteText", QStringLiteral("已核对通关，时间不详"));
        const auto changes = fixture.submitCorrection();
        QVERIFY(!changes.isEmpty());
        QCOMPARE(changes.keys(), QStringList{QStringLiteral("note")});
        QVERIFY(!fixture.dialog()->property("confirmsImportedFacts").toBool());
    }

    void reselectingTheDefaultImportedResultConfirmsWithoutInventingTimes()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(fixture.openForRun(incompleteImportedRun(QStringLiteral("COMPLETED"))));
        QVERIFY(fixture.click(QStringLiteral("resultPick_COMPLETED")));
        QVERIFY(fixture.dialog()->property("importedResultSelected").toBool());
        const auto changes = fixture.submitCorrection();
        QVERIFY(!changes.isEmpty());
        QCOMPARE(fixture.dialog()->property("errorCode").toString(), QString());
        QCOMPARE(changes.keys(), QStringList{QStringLiteral("result")});
        QVERIFY(fixture.dialog()->property("countsAfterSave").toBool());
    }

    void reselectingCompletePendingImportedResultConfirmsWithoutFieldChanges_data()
    {
        QTest::addColumn<bool>("selectResult");
        QTest::addColumn<bool>("attachImage");
        QTest::newRow("unchanged") << false << false;
        QTest::newRow("explicit-confirmation") << true << false;
        QTest::newRow("confirmation-with-image") << true << true;
    }

    void reselectingCompletePendingImportedResultConfirmsWithoutFieldChanges()
    {
        QFETCH(bool, selectResult);
        QFETCH(bool, attachImage);
        QTemporaryDir imageRoot;
        QVERIFY(imageRoot.isValid());
        mr::NoteImageStore images(imageRoot.path());
        EditRunDialogFixture fixture;
        fixture.imageStore = &images;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("complete-pending-import"), 70, 19, QStringLiteral("COMPLETED"));
        value.insert(QStringLiteral("duration_ms"), 1120422);
        value.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
        value.insert(QStringLiteral("pending_review"), true);
        value.insert(QStringLiteral("import_metadata"), QVariantMap{{QStringLiteral("incomplete"), true}});
        QVERIFY(fixture.openForRun(value));
        if (selectResult)
            QVERIFY(fixture.click(QStringLiteral("resultPick_COMPLETED")));
        if (attachImage) {
            QImage image(24, 18, QImage::Format_RGB32);
            image.fill(Qt::blue);
            const auto file = imageRoot.filePath(QStringLiteral("confirmation.png"));
            QVERIFY(image.save(file));
            QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "stageNoteImage", Q_ARG(QVariant, file)));
            QVERIFY(fixture.dialog()->property("imagesDirty").toBool());
        }
        QCOMPARE(fixture.dialog()->property("confirmsImportedFacts").toBool(), selectResult);
        QSignalSpy corrections(fixture.dialog(), SIGNAL(correctRequested(QVariant,QString)));
        if (selectResult) {
            QVERIFY(fixture.goToStep(3));
            QVERIFY(fixture.click(QStringLiteral("saveRunButton")));
        } else {
            QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        }
        QCOMPARE(corrections.count(), selectResult ? 1 : 0);
        if (selectResult) {
            const auto changes = qmlMap(corrections.at(0).at(0));
            QCOMPARE(changes.size(), 1);
            QCOMPARE(changes.value(QStringLiteral("result")).toString(), QStringLiteral("COMPLETED"));
            QVERIFY(fixture.dialog()->property("errorCode").toString().isEmpty());
        } else {
            QCOMPARE(fixture.dialog()->property("errorCode").toString(), QStringLiteral("ERR_NO_CHANGES"));
        }
    }

    void explicitlyConfirmingEstimatedImportedResultMatchesProgress_data()
    {
        QTest::addColumn<QString>("originalResult");
        QTest::newRow("unknown-to-completed") << QStringLiteral("UNKNOWN");
        QTest::newRow("reselect-completed") << QStringLiteral("COMPLETED");
    }

    void explicitlyConfirmingEstimatedImportedResultMatchesProgress()
    {
        QFETCH(QString, originalResult);
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("explicit-estimated-import"), 70, 19, originalResult);
        value.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
        value.insert(QStringLiteral("pending_review"), true);
        value.insert(QStringLiteral("import_metadata"), QVariantMap{{QStringLiteral("incomplete"), true},
                                                                  {QStringLiteral("mentor_confirmed"), true}});
        value.insert(QStringLiteral("entered_at_utc"), QVariant::fromValue(nullptr));
        value.insert(QStringLiteral("duration_ms"), QVariant::fromValue(nullptr));
        QVERIFY(fixture.openForRun(value));
        QVERIFY(fixture.click(QStringLiteral("resultPick_COMPLETED")));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "estimateEntryFromMatch"));
        QVERIFY(fixture.dialog()->property("estimatedEntry").toBool());
        QVERIFY(fixture.dialog()->property("confirmsImportedFacts").toBool());
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 1);
        const auto changes = fixture.submitCorrection();
        QVERIFY(!changes.isEmpty());
        QCOMPARE(changes.value(QStringLiteral("result")).toString(), QStringLiteral("COMPLETED"));
        QCOMPARE(changes.value(QStringLiteral("entered_at_utc")), value.value(QStringLiteral("matched_at_utc")));
        QVERIFY(changes.contains(QStringLiteral("duration_ms")));
        QVERIFY(changes.value(QStringLiteral("duration_ms")).isNull());
    }

    void completingImportedFactsConfirmsTheExistingOutcome_data()
    {
        QTest::addColumn<QString>("source");
        QTest::addColumn<bool>("incomplete");
        QTest::addColumn<bool>("pendingReview");
        QTest::addColumn<bool>("confirmResult");
        QTest::newRow("incomplete-import") << QStringLiteral("IMPORT") << true << true << true;
        QTest::newRow("incomplete-without-pending") << QStringLiteral("IMPORT") << true << false << false;
        QTest::newRow("pending-only-import") << QStringLiteral("IMPORT") << false << true << true;
        QTest::newRow("settled-import") << QStringLiteral("IMPORT") << false << false << false;
        QTest::newRow("automatic-time-correction") << QStringLiteral("AUTO_NETWORK") << false << true << false;
        QTest::newRow("manual-time-correction") << QStringLiteral("MANUAL") << false << true << false;
    }

    void completingImportedFactsConfirmsTheExistingOutcome()
    {
        QFETCH(QString, source);
        QFETCH(bool, incomplete);
        QFETCH(bool, pendingReview);
        QFETCH(bool, confirmResult);
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("complete-import-facts"), 70, 19, QStringLiteral("COMPLETED"));
        value.insert(QStringLiteral("source"), source);
        value.insert(QStringLiteral("pending_review"), pendingReview);
        value.insert(QStringLiteral("duration_ms"), 1120422);
        if (source == QStringLiteral("IMPORT"))
            value.insert(QStringLiteral("import_metadata"), QVariantMap{{QStringLiteral("incomplete"), incomplete}});
        if (incomplete) {
            value.insert(QStringLiteral("matched_at_utc"), QVariant());
            value.insert(QStringLiteral("entered_at_utc"), QVariant());
            value.insert(QStringLiteral("ended_at_utc"), QVariant());
            value.insert(QStringLiteral("duration_ms"), QVariant());
        }
        QVERIFY(fixture.openForRun(value));
        if (incomplete) {
            QCOMPARE(fixture.dialog()->property("countedBefore").toBool(), !pendingReview);
            QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 0);
            QVERIFY(fixture.dialog()->property("progressExplanation").toString().contains(pendingReview ? QStringLiteral("未知游戏时间") : QStringLiteral("已经计入")));
        }
        const auto matched = QDateTime::fromString(QStringLiteral("2026-09-04T12:39:05.125Z"), Qt::ISODateWithMs).toLocalTime();
        const auto entered = matched.addSecs(120);
        const auto ended = entered.addSecs(1200);
        fixture.dialog()->setProperty("matchedDate", matched.toString(QStringLiteral("yyyy-MM-dd")));
        fixture.dialog()->setProperty("matchedTime", matched.toString(QStringLiteral("HH:mm:ss.zzz")));
        fixture.dialog()->setProperty("enteredDate", entered.toString(QStringLiteral("yyyy-MM-dd")));
        fixture.dialog()->setProperty("enteredTime", entered.toString(QStringLiteral("HH:mm:ss.zzz")));
        fixture.dialog()->setProperty("endedDate", ended.toString(QStringLiteral("yyyy-MM-dd")));
        fixture.dialog()->setProperty("endedTime", ended.toString(QStringLiteral("HH:mm:ss.zzz")));
        if (confirmResult) {
            QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 1);
            QCOMPARE(fixture.dialog()->property("progressTitle").toString(), QStringLiteral("保存后，成就进度 +1"));
        }
        const auto changes = fixture.submitCorrection();
        QVERIFY(!changes.isEmpty());
        QCOMPARE(changes.contains(QStringLiteral("result")), confirmResult);
        if (confirmResult)
            QCOMPARE(changes.value(QStringLiteral("result")).toString(), value.value(QStringLiteral("result")).toString());
        QVERIFY(changes.contains(QStringLiteral("entered_at_utc")));
        QVERIFY(changes.contains(QStringLiteral("ended_at_utc")));
        QCOMPARE(changes.value(QStringLiteral("duration_ms")).toLongLong(), 1200000);
        QVERIFY(!changes.contains(QStringLiteral("pending_review")));
    }

    void estimatedImportedTimesDoNotConfirmTheDefaultOutcome()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("estimated-import-facts"), 70, 19, QStringLiteral("COMPLETED"));
        value.insert(QStringLiteral("source"), QStringLiteral("IMPORT"));
        value.insert(QStringLiteral("pending_review"), true);
        value.insert(QStringLiteral("import_metadata"), QVariantMap{{QStringLiteral("incomplete"), true}});
        value.insert(QStringLiteral("entered_at_utc"), QVariant());
        value.insert(QStringLiteral("duration_ms"), QVariant());
        QVERIFY(fixture.openForRun(value));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "estimateEntryFromMatch"));
        QCOMPARE(fixture.dialog()->property("progressDelta").toInt(), 0);
        const auto changes = fixture.submitCorrection();
        QVERIFY(!changes.isEmpty());
        QVERIFY(!changes.contains(QStringLiteral("result")));
        QVERIFY(changes.value(QStringLiteral("duration_ms")).isNull());
    }

};
} // namespace

MR_DESKTOP_TEST_SUITE(ImportedRunCorrection)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    ImportedRunCorrectionTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ImportedRunCorrectionTests.moc"