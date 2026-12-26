// EditRunDialog, the three-step record wizard.
//
// Every picker must keep following the dialog's own state after the user has picked
// something in it. A picker that loses its inline `currentIndex` binding on the first pick
// leaves the sequence
//
//     edit run A -> change 副本 -> 取消 -> edit run B
//
// naming run A's duty while dutyIndex, the diff table and the correction that would be sent
// all describe run B. The wizard's cards, rows and chips are pure views (PickSurface /
// PickChip never write `selected` / `checked` themselves), so these tests click them the way
// a player does - a real mouse click on the item in the scene.
//
// dutyIndex / jobIndex are indices into currentDutyOptions() / currentJobOptions(), where 0
// is 未知. The step 2 filters never change those lists.

#include "DesktopTestRunner.h"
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
#include "EditRunDialogBindingRuns.h"

namespace {
class EditRunDialogBindingTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
    }

    void everyPickerFollowsTheRunTheDialogWasReopenedFor()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));

        // Index 0 of the duty and job lists is the injected "unknown" row, so content_id 70
        // and job_id 19 are both index 1.
        QVERIFY(fixture.openForRun(run(QStringLiteral("run-a"), 70, 19,
                                       QStringLiteral("CANCELLED_BEFORE_ENTRY"))));
        QCOMPARE(fixture.step(), 1);
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 1);
        QCOMPARE(fixture.dialog()->property("jobIndex").toInt(), 1);
        QVERIFY(fixture.selected(QStringLiteral("resultPick_CANCELLED_BEFORE_ENTRY")));
        QVERIFY(!fixture.selected(QStringLiteral("resultPick_COMPLETED")));

        // The user changes all three, then cancels: nothing is sent, and the dialog's own
        // state is thrown away when it is opened for the next run. Each picked value differs
        // both from the run being edited and from the run opened next, so a picker that kept
        // the picked value cannot accidentally agree with the assertions below.
        QVERIFY(fixture.click(QStringLiteral("resultPick_INTERRUPTED")));
        QVERIFY(fixture.click(QStringLiteral("nextStepButton")));
        QCOMPARE(fixture.step(), 2);
        QTRY_VERIFY(fixture.chosenRow(QStringLiteral("dutyRow_70")));
        QVERIFY(fixture.selected(QStringLiteral("jobPick_19")));
        QVERIFY(fixture.click(QStringLiteral("dutyRow_71")));
        QVERIFY(fixture.click(QStringLiteral("jobPick_21")));
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 2);
        QCOMPARE(fixture.dialog()->property("jobIndex").toInt(), 2);
        QCOMPARE(fixture.dialog()->property("resultCode").toString(),
                 QStringLiteral("INTERRUPTED"));
        QVERIFY(fixture.chosenRow(QStringLiteral("dutyRow_71")));
        QVERIFY(!fixture.chosenRow(QStringLiteral("dutyRow_70")));
        QVERIFY(fixture.selected(QStringLiteral("jobPick_21")));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "close"));

        // Reopened for a different run: every picker shows run B, on step 1 again.
        QVERIFY(fixture.openForRun(run(QStringLiteral("run-b"), 72, 24,
                                       QStringLiteral("COMPLETED"))));
        QCOMPARE(fixture.step(), 1);
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 3);
        QCOMPARE(fixture.dialog()->property("jobIndex").toInt(), 3);
        QCOMPARE(fixture.dialog()->property("resultCode").toString(), QStringLiteral("COMPLETED"));
        QVERIFY(fixture.selected(QStringLiteral("resultPick_COMPLETED")));
        QVERIFY(!fixture.selected(QStringLiteral("resultPick_INTERRUPTED")));
        QVERIFY(fixture.goToStep(2));
        QTRY_VERIFY(fixture.chosenRow(QStringLiteral("dutyRow_72")));
        QVERIFY(!fixture.chosenRow(QStringLiteral("dutyRow_71")));
        QVERIFY(fixture.selected(QStringLiteral("jobPick_24")));
        QVERIFY(!fixture.selected(QStringLiteral("jobPick_21")));
        QVERIFY(!fixture.item(QStringLiteral("jobUnknownChip"))->property("checked").toBool());

        // 未知 is index 0 for both lists.
        QVERIFY(fixture.click(QStringLiteral("jobUnknownChip")));
        QCOMPARE(fixture.dialog()->property("jobIndex").toInt(), 0);
        QVERIFY(fixture.item(QStringLiteral("jobUnknownChip"))->property("checked").toBool());
        QVERIFY(fixture.click(QStringLiteral("changeDutyButton")));
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 0);
        QCOMPARE(fixture.selectedDutyName(), QStringLiteral("未知副本"));
    }

    // 审查第 4 条。提交中的窗口此前能用 Esc 关掉——按钮都用 submitting 禁用了，
    // 唯独键盘这一路被漏掉；而迟到的回应又不核对自己属于哪一次提交，于是它会把
    // 用户随后为另一条记录打开、正在填的表单静默关掉。请求发出时载荷已经正确，
    // 所以修改不会写错记录，丢的是用户刚输入的内容。
    void aSubmissionInFlightLocksTheWindowAndOwnsOnlyItsOwnReply()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(fixture.openForRun(run(QStringLiteral("run-a"), 70, 19,
                                       QStringLiteral("COMPLETED"))));
        const int closeOnEscape = fixture.dialog()->property("closePolicy").toInt();

        QSignalSpy corrections(fixture.dialog(), SIGNAL(correctRequested(QVariant,QString)));
        fixture.dialog()->setProperty("noteText", QString::fromUtf8("甲的备注"));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 1);
        QVERIFY(fixture.dialog()->property("submitting").toBool());

        // 请求在途：键盘这一路和鼠标那一路一样关不掉窗口。
        QVERIFY(fixture.dialog()->property("closePolicy").toInt() != closeOnEscape);
        QTest::keyClick(fixture.window(), Qt::Key_Escape);
        QVERIFY(fixture.dialog()->property("visible").toBool());

        // 窗口仍被关掉（外壳另有途径），随即为另一条记录重开并开始输入。
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "close"));
        QVERIFY(fixture.openForRun(run(QStringLiteral("run-b"), 71, 21,
                                       QStringLiteral("COMPLETED"))));
        fixture.dialog()->setProperty("noteText", QString::fromUtf8("乙的备注"));

        // 甲的失败此刻才到：乙的表单还没提交，这条提示不属于它。
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "rejectSubmission",
                Q_ARG(QVariant, "run-a"), Q_ARG(QVariant, "ERR_TIME_ORDER"),
                Q_ARG(QVariant, QStringLiteral("匹配时间不能晚于进入副本的时间。")),
                Q_ARG(QVariant, false), Q_ARG(QVariant, false)));
        QVERIFY(fixture.dialog()->property("errorText").toString().isEmpty());
        QVERIFY(fixture.dialog()->property("visible").toBool());

        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 2);

        // 甲的回应此刻才到：既不能把乙的窗口关掉，也不能把甲的错误显示在里面。
        QVariant accepted;
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "acceptSubmission",
                                          Q_RETURN_ARG(QVariant, accepted),
                                          Q_ARG(QVariant, QVariant(QStringLiteral("run-a")))));
        QVERIFY(!accepted.toBool());
        QVERIFY(fixture.dialog()->property("visible").toBool());
        QCOMPARE(fixture.dialog()->property("noteText").toString(),
                 QString::fromUtf8("乙的备注"));
        QVERIFY(fixture.dialog()->property("submitting").toBool());
        QVERIFY(fixture.dialog()->property("errorText").toString().isEmpty());

        // 乙自己的回应照常生效。
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "acceptSubmission",
                                          Q_RETURN_ARG(QVariant, accepted),
                                          Q_ARG(QVariant, QVariant(QStringLiteral("run-b")))));
        QVERIFY(accepted.toBool());
        QTRY_VERIFY(!fixture.dialog()->property("visible").toBool());
    }

    void aPickedValueStillReachesTheFormTheDialogWillSubmit()
    {
        // The pickers must not fight the user either: after a pick, the row stays chosen and
        // the dialog reports the matching name to the validator.
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(fixture.openForRun(run(QStringLiteral("run-a"), 70, 19,
                                       QStringLiteral("CANCELLED_BEFORE_ENTRY"))));
        QVERIFY(fixture.goToStep(2));

        QVERIFY(fixture.click(QStringLiteral("dutyRow_71")));
        QVERIFY(fixture.chosenRow(QStringLiteral("dutyRow_71")));
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 2);
        QCOMPARE(fixture.selectedDutyName(), QStringLiteral("石卫塔"));
        QCOMPARE(qmlMap(fixture.dialog()->property("formState")).value(QStringLiteral("duty_name")).toString(),
                 QStringLiteral("石卫塔"));
        QVERIFY(fixture.item(QStringLiteral("selectedDutyTag"))->isVisible());
    }

    // 进入方式: a run from an older Collector carries no joined_in_progress at all, and one
    // recorded as entered at the start carries false. Both must land on the matching chip, a
    // pick must reach the form, and "not known" must stay null rather than becoming false.
    void theEntryChipsFollowTheRunAndAPickReachesTheForm()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));

        QVERIFY(fixture.openForRun(run(QStringLiteral("run-a"), 70, 19, QStringLiteral("COMPLETED"))));
        QVERIFY(fixture.goToStep(1));
        QVERIFY(fixture.dialog()->property("joinedInProgress").isNull());
        QVERIFY(qmlMap(fixture.dialog()->property("formState")).value(QStringLiteral("entry")).isNull());
        QVERIFY(fixture.item(QStringLiteral("entryPick_unknown"))->property("checked").toBool());
        QVERIFY(!fixture.item(QStringLiteral("entryPick_joined"))->property("checked").toBool());

        QVERIFY(fixture.click(QStringLiteral("entryPick_joined")));
        QVERIFY(QTest::qWaitFor([&] {
            return fixture.dialog()->property("joinedInProgress").toBool();
        }, 2000));
        QVERIFY(fixture.item(QStringLiteral("entryPick_joined"))->property("checked").toBool());
        QVERIFY(!fixture.item(QStringLiteral("entryPick_unknown"))->property("checked").toBool());
        QCOMPARE(qmlMap(fixture.dialog()->property("formState")).value(QStringLiteral("entry")), QVariant(true));

        QVariantMap fresh = run(QStringLiteral("run-b"), 70, 19, QStringLiteral("COMPLETED"));
        fresh.insert(QStringLiteral("joined_in_progress"), false);
        QVERIFY(fixture.openForRun(fresh));
        QVERIFY(fixture.goToStep(1));
        QCOMPARE(fixture.dialog()->property("joinedInProgress"), QVariant(false));
        QVERIFY(fixture.item(QStringLiteral("entryPick_fresh"))->property("checked").toBool());
        QVERIFY(!fixture.item(QStringLiteral("entryPick_joined"))->property("checked").toBool());
    }

    void resultCorrectionPreservesAnIdentifiedDutyWithoutACatalogueMatch_data()
    {
        QTest::addColumn<QVariant>("contentId");
        QTest::newRow("territory only") << QVariant();
        QTest::newRow("retired content") << QVariant(999999);
    }

    void aFinishedAutomaticRecordCanBeAssignedToACharacterOfAnotherRegion()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        fixture.controller.createCharacterProfile(QStringLiteral("TC"), QStringLiteral("小号"), 100, 3, false);
        const auto tcProfiles = [&] { return fixture.controller.characterProfilesForRegion(QStringLiteral("TC")); };
        const auto targetId = [&] {
            const auto profiles = tcProfiles();
            for (const auto &profile : profiles) {
                const auto entry = profile.toMap();
                if (entry.value(QStringLiteral("display_name")) == QStringLiteral("小号"))
                    return entry.value(QStringLiteral("profile_id")).toInt();
            }
            return 0;
        };
        QTRY_VERIFY(targetId() > 0);
        auto row = run(QStringLiteral("completed-auto"), 70, 19, QStringLiteral("COMPLETED"));
        row.insert(QStringLiteral("source"), QStringLiteral("AUTO_NETWORK"));
        row.insert(QStringLiteral("region"), QStringLiteral("GLOBAL"));
        row.insert(QStringLiteral("profile_id"), QVariant::fromValue(nullptr));
        row.insert(QStringLiteral("mentor_roulette_id"), 42);
        row.insert(QStringLiteral("content_id"), QVariant::fromValue(nullptr));
        row.insert(QStringLiteral("duty_name"), QStringLiteral("未知副本"));
        QVERIFY(fixture.openForRun(row));
        QVERIFY(fixture.goToStep(2));
        auto *region = fixture.item(QStringLiteral("correctRunRegion"));
        QVERIFY(region && region->isVisible());
        QVERIFY(QMetaObject::invokeMethod(region, "activated", Q_ARG(int, 2)));
        QTRY_COMPARE(region->property("currentValue").toString(), QStringLiteral("TC"));
        auto *character = fixture.item(QStringLiteral("correctRunProfile"));
        QVERIFY(character && character->isVisible());
        QVERIFY(QMetaObject::invokeMethod(character, "profilePicked", Q_ARG(int, targetId())));
        QVERIFY(fixture.dialog()->property("assignmentProfileReady").toBool());
        QVERIFY(fixture.item(QStringLiteral("correctRunBaselineOverlap"))->isVisible());
        QVERIFY(fixture.click(QStringLiteral("correctRunBaselineOverlap")));
        QVERIFY(fixture.goToStep(3));
        QVERIFY(fixture.item(QStringLiteral("regionAssignmentProgress"))->isVisible());
        const auto changes = fixture.submitCorrection();
        QVERIFY(!changes.contains(QStringLiteral("content_id")));
        QVERIFY(!changes.contains(QStringLiteral("duty_name")));
        const auto assignment = qmlMap(changes.value(QStringLiteral("region_assignment")));
        QCOMPARE(assignment.value(QStringLiteral("region")).toString(), QStringLiteral("TC"));
        QCOMPARE(assignment.value(QStringLiteral("profile_id")).toInt(), targetId());
        QCOMPARE(assignment.value(QStringLiteral("expected_baseline")).toInt(), 3);
        QCOMPARE(assignment.value(QStringLiteral("baseline_overlap")).toInt(), 1);

        // Saved, but a staged image could not be applied (this window has no image store): the
        // dialog stays open and locked. The read after the save brings the target's baseline in
        // already reduced by the overlap; the captured value moving away from the live one stands
        // in for that here, the same comparison from the other side. The step-3 line and the
        // region rows keep what was sent and never ask for another pick (audit 2026-12-06, L1-3).
        const QString progressBefore = fixture.dialog()->property("assignmentProgressText").toString();
        QVERIFY2(!progressBefore.contains(QString::fromUtf8("重新选择")), qPrintable(progressBefore));
        QVERIFY(fixture.dialog()->setProperty("pendingImageAdds", QVariantList{QVariantMap{
            {QStringLiteral("path"), QStringLiteral("C:/missing/note.png")}, {QStringLiteral("pending"), true}}}));
        QVariant accepted;
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "acceptSubmission", Q_RETURN_ARG(QVariant, accepted),
                                          Q_ARG(QVariant, QVariant(QStringLiteral("completed-auto")))));
        QVERIFY(accepted.toBool());
        QVERIFY(fixture.dialog()->property("recordSaved").toBool());
        QVERIFY(fixture.dialog()->setProperty("assignmentExpectedBaseline", 4));
        QVERIFY(!fixture.dialog()->property("assignmentBaselineChanged").toBool());
        QVERIFY(fixture.dialog()->property("assignmentProfileReady").toBool());
        QCOMPARE(fixture.dialog()->property("assignmentProgressText").toString(), progressBefore);
        QVERIFY(fixture.item(QStringLiteral("regionAssignmentProgress"))->isVisible());
        QVERIFY(!qmlList(fixture.dialog()->property("diffRows")).isEmpty());

        QVERIFY(fixture.openForRun(row));
        QVERIFY(fixture.goToStep(2));
        QTRY_COMPARE(region->property("currentValue").toString(), QString());

        row.insert(QStringLiteral("ended_at_utc"), QVariant::fromValue(nullptr));
        row.insert(QStringLiteral("result"), QStringLiteral("UNKNOWN"));
        QVERIFY(fixture.openForRun(row));
        QVERIFY(fixture.goToStep(2));
        QVERIFY(!fixture.item(QStringLiteral("correctRunRegion"))->isVisible());
    }

    // 修改前后对比 in the gilded styles: the value being replaced is quieter by colour and
    // struck through, never faded - text at rest keeps full opacity (audit 2026-12-06, S3-1).
    void theDiffTableFadesNoTextInTheGildedStyles()
    {
        EditRunDialogFixture fixture;
        fixture.engine.rootContext()->setContextProperty(QStringLiteral("ForceUiStyle"), QStringLiteral("eorzea"));
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(fixture.openForRun(run(QStringLiteral("run-a"), 70, 19, QStringLiteral("COMPLETED"))));
        QVERIFY(fixture.click(QStringLiteral("resultPick_INTERRUPTED")));
        QVERIFY(!qmlList(fixture.dialog()->property("diffRows")).isEmpty());
        QVERIFY(fixture.goToStep(3));
        auto *section = fixture.item(QStringLiteral("diffSection"));
        QVERIFY(section);
        QTRY_VERIFY(section->isVisible());
        QStringList faded;
        int struck = 0;
        const auto visit = [&](const auto &self, QQuickItem *item) -> void {
            if (item->inherits("QQuickText") && item->isVisible()) {
                if (item->opacity() < 1.0)
                    faded.append(item->property("text").toString());
                struck += item->property("font").value<QFont>().strikeOut() ? 1 : 0;
            }
            const auto children = item->childItems();
            for (auto *child : children)
                self(self, child);
        };
        visit(visit, section);
        QVERIFY(struck > 0); // the 修改前 cell of the changed result was reached
        QVERIFY2(faded.isEmpty(), qPrintable(faded.join(QLatin1Char('\n'))));
    }

    void noteOnlyCorrectionPreservesProjectedAllianceFacts_data()
    {
        QTest::addColumn<bool>("territoryOnly");
        QTest::addColumn<QString>("category");
        QTest::newRow("alliance") << false << QStringLiteral("大型任务");
        QTest::newRow("territory alliance") << true << QStringLiteral("大型任务");
        QTest::newRow("custom alliance") << false << QStringLiteral("个人分类");
    }

    void noteOnlyCorrectionPreservesProjectedAllianceFacts()
    {
        QFETCH(bool, territoryOnly);
        QFETCH(QString, category);
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        const auto alliance = mr::DutyCatalog::shared()->lookup(92);
        fixture.dialog()->setProperty("dutyOptions", QVariantList{alliance});
        auto raw = run(QStringLiteral("alliance-note"), 92, 19, QStringLiteral("COMPLETED"));
        if (territoryOnly)
            raw.insert(QStringLiteral("content_id"), QVariant());
        raw.insert(QStringLiteral("territory_id"), alliance.value(QStringLiteral("territory_id")));
        raw.insert(QStringLiteral("duty_name"), alliance.value(QStringLiteral("duty_name")));
        raw.insert(QStringLiteral("duty_category"), category);
        const auto displayed = mr::DutyCatalog::shared()->enrich(raw);
        QCOMPARE(displayed.value(QStringLiteral("duty_category")).toString(),
                 category == QStringLiteral("大型任务") ? QStringLiteral("团队任务") : category);
        QVERIFY(fixture.openForRun(displayed));
        fixture.dialog()->setProperty("noteText", QStringLiteral("只修改备注"));
        const auto changes = fixture.submitCorrection();
        QVERIFY(!changes.isEmpty());
        QCOMPARE(changes.keys(), QStringList{QStringLiteral("note")});
        QCOMPARE(raw.value(QStringLiteral("duty_category")).toString(), category);
    }

    void choosingAnotherIdWithTheSameNameIsACorrection()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        const auto oldDuty = mr::DutyCatalog::shared()->lookup(69);
        const auto newDuty = mr::DutyCatalog::shared()->lookup(944);
        fixture.dialog()->setProperty("dutyOptions", QVariantList{oldDuty, newDuty});
        auto value = run(QStringLiteral("same-name-run"), 69, 19, QStringLiteral("COMPLETED"));
        value.insert("duty_name", oldDuty.value("duty_name"));
        value.insert("duty_category", oldDuty.value("duty_category"));
        value.insert("territory_id", oldDuty.value("territory_id"));
        value.insert("job_name", QStringLiteral("骑士"));
        QVERIFY(fixture.openForRun(value));
        QVERIFY(qmlList(fixture.dialog()->property("diffRows")).isEmpty());
        QSignalSpy corrections(fixture.dialog(), SIGNAL(correctRequested(QVariant,QString)));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 0);
        QCOMPARE(fixture.dialog()->property("errorCode").toString(), QStringLiteral("ERR_NO_CHANGES"));
        QVERIFY(fixture.goToStep(2));
        QVERIFY(fixture.click(QStringLiteral("dutyRow_944")));
        QCOMPARE(qmlList(fixture.dialog()->property("diffRows")).size(), 1);
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 1);
        const auto changes = qmlMap(corrections.at(0).at(0));
        QCOMPARE(changes.value("content_id").toInt(), 944);
        QVERIFY(!changes.contains("duty_name"));
    }

    void resultCorrectionPreservesAnIdentifiedDutyWithoutACatalogueMatch()
    {
        QFETCH(QVariant, contentId);
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("territory-run"), 70, 19, QStringLiteral("UNKNOWN"));
        value.insert(QStringLiteral("content_id"), contentId);
        value.insert(QStringLiteral("territory_id"), 123);
        value.insert(QStringLiteral("duty_name"), QStringLiteral("区域识别的副本"));
        value.insert(QStringLiteral("duty_category"), QStringLiteral("四人迷宫"));
        QVERIFY(fixture.openForRun(value));
        // The run's own duty is option 1, listed first and chosen.
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 1);
        QCOMPARE(fixture.selectedDutyName(), QStringLiteral("区域识别的副本"));
        QVERIFY(fixture.goToStep(2));
        QTRY_VERIFY(fixture.chosenRow(QStringLiteral("dutyRow_run")));
        QCOMPARE(fixture.visibleIds().size(), 4);
        QSignalSpy corrections(fixture.dialog(), SIGNAL(correctRequested(QVariant,QString)));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "markCompleted"));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 1);
        const auto changes = qmlMap(corrections.at(0).at(0));
        QCOMPARE(changes.value(QStringLiteral("result")).toString(), QStringLiteral("COMPLETED"));
        for (const auto *key : {"content_id", "territory_id", "duty_name", "duty_category"})
            QVERIFY2(!changes.contains(QString::fromLatin1(key)), key);

        // Choosing a different duty still submits its actual id and name.
        QVariant accepted;
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "acceptSubmission",
                                          Q_RETURN_ARG(QVariant, accepted),
                                          Q_ARG(QVariant, QVariant(QStringLiteral("territory-run")))));
        QVERIFY(accepted.toBool());
        QVERIFY(fixture.openForRun(value));
        QVERIFY(fixture.goToStep(2));
        QVERIFY(fixture.click(QStringLiteral("dutyRow_71")));
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 3);
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 2);
        const auto replacement = qmlMap(corrections.at(1).at(0));
        QCOMPARE(replacement.value(QStringLiteral("content_id")).toInt(), 71);
        QCOMPARE(replacement.value(QStringLiteral("duty_name")).toString(), QStringLiteral("石卫塔"));
    }

    // 审查 OL-3：离开时间框会把 HH:mm:00 写成 HH:mm，原值却读作 HH:mm:ss，于是没动过的
    // 时间也算改动；表单里只供显示的字段（role、job_name…）又总与记录不同，「没有改动」
    // 的检查永远不成立，空的修正被送到采集服务，只换来 ERR_NO_CHANGES。
    void anUntouchedFormIsNoCorrection()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("whole-minutes"), 70, 19, QStringLiteral("COMPLETED"));
        value.insert(QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-04T12:39:00.000Z"));
        value.insert(QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-04T12:59:00.000Z"));
        value.insert(QStringLiteral("duration_ms"), 1080000);
        // As the Collector stores it: the role it derived, which the catalogue rows do not carry.
        value.insert(QStringLiteral("duty_name"), QString::fromUtf8("伊库拉尔堡垒"));
        value.insert(QStringLiteral("job_name"), QString::fromUtf8("骑士"));
        value.insert(QStringLiteral("role"), QStringLiteral("TANK"));
        QVERIFY(fixture.openForRun(value));
        QVERIFY(fixture.goToStep(3));
        QVERIFY(fixture.click(QStringLiteral("matchedTimeField")));
        QVERIFY(fixture.click(QStringLiteral("enteredTimeField")));
        QVERIFY(fixture.click(QStringLiteral("endedTimeField")));
        QVERIFY(fixture.click(QStringLiteral("reasonField")));
        QVERIFY2(qmlList(fixture.dialog()->property("diffRows")).isEmpty(),
                 qPrintable(QStringLiteral("%1 / %2").arg(fixture.dialog()->property("enteredTime").toString(),
                                                          fixture.dialog()->property("endedTime").toString())));

        QSignalSpy corrections(fixture.dialog(), SIGNAL(correctRequested(QVariant,QString)));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 0);
        QCOMPARE(fixture.dialog()->property("errorCode").toString(), QStringLiteral("ERR_NO_CHANGES"));

        // A real edit sends that edit and nothing the correction contract does not carry.
        fixture.dialog()->setProperty("noteText", QString::fromUtf8("讲了三次分摊"));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 1);
        QCOMPARE(qmlMap(corrections.at(0).at(0)).keys(), QStringList{QStringLiteral("note")});
    }

    // B3-2（用户要求）：原因与备注的提示是示例。框空着时按 Tab，填入（第一个）示例，
    // 就像打出来的一样：表单与修改前后对比随之更新，焦点留在框里。框里已有文字时，
    // Tab 照旧移到下一项。提示末尾写明「（按 Tab 填入）」，否则没人知道。
    void tabEntersTheReasonAndNoteExamples()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(fixture.openForRun(run(QStringLiteral("example-run"), 70, 19, QStringLiteral("COMPLETED"))));
        QVERIFY(fixture.goToStep(3));
        const QString hint = QString::fromUtf8("（按 Tab 填入）");
        const QString example = QString::fromUtf8("程序未运行时手动补录");

        // 修正原因 opens filled in; emptied, Tab enters the first of its two examples.
        fixture.dialog()->setProperty("reasonText", QString());
        QQuickItem *reason = fixture.item(QStringLiteral("reasonField"));
        QVERIFY(reason);
        QCOMPARE(reason->property("text").toString(), QString());
        QVERIFY(fixture.click(QStringLiteral("reasonField")));
        QTRY_VERIFY(reason->hasActiveFocus());
        QTest::keyClick(fixture.window(), Qt::Key_Tab);
        QCOMPARE(fixture.dialog()->property("reasonText").toString(), example);
        QCOMPARE(reason->property("cursorPosition").toInt(), example.size());
        QVERIFY(reason->hasActiveFocus());
        QCOMPARE(reason->property("placeholderText").toString(),
                 QString::fromUtf8("例如：程序未运行时手动补录；网络中断但实际已通关") + hint);

        // Now it holds text: Tab moves on and changes nothing.
        QTest::keyClick(fixture.window(), Qt::Key_Tab);
        QTRY_VERIFY(!reason->hasActiveFocus());
        QCOMPARE(fixture.dialog()->property("reasonText").toString(), example);

        // 备注: entered the same way, and the comparison names it as a change.
        QQuickItem *note = fixture.item(QStringLiteral("noteField"));
        QVERIFY(note);
        QCOMPARE(note->property("placeholderText").toString(),
                 QString::fromUtf8("例如：程序未运行时手动补录") + hint);
        const auto noteChange = [&fixture]() -> QVariantMap {
            const QVariantList rows = qmlList(fixture.dialog()->property("diffRows"));
            for (const QVariant &row : rows) {
                if (qmlMap(row).value(QStringLiteral("k")).toString() == QString::fromUtf8("备注"))
                    return qmlMap(row);
            }
            return {};
        };
        QVERIFY(noteChange().isEmpty());
        QVERIFY(fixture.click(QStringLiteral("noteField")));
        QTRY_VERIFY(note->hasActiveFocus());
        QTest::keyClick(fixture.window(), Qt::Key_Tab);
        QCOMPARE(fixture.dialog()->property("noteText").toString(), example);
        QVERIFY(note->hasActiveFocus());
        QCOMPARE(noteChange().value(QStringLiteral("b")).toString(), example);

        // Shift+Tab on an empty field goes back and enters nothing.
        fixture.dialog()->setProperty("noteText", QString());
        QVERIFY(fixture.click(QStringLiteral("noteField")));
        QTRY_VERIFY(note->hasActiveFocus());
        QTest::keyClick(fixture.window(), Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_VERIFY(!note->hasActiveFocus());
        QCOMPARE(fixture.dialog()->property("noteText").toString(), QString());
    }

    // 审查 OG-1（桌面端一半）：选「未知副本」必须带上 content_id: null。只在区域里认出
    // 副本的记录 content_id 本来就是 null，此前于是不发它，采集服务保留了区域，统计、
    // 历史筛选和名称仍算在原副本上。
    void choosingTheUnknownDutyAlwaysNamesTheContent_data()
    {
        QTest::addColumn<QVariant>("contentId");
        // JSON null, as a run read back from the Collector carries it (not a missing key).
        QTest::newRow("zone only") << QVariant::fromValue(nullptr);
        QTest::newRow("content observed") << QVariant(70);
    }

    void choosingTheUnknownDutyAlwaysNamesTheContent()
    {
        QFETCH(QVariant, contentId);
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("zone-run"), 70, 19, QStringLiteral("COMPLETED"));
        value.insert(QStringLiteral("content_id"), contentId);
        value.insert(QStringLiteral("territory_id"), 123);
        value.insert(QStringLiteral("duty_name"), QString::fromUtf8("区域识别的副本"));
        value.insert(QStringLiteral("duty_category"), QString::fromUtf8("四人迷宫"));
        QVERIFY(fixture.openForRun(value));
        QVERIFY(fixture.dialog()->property("dutyIndex").toInt() > 0);
        QVERIFY(fixture.goToStep(2));
        QVERIFY(fixture.click(QStringLiteral("changeDutyButton")));
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 0);

        const auto changes = fixture.submitCorrection();
        QVERIFY(!changes.isEmpty());
        QVERIFY(changes.contains(QStringLiteral("content_id")));
        QVERIFY(changes.value(QStringLiteral("content_id")).isNull());
        QVERIFY(changes.value(QStringLiteral("duty_name")).isNull());
    }

    void theWizardFitsASmallWindowWithItsButtonsInView()
    {
        // Plan §5: min(720, window - 40) x min(680, window - 32), and the action row stays
        // visible whatever the step body holds - the body scrolls instead.
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        fixture.root->setProperty("width", 700);
        fixture.root->setProperty("height", 600);
        auto value = run(QStringLiteral("small-window"), 70, 19,
                         QStringLiteral("CANCELLED_BEFORE_ENTRY"));
        value.insert(QStringLiteral("entered_at_utc"), QVariant());
        QVERIFY(fixture.openForRun(value));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "markCompleted"));
        QVERIFY(fixture.goToStep(3));
        QTest::qWait(50);

        const qreal width = fixture.dialog()->property("width").toReal();
        const qreal height = fixture.dialog()->property("height").toReal();
        QCOMPARE(width, 660.0);
        QCOMPARE(height, 568.0);
        const qreal x = fixture.dialog()->property("x").toReal();
        const qreal y = fixture.dialog()->property("y").toReal();
        QVERIFY(x >= 0 && y >= 0);
        QVERIFY(x + width <= 700 && y + height <= 600);

        for (const auto *name : {"saveRunButton", "prevStepButton", "estimateEntryButton"}) {
            auto *button = fixture.item(QString::fromLatin1(name));
            if (!button)
                QFAIL(name);
            QVERIFY2(button->isVisible(), name);
            const QRectF rect = button->mapRectToScene(QRectF(0, 0, button->width(), button->height()));
            QVERIFY2(rect.left() >= x && rect.right() <= x + width, name);
            QVERIFY2(rect.top() >= y && rect.bottom() <= y + height, name);
            QVERIFY2(rect.right() <= 700 && rect.bottom() <= 600, name);
        }
        QVERIFY(!fixture.item(QStringLiteral("nextStepButton"))->isVisible());

        // Step 2 is the tallest body; the buttons are still where they were.
        QVERIFY(fixture.goToStep(2));
        QTest::qWait(50);
        auto *next = fixture.item(QStringLiteral("nextStepButton"));
        QVERIFY(next->isVisible());
        const QRectF rect = next->mapRectToScene(QRectF(0, 0, next->width(), next->height()));
        QVERIFY(rect.bottom() <= y + height && rect.bottom() <= 600);
    }

    void stepsNavigateAndARefusalBringsUpTheTimes()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        QCOMPARE(fixture.step(), 1);
        QVERIFY(fixture.item(QStringLiteral("wizardStepBar")));
        QVERIFY(fixture.item(QStringLiteral("nextStepButton"))->isVisible());
        QVERIFY(!fixture.item(QStringLiteral("prevStepButton"))->isVisible());
        QVERIFY(!fixture.item(QStringLiteral("saveRunButton"))->isVisible());
        QVERIFY(fixture.item(QStringLiteral("wizardStep1"))->isVisible());

        QVERIFY(fixture.click(QStringLiteral("nextStepButton")));
        QCOMPARE(fixture.step(), 2);
        QVERIFY(fixture.item(QStringLiteral("wizardStep2"))->isVisible());
        QVERIFY(!fixture.item(QStringLiteral("wizardStep1"))->isVisible());
        QVERIFY(fixture.item(QStringLiteral("prevStepButton"))->isVisible());
        QVERIFY(fixture.click(QStringLiteral("nextStepButton")));
        QCOMPARE(fixture.step(), 3);
        QVERIFY(!fixture.item(QStringLiteral("nextStepButton"))->isVisible());
        QVERIFY(fixture.item(QStringLiteral("saveRunButton"))->isVisible());
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "nextStep"));
        QCOMPARE(fixture.step(), 3);
        QVERIFY(fixture.click(QStringLiteral("prevStepButton")));
        QCOMPARE(fixture.step(), 2);
        // The step bar is clickable too.
        QVERIFY(fixture.click(QStringLiteral("wizardStep_1")));
        QCOMPARE(fixture.step(), 1);
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "prevStep"));
        QCOMPARE(fixture.step(), 1);
        QVERIFY(fixture.item(QStringLiteral("wizardStepLabel"))->property("text").toString()
                    .contains(QStringLiteral("1 / 3")));

        // Submitting from step 1 with a missing match time: the field is on step 3.
        QSignalSpy creations(fixture.dialog(), SIGNAL(createRequested(QVariant,QString)));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(creations.count(), 0);
        QCOMPARE(fixture.dialog()->property("errorCode").toString(), QStringLiteral("ERR_BAD_REQUEST"));
        QCOMPARE(fixture.step(), 3);
        QTRY_VERIFY(fixture.item(QStringLiteral("errorBanner"))->isVisible());

        // So is the reason.
        QVERIFY(fixture.goToStep(2));
        fixture.dialog()->setProperty("matchedTime", "20:00:00");
        fixture.dialog()->setProperty("enteredTime", "20:01:00");
        fixture.dialog()->setProperty("endedTime", "20:20:00");
        fixture.dialog()->setProperty("reasonText", "");
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(fixture.dialog()->property("errorCode").toString(),
                 QStringLiteral("ERR_REASON_REQUIRED"));
        QCOMPARE(fixture.step(), 3);

        // A refusal from the Collector lands on the same banner.
        fixture.dialog()->setProperty("reasonText", "missed while offline");
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(creations.count(), 1);
        QVERIFY(fixture.dialog()->property("submitting").toBool());
        QVERIFY(fixture.goToStep(1));
        // The shell hands the text over as a player reads it (AppController::errorText):
        // the Collector's sentence, without its code.
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "rejectSubmission",
                Q_ARG(QVariant, ""), Q_ARG(QVariant, "ERR_TIME_ORDER"),
                Q_ARG(QVariant, QStringLiteral("匹配时间不能晚于进入副本的时间。")),
                Q_ARG(QVariant, false), Q_ARG(QVariant, false)));
        QCOMPARE(fixture.step(), 3);
        QVERIFY(!fixture.dialog()->property("submitting").toBool());
        QCOMPARE(fixture.dialog()->property("errorText").toString(),
                 QString::fromUtf8("匹配时间不能晚于进入副本的时间。"));
    }

    void aClickInsideTheDialogNeverReachesTheRowBeneathIt()
    {
        // The history rows sit under the modal dialog and listen with a TapHandler, as the
        // dialog's own chips do. A pick in the dialog must not also tap the row behind it:
        // that re-selects another run, and the correction is then saved onto that run.
        EditRunDialogFixture fixture;
        fixture.backgroundTapProbe = true;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(fixture.openForRun(run(QStringLiteral("run-a"), 70, 19, QStringLiteral("COMPLETED"))));
        QVERIFY(fixture.goToStep(2));
        QVERIFY(fixture.click(QStringLiteral("jobPick_21")));
        QCOMPARE(fixture.dialog()->property("jobIndex").toInt(), 2);
        QVERIFY(fixture.click(QStringLiteral("prevStepButton")));
        QVERIFY(fixture.click(QStringLiteral("resultPick_INTERRUPTED")));
        QCOMPARE(fixture.root->property("backgroundTaps").toInt(), 0);
    }

    // Audit 2026-11-03 L1-1: a new record was filed under 未知区服 - a separate
    // achievement - while step 1 promised it counted toward 「2000 次导随成就」,
    // a goal borrowed from another region. It now starts in the dashboard's
    // named region, else 国服, and the sentence names the region and its goal.
    void aNewRecordStartsInTheDashboardsRegionAndSaysWhichAchievementItCounts()
    {
        EditRunDialogFixture fixture;
        fixture.backend.setAchievement(QStringLiteral("TC"), 1500, 0);
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto *dialog = fixture.dialog();
        const auto openNew = [&] {
            QVERIFY(QMetaObject::invokeMethod(dialog, "openForCreate"));
        };
        const auto collected = [&] {
            QVariant fields;
            QMetaObject::invokeMethod(dialog, "collectFields", Q_RETURN_ARG(QVariant, fields));
            return qmlMap(fields);
        };

        // 全部区服 on the dashboard: 国服.
        fixture.controller.setRecordRegion(QString());
        openNew();
        QCOMPARE(dialog->property("recordRegion").toString(), QStringLiteral("CN"));
        QCOMPARE(collected().value(QStringLiteral("region")).toString(), QStringLiteral("CN"));
        QVERIFY2(dialog->property("progressExplanation").toString().contains(QString::fromUtf8("国服")),
                 qPrintable(dialog->property("progressExplanation").toString()));

        // Wait for the configured goal: the startup request can still publish the default TC row.
        fixture.controller.refreshAchievementRegions();
        QTRY_COMPARE(fixture.controller.achievementForRegion(QStringLiteral("TC"))
                         .value(QStringLiteral("goal_count")).toInt(), 1500);
        // A named region on the dashboard is the new record's, with that region's goal.
        fixture.controller.setRecordRegion(QStringLiteral("TC"));
        openNew();
        QCOMPARE(dialog->property("recordRegion").toString(), QStringLiteral("TC"));
        QCOMPARE(collected().value(QStringLiteral("region")).toString(), QStringLiteral("TC"));
        const QString tc = dialog->property("progressExplanation").toString();
        QVERIFY2(tc.contains(QString::fromUtf8("繁中服")) && tc.contains(QStringLiteral("1500")), qPrintable(tc));

        // 未知区服 is not a region a player picks on the dashboard to mean "this one".
        fixture.controller.setRecordRegion(QStringLiteral("UNKNOWN"));
        openNew();
        QCOMPARE(dialog->property("recordRegion").toString(), QStringLiteral("CN"));

        // Chosen in the wizard, it says the record counts only toward that separate progress.
        QVERIFY(QMetaObject::invokeMethod(dialog, "selectRegion", Q_ARG(QVariant, QVariant(QStringLiteral("UNKNOWN")))));
        const QString unknown = dialog->property("progressExplanation").toString();
        QVERIFY2(unknown.contains(QString::fromUtf8("未知区服")) && !unknown.contains(QStringLiteral("2000")),
                 qPrintable(unknown));
        QCOMPARE(collected().value(QStringLiteral("region")).toString(), QStringLiteral("UNKNOWN"));
        fixture.controller.setRecordRegion(QString());
    }

    // 动效: the incoming step slides in from the side it comes from; with the
    // system's animations off it lands at once.
    void stepSwitchSlidesTheIncomingStep()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(false), qPrintable(fixture.errors));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        QVERIFY(fixture.dialog()->property("stepAnimates").toBool());
        QCOMPARE(fixture.dialog()->property("stepProgress").toReal(), 1.0);

        QVERIFY(fixture.goToStep(2));
        QCOMPARE(fixture.dialog()->property("stepDirection").toInt(), 1);
        QVERIFY(fixture.dialog()->property("stepProgress").toReal() < 1.0);
        QQuickItem *step2 = fixture.item(QStringLiteral("wizardStep2"));
        QVERIFY(step2);
        QVERIFY(step2->isVisible());
        QVERIFY(step2->opacity() < 1.0);
        QTRY_COMPARE(fixture.dialog()->property("stepProgress").toReal(), 1.0);
        QCOMPARE(step2->opacity(), 1.0);

        QVERIFY(fixture.goToStep(1));
        QCOMPARE(fixture.dialog()->property("stepDirection").toInt(), -1);
        QTRY_COMPARE(fixture.dialog()->property("stepProgress").toReal(), 1.0);

        // Reduced motion: no in-between frame, ever.
        EditRunDialogFixture still;
        QVERIFY2(still.create(true), qPrintable(still.errors));
        QVERIFY(QMetaObject::invokeMethod(still.dialog(), "openForCreate"));
        QVERIFY(!still.dialog()->property("stepAnimates").toBool());
        QVERIFY(still.goToStep(3));
        QCOMPARE(still.dialog()->property("stepProgress").toReal(), 1.0);
        QCOMPARE(still.item(QStringLiteral("wizardStep3"))->opacity(), 1.0);
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(EditRunDialogBinding)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    EditRunDialogBindingTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "EditRunDialogBindingTests.moc"
