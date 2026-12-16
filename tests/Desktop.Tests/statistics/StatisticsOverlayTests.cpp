#include "DesktopTestRunner.h"
#include "StatisticsSceneFixture.h"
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
// Deterministic image evidence advances the same Qt animation timeline without
// counting screenshot readback time as animation time. Native cadence is measured
// separately, with this driver absent and without frame captures.
class FormEvidenceClock final : public QAnimationDriver
{
public:
    FormEvidenceClock()
    {
        QObject::connect(&m_realTime, &QTimer::timeout, &m_realTime, [this] {
            const qint64 now = m_wall.elapsed();
            m_elapsed += now - m_wallSeen;
            m_wallSeen = now;
            advance();
        });
        install();
        // Keep the unified timer alive across the frozen interval and image
        // readbacks; otherwise its restart can fall back to wall-clock time.
        m_sentinel.setStartValue(0.0);
        m_sentinel.setEndValue(1.0);
        m_sentinel.setDuration(60000);
        m_sentinel.setLoopCount(-1);
        m_sentinel.start();
        followRealTime(true);
    }
    ~FormEvidenceClock() override { m_sentinel.stop(); uninstall(); }
    qint64 elapsed() const override { return m_elapsed; }
    void step(int milliseconds)
    {
        for (int remaining = milliseconds; remaining > 0;) {
            const int delta = std::min(4, remaining);
            m_elapsed += delta;
            advance();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            remaining -= delta;
        }
    }
    void followRealTime(bool follow)
    {
        if (!follow) { m_realTime.stop(); return; }
        m_wall.start();
        m_wallSeen = 0;
        m_realTime.start(8);
    }
protected:
    void start() override { m_elapsed = 0; QAnimationDriver::start(); }
private:
    qint64 m_elapsed = 0;
    QTimer m_realTime;
    QElapsedTimer m_wall;
    qint64 m_wallSeen = 0;
    QVariantAnimation m_sentinel;
};
FormEvidenceClock *formEvidenceClock = nullptr;
}

namespace {
class StatisticsOverlayTests : public QObject
{
    Q_OBJECT
private:
    static void verifyInterruptedFormTransitions(const Scene &scene, QSize fullSize)
    {
        // Checked as the change is made: a 35 ms wait on a loaded machine can outlast the
        // 200 ms transition (review 2026-12-16). The reversal holds either way.
        scene.overlay()->setForm(QStringLiteral("mini"));
        QVERIFY(scene.floating()->property("transitioning").toBool());
        QTest::qWait(35);
        scene.overlay()->setForm(QStringLiteral("full"));
        QTRY_VERIFY(!scene.floating()->property("transitioning").toBool());
        QCOMPARE(scene.floating()->size(), fullSize);
        QCOMPARE(scene.overlay()->geometry().size(), fullSize);

        // At the bottom edge, expansion must move upwards with the same height
        // transition and keep the original full size inside the available screen.
        scene.overlay()->setForm(QStringLiteral("mini"));
        QTRY_VERIFY(!scene.floating()->property("transitioning").toBool());
        const QRect available = scene.floating()->screen()->availableGeometry();
        scene.floating()->setPosition(available.x() + 100,
                                      available.y() + available.height() - scene.floating()->height());
        QTRY_COMPARE(scene.overlay()->geometry().topLeft(), scene.floating()->position());
        scene.overlay()->setForm(QStringLiteral("full"));
        QVERIFY(scene.floating()->property("transitioning").toBool());
        QTRY_VERIFY(!scene.floating()->property("transitioning").toBool());
        QCOMPARE(scene.floating()->size(), fullSize);
        QVERIFY(available.contains(scene.floating()->geometry()));

        scene.overlay()->setForm(QStringLiteral("mini"));
        QVERIFY(scene.floating()->property("transitioning").toBool());
        QTest::qWait(35);
        scene.overlay()->hide();
        QVERIFY(!scene.floating()->property("transitioning").toBool());
        QCOMPARE(scene.overlay()->geometry().size(), fullSize);
        scene.overlay()->show();
        QTRY_VERIFY(scene.floating()->property("positionReady").toBool());
        QVERIFY(scene.floating()->height() < 80);
        QCOMPARE(scene.floating()->width(), 340);
        scene.overlay()->setForm(QStringLiteral("full"));
        QVERIFY(scene.floating()->property("transitioning").toBool());
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QTRY_VERIFY(!scene.floating()->property("transitioning").toBool());
        QCOMPARE(scene.floating()->size(), fullSize);
        QCOMPARE(scene.overlay()->geometry().size(), fullSize);
    }

    static void customizeOverlayModules(const Scene &scene)
    {
        QVERIFY(scene.click(QStringLiteral("floatingCustomizeButton")));
        QTRY_VERIFY(scene.item(QStringLiteral("floatingCustomizePanel"), true));
        QVERIFY(!scene.item(QStringLiteral("floatingStatisticsScroll"), true));
        QVERIFY(scene.click(QStringLiteral("floatingModuleToggle_current_duty")));
        QTRY_VERIFY(!scene.overlay()->modules().contains(QStringLiteral("current_duty")));
        QVERIFY(scene.click(QStringLiteral("floatingModuleToggle_current_duty")));
        QTRY_COMPARE(scene.overlay()->modules().indexOf(QStringLiteral("current_duty")), 2);
        QVERIFY(scene.click(QStringLiteral("floatingMoveUp_current_duty")));
        QTRY_COMPARE(scene.overlay()->modules().indexOf(QStringLiteral("current_duty")), 1);
        scene.overlay()->setModules({});
        QTRY_VERIFY(!scene.item(QStringLiteral("floatingModule_progress")));
        QTest::qWait(50);
        QVERIFY(scene.click(QStringLiteral("floatingModuleToggle_jobs")));
        QTRY_COMPARE(scene.overlay()->modules(), QStringList({"jobs"}));
        QVERIFY(scene.revealCustomizationFooter());
        QVERIFY(scene.click(QStringLiteral("floatingCustomizationDone")));
        QTRY_VERIFY(!scene.item(QStringLiteral("floatingCustomizePanel"), true));
        QVERIFY(scene.item(QStringLiteral("floatingModule_jobs"), true));
    }


private Q_SLOTS:
    void initTestCase();
    void realWindowCanCustomizeAndRecoverEmptyContent();
    void customizePanelTogglesFromTheTitleBar_data();
    void customizePanelTogglesFromTheTitleBar();
    void customizationFooterRemainsReachableWithEightModules();
    void formControlsLeadRightActionGroup_data();
    void formControlsLeadRightActionGroup();
    void formTransitionKeepsStableGeometry() const;
    void nativeInputStylesAndTrayRecovery();
    void trayRestoresWithoutLosingMaximizedState();
    void renderedEvidence_data();
    void renderedEvidence();
};
} // namespace

void StatisticsOverlayTests::initTestCase()
{
    QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence()));
    QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kAttemptEvidence()));
    registerSceneQmlTypes();
}

void StatisticsOverlayTests::realWindowCanCustomizeAndRecoverEmptyContent()
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.floating());
    QVERIFY(!scene.floating()->isVisible());
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.floating()->property("positionReady").toBool());
    QVERIFY(!scene.floating()->transientParent());
    QVERIFY(scene.floating()->flags().testFlag(Qt::WindowStaysOnTopHint));
    QCOMPARE(scene.floating()->width(), 300);
    QVERIFY(scene.item(QStringLiteral("floatingModule_progress"), true));
    // 当前副本 and 副本用时 wait for a run; 待处理 for a record.
    QVERIFY(!scene.item(QStringLiteral("floatingModule_current_duty"), true));
    QVERIFY(!scene.item(QStringLiteral("floatingModule_elapsed"), true));
    QVERIFY(!scene.item(QStringLiteral("floatingModule_pending_work"), true));

    customizeOverlayModules(scene);
    QVERIFY(!QTest::currentTestFailed());
    scene.floating()->setGeometry(120, 90, 460, 560);
    const QRect fitted = mr::StatisticsOverlayController::fitGeometry(
        scene.floating()->geometry(), scene.floating()->screen()->availableGeometry());
    QTRY_COMPARE(scene.overlay()->geometry(), fitted);
    scene.overlay()->setLocked(true);
    QTRY_VERIFY(scene.floating()->flags().testFlag(Qt::WindowTransparentForInput));
    QVERIFY(scene.floating()->flags().testFlag(Qt::WindowDoesNotAcceptFocus));
    QTRY_VERIFY(!scene.item(QStringLiteral("floatingHeader"), true));
    scene.overlay()->unlock();
    QTRY_VERIFY(!scene.floating()->flags().testFlag(Qt::WindowTransparentForInput));
    QTRY_VERIFY(scene.item(QStringLiteral("floatingHeader"), true));
    QVERIFY(scene.floating()->isVisible());
    scene.floating()->close();
    QTRY_VERIFY(!scene.overlay()->visible());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void StatisticsOverlayTests::customizePanelTogglesFromTheTitleBar_data()
{
    QTest::addColumn<bool>("reduceMotion");
    QTest::newRow("reduced-motion") << true;
    QTest::newRow("animated") << false;
}

void StatisticsOverlayTests::customizePanelTogglesFromTheTitleBar()
{
    QFETCH(bool, reduceMotion);
    Scene scene;
    QVERIFY2(scene.create(QStringLiteral("harendotes"), true, false, reduceMotion), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    const auto panelOpen = [&] { return scene.floating()->property("customizing").toBool(); };
    for (int cycle = 0; cycle < 3; ++cycle) {
        QVERIFY(scene.click(QStringLiteral("floatingCustomizeButton")));
        QTRY_VERIFY(panelOpen());
        QVERIFY(scene.item(QStringLiteral("floatingCustomizePanel"), true));
        QVERIFY(scene.click(QStringLiteral("floatingCustomizeButton")));
        QTRY_VERIFY(!panelOpen());
        QTest::qWait(60);
        QVERIFY(!panelOpen());
    }
    auto *button = scene.item(QStringLiteral("floatingCustomizeButton"));
    QVERIFY(button);
    scene.floating()->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(scene.floating()));
    QVERIFY(QMetaObject::invokeMethod(button, "forceActiveFocus"));
    QTest::keyClick(scene.floating(), Qt::Key_Space);
    QTRY_VERIFY(panelOpen());
    QTest::keyClick(scene.floating(), Qt::Key_Escape);
    QTRY_VERIFY(!panelOpen());
    QVERIFY(QMetaObject::invokeMethod(button, "forceActiveFocus"));
    QTest::keyClick(scene.floating(), Qt::Key_Space);
    QTRY_VERIFY(panelOpen());
    // ↑ on a grip moves the module and keeps the keyboard on it, so ↑ again moves it further.
    auto *grip = scene.item(QStringLiteral("floatingDragHandle_jobs"), true);
    QVERIFY(grip);
    QVERIFY(QMetaObject::invokeMethod(grip, "forceActiveFocus"));
    QCOMPARE(scene.overlay()->modules().indexOf(QStringLiteral("jobs")), 5);
    QTest::keyClick(scene.floating(), Qt::Key_Up);
    QTRY_COMPARE(scene.overlay()->modules().indexOf(QStringLiteral("jobs")), 4);
    QTRY_VERIFY(scene.item(QStringLiteral("floatingDragHandle_jobs"), true)->hasActiveFocus());
    QTest::keyClick(scene.floating(), Qt::Key_Up);
    QTRY_COMPARE(scene.overlay()->modules().indexOf(QStringLiteral("jobs")), 3);
    // A drag cancelled while the grip is still held - Esc closes the panel - moves nothing
    // (audit 2026-12-02, L3-2).
    const auto order = scene.overlay()->modules();
    auto *carried = scene.item(QStringLiteral("floatingDragHandle_jobs"), true);
    QVERIFY(carried);
    const QPoint pressed = carried->mapToScene(carried->boundingRect().center()).toPoint();
    QTest::mousePress(scene.floating(), Qt::LeftButton, Qt::NoModifier, pressed);
    for (int step = 1; step <= 8; ++step)
        QTest::mouseMove(scene.floating(), pressed + QPoint(0, step * 10));
    QTRY_VERIFY(scene.item(QStringLiteral("floatingModuleDropLine"))->property("shown").toBool());
    QTest::keyClick(scene.floating(), Qt::Key_Escape);
    QTRY_VERIFY(!panelOpen());
    QTest::mouseRelease(scene.floating(), Qt::LeftButton, Qt::NoModifier, pressed + QPoint(0, 80));
    QTest::qWait(300);
    QCOMPARE(scene.overlay()->modules(), order);
    QVERIFY(QMetaObject::invokeMethod(button, "forceActiveFocus"));
    QTest::keyClick(scene.floating(), Qt::Key_Space);
    QTRY_VERIFY(panelOpen());
    // Locking closes the panel: the locked float shows content only.
    scene.overlay()->setLocked(true);
    QTRY_VERIFY(!panelOpen());
    scene.overlay()->unlock();
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void StatisticsOverlayTests::customizationFooterRemainsReachableWithEightModules()
{
    Scene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    scene.overlay()->setGeometry(QRect(80, 80, 240, 560));
    scene.overlay()->setAttemptPeriod(QStringLiteral("last7"));
    scene.overlay()->setLabels(true);
    QVERIFY(scene.showFloating());
    QVERIFY(scene.click(QStringLiteral("floatingCustomizeButton")));
    QTRY_VERIFY(scene.item(QStringLiteral("floatingCustomizePanel"), true));
    QCOMPARE(scene.overlay()->moduleRows().size(), 8);
    // Every module row carries its own mark: 排本次数 does not borrow 待处理's inbox.
    QStringList icons;
    const QVariantList moduleRows = scene.overlay()->moduleRows();
    for (const QVariant &value : moduleRows) {
        const QString key = value.toMap().value(QStringLiteral("key")).toString();
        auto *icon = scene.item(QStringLiteral("floatingModuleIcon_") + key);
        QVERIFY2(icon, qPrintable(key));
        const QString source = icon->property("source").toUrl().toString();
        QVERIFY2(!source.isEmpty(), qPrintable(key));
        QVERIFY2(!icons.contains(source), qPrintable(key));
        icons.append(source);
    }
    QVERIFY(scene.revealCustomizationFooter());
    QVERIFY(scene.grabAttempts(QStringLiteral("240-customization-footer")));
    QVERIFY(scene.click(QStringLiteral("floatingCustomizationReset")));
    QCOMPARE(scene.overlay()->attemptPeriod(), QStringLiteral("all"));
    QCOMPARE(scene.overlay()->modules(), mr::StatisticsOverlayController::defaultModules());
    QVERIFY(!scene.overlay()->labels());
    QVERIFY(scene.revealCustomizationFooter());
    QVERIFY(scene.click(QStringLiteral("floatingCustomizationDone")));
    QTRY_VERIFY(!scene.floating()->property("customizing").toBool());
    QCOMPARE(scene.floating()->size(), QSize(240, 560));
    QVERIFY(scene.item(QStringLiteral("floatingAttemptPeriods"), true));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void StatisticsOverlayTests::formControlsLeadRightActionGroup_data()
{
    QTest::addColumn<int>("width");
    QTest::addColumn<bool>("dark");
    for (bool dark : {false, true})
        for (int width : {240, 340, 520})
            QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(width).arg(dark ? "dark" : "light"))) << width << dark;
}

void StatisticsOverlayTests::formControlsLeadRightActionGroup()
{
    QFETCH(int, width);
    QFETCH(bool, dark);
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(QStringLiteral("harendotes"), dark), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.floating()->property("positionReady").toBool());
    QTRY_VERIFY(scene.app->achievementSettingsLoaded());
    QObject *data = scene.overlayData();
    QVERIFY(data);
    scene.app->updateAchievementBaseline(2000, scene.app->baselineCount() + 2000 - data->property("progress").toInt(),
                                         QStringLiteral("form-width-test"));
    QTRY_COMPARE(data->property("progress").toInt(), 2000);
    // Do not wait for the 180 ms geometry-save timer before collapsing.
    scene.floating()->resize(width, 520);
    QTRY_COMPARE(scene.floating()->contentItem()->width(), width);
    auto *collapse = scene.item(QStringLiteral("floatingMiniButton"), true);
    auto *fullActions = scene.item(QStringLiteral("floatingFullActions"), true);
    auto *customize = scene.item(QStringLiteral("floatingCustomizeButton"), true);
    QVERIFY(collapse && fullActions && customize);
    const auto polishAncestors = [](QQuickItem *item) {
        QList<QQuickItem *> ancestors;
        for (auto *parent = item; parent; parent = parent->parentItem()) ancestors.prepend(parent);
        for (auto *parent : ancestors) parent->ensurePolished();
    };
    polishAncestors(collapse);
    QCOMPARE(collapse->parentItem(), fullActions);
    QCOMPARE(collapse->x(), 0);
    QVERIFY(collapse->x() + collapse->width() < customize->x());
    const qreal fullRight = fullActions->mapToScene(QPointF(fullActions->width(), 0)).x();
    QVERIFY2(qAbs(width - fullRight) <= 8,
             qPrintable(QStringLiteral("window %1, right group edge %2").arg(width).arg(fullRight)));
    const QPoint click = collapse->mapToScene(QPointF(collapse->width() / 2, collapse->height() / 2)).toPoint();
    QTest::mouseClick(scene.floating(), Qt::LeftButton, Qt::NoModifier, click);
    QTRY_COMPARE(scene.overlay()->form(), QStringLiteral("mini"));
    QTRY_COMPARE(scene.floating()->width(), width);
    QCOMPARE(scene.overlay()->geometry().size(), QSize(width, 520));
    QVERIFY(!scene.floating()->property("transitioning").toBool()); // Reduced motion.
    auto *expand = scene.item(QStringLiteral("floatingExpandButton"), true);
    auto *lock = scene.item(QStringLiteral("floatingLockButton"), true);
    auto *progress = scene.item(QStringLiteral("floatingMiniProgress"), true);
    auto *miniActions = scene.item(QStringLiteral("floatingMiniActions"), true);
    QVERIFY(expand && lock && progress && miniActions);
    polishAncestors(expand);
    QCOMPARE(expand->parentItem(), miniActions);
    QCOMPARE(lock->parentItem(), miniActions);
    QCOMPARE(expand->x(), 0);
    const qreal miniRight = miniActions->mapToScene(QPointF(miniActions->width(), 0)).x();
    QCOMPARE(miniRight, fullRight);
    QCOMPARE(expand->size(), collapse->size());
    QVERIFY(expand->mapToScene(QPointF(expand->width(), 0)).x() < lock->mapToScene(QPointF()).x());
    // All direct row children, including both controls, fit the minimum width.
    progress->ensurePolished();
    const auto progressChildren = progress->childItems();
    for (auto *child : progressChildren) {
        if (!child->isVisible() || child->width() <= 0) continue;
        const QRectF bounds(child->mapToItem(progress, QPointF()), child->size());
        QVERIFY2(bounds.left() >= -0.5 && bounds.right() <= progress->width() + 0.5,
                 qPrintable(QStringLiteral("%1 exceeds %2: %3..%4")
                     .arg(QString::fromLatin1(child->metaObject()->className())).arg(width)
                     .arg(bounds.left()).arg(bounds.right())));
    }
    const QString output = qEnvironmentVariable("MR_OVERLAY_FORM_EVIDENCE", QString::fromUtf8(MR_SOURCE_DIR)
                                                + QStringLiteral("/artifacts/overlay-form-transition-20261022"));
    QVERIFY(QDir().mkpath(output));
    QTest::qWait(60); // Let the newly visible image and hover state reach the render thread.
    const QString suffix = QStringLiteral("%1-%2.png").arg(width).arg(dark ? "dark" : "light");
    QVERIFY(scene.floating()->grabWindow().save(output + QStringLiteral("/mini-") + suffix));
    // The mini group's first action expands; it never invokes its following lock.
    QVERIFY(scene.click(QStringLiteral("floatingExpandButton")));
    QTRY_COMPARE(scene.overlay()->form(), QStringLiteral("full"));
    QTRY_COMPARE(scene.floating()->size(), QSize(width, 520));
    QVERIFY(!scene.overlay()->locked());
    QTest::qWait(60);
    QVERIFY(scene.floating()->grabWindow().save(output + QStringLiteral("/full-") + suffix));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void StatisticsOverlayTests::formTransitionKeepsStableGeometry() const
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(QStringLiteral("harendotes"), false, false, false), qPrintable(scene.errors));
    scene.overlay()->setGeometry(QRect(100, 100, 340, 520));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.floating()->property("positionReady").toBool());
    const QSize fullSize(340, 520);
    const QString output = qEnvironmentVariable("MR_OVERLAY_FORM_EVIDENCE", QString::fromUtf8(MR_SOURCE_DIR)
                                                + QStringLiteral("/artifacts/overlay-form-transition-20261022"));
    QVERIFY(QDir().mkpath(output));
    int frame = 0;
    const bool captureFrames = formEvidenceClock != nullptr;
    QFile captureLog(output + QStringLiteral("/capture-timeline.csv"));
    if (captureFrames) {
        QVERIFY(captureLog.open(QIODevice::WriteOnly));
        captureLog.write("frame,driver_ms,height,blend\n");
    }
    const auto capture = [&] {
        if (!captureFrames) return true;
        captureLog.write(QStringLiteral("%1,%2,%3,%4\n").arg(frame).arg(formEvidenceClock->elapsed())
                             .arg(scene.floating()->height()).arg(scene.floating()->property("formBlend").toReal()).toUtf8());
        const QImage shot = scene.floating()->grabWindow();
        QImage canvas(shot.width(), qRound(520 * shot.devicePixelRatio()), QImage::Format_ARGB32_Premultiplied);
        canvas.setDevicePixelRatio(shot.devicePixelRatio());
        canvas.fill(QColor(QStringLiteral("#e5e7ee")));
        QPainter painter(&canvas);
        painter.drawImage(QPoint(), shot);
        painter.end();
        return canvas.save(output + QStringLiteral("/frame-%1.png").arg(frame++, 2, 10, QLatin1Char('0')));
    };
    QTest::qWait(500); // Let startup charts settle before measuring the form switch.
    QTRY_VERIFY(scene.item(QStringLiteral("floatingRoleBarFill"), true));
    QVERIFY(scene.item(QStringLiteral("floatingRoleBarTrack"), true));
    // The evidence driver is installed in main, before Qt Quick's own driver.
    // Always resume real time on an assertion's early return as well.
    const auto resumeClock = qScopeGuard([clock = formEvidenceClock] {
        if (clock)
            clock->followRealTime(true);
    });
    if (captureFrames) {
        QVERIFY(formEvidenceClock->isRunning());
        formEvidenceClock->followRealTime(false);
    }
    QVERIFY(capture());
    if (captureFrames) {
        // Synchronize the unified timer's last tick before starting a new
        // animation; no startup/initial-grab time belongs to its first frame.
        formEvidenceClock->advance();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    struct FrameTrace {
        QElapsedTimer clock;
        QMutex mutex;
        QList<qint64> times;
    };
    auto *outgoing = scene.item(QStringLiteral("floatingFullContent"));
    auto *incoming = scene.item(QStringLiteral("floatingMiniContent"));
    QVERIFY(outgoing && incoming);
    bool sawIntermediate = false;
    bool sampledFade = false;
    bool overlappingForms = false;
    bool overflowingBars = false;
    bool sawBar = false;
    int observedFrames = 0;
    const auto observeIntermediate = [&] {
        ++observedFrames;
        // The outgoing form fades out over the first half of formBlend, the
        // first ~29 ms of the 200 ms switch on its standard curve.
        const qreal blend = scene.floating()->property("formBlend").toReal();
        sampledFade |= blend > 0 && blend < 0.5;
        sawIntermediate |= scene.floating()->height() > 80 && scene.floating()->height() < 520
                           && outgoing->opacity() > 0 && outgoing->opacity() < 1;
        overlappingForms |= outgoing->opacity() > 0.001 && incoming->opacity() > 0.001;
        QList<QQuickItem *> pending{scene.floating()->contentItem()};
        while (!pending.isEmpty()) {
            auto *item = pending.takeLast();
            if (item->objectName() == QLatin1String("floatingRoleBarFill")) {
                sawBar = true;
                overflowingBars |= item->height() > item->parentItem()->height() + 0.5 || item->y() < -0.5;
            }
            pending.append(item->childItems());
        }
    };
    // Inspect after all animation bindings have settled, just before the render
    // thread synchronizes: per-property notifications can expose binding order
    // within a frame rather than a state that is actually rendered.
    const auto visualObserver = QObject::connect(scene.floating(), &QQuickWindow::afterAnimating,
                                                 scene.floating(), observeIntermediate);
    const auto disconnectVisualObserver = qScopeGuard([&] { QObject::disconnect(visualObserver); });
    QFile frameLog(output + QStringLiteral("/frame-cadence.csv"));
    if (!captureFrames) {
        QVERIFY(frameLog.open(QIODevice::WriteOnly));
        frameLog.write("attempt,frame,elapsed_ms,interval_ms\n");
    }
    // Under CPU load one late frame can step over the whole fade. Such an attempt
    // shows nothing about the transition, so switch back and sample again; a frame
    // inside the fade that shows no intermediate form still fails at once.
    const int maxAttempts = captureFrames ? 1 : 5;
    int attempts = 0;
    double longestFrameGapMs = 0;
    for (;;) {
        ++attempts;
        sawIntermediate = false;
        sampledFade = false;
        observedFrames = 0;
        const auto trace = std::make_shared<FrameTrace>();
        trace->clock.start();
        const auto frameObserver = !captureFrames ? QObject::connect(scene.floating(), &QQuickWindow::frameSwapped, scene.floating(), [trace] {
            QMutexLocker guard(&trace->mutex);
            trace->times.append(trace->clock.nsecsElapsed());
        }, Qt::DirectConnection) : QMetaObject::Connection(); // Render-thread timestamp, not queued delivery.
        // QtTest's mouse dispatch processes events before returning. Observe before
        // clicking so the outgoing form's short fade cannot finish before sampling.
        QVERIFY(scene.click(QStringLiteral("floatingMiniButton")));
        QVERIFY(scene.floating()->property("transitioning").toBool());
        QVERIFY(!outgoing->isEnabled());
        if (captureFrames) {
            // QML registers newly started jobs through queued calls. Drain those at
            // time zero, before the first manual tick, for an accurate 200 ms run.
            for (int round = 0; round < 3; ++round)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            for (int step = 0; step < 10; ++step) {
                formEvidenceClock->step(20);
                QTest::qWait(20); // Native resize/render settles while the animation clock stays frozen.
                QCOMPARE(scene.floating()->width(), 340);
                QCOMPARE(scene.overlay()->geometry().size(), fullSize);
                QVERIFY(capture());
            }
        } else {
            // A normal event loop avoids QTest's polling sleeps and screenshot readbacks
            // disturbing the presentation cadence that this mode measures.
            QEventLoop eventLoop;
            QTimer::singleShot(300, &eventLoop, &QEventLoop::quit);
            eventLoop.exec();
        }
        QObject::disconnect(frameObserver);
        QList<qint64> frameTimes;
        {
            QMutexLocker guard(&trace->mutex);
            frameTimes = trace->times;
        }
        longestFrameGapMs = 0;
        if (!captureFrames) {
            for (qsizetype i = 0; i < frameTimes.size(); ++i) {
                const double elapsedMs = static_cast<double>(frameTimes[i]) / 1e6;
                const double intervalMs = i > 0 ? static_cast<double>(frameTimes[i] - frameTimes[i - 1]) / 1e6 : 0.0;
                longestFrameGapMs = std::max(longestFrameGapMs, i > 0 ? intervalMs : elapsedMs);
                frameLog.write(QStringLiteral("%1,%2,%3,%4\n").arg(attempts).arg(i).arg(elapsedMs, 0, 'f', 3)
                                   .arg(intervalMs, 0, 'f', 3).toUtf8());
            }
        }
        if (sawIntermediate || sampledFade || attempts == maxAttempts)
            break;
        QTRY_VERIFY(!scene.floating()->property("transitioning").toBool());
        scene.overlay()->setForm(QStringLiteral("full"));
        QTRY_VERIFY(!scene.floating()->property("transitioning").toBool());
        QTRY_COMPARE(scene.floating()->size(), fullSize);
    }
    frameLog.close();
    QVERIFY2(sawIntermediate, qPrintable(QStringLiteral(
        "No intermediate form sampled: attempts=%1 fadeSampled=%2 frames=%3 longestFrameGapMs=%4 "
        "height=%5 blend=%6 outgoingOpacity=%7")
        .arg(attempts).arg(sampledFade).arg(observedFrames).arg(longestFrameGapMs, 0, 'f', 1)
        .arg(scene.floating()->height())
        .arg(scene.floating()->property("formBlend").toReal()).arg(outgoing->opacity())));
    QTRY_VERIFY(!scene.floating()->property("transitioning").toBool());
    QVERIFY(scene.floating()->height() < 80);
    auto *expand = scene.item(QStringLiteral("floatingExpandButton"), true);
    QVERIFY(expand);
    const QPoint expandPoint = expand->mapToScene(QPointF(expand->width() / 2, expand->height() / 2)).toPoint();
    QVERIFY(scene.click(QStringLiteral("floatingExpandButton")));
    QVERIFY(scene.floating()->property("transitioning").toBool());
    // The full lock occupies the mini expand button's former position. A second
    // click while that lock is still transparent must not activate it.
    QTest::mouseClick(scene.floating(), Qt::LeftButton, Qt::NoModifier, expandPoint);
    QVERIFY(!scene.overlay()->locked());
    if (captureFrames)
        for (int round = 0; round < 3; ++round)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    for (int step = 0; step < (captureFrames ? 10 : 8); ++step) {
        if (captureFrames) formEvidenceClock->step(20);
        QTest::qWait(captureFrames ? 20 : 30);
        QVERIFY(capture());
    }
    if (captureFrames) formEvidenceClock->followRealTime(true);
    QTRY_COMPARE(scene.floating()->size(), fullSize);
    if (captureFrames) {
        QObject::disconnect(visualObserver);
        QVERIFY(sawBar);
        QVERIFY(!overlappingForms);
        QVERIFY(!overflowingBars);
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
        // Interruption timing is checked by the normal threaded-render process
        // below. Image readbacks/basic rendering must not skew its 35 ms waits.
        return;
    }

    verifyInterruptedFormTransitions(scene, fullSize);
    QVERIFY(!QTest::currentTestFailed());
    QObject::disconnect(visualObserver);
    QVERIFY(sawBar);
    QVERIFY(!overlappingForms);
    QVERIFY(!overflowingBars);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void StatisticsOverlayTests::renderedEvidence_data()
{
    QTest::addColumn<QString>("style");
    QTest::addColumn<bool>("dark");
    for (const auto &style : {QStringLiteral("classic"), QStringLiteral("eorzea"), QStringLiteral("harendotes")})
        for (bool dark : {false, true})
            QTest::newRow(qPrintable(style + (dark ? "-dark" : "-light"))) << style << dark;
}

void StatisticsOverlayTests::trayRestoresWithoutLosingMaximizedState()
{
    QWindow window;
    mr::TrayController tray(nullptr, nullptr, &window);
    window.showMaximized();
    QTRY_COMPARE(window.windowState(), Qt::WindowMaximized);
    window.hide();
    tray.showWindow();
    QVERIFY(window.isVisible());
    QCOMPARE(window.windowState(), Qt::WindowMaximized);
    tray.showWindow();
    QCOMPARE(window.windowState(), Qt::WindowMaximized);
    window.showMinimized();
    QTRY_COMPARE(window.windowState(), Qt::WindowMinimized);
    tray.showWindow();
    QTRY_COMPARE(window.windowState(), Qt::WindowNoState);
}

void StatisticsOverlayTests::nativeInputStylesAndTrayRecovery()
{
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() != QLatin1String("windows"))
        QSKIP("Native Windows styles and tray require the windows platform; run this case separately.");
    Scene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    scene.overlay()->setLocked(true);
    QTest::qWait(40);
    auto nativeStyle = [&] { return static_cast<quintptr>(GetWindowLongPtr(std::bit_cast<HWND>(scene.floating()->winId()), GWL_EXSTYLE)); };
    QVERIFY(nativeStyle() & quintptr{WS_EX_TRANSPARENT});
    QVERIFY(nativeStyle() & quintptr{WS_EX_NOACTIVATE});
    QVERIFY(nativeStyle() & quintptr{WS_EX_TOPMOST});
    QCOMPARE(GetWindow(std::bit_cast<HWND>(scene.floating()->winId()), GW_OWNER), HWND(nullptr));
    mr::TrayController tray(scene.app.get(), &scene.settings, scene.mainWindow());
    QVERIFY2(tray.isActive(), "Native tray unavailable; native overlay assertions above still ran.");
    QAction *toggle = nullptr;
    QAction *unlock = nullptr;
    QAction *pending = nullptr;
    const QWidgetList widgets = QApplication::allWidgets();
    for (auto *widget : widgets) {
        if (auto *menu = qobject_cast<QMenu *>(widget)) {
            if (auto *action = menu->findChild<QAction *>(QStringLiteral("statisticsFloatingWindowAction"))) toggle = action;
            if (auto *action = menu->findChild<QAction *>(QStringLiteral("unlockStatisticsFloatingWindowAction"))) unlock = action;
            if (auto *action = menu->findChild<QAction *>(QStringLiteral("pendingWorkAction"))) pending = action;
        }
    }
    QVERIFY(toggle && unlock && unlock->isVisible() && pending);
    unlock->trigger();
    QTRY_VERIFY(!scene.overlay()->locked());
    QVERIFY(!(nativeStyle() & quintptr{WS_EX_TRANSPARENT}));
    QVERIFY(!(nativeStyle() & quintptr{WS_EX_NOACTIVATE}));
    scene.mainWindow()->hide();
    QVERIFY(scene.floating()->isVisible());
    toggle->trigger();
    QTRY_VERIFY(!scene.floating()->isVisible());
    toggle->trigger();
    QTRY_VERIFY(scene.floating()->isVisible());
    QVERIFY(!scene.overlay()->locked());
    QSignalSpy pendingRequested(scene.app->recovery(), &mr::RecoveryController::inboxRequested);
    scene.overlay()->setLocked(true);
    scene.mainWindow()->hide();
    pending->trigger();
    QTRY_COMPARE(pendingRequested.count(), 1);
    QVERIFY(scene.mainWindow()->isVisible());
    QVERIFY(scene.overlay()->locked());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
#else
    QSKIP("Windows-only native overlay styles.");
#endif
}

void StatisticsOverlayTests::renderedEvidence()
{
    QFETCH(QString, style);
    QFETCH(bool, dark);
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(style, dark), qPrintable(scene.errors));
    scene.app->setRecordRegion(QString());
    scene.overlay()->setGeometry(QRect(80, 80, 300, 560));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.app->dungeons()->rowCountProperty() > 0);
    const QString prefix = style + (dark ? "-dark" : "-light");
    QVERIFY(scene.grab(prefix + QStringLiteral("-idle")));
    scene.overlay()->setLabels(true);
    QVERIFY(scene.grab(prefix + QStringLiteral("-labels")));
    scene.overlay()->setLabels(false);
    QVERIFY(scene.click(QStringLiteral("floatingCustomizeButton")));
    QTest::mouseMove(scene.floating(), QPoint(2, 2));
    QTRY_VERIFY(scene.floating()->property("customizing").toBool());
    QVERIFY(scene.grab(prefix + QStringLiteral("-customize")));
    QVERIFY(scene.revealCustomizationFooter());
    QVERIFY(scene.click(QStringLiteral("floatingCustomizationDone")));
    QTRY_VERIFY(!scene.floating()->property("customizing").toBool());
    scene.language.setLanguage(QStringLiteral("en"));
    scene.overlay()->setLabels(true);
    QTRY_VERIFY(!scene.textItemsContaining(QStringLiteral("Duty stats · clears by type")).isEmpty());
    QVERIFY(scene.grab(prefix + QStringLiteral("-english")));
    scene.overlay()->setLabels(false);
    scene.language.setLanguage(QStringLiteral("zh-CN"));
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::Entered);
    QTRY_VERIFY(!scene.app->currentRun().value(QStringLiteral("run")).toMap().isEmpty());
    QTRY_VERIFY(scene.item(QStringLiteral("floatingModule_current_duty"), true));
    QVERIFY(scene.grab(prefix + QStringLiteral("-in-duty")));
    scene.overlay()->setForm(QStringLiteral("mini"));
    QTRY_COMPARE(scene.floating()->width(), 300);
    QVERIFY(scene.grab(prefix + QStringLiteral("-mini")));
    scene.overlay()->setLocked(true);
    QVERIFY(scene.grab(prefix + QStringLiteral("-mini-locked")));
    scene.overlay()->unlock();
    scene.overlay()->setForm(QStringLiteral("full"));
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

MR_DESKTOP_TEST_SUITE(StatisticsOverlay)
{
    // The threaded loop owns a competing GUI animation driver. Capture-only
    // basic rendering permits our manual clock; normal validation is unchanged.
    if (qEnvironmentVariableIsSet("MR_OVERLAY_CAPTURE_FRAMES"))
        qputenv("QSG_RENDER_LOOP", "basic");
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    // Opt-in image evidence is a separate process from native-cadence validation.
    // Qt Quick installs its own driver when its first window is created.
    std::unique_ptr<FormEvidenceClock> evidenceClock;
    if (qEnvironmentVariableIsSet("MR_OVERLAY_CAPTURE_FRAMES")) {
        evidenceClock = std::make_unique<FormEvidenceClock>();
        formEvidenceClock = evidenceClock.get();
    }
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    StatisticsOverlayTests tests;
    const int result = QTest::qExec(&tests, argc, argv);
    formEvidenceClock = nullptr;
    return result;
}

#include "StatisticsOverlayTests.moc"
