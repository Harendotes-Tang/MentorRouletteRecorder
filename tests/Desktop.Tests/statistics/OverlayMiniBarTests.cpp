// Statistics float mini bar: shared position, docking, tips, pending row, still animations and the run row.
// The rest of the float's tests live in StatisticsOverlayTests.cpp, OverlayPreferencesTests.cpp,
// OverlayRunRowsTests.cpp and OverlayAttemptPeriodsTests.cpp.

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
class OverlayMiniBarTests : public QObject
{
    Q_OBJECT
private:
    static void moveMiniBarNearScreenEdge(Scene &scene)
    {
        // Near the bottom edge the bar's own size decides what fits, not the full form's.
        const QRect available = scene.floating()->screen()->availableGeometry();
        const int lowY = available.bottom() - scene.floating()->height() - 10;
        scene.floating()->setPosition(160, lowY);
        QTRY_COMPARE(scene.overlay()->geometry().y(), lowY);
        QCOMPARE(scene.overlay()->geometry().size(), QSize(340, 520));
        QVERIFY(scene.click(QStringLiteral("floatingExpandButton")));
        QTRY_COMPARE(scene.overlay()->form(), QStringLiteral("full"));
        QTRY_COMPARE(scene.floating()->size(), QSize(340, 520));
        QTRY_VERIFY(scene.floating()->y() + scene.floating()->height() <= available.bottom() + 1);
        QVERIFY(scene.click(QStringLiteral("floatingMiniButton")));
        QTRY_COMPARE(scene.overlay()->form(), QStringLiteral("mini"));
        scene.floating()->setPosition(160, 140);
        QTRY_COMPARE(scene.overlay()->geometry().topLeft(), QPoint(160, 140));
    }

    static QObject *visibleTip(Scene &scene, const QString &name)
    {
        const auto candidates = scene.root->findChildren<QObject *>(name);
        for (auto *candidate : candidates) {
            auto *owner = candidate->property("parent").value<QQuickItem *>();
            if (owner && owner->isVisible()) return candidate;
        }
        return nullptr;
    }

    static QPointF centreOf(QQuickItem *item)
    {
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
    }

    static void verifyFullOverlayTips(Scene &scene, QObject *&headerLockTip)
    {
        // The full form's title bar has the same shape: the drag tip of the bar
        // underneath stays closed while a button's tip is up.
        auto *headerTip = visibleTip(scene, QStringLiteral("floatingHeaderTip"));
        QVERIFY(headerTip);
        auto *headerLock = scene.item(QStringLiteral("floatingLockButton"), true);
        QVERIFY(headerLock);
        headerLockTip = visibleTip(scene, QStringLiteral("floatingLockButtonTip"));
        QVERIFY(headerLockTip);
        QTest::mouseMove(scene.floating(), centreOf(headerLock).toPoint());
        QTRY_VERIFY(headerLockTip->property("opened").toBool());
        QVERIFY(!headerTip->property("visible").toBool());
        QTest::mouseMove(scene.floating(), QPoint(40, 15));
        QTRY_VERIFY(headerTip->property("opened").toBool());
        QTRY_VERIFY(!headerLockTip->property("visible").toBool());
        QTest::mouseMove(scene.floating(), QPoint(150, 300));
        QTRY_VERIFY(!headerTip->property("visible").toBool());
    }

    static void verifyMiniTipAtScreenTop(Scene &scene, QObject *lockTip, QQuickWindow *tipWindow, QPointF lockCentre)
    {
        // Docked at the top of the screen there is no room above the bar: the tip
        // moves below it instead of lying on it, and stays on the screen.
        QTest::mouseMove(scene.floating(), QPoint(150, 300));
        QTRY_VERIFY(!lockTip->property("visible").toBool());
        const QRect screen = scene.floating()->screen()->availableGeometry();
        scene.floating()->setPosition(screen.x() + 100, screen.y());
        QTRY_COMPARE(scene.floating()->y(), screen.y());
        QTest::mouseMove(scene.floating(), lockCentre.toPoint());
        QTRY_VERIFY(lockTip->property("opened").toBool());
        {
            const QRect topBar = scene.floating()->geometry();
            const QRect topTip = tipWindow->geometry();
            QVERIFY2(!topTip.intersects(topBar), qPrintable(QStringLiteral("tip %1,%2 %3x%4 overlaps bar %5,%6 %7x%8 at the screen top")
                .arg(topTip.x()).arg(topTip.y()).arg(topTip.width()).arg(topTip.height())
                .arg(topBar.x()).arg(topBar.y()).arg(topBar.width()).arg(topBar.height())));
            QVERIFY2(topTip.top() >= screen.top(), qPrintable(QStringLiteral("tip top %1 above screen top %2").arg(topTip.top()).arg(screen.top())));
            QVERIFY(tipWindow->grabWindow().save(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence() + QStringLiteral("/mini-lock-tip-screen-top.png")));
        }
        QTest::mouseMove(scene.floating(), QPoint(150, 300));
        QTRY_VERIFY(!lockTip->property("visible").toBool());
        scene.floating()->setPosition(200, 300);
        QTRY_COMPARE(scene.floating()->y(), 300);
    }

private Q_SLOTS:
    void initTestCase();
    void miniBarSharesThePositionAndKeepsTheSize();
    void miniBarStaysWhereItWasDocked();
    void miniBarTipsOpenOutsideTheBar();
    void pendingRowOpensTheFirstRecord();
    void hiddenFloatKeepsItsEndlessAnimationsStill();
    void miniBarDrawsNothingBelowTheRunRow();
};
} // namespace

void OverlayMiniBarTests::initTestCase()
{
    initOverlayEvidenceSuite();
}

void OverlayMiniBarTests::miniBarSharesThePositionAndKeepsTheSize()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.overlay()->setGeometry(QRect(140, 120, 340, 520));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.floating()->property("positionReady").toBool());
    QCOMPARE(scene.floating()->size(), QSize(340, 520));
    QVERIFY(scene.click(QStringLiteral("floatingMiniButton")));
    QTRY_COMPARE(scene.overlay()->form(), QStringLiteral("mini"));
    QTRY_COMPARE(scene.floating()->width(), 340);
    QTRY_VERIFY(scene.floating()->height() < 80);
    QVERIFY(scene.item(QStringLiteral("floatingMiniProgress"), true));
    QVERIFY(!scene.item(QStringLiteral("floatingMiniRun"), true));
    QVERIFY(!scene.item(QStringLiteral("floatingHeader"), true));
    // The full size is kept while the bar is up; moving the bar moves both.
    QCOMPARE(scene.overlay()->geometry().size(), QSize(340, 520));
    scene.floating()->setPosition(160, 140);
    QTRY_COMPARE(scene.overlay()->geometry().topLeft(), QPoint(160, 140));
    QCOMPARE(scene.overlay()->geometry().size(), QSize(340, 520));
    moveMiniBarNearScreenEdge(scene);
    QVERIFY(!QTest::currentTestFailed());
    // A run adds the second line.
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::Entered);
    QTRY_VERIFY(!scene.app->currentRun().value(QStringLiteral("run")).toMap().isEmpty());
    QTRY_VERIFY(scene.item(QStringLiteral("floatingMiniRun"), true));
    QTRY_VERIFY(scene.floating()->height() > 60);
    QVERIFY(scene.click(QStringLiteral("floatingExpandButton")));
    QTRY_COMPARE(scene.overlay()->form(), QStringLiteral("full"));
    QTRY_COMPARE(scene.floating()->size(), QSize(340, 520));
    QVERIFY(scene.item(QStringLiteral("floatingModule_current_duty"), true));
    QVERIFY(scene.item(QStringLiteral("floatingModule_elapsed"), true));
    // 文字标签 puts the captions on screen.
    QVERIFY(!scene.texts().contains(QString::fromUtf8("累计进度")));
    scene.overlay()->setLabels(true);
    QTRY_VERIFY(scene.texts().contains(QString::fromUtf8("累计进度")));
    QVERIFY(scene.texts().contains(QString::fromUtf8("当前副本")));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// The bar docked at the bottom edge comes back there when the float is closed and
// opened again or the program restarts, and a run's second line grows it upwards,
// not off the screen (audit 2026-10-20, L3-1; ui-design §4.9.1 两者共用位置).
void OverlayMiniBarTests::miniBarStaysWhereItWasDocked()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.overlay()->setGeometry(QRect(140, 120, 340, 520));
    scene.overlay()->setForm(QStringLiteral("mini"));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.floating()->property("positionReady").toBool());
    QTRY_COMPARE(scene.floating()->width(), 340);
    const int barHeight = scene.floating()->height();
    QVERIFY(barHeight < 60);
    const QRect available = scene.floating()->screen()->availableGeometry();
    const int screenBottom = available.y() + available.height();
    const int dockedY = screenBottom - barHeight;
    scene.floating()->setPosition(160, dockedY);
    QTRY_COMPARE(scene.overlay()->geometry().topLeft(), QPoint(160, dockedY));

    scene.overlay()->hide();
    QTRY_VERIFY(!scene.floating()->isVisible());
    {
        // The next start reads the same place.
        mr::StatisticsOverlayController restarted(&scene.settings);
        restarted.show();
        QCOMPARE(restarted.geometry().topLeft(), QPoint(160, dockedY));
    }
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.floating()->property("positionReady").toBool());
    QCOMPARE(scene.overlay()->geometry().topLeft(), QPoint(160, dockedY));
    QTRY_COMPARE(scene.floating()->position(), QPoint(160, dockedY));
    QCOMPARE(scene.overlay()->geometry().size(), QSize(340, 520));

    // A run adds the second line: the bar grows upwards and stays on the screen.
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::Entered);
    QTRY_VERIFY(scene.item(QStringLiteral("floatingMiniRun"), true));
    QTRY_VERIFY(scene.floating()->height() > 60);
    QTRY_COMPARE(scene.floating()->y() + scene.floating()->height(), screenBottom);
    QTRY_COMPARE(scene.overlay()->geometry().topLeft(), scene.floating()->position());
    QCOMPARE(scene.overlay()->geometry().size(), QSize(340, 520));
    const int grownY = scene.floating()->y();
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QTRY_VERIFY(!scene.item(QStringLiteral("floatingMiniRun"), true));
    QTRY_COMPARE(scene.floating()->height(), barHeight);
    QCOMPARE(scene.floating()->y(), grownY);
    scene.overlay()->setForm(QStringLiteral("full"));
    QTRY_COMPARE(scene.floating()->size(), QSize(340, 520));
    QVERIFY(available.contains(scene.floating()->geometry()));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// The mini bar's window is only as tall as the bar, so a tooltip that stays inside it
// has nowhere to go but over the bar itself - and its buttons (owner report, 2026-10-20).
// Each tip therefore opens in a window of its own, clear of the bar, and hovering a button
// shows that button's tip alone: the progress tip of the row underneath stays closed.
void OverlayMiniBarTests::miniBarTipsOpenOutsideTheBar()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.overlay()->setGeometry(QRect(200, 300, 340, 520));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.floating()->property("positionReady").toBool());
    // The title bar and the mini bar each have a lock button, so each has a tip of
    // that name; the one that counts belongs to the form on screen.
    QObject *headerLockTip = nullptr;
    verifyFullOverlayTips(scene, headerLockTip);
    QVERIFY(!QTest::currentTestFailed());
    scene.overlay()->setForm(QStringLiteral("mini"));
    QTRY_COMPARE(scene.floating()->width(), 340);
    QTRY_VERIFY(scene.floating()->property("positionReady").toBool());

    auto *lock = scene.item(QStringLiteral("floatingLockButton"), true);
    QVERIFY(lock);
    // The bar re-lays out after the window narrows; wait for the button to settle inside it.
    QTRY_VERIFY(centreOf(lock).x() < scene.floating()->width());
    auto *lockTip = visibleTip(scene, QStringLiteral("floatingLockButtonTip"));
    auto *progressTip = visibleTip(scene, QStringLiteral("floatingMiniProgressTip"));
    QVERIFY(lockTip);
    QVERIFY(lockTip != headerLockTip);
    QVERIFY(progressTip);
    // The tip uses the interface's word for the count before recording began (review L1-10).
    QVERIFY2(progressTip->property("text").toString().contains(QString::fromUtf8("含起始次数")),
             qPrintable(progressTip->property("text").toString()));
    QVERIFY(!lockTip->property("visible").toBool());
    QVERIFY(!progressTip->property("visible").toBool());

    const QPointF lockCentre = centreOf(lock);
    QTest::mouseMove(scene.floating(), lockCentre.toPoint());
    QTRY_VERIFY(lockTip->property("opened").toBool());
    QVERIFY(!progressTip->property("visible").toBool());

    // The tip lives in its own window and does not cover the bar.
    auto *tipItem = lockTip->property("contentItem").value<QQuickItem *>();
    QVERIFY(tipItem);
    QQuickWindow *tipWindow = tipItem->window();
    QVERIFY(tipWindow);
    QVERIFY2(tipWindow != scene.floating(), "the tip is drawn inside the bar's own window");
    const QRect bar = scene.floating()->geometry();
    const QRect tip = tipWindow->geometry();
    QVERIFY2(!tip.intersects(bar), qPrintable(QStringLiteral("tip %1,%2 %3x%4 overlaps bar %5,%6 %7x%8")
        .arg(tip.x()).arg(tip.y()).arg(tip.width()).arg(tip.height())
        .arg(bar.x()).arg(bar.y()).arg(bar.width()).arg(bar.height())));
    QVERIFY(tipWindow->grabWindow().save(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence() + QStringLiteral("/mini-lock-tip.png")));
    QVERIFY(scene.grab(QStringLiteral("mini-lock-hovered")));

    // Leaving the button for the figures swaps the tips over.
    auto *count = scene.item(QStringLiteral("floatingMiniCount"), true);
    QVERIFY(count);
    QTest::mouseMove(scene.floating(), centreOf(count).toPoint());
    QTRY_VERIFY(progressTip->property("opened").toBool());
    QTRY_VERIFY(!lockTip->property("visible").toBool());
    auto *progressItem = progressTip->property("contentItem").value<QQuickItem *>();
    QVERIFY(progressItem && progressItem->window() && progressItem->window() != scene.floating());
    QVERIFY(!progressItem->window()->geometry().intersects(scene.floating()->geometry()));

    verifyMiniTipAtScreenTop(scene, lockTip, tipWindow, lockCentre);
    QVERIFY(!QTest::currentTestFailed());
    // The button still takes the click while its tip is up.
    QTest::mouseMove(scene.floating(), lockCentre.toPoint());
    QTRY_VERIFY(lockTip->property("opened").toBool());
    QVERIFY(scene.click(QStringLiteral("floatingLockButton")));
    QTRY_VERIFY(scene.overlay()->locked());
    QTRY_VERIFY(!lockTip->property("visible").toBool());
    scene.overlay()->unlock();
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayMiniBarTests::pendingRowOpensTheFirstRecord()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    QVERIFY(!scene.item(QStringLiteral("floatingModule_pending_work"), true));
    QTRY_VERIFY(scene.app->recovery()->identityVerified());
    const auto run = unknownResultRun();
    scene.app->recovery()->offer(run, QStringLiteral("result"));
    QTRY_COMPARE(scene.app->recovery()->count(), 1);
    QTRY_VERIFY(scene.item(QStringLiteral("floatingPendingButton"), true));
    auto *count = scene.item(QStringLiteral("floatingPendingCount"), true);
    QVERIFY(count);
    QCOMPARE(count->property("text").toString(), QStringLiteral("1"));
    QSignalSpy opened(scene.app->recovery(), &mr::RecoveryController::openRequested);
    QVERIFY(scene.click(QStringLiteral("floatingPendingButton")));
    QTRY_COMPARE(opened.count(), 1);
    QCOMPARE(opened.first().first().toMap().value(QStringLiteral("run_id")).toString(), run.value(QStringLiteral("run_id")).toString());
    // A cleared run that only waits for a note joins the count, so the tip, the
    // badge's tip and the label speak of records to deal with, not of unknown
    // results (audit 2026-10-20, L3-2 / P-8).
    const QVariantMap noteOnly = completedRun(2);
    scene.app->recovery()->offer(noteOnly, QStringLiteral("reflection"));
    const auto waiting = [&] {
        return std::ranges::any_of(scene.app->recovery()->items(), [&](const QVariant &item) {
            return item.toMap().value(QStringLiteral("runId")) == noteOnly.value(QStringLiteral("run_id"));
        });
    };
    QTRY_VERIFY(waiting() && !scene.app->recovery()->busy());
    const QString shown = QString::number(scene.app->recovery()->count());
    QVERIFY(scene.app->recovery()->count() >= 2);
    QTRY_COMPARE(count->property("text").toString(), shown);
    QObject *pendingTip = nullptr;
    for (QObject *child : scene.item(QStringLiteral("floatingPendingButton"), true)->children())
        if (child->inherits("QQuickToolTip")) pendingTip = child;
    QVERIFY(pendingTip);
    for (const QString &tip : {pendingTip->property("text").toString(),
                               scene.overlayData()->property("pendingTip").toString()}) {
        QVERIFY2(tip.contains(shown), qPrintable(tip));
        QVERIFY2(!tip.contains(QString::fromUtf8("结果未知")), qPrintable(tip));
    }
    scene.overlay()->setLabels(true);
    QTRY_VERIFY(!scene.textItemsContaining(shown + QString::fromUtf8(" 条")).isEmpty());
    const auto labels = scene.textItemsContaining(shown + QString::fromUtf8(" 条"));
    for (auto *label : labels) {
        const QString text = label->property("text").toString();
        QVERIFY2(!text.contains(QString::fromUtf8("待确认")) && !text.contains(QString::fromUtf8("结果未知")), qPrintable(text));
    }
    scene.overlay()->setLabels(false);
    // The mini bar shows the same count as a badge on the crest.
    scene.overlay()->setForm(QStringLiteral("mini"));
    QTRY_VERIFY(scene.item(QStringLiteral("floatingMiniPendingBadge"), true));
    auto *badge = scene.item(QStringLiteral("floatingMiniPendingBadge"), true);
    QTRY_VERIFY(badge->isEnabled());
    scene.floating()->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(scene.floating()));
    scene.item(QStringLiteral("floatingExpandButton"), true)->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(scene.floating(), Qt::Key_Tab, Qt::ShiftModifier);
    QTRY_VERIFY(badge->hasActiveFocus());
    QTest::keyClick(scene.floating(), Qt::Key_Space);
    QTRY_COMPARE(opened.count(), 2);
    scene.overlay()->setLocked(true);
    QTRY_VERIFY(!badge->isEnabled());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// A hidden float draws nothing: its endless animations - the 已匹配 / 进行中
// pulse and the wait stripes - stand still until it is shown, above all for
// players who never open it (audit 2026-10-20, L3-3).
void OverlayMiniBarTests::hiddenFloatKeepsItsEndlessAnimationsStill()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(QStringLiteral("harendotes"), true, false, false), qPrintable(scene.errors));
    QVERIFY(!scene.floating()->isVisible());
    const struct { mr::MockBackend::LiveMode mode; const char *state; } runs[] = {
        {.mode=mr::MockBackend::LiveMode::Matched, .state="MENTOR_MATCHED"},
        {.mode=mr::MockBackend::LiveMode::Entered, .state="ENTERED_DUTY"}};
    for (const auto &run : runs) {
        scene.backend.setLiveMode(run.mode);
        QTRY_COMPARE(scene.app->currentRunState(), QString::fromLatin1(run.state));
        QTRY_VERIFY(scene.item(QStringLiteral("floatingCurrentDuty")));
        QVERIFY(!scene.endlessAnimations().isEmpty());
        QTest::qWait(60);
        QVERIFY2(scene.runningEndlessAnimations() == 0, run.state);
        QVERIFY(scene.showFloating());
        QTRY_VERIFY2(scene.runningEndlessAnimations() > 0, run.state);
        scene.overlay()->hide();
        QTRY_VERIFY(!scene.floating()->isVisible());
        QTRY_VERIFY2(scene.runningEndlessAnimations() == 0, run.state);
    }
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

// The mini bar draws nothing under its second line and pads it like the first:
// the prototype's pace line along the bottom edge is not drawn (owner,
// 2026-10-28); the time against the average stays in the full float's 副本用时
// module. The window is exactly the bar and its 1 px frame, idle and in a duty.
void OverlayMiniBarTests::miniBarDrawsNothingBelowTheRunRow()
{
    QVariantMap history = completedRun();
    history.insert(QStringLiteral("content_id"), 17);
    history.insert(QStringLiteral("duration_ms"), 1200000);
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    scene.backend.resetRuns({QJsonObject::fromVariantMap(history)});
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    scene.overlay()->setForm(QStringLiteral("mini"));
    QTRY_COMPARE(scene.overlay()->form(), QStringLiteral("mini"));
    QQuickItem *bar = scene.item(QStringLiteral("floatingMiniContent"), true);
    QVERIFY(bar);
    QTRY_VERIFY(!scene.floating()->property("transitioning").toBool());
    QTRY_COMPARE(scene.floating()->height(), qRound(bar->height()) + 2);
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::Entered);
    QTRY_COMPARE(scene.app->currentRunState(), QStringLiteral("ENTERED_DUTY"));
    // The run has an average to measure against: the full float would show its pace bar.
    QTRY_VERIFY(scene.overlayData()->property("hasReference").toBool());
    QTRY_VERIFY(scene.item(QStringLiteral("floatingMiniRun"), true));
    QTRY_VERIFY(bar->height() > 60); // the second line has been laid out
    QTRY_COMPARE(scene.floating()->height(), qRound(bar->height()) + 2);
    QQuickItem *progress = scene.item(QStringLiteral("floatingMiniProgress"), true);
    QQuickItem *run = scene.item(QStringLiteral("floatingMiniRun"), true);
    QVERIFY(progress && run);
    const qreal runBottom = run->mapToItem(bar, QPointF(0, run->height())).y();
    QStringList below;
    const auto barItems = bar->findChildren<QQuickItem *>();
    for (auto *item : barItems) {
        if (!item->isVisible() || item->width() <= 0 || item->height() <= 0) continue;
        const qreal top = item->mapToItem(bar, QPointF(0, 0)).y();
        if (top >= runBottom - 0.5)
            below << QStringLiteral("%1 \"%2\" at y %3").arg(QString::fromLatin1(item->metaObject()->className()), item->objectName()).arg(top);
    }
    QVERIFY2(below.isEmpty(), qPrintable(QStringLiteral("drawn below the run row: ") + below.join(QStringLiteral("; "))));
    const qreal topPadding = progress->mapToItem(bar, QPointF(0, 0)).y();
    QCOMPARE(bar->height() - runBottom, topPadding);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

MR_DESKTOP_TEST_SUITE(OverlayMiniBar)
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
    OverlayMiniBarTests tests;
    const int result = QTest::qExec(&tests, argc, argv);
    return result;
}

#include "OverlayMiniBarTests.moc"
