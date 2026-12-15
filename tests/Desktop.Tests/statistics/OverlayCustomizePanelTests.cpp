// The float's 自定义 panel (overlay/OverlayCustomizePanel.qml) once it closes: however it closes -
// Esc, 完成, or locking the float - the hidden panel lets go of the keyboard, so the arrows no
// longer reorder modules or change the opacity behind the float's content. The scene is the
// statistics float's (StatisticsSceneFixture.h), as StatisticsOverlay's, which is past its size.
#include "DesktopTestRunner.h"
#include "StatisticsSceneFixture.h"
#include "TestCollectorGuard.h"
#include "BundledFonts.h"
#include "StatisticsOverlayController.h"

#include <QApplication>
#include <QFont>
#include <QQuickItem>
#include <QQuickStyle>
#include <QStandardPaths>
#include <QTest>

namespace {

class OverlayCustomizePanelTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        registerSceneQmlTypes();
    }

    void aClosedPanelLetsGoOfTheKeyboard_data()
    {
        QTest::addColumn<QString>("closing");
        QTest::addColumn<QString>("target");
        QTest::newRow("escape-grip") << QStringLiteral("escape") << QStringLiteral("grip");
        QTest::newRow("done-slider") << QStringLiteral("done") << QStringLiteral("slider");
        QTest::newRow("lock-grip") << QStringLiteral("lock") << QStringLiteral("grip");
    }

    // Review 2026-12-14, #33: a grip or the opacity slider kept the keyboard while hidden.
    void aClosedPanelLetsGoOfTheKeyboard()
    {
        QFETCH(QString, closing);
        QFETCH(QString, target);
        Scene scene;
        QVERIFY2(scene.create(QStringLiteral("harendotes"), true, false, true), qPrintable(scene.errors));
        QVERIFY(scene.showFloating());
        scene.floating()->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(scene.floating()));
        const auto panelOpen = [&] { return scene.floating()->property("customizing").toBool(); };
        QVERIFY(scene.click(QStringLiteral("floatingCustomizeButton")));
        QTRY_VERIFY(panelOpen());
        auto *focused = scene.item(target == QLatin1String("grip") ? QStringLiteral("floatingDragHandle_jobs")
                                                                   : QStringLiteral("floatingOpacitySlider"), true);
        QVERIFY(focused);
        QVERIFY(QMetaObject::invokeMethod(focused, "forceActiveFocus"));
        QTRY_VERIFY(focused->hasActiveFocus());

        if (closing == QLatin1String("escape")) {
            QTest::keyClick(scene.floating(), Qt::Key_Escape);
        } else if (closing == QLatin1String("done")) {
            // Its signal, not a click: a click would take the keyboard itself.
            auto *done = scene.item(QStringLiteral("floatingCustomizationDone"));
            QVERIFY(done);
            QVERIFY(QMetaObject::invokeMethod(done, "clicked"));
        } else {
            scene.overlay()->setLocked(true);
        }
        QTRY_VERIFY(!panelOpen());
        QVERIFY(!focused->hasActiveFocus());

        const auto modules = scene.overlay()->modules();
        const double opacity = scene.overlay()->opacity();
        QTest::keyClick(scene.floating(), target == QLatin1String("grip") ? Qt::Key_Up : Qt::Key_Right);
        QTest::qWait(50);
        QCOMPARE(scene.overlay()->modules(), modules);
        QCOMPARE(scene.overlay()->opacity(), opacity);
        if (closing == QLatin1String("lock"))
            scene.overlay()->unlock();
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors));
    }
};

} // namespace

MR_DESKTOP_TEST_SUITE(OverlayCustomizePanel)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    if (!mr::registerBundledFonts()) return 2;
    QApplication::setFont(QFont(QStringLiteral("Noto Sans SC")));
    OverlayCustomizePanelTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "OverlayCustomizePanelTests.moc"
