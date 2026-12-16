#include "DesktopTestRunner.h"
#include "StatisticsSceneFixture.h"
#include "ReplayGraphics.h"
#include <QScopeGuard>
#include "TestCollectorGuard.h"
#include "BundledFonts.h"

#include <QApplication>
#include <QDir>
#include <QFont>
#include <QQuickStyle>
#include <QSignalSpy>
#include <QStandardPaths>
#ifdef Q_OS_WIN
#include <QOperatingSystemVersion>
#include <qt_windows.h>
#include <bit>
#endif

namespace {
class OverlayCaptureTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(QDir().mkpath(QString::fromUtf8(MR_SOURCE_DIR) + kEvidence()));
        registerSceneQmlTypes();
    }

    void waitsForTheStatisticsSurfaceAndReappliesAfterRecreation()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
        settings.setExcludeStatisticsFromCapture(true);
        mr::StatisticsOverlayController overlay(&settings);
        QWindow mainWindow;
        mainWindow.create();
        QWindow floating;
        floating.setObjectName(QStringLiteral("statisticsFloatingWindow"));
        QList<QWindow *> requests;
        overlay.setCaptureRequestForTesting([&](QWindow *window, bool exclude) {
            requests.append(window);
            return exclude;
        });
        overlay.bindStatisticsWindow(&mainWindow);
        overlay.bindStatisticsWindow(&floating);
        overlay.show();
        QVERIFY(!floating.handle());
        QVERIFY(!floating.isVisible());
        QVERIFY(requests.isEmpty());
        QVERIFY(!overlay.captureExclusionFailed());

        floating.create();
        QCOMPARE(requests, QList<QWindow *>{&floating});
        QVERIFY(!floating.isVisible());
        floating.destroy();
        requests.clear();
        floating.create();
        QCOMPARE(requests, QList<QWindow *>{&floating});
        QVERIFY(!overlay.captureExclusionFailed());
        floating.destroy();
        settings.setExcludeStatisticsFromCapture(false);
        QVERIFY(!floating.handle());
        requests.clear();
        floating.create();
        QVERIFY(requests.isEmpty());
    }

    void followsTheShippingWindowWithoutChangingInputOrVisibility()
    {
        QList<bool> requests;
        bool otherWindow = false;
        Scene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QVERIFY(scene.floating());
        auto *overlay = scene.overlay();
        overlay->setCaptureRequestForTesting([&](QWindow *window, bool exclude) {
            otherWindow |= window != scene.floating();
            requests.append(exclude);
            return true;
        });
        QVERIFY(scene.showFloating());
        overlay->setLocked(true);
        QVERIFY(requests.isEmpty());
        const auto flags = scene.floating()->flags();
        const QWindow *const focus = QGuiApplication::focusWindow();
        scene.settings.setExcludeStatisticsFromCapture(true);
        QCOMPARE(requests, QList<bool>{true});
        QCOMPARE(QGuiApplication::focusWindow(), focus);
        QCOMPARE(scene.floating()->flags(), flags);
        QVERIFY(overlay->locked());
        QVERIFY(scene.floating()->isVisible());

        requests.clear();
        overlay->unlock();
        QVERIFY(requests.contains(true));
        requests.clear();
        overlay->setForm(QStringLiteral("mini"));
        QVERIFY(requests.contains(true));
        overlay->hide();
        requests.clear();
        QVERIFY(scene.showFloating());
        QVERIFY(requests.contains(true));
        overlay->hide();
        requests.clear();
        scene.settings.setExcludeStatisticsFromCapture(false);
        QCOMPARE(requests, QList<bool>{false});
        QVERIFY(!scene.floating()->isVisible());
        requests.clear();
        QVERIFY(scene.showFloating());
        overlay->setLocked(true);
        QVERIFY(requests.isEmpty());
        QVERIFY(!otherWindow);
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    void reportsRefusedChangesAndRetriesOnReopen()
    {
        bool accepted = false;
        Scene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        auto *overlay = scene.overlay();
        overlay->setCaptureRequestForTesting([&](QWindow *, bool) { return accepted; });
        QSignalSpy failures(overlay, &mr::StatisticsOverlayController::captureExclusionFailedChanged);
        scene.settings.setExcludeStatisticsFromCapture(true);
        QVERIFY(!overlay->captureExclusionFailed());
        QCOMPARE(failures.count(), 0);
        QVERIFY(scene.showFloating());
        QVERIFY(overlay->captureExclusionFailed());
        QCOMPARE(failures.count(), 1);
        auto *warning = scene.floating()->findChild<QQuickItem *>(QStringLiteral("overlayCaptureWarning"));
        QVERIFY(warning);
        QTRY_VERIFY(warning->isVisible());
        overlay->setForm(QStringLiteral("mini"));
        QTRY_VERIFY(warning->isVisible() && warning->width() > 0);
        QVERIFY(scene.settings.excludeStatisticsFromCapture());
        accepted = true;
        overlay->setLocked(true);
        QVERIFY(!overlay->captureExclusionFailed());
        QVERIFY(!warning->isVisible());
        accepted = false;
        scene.settings.setExcludeStatisticsFromCapture(false);
        QVERIFY(overlay->captureExclusionFailed());
        QVERIFY(!scene.settings.excludeStatisticsFromCapture());
        QVERIFY(overlay->locked());
        overlay->hide();
        accepted = true;
        QVERIFY(scene.showFloating());
        QVERIFY(!overlay->captureExclusionFailed());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    /// The float's own tip under the pointer, opened; its window, or null.
    static QWindow *openHeaderTip(Scene &scene)
    {
        QObject *tip = scene.root->findChild<QObject *>(QStringLiteral("floatingHeaderTip"));
        if (!tip)
            return nullptr;
        // From elsewhere first: a move to where the pointer already was is no move at all.
        QTest::mouseMove(scene.floating(), QPoint(150, 300));
        QTest::mouseMove(scene.floating(), QPoint(40, 15));
        if (!QTest::qWaitFor([tip] { return tip->property("opened").toBool(); }))
            return nullptr;
        auto *content = tip->property("contentItem").value<QQuickItem *>();
        return content ? content->window() : nullptr;
    }

    // Review 2026-12-16 M16: a tip of the float is a window of its own (OverlayToolTip,
    // Popup.Window). With only the float excluded, the recording lost the float but kept its tips:
    // 累计进度 1234 / 2000, a duty's name, a macro's title.
    void excludesTheFloatsTipWindowsWithIt()
    {
        QList<QPair<QWindow *, bool>> requests;
        Scene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        auto *overlay = scene.overlay();
        overlay->setCaptureRequestForTesting([&](QWindow *window, bool exclude) {
            requests.append({window, exclude});
            return true;
        });
        scene.settings.setExcludeStatisticsFromCapture(true);
        QVERIFY(scene.showFloating());
        QWindow *tipWindow = openHeaderTip(scene);
        QVERIFY(tipWindow);
        QVERIFY(tipWindow != scene.floating());
        QVERIFY(requests.contains(qMakePair(tipWindow, true)));

        // Switched off with the tip up: the tip's window is given back like the float's.
        requests.clear();
        scene.settings.setExcludeStatisticsFromCapture(false);
        QVERIFY(requests.contains(qMakePair(scene.floating(), false)));
        QVERIFY(requests.contains(qMakePair(tipWindow, false)));
        // And on again: the tip's window that is already there goes with the float at once.
        requests.clear();
        scene.settings.setExcludeStatisticsFromCapture(true);
        QVERIFY(requests.contains(qMakePair(scene.floating(), true)));
        QVERIFY(requests.contains(qMakePair(tipWindow, true)));
        QVERIFY(!overlay->captureExclusionFailed());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    // CR Q4: the windows of the application are watched for the float's tips only while the float
    // is to be kept out of a recording (or a reset of one is still owed), not for every event of
    // every object for the rest of the run. A tip first opened while that was off goes with the
    // float once it is switched on.
    void watchesForTheFloatsTipsOnlyWhileTheyAreExcluded()
    {
        QList<QPair<QWindow *, bool>> requests;
        Scene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        auto *overlay = scene.overlay();
        overlay->setCaptureRequestForTesting([&](QWindow *window, bool exclude) {
            requests.append({window, exclude});
            return true;
        });
        QVERIFY(scene.showFloating());
        QVERIFY(!overlay->watchingSurfacesForTesting());
        QWindow *tipWindow = openHeaderTip(scene);
        QVERIFY(tipWindow);
        QVERIFY(requests.isEmpty());
        scene.settings.setExcludeStatisticsFromCapture(true);
        QVERIFY(overlay->watchingSurfacesForTesting());
        QVERIFY(requests.contains(qMakePair(scene.floating(), true)));
        QVERIFY(requests.contains(qMakePair(tipWindow, true)));
        scene.settings.setExcludeStatisticsFromCapture(false);
        QVERIFY(requests.contains(qMakePair(tipWindow, false)));
        QVERIFY(!overlay->watchingSurfacesForTesting());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }

    void nativeWindowAffinity()
    {
#ifdef Q_OS_WIN
        if (QGuiApplication::platformName() != QLatin1String("windows")
            || QOperatingSystemVersion::current() < QOperatingSystemVersion::Windows10_2004)
            QSKIP("Requires the Windows QPA plugin on Windows 10 version 2004 or newer.");
        // Exercise both preferences together on the same adapter as a normal startup.
        const bool selected = mr::preferIntegratedGraphicsForReplay();
        const auto restore = qScopeGuard([selected] {
            if (selected)
                qunsetenv("QT_D3D_ADAPTER_INDEX");
        });
        Scene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QVERIFY(scene.showFloating());
        const auto checkAffinity = [](QWindow *window, DWORD expected) {
            QVERIFY(window->handle());
            auto *const handle = std::bit_cast<HWND>(window->winId());
            DWORD actual = WDA_NONE;
            if (::GetWindowDisplayAffinity(handle, &actual)) {
                QCOMPARE(actual, expected);
            } else {
                const auto style = static_cast<ULONG_PTR>(::GetWindowLongPtrW(handle, GWL_EXSTYLE));
                QVERIFY(!(style & ULONG_PTR{WS_EX_LAYERED}));
                qInfo("Affinity readback unavailable for this non-layered window.");
            }
        };
        checkAffinity(scene.floating(), WDA_NONE);
        auto *const foreground = ::GetForegroundWindow();
        scene.settings.setExcludeStatisticsFromCapture(true);
        QVERIFY(!scene.overlay()->captureExclusionFailed());
        QCOMPARE(::GetForegroundWindow(), foreground);
        checkAffinity(scene.floating(), WDA_EXCLUDEFROMCAPTURE);
        // The float's tips are windows of their own and are kept out of the recording too.
        QWindow *tipWindow = openHeaderTip(scene);
        QVERIFY(tipWindow);
        QVERIFY(tipWindow != scene.floating());
        checkAffinity(tipWindow, WDA_EXCLUDEFROMCAPTURE);
        scene.overlay()->setLocked(true);
        QVERIFY(!scene.overlay()->captureExclusionFailed());
        checkAffinity(scene.floating(), WDA_EXCLUDEFROMCAPTURE);
        checkAffinity(scene.mainWindow(), WDA_NONE);
        scene.settings.setExcludeStatisticsFromCapture(false);
        QVERIFY(!scene.overlay()->captureExclusionFailed());
        checkAffinity(scene.floating(), WDA_NONE);
        checkAffinity(tipWindow, WDA_NONE);
        QVERIFY(scene.overlay()->locked());
        QVERIFY(scene.floating()->isVisible());
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
#else
        QSKIP("Windows-only capture affinity.");
#endif
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(OverlayCapture)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    OverlayCaptureTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "OverlayCaptureTests.moc"
