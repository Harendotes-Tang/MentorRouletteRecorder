// 设置 › 成就 (pages/SettingsGoalTab.qml): the 目标 / 起始次数 the player types against what
// the Collector stores. What was typed stays until a save of it is accepted - through a refusal,
// and while the save is out - as in the first-run guide (BaselineDialog). Real QML from source
// over an AppController on a small scripted backend.
#include "DesktopTestRunner.h"
#include "CollectorRefusalTestSupport.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "TestFonts.h"
#include "WorkflowSceneFixture.h"
#include "ShellWindowFixture.h"
#include "AppController.h"
#include "AppSettings.h"
#include "Formatters.h"
#include "IBackend.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <memory>
#include <tuple>

namespace {

/// The overview read answers one 国服 achievement, goal 2000 and 起始次数 640, whose progress grows
/// by one on every read (a run recorded meanwhile), so each read changes the dashboard. A baseline
/// save is refused, held, or answered with what is stored, as a test asks.
class AchievementBackend final : public mr::IBackend
{
public:
    int reads = 0;
    bool refuseSaves = false;
    bool holdSaves = false;
    bool failStatus = false;
    bool holdNextStatus = false;
    bool connected = true;
    QString databasePath;
    QJsonObject profileDashboard;
    QJsonObject lastSave;
    QPointer<mr::BackendReply> heldStatus;
    QList<QPointer<mr::BackendReply>> heldSaves;

    QString backendName() const override { return QStringLiteral("mock"); }
    bool isConnected() const override { return connected; }

    void setConnected(bool value)
    {
        connected = value;
        Q_EMIT connectionChanged();
    }

    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        auto *reply = new mr::BackendReply(type, type, this);
        QJsonObject answer;
        if (type == QLatin1String("GetStatus")) {
            if (holdNextStatus) {
                holdNextStatus = false;
                heldStatus = reply;
                return reply;
            }
            if (failStatus) {
                QTimer::singleShot(0, reply, [reply] { reply->fail("ERR_TIMEOUT", "status unavailable"); });
                return reply;
            }
            if (!databasePath.isEmpty())
                answer.insert(QStringLiteral("database_path"), databasePath);
        }
        if (type == QLatin1String("UpdateAchievementBaseline")) {
            lastSave = payload;
            if (holdSaves) {
                heldSaves.append(reply);
                return reply;
            }
            const bool refuse = refuseSaves;
            QTimer::singleShot(0, reply, [reply, refuse] {
                if (refuse)
                    reply->fail(QStringLiteral("ERR_BAD_REQUEST"), QStringLiteral("fixture refusal"));
                else
                    reply->succeed(stored());
            });
            return reply;
        }
        if (type == QLatin1String("GetDashboardStats")) {
            ++reads;
            answer = profileDashboard;
            if (answer.isEmpty()) {
                answer = {{QStringLiteral("achievements"), QJsonArray{QJsonObject{
                    {QStringLiteral("region"), QStringLiteral("CN")}, {QStringLiteral("goal_count"), 2000},
                    {QStringLiteral("baseline_completed_count"), 640},
                    {QStringLiteral("achievement_progress"), 640 + reads},
                    {QStringLiteral("remaining"), 2000 - 640 - reads}}}}};
            }
        }
        QTimer::singleShot(0, reply, [reply, answer, type] { mrtest::answerUnmodelled(reply, type, answer); });
        return reply;
    }

    /// What an accepted save answers: the figures stored, which this fixture never changes.
    static QJsonObject stored()
    {
        return {{QStringLiteral("goal_count"), 2000}, {QStringLiteral("baseline_completed_count"), 640}};
    }
};

/// 设置 › 成就 alone in a window. Declared in this order, it is torn down window first.
struct GoalTabScene
{
    AchievementBackend backend;
    std::unique_ptr<mr::AppController> controller;
    mr::Formatters formatters;
    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QString errors;

    bool open(mr::AppSettings *settings = nullptr)
    {
        controller = std::make_unique<mr::AppController>(&backend, settings);
        engine.rootContext()->setContextProperty(QStringLiteral("App"), controller.get());
        engine.rootContext()->setContextProperty(QStringLiteral("Fmt"), &formatters);
        engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder
ApplicationWindow {
    width: 900; height: 760; visible: true
    ColumnLayout { anchors.fill: parent; SettingsGoalTab { id: tab; objectName: "goalTab" } }
    BaselineDialog {
        objectName: "guide"
        settingsLoaded: tab.settingsLoaded
        anchors.centerIn: Overlay.overlay
    }
})", QUrl());
        root.reset(component.create());
        errors = component.errorString();
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        return window && QTest::qWaitForWindowExposed(window);
    }
    QQuickItem *item(const char *name) const
    {
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        return window ? mrtest::findVisualItem(window->contentItem(), QString::fromLatin1(name)) : nullptr;
    }
    QString text(const char *name) const
    {
        auto *found = item(name);
        return found ? found->property("text").toString() : QString();
    }
    /// Types \a goal and \a baseline as the player does (the fields have the keyboard), and a reason.
    void type(const QString &goal, const QString &baseline) const
    {
        item("goalField")->forceActiveFocus();
        item("goalField")->setProperty("text", goal);
        item("baselineField")->forceActiveFocus();
        item("baselineField")->setProperty("text", baseline);
        item("baselineReasonField")->setProperty("text", QStringLiteral("补上旧号的次数"));
    }
};

class AchievementSettingsTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerShippingQml());
    }

    void reopenedGuideMergesOnlyTheUntouchedFieldAfterSettingsSave_data()
    {
        QTest::addColumn<bool>("editGoal");
        QTest::newRow("type-goal") << true;
        QTest::newRow("type-baseline") << false;
    }

    void reopenedGuideMergesOnlyTheUntouchedFieldAfterSettingsSave()
    {
        QFETCH(bool, editGoal);
        Shell shell;
        const QString update = QStringLiteral("UpdateAchievementBaseline");
        const QString read = QStringLiteral("GetDashboardStats");
        shell.backend.answers.insert(read, dashboard(2000, 10));
        shell.backend.holdTypes << update;
        QVERIFY2(shell.create(), qPrintable(shell.errors));
        QTRY_VERIFY(shell.controller->achievementSettingsLoaded());
        QVERIFY(shell.openSettingsTab(QStringLiteral("goal")));
        shell.controller->updateAchievementBaseline(3000, 100, QStringLiteral("核对"));
        auto *guide = shell.named(QStringLiteral("baselineDialog"));
        QVERIFY(guide && QMetaObject::invokeMethod(guide, "openDialog", Q_ARG(QVariant, true)));
        QVERIFY(shell.click(editGoal ? QStringLiteral("baselineGoalField") : QStringLiteral("baselineCountField")));
        QTest::keyClick(shell.window(), Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(shell.window(), Qt::Key_7);
        QTest::keyClick(shell.window(), Qt::Key_7);
        shell.backend.holdTypes << read;
        QVERIFY(shell.backend.held(update));
        shell.backend.held(update)->succeed({{QStringLiteral("goal_count"), 3000},
                                             {QStringLiteral("baseline_completed_count"), 100}});
        QTRY_VERIFY(shell.backend.held(read));
        QVERIFY(!shell.click(QStringLiteral("baselineSaveButton")));
        QVERIFY(!shell.click(QStringLiteral("baselineSkipButton")));
        QCOMPARE(shell.backend.callsOf(update).size(), 1);
        shell.backend.held(read)->succeed(dashboard(3000, 100));
        QTRY_VERIFY(guide->property("settingsLoaded").toBool());
        QCOMPARE(guide->property("baselineText").toInt(), editGoal ? 100 : 77);
        QCOMPARE(guide->property("goalText").toInt(), editGoal ? 77 : 3000);
        QVERIFY(shell.click(QStringLiteral("baselineSaveButton")));
        const auto updates = shell.backend.callsOf(update);
        QCOMPARE(updates.size(), 2);
        const auto &sent = updates.constLast().payload;
        QCOMPARE(sent.value(QStringLiteral("baseline_completed_count")).toInt(), editGoal ? 100 : 77);
        QCOMPARE(sent.value(QStringLiteral("goal_count")).toInt(), editGoal ? 77 : 3000);
    }

    void aSuccessfulDashboardStillNeedsAnIdentifiedDatabase()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
        GoalTabScene scene;
        scene.backend.failStatus = true;
        QVERIFY2(scene.open(&settings), qPrintable(scene.errors));
        QTRY_VERIFY(scene.controller->achievementSettingsLoaded());
        QTRY_VERIFY(scene.controller->databaseIdentityReadFailed());
        auto *guide = scene.root->findChild<QObject *>(QStringLiteral("guide"));
        QVERIFY(guide && QMetaObject::invokeMethod(guide, "openDialog", Q_ARG(QVariant, QVariant(false))));
        QTRY_VERIFY(guide->property("opened").toBool());
        auto *retry = scene.item("baselineRetryButton");
        auto *cardRetry = scene.item("achievementSettingsRetry");
        auto *cancel = scene.item("baselineCancelButton");
        QVERIFY(cancel && cancel->isVisible() && cancel->isEnabled());
        QVERIFY(retry && retry->isVisible() && retry->isEnabled());
        QVERIFY(cardRetry && cardRetry->isVisible());
        QVERIFY(!scene.item("baselineSaveButton")->isEnabled());

        scene.backend.holdNextStatus = true;
        QVERIFY(QMetaObject::invokeMethod(retry, "clicked"));
        auto previous = scene.backend.heldStatus;
        QVERIFY(previous);
        QTRY_VERIFY(retry->property("busy").toBool() && !retry->isEnabled());
        // A rescan supersedes the status read used by the button. Neither
        // the older path nor the new answer with no path can unlock saves.
        // cppcheck-suppress redundantAssignment ; the code under test reads it through the reference it holds
        scene.backend.holdNextStatus = true;
        scene.controller->rescanGame();
        auto rescan = scene.backend.heldStatus;
        QVERIFY(rescan && rescan != previous);
        previous->succeed({{"database_path", directory.filePath(QStringLiteral("stale.db"))}});
        QVERIFY(!scene.controller->recovery()->identityVerified());
        QVERIFY(scene.controller->dashboardRetrying());
        rescan->succeed({});
        QTRY_VERIFY(retry->isEnabled() && retry->isVisible());
        QVERIFY(!scene.controller->recovery()->identityVerified());

        scene.backend.holdNextStatus = true;
        QVERIFY(QMetaObject::invokeMethod(retry, "clicked"));
        QVERIFY(scene.backend.heldStatus && scene.backend.heldStatus != rescan);
        scene.backend.heldStatus->succeed({{"database_path", directory.filePath(QStringLiteral("current.db"))}});
        QTRY_VERIFY(!scene.controller->dashboardRetrying());
        QVERIFY(scene.controller->recovery()->identityVerified());
        QVERIFY(!scene.controller->databaseIdentityReadFailed());
        QVERIFY(!retry->isVisible() && !cardRetry->isVisible());
        QVERIFY(scene.item("baselineSaveButton")->isEnabled());
    }

    void reconnectKeepsTheSelectedProfileOnlyInTheSameDatabase()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
        GoalTabScene scene;
        const auto dashboard = [](int currentId, const QString &otherRegion) {
            const QJsonObject current{{"region", "CN"}, {"profile_id", currentId}, {"is_current", true},
                                      {"goal_count", 2000}, {"baseline_completed_count", 640}};
            const QJsonObject other{{"region", otherRegion}, {"profile_id", 5}, {"is_current", otherRegion == "TC"},
                                    {"goal_count", 500}, {"baseline_completed_count", 11}};
            return QJsonObject{{"achievements", QJsonArray{current}}, {"profiles", QJsonArray{current, other}}};
        };
        scene.backend.holdSaves = true;
        scene.backend.databasePath = directory.filePath(QStringLiteral("a.db"));
        scene.backend.profileDashboard = dashboard(1, QStringLiteral("CN"));
        QVERIFY2(scene.open(&settings), qPrintable(scene.errors));
        auto *save = scene.item("saveAchievementButton");
        QVERIFY(save && scene.item("goalField") && scene.item("baselineField") && scene.item("baselineReasonField"));
        QTRY_VERIFY(save->isEnabled());
        scene.controller->setBaselineProfileId(5);
        QTRY_COMPARE(scene.text("baselineField"), QStringLiteral("11"));
        scene.type(QStringLiteral("3000"), QStringLiteral("999"));

        scene.backend.setConnected(false);
        QVERIFY(!save->isEnabled());
        scene.backend.setConnected(true);
        QTRY_VERIFY(save->isEnabled());
        QCOMPARE(scene.controller->baselineProfileId(), 5);
        QCOMPARE(scene.text("baselineField"), QStringLiteral("999"));

        // B's dashboard arrives before its path. Profile 5 still exists,
        // but belongs to TC and can never be the CN form's write target.
        scene.backend.setConnected(false);
        scene.backend.databasePath.clear();
        scene.backend.profileDashboard = dashboard(2, QStringLiteral("TC"));
        scene.backend.setConnected(true);
        QTRY_COMPARE(scene.controller->characterProfile(5).value("region").toString(), QStringLiteral("TC"));
        QVERIFY(!save->isEnabled());
        QCOMPARE(scene.controller->baselineProfileId(), 0);
        scene.backend.databasePath = directory.filePath(QStringLiteral("b.db"));
        scene.controller->refreshStatus();
        QTRY_VERIFY(save->isEnabled());
        QCOMPARE(scene.text("baselineField"), QStringLiteral("640"));
        QCOMPARE(scene.text("baselineReasonField"), QString());
        scene.type(QStringLiteral("3000"), QStringLiteral("700"));
        QVERIFY(QMetaObject::invokeMethod(scene.item("goalTab"), "submitAchievement"));
        QTRY_COMPARE(scene.backend.heldSaves.size(), 1);
        QCOMPARE(scene.backend.lastSave.value("region").toString(), QStringLiteral("CN"));
        QCOMPARE(scene.backend.lastSave.value("profile_id").toInt(), 2);
    }

    void aDraftWaitsForItsOwnDatabase()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
        GoalTabScene scene;
        scene.backend.holdSaves = true;
        QVERIFY2(scene.open(&settings), qPrintable(scene.errors));
        auto *tab = scene.item("goalTab");
        auto *save = scene.item("saveAchievementButton");
        auto *recovery = scene.controller->recovery();
        QVERIFY(tab && save && scene.item("goalField") && scene.item("baselineField") && scene.item("baselineReasonField"));
        QTRY_VERIFY(scene.controller->achievementSettingsLoaded());
        QVERIFY(!save->isEnabled());
        const QString original = directory.filePath(QStringLiteral("a.db"));
        recovery->setDatabasePath(original);
        QTRY_VERIFY(save->isEnabled());
        scene.type(QStringLiteral("3000"), QStringLiteral("999"));

        // The new dashboard can arrive before GetStatus has identified the database.
        recovery->invalidateIdentity();
        scene.controller->refreshDashboard();
        QVERIFY(!save->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(tab, "submitAchievement"));
        QVERIFY(scene.backend.heldSaves.isEmpty());
        recovery->setDatabasePath(original);
        QTRY_VERIFY(save->isEnabled());
        QCOMPARE(scene.text("goalField"), QStringLiteral("3000"));
        QCOMPARE(scene.text("baselineField"), QStringLiteral("999"));
        QVERIFY(!scene.text("baselineReasonField").isEmpty());

        recovery->invalidateIdentity();
        recovery->setDatabasePath(directory.filePath(QStringLiteral("b.db")));
        QTRY_VERIFY(save->isEnabled());
        QCOMPARE(scene.text("goalField"), QStringLiteral("2000"));
        QCOMPARE(scene.text("baselineField"), QStringLiteral("640"));
        QCOMPARE(scene.text("baselineReasonField"), QString());
        QVERIFY(!tab->property("achievementEdited").toBool());
    }

    // A refused save leaves the figures as typed beside the refusal; the next overview read does
    // not put the stored ones back. An accepted save lets them in again (review 2026-12-14, #30).
    void aRefusedDraftStaysUntilASaveIsAccepted()
    {
        GoalTabScene scene;
        scene.backend.refuseSaves = true;
        QVERIFY2(scene.open(), qPrintable(scene.errors));
        QObject *tab = scene.item("goalTab");
        QVERIFY(tab && scene.item("goalField") && scene.item("baselineField") && scene.item("baselineReasonField"));
        QTRY_VERIFY(scene.controller->achievementSettingsLoaded());
        QTRY_COMPARE(scene.text("baselineField"), QStringLiteral("640"));
        scene.type(QStringLiteral("3000"), QStringLiteral("999"));
        QVERIFY(QMetaObject::invokeMethod(tab, "submitAchievement"));
        QTRY_VERIFY(!tab->property("baselineErrorText").toString().isEmpty());
        QTRY_VERIFY(!scene.controller->baselineSaving());

        const int before = scene.backend.reads;
        scene.controller->refreshDashboard();
        QTRY_VERIFY(scene.backend.reads > before);
        QTest::qWait(50);
        QCOMPARE(scene.text("goalField"), QStringLiteral("3000"));
        QCOMPARE(scene.text("baselineField"), QStringLiteral("999"));
        QVERIFY(!tab->property("baselineErrorText").toString().isEmpty());

        scene.backend.refuseSaves = false;
        QVERIFY(QMetaObject::invokeMethod(tab, "submitAchievement"));
        QTRY_VERIFY(!scene.controller->baselineSaving());
        QTRY_COMPARE(scene.text("goalField"), QStringLiteral("2000"));
        QCOMPARE(scene.text("baselineField"), QStringLiteral("640"));
        QVERIFY(!tab->property("achievementEdited").toBool());
        QCOMPARE(tab->property("baselineErrorText").toString(), QString());
    }

    // While its save is out the figures cannot change, as in the first-run guide: typed then,
    // they would be overwritten by the read that follows an accepted save (review 2026-12-14,
    // #30 follow-up).
    void theFiguresWaitWhileTheirSaveIsOut()
    {
        GoalTabScene scene;
        scene.backend.holdSaves = true;
        QVERIFY2(scene.open(), qPrintable(scene.errors));
        QObject *tab = scene.item("goalTab");
        QVERIFY(tab && scene.item("goalField") && scene.item("baselineField") && scene.item("baselineReasonField"));
        QTRY_VERIFY(scene.controller->achievementSettingsLoaded());
        QTRY_COMPARE(scene.text("baselineField"), QStringLiteral("640"));
        QVERIFY(scene.item("goalField")->isEnabled());
        scene.type(QStringLiteral("2000"), QStringLiteral("640"));
        QVERIFY(QMetaObject::invokeMethod(tab, "submitAchievement"));
        QTRY_COMPARE(scene.backend.heldSaves.size(), 1);
        QVERIFY(!scene.item("goalField")->isEnabled());
        QVERIFY(!scene.item("baselineField")->isEnabled());
        auto *save = scene.item("saveAchievementButton");
        QVERIFY(save && !save->isEnabled() && save->property("busy").toBool());
        QTest::mouseClick(qobject_cast<QQuickWindow *>(scene.root.get()), Qt::LeftButton, Qt::NoModifier,
                          save->mapToScene(save->boundingRect().center()).toPoint());
        QVERIFY(QMetaObject::invokeMethod(tab, "submitAchievement"));
        QCOMPARE(scene.backend.heldSaves.size(), 1);

        QVERIFY(scene.backend.heldSaves.first());
        scene.backend.heldSaves.first()->succeed(AchievementBackend::stored());
        QTRY_VERIFY(scene.item("goalField")->isEnabled());
        QVERIFY(save->isEnabled());
        QVERIFY(scene.item("baselineField")->isEnabled());
        QTRY_VERIFY(!tab->property("achievementEdited").toBool());
        QCOMPARE(scene.text("goalField"), QStringLiteral("2000"));

        // A request from the guide uses the same reply signals. The card must
        // neither send beside it nor claim its eventual refusal.
        scene.controller->updateAchievementBaseline(2000, 640, QStringLiteral("guide"));
        QTRY_COMPARE(scene.backend.heldSaves.size(), 2);
        QVERIFY(!save->isEnabled() && !save->property("busy").toBool());
        QVERIFY(QMetaObject::invokeMethod(tab, "submitAchievement"));
        QCOMPARE(scene.backend.heldSaves.size(), 2);
        scene.backend.heldSaves.last()->fail(QStringLiteral("ERR_BAD_REQUEST"), QStringLiteral("guide"));
        QTRY_VERIFY(save->isEnabled());
        QCOMPARE(tab->property("baselineErrorText").toString(), QString());
    }

    void achievementTabDropsADraftWhenTheRegionChangesElsewhere();
};

} // namespace

/// 设置 · 成就：成就区服在别处（总览卡片的「修改」、首次引导）被改掉时，
/// 页面丢掉上一区服未保存的数字，换成新区服保存的目标与起始次数（审查 K1-2）。
void AchievementSettingsTests::achievementTabDropsADraftWhenTheRegionChangesElsewhere()
{
    WorkflowBackend backend;
    backend.answerFor = [](const QString &type, const QJsonObject &payload) -> QJsonObject {
        if (type != QLatin1String("GetDashboardStats"))
            return {};
        const QString asked = payload.value(QStringLiteral("filter")).toObject()
                                  .value(QStringLiteral("region")).toString();
        QJsonArray achievements;
        for (const auto &[region, goal, baseline] : {std::tuple{QStringLiteral("CN"), 2000, 640},
                                                    std::tuple{QStringLiteral("TC"), 1500, 70}}) {
            if (!asked.isEmpty() && asked != region)
                continue;
            achievements.append(QJsonObject{{QStringLiteral("region"), region},
                                            {QStringLiteral("goal_count"), goal},
                                            {QStringLiteral("baseline_completed_count"), baseline},
                                            {QStringLiteral("achievement_progress"), baseline},
                                            {QStringLiteral("remaining"), goal - baseline}});
        }
        return {{QStringLiteral("achievements"), achievements}};
    };
    mr::AppController controller(&backend, nullptr);
    mr::Formatters formatters;
    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("App"), &controller);
    engine.rootContext()->setContextProperty(QStringLiteral("Fmt"), &formatters);
    engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
    QQmlComponent component(&engine);
    component.setData(R"(import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder
ApplicationWindow {
    width: 900; height: 760; visible: true
    ColumnLayout { anchors.fill: parent; SettingsGoalTab { objectName: "goalTab" } }
})", QUrl());
    const std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(QTest::qWaitForWindowExposed(window));
    auto *tab = mrtest::findVisualItem(window->contentItem(), QStringLiteral("goalTab"));
    auto *goal = mrtest::findVisualItem(window->contentItem(), QStringLiteral("goalField"));
    auto *baseline = mrtest::findVisualItem(window->contentItem(), QStringLiteral("baselineField"));
    QVERIFY(tab && goal && baseline);
    QTRY_VERIFY(controller.achievementSettingsLoaded());
    QTRY_COMPARE(baseline->property("text").toString(), QStringLiteral("640"));
    // A CN draft, typed and left unsaved.
    goal->forceActiveFocus();
    goal->setProperty("text", QStringLiteral("3000"));
    baseline->forceActiveFocus();
    baseline->setProperty("text", QStringLiteral("999"));
    QVERIFY(tab->property("achievementEdited").toBool());

    // Another page picks 繁中服.
    controller.setBaselineRegion(QStringLiteral("TC"));
    QTRY_VERIFY(controller.achievementSettingsLoaded());
    QTRY_COMPARE(goal->property("text").toString(), QStringLiteral("1500"));
    QCOMPARE(baseline->property("text").toString(), QStringLiteral("70"));
    QVERIFY(!tab->property("achievementEdited").toBool());
    QCOMPARE(tab->property("baselineErrorText").toString(), QString());
}

MR_DESKTOP_TEST_SUITE(AchievementSettings)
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
    AchievementSettingsTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "AchievementSettingsTests.moc"
