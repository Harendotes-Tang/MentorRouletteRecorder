// 副本提醒与导随宏's editor on the shipping main window: the example macros that start one, the
// form as the Design artifact draws it and what it keeps that it does not show, the reasons a save
// is refused, and a refused draft kept for the player. The rest of the dialog is
// DutyCommunityTests.cpp.
//
// The scene is the statistics float's (StatisticsSceneFixture.h), opened on Main.qml.

#include "DesktopTestRunner.h"
#include "DutyCommunitySceneFixture.h"
#include "TestCollectorGuard.h"
#include "BundledFonts.h"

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
class DutyCommunityEditorTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void communityExamplesStartNamedMacros();
    void stageSuggestionsOwnKeysWhileEditing();
    void jobGroupTracksKeyboardSelection();
    void communityEditorFollowsTheDesign();
    void communityEditorSaysWhyASaveIsRefused();
    void closedDialogRetainsRefusedDraft();
    void consecutiveRefusalsPreserveBothDrafts();
};

/// The revision \a id has in the local list, 0 before it is saved: the Collector (and the mock)
/// refuses a save made from another one.
int localRevision(QObject *dialog, const QString &id)
{
    const QVariantList rows = qmlList(dialog->property("localRows"));
    for (const QVariant &entry : rows) {
        const QVariantMap row = qmlMap(entry);
        if (qmlMap(row.value(QStringLiteral("content"))).value(QStringLiteral("id")) == id)
            return row.value(QStringLiteral("revision")).toInt();
    }
    return 0;
}

/// \a item as the local list holds it, at its current revision.
QVariantMap editedRow(QObject *dialog, const QVariantMap &item)
{
    return QVariantMap{{QStringLiteral("content"), item},
                       {QStringLiteral("revision"), localRevision(dialog, item.value(QStringLiteral("id")).toString())},
                       {QStringLiteral("position"), 3}, {QStringLiteral("favorite"), true}};
}

/// The rest of communityEditorFollowsTheDesign, on the entry it saved three times.
void checkEditorKeepsWhatItDoesNotShow(Scene &scene, QObject *dialog, QVariantMap &content, QSignalSpy &saved,
                                       QObject *saveShortcut)
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    const QString id = content.value(QStringLiteral("id")).toString();
    const auto revisionNow = [&] { return localRevision(dialog, id); };
    const auto rowOf = [&](const QVariantMap &item) { return editedRow(dialog, item); };
    const auto field = [&](const char *name) { return scene.item(QString::fromLatin1(name), true); };
    // The mock reopens its modal automatic-recording alert after a save; a modal popup on top
    // takes the keyboard and blocks the dialog's shortcuts, as it would for a player.
    const auto keysToEditor = [&] {
        QObject *alert = scene.root->findChild<QObject *>(QStringLiteral("automaticRecordingAlert"));
        if (alert && alert->property("visible").toBool())
            QMetaObject::invokeMethod(alert, "close");
        scene.mainWindow()->requestActivate();
        if (!QTest::qWaitForWindowActive(scene.mainWindow()) || (alert && !QTest::qWaitFor([&] {
                return !alert->property("visible").toBool(); })))
            return false;
        QQuickItem *title = scene.item(QStringLiteral("dutyCommunityEditorTitle"), true);
        title->forceActiveFocus();
        return QTest::qWaitFor([&] { return title->hasActiveFocus(); });
    };

    // A version written by hand is shown under the range and can be cleared, as can 职业. An
    // edited BOSS / 阶段 longer than the boss may be is refused under the field.
    content.insert(QStringLiteral("game_version"), s("7.x 以后"));
    content.insert(QStringLiteral("boss"), QString(45, QLatin1Char('B')));
    content.insert(QStringLiteral("phase"), QString(40, QLatin1Char('P')));
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, rowOf(content))));
    QTRY_VERIFY(field("dutyCommunityEditorVersionByHand"));
    QVERIFY(visibleText(field("dutyCommunityEditorVersionByHand"), s("原来写的是「7.x 以后」")));
    QTRY_COMPARE(field("dutyCommunityEditorVersionFrom")->property("currentValue").toString(), QString());
    for (const char *byHand : {"dutyCommunityEditorVersionByHand", "dutyCommunityEditorRoleByHand"}) {
        // Clearing the first row moves the second up. Under load the layout can still be settling
        // when the click is aimed (the 1.10.0-beta.2 package run missed it), so wait until 清除
        // stays put between two polls before clicking where it is.
        QPointF aim(-1, -1);
        QVERIFY2(QTest::qWaitFor([&] {
            QQuickItem *clear = visibleText(field(byHand), s("清除"));
            if (!clear) return false;
            const QPointF now = clear->mapToScene(QPointF(clear->width() / 2, clear->height() / 2));
            const bool settled = now == aim;
            aim = now;
            return settled;
        }), byHand);
        QTest::mouseClick(scene.mainWindow(), Qt::LeftButton, {}, aim.toPoint());
        QTRY_VERIFY2(!field(byHand), byHand);
    }
    QQuickItem *stage = field("dutyCommunityEditorStage");
    const QString joined = stage->property("text").toString();
    stage->setProperty("text", joined.left(joined.size() - 1) + QLatin1Char('!'));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QCOMPARE(saved.count(), 0);
    QVERIFY(field("dutyCommunityEditorStageProblem"));
    stage->setProperty("text", s("尾王"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QCOMPARE(saved.count(), 1);
    QVariantMap item = qmlMap(saved.takeFirst().at(0)).value(QStringLiteral("content")).toMap();
    QCOMPARE(item.value(QStringLiteral("game_version")).toString(), QString());
    QCOMPARE(item.value(QStringLiteral("role")).toString(), QString());
    QTRY_VERIFY(dialog->property("mode").toString() == QStringLiteral("view"));
    QTRY_COMPARE(revisionNow(), 4);
    QTest::qWait(50);

    // A 职能 chosen whole is kept as the group, so later jobs count too (Design: 职业怎么存). A
    // backwards range already stored does not stop other edits.
    content.insert(QStringLiteral("game_version"), QStringLiteral("7.3-6.0"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, rowOf(content))));
    QTRY_VERIFY(field("dutyCommunityEditorJobs"));
    QQuickItem *jobs = field("dutyCommunityEditorJobs");
    for (const char *tank : {"PLD", "WAR", "DRK", "GNB"})
        QVERIFY(QMetaObject::invokeMethod(jobs, "toggle", Q_ARG(QVariant, QString::fromLatin1(tank))));
    QVERIFY(QMetaObject::invokeMethod(jobs, "toggle", Q_ARG(QVariant, QStringLiteral("HEALER"))));
    QCOMPARE(jobs->property("displayText").toString(), s("坦克、治疗"));
    QVERIFY(QMetaObject::invokeMethod(jobs, "toggle", Q_ARG(QVariant, QStringLiteral("WHM"))));
    QVERIFY(!field("dutyCommunityEditorVersionProblem"));

    // 插入: a command starts a line or takes an empty one, a placeholder goes at the cursor.
    QQuickItem *bodyEdit = field("dutyCommunityEditorBodyEdit");
    field("dutyCommunityEditorBody")->setProperty("text", QString());
    QVERIFY(QMetaObject::invokeMethod(bodyEdit, "insert", Q_ARG(QVariant, QStringLiteral("/p")), Q_ARG(QVariant, true)));
    QVERIFY(QMetaObject::invokeMethod(bodyEdit, "insert", Q_ARG(QVariant, QStringLiteral("<se.1>")), Q_ARG(QVariant, false)));
    QVERIFY(QMetaObject::invokeMethod(bodyEdit, "insert", Q_ARG(QVariant, QStringLiteral("/e")), Q_ARG(QVariant, true)));
    QCOMPARE(field("dutyCommunityEditorBody")->property("text").toString(), QStringLiteral("/p <se.1>\n/e "));

    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QCOMPARE(saved.count(), 1);
    item = qmlMap(saved.takeFirst().at(0)).value(QStringLiteral("content")).toMap();
    QCOMPARE(item.value(QStringLiteral("role")).toString(), QStringLiteral("TANK,SCH,AST,SGE"));
    QCOMPARE(item.value(QStringLiteral("game_version")).toString(), QStringLiteral("7.3-6.0"));
    QTRY_VERIFY(dialog->property("mode").toString() == QStringLiteral("view"));
    QTRY_COMPARE(revisionNow(), 5);
    QTest::qWait(50);

    // Esc goes back to the list without saving (Design: Esc 或左上角回到列表).
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, rowOf(content))));
    QTRY_VERIFY(field("dutyCommunityEditorTitle"));
    QVERIFY(keysToEditor());
    QTest::keyClick(scene.mainWindow(), Qt::Key_Escape);
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
    QCOMPARE(saved.count(), 0);
    QVERIFY(dialog->property("visible").toBool());
    QVERIFY(!saveShortcut->property("enabled").toBool());

    // The owner's three cases, as stored and as the detail shows them.
    const auto call = [&](const char *function, const QVariant &first, const QVariant &second = {}) {
        QVariant result;
        const bool called = second.isValid()
            ? QMetaObject::invokeMethod(dialog, function, Q_RETURN_ARG(QVariant, result), Q_ARG(QVariant, first),
                                        Q_ARG(QVariant, second))
            : QMetaObject::invokeMethod(dialog, function, Q_RETURN_ARG(QVariant, result), Q_ARG(QVariant, first));
        return called ? result.toString() : QStringLiteral("<not called>");
    };
    QCOMPARE(call("versionValue", QString(), QStringLiteral("6.0")), QStringLiteral("-6.0"));
    QCOMPARE(call("versionValue", QStringLiteral("6.0"), QStringLiteral("7.3")), QStringLiteral("6.0-7.3"));
    QCOMPARE(call("versionValue", QStringLiteral("7.3"), QString()), QStringLiteral("7.3-"));
    QCOMPARE(call("versionLabel", QStringLiteral("-6.0")), s("到 6.0"));
    QCOMPARE(call("versionLabel", QStringLiteral("6.0-7.3")), s("6.0 → 7.3"));
    QCOMPARE(call("versionLabel", QStringLiteral("7.3-")), s("7.3 → 最新"));
    QCOMPARE(call("versionLabel", s("7.x 以后")), s("7.x 以后"));
    QCOMPARE(call("jobsLabel", QStringLiteral("PLD,WAR")), s("骑士、战士"));
    QCOMPARE(call("jobsLabel", QStringLiteral("TANK,BRD")), s("坦克、吟游诗人"));
    QCOMPARE(call("jobsLabel", QStringLiteral("MT")), QStringLiteral("MT"));
}

} // namespace

void DutyCommunityEditorTests::initTestCase()
{
    QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence()));
    registerSceneQmlTypes();
}

// The examples are the owner's macros (2026-11-22): the card shows the name and the first
// line, and picking one opens the editor with that name and the whole macro. Every example
// must pass the Collector's macro rules, or saving it would be refused.
void DutyCommunityEditorTests::communityExamplesStartNamedMacros()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openEmptyCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));

    const QVariantList examples = qmlList(dialog->property("examples"));
    QStringList titles;
    for (const QVariant &entry : examples) {
        const QVariantMap example = qmlMap(entry);
        titles << example.value(QStringLiteral("title")).toString();
        const QStringList lines = example.value(QStringLiteral("body")).toString().split(QLatin1Char('\n'));
        QVERIFY2(lines.size() <= 15, qPrintable(titles.last()));
        for (const QString &line : lines)
            QVERIFY2(line.toUtf8().size() <= 180, qPrintable(titles.last() + QStringLiteral(": ") + line));
    }
    QCOMPARE(titles, (QStringList{s("实盾姿"), s("单点攻击"), s("无敌提醒宏"), s("OT宏"), s("禁止攻击宏"), s("辛苦宏")}));

    // A new entry starts in the selected record region, 全部区服 while none is selected (owner, 2026-11-24).
    const auto blankRegion = [&] {
        QVariant item;
        QMetaObject::invokeMethod(dialog, "blankItem", Q_RETURN_ARG(QVariant, item), Q_ARG(QVariant, QStringLiteral("macro")));
        return qmlMap(item).value(QStringLiteral("region")).toString();
    };
    scene.app->setRecordRegion(QStringLiteral("GLOBAL"));
    QCOMPARE(blankRegion(), QStringLiteral("GLOBAL"));
    scene.app->setRecordRegion(QString());
    QCOMPARE(blankRegion(), QStringLiteral("ALL"));

    const auto onboarding = QStringLiteral("dutyCommunityOnboarding");
    QTRY_VERIFY(visibleText(scene.item(onboarding, true), s("实盾姿")));
    // A card shows the macro's first line, as typed: its tags are text, not markup.
    QQuickItem *first = visibleText(scene.item(onboarding, true), s("/marking 攻击1 <t>"));
    QVERIFY(first);
    QCOMPARE(first->property("textFormat").toInt(), int(Qt::PlainText));

    QQuickItem *card = visibleText(scene.item(onboarding, true), s("实盾姿"));
    QTest::mouseClick(scene.mainWindow(), Qt::LeftButton, {},
                      card->mapToScene(QPointF(card->width() / 2, card->height() / 2)).toPoint());
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("edit"));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityEditorTitle"), true));
    QCOMPARE(scene.item(QStringLiteral("dutyCommunityEditorTitle"), true)->property("text").toString(), s("实盾姿"));
    QCOMPARE(scene.item(QStringLiteral("dutyCommunityEditorBody"), true)->property("text").toString(),
             s("/micon 守护\n/p 请开启盾姿：钢铁信念（剑术师/骑士）守护（斧术师/战士）深恶痛绝（暗黑骑士）王室亲卫（绝枪战士）<se.2>"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunityEditorTests::jobGroupTracksKeyboardSelection()
{
    Scene scene;
    auto *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVERIFY(activateMainWindow(scene));
    QVERIFY(QMetaObject::invokeMethod(dialog, "editNew", Q_ARG(QVariant, QStringLiteral("macro")),
                                      Q_ARG(QVariant, QVariant())));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityEditorJobs"), true));
    auto *jobs = scene.item(QStringLiteral("dutyCommunityEditorJobs"), true);
    auto *panel = jobs->property("popup").value<QObject *>();
    QVERIFY(panel && QMetaObject::invokeMethod(panel, "open"));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityJob_PLD"), true));
    auto *paladin = scene.item(QStringLiteral("dutyCommunityJob_PLD"), true);
    auto *group = scene.item(QStringLiteral("dutyCommunityJobGroup_TANK"), true);
    QVERIFY(group);
    QCOMPARE(group->property("checkState").toInt(), int(Qt::Unchecked));
    paladin->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(paladin->hasActiveFocus());
    QTest::keyClick(scene.mainWindow(), Qt::Key_Space);
    QTRY_COMPARE(group->property("checkState").toInt(), int(Qt::PartiallyChecked));
    group->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(group->hasActiveFocus());
    QTest::keyClick(scene.mainWindow(), Qt::Key_Space);
    QTRY_COMPARE(group->property("checkState").toInt(), int(Qt::Checked));
    QCOMPARE(qmlList(jobs->property("selection")), QVariantList{QStringLiteral("TANK")});
    QTest::keyClick(scene.mainWindow(), Qt::Key_Space);
    QTRY_COMPARE(group->property("checkState").toInt(), int(Qt::Unchecked));
    QVERIFY(qmlList(jobs->property("selection")).isEmpty());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunityEditorTests::stageSuggestionsOwnKeysWhileEditing()
{
    Scene scene;
    auto *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVERIFY(activateMainWindow(scene));
    // Two distinct free-text stages, both matching "bo". Neither is a predefined choice.
    auto rows = qmlList(dialog->property("localRows"));
    rows.resize(2);
    for (int i = 0; i < 2; ++i) {
        auto row = qmlMap(rows.at(i));
        auto item = qmlMap(row.value(QStringLiteral("content")));
        item.insert(QStringLiteral("boss"), QStringLiteral("Boss %1 adds").arg(i + 1));
        item.insert(QStringLiteral("phase"), QString());
        item.insert(QStringLiteral("content_id"), 0);
        row.insert(QStringLiteral("content"), item);
        rows[i] = row;
    }
    auto legacy = qmlMap(rows.first());
    auto legacyContent = qmlMap(legacy.value(QStringLiteral("content")));
    legacyContent.insert(QStringLiteral("phase"), QString(75, QLatin1Char('x')));
    legacy.insert(QStringLiteral("content"), legacyContent);
    rows.append(legacy);
    dialog->setProperty("localRows", rows);
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, rows.first())));
    QTRY_VERIFY(scene.item(QStringLiteral("dutyCommunityEditorStage"), true));
    auto *field = scene.item(QStringLiteral("dutyCommunityEditorStage"), true);
    auto *popup = field->findChild<QObject *>(QStringLiteral("dutyCommunityStageHints"));
    QVERIFY(popup);
    auto *window = scene.mainWindow();
    field->setProperty("text", QStringLiteral("Boss"));
    field->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(popup->property("opened").toBool());
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY(!field->hasActiveFocus());
    QCOMPARE(field->property("text").toString(), QStringLiteral("Boss"));
    field->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(field->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClick(window, Qt::Key_B);
    QTest::keyClick(window, Qt::Key_O);
    QTRY_VERIFY(popup->property("opened").toBool());
    QCOMPARE(qmlList(field->property("suggestions")).size(), 2); // no truncated legacy combination
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!popup->property("visible").toBool());
    QKeyEvent repeat(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, QString(), true);
    QCoreApplication::sendEvent(window, &repeat);
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("edit"));
    QVERIFY(field->hasActiveFocus());
    QCOMPARE(field->property("text").toString(), QStringLiteral("bo"));
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_VERIFY(popup->property("opened").toBool());
    QTest::keyClick(window, Qt::Key_Down);
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY(!popup->property("visible").toBool());
    QCOMPARE(field->property("text").toString(), QStringLiteral("Boss 2 adds"));
    QVERIFY(field->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_COMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// The editor as drawn in the Design artifact (新建宏, owner 2026-11-22): it takes the whole dialog,
// the title and the body on the left, 适用范围 on the right where nothing is required. One 副本
// list with a search box, one BOSS / 阶段 field, 职业 by 职能, a game version range from two lists.
// Whatever the form no longer shows, or shows unchanged, is saved as it was.
void DutyCommunityEditorTests::communityEditorFollowsTheDesign()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openEmptyCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const auto id = QStringLiteral("6f1c2b4e-0000-4000-8000-000000000001");
    QVariantMap content{
        {QStringLiteral("schema_version"), 1}, {QStringLiteral("id"), id},
        {QStringLiteral("type"), QStringLiteral("macro")}, {QStringLiteral("content_id"), 0},
        {QStringLiteral("region"), QStringLiteral("CN")}, {QStringLiteral("language"), QStringLiteral("zh-Hans")},
        {QStringLiteral("title"), s("开场")}, {QStringLiteral("body"), s("/p 大家好")},
        {QStringLiteral("boss"), QStringLiteral("BOSS 1")}, {QStringLiteral("phase"), s("转场")},
        {QStringLiteral("role"), QStringLiteral("MT")}, {QStringLiteral("tags"), QVariantList{s("开场")}},
        {QStringLiteral("game_version"), QStringLiteral("6.0 - 7.3")}, {QStringLiteral("links"), QVariantList{}},
        {QStringLiteral("source"), s("群友")}};
    const auto revisionNow = [&] { return localRevision(dialog, id); };
    const auto rowOf = [&](const QVariantMap &item) { return editedRow(dialog, item); };
    // The entry exists already, as one opened for editing does.
    const QVariant firstSave = rowOf(content);
    QVERIFY(QMetaObject::invokeMethod(dialog, "call", Q_ARG(QVariant, QStringLiteral("save")), Q_ARG(QVariant, firstSave),
                                      Q_ARG(QVariant, QVariant()), Q_ARG(QVariant, QVariant())));
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadLocal"));
    QTRY_COMPARE(revisionNow(), 1);
    const auto field = [&](const char *name) { return scene.item(QString::fromLatin1(name), true); };
    // A version list is set the way a click sets it.
    const auto pickVersion = [&](const char *box, const QString &version) {
        QQuickItem *list = field(box);
        int index = -1;
        QMetaObject::invokeMethod(list, "indexOfValue", Q_RETURN_ARG(int, index), Q_ARG(QVariant, version));
        list->setProperty("currentIndex", index);
        return QMetaObject::invokeMethod(list, "activated", Q_ARG(int, index));
    };
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, rowOf(content))));
    QTRY_VERIFY(field("dutyCommunityEditor"));
    QQuickItem *editor = field("dutyCommunityEditor");

    // The form takes the dialog: no tabs, filters, list or 投稿进度 beside it.
    for (const char *aside : {"dutyCommunityTabs", "dutyCommunitySearch", "dutyCommunityIssue"})
        QVERIFY2(!field(aside), aside);
    QVERIFY(visibleText(field("dutyCommunityBack"), s("副本提醒与导随宏")));
    QCOMPARE(field("dutyCommunityEditorHeading")->property("text").toString(), s("编辑宏"));
    QQuickItem *scope = field("dutyCommunityEditorScope");
    QVERIFY(visibleText(scope, s("适用范围")));
    QVERIFY(visibleText(scope, s("都可以不填，不填就是都适用。")));
    for (const char *gone : {"副本（可不填）", "BOSS / 阶段（可不填）", "角色", "显示顺序", "收藏",
                             "标签，以逗号分隔", "来源", "改为通用"})
        QVERIFY2(!visibleText(editor, s(gone)), gone);

    QQuickItem *duty = field("dutyCommunityEditorDuty");
    QVERIFY(duty && duty->inherits("QQuickComboBox"));
    QCOMPARE(duty->property("displayText").toString(), s("通用"));
    QVERIFY(field("dutyCommunityEditorStage_custom")->property("checked").toBool());
    QCOMPARE(field("dutyCommunityEditorStage")->property("text").toString(), s("BOSS 1 · 转场"));
    // 游戏版本 is two lists; "6.0 - 7.3" opens as 6.0 → 7.3.
    QTRY_COMPARE(field("dutyCommunityEditorVersionFrom")->property("currentValue").toString(), QStringLiteral("6.0"));
    QCOMPARE(field("dutyCommunityEditorVersionTo")->property("currentValue").toString(), QStringLiteral("7.3"));
    // "MT" was written by hand, so no job is chosen and the text is shown under the field.
    QCOMPARE(field("dutyCommunityEditorJobs")->property("displayText").toString(), s("不限"));
    QVERIFY(visibleText(field("dutyCommunityEditorRoleByHand"), s("原来写的是「MT」")));
    // A macro has room for 15 numbered lines at once.
    QVERIFY(visibleText(field("dutyCommunityEditorBodyEdit"), QStringLiteral("15")));

    // Some 850 duties: the list opens with a search box, and a found duty is picked from it.
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorDuty")));
    QTRY_VERIFY(field("dutyCommunityEditorDutySearch"));
    field("dutyCommunityEditorDutySearch")->setProperty("text", s("天狼星灯塔"));
    QTRY_VERIFY(field("dutyCommunityEditorDutyRow"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorDutyRow")));
    const int chosen = duty->property("value").toInt();
    QVERIFY(chosen > 0);
    QVERIFY2(duty->property("displayText").toString().contains(s("天狼星灯塔")),
             qPrintable(duty->property("displayText").toString()));
    QTRY_VERIFY(!field("dutyCommunityEditorDutySearch"));
    // It stays chosen when the server changes the list.
    field("dutyCommunityEditorRegion")->setProperty("currentIndex", 2); // 繁中服 TC
    QCOMPARE(duty->property("value").toInt(), chosen);
    QVERIFY(!duty->property("displayText").toString().isEmpty());

    QSignalSpy saved(editor, SIGNAL(saved(QVariant)));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QCOMPARE(saved.count(), 1);
    QVariantMap value = qmlMap(saved.takeFirst().at(0));
    QVariantMap item = value.value(QStringLiteral("content")).toMap();
    QCOMPARE(item.value(QStringLiteral("content_id")).toInt(), chosen);
    QCOMPARE(item.value(QStringLiteral("region")).toString(), QStringLiteral("TC"));
    QCOMPARE(item.value(QStringLiteral("boss")).toString(), QStringLiteral("BOSS 1"));
    QCOMPARE(item.value(QStringLiteral("phase")).toString(), s("转场"));
    QCOMPARE(item.value(QStringLiteral("role")).toString(), QStringLiteral("MT"));
    // An untouched range keeps how it was written.
    QCOMPARE(item.value(QStringLiteral("game_version")).toString(), QStringLiteral("6.0 - 7.3"));
    QCOMPARE(item.value(QStringLiteral("source")).toString(), s("群友"));
    QCOMPARE(item.value(QStringLiteral("tags")).toList(), QVariantList{s("开场")});
    QCOMPARE(value.value(QStringLiteral("position")).toInt(), 3);
    QCOMPARE(value.value(QStringLiteral("favorite")).toBool(), true);
    // The save goes to the Collector (here the mock); it lands before the entry opens again.
    QTRY_COMPARE(revisionNow(), 2);

    // A changed BOSS / 阶段 is one value now: it becomes the boss. Jobs are saved as their
    // abbreviations in the catalogue's order.
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, rowOf(content))));
    QTRY_VERIFY(field("dutyCommunityEditorStage_trash2"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorStage_b1")));
    QVERIFY(field("dutyCommunityEditorStage_b1")->property("checked").toBool());
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorStage_trash2")));
    QVERIFY(!field("dutyCommunityEditorStage_b1")->property("checked").toBool());
    QVERIFY(field("dutyCommunityEditorStage_trash2")->property("checked").toBool());
    QVERIFY(!field("dutyCommunityEditorStage"));
    QQuickItem *jobs = field("dutyCommunityEditorJobs");
    QVERIFY(QMetaObject::invokeMethod(jobs, "toggle", Q_ARG(QVariant, QStringLiteral("WAR"))));
    QVERIFY(QMetaObject::invokeMethod(jobs, "toggle", Q_ARG(QVariant, QStringLiteral("PLD"))));
    QCOMPARE(jobs->property("displayText").toString(), s("骑士、战士"));
    QVERIFY(!field("dutyCommunityEditorRoleByHand"));
    // A start after the end is told at once, and refused.
    QVERIFY(pickVersion("dutyCommunityEditorVersionFrom", QStringLiteral("7.3")));
    QVERIFY(pickVersion("dutyCommunityEditorVersionTo", QStringLiteral("6.0")));
    QTRY_VERIFY(field("dutyCommunityEditorVersionProblem"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QCOMPARE(saved.count(), 0);
    // 7.2 → 不限.
    QVERIFY(pickVersion("dutyCommunityEditorVersionTo", QString()));
    QVERIFY(pickVersion("dutyCommunityEditorVersionFrom", QStringLiteral("7.2")));
    QVERIFY(!field("dutyCommunityEditorVersionProblem"));
    // Ctrl + S saves (Design: Ctrl + S 保存): the dialog's own shortcut, live while editing only.
    // The mock keeps modal alerts open over the dialog, and a modal popup on top rightly keeps
    // shortcuts from the dialog, so the shortcut is fired here rather than typed.
    QObject *saveShortcut = dialog->findChild<QObject *>(QStringLiteral("dutyCommunitySaveShortcut"));
    QVERIFY(saveShortcut && saveShortcut->property("enabled").toBool());
    QVERIFY(QMetaObject::invokeMethod(saveShortcut, "activated"));
    QTRY_COMPARE(saved.count(), 1);
    item = qmlMap(saved.takeFirst().at(0)).value(QStringLiteral("content")).toMap();
    QCOMPARE(item.value(QStringLiteral("boss")).toString(), s("小怪 2"));
    QCOMPARE(item.value(QStringLiteral("phase")).toString(), QString());
    QCOMPARE(item.value(QStringLiteral("game_version")).toString(), QStringLiteral("7.2-"));
    QCOMPARE(item.value(QStringLiteral("role")).toString(), QStringLiteral("PLD,WAR"));
    QTRY_VERIFY(dialog->property("mode").toString() == QStringLiteral("view"));
    QTRY_COMPARE(revisionNow(), 3);
    QTest::qWait(50);

    checkEditorKeepsWhatItDoesNotShow(scene, dialog, content, saved, saveShortcut);
    if (QTest::currentTestFailed()) return;
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// A save the Collector refuses comes back into the form with the reason in it, not in the footer
// the form hides. What the form can tell before sending - a macro line over 180 UTF-8 bytes, a
// body over 1600 characters, a hidden direction mark in the title - is said under the field and
// not sent (audit 2026-11-26 R2-1, R1-4).
void DutyCommunityEditorTests::communityEditorSaysWhyASaveIsRefused()
{
    const auto s = [](const char *text) { return QString::fromUtf8(text); };
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const auto field = [&](const char *name) { return scene.item(QString::fromLatin1(name), true); };
    // Read at another revision than the one the Collector holds: it answers local_conflict.
    QVariantMap row = qmlList(dialog->property("localRows")).constFirst().toMap();
    row.insert(QStringLiteral("revision"), row.value(QStringLiteral("revision")).toInt() + 1);
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, row)));
    QTRY_VERIFY(field("dutyCommunityEditorSave"));
    QVERIFY(!field("dutyCommunityEditorRefusal"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QTRY_VERIFY(field("dutyCommunityEditorRefusal"));
    QCOMPARE(field("dutyCommunityEditorRefusal")->property("text").toString(), s("本地有同一条目或更新的修改，请重新加载。"));
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("edit"));

    QQuickItem *editor = field("dutyCommunityEditor");
    QSignalSpy saved(editor, SIGNAL(saved(QVariant)));
    QQuickItem *body = field("dutyCommunityEditorBody");
    const auto problem = [&](const char *name) {
        QQuickItem *shown = field(name);
        return shown ? shown->property("text").toString() : QStringLiteral("<not shown>");
    };
    // "/p " and 70 CJK characters: 213 UTF-8 bytes, more than a macro line may hold.
    body->setProperty("text", QStringLiteral("/p ") + QString(70, QChar(0x6C49)));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QCOMPARE(saved.count(), 0);
    QCOMPARE(problem("dutyCommunityEditorBodyProblem"), s("第 1 行太长：游戏里一行宏最多 180 个字节，大约 60 个汉字"));
    QVERIFY(!field("dutyCommunityEditorRefusal"));
    // Sixteen short lines of 101 characters: 1615 in all as saved, the final line break left out
    // (audit 2026-12-06, R2b-1).
    QString longBody;
    for (int line = 0; line < 16; ++line)
        longBody += QStringLiteral("/p ") + QString(97, QLatin1Char('a')) + QLatin1Char('\n');
    body->setProperty("text", longBody);
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QCOMPARE(saved.count(), 0);
    QCOMPARE(problem("dutyCommunityEditorBodyProblem"), s("正文最多 1600 字，现在有 1615 字"));
    // A right-to-left override would show the title in another order than it is stored.
    body->setProperty("text", QStringLiteral("/p ok"));
    field("dutyCommunityEditorTitle")->setProperty("text", QStringLiteral("ok") + QChar(0x202E) + QStringLiteral("cba"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityEditorSave")));
    QCOMPARE(saved.count(), 0);
    QCOMPARE(problem("dutyCommunityEditorTitleProblem"), s("标题里有看不见的特殊字符，请删掉后重新输入"));
    QVERIFY(!field("dutyCommunityEditorBodyProblem"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunityEditorTests::closedDialogRetainsRefusedDraft()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    QVariantMap stale = qmlList(dialog->property("localRows")).constFirst().toMap();
    stale.insert(QStringLiteral("revision"), stale.value(QStringLiteral("revision")).toInt() + 1);
    QVERIFY(QMetaObject::invokeMethod(dialog, "startEdit", Q_ARG(QVariant, stale)));
    const auto titleField = [&] { return scene.item(QStringLiteral("dutyCommunityEditorTitle"), true); };
    QTRY_VERIFY(titleField());
    const auto title = QStringLiteral("关闭后仍可恢复的草稿");
    titleField()->setProperty("text", title);
    scene.backend.setReplyDelay(800, QStringLiteral("DutyCommunity"));
    QQuickItem *editor = scene.item(QStringLiteral("dutyCommunityEditor"), true);
    QVERIFY(editor);
    QVERIFY(QMetaObject::invokeMethod(editor, "save"));
    QCOMPARE(dialog->property("mode").toString(), QStringLiteral("view"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QTRY_VERIFY(!qmlMap(dialog->property("refusedSave")).isEmpty());
    scene.backend.setReplyDelay(0, QStringLiteral("DutyCommunity"));
    QVERIFY(scene.click(QStringLiteral("dashboardDutyCommunity")));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityRestoreRefused")));
    QTRY_VERIFY(titleField());
    QCOMPARE(titleField()->property("text").toString(), title);
    auto *reason = scene.item(QStringLiteral("dutyCommunityEditorRefusal"), true);
    QVERIFY(reason && reason->property("text").toString().contains(QStringLiteral("本地有同一条目")));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void DutyCommunityEditorTests::consecutiveRefusalsPreserveBothDrafts()
{
    Scene scene;
    QObject *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    auto *service = dialog->property("service").value<QObject *>();
    QVERIFY(service);
    // Both replies arrive after a third editor opened. Deliver them explicitly in reverse order.
    scene.backend.setReplyDelay(10000, QStringLiteral("DutyCommunity"));
    const auto rows = qmlList(dialog->property("localRows"));
    const auto first = rows[0].toMap();
    const auto second = rows[1].toMap();
    const auto send = [&](const QVariantMap &row) {
        return QMetaObject::invokeMethod(dialog, "mutate", Q_ARG(QVariant, QStringLiteral("save")),
                                         Q_ARG(QVariant, row), Q_ARG(QVariant, QVariant()));
    };
    QVERIFY(send(first));
    const int firstTicket = dialog->property("serial").toInt();
    QVERIFY(send(second));
    const int secondTicket = dialog->property("serial").toInt();
    QVERIFY(QMetaObject::invokeMethod(dialog, "editNew", Q_ARG(QVariant, QStringLiteral("macro")),
                                      Q_ARG(QVariant, QVariant())));
    const QVariantMap refusal{{QStringLiteral("status"), QStringLiteral("local_conflict")}};
    for (int ticket : {secondTicket, firstTicket})
        QVERIFY(QMetaObject::invokeMethod(service, "answered", Q_ARG(int, ticket),
                                          Q_ARG(QVariantMap, refusal), Q_ARG(QString, QString())));
    const auto pending = [&] {
        return qmlMap(dialog->property("refusedSave")).value(QStringLiteral("args")).toMap();
    };
    QCOMPARE(pending().value(QStringLiteral("content")), second.value(QStringLiteral("content")));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityDropRefused")));
    QCOMPARE(pending().value(QStringLiteral("content")), first.value(QStringLiteral("content")));
    dialog->setProperty("mode", QStringLiteral("view"));
    QVERIFY(scene.click(QStringLiteral("dutyCommunityRestoreRefused")));
    auto *title = scene.item(QStringLiteral("dutyCommunityEditorTitle"), true);
    QVERIFY(title);
    QCOMPARE(title->property("text"), first.value(QStringLiteral("content")).toMap().value(QStringLiteral("title")));
    QVERIFY(pending().isEmpty());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

MR_DESKTOP_TEST_SUITE(DutyCommunityEditor)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    DutyCommunityEditorTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "DutyCommunityEditorTests.moc"
