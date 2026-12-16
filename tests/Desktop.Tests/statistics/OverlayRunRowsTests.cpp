// Statistics float run rows: duty guide, pace bar, state marks, category icons, pills and category bar.
// The rest of the float's tests live in StatisticsOverlayTests.cpp, OverlayPreferencesTests.cpp,
// OverlayMiniBarTests.cpp and OverlayAttemptPeriodsTests.cpp.

#include "DesktopTestRunner.h"
#include "StatisticsSceneFixture.h"
#include "StatisticsOverlayRuns.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "AppSettings.h"
#include "BundledFonts.h"
#include "DutyCatalog.h"
#include "MockBackend.h"
#include "RecoveryController.h"
#include "StatsModels.h"
#include "StatisticsOverlayController.h"
#include "TrayController.h"

#include <QAction>
#include <QApplication>
#include <QAnimationDriver>
#include <QColor>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QMenu>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QPointer>
#include <QSettings>
#include <QScreen>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTimeZone>
#include <QVariantAnimation>
#include <algorithm>
#include <bit>
#include <limits>
#include <memory>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {
class OverlayRunRowsTests : public QObject
{
    Q_OBJECT
public:
    Q_INVOKABLE void rememberGuideUrl(const QUrl &url) { m_openedGuide = url; }

private:
    QUrl m_openedGuide;

private Q_SLOTS:
    void initTestCase();
    void guideUsesExactDutyIdentity();
    void dutyGuideFollowsTheActiveRunAndOverlayLock();
    void paceBarScalesByTheDutyThenItsCategory_data();
    void paceBarScalesByTheDutyThenItsCategory();
    void stateMarksStayInsideTheFloat();
    void runRowsShowTheCategoryIcon();
    void importedTextIsShownAsWritten();
    void plusPillCountsCompletionsNotBaselineEdits();
    void progressRowsShowTheirOwnFiguresWhileAnotherRegionIsRead();
    void plusPillIgnoresASwitchOfCurrentCharacter();
    void plusPillIgnoresRunsMovedOntoTheCurrentCharacter();
    void plusPillCountsACompletionAfterARefusedMove();
    void pendingPillCountsEveryNewRecord();
    void emptyStateSaysWhenTheHiddenModulesAppear();
    void categoryBarKeepsSmallCategories();
};
} // namespace

void OverlayRunRowsTests::initTestCase()
{
    QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence()));
    QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kAttemptEvidence()));
    registerSceneQmlTypes();
}

void OverlayRunRowsTests::guideUsesExactDutyIdentity()
{
    QVariantMap run{{QStringLiteral("region"), QStringLiteral("CN")},
                    {QStringLiteral("content_id"), 4},
                    {QStringLiteral("territory_id"), 1036},
                    {QStringLiteral("source"), QStringLiteral("AUTO_NETWORK")},
                    {QStringLiteral("detection_confidence"), QStringLiteral("HIGH")}};
    const QUrl directory(QStringLiteral("https://ff14.org/duty/"));
    QCOMPARE(mr::DutyCommunityController::guideUrl(run), directory.resolved(QUrl(QStringLiteral("4.htm"))));
    // The site follows the interface language, not the run's region (owner, 2026-11-24): both
    // Chinese interfaces read 新大陆见闻录, English reads Console Games Wiki under the duty's English
    // name, and Japanese falls back to the English site until it has one of its own.
    const auto guideIn = [&run](const char *language) {
        return mr::DutyCommunityController::guideUrl(run, QString::fromLatin1(language)).toString(QUrl::FullyEncoded);
    };
    const QString wiki = QStringLiteral("https://ffxiv.consolegameswiki.com/wiki/");
    QCOMPARE(guideIn("zh-TW"), directory.resolved(QUrl(QStringLiteral("4.htm"))).toString());
    QCOMPARE(guideIn("en"), wiki + QStringLiteral("Sastasha"));
    QCOMPARE(guideIn("ja"), wiki + QStringLiteral("Sastasha"));
    run[QStringLiteral("content_id")] = 24; // The wiki's own spelling where the client's differs.
    run[QStringLiteral("territory_id")] = 373;
    QCOMPARE(guideIn("en"), wiki + QStringLiteral("The_Tam-Tara_Deepcroft_(Hard)"));
    run[QStringLiteral("content_id")] = 1064; // Unlinked: the wiki's list of duties.
    run.remove(QStringLiteral("territory_id"));
    QCOMPARE(guideIn("en"), wiki + QStringLiteral("Duties"));
    QCOMPARE(mr::DutyCommunityController::guideSite(QStringLiteral("ja")), QStringLiteral("Console Games Wiki"));
    QCOMPARE(mr::DutyCommunityController::guideSite(QStringLiteral("zh-TW")), QString::fromUtf8("新大陆见闻录"));
    run[QStringLiteral("content_id")] = 4;
    run[QStringLiteral("territory_id")] = 1036;
    auto historyRun = run;
    run[QStringLiteral("content_id")] = 28;
    run[QStringLiteral("territory_id")] = 387;
    run[QStringLiteral("region")] = QStringLiteral("GLOBAL");
    QCOMPARE(mr::DutyCommunityController::guideUrl(run), directory.resolved(QUrl(QStringLiteral("28.htm"))));
    QCOMPARE(mr::DutyCommunityController::guideUrl(historyRun), directory.resolved(QUrl(QStringLiteral("4.htm"))));
    run[QStringLiteral("territory_id")] = 1036;
    QCOMPARE(mr::DutyCommunityController::guideUrl(run), directory);
    historyRun[QStringLiteral("detection_confidence")] = QStringLiteral("LOW");
    QCOMPARE(mr::DutyCommunityController::guideUrl(historyRun), directory);
    QCOMPARE(mr::DutyCommunityController::guideUrl({}), directory);

    run[QStringLiteral("region")] = QStringLiteral("CN");
    run[QStringLiteral("detection_confidence")] = QStringLiteral("MEDIUM");
    run.remove(QStringLiteral("content_id"));
    run[QStringLiteral("territory_id")] = 970;
    QCOMPARE(mr::DutyCommunityController::guideUrl(run), directory.resolved(QUrl(QStringLiteral("789.htm"))));

    run[QStringLiteral("region")] = QStringLiteral("TC");
    run[QStringLiteral("territory_id")] = 616;
    QCOMPARE(mr::DutyCommunityController::guideUrl(run), directory.resolved(QUrl(QStringLiteral("235.htm"))));
    run[QStringLiteral("region")] = QStringLiteral("CN");

    // A real but unlinked entry, and a territory shared by several enabled duties.
    run[QStringLiteral("content_id")] = 1064;
    run.remove(QStringLiteral("territory_id"));
    QCOMPARE(mr::DutyCommunityController::guideUrl(run), directory);
    run.remove(QStringLiteral("content_id"));
    run[QStringLiteral("territory_id")] = 391;
    QVERIFY(mr::DutyCommunityController::guideUrl(run) == directory);
    QVERIFY(mr::DutyCommunityController(nullptr).dutyIdentity(run).isEmpty());
}

void OverlayRunRowsTests::dutyGuideFollowsTheActiveRunAndOverlayLock()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.overlay()->toggleModule(QStringLiteral("current_duty"));
    QVERIFY(scene.showFloating());

    const auto guide = QStringLiteral("floatingDutyGuide");
    const auto https = QStringLiteral("https");
    const QUrl directory(QStringLiteral("https://ff14.org/duty/"));
    QDesktopServices::setUrlHandler(https, this, "rememberGuideUrl");
    const auto restoreHandler = qScopeGuard([&] { QDesktopServices::unsetUrlHandler(https); });
    m_openedGuide.clear();

    QVERIFY(scene.click(guide));
    QTRY_COMPARE(m_openedGuide, directory);

    scene.backend.currentRunOverride = {
        {QStringLiteral("state"), QStringLiteral("MENTOR_MATCHED")},
        {QStringLiteral("run"), QJsonObject{{QStringLiteral("region"), QStringLiteral("CN")},
                                          {QStringLiteral("content_id"), 17},
                                          {QStringLiteral("territory_id"), 160}}},
    };
    scene.app->refreshAll();
    QTRY_COMPARE(scene.app->currentRunState(), QStringLiteral("MENTOR_MATCHED"));
    QVERIFY(scene.app->activeCommunityRun().isEmpty());
    QVERIFY(!scene.item(QStringLiteral("floatingCurrentDuty"), true));
    QCOMPARE(m_openedGuide, directory); // A state change never opens the browser.

    QVERIFY(scene.click(guide));
    QTRY_COMPARE(m_openedGuide, directory.resolved(QUrl(QStringLiteral("17.htm"))));

    scene.overlay()->setForm(QStringLiteral("mini"));
    QTRY_VERIFY(scene.item(QStringLiteral("floatingMiniContent"), true));
    scene.backend.currentRunOverride = {};
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    scene.app->refreshAll();
    QTRY_VERIFY(scene.app->currentGuideRun().isEmpty());
    QVERIFY(scene.click(guide));
    QTRY_COMPARE(m_openedGuide, directory);

    scene.overlay()->setLocked(true);
    QTRY_VERIFY(!scene.item(guide, true));
    scene.overlay()->setLocked(false);
    QTRY_VERIFY(scene.item(guide, true));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayRunRowsTests::paceBarScalesByTheDutyThenItsCategory_data()
{
    QTest::addColumn<QString>("category");
    QTest::addColumn<bool>("sameDuty");
    QTest::addColumn<QString>("caption");
    // The live run is 天狼星灯塔 (content 17), a 四人迷宫; the history holds one
    // cleared run of 20:00.
    QTest::newRow("own average") << QStringLiteral("四人迷宫") << true << QStringLiteral("均 20:00");
    QTest::newRow("category average") << QStringLiteral("四人迷宫") << false << QStringLiteral("同类均 20:00");
    QTest::newRow("nothing to measure against") << QStringLiteral("讨伐歼灭战") << false << QString();
}

// 副本用时 measures the time against the duty's average, or its category's
// while the duty has none, and shows no bar with neither. The span used to be
// elapsed x 1.3 for a duty without an average, which held the bar at 77 %
// whatever the time (owner's screenshot, 2026-10-22).
void OverlayRunRowsTests::paceBarScalesByTheDutyThenItsCategory()
{
    QFETCH(QString, category);
    QFETCH(bool, sameDuty);
    QFETCH(QString, caption);
    QVariantMap history = completedRun();
    if (!sameDuty) {
        QVariantMap other;
        const QVariantList duties = mr::DutyCatalog::shared()->allDuties();
        for (const auto &entry : duties) {
            const QVariantMap duty = entry.toMap();
            if (duty.value(QStringLiteral("content_id")).toLongLong() != 17
                && duty.value(QStringLiteral("duty_category")).toString() == category) {
                other = duty;
                break;
            }
        }
        QVERIFY(!other.isEmpty());
        history.insert(QStringLiteral("content_id"), other.value(QStringLiteral("content_id")));
        history.insert(QStringLiteral("duty_name"), other.value(QStringLiteral("duty_name")));
    } else {
        history.insert(QStringLiteral("content_id"), 17);
    }
    history.insert(QStringLiteral("duty_category"), category);
    history.insert(QStringLiteral("duration_ms"), 1200000);

    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    scene.backend.resetRuns({QJsonObject::fromVariantMap(history)});
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    auto *dungeons = scene.app->property("dungeons").value<QObject *>();
    QVERIFY(dungeons);
    QTRY_VERIFY(dungeons->property("count").toInt() > 0);
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::Entered);
    QTRY_COMPARE(scene.app->currentRunState(), QStringLiteral("ENTERED_DUTY"));
    QObject *data = scene.overlayData();
    QVERIFY(data);
    QTRY_VERIFY(scene.item(QStringLiteral("floatingPaceBar")));
    QQuickItem *bar = scene.item(QStringLiteral("floatingPaceBar"));

    if (caption.isEmpty()) {
        QTRY_VERIFY(scene.item(QStringLiteral("floatingElapsed"), true));
        QCOMPARE(data->property("hasReference").toBool(), false);
        QVERIFY(!bar->isVisible());
        QVERIFY(scene.textItemsContaining(QString::fromUtf8("均 ")).isEmpty());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
        return;
    }
    QTRY_VERIFY(!scene.textItemsContaining(caption).isEmpty());
    QVERIFY(bar->isVisible());
    // The bar spans 130 % of the 20:00 and fills with the time.
    const double first = bar->property("ratio").toDouble();
    const double expected = data->property("elapsedMs").toDouble() / (1.3 * 1200000);
    QVERIFY2(qAbs(first - expected) < 0.01, qPrintable(QStringLiteral("%1 vs %2").arg(first).arg(expected)));
    QVERIFY(qAbs(first - (1 / 1.3)) > 0.1);
    QVERIFY(qAbs(bar->property("markRatio").toDouble() - (1 / 1.3)) < 1e-9);
    QTRY_VERIFY_WITH_TIMEOUT(bar->property("ratio").toDouble() > first, 3000);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// The state mark ends its row, where the float's body clips: the pulse around
// the 已匹配 mark was cut off there (owner's screenshot, 2026-10-22). Each
// mark's box holds its pulse at the widest; the bell inside the 已匹配 ring
// shakes as each pulse sets off, and the hourglass beside the wait time runs
// its sand, turns over and runs again (owner, 2026-10-22).
void OverlayRunRowsTests::stateMarksStayInsideTheFloat()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    // Classic: its accent is blue, so red can only come from the mark itself.
    QVERIFY2(scene.create(QStringLiteral("classic"), true, false, false), qPrintable(scene.errors));
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::Matched);
    QTRY_COMPARE(scene.app->currentRunState(), QStringLiteral("MENTOR_MATCHED"));
    QVERIFY(scene.showFloating());
    // The full form's items (the mini bar's row holds a mark too, never
    // shown), found once shown: showing the float builds its modules anew.
    QTRY_VERIFY(scene.item(QStringLiteral("floatingMatchedBell"), true));
    QPointer<QQuickItem> bell = scene.item(QStringLiteral("floatingMatchedBell"), true);
    QTRY_VERIFY(scene.item(QStringLiteral("floatingWaitHourglass"), true));
    QPointer<QQuickItem> hourglass = scene.item(QStringLiteral("floatingWaitHourglass"), true);
    QTRY_VERIFY(hourglass->property("running").toBool());

    auto *scroll = scene.item(QStringLiteral("floatingStatisticsScroll"), true);
    QVERIFY(scroll);
    QPointer<QQuickItem> mark = bell->parentItem()->parentItem();
    const auto holdsThePulse = [&](double markSize) {
        if (!mark) return false;
        const double reach = markSize * 1.9 / 2;
        const QPointF centre = mark->mapToItem(scroll, QPointF(mark->width() / 2, mark->height() / 2));
        return mark->width() >= 2 * reach && centre.x() + reach <= scroll->width() + 0.5;
    };
    QTRY_VERIFY(holdsThePulse(18));

    // Over more than one beat (1.8 s) the bell shakes, and only while the
    // ring is setting off (it is at 1.58 x when the shake ends, 1.9 x at most).
    QQuickItem *pulse = mark->findChild<QQuickItem *>(QStringLiteral("statusPulse"));
    QVERIFY(pulse);
    // Red in every style: the bell, its ring and the pulse (owner, 2026-10-22).
    auto *theme = scene.engine.singletonInstance<QObject *>(qmlTypeId("MentorRecorder", 1, 0, "Theme"));
    QVERIFY(theme);
    const QColor red = theme->property("red").value<QColor>();
    QCOMPARE(bell->property("color").value<QColor>(), red);
    QCOMPARE(mark->property("callColor").value<QColor>(), red);
    bool shook = false;
    double latestShake = 0;
    QElapsedTimer watch;
    watch.start();
    while (watch.elapsed() < 2200) {
        QTest::qWait(5);
        const double swing = qAbs(bell->rotation());
        if (swing > 1) shook = true;
        if (swing > 0.5) latestShake = qMax(latestShake, pulse->scale());
    }
    QVERIFY(shook);
    QVERIFY2(latestShake < 1.65, qPrintable(QString::number(latestShake)));

    // One pour (3 s) and the rest before the turn, then the next pour.
    QTRY_VERIFY_WITH_TIMEOUT(hourglass->property("turn").toDouble() > 0, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(hourglass->property("turn").toDouble() == 0
                             && hourglass->property("sand").toDouble() < 1, 2000);

    // Hidden, both stop: the bell hangs straight, the glass stands upright.
    scene.overlay()->hide();
    QTRY_VERIFY(!scene.floating()->isVisible());
    QVERIFY(bell && hourglass);
    QTRY_VERIFY(!hourglass->property("running").toBool());
    QCOMPARE(hourglass->property("turn").toDouble(), 0.0);
    QTRY_COMPARE(bell->rotation(), 0.0);

    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.item(QStringLiteral("floatingMatchedBell"), true));
    bell = scene.item(QStringLiteral("floatingMatchedBell"), true);
    mark = bell->parentItem()->parentItem();
    // Entering the duty keeps the modules: inRun must not flicker between 已匹配 and
    // 进本 (it did when derived from the four state booleans, re-evaluated one after
    // another), or the module repeater rebuilds and this mark dies with its row.
    QSignalSpy inRunSpy(scene.overlayData(), SIGNAL(inRunChanged()));
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::Entered);
    QTRY_COMPARE(scene.app->currentRunState(), QStringLiteral("ENTERED_DUTY"));
    QTRY_VERIFY(holdsThePulse(8));
    QCOMPARE(inRunSpy.count(), 0);
    QVERIFY2(mark, "the 当前副本 row was rebuilt on entering the duty");
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// The float's 当前副本 and the mini bar's run line show the duty category as the
// game's category icon, as the result popup does, not as the one-character badge
// (迷 / 讨 / …) (owner, 2026-10-27).
void OverlayRunRowsTests::runRowsShowTheCategoryIcon()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::Entered);
    QVERIFY2(scene.create(QStringLiteral("classic"), true, false, false), qPrintable(scene.errors));
    QTRY_VERIFY(!scene.app->currentRun().value(QStringLiteral("run")).toMap().isEmpty());
    QVERIFY(scene.showFloating());
    // Empty when the row shows the icon and no badge; otherwise what is wrong.
    const auto categoryOf = [&](const QString &rowName) {
        QQuickItem *row = scene.item(rowName, true);
        if (!row)
            return QStringLiteral("%1 is not shown").arg(rowName);
        auto *icon = row->findChild<QQuickItem *>(QStringLiteral("reminderCategoryIcon"));
        if (!icon || !icon->isVisible())
            return QStringLiteral("%1 shows no category icon").arg(rowName);
        const auto rowItems = row->findChildren<QQuickItem *>();
        for (auto *item : rowItems) {
            if (item->isVisible() && item->property("text").toString() == QString::fromUtf8("迷"))
                return QStringLiteral("%1 still shows the badge").arg(rowName);
        }
        return QString();
    };
    QTRY_COMPARE(categoryOf(QStringLiteral("floatingCurrentDuty")), QString());
    scene.overlay()->setForm(QStringLiteral("mini"));
    QTRY_COMPARE(categoryOf(QStringLiteral("floatingMiniRun")), QString());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// Duty names and categories may come from an imported file, and a toast may
// carry a duty name: the float's legend and tips and the toast show such text
// as written, never as markup that could fetch an image (audit 2026-10-20,
// L3-4 / L2-3).
void OverlayRunRowsTests::importedTextIsShownAsWritten()
{
    const QString markup = QStringLiteral("<b>x</b>");
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVariantMap run = completedRun();
    run.insert(QStringLiteral("duty_category"), markup);
    // A duty the catalogue knows: runs without any duty identity now fall into the one
    // unnamed 未知副本 row and would not show their own text.
    run.insert(QStringLiteral("content_id"), 17);
    scene.backend.resetRuns({QJsonObject::fromVariantMap(run)});
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.overlay()->setLabels(true);
    QVERIFY(scene.showFloating());
    // 文字标签 puts the category's name in the legend.
    QTRY_VERIFY(!scene.textItemsContaining(markup).isEmpty());
    const auto markupItems = scene.textItemsContaining(markup);
    for (auto *text : markupItems)
        QCOMPARE(text->property("textFormat").toInt(), int(Qt::PlainText));
    // The legend and stacked bar show the category in their tips.
    const auto tips = scene.tipsContaining(markup);
    QVERIFY(tips.size() >= 2);
    for (QObject *tip : tips) {
        auto *label = tip->property("contentItem").value<QQuickItem *>();
        QVERIFY(label);
        QCOMPARE(label->property("textFormat").toInt(), int(Qt::PlainText));
    }

    QQmlComponent component(&scene.engine);
    component.setData(R"(import QtQuick
import MentorRecorder
Item {
    width: 600; height: 200
    Toast { objectName: "toast"; message: "<b>x</b>" }
    Text { objectName: "reference"; text: "<b>x</b>"; textFormat: Text.PlainText; font.pixelSize: Theme.fs(13) }
})", QUrl());
    std::unique_ptr<QObject> probe(component.create());
    QVERIFY2(probe, qPrintable(component.errorString()));
    auto *toast = probe->findChild<QQuickItem *>(QStringLiteral("toast"));
    auto *reference = probe->findChild<QQuickItem *>(QStringLiteral("reference"));
    QVERIFY(toast && reference);
    QQuickItem *message = nullptr;
    const auto toastChildren = toast->childItems();
    for (auto *child : toastChildren)
        if (child->inherits("QQuickText")) message = child;
    QVERIFY(message);
    QCOMPARE(message->property("textFormat").toInt(), int(Qt::PlainText));
    QCOMPARE(message->property("contentWidth").toReal(), reference->property("contentWidth").toReal());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// The "+N" pill counts completions. A new 起始次数 moves the progress too, but
// it is no completion (audit 2026-10-20, L3-5).
void OverlayRunRowsTests::plusPillCountsCompletionsNotBaselineEdits()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    scene.backend.resetRuns({});
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.app->achievementSettingsLoaded());
    QObject *data = scene.overlayData();
    QVERIFY(data);
    const int start = data->property("progress").toInt();
    QTRY_COMPARE(data->property("observedProgress").toInt(), start);

    scene.app->updateAchievementBaseline(scene.app->goalCount(), scene.app->baselineCount() + 300,
                                         QStringLiteral("test"));
    QTRY_COMPARE(data->property("progress").toInt(), start + 300);
    QTest::qWait(60);
    QCOMPARE(data->property("plus").toInt(), 0);

    scene.backend.resetRuns({QJsonObject::fromVariantMap(completedRun())});
    scene.app->refreshDashboard();
    QTRY_COMPARE(data->property("progress").toInt(), start + 301);
    QCOMPARE(data->property("plus").toInt(), 1);
    // The full float shows it beside the first region's figure (review L3-2).
    QQuickItem *pill = nullptr;
    QTRY_VERIFY([&] {
        pill = scene.item(QStringLiteral("floatingProgressPlus"), true);
        return pill != nullptr;
    }());
    QCOMPARE(pill->property("count").toInt(), 1);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// Each region's 累计进度 row is listed once that region has been read, and shows
// its figure then: choosing a region whose settings are still being read in the
// 成就 editor blanks no other row (review L3-2).
void OverlayRunRowsTests::progressRowsShowTheirOwnFiguresWhileAnotherRegionIsRead()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    scene.backend.resetRuns({});
    scene.backend.holdRegion = QStringLiteral("GLOBAL");
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.app->achievementSettingsLoaded());
    QTRY_VERIFY(scene.item(QStringLiteral("floatingAchievementProgress"), true));
    const QString figure = QString::number(scene.app->achievementForRegion(QStringLiteral("CN"))
                                               .value(QStringLiteral("achievement_progress")).toInt());
    QTRY_COMPARE(scene.item(QStringLiteral("floatingAchievementProgress"))->property("text").toString(), figure);
    scene.app->setBaselineRegion(QStringLiteral("GLOBAL"));
    QVERIFY(!scene.app->achievementSettingsLoaded());
    QTest::qWait(60);
    QCOMPARE(scene.item(QStringLiteral("floatingAchievementProgress"))->property("text").toString(), figure);
    // The 数据暂未就绪 line follows the float's own figures, not the 成就 editor's region
    // (audit 2026-11-10 L3-3).
    QVERIFY(!scene.item(QStringLiteral("floatingDataNotReady"), true));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// Another character made current is no completion: the float's "+N" stays 0 while the
// figure jumps to that character's, and the next real completion counts again
// (audit 2026-11-20 L3-8).
void OverlayRunRowsTests::plusPillIgnoresASwitchOfCurrentCharacter()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    scene.backend.resetRuns({QJsonObject::fromVariantMap(completedRun(1))});
    QJsonObject first;
    const QJsonArray profiles = scene.backend.characterProfiles();
    for (const auto &profile : profiles)
        if (profile.toObject().value(QStringLiteral("region")).toString() == QLatin1String("CN")
            && profile.toObject().value(QStringLiteral("is_current")).toBool())
            first = profile.toObject();
    QVERIFY(!first.isEmpty());
    const int second = scene.backend.addCharacterProfile(
        QStringLiteral("CN"), QString::fromUtf8("小号"), first.value(QStringLiteral("goal_count")).toInt(),
        first.value(QStringLiteral("baseline_completed_count")).toInt(), false);
    QJsonArray runs{QJsonObject::fromVariantMap(completedRun(1))};
    for (int sequence = 2; sequence <= 4; ++sequence) {
        QVariantMap run = completedRun(sequence);
        run.insert(QStringLiteral("profile_id"), second);
        runs.append(QJsonObject::fromVariantMap(run));
    }
    scene.backend.resetRuns(runs);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.app->achievementSettingsLoaded());
    QObject *data = scene.overlayData();
    QVERIFY(data);
    const int start = data->property("progress").toInt();
    QTRY_COMPARE(data->property("observedProgress").toInt(), start);

    scene.app->selectCharacterProfile(second);
    QTRY_COMPARE(data->property("progress").toInt(), start + 2);
    QTest::qWait(60);
    QCOMPARE(data->property("plus").toInt(), 0);

    QVariantMap made = completedRun(5);
    made.insert(QStringLiteral("profile_id"), second);
    runs.append(QJsonObject::fromVariantMap(made));
    scene.backend.resetRuns(runs);
    scene.app->refreshDashboard();
    QTRY_COMPARE(data->property("progress").toInt(), start + 3);
    QCOMPARE(data->property("plus").toInt(), 1);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// Runs filed under the current character (here a recognised character bound to it) raise its
// progress without a duty being cleared: no "+N" for them, neither while the request is out
// nor for the read that follows its answer (audit 2026-11-20 L3-8).
void OverlayRunRowsTests::plusPillIgnoresRunsMovedOntoTheCurrentCharacter()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    scene.backend.resetRuns({QJsonObject::fromVariantMap(completedRun(1)), QJsonObject::fromVariantMap(completedRun(2))});
    // Takes both runs and assigns them to no character.
    const int identity = scene.backend.addCharacterIdentity(QStringLiteral("CN"), QStringLiteral("PENDING"), 2);
    QVERIFY(identity > 0);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.app->achievementSettingsLoaded());
    QObject *data = scene.overlayData();
    QVERIFY(data);
    const int start = data->property("progress").toInt();
    QTRY_COMPARE(data->property("observedProgress").toInt(), start);
    const int current = scene.app->achievementForRegion(QStringLiteral("CN")).value(QStringLiteral("profile_id")).toInt();
    QVERIFY(current > 0);

    QSignalSpy settling(scene.app.get(), &mr::AppController::runMovesSettlingChanged);
    scene.app->bindCharacterIdentity(identity, current);
    QVERIFY(scene.app->runMovesSettling());
    QTRY_COMPARE(data->property("progress").toInt(), start + 2);
    QTRY_VERIFY(!scene.app->runMovesSettling());
    QCOMPARE(settling.count(), 2);
    QTest::qWait(60);
    QCOMPARE(data->property("plus").toInt(), 0);

    QJsonArray runs;
    for (int sequence = 1; sequence <= 3; ++sequence) {
        QVariantMap run = completedRun(sequence);
        run.insert(QStringLiteral("profile_id"), current);
        runs.append(QJsonObject::fromVariantMap(run));
    }
    scene.backend.resetRuns(runs);
    scene.app->refreshDashboard();
    QTRY_COMPARE(data->property("progress").toInt(), start + 3);
    QCOMPARE(data->property("plus").toInt(), 1);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// A 改角色 batch the Collector refuses changes nothing and is followed by no read: it owes
// none, so the next real completion still shows its "+1" (re-review 2026-11-20, R3-1).
void OverlayRunRowsTests::plusPillCountsACompletionAfterARefusedMove()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    scene.backend.resetRuns({QJsonObject::fromVariantMap(completedRun(1))});
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.app->achievementSettingsLoaded());
    QObject *data = scene.overlayData();
    QVERIFY(data);
    const int start = data->property("progress").toInt();
    QTRY_COMPARE(data->property("observedProgress").toInt(), start);
    const int current = scene.app->achievementForRegion(QStringLiteral("CN")).value(QStringLiteral("profile_id")).toInt();
    QVERIFY(current > 0);

    // A revision the record no longer has: the Collector refuses the whole batch.
    QVariantMap stale = completedRun(1);
    stale.insert(QStringLiteral("revision"), 999);
    scene.app->setHistoryRunChecked(stale, true);
    QCOMPARE(scene.app->checkedHistoryRunCount(), 1);
    scene.app->assignCheckedHistoryRunsToProfile(current, QStringLiteral("test"));
    QTRY_VERIFY(!scene.app->historyBatchRunning());
    QVERIFY(!scene.app->historyBatchFeedback().isEmpty());
    QVERIFY(!scene.app->runMovesSettling());

    scene.backend.resetRuns({QJsonObject::fromVariantMap(completedRun(1)), QJsonObject::fromVariantMap(completedRun(2))});
    scene.app->refreshDashboard();
    QTRY_COMPARE(data->property("progress").toInt(), start + 1);
    QCOMPARE(data->property("plus").toInt(), 1);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// Records that arrive together are counted together: the pill says "+2", not "+1"
// (audit 2026-11-10 L3-4).
void OverlayRunRowsTests::pendingPillCountsEveryNewRecord()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.app->recovery()->identityVerified());
    QCOMPARE(scene.app->recovery()->count(), 0);
    // The pill is hidden again 3.2 s after the last arrival, so every read tolerates a
    // missing item instead of dereferencing it.
    const auto shown = [&scene](const char *name, const char *property) {
        const QQuickItem *item = scene.item(QString::fromLatin1(name), true);
        return item ? item->property(property) : QVariant();
    };
    // The float's first change of the count only primes it: records already waiting
    // when it starts are not new.
    scene.app->recovery()->offer(unknownResultRun(1), QStringLiteral("result"));
    QTRY_COMPARE(scene.app->recovery()->count(), 1);
    QTRY_COMPARE(shown("floatingPendingCount", "text").toString(), QStringLiteral("1"));
    QVERIFY(!scene.item(QStringLiteral("floatingPendingPlus"), true));
    scene.app->recovery()->offer(unknownResultRun(2), QStringLiteral("result"));
    scene.app->recovery()->offer(unknownResultRun(3), QStringLiteral("result"));
    QTRY_COMPARE(scene.app->recovery()->count(), 3);
    QTRY_COMPARE(shown("floatingPendingCount", "text").toString(), QStringLiteral("3"));
    QTRY_COMPARE(shown("floatingPendingPlus", "count").toInt(), 2);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// With nothing to show, the float says when what is selected will appear
// (audit 2026-11-10 L3-5).
void OverlayRunRowsTests::emptyStateSaysWhenTheHiddenModulesAppear()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.app->recovery()->identityVerified());
    QCOMPARE(scene.app->recovery()->count(), 0);
    const struct { QStringList modules; const char *text = nullptr; } cases[] = {
        {.modules = {QStringLiteral("pending_work")}, .text = "有待处理记录时显示。"},
        {.modules = {QStringLiteral("current_duty")}, .text = "所选内容进本后显示。"},
        {.modules = {QStringLiteral("current_duty"), QStringLiteral("pending_work")},
         .text = "所选内容进本后或有待处理记录时显示。"},
    };
    for (const auto &entry : cases) {
        scene.overlay()->setModules(entry.modules);
        QTRY_VERIFY(scene.item(QStringLiteral("floatingEmptyState"), true));
        QTRY_COMPARE(scene.item(QStringLiteral("floatingEmptyState"), true)->property("text").toString(),
                     QString::fromUtf8(entry.text));
    }
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// A category with few clears keeps a visible segment beside a dominant one, and the
// bar still ends at its edge (audit 2026-11-20 L3-9).
void OverlayRunRowsTests::categoryBarKeepsSmallCategories()
{
    const auto contentIdOf = [](const QString &category) {
        const QVariantList duties = mr::DutyCatalog::shared()->allDuties();
        for (const auto &entry : duties) {
            const QVariantMap duty = entry.toMap();
            if (duty.value(QStringLiteral("duty_category")).toString() == category)
                return duty.value(QStringLiteral("content_id"));
        }
        return QVariant();
    };
    const struct { const char *category; int count; } categories[] = {
        {.category = "四人迷宫", .count = 500}, {.category = "讨伐歼灭战", .count = 3}, {.category = "大型任务", .count = 2}};
    QJsonArray runs;
    int sequence = 1;
    for (const auto &entry : categories) {
        const QString category = QString::fromUtf8(entry.category);
        const QVariant contentId = contentIdOf(category);
        QVERIFY(contentId.isValid());
        for (int i = 0; i < entry.count; ++i) {
            QVariantMap run = completedRun(sequence++);
            run.insert(QStringLiteral("duty_category"), category);
            run.insert(QStringLiteral("content_id"), contentId);
            runs.append(QJsonObject::fromVariantMap(run));
        }
    }
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    scene.backend.resetRuns(runs);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.overlay()->setModules({QStringLiteral("dungeons")});
    scene.overlay()->setGeometry(QRect(80, 80, 300, 560));
    QVERIFY(scene.showFloating());
    const auto segments = [&] {
        QList<QQuickItem *> result;
        const auto collect = [&](auto &&self, QQuickItem *parent) -> void {
            if (parent->objectName() == QLatin1String("floatingCategorySegment") && parent->isVisible())
                result.append(parent);
            const auto children = parent->childItems();
            for (auto *child : children) self(self, child);
        };
        collect(collect, scene.floating()->contentItem());
        return result;
    };
    QTRY_COMPARE(segments().size(), 3);
    QTRY_VERIFY(std::ranges::all_of(segments(), [](QQuickItem *segment) { return segment->width() >= 3; }));
    QList<QQuickItem *> shown = segments();
    std::ranges::sort(shown, [](QQuickItem *left, QQuickItem *right) { return left->x() < right->x(); });
    for (QQuickItem *segment : std::as_const(shown))
        QVERIFY2(segment->width() >= 3, qPrintable(QString::number(segment->width())));
    QQuickItem *last = shown.last();
    QVERIFY(qAbs(last->x() + last->width() - last->parentItem()->width()) <= 0.5);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

MR_DESKTOP_TEST_SUITE(OverlayRunRows)
{
    // The threaded loop owns a competing GUI animation driver. Capture-only
    // basic rendering permits our manual clock; normal validation is unchanged.
    if (qEnvironmentVariableIsSet("MR_OVERLAY_CAPTURE_FRAMES"))
        qputenv("QSG_RENDER_LOOP", "basic");
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    OverlayRunRowsTests tests;
    const int result = QTest::qExec(&tests, argc, argv);
    return result;
}

#include "OverlayRunRowsTests.moc"
