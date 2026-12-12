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
        QWindow *const focus = QGuiApplication::focusWindow();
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
                QVERIFY(!(::GetWindowLongPtrW(handle, GWL_EXSTYLE) & WS_EX_LAYERED));
                qInfo("Affinity readback unavailable for this non-layered window.");
            }
        };
        checkAffinity(scene.floating(), WDA_NONE);
        const HWND foreground = ::GetForegroundWindow();
        scene.settings.setExcludeStatisticsFromCapture(true);
        QVERIFY(!scene.overlay()->captureExclusionFailed());
        QCOMPARE(::GetForegroundWindow(), foreground);
        checkAffinity(scene.floating(), WDA_EXCLUDEFROMCAPTURE);
        scene.overlay()->setLocked(true);
        QVERIFY(!scene.overlay()->captureExclusionFailed());
        checkAffinity(scene.floating(), WDA_EXCLUDEFROMCAPTURE);
        checkAffinity(scene.mainWindow(), WDA_NONE);
        scene.settings.setExcludeStatisticsFromCapture(false);
        QVERIFY(!scene.overlay()->captureExclusionFailed());
        checkAffinity(scene.floating(), WDA_NONE);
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
