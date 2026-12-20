// The float's 提醒与宏 module (OverlayDutyNotesModule): the local entries of the duty the player
// entered, stepped by stage or following the stage the Collector recognises, and reminders shown as
// their authors wrote them; and the 攻略 button beside the duty (OverlayGuideButton). These were
// DutyCommunityLibrary's and DutyCommunity's, which test the dialog (audit 2026-12-06, R2a-4).
//
// The scene is the statistics float's (StatisticsSceneFixture.h), opened on Main.qml; the module
// reads the 提醒与宏 dialog (DutyCommunitySceneFixture.h).

#include "DesktopTestRunner.h"
#include "DutyCommunitySceneFixture.h"
#include "TestCollectorGuard.h"
#include "BundledFonts.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFont>
#include <QJsonArray>
#include <QMap>
#include <QQuickItem>
#include <QQuickStyle>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTest>

namespace {
class OverlayDutyNotesTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void floatingNotesFollowTheEnteredDutyAndItsPhases();
    void pinnedMacrosFollowPlayerOrderInBothForms();
    void miniRemindersScrollAndFollowTheCurrentPhase();
    void floatingNotesEmptyStateOpensTheCommunityDialog();
    void floatingNotesInterleaveTrashAndBosses();
    void floatingNotesApplyAutomaticStageWithoutHidingStatistics();
    void floatingNotesShowAReminderAsItWasWritten();
    void overlayGuideTipSaysWhereItGoes();
};

QString mockId(int number)
{
    return QStringLiteral("00000000-0000-4000-8000-%1").arg(number, 12, 10, QLatin1Char('0'));
}

QString bodyName(int number)
{
    return QStringLiteral("floatingDutyNotesBody_") + mockId(number);
}

QString phaseText(const Scene &scene)
{
    const auto *label = scene.item(QStringLiteral("floatingDutyNotesPhase"), true);
    return label ? label->property("text").toString() : QString();
}

QVariantMap overlayEntry(int number, const char *type, const char *body, int duty, const char *phase,
                         bool favorite = false, bool fromLibrary = false, const char *region = "CN")
{
    auto row = publicEntry(number, type, body, "", duty);
    auto content = row.value(QStringLiteral("content")).toMap();
    if (fromLibrary) row.insert(QStringLiteral("upstream"), content);
    content.insert(QStringLiteral("boss"), QString::fromUtf8(phase));
    content.insert(QStringLiteral("region"), QString::fromLatin1(region));
    if (number == 302) content.insert(QStringLiteral("title"), QStringLiteral("进本打招呼"));
    row.insert(QStringLiteral("content"), content);
    row.insert(QStringLiteral("favorite"), favorite);
    return row;
}

void refreshOverlayRun(Scene &scene, const char *state, int duty, int run, const char *phase = nullptr)
{
    scene.backend.currentRunOverride = {
        {QStringLiteral("state"), QString::fromLatin1(state)},
        {QStringLiteral("elapsed_ms"), 134000},
        {QStringLiteral("run"), QJsonObject{{QStringLiteral("run_id"), mockId(run)},
                                          {QStringLiteral("region"), QStringLiteral("CN")},
                                          {QStringLiteral("content_id"), duty},
                                          {QStringLiteral("duty_category"), QStringLiteral("四人迷宫")},
                                          {QStringLiteral("job_id"), 24},
                                          {QStringLiteral("entered_at_utc"), QStringLiteral("2026-11-28T00:01:00Z")}}}
    };
    if (phase)
        scene.backend.currentRunOverride.insert(QStringLiteral("duty_phase"), QString::fromLatin1(phase));
    scene.app->refreshAll();
}

/// 复制 in the module goes through the Collector: a failed copy says why beside the entry, a
/// copy that succeeds reaches the clipboard and counts as used.
void checkMacroCopyFromTheNotes(Scene &scene, QObject *dialog, const QString &macro)
{
    auto *clipboard = QGuiApplication::clipboard();
    const QString savedText = clipboard->text();
    const auto restoreClipboard = qScopeGuard([&] { clipboard->setText(savedText); });
    scene.backend.heldCommunityAction = QStringLiteral("copy");
    QVERIFY(scene.click(QStringLiteral("floatingDutyNotesCopy_") + mockId(302)));
    QVERIFY(scene.backend.heldCommunityReply);
    scene.backend.heldCommunityReply->fail(QStringLiteral("ERR_INTERNAL"), QStringLiteral("copy interrupted"));
    const auto failure = QStringLiteral("floatingDutyNotesCopyError_") + mockId(302);
    QTRY_VERIFY(scene.item(failure, true));
    QVERIFY(scene.item(failure, true)->property("text").toString().contains(QStringLiteral("copy interrupted")));
    scene.backend.heldCommunityAction.clear();
    QVERIFY(scene.click(QStringLiteral("floatingDutyNotesCopy_") + mockId(302)));
    QTRY_COMPARE(scene.backend.lastCommunityCopy.value(QStringLiteral("mode")).toString(), QStringLiteral("macro"));
    QCOMPARE(scene.backend.lastCommunityCopy.value(QStringLiteral("body")).toString(), macro);
    QTRY_COMPARE(clipboard->text().replace(QStringLiteral("\r\n"), QStringLiteral("\n")), macro);
    QTRY_VERIFY(qmlMap(dialog->property("recent")).contains(mockId(302)));
    QVERIFY(!scene.item(failure, true));
}

/// The macros 置顶 keeps, in the player's order.
QStringList pinnedMacroIds(const Scene &scene)
{
    return scene.settings.dutyCommunityView().value(QStringLiteral("pinnedMacros")).toStringList();
}

/// The macro the mini bar shows, or nothing.
QString miniMacroTitle(const Scene &scene)
{
    const auto *label = scene.item(QStringLiteral("floatingMiniMacroTitle"), true);
    return label ? label->property("text").toString() : QString();
}

/// The full form lists the pinned macros first, in the player's order, above the stage.
void checkPinnedMacrosInTheFullForm(Scene &scene)
{
    scene.overlay()->setGeometry(QRect(100, 80, 240, 520));
    scene.overlay()->setModules({"duty_notes"});
    QVERIFY(scene.showFloating());
    refreshOverlayRun(scene, "ENTERED_DUTY", 17, 701);
    const auto pins = QStringLiteral("floatingDutyNotesGroup_pinned");
    QTRY_VERIFY(scene.item(pins, true));
    const auto y = [&](int id) {
        auto *body = scene.item(bodyName(id), true);
        return body ? body->mapToScene(QPointF()).y() : -1;
    };
    for (int id : {302, 303, 305, 306}) QTRY_VERIFY(scene.item(bodyName(id), true));
    for (int id : {304, 307, 308}) QVERIFY(!scene.item(bodyName(id), true));
    QTRY_VERIFY(y(302) < y(303) && y(303) < y(305) && y(305) < y(306));
    QVERIFY(!scene.item(QStringLiteral("floatingDutyNotesGroup_p:b1"), true));
    QVERIFY(!scene.item(QStringLiteral("floatingDutyNotesStageEmpty"), true));
    auto *general = scene.item(QStringLiteral("floatingDutyNotesGroup_gen"), true);
    QVERIFY(general);
    QVERIFY(!visibleText(general, QStringLiteral("/p Hello")));
    QVERIFY(visibleText(general, QStringLiteral("/p Normal")));
    QVERIFY(scene.grab(QStringLiteral("macro-pin-full")));
    const auto fullCopy = QStringLiteral("floatingDutyNotesCopy_");
    scene.overlay()->setLocked(true);
    for (int id : {302, 306}) {
        auto *button = scene.item(fullCopy + mockId(id), true);
        QVERIFY(button && !button->isEnabled());
    }
    QVERIFY(scene.grab(QStringLiteral("macro-pin-full-locked")));
    scene.overlay()->setLocked(false);
    QTRY_VERIFY(scene.item(fullCopy + mockId(302), true) && scene.item(fullCopy + mockId(302))->isEnabled());
    QVERIFY(scene.click(QStringLiteral("floatingDutyNotesExpand_") + mockId(305)));
    QTRY_COMPARE(scene.item(bodyName(305))->property("lineCount").toInt(), 4);
    QVERIFY(scene.click(QStringLiteral("floatingDutyNotesNext")));
    QTRY_VERIFY(scene.item(bodyName(304), true));
    QVERIFY(!scene.item(bodyName(303), true));

    QVERIFY(scene.item(bodyName(305), true));
    QCOMPARE(scene.item(bodyName(305))->property("lineCount").toInt(), 4);
}

/// The mini bar shows the first pinned macro; its 复制 fits in every language.
void checkPinnedMacroInTheMiniBarLanguages(Scene &scene)
{
    const auto title = QStringLiteral("floatingMiniMacroTitle");
    const auto copy = QStringLiteral("floatingMiniMacroCopy");
    scene.overlay()->setForm(QStringLiteral("mini"));
    QTRY_VERIFY(!scene.floating()->property("transitioning").toBool());
    QTRY_VERIFY(scene.item(title, true));
    QCOMPARE(miniMacroTitle(scene), QStringLiteral("进本打招呼"));
    const QMap<QString, QString> labels{{"en", "Copy"}, {"ja", "コピー"}, {"zh-TW", "複製"}, {"zh-CN", "复制"}};
    for (auto it = labels.cbegin(); it != labels.cend(); ++it) {
        scene.language.setLanguage(it.key());
        QTRY_VERIFY(scene.item(copy, true) && scene.item(title, true));
        QTRY_COMPARE(scene.item(copy)->property("text").toString(), it.value());
        scene.item(copy)->parentItem()->ensurePolished();
        QTRY_VERIFY(scene.item(title)->width() > 40);
        QVERIFY(scene.item(copy)->mapToScene(QPointF(scene.item(copy)->width(), 0)).x() <= scene.floating()->width());
    }
    scene.language.setLanguage(QStringLiteral("zh-CN"));
    QVERIFY(scene.grab(QStringLiteral("macro-pin-mini")));
}

/// In the mini bar the keyboard steps to the next pinned macro, 复制 goes through the Collector,
/// a lock disables it, and a press that outlives the duty copies nothing.
void checkMiniBarMacroCopy(Scene &scene)
{
    const auto title = QStringLiteral("floatingMiniMacroTitle");
    const auto copy = QStringLiteral("floatingMiniMacroCopy");
    const auto next = QStringLiteral("floatingMiniMacroNext");
    const int height = scene.floating()->height();
    scene.floating()->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(scene.floating()));
    QVERIFY(scene.item(next, true));
    scene.item(next)->forceActiveFocus();
    QTest::keyClick(scene.floating(), Qt::Key_Tab);
    QTRY_VERIFY(scene.item(copy)->hasActiveFocus());
    QTest::keyClick(scene.floating(), Qt::Key_Tab, Qt::ShiftModifier);
    QTRY_VERIFY(scene.item(next)->hasActiveFocus());
    QTest::keyClick(scene.floating(), Qt::Key_Space);
    QTRY_COMPARE(miniMacroTitle(scene), QStringLiteral("Entry 304"));
    QVERIFY(scene.item(next, true) && !scene.item(next)->isEnabled());
    auto *clipboard = QGuiApplication::clipboard();
    const QString saved = clipboard->text();
    const auto restore = qScopeGuard([&] { clipboard->setText(saved); });
    scene.backend.heldCommunityAction = QStringLiteral("copy");
    QVERIFY(scene.click(copy));
    QTRY_VERIFY(scene.backend.heldCommunityReply);
    scene.backend.heldCommunityReply->fail(QStringLiteral("ERR_INTERNAL"), QStringLiteral("copy interrupted"));
    QTRY_VERIFY(scene.item(QStringLiteral("floatingMiniMacroError"), true));
    scene.backend.heldCommunityAction.clear();
    QVERIFY(scene.click(copy));
    QTRY_COMPARE(clipboard->text(), QStringLiteral("/p Second"));
    QTRY_VERIFY(!scene.item(QStringLiteral("floatingMiniMacroError"), true));
    QCOMPARE(pinnedMacroIds(scene).value(0), mockId(302));
    QCOMPARE(miniMacroTitle(scene), QStringLiteral("Entry 304"));
    scene.overlay()->setLocked(true);
    QTRY_VERIFY(scene.item(copy, true) && !scene.item(copy)->isEnabled());
    QVERIFY(scene.grab(QStringLiteral("macro-pin-mini-locked")));
    scene.overlay()->setLocked(false);
    QTRY_VERIFY(scene.item(copy, true) && scene.item(copy)->isEnabled());
    auto *button = scene.item(copy);
    const auto point = button->mapToScene(button->boundingRect().center()).toPoint();
    QTest::mousePress(scene.floating(), Qt::LeftButton, Qt::NoModifier, point);
    QVERIFY(button->property("pressed").toBool());
    refreshOverlayRun(scene, "ENTERED_DUTY", 4, 702);
    QTRY_COMPARE(miniMacroTitle(scene), QStringLiteral("进本打招呼"));
    QVERIFY(button->contains(button->mapFromScene(point)));
    scene.backend.lastCommunityCopy = {};
    QTest::mouseRelease(scene.floating(), Qt::LeftButton, Qt::NoModifier, point);
    QVERIFY(scene.backend.lastCommunityCopy.isEmpty());
    QCOMPARE(clipboard->text(), QStringLiteral("/p Second"));
    QVERIFY(!scene.item(next, true));
    scene.overlay()->setModules({"elapsed"});
    QTRY_VERIFY(!scene.item(title, true));
    QTRY_VERIFY(scene.floating()->height() < height);
    scene.overlay()->setModules({"duty_notes"});
    QTRY_VERIFY(scene.item(title, true));
    refreshOverlayRun(scene, "MENTOR_MATCHED", 4, 703);
    QTRY_VERIFY(!scene.item(title, true));
}

/// The Collector's run_phase_changed: the current run now reports \a phase.
void applyPhase(Scene &scene, const char *phase)
{
    scene.backend.currentRunOverride.insert(QStringLiteral("duty_phase"), QString::fromLatin1(phase));
    Q_EMIT scene.backend.liveEvent({{QStringLiteral("event_type"), QStringLiteral("DiagnosticsMessage")},
                                  {QStringLiteral("kind"), QStringLiteral("run_phase_changed")}});
}

/// Holminster Switch: a stage chosen by hand holds against the detected one until 恢复自动, and a
/// new run or a value the module cannot place leaves the stage unknown.
void checkHolminsterManualStage(Scene &scene)
{
    const auto previous = QStringLiteral("floatingDutyNotesPrevious");
    const auto nextStage = QStringLiteral("floatingDutyNotesNext");
    const auto resume = QStringLiteral("floatingDutyNotesResumeAuto");
    scene.floating()->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(scene.floating()));
    scene.item(nextStage, true)->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(scene.floating(), Qt::Key_Tab, Qt::ShiftModifier);
    QTRY_VERIFY(scene.item(previous, true)->hasActiveFocus());
    QTest::keyClick(scene.floating(), Qt::Key_Space);
    QTRY_COMPARE(phaseText(scene), QStringLiteral("小怪 2"));
    QVERIFY(scene.item(bodyName(483), true));
    QVERIFY(scene.item(bodyName(485), true));
    QVERIFY(scene.item(resume, true));
    scene.language.setLanguage(QStringLiteral("en"));
    QTRY_COMPARE(scene.item(resume, true)->property("text").toString(), QStringLiteral("Resume auto"));
    scene.language.setLanguage(QStringLiteral("zh-CN"));
    QTest::mouseMove(scene.floating(), QPoint(8, 18));
    QVERIFY(scene.grab(QStringLiteral("duty-notes-manual-override")));
    applyPhase(scene, "trash3");
    QTRY_COMPARE(scene.item(QStringLiteral("floatingDutyNotes"), true)->property("automaticStage").toString(),
                 QStringLiteral("trash3"));
    QCOMPARE(phaseText(scene), QStringLiteral("小怪 2"));
    scene.item(previous, true)->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(scene.floating(), Qt::Key_Tab, Qt::ShiftModifier);
    QTRY_VERIFY(scene.item(resume, true)->hasActiveFocus());
    QTest::keyClick(scene.floating(), Qt::Key_Space);
    QTRY_COMPARE(phaseText(scene), QStringLiteral("小怪 3"));
    QVERIFY(!scene.item(resume, true));
    QVERIFY(scene.item(bodyName(487), true));
    applyPhase(scene, "boss3");
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 3 · 斐利亚"));
    QVERIFY(!scene.item(QStringLiteral("floatingDutyNotesStageEmpty"), true));
    QVERIFY(scene.item(bodyName(489), true));
    QVERIFY(!scene.item(bodyName(484), true));
    QVERIFY(!scene.item(bodyName(487), true));
    QVERIFY(!scene.item(nextStage, true)->isEnabled());
    QVERIFY(scene.click(previous));
    QTRY_COMPARE(phaseText(scene), QStringLiteral("小怪 3"));
    refreshOverlayRun(scene, "ENTERED_DUTY", 676, 802, "unknown");
    QTRY_COMPARE(phaseText(scene), QStringLiteral("当前阶段待识别"));
    QVERIFY(!scene.item(resume, true));
    applyPhase(scene, "boss4"); // a value the module cannot place is not a detected stage
    QTRY_COMPARE(phaseText(scene), QStringLiteral("当前阶段待识别"));
    QVERIFY(!scene.item(bodyName(488), true) && scene.item(nextStage, true)->isEnabled());
    refreshOverlayRun(scene, "ENTERED_DUTY", 676, 806, "unknown");
    QTRY_COMPARE(phaseText(scene), QStringLiteral("当前阶段待识别"));
    QVERIFY(!scene.item(bodyName(482), true));
}

// The Keeper of the Lake trace replay supplies this order. The mock transports
// its phase values through the same event and snapshot used by supported duties.
void checkKeeperOfTheLakeStages(Scene &scene)
{
    const auto nextStage = QStringLiteral("floatingDutyNotesNext");
    const auto resume = QStringLiteral("floatingDutyNotesResumeAuto");
    refreshOverlayRun(scene, "ENTERED_DUTY", 32, 803, "trash1");
    QTRY_COMPARE(phaseText(scene), QStringLiteral("小怪 1"));
    QVERIFY(scene.item(QStringLiteral("floatingDutyNotesStageEmpty"), true));
    QVERIFY(scene.click(nextStage));
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 1 · 独爪妖禽"));
    QVERIFY(scene.item(QStringLiteral("floatingDutyNotesStageEmpty"), true));
    QVERIFY(scene.click(resume));
    QTRY_COMPARE(phaseText(scene), QStringLiteral("小怪 1"));
    applyPhase(scene, "boss1");
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 1 · 独爪妖禽"));
    applyPhase(scene, "unknown"); // a decode gap: the stage is no longer known, never back to the first one
    QTRY_COMPARE(phaseText(scene), QStringLiteral("当前阶段待识别"));
    applyPhase(scene, "trash2");
    QTRY_COMPARE(phaseText(scene), QStringLiteral("小怪 2"));
    applyPhase(scene, "boss2");
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 2 · 魔导炮艇"));
    QVERIFY(scene.item(bodyName(490), true));
    QVERIFY(!scene.item(bodyName(491), true));
    QVERIFY(scene.grab(QStringLiteral("duty-notes-keeper-replay")));
    applyPhase(scene, "trash3");
    QTRY_COMPARE(phaseText(scene), QStringLiteral("小怪 3"));
    applyPhase(scene, "boss3");
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 3 · 尘世幻龙"));
    QVERIFY(scene.item(bodyName(491), true));
    QVERIFY(!scene.item(bodyName(490), true));
    refreshOverlayRun(scene, "IDLE", 0, 804);
    QTRY_VERIFY(!scene.item(QStringLiteral("floatingDutyNotes"), true));

    refreshOverlayRun(scene, "ENTERED_DUTY", 32, 805); // no duty_phase: untracked, manual from the first stage
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 2 · 魔导炮艇"));
    QVERIFY(!scene.item(resume, true) && scene.click(nextStage));
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 3 · 尘世幻龙"));
}
} // namespace

void OverlayDutyNotesTests::initTestCase()
{
    QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence()));
    registerSceneQmlTypes();
}

void OverlayDutyNotesTests::floatingNotesFollowTheEnteredDutyAndItsPhases()
{
    Scene scene;
    const auto macro = QStringLiteral("/p 初次见面，请多关照！<se.1>\n/p 第一次来的话可以先看动画。");
    const auto longBody = QStringLiteral("沿左侧走。\n等队友到齐。\n准备减伤。\n下一波怪先集火。\n看到范围就散开。");
    scene.backend.communityListOverride = QJsonArray::fromVariantList({
        overlayEntry(301, "reminder", "等转阶段后再开爆发。", 17, "P2"),
        overlayEntry(302, "macro", macro.toUtf8().constData(), 17, "opening", true, true),
        overlayEntry(303, "reminder", longBody.toUtf8().constData(), 17, "老二"),
        overlayEntry(304, "reminder", "留意前方扇形范围。", 17, "2ボス"),
        overlayEntry(305, "reminder", "随时留意队友的标记。", 17, "全程"),
        overlayEntry(306, "reminder", "沿路的宝箱可自行拾取。", 17, ""),
        overlayEntry(307, "reminder", "按需要调整站位。", 17, "场边提示"),
        overlayEntry(308, "reminder", "副本结束后可先确认掉落。", 0, "ending"),
        overlayEntry(309, "reminder", "Other duty", 4, "BOSS 1"),
        overlayEntry(310, "reminder", "Not starred", 17, "start", false, true),
        overlayEntry(311, "reminder", "Wrong region", 17, "start", false, false, "GLOBAL"),
        overlayEntry(312, "reminder", "开场记得确认队伍进度。", 17, "开场"),
        overlayEntry(313, "reminder", "也可以向队友确认机制。", 17, "toString")
    });
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(QStringLiteral("harendotes"), true, true), qPrintable(scene.errors));
    auto *dialog = scene.root->findChild<QObject *>(QStringLiteral("dutyCommunityDialog"));
    QVERIFY(dialog);
    QTRY_COMPARE(rowIds(dialog->property("localRows")).size(), 13);
    dialog->setProperty("recent", QVariantMap{{mockId(304), QStringLiteral("2026-11-28T01:30:00Z")}});

    const auto module = QStringLiteral("floatingDutyNotes");
    const auto next = QStringLiteral("floatingDutyNotesNext");
    const auto previous = QStringLiteral("floatingDutyNotesPrevious");
    const auto groups = [&] { return qmlList(scene.item(module)->property("groups")); };
    scene.overlay()->setGeometry(QRect(100, 80, 340, 680));
    scene.overlay()->setModules({"current_duty", "elapsed"});
    QVERIFY(scene.showFloating());
    QVERIFY(scene.click(QStringLiteral("floatingCustomizeButton")));
    QVERIFY(scene.click(QStringLiteral("floatingModuleToggle_duty_notes")));
    QVERIFY(scene.revealCustomizationFooter());
    QVERIFY(scene.click(QStringLiteral("floatingCustomizationDone")));
    scene.overlay()->moveModuleTo(QStringLiteral("duty_notes"), 2);
    QCOMPARE(scene.overlay()->modules(), QStringList({"current_duty", "elapsed", "duty_notes"}));
    QVERIFY(!scene.item(module, true));

    refreshOverlayRun(scene, "MENTOR_MATCHED", 17, 701);
    QTRY_COMPARE(scene.app->currentRunState(), QStringLiteral("MENTOR_MATCHED"));
    QVERIFY(!scene.item(module, true));
    refreshOverlayRun(scene, "ENTERED_DUTY", 17, 701);
    QTRY_COMPARE(phaseText(scene), QStringLiteral("开场"));
    QStringList order;
    const auto groupList = groups();
    for (const auto &group : groupList) order << group.toMap().value(QStringLiteral("key")).toString();
    QCOMPARE(order.mid(0, 4), QStringList({"p:open", "p:all", "p:b2", "p:p2"}));
    QVERIFY(order.mid(4, 2).contains(QStringLiteral("p:x:tostring")));
    QVERIFY(order.mid(4, 2).contains(QStringLiteral("p:x:场边提示")));
    QCOMPARE(order.mid(6), QStringList({"p:none", "gen"}));
    const auto rowsIn = [&](int index) {
        QStringList ids;
        const auto items = groups().at(index).toMap().value(QStringLiteral("items")).toList();
        for (const auto &item : items)
            ids << item.toMap().value(QStringLiteral("row")).toMap().value(QStringLiteral("content"))
                       .toMap().value(QStringLiteral("id")).toString();
        return ids;
    };
    QCOMPARE(rowsIn(0), QStringList({mockId(302), mockId(312)}));
    QCOMPARE(rowsIn(2), QStringList({mockId(304), mockId(303)}));
    const auto bossGroup = QStringLiteral("floatingDutyNotesGroup_p:b2");
    QVERIFY(!scene.item(bossGroup, true));
    QVERIFY(!scene.item(previous, true)->isEnabled());
    for (int id : {305, 306, 307, 308, 313}) QVERIFY(scene.item(bodyName(id), true));
    for (int id : {301, 303, 304, 309, 310, 311}) QVERIFY(!scene.item(bodyName(id), true));
    QVERIFY(scene.grab(QStringLiteral("duty-notes-entered")));

    checkMacroCopyFromTheNotes(scene, dialog, macro);
    if (QTest::currentTestFailed())
        return;

    QVERIFY(scene.click(next));
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 2"));
    QVERIFY(scene.item(bossGroup, true));
    QVERIFY(!scene.item(QStringLiteral("floatingDutyNotesGroup_p:open"), true));
    QVERIFY(!scene.item(bodyName(302), true));
    const auto expand = QStringLiteral("floatingDutyNotesExpand_") + mockId(303);
    QTRY_VERIFY(scene.item(expand, true));
    auto *body = scene.item(bodyName(303), true);
    QVERIFY(body);
    QCOMPARE(body->property("lineCount").toInt(), 3);
    QVERIFY(scene.click(expand));
    QTRY_COMPARE(body->property("lineCount").toInt(), 5);
    scene.app->refreshAll();
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 2"));
    QVERIFY(scene.click(next));
    QTRY_COMPARE(phaseText(scene), QStringLiteral("阶段 2"));
    QVERIFY(!scene.item(next, true)->isEnabled());
    for (int id : {305, 306, 307, 308}) QVERIFY(scene.item(bodyName(id), true));
    QVERIFY(scene.click(previous));
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 2"));

    refreshOverlayRun(scene, "ENTERED_DUTY", 4, 701);
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 1"));
    QVERIFY(!scene.item(bodyName(303), true));
    QVERIFY(scene.item(bodyName(309), true));
    refreshOverlayRun(scene, "ENTERED_DUTY", 17, 702);
    QTRY_COMPARE(phaseText(scene), QStringLiteral("开场"));
    QVERIFY(scene.click(next));
    scene.backend.currentRunOverride = {};
    scene.app->refreshAll();
    QTRY_VERIFY(!scene.item(module, true));
    refreshOverlayRun(scene, "ENTERED_DUTY", 17, 703);
    QTRY_COMPARE(phaseText(scene), QStringLiteral("开场"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayDutyNotesTests::pinnedMacrosFollowPlayerOrderInBothForms()
{
    Scene scene;
    scene.backend.communityListOverride = QJsonArray::fromVariantList({
        overlayEntry(302, "macro", "/p Hello", 0, ""),
        overlayEntry(303, "macro", "/p First", 17, "BOSS 1"),
        overlayEntry(304, "macro", "/p Second", 17, "BOSS 2"),
        overlayEntry(305, "reminder", "全程提示\n第二行\n第三行\n第四行", 17, "全程"),
        overlayEntry(306, "macro", "/p Normal", 0, "", true),
        overlayEntry(307, "macro", "/p Wrong region", 0, "", false, false, "GLOBAL"),
        overlayEntry(308, "macro", "/p Not starred", 0, "", false, true),
        overlayEntry(309, "reminder", "换本提示\n第二行", 4, "全程")
    });
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    auto *dialog = openCommunityDialog(scene);
    QVERIFY2(dialog, qPrintable(scene.errors));
    const auto select = [&](int id) {
        return QMetaObject::invokeMethod(dialog, "reveal", Q_ARG(QVariant, mockId(id)))
            && dialog->property("currentId").toString() == mockId(id);
    };
    const auto pin = QStringLiteral("dutyCommunityPinMacro");
    const auto up = QStringLiteral("dutyCommunityPinUp");
    const auto down = QStringLiteral("dutyCommunityPinDown");
    QVERIFY(select(305));
    QVERIFY(!scene.item(pin, true));
    QVERIFY(select(308));
    QVERIFY(scene.item(pin, true) && !scene.item(pin)->isEnabled());
    for (int id : {303, 302, 304, 307}) {
        QVERIFY(select(id));
        QVERIFY(scene.click(pin));
        QTRY_VERIFY(pinnedMacroIds(scene).contains(mockId(id)));
    }
    QVERIFY(select(302));
    QVERIFY(scene.click(up));
    QTRY_COMPARE(pinnedMacroIds(scene), QStringList({mockId(302), mockId(303), mockId(304), mockId(307)}));
    QVERIFY(scene.item(up, true) && !scene.item(up)->isEnabled());
    QVERIFY(scene.click(down));
    QTRY_COMPARE(pinnedMacroIds(scene).value(0), mockId(303));
    QVERIFY(scene.click(up));
    QTRY_COMPARE(pinnedMacroIds(scene).value(0), mockId(302));
    QVERIFY(scene.mainWindow()->grabWindow().save(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence()
                                                + QStringLiteral("/macro-pin-detail.png")));
    QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    dialog->setProperty("pinnedMacros", QVariantList{});
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadView"));
    const QVariantList expected{mockId(302), mockId(303), mockId(304), mockId(307)};
    QTRY_COMPARE(qmlList(dialog->property("pinnedMacros")), expected);

    checkPinnedMacrosInTheFullForm(scene);
    if (QTest::currentTestFailed())
        return;
    checkPinnedMacroInTheMiniBarLanguages(scene);
    if (QTest::currentTestFailed())
        return;
    checkMiniBarMacroCopy(scene);
    if (QTest::currentTestFailed())
        return;
    QVERIFY(QMetaObject::invokeMethod(dialog, "openFor"));
    QTRY_VERIFY(dialog->property("visible").toBool());
    QVERIFY(select(302));
    QVERIFY(scene.click(pin));
    QTRY_VERIFY(!pinnedMacroIds(scene).contains(mockId(302)));
    // A successful refresh removes stale IDs, and must keep other duties' pins.
    scene.backend.communityListOverride = QJsonArray::fromVariantList({
        overlayEntry(303, "macro", "/p First", 17, "BOSS 1"),
        overlayEntry(304, "reminder", "改成提醒", 17, "BOSS 2")
    });
    QVERIFY(QMetaObject::invokeMethod(dialog, "loadLocal"));
    QTRY_COMPARE(pinnedMacroIds(scene), QStringList({mockId(303)}));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayDutyNotesTests::miniRemindersScrollAndFollowTheCurrentPhase()
{
    Scene scene;
    scene.backend.communityListOverride = QJsonArray::fromVariantList({
        overlayEntry(401, "reminder", "第一行\n第二行\n第三行\n第四行\n第五行", 17, "BOSS 1"),
        overlayEntry(402, "reminder", "第二阶段专属", 17, "BOSS 2"),
        overlayEntry(405, "reminder", "第一行\n第二行\n第三行\n第四行\n第五行", 17, "BOSS 3"),
        overlayEntry(403, "reminder", "常驻提醒", 17, "全程"),
        overlayEntry(404, "reminder", "其他区服", 17, "", false, false, "GLOBAL")
    });
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(QStringLiteral("classic"), false, true, false), qPrintable(scene.errors));
    scene.overlay()->setGeometry(QRect(100, 80, 240, 520));
    scene.overlay()->setModules({"duty_notes"});
    scene.overlay()->setForm(QStringLiteral("mini"));
    QVERIFY(scene.showFloating());
    refreshOverlayRun(scene, "ENTERED_DUTY", 17, 701, "boss1");
    const auto name = QStringLiteral("floatingMiniReminderText");
    const auto text = [&] {
        auto *body = scene.item(name, true);
        return body ? body->property("text").toString() : QString();
    };
    QTRY_VERIFY(text().contains(QStringLiteral("第五行")));
    QVERIFY(text().contains(QStringLiteral("常驻提醒")));
    QVERIFY(!text().contains(QStringLiteral("第二阶段专属")));
    QVERIFY(!text().contains(QStringLiteral("其他区服")));
    QVERIFY(!scene.item(QStringLiteral("floatingMiniMacroCopy"), true));
    QTest::mouseMove(scene.floating(), QPoint(2, 2));
    QTRY_VERIFY(scene.item(name)->height() > scene.item(name)->parentItem()->height());
    QVERIFY(scene.grab(QStringLiteral("macro-pin-reminder")));
    const int reminderHeight = scene.floating()->height();
    QTRY_COMPARE_WITH_TIMEOUT(scene.item(name)->y(), -2 * scene.item(name)->property("lineHeight").toReal(), 7000);
    // A different phase may use identical wording. Its first page still comes first.
    refreshOverlayRun(scene, "ENTERED_DUTY", 17, 701, "boss3");
    QTRY_COMPARE(scene.item(name)->y(), 0);
    QVERIFY(text().contains(QStringLiteral("第五行")));
    refreshOverlayRun(scene, "ENTERED_DUTY", 17, 701, "boss2");
    QTRY_VERIFY(text().contains(QStringLiteral("第二阶段专属")));
    QVERIFY(!text().contains(QStringLiteral("第五行")));
    QTRY_COMPARE(scene.item(name)->y(), 0);
    refreshOverlayRun(scene, "ENTERED_DUTY", 4, 702);
    QTRY_VERIFY(!scene.item(name, true));
    QTRY_VERIFY(scene.floating()->height() < reminderHeight);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayDutyNotesTests::floatingNotesEmptyStateOpensTheCommunityDialog()
{
    Scene scene;
    scene.backend.communityListOverride = QJsonArray{};
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::Entered);
    QVERIFY2(scene.create(QStringLiteral("harendotes"), true, true), qPrintable(scene.errors));
    scene.overlay()->setModules({"duty_notes"});
    scene.overlay()->setGeometry(QRect(100, 80, 240, 500));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.item(QStringLiteral("floatingDutyNotesEmpty"), true));
    QVERIFY(!scene.item(QStringLiteral("floatingDutyNotesPrevious"), true));
    QVERIFY(!scene.item(QStringLiteral("floatingDutyNotesNext"), true));
    const auto manage = QStringLiteral("floatingDutyNotesManage");
    const struct { const char *locale; const char *label; } languages[] = {
        {.locale = "zh-CN", .label = "打开提醒与宏"},
        {.locale = "zh-TW", .label = "開啟提醒與巨集"},
        {.locale = "en", .label = "Open reminders & macros"},
        {.locale = "ja", .label = "リマインダーとマクロを開く"}
    };
    const auto manageText = [&] {
        const auto *button = scene.item(manage, true);
        return button ? button->property("text").toString() : QString();
    };
    for (const auto &language : languages) {
        scene.language.setLanguage(QString::fromLatin1(language.locale));
        QTRY_COMPARE(manageText(), QString::fromUtf8(language.label));
        const auto *button = scene.item(manage, true);
        QTRY_VERIFY(button->width() > 0 && button->width() <= button->parentItem()->width());
    }
    auto *dialog = scene.root->findChild<QObject *>(QStringLiteral("dutyCommunityDialog"));
    QVERIFY(dialog);
    QVERIFY(!dialog->property("visible").toBool());
    scene.mainWindow()->hide();
    QVERIFY(scene.click(manage));
    QTRY_VERIFY(scene.mainWindow()->isVisible());
    QTRY_VERIFY(dialog->property("visible").toBool());
    QCOMPARE(dialog->property("activeScope").toString(), QStringLiteral("cur"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayDutyNotesTests::floatingNotesInterleaveTrashAndBosses()
{
    Scene scene;
    scene.backend.communityListOverride = QJsonArray::fromVariantList({
        overlayEntry(327, "reminder", "尾王读条时留意场地。", 17, "BOSS 3"),
        overlayEntry(324, "reminder", "先打会施法的小怪，留一次打断。", 17, "小怪二"),
        overlayEntry(323, "reminder", "站到侧面避开正面攻击。", 17, "BOSS 1"),
        overlayEntry(328, "macro", "/p 这段请把两组小怪拉到一起。", 17, "Trash 2"),
        overlayEntry(326, "reminder", "先清门前巡逻的那一只。", 17, "道中雑魚 3"),
        overlayEntry(321, "reminder", "沿途遇到小怪时注意队友位置。", 17, "道中"),
        overlayEntry(325, "reminder", "提前散开，留意头顶标记。", 17, "BOSS 2"),
        overlayEntry(322, "reminder", "第一组小怪沿左墙集中。", 17, "道中 1")
    });
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::Entered);
    QVERIFY2(scene.create(QStringLiteral("harendotes"), true, true), qPrintable(scene.errors));
    scene.overlay()->setGeometry(QRect(100, 80, 340, 760));
    const auto originalModules = scene.overlay()->modules();
    const auto notes = QStringLiteral("duty_notes");
    scene.overlay()->toggleModule(notes);
    scene.overlay()->moveModuleTo(notes, static_cast<int>(originalModules.indexOf(QStringLiteral("elapsed")) + 1));
    auto enabled = scene.overlay()->modules();
    QVERIFY(enabled.removeOne(notes));
    QCOMPARE(enabled, originalModules);
    QVERIFY(scene.showFloating());
    QTRY_COMPARE(phaseText(scene), QStringLiteral("小怪"));

    const auto *dialog = scene.root->findChild<QObject *>(QStringLiteral("dutyCommunityDialog"));
    QVERIFY(dialog);
    QStringList headers;
    const auto listEntries = qmlList(dialog->property("listEntries"));
    for (const auto &entry : listEntries) {
        const auto line = entry.toMap();
        if (line.value(QStringLiteral("kind")).toString() == QStringLiteral("head"))
            headers << line.value(QStringLiteral("label")).toString();
    }
    const QStringList expected{"小怪", "小怪 1", "BOSS 1", "小怪 2", "BOSS 2", "小怪 3", "BOSS 3"};
    QCOMPARE(headers, expected);
    const auto next = QStringLiteral("floatingDutyNotesNext");
    const auto previous = QStringLiteral("floatingDutyNotesPrevious");
    for (qsizetype index = 0; index < expected.size(); ++index) {
        if (index > 0) QVERIFY(scene.click(next));
        QTRY_COMPARE(phaseText(scene), expected[index]);
        QVERIFY(scene.item(bodyName(321 + index), true));
        if (index > 0) QVERIFY(!scene.item(bodyName(320 + index), true));
        if (index == 3) {
            QVERIFY(scene.item(bodyName(328), true));
            scene.language.setLanguage(QStringLiteral("en"));
            QTRY_COMPARE(phaseText(scene), QStringLiteral("Trash 2"));
            scene.language.setLanguage(QStringLiteral("zh-CN"));
            QTRY_COMPARE(phaseText(scene), QStringLiteral("小怪 2"));
            for (const auto *module : {"attempts", "progress", "current_duty", "elapsed", "dungeons", "jobs"})
                QVERIFY(scene.item(QStringLiteral("floatingModule_") + QString::fromLatin1(module), true));
            QTest::mouseMove(scene.floating(), QPoint(8, 18));
            QVERIFY(scene.grab(QStringLiteral("duty-notes-interleaved")));
        } else {
            QVERIFY(!scene.item(bodyName(328), true));
        }
    }
    QVERIFY(!scene.item(next, true)->isEnabled());
    QVERIFY(scene.click(previous));
    QTRY_COMPARE(phaseText(scene), QStringLiteral("小怪 3"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayDutyNotesTests::floatingNotesApplyAutomaticStageWithoutHidingStatistics()
{
    Scene scene;
    scene.backend.communityListOverride = QJsonArray::fromVariantList({
        overlayEntry(481, "reminder", "第一段小怪。", 676, "小怪 1"),
        overlayEntry(482, "reminder", "第一个 BOSS。", 676, "BOSS 1"),
        overlayEntry(483, "reminder", "第二段小怪。", 676, "小怪 2"),
        overlayEntry(484, "macro", "/p 泰丝琳点名时散开。", 676, "BOSS 2"),
        overlayEntry(485, "reminder", "全程留意队友位置。", 676, "全程"),
        overlayEntry(486, "reminder", "未标阶段的提醒。", 676, ""),
        overlayEntry(487, "reminder", "道中通用提醒。", 676, "道中"),
        overlayEntry(488, "reminder", "开场提醒。", 676, "开场"),
        overlayEntry(489, "reminder", "尾王留意点名。", 676, "尾王"),
        overlayEntry(490, "macro", "/p 注意魔导炮艇的火炎放射。", 32, "BOSS 2"),
        overlayEntry(491, "reminder", "先打龙之幻象。", 32, "BOSS 3")
    });
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::Entered);
    QVERIFY2(scene.create(QStringLiteral("harendotes"), true, true), qPrintable(scene.errors));
    scene.overlay()->setGeometry(QRect(100, 80, 340, 690));
    const auto notes = QStringLiteral("duty_notes");
    const auto originalModules = scene.overlay()->modules();
    scene.overlay()->toggleModule(notes);
    scene.overlay()->moveModuleTo(notes, static_cast<int>(originalModules.indexOf(QStringLiteral("elapsed")) + 1));
    auto enabled = scene.overlay()->modules();
    QVERIFY(enabled.removeOne(notes));
    QCOMPARE(enabled, originalModules);
    refreshOverlayRun(scene, "ENTERED_DUTY", 676, 801, "unknown");
    QVERIFY(scene.showFloating());

    QTRY_COMPARE(phaseText(scene), QStringLiteral("当前阶段待识别"));
    QVERIFY(!scene.item(bodyName(481), true));
    QVERIFY(scene.item(bodyName(485), true));
    QVERIFY(scene.item(bodyName(486), true));
    const auto previous = QStringLiteral("floatingDutyNotesPrevious");
    const auto nextStage = QStringLiteral("floatingDutyNotesNext");
    const auto resume = QStringLiteral("floatingDutyNotesResumeAuto");
    QVERIFY(scene.item(previous, true));
    QVERIFY(!scene.item(previous, true)->isEnabled());
    QVERIFY(scene.item(nextStage, true)->isEnabled());
    QVERIFY(!scene.item(resume, true));

    applyPhase(scene, "trash1");
    QTRY_COMPARE(phaseText(scene), QStringLiteral("小怪 1"));
    QVERIFY(scene.item(bodyName(481), true));
    QVERIFY(scene.item(bodyName(487), true));
    QVERIFY(scene.item(bodyName(488), true));
    applyPhase(scene, "boss1");
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 1 · 得到宽恕的失调"));
    QVERIFY(!scene.item(bodyName(481), true));
    QVERIFY(!scene.item(bodyName(487), true));
    QVERIFY(!scene.item(bodyName(488), true));
    QVERIFY(scene.item(bodyName(482), true));
    applyPhase(scene, "trash2");
    QTRY_COMPARE(phaseText(scene), QStringLiteral("小怪 2"));
    QVERIFY(scene.item(bodyName(483), true));
    QVERIFY(!scene.item(bodyName(482), true));
    applyPhase(scene, "boss2");
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 2 · 得到宽恕的泰丝琳"));
    QVERIFY(scene.item(bodyName(484), true));
    QVERIFY(!scene.item(bodyName(483), true));
    QVERIFY(scene.item(bodyName(485), true));
    for (const auto *module : {"attempts", "progress", "current_duty", "elapsed", "dungeons", "jobs"})
        QVERIFY(scene.item(QStringLiteral("floatingModule_") + QString::fromLatin1(module), true));
    QTRY_VERIFY(scene.item(QStringLiteral("floatingCategorySegment"), true));
    auto *summary = scene.item(QStringLiteral("floatingDungeonState"), true);
    QVERIFY(summary);
    QTRY_COMPARE(summary->property("text").toString(), QStringLiteral("71/88"));
    QVERIFY(scene.textItemsContaining(QStringLiteral("沙斯塔夏溶洞")).isEmpty());
    QVERIFY(scene.textItemsContaining(QStringLiteral("铜铃铜山")).isEmpty());
    QTest::mouseMove(scene.floating(), QPoint(8, 18));
    QVERIFY(scene.grab(QStringLiteral("duty-notes-holminster-automatic")));

    scene.language.setLanguage(QStringLiteral("en"));
    QTRY_COMPARE(phaseText(scene), QStringLiteral("Boss 2 · Tesleen, the Forgiven"));
    scene.language.setLanguage(QStringLiteral("ja"));
    QTRY_COMPARE(phaseText(scene), QStringLiteral("ボス 2 · フォーギヴン・テスリーン"));
    scene.language.setLanguage(QStringLiteral("zh-TW"));
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 2 · 得到寬恕的泰絲琳"));
    scene.language.setLanguage(QStringLiteral("zh-CN"));
    QTRY_COMPARE(phaseText(scene), QStringLiteral("BOSS 2 · 得到宽恕的泰丝琳"));

    checkHolminsterManualStage(scene);
    if (QTest::currentTestFailed())
        return;
    checkKeeperOfTheLakeStages(scene);
    if (QTest::currentTestFailed())
        return;
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// A reminder in the float reads as its author wrote it. With status icons it is StyledText, which
// reads markup and folds runs of white space: every piece the player wrote is escaped, so markup
// is shown as written and the only image is the catalogue's icon, and the spacing is kept -
// indentation, a run of spaces, a tab (audit 2026-12-06, R2a-3, R2a-4). Without an icon at hand
// (a build without the game art) it is plain text.
void OverlayDutyNotesTests::floatingNotesShowAReminderAsItWasWritten()
{
    Scene scene;
    const QString written = QString::fromUtf8("<img src=\"http://127.0.0.1:9/x.png\"><a href=\"x\">l</a> & 眩晕\n"
                                              "   靠墙  再开减伤\t完");
    scene.backend.communityListOverride = QJsonArray::fromVariantList({
        overlayEntry(331, "reminder", written.toUtf8().constData(), 17, "")});
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::Entered);
    QVERIFY2(scene.create(QStringLiteral("harendotes"), true, true), qPrintable(scene.errors));
    scene.overlay()->setModules({"duty_notes"});
    scene.overlay()->setGeometry(QRect(100, 80, 340, 600));
    QVERIFY(scene.showFloating());
    QQuickItem *body = nullptr;
    const auto findBody = [&] {
        body = scene.item(bodyName(331), true);
        return body != nullptr;
    };
    QTRY_VERIFY(findBody());
    auto *dialog = scene.root->findChild<QObject *>(QStringLiteral("dutyCommunityDialog"));
    QVERIFY(dialog);
    QVariant marks;
    QVERIFY(QMetaObject::invokeMethod(dialog, "statusMarks", Q_RETURN_ARG(QVariant, marks),
                                      Q_ARG(QVariant, QStringLiteral("zh-Hans"))));
    const QString shown = body->property("text").toString();
    if (qmlList(marks).isEmpty()) {
        QCOMPARE(shown, written);
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
        return;
    }
    // Qt.escapeHtml (Qt 6.12) writes the author's quotes as &quot; as well.
    QVERIFY2(shown.startsWith(QStringLiteral("&lt;img src=&quot;http://127.0.0.1:9/x.png&quot;&gt;&lt;a href=&quot;x&quot;&gt;l&lt;/a&gt; &amp; ")),
             qPrintable(shown));
    QCOMPARE(shown.count(QStringLiteral("<img ")), 1);
    QVERIFY2((shown.contains(QStringLiteral("<img src=\"qrc:")) || shown.contains(QStringLiteral("<img src=\"file:")))
                 && shown.contains(QStringLiteral("statuses/icon_215004.png")), qPrintable(shown));
    QVERIFY2(shown.endsWith(QString::fromUtf8("<br>&nbsp;&nbsp;&nbsp;靠墙 &nbsp;再开减伤 &nbsp;&nbsp;&nbsp;完")),
             qPrintable(shown));
    QCOMPARE(body->property("elide").toInt(), int(Qt::ElideNone));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// The float's 攻略 button is an icon alone, so its tooltip is the sentence that says where it
// goes, not the caption with an arrow a text button shows (audit 2026-11-26 L3-1).
void OverlayDutyNotesTests::overlayGuideTipSaysWhereItGoes()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.overlay()->toggleModule(QStringLiteral("current_duty"));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.item(QStringLiteral("floatingDutyGuide"), true));
    QVERIFY(scene.item(QStringLiteral("floatingDutyGuide"), true)->activeFocusOnTab());
    QCOMPARE(scene.item(QStringLiteral("floatingDutyGuide"), true)->property("tip").toString(),
             QString::fromUtf8("在浏览器打开「新大陆见闻录」的攻略目录"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

MR_DESKTOP_TEST_SUITE(OverlayDutyNotes)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    OverlayDutyNotesTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "OverlayDutyNotesTests.moc"
