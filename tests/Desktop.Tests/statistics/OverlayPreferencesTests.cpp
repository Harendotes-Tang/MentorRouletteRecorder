// Statistics float preferences: persistence, bounded values, saved geometry, the entry button
// theme and the main window's lock. The rest of the float's tests live in StatisticsOverlayTests.cpp,
// OverlayMiniBarTests.cpp, OverlayRunRowsTests.cpp and OverlayAttemptPeriodsTests.cpp.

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
class OverlayPreferencesTests : public QObject
{
    Q_OBJECT
private:
private Q_SLOTS:
    void initTestCase();
    void preferencesPersistButVisibilityAndLockDoNot();
    void moduleOrderSurvivesSwitchingOff();
    void invalidPreferencesAreBounded();
    void geometryHandlesMissingAndNegativeScreens();
    void nativeCloseSavesGeometryBeforeTheDebounce() const;
    void entryButtonFollowsPageTheme_data();
    void entryButtonFollowsPageTheme();
    void mainWindowCanUnlockAndMinimizeIndependently();
};
} // namespace

void OverlayPreferencesTests::initTestCase()
{
    QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence()));
    QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kAttemptEvidence()));
    registerSceneQmlTypes();
}

void OverlayPreferencesTests::preferencesPersistButVisibilityAndLockDoNot()
{
    QTemporaryDir directory(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence() + QStringLiteral("/preferences-XXXXXX"));
    const QString path = directory.filePath(QStringLiteral("ui.ini"));
    const QStringList everything{"attempts", "progress", "current_duty", "elapsed", "dungeons", "jobs", "pending_work"};
    {
        mr::AppSettings settings(path, nullptr);
        mr::StatisticsOverlayController overlay(&settings);
        QVERIFY(!overlay.visible());
        QCOMPARE(overlay.modules(), everything);
        QCOMPARE(overlay.form(), QStringLiteral("full"));
        QCOMPARE(overlay.attemptPeriod(), QStringLiteral("all"));
        overlay.setAttemptPeriod(QStringLiteral("last7"));
        QVERIFY(!overlay.labels());
        QCOMPARE(overlay.opacity(), 0.85);
        overlay.setGeometry(QRect(200, 100, 420, 650));
        overlay.setOpacity(0.65);
        overlay.setModules({"jobs", "elapsed", "jobs", "invalid", "current_duty"});
        overlay.moveModule(QStringLiteral("current_duty"), -1);
        overlay.setForm(QStringLiteral("mini"));
        overlay.setLabels(true);
        overlay.show();
        overlay.setLocked(true);
        QVERIFY(overlay.visible() && overlay.locked());
        overlay.hide();
        overlay.show();
        QVERIFY(!overlay.locked());
        overlay.setLocked(true);
    }
    mr::AppSettings restored(path, nullptr);
    mr::StatisticsOverlayController overlay(&restored);
    QVERIFY(!overlay.visible() && !overlay.locked());
    QCOMPARE(overlay.geometry().size(), QSize(420, 650));
    QCOMPARE(overlay.opacity(), 0.65);
    QCOMPARE(overlay.modules(), QStringList({"jobs", "current_duty", "elapsed"}));
    QCOMPARE(overlay.form(), QStringLiteral("mini"));
    QCOMPARE(overlay.attemptPeriod(), QStringLiteral("last7"));
    QVERIFY(overlay.labels());
    overlay.reset();
    QCOMPARE(overlay.modules(), everything);
    QCOMPARE(overlay.opacity(), 0.85);
    QCOMPARE(overlay.attemptPeriod(), QStringLiteral("all"));
    QVERIFY(!overlay.labels());
    QCOMPARE(overlay.form(), QStringLiteral("mini")); // 恢复默认 leaves the form alone.
    overlay.setModules({});
    mr::StatisticsOverlayController empty(&restored);
    QVERIFY(empty.modules().isEmpty());
    QCOMPARE(empty.moduleRows().size(), 8);
}

void OverlayPreferencesTests::moduleOrderSurvivesSwitchingOff()
{
    QTemporaryDir directory(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence() + QStringLiteral("/order-XXXXXX"));
    const QString path = directory.filePath(QStringLiteral("ui.ini"));
    {
        mr::AppSettings settings(path, nullptr);
        mr::StatisticsOverlayController overlay(&settings);
        // Off keeps the place; on again returns there, not to the end.
        overlay.toggleModule(QStringLiteral("current_duty"));
        QCOMPARE(overlay.modules(), QStringList({"attempts", "progress", "elapsed", "dungeons", "jobs", "pending_work"}));
        QCOMPARE(overlay.moduleRows().at(2).toMap().value(QStringLiteral("key")).toString(), QStringLiteral("current_duty"));
        QVERIFY(!overlay.moduleRows().at(2).toMap().value(QStringLiteral("on")).toBool());
        QCOMPARE(overlay.moduleRows().at(2).toMap().value(QStringLiteral("hint")).toString(), QString::fromUtf8("进本后显示"));
        overlay.toggleModule(QStringLiteral("current_duty"));
        QCOMPARE(overlay.modules(), QStringList({"attempts", "progress", "current_duty", "elapsed", "dungeons", "jobs", "pending_work"}));
        // Drag: the row lands where it was dropped, counted in the full order.
        overlay.moveModuleTo(QStringLiteral("pending_work"), 0);
        QCOMPARE(overlay.modules().constFirst(), QStringLiteral("pending_work"));
        overlay.moveModuleTo(QStringLiteral("pending_work"), 99);
        QCOMPARE(overlay.modules().constLast(), QStringLiteral("pending_work"));
        overlay.toggleModule(QStringLiteral("jobs"));
        overlay.moveModule(QStringLiteral("dungeons"), 1); // past the hidden row
        QCOMPARE(overlay.moduleRows().at(5).toMap().value(QStringLiteral("key")).toString(), QStringLiteral("dungeons"));
        QCOMPARE(overlay.modules(), QStringList({"attempts", "progress", "current_duty", "elapsed", "dungeons", "pending_work"}));
    }
    mr::AppSettings restored(path, nullptr);
    mr::StatisticsOverlayController overlay(&restored);
    QCOMPARE(overlay.modules(), QStringList({"attempts", "progress", "current_duty", "elapsed", "dungeons", "pending_work"}));
    QCOMPARE(overlay.moduleRows().at(4).toMap().value(QStringLiteral("key")).toString(), QStringLiteral("jobs"));
    QVERIFY(!overlay.moduleRows().at(4).toMap().value(QStringLiteral("on")).toBool());
}

void OverlayPreferencesTests::invalidPreferencesAreBounded()
{
    QTemporaryDir directory(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence() + QStringLiteral("/invalid-preferences-XXXXXX"));
    const QString path = directory.filePath(QStringLiteral("ui.ini"));
    {
        QSettings raw(path, QSettings::IniFormat);
        raw.setValue(QStringLiteral("statistics_overlay/opacity"), QStringLiteral("broken"));
        raw.setValue(QStringLiteral("statistics_overlay/geometry"), QRect(-2000000, 2000000, 9000, 1));
        raw.setValue(QStringLiteral("statistics_overlay/modules"), QStringList({"unknown", "jobs", "jobs"}));
        raw.setValue(QStringLiteral("statistics_overlay/module_order"), QStringList({"unknown", "dungeons"}));
        raw.setValue(QStringLiteral("statistics_overlay/form"), QStringLiteral("huge"));
    }
    mr::AppSettings settings(path, nullptr);
    mr::StatisticsOverlayController overlay(&settings);
    QCOMPARE(overlay.opacity(), 0.85);
    QCOMPARE(overlay.geometry(), QRect(-1000000, 1000000, 520, 150));
    QCOMPARE(overlay.modules(), QStringList({"jobs"}));
    QCOMPARE(overlay.moduleRows().constFirst().toMap().value(QStringLiteral("key")).toString(), QStringLiteral("attempts"));
    QCOMPARE(overlay.moduleRows().at(1).toMap().value(QStringLiteral("key")).toString(), QStringLiteral("dungeons"));
    QCOMPARE(overlay.moduleRows().size(), 8);
    QCOMPARE(overlay.form(), QStringLiteral("full"));
    overlay.setOpacity(std::numeric_limits<double>::quiet_NaN());
    QCOMPARE(overlay.opacity(), 0.85);
    overlay.setOpacity(10);
    QCOMPARE(overlay.opacity(), 1.0);
    overlay.setOpacity(-10);
    QCOMPARE(overlay.opacity(), 0.3);
    overlay.setForm(QStringLiteral("sideways"));
    QCOMPARE(overlay.form(), QStringLiteral("full"));
    overlay.setLocked(true);
    QVERIFY(!overlay.locked());
    overlay.moveModule(QStringLiteral("jobs"), -1);
    overlay.toggleModule(QStringLiteral("invalid"));
    QCOMPARE(overlay.modules(), QStringList({"jobs"}));
}

void OverlayPreferencesTests::geometryHandlesMissingAndNegativeScreens()
{
    using Overlay = mr::StatisticsOverlayController;
    const QRect left(-1920, 0, 1920, 1040);
    const QRect visible = Overlay::fitGeometry(QRect(-900, 200, 380, 600), left);
    QCOMPARE(visible, QRect(-900, 200, 380, 600));
    const QRect primary(0, 0, 1280, 720);
    QVERIFY(primary.contains(Overlay::fitGeometry(QRect(-1900, 1500, 800, 1200), primary)));
    const QRect tiny(0, 0, 240, 200);
    QCOMPARE(Overlay::fitGeometry(QRect(50, 50, 380, 600), tiny), tiny);
    QCOMPARE(Overlay::fitGeometry(tiny.translated(10, 10), tiny), tiny);
    QCOMPARE(Overlay::validGeometry(QRect()), QRect(80, 80, 300, 560));
    QCOMPARE(Overlay::validGeometry(QRect(0, 0, 100, 100)).size(), QSize(240, 150));
}

void OverlayPreferencesTests::nativeCloseSavesGeometryBeforeTheDebounce() const
{
    Scene scene;
    scene.backend.setLiveMode(mr::MockBackend::LiveMode::None);
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.floating()->property("positionReady").toBool());
    const QRect previous = scene.overlay()->geometry();
    const QRect moved = mr::StatisticsOverlayController::fitGeometry(
        QRect(previous.x() + 24, previous.y() + 20, 420, 580), scene.floating()->screen()->availableGeometry());
    QVERIFY(moved != previous);
    scene.floating()->setGeometry(moved);
    QCOMPARE(scene.floating()->geometry(), moved);
    // No event-loop wait: closing must save the latest geometry before the
    // 180 ms position timer can copy it into the controller's preferences.
    QCOMPARE(scene.overlay()->geometry(), previous);
    QVERIFY(scene.floating()->close());
    QVERIFY(!scene.overlay()->visible());
    QCOMPARE(scene.overlay()->geometry(), moved);
    QCOMPARE(scene.settings.statisticsOverlayGeometry(), moved);
    QVERIFY(!scene.floating()->isVisible());
    QVERIFY(scene.showFloating());
    QTRY_VERIFY(scene.floating()->property("positionReady").toBool());
    QCOMPARE(scene.floating()->geometry(), moved);
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayPreferencesTests::entryButtonFollowsPageTheme_data()
{
    QTest::addColumn<QString>("style");
    for (const auto &style : {QStringLiteral("classic"), QStringLiteral("eorzea"), QStringLiteral("harendotes")})
        QTest::newRow(qPrintable(style)) << style;
}

void OverlayPreferencesTests::entryButtonFollowsPageTheme()
{
    QFETCH(QString, style);
    Scene scene;
    scene.backend.setRecordingFixture(QStringLiteral("listening"));
    QVERIFY2(scene.create(style, true, true), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.mainWindow()));
    auto *button = scene.item(QStringLiteral("statisticsFloatingWindowButton"));
    QVERIFY(button);
    auto *background = button->property("background").value<QQuickItem *>();
    QVERIFY(background);
    QTest::mouseMove(scene.mainWindow(), QPoint(2, scene.mainWindow()->height() - 2));
    const QString output = QString::fromUtf8(MR_SOURCE_DIR) + kEvidence() + QStringLiteral("/entry");
    QVERIFY(QDir().mkpath(output));
    for (bool dark : {true, false}) {
        scene.app->setThemeMode(dark ? QStringLiteral("dark") : QStringLiteral("light"));
        const auto followsTheme = [&] {
            const QColor color = background->property("color").value<QColor>();
            const double luma = (0.2126 * color.redF()) + (0.7152 * color.greenF()) + (0.0722 * color.blueF());
            return dark ? luma < 0.5 : luma > 0.5;
        };
        QTRY_VERIFY2(followsTheme(), qPrintable(background->property("color").value<QColor>().name()));
        QTest::qWait(40);
        QVERIFY(scene.mainWindow()->grabWindow().save(output + QStringLiteral("/entry-%1-%2.png")
                    .arg(style, dark ? QStringLiteral("dark") : QStringLiteral("light"))));
    }
    QVERIFY(scene.click(QStringLiteral("statisticsFloatingWindowButton")));
    QTRY_VERIFY(scene.overlay()->visible());
    scene.overlay()->setLocked(true);
    QVERIFY(scene.click(QStringLiteral("statisticsFloatingWindowButton")));
    QTRY_VERIFY(!scene.overlay()->locked());
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

void OverlayPreferencesTests::mainWindowCanUnlockAndMinimizeIndependently()
{
    Scene scene;
    // Automatic recording usable, as in entryButtonFollowsPageTheme: the default mock's
    // profile opens the start-up 「无法自动记录」 notice, which would take the clicks.
    scene.backend.setRecordingFixture(QStringLiteral("listening"));
    QVERIFY2(scene.create(QStringLiteral("harendotes"), true, true), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.mainWindow()));
    QVERIFY(scene.click(QStringLiteral("statisticsFloatingWindowButton")));
    QTRY_VERIFY(scene.floating()->isVisible());
    scene.overlay()->setLocked(true);
    QVERIFY(scene.click(QStringLiteral("statisticsFloatingWindowButton")));
    QTRY_VERIFY(!scene.overlay()->locked());
    scene.mainWindow()->showMinimized();
    QTRY_VERIFY(scene.mainWindow()->visibility() == QWindow::Minimized);
    QVERIFY(scene.floating()->isVisible());
    scene.mainWindow()->showNormal();
    scene.overlay()->hide();
    QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
}

MR_DESKTOP_TEST_SUITE(OverlayPreferences)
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
    OverlayPreferencesTests tests;
    const int result = QTest::qExec(&tests, argc, argv);
    return result;
}

#include "OverlayPreferencesTests.moc"
