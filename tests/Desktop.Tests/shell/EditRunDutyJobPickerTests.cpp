// EditRunDialog's duty and job pickers: the step 2 filters, retired and unknown jobs, jobs grouped
// by role, recent duties and the catalogue-derived party size, difficulty and version. The rest of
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

/// A catalogue-shaped row, as DutyCatalog::allDuties() hands them out.
QVariantMap catalogueDuty(int contentId, const char *name, const char *category, int level,
                          int partySize, const char *difficulty, const char *version)
{
    return {{QStringLiteral("content_id"), contentId},
            {QStringLiteral("duty_name"), QString::fromUtf8(name)},
            {QStringLiteral("duty_category"), QString::fromUtf8(category)},
            {QStringLiteral("duty_level"), level},
            {QStringLiteral("party_size"), partySize},
            {QStringLiteral("difficulty"), QString::fromUtf8(difficulty)},
            {QStringLiteral("version"), QString::fromUtf8(version)}};
}


QJsonObject runRow(const QJsonValue &contentId, bool softDeleted = false)
{
    QJsonObject row;
    row.insert(QStringLiteral("content_id"), contentId);
    row.insert(QStringLiteral("soft_deleted"), softDeleted);
    return row;
}

QVariantList ids(std::initializer_list<int> values)
{
    QVariantList out;
    for (int value : values)
        out.append(value);
    return out;
}

} // namespace

namespace {
class EditRunDutyJobPickerTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
    }

    void keyboardChoosesFilteredDutyByOriginalIndex()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        fixture.dialog()->setProperty("dutyOptions", QVariantList{
            duty(70, QStringLiteral("铜铃铜山")), duty(72, QStringLiteral("水晶塔")),
            duty(71, QStringLiteral("石卫塔"))});
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        auto *window = fixture.window();
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        auto *first = fixture.item(QStringLiteral("wizardStep_1"));
        auto *second = fixture.item(QStringLiteral("wizardStep_2"));
        QVERIFY(first && second);
        first->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(second->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(fixture.dialog()->property("currentStep").toInt(), 2);

        auto *search = fixture.item(QStringLiteral("dutySearchField"));
        auto *list = fixture.item(QStringLiteral("dutyList"));
        QVERIFY(search && list);
        search->setProperty("text", QStringLiteral("塔"));
        QCOMPARE(fixture.visibleIds(), ids({71, 72}));
        QVERIFY(list->activeFocusOnTab());
        auto *body = fixture.item(QStringLiteral("wizardBody"));
        QVERIFY(body);
        window->setHeight(470);
        QTRY_VERIFY(body->property("contentHeight").toReal() > body->height());
        body->setProperty("contentY", body->property("contentHeight").toReal() - body->height());
        list->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(list->hasActiveFocus());
        QTRY_VERIFY(list->mapToItem(body, QPointF()).y() >= -0.5);
        QTRY_VERIFY(list->mapToItem(body, QPointF(0, list->height())).y() <= body->height() + 0.5);
        QTest::keyClick(window, Qt::Key_Down);
        QCOMPARE(list->property("currentIndex").toInt(), 1);
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 2);
        QTest::keyClick(window, Qt::Key_Up);
        QTest::keyClick(window, Qt::Key_Enter, Qt::KeypadModifier);
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 3);
        QTest::keyClick(window, Qt::Key_Down);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 2);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(!list->hasActiveFocus());
        search->setProperty("text", QStringLiteral("无匹配项"));
        QTRY_VERIFY(!list->activeFocusOnTab());
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 2);
    }

    void dutyFiltersNarrowByPartyLevelDifficultyAndSearch()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        fixture.dialog()->setProperty("dutyOptions", QVariantList{
            catalogueDuty(1, "天然要害沙斯塔夏溶洞", "四人迷宫", 15, 4, "普通", "2.x"),
            catalogueDuty(2, "伊弗利特歼殛战", "讨伐歼灭战", 50, 8, "极", "2.x"),
            catalogueDuty(3, "阿卡狄亚零式登天斗技场 轻量级1", "大型任务", 100, 8, "零式", "7.x"),
            catalogueDuty(4, "朱诺：第一巡行", "大型任务", 100, 24, "普通", "7.x"),
            catalogueDuty(5, "完成集团战训练！", "行会令", 10, 0, "普通", "2.x"),
            // A category a roulette never hands out: never listed.
            catalogueDuty(6, "金碟游乐场", "金碟游乐场", 15, 0, "普通", "2.x"),
            // No metadata at all: listed while every filter is 全部, and still selectable.
            duty(7, QStringLiteral("裸行")),
        });
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        QVERIFY(fixture.goToStep(2));
        QCOMPARE(fixture.visibleIds(), ids({5, 1, 2, 3, 4, 7}));
        QTRY_COMPARE(fixture.item(QStringLiteral("dutyCount"))->property("text").toString(),
                     QStringLiteral("共 6 个副本"));

        // 人数, through the segmented control itself.
        auto *party = fixture.item(QStringLiteral("partyFilter"));
        QVERIFY(party);
        const QList<QPair<QString, QVariantList>> parties = {
            {QStringLiteral("4"), ids({1})},
            {QStringLiteral("8"), ids({2, 3})},
            {QStringLiteral("24"), ids({4})},
            {QStringLiteral("0"), ids({5})},
        };
        for (const auto &[value, expected] : parties) {
            QVERIFY(QMetaObject::invokeMethod(party, "activated", Q_ARG(QVariant, QVariant(value))));
            QCOMPARE(fixture.dialog()->property("partyFilter").toString(), value);
            QCOMPARE(fixture.visibleIds(), expected);
        }

        // 难度 only shows for 全部 / 8 / 24, and a hidden row does not filter.
        fixture.dialog()->setProperty("difficultyFilter", QString::fromUtf8("极"));
        QVERIFY(!fixture.dialog()->property("showDifficultyFilter").toBool());
        QCOMPARE(fixture.visibleIds(), ids({5}));
        QTRY_VERIFY(!fixture.item(QStringLiteral("difficultyChip_all")));
        QVERIFY(QMetaObject::invokeMethod(party, "activated", Q_ARG(QVariant, QVariant(QString()))));
        QVERIFY(fixture.dialog()->property("showDifficultyFilter").toBool());
        QCOMPARE(fixture.visibleIds(), ids({2}));
        QVERIFY(fixture.click(QStringLiteral(u"difficultyChip_零式")));
        QCOMPARE(fixture.visibleIds(), ids({3}));
        QVERIFY(fixture.click(QStringLiteral(u"difficultyChip_普通")));
        QCOMPARE(fixture.visibleIds(), ids({5, 1, 4}));
        QVERIFY(fixture.click(QStringLiteral("difficultyChip_all")));
        QCOMPARE(fixture.visibleIds(), ids({5, 1, 2, 3, 4, 7}));

        // 等级.
        QVERIFY(fixture.click(QStringLiteral("levelChip_91-100")));
        QCOMPARE(fixture.dialog()->property("levelFilter").toString(), QStringLiteral("91-100"));
        QCOMPARE(fixture.visibleIds(), ids({3, 4}));
        QVERIFY(fixture.item(QStringLiteral("levelChip_91-100"))->property("checked").toBool());
        QVERIFY(!fixture.item(QStringLiteral("levelChip_all"))->property("checked").toBool());
        QVERIFY(fixture.click(QStringLiteral("levelChip_1-50")));
        QCOMPARE(fixture.visibleIds(), ids({5, 1, 2}));
        auto *allLevels = fixture.item(QStringLiteral("levelChip_all"));
        QVERIFY(allLevels);
        fixture.window()->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(fixture.window()));
        allLevels->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(allLevels->hasActiveFocus());
        QSignalSpy picked(allLevels, SIGNAL(picked()));
        QTest::keyClick(fixture.window(), Qt::Key_Enter, Qt::KeypadModifier);
        QCOMPARE(picked.count(), 1);
        QCOMPARE(fixture.visibleIds(), ids({5, 1, 2, 3, 4, 7}));

        // 搜索: name, exact level, version, expansion name.
        const QList<QPair<QString, QVariantList>> searches = {
            {QStringLiteral("朱诺"), ids({4})},
            {QStringLiteral("100"), ids({3, 4})},
            {QStringLiteral("7.2"), ids({3, 4})},
            {QStringLiteral("7.x"), ids({3, 4})},
            {QStringLiteral("2"), ids({5, 1, 2})},
            {QStringLiteral("金曦"), ids({3, 4})},
            {QStringLiteral("讨伐"), ids({2})},
            {QStringLiteral("裸"), ids({7})},
            {QStringLiteral("  沙斯塔夏 "), ids({1})},
        };
        auto *search = fixture.item(QStringLiteral("dutySearchField"));
        QVERIFY(search);
        for (const auto &[query, expected] : searches) {
            search->setProperty("text", query);
            QCOMPARE(fixture.dialog()->property("dutyQuery").toString(), query);
            QCOMPARE(fixture.visibleIds(), expected);
        }
        search->setProperty("text", QStringLiteral("90"));
        QVERIFY(fixture.visibleIds().isEmpty());
        QTRY_VERIFY(fixture.item(QStringLiteral("dutyListEmpty"))->isVisible());
        QCOMPARE(fixture.item(QStringLiteral("dutyCount"))->property("text").toString(),
                 QStringLiteral("共 0 个副本"));

        // The bare row is selectable and keeps its option index whatever the filters do.
        search->setProperty("text", QStringLiteral("裸"));
        QVERIFY(fixture.click(QStringLiteral("dutyRow_7")));
        const int bareIndex = fixture.dialog()->property("dutyIndex").toInt();
        QCOMPARE(bareIndex, 6);
        QCOMPARE(fixture.selectedDutyName(), QStringLiteral("裸行"));
        search->setProperty("text", QString());
        QVERIFY(QMetaObject::invokeMethod(party, "activated", Q_ARG(QVariant, QVariant(QStringLiteral("24")))));
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), bareIndex);
        QCOMPARE(fixture.selectedDutyName(), QStringLiteral("裸行"));

        // Reopening resets the filters.
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        QCOMPARE(fixture.dialog()->property("partyFilter").toString(), QString());
        QCOMPARE(fixture.dialog()->property("dutyQuery").toString(), QString());
        QCOMPARE(fixture.dialog()->property("dutyIndex").toInt(), 0);
        QCOMPARE(fixture.visibleIds().size(), 6);
    }

    void editingARetiredJobPreservesItUntilThePlayerChangesIt_data()
    {
        QTest::addColumn<int>("retiredJobId");
        QTest::addColumn<QString>("retiredJobName");
        QTest::newRow("blue mage") << 36 << QStringLiteral("青魔法师");
        QTest::newRow("beastmaster") << 43 << QStringLiteral("驯兽师");
        QTest::newRow("unmapped historical job") << 99999 << QStringLiteral("旧职业");
    }

    void editingARetiredJobPreservesItUntilThePlayerChangesIt()
    {
        QFETCH(int, retiredJobId);
        QFETCH(QString, retiredJobName);
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("retired-job"), 70, retiredJobId, QStringLiteral("COMPLETED"));
        value.insert(QStringLiteral("duty_name"), QStringLiteral("伊库拉尔堡垒"));
        value.insert(QStringLiteral("job_name"), retiredJobName);
        value.insert(QStringLiteral("role"), QStringLiteral("DPS"));
        QVERIFY(fixture.openForRun(value));

        const auto options = qmlList(fixture.dialog()->property("jobOptionList"));
        const auto retained = qmlMap(options.at(fixture.dialog()->property("jobIndex").toInt()));
        QCOMPARE(retained.value(QStringLiteral("job_id")).toInt(), retiredJobId);
        QVERIFY(retained.value(QStringLiteral("preservesRunJob")).toBool());
        QCOMPARE(qmlMap(fixture.dialog()->property("formState")).value(QStringLiteral("job_name")).toString(),
                 retiredJobName);
        // The old value is labelled separately, not added back to an eligible role group.
        const auto groups = qmlList(fixture.dialog()->property("jobGroups"));
        QCOMPARE(qmlMap(groups.first()).value(QStringLiteral("role")).toString(), QStringLiteral("原记录"));
        for (qsizetype i = 1; i < groups.size(); ++i) {
            const QVariantList jobs = qmlList(qmlMap(groups.at(i)).value(QStringLiteral("jobs")));
            for (const auto &row : jobs)
                QVERIFY(qmlMap(row).value(QStringLiteral("job_id")).toInt() != retiredJobId);
        }

        QSignalSpy corrections(fixture.dialog(), SIGNAL(correctRequested(QVariant,QString)));
        fixture.dialog()->setProperty("noteText", QStringLiteral("只修改备注"));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 1);
        const auto noteChanges = qmlMap(corrections.at(0).at(0));
        QCOMPARE(noteChanges.value(QStringLiteral("note")).toString(), QStringLiteral("只修改备注"));
        for (const auto *key : {"job_id", "job_name", "role"})
            QVERIFY2(!noteChanges.contains(QString::fromLatin1(key)), key);

        // Explicitly choosing an eligible job still changes the stored job.
        QVERIFY(fixture.openForRun(value));
        QVERIFY(fixture.goToStep(2));
        QVERIFY(fixture.click(QStringLiteral("jobPick_19")));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 2);
        const auto jobChanges = qmlMap(corrections.at(1).at(0));
        QCOMPARE(jobChanges.value(QStringLiteral("job_id")).toInt(), 19);
        // The name is the Collector's to derive from the id; the contract carries no job_name.
        QVERIFY(!jobChanges.contains(QStringLiteral("job_name")));

        // Choosing 未知 is an explicit clear, unlike an unrelated note edit.
        QVERIFY(fixture.openForRun(value));
        QVERIFY(fixture.goToStep(2));
        QVERIFY(fixture.click(QStringLiteral("jobUnknownChip")));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "submit"));
        QCOMPARE(corrections.count(), 3);
        const auto clearedJob = qmlMap(corrections.at(2).at(0));
        QVERIFY(clearedJob.contains(QStringLiteral("job_id")));
        QVERIFY(clearedJob.value(QStringLiteral("job_id")).isNull());

        // A reused dialog must not leak the old job into a newly created record.
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        QCOMPARE(fixture.dialog()->property("jobIndex").toInt(), 0);
        const QVariantList jobOptions = qmlList(fixture.dialog()->property("jobOptionList"));
        for (const auto &row : jobOptions) {
            const auto option = qmlMap(row);
            QVERIFY(!option.value(QStringLiteral("preservesRunJob")).toBool());
            QVERIFY(option.value(QStringLiteral("job_id")).toInt() != retiredJobId);
        }
    }

    void changingOnlyTheJobIdSubmitsACorrection_data()
    {
        QTest::addColumn<bool>("withImage");
        QTest::newRow("job only") << false;
        QTest::newRow("job and image") << true;
    }

    void changingOnlyTheJobIdSubmitsACorrection()
    {
        QFETCH(bool, withImage);
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("job-id"), 70, 19, QStringLiteral("COMPLETED"));
        value.insert(QStringLiteral("duty_name"), QStringLiteral("伊库拉尔堡垒"));
        value.insert(QStringLiteral("job_name"), QStringLiteral("战士"));
        QVERIFY(fixture.openForRun(value));
        // The catalogue calls job 19 骑士. Merely opening this imported row
        // must not count that display difference as an edited job.
        QVERIFY(qmlList(fixture.dialog()->property("diffRows")).isEmpty());
        QVERIFY(fixture.goToStep(2));
        QVERIFY(fixture.click(QStringLiteral("jobPick_21")));
        if (withImage)
            QVERIFY(fixture.dialog()->setProperty("pendingImageAdds",
                    QVariantList{QVariantMap{{QStringLiteral("path"), QStringLiteral("pending.png")}}}));
        QCOMPARE(qmlList(fixture.dialog()->property("diffRows")).size(), 1);
        const auto changes = fixture.submitCorrection();
        QCOMPARE(changes.value(QStringLiteral("job_id")).toInt(), 21);
        QVERIFY(!changes.contains(QStringLiteral("job_name")));
    }

    void anUnknownJobCanStillBeFilledFromEligibleJobs()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto value = run(QStringLiteral("unknown-job"), 70, 0, QStringLiteral("COMPLETED"));
        value.insert(QStringLiteral("duty_name"), QStringLiteral("伊库拉尔堡垒"));
        value.insert(QStringLiteral("job_id"), QVariant());
        value.insert(QStringLiteral("job_name"), QStringLiteral("未知"));
        value.insert(QStringLiteral("role"), QStringLiteral("UNKNOWN"));
        QVERIFY(fixture.openForRun(value));
        QCOMPARE(fixture.dialog()->property("jobIndex").toInt(), 0);
        QCOMPARE(qmlList(fixture.dialog()->property("jobOptionList")).size(), 4);
        QVERIFY(fixture.goToStep(2));
        QVERIFY(fixture.item(QStringLiteral("jobUnknownChip"))->property("checked").toBool());
        QVERIFY(fixture.click(QStringLiteral("jobPick_24")));
        const auto changes = fixture.submitCorrection();
        QVERIFY(!changes.isEmpty());
        QCOMPARE(changes.value(QStringLiteral("job_id")).toInt(), 24);
        QVERIFY(!changes.contains(QStringLiteral("job_name")));
    }

    void jobsAreGroupedByRoleInLegendOrder()
    {
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVariantMap scholar = job(28, QStringLiteral("学者"));
        scholar.insert(QStringLiteral("role_group"), QStringLiteral("治疗"));
        scholar.insert(QStringLiteral("abbreviation"), QStringLiteral("SCH"));
        fixture.dialog()->setProperty("jobOptions", QVariantList{
            job(24, QStringLiteral("白魔法师")), job(19, QStringLiteral("骑士")), scholar,
            job(99999, QStringLiteral("没有职能的职业"))});
        const auto groups = qmlList(fixture.dialog()->property("jobGroups"));
        QStringList roles;
        for (const QVariant &group : groups)
            roles.append(qmlMap(group).value(QStringLiteral("role")).toString());
        QCOMPARE(roles, QStringList({QStringLiteral("坦克"), QStringLiteral("治疗"),
                                     QStringLiteral("其他")}));
        const auto healers = qmlList(qmlMap(groups.at(1)).value(QStringLiteral("jobs")));
        QCOMPARE(healers.size(), 2);
        QCOMPARE(qmlMap(healers.at(0)).value(QStringLiteral("option_index")).toInt(), 1);
        QCOMPARE(qmlMap(healers.at(1)).value(QStringLiteral("abbreviation")).toString(),
                 QStringLiteral("SCH"));
        QCOMPARE(qmlMap(groups.at(0)).value(QStringLiteral("token")).toString(),
                 mr::JobCatalog::tokenForRoleGroup(QStringLiteral("坦克")));

        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        QVERIFY(fixture.goToStep(2));
        QVERIFY(fixture.click(QStringLiteral("jobPick_28")));
        QCOMPARE(fixture.dialog()->property("jobIndex").toInt(), 3);
        QVERIFY(fixture.click(QStringLiteral("jobPick_99999")));
        QCOMPARE(fixture.dialog()->property("jobIndex").toInt(), 4);
        QVariant name;
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "selectedJobName",
                                          Q_RETURN_ARG(QVariant, name)));
        QCOMPARE(name.toString(), QStringLiteral("没有职能的职业"));
    }

    void recentDutiesAreDistinctCatalogueRowsNewestFirst()
    {
        QJsonArray runs;
        runs.append(runRow(17));
        runs.append(runRow(17));
        runs.append(runRow(QJsonValue(QJsonValue::Null)));
        runs.append(runRow(999999));
        runs.append(runRow(56, true));
        for (int id : {4, 2, 3, 11, 15, 239})
            runs.append(runRow(id));
        const QVariantList recent = mr::AppController::recentDutiesFromRuns(runs, 5);
        QVariantList got;
        for (const QVariant &row : recent)
            got.append(row.toMap().value(QStringLiteral("content_id")).toInt());
        QCOMPARE(got, ids({17, 4, 2, 3, 11}));
        const QVariantMap first = recent.first().toMap();
        QCOMPARE(first.value(QStringLiteral("duty_name")).toString(),
                 mr::DutyCatalog::shared()->lookup(17).value(QStringLiteral("duty_name")).toString());
        QCOMPARE(first.value(QStringLiteral("party_size")).toInt(), 4);
        QVERIFY(mr::AppController::recentDutiesFromRuns(runs, 2).size() == 2);
        QVERIFY(mr::AppController::recentDutiesFromRuns(QJsonArray(), 5).isEmpty());

        // Through the mock backend and into the dialog's chips.
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        fixture.dialog()->setProperty("dutyOptions", fixture.controller.dutyCatalogOptions());
        QSignalSpy changed(&fixture.controller, &mr::AppController::recentDutiesChanged);
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        QTRY_COMPARE_WITH_TIMEOUT(changed.count(), 1, 5000);
        const QVariantList fromMock = fixture.controller.recentDuties();
        QCOMPARE(fromMock.size(), 5);
        QSet<qint64> distinct;
        for (const QVariant &row : fromMock)
            distinct.insert(row.toMap().value(QStringLiteral("content_id")).toLongLong());
        QCOMPARE(distinct.size(), 5);
        // The newest mock run is the alliance raid placed on it.
        QCOMPARE(fromMock.first().toMap().value(QStringLiteral("content_id")).toInt(), 1015);
        QCOMPARE(fromMock.first().toMap().value(QStringLiteral("party_size")).toInt(), 24);

        // With the dashboard on 全部区服 a new record starts in 国服 (audit 2026-11-03
        // L1-1), so its CN history is offered at once; 未知区服 offers none.
        QCOMPARE(fixture.dialog()->property("recordRegion").toString(), QStringLiteral("CN"));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "selectRegion", Q_ARG(QVariant, QVariant(QStringLiteral("UNKNOWN")))));
        QVERIFY(qmlList(fixture.dialog()->property("recentDutyOptions")).isEmpty());
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "selectRegion", Q_ARG(QVariant, QVariant(QStringLiteral("CN")))));
        const auto chips = qmlList(fixture.dialog()->property("recentDutyOptions"));
        QCOMPARE(chips.size(), 5);
        QVERIFY(fixture.goToStep(2));
        QVERIFY(fixture.click(QStringLiteral("recentDuty_1015")));
        QCOMPARE(fixture.selectedDutyName(), QStringLiteral("朱诺：第一巡行"));
        QVERIFY(fixture.item(QStringLiteral("recentDuty_1015"))->property("checked").toBool());
        // Hidden while searching.
        QVERIFY(fixture.item(QStringLiteral("recentDuties"))->isVisible());
        fixture.dialog()->setProperty("dutyQuery", QStringLiteral("巡行"));
        QVERIFY(!fixture.item(QStringLiteral("recentDuties"))->isVisible());

        // A refreshed list that did not change does not notify again.
        QVERIFY(QMetaObject::invokeMethod(&fixture.controller, "refreshRecentDuties"));
        QTest::qWait(300);
        QCOMPARE(changed.count(), 1);
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "selectRegion", Q_ARG(QVariant, QVariant(QStringLiteral("TC")))));
        QVERIFY(qmlList(fixture.dialog()->property("recentDutyOptions")).isEmpty());
    }

    void dutyCatalogDerivesPartySizeDifficultyAndVersion()
    {
        using mr::DutyCatalog;
        const auto u = [](const char *text) { return QString::fromUtf8(text); };
        QCOMPARE(DutyCatalog::partySizeGroup(u("四人迷宫"), QVariant()), 4);
        QCOMPARE(DutyCatalog::partySizeGroup(u("讨伐歼灭战"), 4), 8);
        QCOMPARE(DutyCatalog::partySizeGroup(u("团队任务"), QVariant()), 24);
        QCOMPARE(DutyCatalog::partySizeGroup(u("大型任务"), 24), 24);
        QCOMPARE(DutyCatalog::partySizeGroup(u("大型任务"), 8), 8);
        QCOMPARE(DutyCatalog::partySizeGroup(u("大型任务"), QVariant()), 8);
        QCOMPARE(DutyCatalog::partySizeGroup(u("大型任务"), QVariant::fromValue(nullptr)), 8);
        QCOMPARE(DutyCatalog::partySizeGroup(u("行会令"), 4), 0);
        QCOMPARE(DutyCatalog::partySizeGroup(u("PVP"), 8), 0);
        QCOMPARE(DutyCatalog::partySizeGroup(QString(), 4), 0);

        for (const char *name : {"伊弗利特歼殛战", "佐拉加歼殛战", "永恒女王忆想歼灭战", "终极之战",
                                 "神龙幻巧战", "究极神兵假想作战", "白虎诗魂战", "火龙上位狩猎战",
                                 "圆桌骑士幻想歼灭战", "尼德霍格传奇征龙战", "红宝石神兵狂想作战",
                                 "博兹雅堡垒追忆战", "永远之暗悲惶歼灭战"})
            QVERIFY2(DutyCatalog::difficultyForName(u(name)) == u("极"), name);
        for (const char *name : {"伊弗利特讨伐战", "佐拉加歼灭战", "究极神兵破坏作战", "终结之战",
                                 "白虎镇魂战", "火龙狩猎战", "尼德霍格征龙战", "天然要害沙斯塔夏溶洞",
                                 "朱诺：第一巡行", ""})
            QVERIFY2(DutyCatalog::difficultyForName(u(name)) == u("普通"), name);
        QCOMPARE(DutyCatalog::difficultyForName(u("阿卡狄亚零式登天斗技场 轻量级1")), u("零式"));
        QCOMPARE(DutyCatalog::difficultyForName(u("欧米茄零式时空狭缝 德尔塔幻境1")), u("零式"));

        QCOMPARE(DutyCatalog::versionForExpansion(QStringLiteral("A Realm Reborn")), QStringLiteral("2.x"));
        QCOMPARE(DutyCatalog::versionForExpansion(QStringLiteral("Heavensward")), QStringLiteral("3.x"));
        QCOMPARE(DutyCatalog::versionForExpansion(QStringLiteral("Stormblood")), QStringLiteral("4.x"));
        QCOMPARE(DutyCatalog::versionForExpansion(QStringLiteral("Shadowbringers")), QStringLiteral("5.x"));
        QCOMPARE(DutyCatalog::versionForExpansion(QStringLiteral("Endwalker")), QStringLiteral("6.x"));
        QCOMPARE(DutyCatalog::versionForExpansion(QStringLiteral("Dawntrail")), QStringLiteral("7.x"));
        QCOMPARE(DutyCatalog::versionForExpansion(QStringLiteral("UNKNOWN")), QString());

        // The bundled table, joined with the data file's party_size.
        const DutyCatalog *catalog = DutyCatalog::shared();
        const QVariantMap alliance = catalog->lookup(1015);
        QCOMPARE(alliance.value(QStringLiteral("duty_category")).toString(), u("团队任务"));
        QCOMPARE(alliance.value(QStringLiteral("party_size")).toInt(), 24);
        QCOMPARE(alliance.value(QStringLiteral("difficulty")).toString(), u("普通"));
        QCOMPARE(alliance.value(QStringLiteral("version")).toString(), QStringLiteral("7.x"));
        QCOMPARE(catalog->lookup(986).value(QStringLiteral("party_size")).toInt(), 8);
        QCOMPARE(catalog->lookup(986).value(QStringLiteral("difficulty")).toString(), u("零式"));
        QCOMPARE(catalog->lookup(1017).value(QStringLiteral("difficulty")).toString(), u("极"));
        QCOMPARE(catalog->lookup(56).value(QStringLiteral("party_size")).toInt(), 8);
        QCOMPARE(catalog->lookup(4).value(QStringLiteral("party_size")).toInt(), 4);
        QCOMPARE(catalog->lookup(4).value(QStringLiteral("version")).toString(), QStringLiteral("2.x"));

        QHash<int, int> parties;
        QHash<QString, int> difficulties;
        const QStringList roulette = {u("四人迷宫"), u("讨伐歼灭战"), u("大型任务"), u("团队任务"),
                                      u("行会令")};
        const QVariantList duties = catalog->allDuties();
        for (const QVariant &value : duties) {
            const QVariantMap row = value.toMap();
            if (!roulette.contains(row.value(QStringLiteral("duty_category")).toString()))
                continue;
            ++parties[row.value(QStringLiteral("party_size")).toInt()];
            ++difficulties[row.value(QStringLiteral("difficulty")).toString()];
        }
        QCOMPARE(parties.value(4), 103);
        QCOMPARE(parties.value(8), 244);
        QCOMPARE(parties.value(24), 19);
        QCOMPARE(parties.value(0), 14);
        QCOMPARE(difficulties.value(u("极")), 47);
        QCOMPARE(difficulties.value(u("零式")), 64);
        QCOMPARE(difficulties.value(u("普通")), 269);
    }

    // Audit 2026-11-03 L1-3: data/duties/tc.*.json carries no party_size, and every
    // TC 大型任务 row was filed under 其他 with the 行会令 badge 「令」. A row borrows
    // the size another region's catalogue gives the same content id, as the
    // Collector's catalogue composition does (H2-2); with none to borrow, the size
    // stays unknown, never 「令」.
    void aTraditionalChineseRaidBorrowsItsPartySize()
    {
        using mr::DutyCatalog;
        const auto u = [](const char *text) { return QString::fromUtf8(text); };
        const DutyCatalog *catalog = DutyCatalog::shared();
        // A standard alliance raid: CN and GLOBAL both state 24 for content 92.
        const QVariantMap labyrinth = catalog->lookup(92, QStringLiteral("TC"));
        QCOMPARE(labyrinth.value(QStringLiteral("region")).toString(), QStringLiteral("TC"));
        QCOMPARE(labyrinth.value(QStringLiteral("party_size")).toInt(), 24);
        QCOMPARE(labyrinth.value(QStringLiteral("duty_category")).toString(), u("团队任务"));
        const QVariantMap alliance = catalog->lookup(1015, QStringLiteral("TC"));
        QCOMPARE(alliance.value(QStringLiteral("region")).toString(), QStringLiteral("TC"));
        QCOMPARE(alliance.value(QStringLiteral("party_size")).toInt(), 24);
        QCOMPARE(alliance.value(QStringLiteral("duty_category")).toString(), u("团队任务"));
        QCOMPARE(catalog->displayedCategory({{QStringLiteral("region"), QStringLiteral("TC")},
                                             {QStringLiteral("content_id"), 1015},
                                             {QStringLiteral("duty_category"), u("大型任务")}}),
                 u("团队任务"));
        const QVariantMap savage = catalog->lookup(986, QStringLiteral("TC"));
        QCOMPARE(savage.value(QStringLiteral("party_size")).toInt(), 8);
        QCOMPARE(savage.value(QStringLiteral("duty_category")).toString(), u("大型任务"));
        int raids = 0;
        const QVariantList tcDuties = catalog->allDuties(QStringLiteral("TC"));
        for (const QVariant &value : tcDuties) {
            const QVariantMap row = value.toMap();
            const QString category = row.value(QStringLiteral("duty_category")).toString();
            if (category != u("大型任务") && category != u("团队任务"))
                continue;
            ++raids;
            const int size = row.value(QStringLiteral("party_size")).toInt();
            QVERIFY2(size == 8 || size == 24, qPrintable(row.value(QStringLiteral("duty_name")).toString()));
        }
        QVERIFY(raids > 100);

        // In the wizard, 繁中服's raids are where the 8人本 / 24人本 filters look.
        EditRunDialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "openForCreate"));
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "selectRegion", Q_ARG(QVariant, QVariant(QStringLiteral("TC")))));
        fixture.dialog()->setProperty("dutyOptions", fixture.controller.dutyChoicesForRegion(QStringLiteral("TC")));
        fixture.dialog()->setProperty("partyFilter", QStringLiteral("24"));
        QVERIFY(fixture.visibleIds().contains(1015));
        QVERIFY(fixture.visibleIds().contains(92));
        fixture.dialog()->setProperty("partyFilter", QStringLiteral("8"));
        QVERIFY(fixture.visibleIds().contains(986));
        fixture.dialog()->setProperty("partyFilter", QStringLiteral("0"));
        QVERIFY(!fixture.visibleIds().contains(1015));
        QVERIFY(!fixture.visibleIds().contains(986));
        QVariant icon;
        QVERIFY(QMetaObject::invokeMethod(fixture.dialog(), "partyIcon", Q_RETURN_ARG(QVariant, icon),
                                          Q_ARG(QVariant, QVariant())));
        QCOMPARE(icon.toString(), QStringLiteral("·"));
    }

};
} // namespace

MR_DESKTOP_TEST_SUITE(EditRunDutyJobPicker)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    EditRunDutyJobPickerTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "EditRunDutyJobPickerTests.moc"
