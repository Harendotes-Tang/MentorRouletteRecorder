// EditRunDialog's entry and end times: the 估算进本 option and its note, measured and unknown
// durations, the correction reason, and how the day and the time fields follow the run. The rest of
// the dialog is EditRunDialogBindingTests.cpp.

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

/// The sentence 「估算进本」 adds to 备注, as EditRunDialog.qml writes it.
const QString &kEstimateNote()
{
    static const QString value = QStringLiteral("进本时间按匹配时间估算；实际耗时不详，不计入平均耗时。");
    return value;
}
const QString &kEstimateNoteEnglish()
{
    static const QString value = QStringLiteral("Entry time estimated from the match time; the real duration is unknown and is left out of the average.");
    return value;
}

/// An English interface for that one sentence, without the build's .qm files.
class EstimateNoteTranslator final : public QTranslator
{
public:
    QString translate(const char *context, const char *sourceText, const char *, int) const override
    {
        if (QByteArrayView(context) == "EditRunDialog" && QString::fromUtf8(sourceText) == kEstimateNote())
            return kEstimateNoteEnglish();
        return {};
    }
    bool isEmpty() const override { return false; }
};

} // namespace

namespace {
class EditRunTimeEntryTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
    }

    // 进本 and 结束 may both stay empty (docs/manual-correction.md §7): completing a
    // run that has no entry time submits as it is, with the duration unknown;
    // 「估算进本」 remains an optional way to fill the entry from the match.
    void completingAMissingEntrySubmitsWithoutATimeAndTheEstimateStaysOptional()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("missing-entry"), 70, 19,
                         QStringLiteral("CANCELLED_BEFORE_ENTRY"));
        value.insert(QStringLiteral("entered_at_utc"), QVariant());
        value.insert(QStringLiteral("duration_ms"), QVariant());
        value.insert(QStringLiteral("note"), QStringLiteral("保留原来的备注"));
        QVERIFY(fixture.openForRun(value));
        QSignalSpy corrections(fixture.dialog(), SIGNAL(correctRequested(QVariant,QString)));
        QVERIFY(corrections.isValid());
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "markCompleted"));
        QVERIFY(fixture.dialog()->property("enteredTime").toString().isEmpty());
        QVERIFY(fixture.dialog()->property("showTimeDetails").toBool());
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 1);
        QVERIFY(fixture.dialog()->property("errorCode").toString().isEmpty());
        const auto bare = qmlMap(corrections.at(0).at(0));
        QCOMPARE(bare.value(QStringLiteral("result")).toString(), QStringLiteral("COMPLETED"));
        QVERIFY(bare.value(QStringLiteral("entered_at_utc")).isNull());
        QVERIFY(bare.value(QStringLiteral("duration_ms")).isNull());
        QVERIFY(!bare.value(QStringLiteral("note")).toString().contains(QStringLiteral("估算")));

        // The estimate is still offered and still leaves the duration unknown.
        QVERIFY(fixture.openForRun(value));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "markCompleted"));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "goToStep", Q_ARG(QVariant, QVariant(3))));
        QCOMPARE(fixture.step(), 3);
        QVERIFY(fixture.click(QStringLiteral("estimateEntryButton")));
        QVERIFY(fixture.dialog()->property("estimatedEntry").toBool());
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 2);
        const auto changes = qmlMap(corrections.at(1).at(0));
        QCOMPARE(changes.value(QStringLiteral("result")).toString(), QStringLiteral("COMPLETED"));
        QCOMPARE(changes.value(QStringLiteral("entered_at_utc")).toString(),
                 value.value(QStringLiteral("matched_at_utc")).toString());
        QVERIFY(changes.contains(QStringLiteral("duration_ms")));
        QVERIFY(changes.value(QStringLiteral("duration_ms")).isNull());
        QVERIFY(changes.value(QStringLiteral("note")).toString().contains(QStringLiteral("保留原来的备注")));
        QVERIFY(changes.value(QStringLiteral("note")).toString().contains(QStringLiteral("估算")));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 2);

        QVERIFY(fixture.openForRun(value));
        QVERIFY(!fixture.dialog()->property("estimatedEntry").toBool());
        QVERIFY(fixture.dialog()->property("enteredTime").toString().isEmpty());
        QCOMPARE(fixture.step(), 1);
    }

    void creatingAnEstimatedRunSendsAnExplicitUnknownDuration()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        fixture.dialog()->setProperty("matchedDate", "2026-09-13");
        fixture.dialog()->setProperty("matchedTime", "20:00:00");
        fixture.dialog()->setProperty("endedDate", "2026-09-13");
        fixture.dialog()->setProperty("endedTime", "20:30:00");
        QSignalSpy creations(fixture.dialog(), SIGNAL(createRequested(QVariant,QString)));
        QVERIFY(creations.isValid());
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "estimateEntryFromMatch"));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(creations.count(), 1);
        const auto fields = qmlMap(creations.at(0).at(0));
        QVERIFY(fields.contains(QStringLiteral("duration_ms")));
        QVERIFY(fields.value(QStringLiteral("duration_ms")).isNull());
        QCOMPARE(fields.value(QStringLiteral("entered_at_utc")), fields.value(QStringLiteral("matched_at_utc")));
    }

    // 审查 L1-1：补录时先「估算进本」，再把日期改成真正的那一天（补录的常规步骤）。
    // 估算跟着日期一起走：仍是估算，耗时为空，备注里的说明也留着；此前改日期会把
    // 估算悄悄当成实测，连排队时间一起算进平均耗时。
    void anEstimatedEntryMovesWithTheMatchDate()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        fixture.dialog()->setProperty("matchedTime", "20:00:00");
        fixture.dialog()->setProperty("endedTime", "20:30:00");
        QSignalSpy creations(fixture.dialog(), SIGNAL(createRequested(QVariant,QString)));
        QVERIFY(creations.isValid());
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "estimateEntryFromMatch"));
        QVERIFY(fixture.dialog()->property("estimatedEntry").toBool());

        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "setMatchedDate",
                                          Q_ARG(QVariant, QVariant(QStringLiteral("2026-09-13")))));
        QCOMPARE(fixture.dialog()->property("enteredDate").toString(), QStringLiteral("2026-09-13"));
        QCOMPARE(fixture.dialog()->property("endedDate").toString(), QStringLiteral("2026-09-13"));
        QVERIFY(fixture.dialog()->property("estimatedEntry").toBool());
        QVERIFY(fixture.dialog()->property("noteText").toString().contains(QStringLiteral("估算")));

        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(creations.count(), 1);
        const auto fields = qmlMap(creations.at(0).at(0));
        QVERIFY(fields.contains(QStringLiteral("duration_ms")));
        QVERIFY(fields.value(QStringLiteral("duration_ms")).isNull());
        QCOMPARE(fields.value(QStringLiteral("entered_at_utc")), fields.value(QStringLiteral("matched_at_utc")));
        QVERIFY(fields.value(QStringLiteral("note")).toString().contains(QStringLiteral("估算")));
    }

    // 审查 L1-5：「估算进本」写进备注的说明与程序填写的原因一样，不论界面语言，
    // 都以简体中文原文保存；旧版本以界面语言写下的同一句也认得，不会再添一行。
    void theEstimateNoteIsStoredInChineseWhateverTheInterfaceLanguage()
    {
        EstimateNoteTranslator english;
        QVERIFY(QCoreApplication::installTranslator(&english));
        const auto removeEnglish = qScopeGuard([&english] { QCoreApplication::removeTranslator(&english); });
        QCOMPARE(QCoreApplication::translate("EditRunDialog", kEstimateNote().toUtf8().constData()),
                 kEstimateNoteEnglish());

        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        fixture.dialog()->setProperty("matchedTime", "20:00:00");
        fixture.dialog()->setProperty("endedTime", "20:30:00");
        QSignalSpy creations(fixture.dialog(), SIGNAL(createRequested(QVariant,QString)));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "estimateEntryFromMatch"));
        QCOMPARE(fixture.dialog()->property("noteText").toString(), kEstimateNote());
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(creations.count(), 1);
        QCOMPARE(qmlMap(creations.at(0).at(0)).value(QStringLiteral("note")).toString(), kEstimateNote());

        auto legacy = run(QStringLiteral("legacy-estimate"), 70, 19, QStringLiteral("COMPLETED"));
        legacy.insert(QStringLiteral("entered_at_utc"), legacy.value(QStringLiteral("matched_at_utc")));
        legacy.insert(QStringLiteral("duration_ms"), QVariant());
        legacy.insert(QStringLiteral("note"), kEstimateNoteEnglish());
        QVERIFY(fixture.openForRun(legacy));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "estimateEntryFromMatch"));
        QCOMPARE(fixture.dialog()->property("noteText").toString(), kEstimateNoteEnglish());
    }

    void cancellationRequiresClearingEntryFactsBeforeSaving()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("cancelled"), 70, 19, QStringLiteral("COMPLETED"));
        value.insert(QStringLiteral("joined_in_progress"), true);
        QVERIFY(fixture.openForRun(value));
        fixture.dialog()->setProperty("resultCode", QStringLiteral("CANCELLED_BEFORE_ENTRY"));
        QVERIFY(fixture.goToStep(3));
        const auto *hint = fixture.item(QStringLiteral("timeHint"));
        QVERIFY(hint && hint->property("text").toString().contains(QStringLiteral("留空进本时间")));
        QSignalSpy sent(fixture.dialog(), SIGNAL(correctRequested(QVariant,QString)));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(sent.count(), 0);
        QCOMPARE(fixture.dialog()->property("errorCode").toString(), QStringLiteral("ERR_BAD_REQUEST"));
        fixture.dialog()->setProperty("enteredTime", QString());
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(sent.count(), 0);
        fixture.dialog()->setProperty("joinedInProgress", QVariant::fromValue(nullptr));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(sent.count(), 1);
        const auto changes = qmlMap(sent.first().first());
        QVERIFY(changes.contains("entered_at_utc") && changes.value("entered_at_utc").isNull());
        QVERIFY(changes.contains("joined_in_progress") && changes.value("joined_in_progress").isNull());
    }

    // 审查 L1-7：「已通关，计入进度」只在修正记录时换掉程序预填的原因；用户自己写的
    // 原因不被覆盖，新增记录的原因也不会自称「修正识别结果」。
    void markingCompletedReplacesOnlyThePrefilledCorrectionReason()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        const QString correctedReason = QStringLiteral("实际已通关，修正识别结果");

        QVERIFY(fixture.openForRun(run(QStringLiteral("prefilled"), 70, 19,
                                       QStringLiteral("CANCELLED_BEFORE_ENTRY"))));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "markCompleted"));
        QCOMPARE(fixture.dialog()->property("resultCode").toString(), QStringLiteral("COMPLETED"));
        QCOMPARE(fixture.dialog()->property("reasonText").toString(), correctedReason);

        QVERIFY(fixture.openForRun(run(QStringLiteral("typed"), 70, 19,
                                       QStringLiteral("CANCELLED_BEFORE_ENTRY"))));
        fixture.dialog()->setProperty("reasonText", QStringLiteral("队友掉线后重新打完"));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "markCompleted"));
        QCOMPARE(fixture.dialog()->property("resultCode").toString(), QStringLiteral("COMPLETED"));
        QCOMPARE(fixture.dialog()->property("reasonText").toString(), QStringLiteral("队友掉线后重新打完"));

        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        const QString createReason = fixture.dialog()->property("reasonText").toString();
        QCOMPARE(createReason, QStringLiteral("补录遗漏的导随记录"));
        fixture.dialog()->setProperty("contributesToGoal", false);
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "markCompleted"));
        QVERIFY(fixture.dialog()->property("contributesToGoal").toBool());
        QCOMPARE(fixture.dialog()->property("reasonText").toString(), createReason);
    }

    // 审查 L1-4：崩溃恢复的记录进本时间是实测的，结束时间是重启时刻，耗时为空。
    // 用户补上真实的结束时间后，耗时按实测的进本时间算出，计入平均耗时；只有进本
    // 时间按匹配时间估算的记录（进本 = 匹配）才继续保持耗时为空。
    void aMeasuredEntryGetsItsDurationOnceTheEndIsCorrected()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("recovered"), 70, 19, QStringLiteral("INTERRUPTED"));
        value.insert(QStringLiteral("duration_ms"), QVariant());
        QVERIFY(fixture.openForRun(value));
        const auto entered = QDateTime::fromString(value.value(QStringLiteral("entered_at_utc")).toString(),
                                                   Qt::ISODateWithMs);
        const auto end = entered.addSecs(25LL * 60);
        fixture.dialog()->setProperty("endedDate", end.toLocalTime().toString(QStringLiteral("yyyy-MM-dd")));
        fixture.dialog()->setProperty("endedTime", end.toLocalTime().toString(QStringLiteral("HH:mm:ss.zzz")));
        const auto changes = fixture.submitCorrection();
        QVERIFY(!changes.isEmpty());
        QVERIFY(changes.contains(QStringLiteral("duration_ms")));
        QVERIFY(!changes.value(QStringLiteral("duration_ms")).isNull());
        QCOMPARE(changes.value(QStringLiteral("duration_ms")).toLongLong(), entered.msecsTo(end));
    }

    void movingTheDayOfAReopenedEstimateKeepsItsDurationUnknown_data()
    {
        QTest::addColumn<bool>("restoreEntry");
        QTest::newRow("untouched entry") << false;
        QTest::newRow("edited and restored entry") << true;
    }

    void movingTheDayOfAReopenedEstimateKeepsItsDurationUnknown()
    {
        QFETCH(bool, restoreEntry);
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("estimated"), 70, 19, QStringLiteral("COMPLETED"));
        value.insert(QStringLiteral("entered_at_utc"), value.value(QStringLiteral("matched_at_utc")));
        value.insert(QStringLiteral("duration_ms"), QVariant());
        value.insert(QStringLiteral("note"), QStringLiteral("备注已修改"));
        QVERIFY(fixture.openForRun(value));
        if (restoreEntry) {
            const auto original = fixture.dialog()->property("enteredTime");
            QVERIFY(fixture.dialog()->setProperty("enteredTime", QStringLiteral("12:45:00")));
            QVERIFY(!fixture.dialog()->property("estimatedEntry").toBool());
            QVERIFY(fixture.dialog()->setProperty("enteredTime", original));
            QVERIFY(fixture.dialog()->property("estimatedEntry").toBool());
        }
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "setMatchedDate",
                                          Q_ARG(QVariant, QVariant(QStringLiteral("2026-09-03")))));
        const auto changes = fixture.submitCorrection();
        QVERIFY(changes.contains(QStringLiteral("entered_at_utc")));
        QCOMPARE(changes.value(QStringLiteral("entered_at_utc")), changes.value(QStringLiteral("matched_at_utc")));
        QVERIFY(changes.contains(QStringLiteral("duration_ms")));
        QVERIFY(changes.value(QStringLiteral("duration_ms")).isNull());
        QVERIFY(!changes.contains(QStringLiteral("note")));
    }

    void reopeningAnUnknownDurationPreservesItUntilTheEntryIsReplaced_data()
    {
        QTest::addColumn<bool>("replaceEntry");
        QTest::newRow("only correct the end") << false;
        QTest::newRow("supply the actual entry") << true;
    }

    void reopeningAnUnknownDurationPreservesItUntilTheEntryIsReplaced()
    {
        QFETCH(bool, replaceEntry);
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("estimated"), 70, 19, QStringLiteral("COMPLETED"));
        value.insert(QStringLiteral("entered_at_utc"), value.value(QStringLiteral("matched_at_utc")));
        value.insert(QStringLiteral("duration_ms"), QVariant());
        // Unknown duration is a stored fact; its preservation must not depend on editable note text.
        value.insert(QStringLiteral("note"), QStringLiteral("备注已修改"));
        QVERIFY(fixture.openForRun(value));
        const auto originalEntry = QDateTime::fromString(value.value(QStringLiteral("entered_at_utc")).toString(), Qt::ISODateWithMs);
        const auto end = QDateTime::fromString(value.value(QStringLiteral("ended_at_utc")).toString(), Qt::ISODateWithMs).addSecs(60);
        fixture.dialog()->setProperty("endedDate", end.toLocalTime().toString(QStringLiteral("yyyy-MM-dd")));
        fixture.dialog()->setProperty("endedTime", end.toLocalTime().toString(QStringLiteral("HH:mm:ss.zzz")));
        const auto actualEntry = originalEntry.addSecs(120);
        if (replaceEntry) {
            fixture.dialog()->setProperty("enteredDate", actualEntry.toLocalTime().toString(QStringLiteral("yyyy-MM-dd")));
            fixture.dialog()->setProperty("enteredTime", actualEntry.toLocalTime().toString(QStringLiteral("HH:mm:ss.zzz")));
        }
        const auto changes = fixture.submitCorrection();
        QVERIFY(!changes.isEmpty());
        QVERIFY(changes.contains(QStringLiteral("duration_ms")));
        if (replaceEntry)
            QCOMPARE(changes.value(QStringLiteral("duration_ms")).toLongLong(), actualEntry.msecsTo(end));
        else
            QVERIFY(changes.value(QStringLiteral("duration_ms")).isNull());
    }

    // 审查 OL-2：「估算进本」之后玩家又想起了真实的进本时间并填上，记录仍按估算保存：
    // 耗时为空（不计入平均耗时），备注里还留着「进本时间按匹配时间估算」。
    void aRealEntryTimeReplacesTheEstimate()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("missing-entry"), 70, 19,
                         QStringLiteral("CANCELLED_BEFORE_ENTRY"));
        value.insert(QStringLiteral("entered_at_utc"), QVariant());
        value.insert(QStringLiteral("duration_ms"), QVariant());
        QVERIFY(fixture.openForRun(value));
        QSignalSpy corrections(fixture.dialog(), SIGNAL(correctRequested(QVariant,QString)));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "markCompleted"));
        QVERIFY(fixture.goToStep(3));
        QVERIFY(fixture.click(QStringLiteral("estimateEntryButton")));
        QVERIFY(fixture.dialog()->property("estimatedEntry").toBool());
        QVERIFY(fixture.dialog()->property("noteText").toString().contains(QStringLiteral("估算")));

        // Leaving the estimated time field as it is keeps the estimate.
        QVERIFY(fixture.click(QStringLiteral("enteredTimeField")));
        QVERIFY(fixture.click(QStringLiteral("endedTimeField")));
        QVERIFY(fixture.dialog()->property("estimatedEntry").toBool());

        // The player remembers: the duty started two minutes after the match.
        const QDateTime matched = QDateTime::fromString(
            value.value(QStringLiteral("matched_at_utc")).toString(), Qt::ISODateWithMs);
        const QDateTime entered = matched.addSecs(120).toLocalTime();
        fixture.dialog()->setProperty("enteredDate", entered.toString(QStringLiteral("yyyy-MM-dd")));
        fixture.dialog()->setProperty("enteredTime", entered.toString(QStringLiteral("HH:mm:ss")));
        QVERIFY(!fixture.dialog()->property("estimatedEntry").toBool());
        QVERIFY(!fixture.dialog()->property("noteText").toString().contains(QStringLiteral("估算")));

        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 1);
        const auto changes = qmlMap(corrections.at(0).at(0));
        const QDateTime enteredAt = QDateTime::fromString(
            entered.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        const QDateTime ended = QDateTime::fromString(
            value.value(QStringLiteral("ended_at_utc")).toString(), Qt::ISODateWithMs);
        QCOMPARE(changes.value(QStringLiteral("duration_ms")).toLongLong(), enteredAt.msecsTo(ended));
        QVERIFY(!changes.value(QStringLiteral("note")).toString().contains(QStringLiteral("估算")));
    }

    void changingTheDayMovesOnlyTheTimesStillOnIt()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        fixture.dialog()->setProperty("matchedDate", "2026-09-07");
        fixture.dialog()->setProperty("enteredDate", "2026-09-07");
        fixture.dialog()->setProperty("endedDate", "2026-09-08");
        QVERIFY(fixture.dialog()->property("dayFieldsVisible").toBool());
        QVERIFY(fixture.goToStep(3));
        auto *field = fixture.item(QStringLiteral("matchedDateField"));
        QVERIFY(field);
        field->setProperty("text", "2026-09-06");
        QCOMPARE(fixture.dialog()->property("matchedDate").toString(), QStringLiteral("2026-09-06"));
        QCOMPARE(fixture.dialog()->property("enteredDate").toString(), QStringLiteral("2026-09-06"));
        QCOMPARE(fixture.dialog()->property("endedDate").toString(), QStringLiteral("2026-09-08"));
        QVERIFY(fixture.item(QStringLiteral("endedDateField"))->isVisible());

        // An edit of a run without an entry time starts that entry on the match day.
        auto value = run(QStringLiteral("no-entry"), 70, 19, QStringLiteral("CANCELLED_BEFORE_ENTRY"));
        value.insert(QStringLiteral("duty_name"), QStringLiteral("伊库拉尔堡垒"));
        value.insert(QStringLiteral("job_name"), QStringLiteral("骑士"));
        value.insert(QStringLiteral("entered_at_utc"), QVariant());
        value.insert(QStringLiteral("ended_at_utc"), QVariant());
        QVERIFY(fixture.openForRun(value));
        const QString day = fixture.dialog()->property("matchedDate").toString();
        QCOMPARE(fixture.dialog()->property("enteredDate").toString(), day);
        QCOMPARE(fixture.dialog()->property("endedDate").toString(), day);
        QVERIFY(!fixture.dialog()->property("dayFieldsVisible").toBool());
        QVERIFY(qmlList(fixture.dialog()->property("diffRows")).isEmpty());
    }

    void timeFieldsFollowTheRunTheDialogWasReopenedFor()
    {
        // Leaving a TimeField canonicalizes its text. That write must not cut the field off
        // from the dialog: reopened for run B, it has to show B's times, not run A's.
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(fixture.openForRun(run(QStringLiteral("run-a"), 70, 19, QStringLiteral("COMPLETED"))));
        QVERIFY(fixture.goToStep(3));
        const QString enteredA = fixture.dialog()->property("enteredTime").toString();
        QVERIFY(!enteredA.isEmpty());
        QVERIFY(fixture.click(QStringLiteral("enteredTimeField")));
        QVERIFY(fixture.click(QStringLiteral("endedTimeField")));
        QVERIFY(fixture.click(QStringLiteral("matchedTimeField")));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "close"));

        auto value = run(QStringLiteral("run-b"), 70, 0, QStringLiteral("CANCELLED_BEFORE_ENTRY"));
        value.insert(QStringLiteral("duty_name"), QStringLiteral("伊库拉尔堡垒"));
        value.insert(QStringLiteral("job_id"), QVariant());
        value.insert(QStringLiteral("entered_at_utc"), QVariant());
        value.insert(QStringLiteral("ended_at_utc"), QVariant());
        QVERIFY(fixture.openForRun(value));
        QVERIFY(fixture.goToStep(3));
        QCOMPARE(fixture.dialog()->property("enteredTime").toString(), QString());
        QCOMPARE(fixture.item(QStringLiteral("enteredTimeField"))->property("text").toString(), QString());
        QCOMPARE(fixture.item(QStringLiteral("endedTimeField"))->property("text").toString(), QString());
        QVERIFY(qmlList(fixture.dialog()->property("diffRows")).isEmpty());
    }

};
} // namespace

MR_DESKTOP_TEST_SUITE(EditRunTimeEntry)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    EditRunTimeEntryTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "EditRunTimeEntryTests.moc"