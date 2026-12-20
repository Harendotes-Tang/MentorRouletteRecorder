#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include <QColor>
#include <QDir>
#include <QGuiApplication>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTest>

namespace {
struct ToggleScene : mrtest::QmlComponentScene
{
    bool create(const QString &style = QStringLiteral("classic"))
    {
        engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        engine.rootContext()->setContextProperty(QStringLiteral("ForceUiStyle"), style);
        return QmlComponentScene::create(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 360; height: 240; visible: true
    property bool stored: false
    property bool acceptRequests: true
    property int requests: 0
    property bool lastRequested: false
    Column { x: 30; y: 30; spacing: 20
        Button { objectName: "before"; text: "Before" }
        ToggleSwitch { objectName: "toggle"; checked: stored
            onToggled: function(value) {
                requests++; lastRequested = value
                if (acceptRequests) stored = value
            }
        }
        Button { objectName: "after"; text: "After" }
    }
})", QStringLiteral("/ToggleProbe.qml"));
    }
    QQuickItem *item(const char *name) const { return root->findChild<QQuickItem *>(QString::fromLatin1(name)); }
    bool focusBefore() const
    {
        if (!QTest::qWaitForWindowExposed(window())) return false;
        item("before")->forceActiveFocus(Qt::TabFocusReason);
        return QTest::qWaitFor([&] { return item("before")->hasActiveFocus(); });
    }
    bool focusWithinToggle() const
    {
        for (QQuickItem *item = window()->activeFocusItem(); item; item = item->parentItem())
            if (item == this->item("toggle")) return true;
        return false;
    }
};

/// A SliderRow (设置: UI 缩放, 语速, 音量) alone; it writes its value on every move.
constexpr auto kSliderRowQml = R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 360; height: 120; visible: true
    property int stored: 50
    SliderRow { objectName: "control"; x: 20; y: 30; width: 300; from: 0; to: 100; value: stored
        onMoved: function(next) { stored = next } }
})";

/// The float's 自定义 panel over a stand-in for StatisticsOverlayController, one module on and
/// one off, with the float's Esc (close the panel) gated as StatisticsFloatingWindow gates it.
constexpr auto kFloatPanelQml = R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 380; height: 720; visible: true
    property QtObject overlay: QtObject {
        property real opacity: 0.5
        property bool labels: true
        property var moduleRows: [{ key: "progress", title: "累计进度", hint: "", on: true },
                                  { key: "jobs", title: "职业统计", hint: "职能占比", on: false }]
        signal modulesChanged()
        function moveModule(key, step) {}
        function moveModuleTo(key, to) {}
        function toggleModule(key) {}
        function reset() {}
    }
    readonly property int stored: Math.round(overlay.opacity * 100)
    property int panelClosed: 0
    OverlayCustomizePanel { id: panel; objectName: "control"; x: 20; y: 20; width: 320; height: 660
        ov: ({ accent: "#2f6bd8" }); controller: overlay }
    Shortcut { sequence: "Escape"; enabled: panel.visible && !panel.sliderHeld
        onActivated: { panelClosed++; panel.visible = false } }
})";
} // namespace
namespace {
class ToggleSwitchTests final : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        // overlay/: the float's 自定义 panel, whose opacity slider and module switches are tested here.
        QVERIFY(mrtest::registerSourceQml({"components", "overlay"}));
    }
    void tabSpaceAndBacktabOperateExactlyOnce()
    {
        ToggleScene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QVERIFY(scene.focusBefore());
        QTest::keyClick(scene.window(), Qt::Key_Tab);
        QVERIFY(scene.focusWithinToggle());
        QTest::keyClick(scene.window(), Qt::Key_Space);
        QCOMPARE(scene.root->property("requests").toInt(), 1);
        QCOMPARE(scene.root->property("stored").toBool(), true);
        QTest::keyClick(scene.window(), Qt::Key_Tab);
        QVERIFY(scene.item("after")->hasActiveFocus());
        QTest::keyClick(scene.window(), Qt::Key_Backtab, Qt::ShiftModifier);
        QVERIFY(scene.focusWithinToggle());
        QTest::keyClick(scene.window(), Qt::Key_Space);
        QCOMPARE(scene.root->property("requests").toInt(), 2);
        QCOMPARE(scene.root->property("stored").toBool(), false);
    }
    void ownerRejectionAndExternalChangesKeepTheBinding()
    {
        ToggleScene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        scene.root->setProperty("acceptRequests", false);
        QVERIFY(scene.focusBefore());
        QTest::keyClick(scene.window(), Qt::Key_Tab);
        QTest::keyClick(scene.window(), Qt::Key_Space);
        QCOMPARE(scene.root->property("requests").toInt(), 1);
        QQuickItem *native = scene.item("toggleActivation");
        QVERIFY(native);
        QVERIFY(!native->property("checked").toBool());
        QVERIFY(!scene.item("toggle")->property("checked").toBool());
        scene.root->setProperty("stored", true);
        QVERIFY(native->property("checked").toBool());
        QVERIFY(scene.item("toggle")->property("checked").toBool());
        QTest::keyClick(scene.window(), Qt::Key_Space);
        QCOMPARE(scene.root->property("requests").toInt(), 2);
        QVERIFY(!scene.root->property("lastRequested").toBool());
        QVERIFY(scene.item("toggle")->property("checked").toBool());
        scene.root->setProperty("stored", false);
        QVERIFY(!native->property("checked").toBool());
        QVERIFY(!scene.item("toggle")->property("checked").toBool());
    }
    void keyboardFocusAndReturnAndCancelledPress_data()
    {
        QTest::addColumn<QString>("style");
        QTest::newRow("classic") << QStringLiteral("classic");
        QTest::newRow("eorzea") << QStringLiteral("eorzea");
        QTest::newRow("harendotes") << QStringLiteral("harendotes");
    }
    void keyboardFocusAndReturnAndCancelledPress()
    {
        QFETCH(QString, style);
        ToggleScene scene;
        QVERIFY2(scene.create(style), qPrintable(scene.errors));
        QVERIFY(scene.focusBefore());
        QTest::keyClick(scene.window(), Qt::Key_Tab);
        QVERIFY(scene.focusWithinToggle());
        auto *ring = scene.item("toggleFocusRing");
        QVERIFY(ring && ring->isVisible());
        QTest::keyPress(scene.window(), Qt::Key_Space);
        QVERIFY(scene.item("toggle")->property("pressed").toBool());
        scene.item("after")->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyRelease(scene.window(), Qt::Key_Space);
        QCOMPARE(scene.root->property("requests").toInt(), 0);
        QVERIFY(!scene.item("toggle")->property("pressed").toBool());
        QVERIFY(!ring->isVisible());
        QTest::keyClick(scene.window(), Qt::Key_Backtab, Qt::ShiftModifier);
        QVERIFY(scene.focusWithinToggle());
        QTest::keyClick(scene.window(), Qt::Key_Return);
        QCOMPARE(scene.root->property("requests").toInt(), 1);
        QVERIFY(scene.item("toggle")->property("checked").toBool());
        QTest::qWait(50);
        const QString evidence = qEnvironmentVariable("MR_DESKTOP_FIX_SCREENSHOTS");
        if (!evidence.isEmpty()) {
            QVERIFY(QDir().mkpath(evidence));
            QVERIFY(scene.window()->grabWindow().save(QDir(evidence).filePath(QStringLiteral("toggle-%1.png").arg(style))));
        }
    }
    void knobIsDrawnOnItsTrack_data()
    {
        QTest::addColumn<QString>("style");
        QTest::newRow("classic") << QStringLiteral("classic");
        QTest::newRow("eorzea") << QStringLiteral("eorzea");
        QTest::newRow("harendotes") << QStringLiteral("harendotes");
    }
    // The knob once took a colour mixed from text and was not drawn at all in the eorzea
    // style: the switch showed as an empty box. Off and on, it must stand out from its track.
    void knobIsDrawnOnItsTrack()
    {
        QFETCH(QString, style);
        ToggleScene scene;
        QVERIFY2(scene.create(style), qPrintable(scene.errors));
        auto *toggle = scene.item("toggle");
        auto *knob = scene.item("toggleKnob");
        QVERIFY(toggle && knob);
        for (const bool on : {false, true}) {
            toggle->setProperty("checked", on);
            QTRY_VERIFY(!toggle->property("moving").toBool());
            const QImage frame = scene.window()->grabWindow();
            const QPointF knobCentre = knob->mapToScene(QPointF(knob->width() / 2, knob->height() / 2));
            // The far end of the track, where the knob is not.
            const QPointF bare = toggle->mapToScene(
                QPointF(on ? (knob->width() / 2) + 2 : toggle->width() - (knob->width() / 2) - 2, toggle->height() / 2));
            const qreal scale = frame.devicePixelRatio();
            QVERIFY2(frame.pixelColor((knobCentre * scale).toPoint()) != frame.pixelColor((bare * scale).toPoint()),
                     qPrintable(QStringLiteral("%1, %2").arg(style, on ? QStringLiteral("on") : QStringLiteral("off"))));
        }
    }
    void disabledSwitchIsSkippedAndDoesNotActivate()
    {
        ToggleScene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        scene.item("toggle")->setEnabled(false);
        QVERIFY(scene.focusBefore());
        QTest::keyClick(scene.window(), Qt::Key_Tab);
        QVERIFY(scene.item("after")->hasActiveFocus());
        const auto point = scene.item("toggle")->mapToScene(QPointF(10, 10)).toPoint();
        QTest::mouseClick(scene.window(), Qt::LeftButton, Qt::NoModifier, point);
        QCOMPARE(scene.root->property("requests").toInt(), 0);
    }
    void mouseStillRequestsOneChange()
    {
        ToggleScene scene;
        QVERIFY2(scene.create(), qPrintable(scene.errors));
        QVERIFY(scene.focusBefore());
        const auto point = scene.item("toggle")->mapToScene(QPointF(10, 10)).toPoint();
        QTest::mouseClick(scene.window(), Qt::LeftButton, Qt::NoModifier, point);
        QCOMPARE(scene.root->property("requests").toInt(), 1);
        QVERIFY(scene.item("toggle")->property("checked").toBool());
    }
    void opacitySliderShowsKeyboardFocusAndRespondsToArrows()
    {
        mrtest::QmlComponentScene scene;
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QVERIFY2(scene.create(kFloatPanelQml, QStringLiteral("/FloatPanelProbe.qml")), qPrintable(scene.errors));
        auto *window = scene.window();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        auto *slider = mrtest::findVisualItem(window->contentItem(), QStringLiteral("floatingOpacitySlider"));
        QVERIFY(slider);
        auto *ring = mrtest::findVisualItem(slider, QStringLiteral("sliderRowFocusRing"));
        QVERIFY(ring);
        auto *before = slider->nextItemInFocusChain(false);
        QVERIFY(before && before != slider);
        before->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(slider->hasActiveFocus() && ring->isVisible());
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(scene.root->property("stored").toInt(), 51);
        QTest::keyClick(window, Qt::Key_Tab, Qt::ShiftModifier);
        QTRY_VERIFY(!slider->hasActiveFocus() && !ring->isVisible());
    }

    void anAbandonedSliderDragPutsTheValueBack_data()
    {
        QTest::addColumn<bool>("floatPanel");
        QTest::addColumn<QString>("way");
        for (const bool floatPanel : {false, true}) {
            for (const char *way : {"esc", "focus", "hide"})
                QTest::addRow("%s-%s", floatPanel ? "float-opacity" : "settings-row", way)
                    << floatPanel << QString::fromLatin1(way);
        }
    }
    /// Every slider that writes its setting live, SliderRow (UI 缩放, 语速, 音量) and the float's
    /// 背景不透明度, gives a drag up the same way (SliderDragCancel): Esc while the handle is held,
    /// the window losing the focus, or the control hidden while held puts the setting back to
    /// what the press found, and the moves after it change nothing (audit 2026-12-02, M-2).
    void anAbandonedSliderDragPutsTheValueBack()
    {
        QFETCH(bool, floatPanel);
        QFETCH(QString, way);
        mrtest::QmlComponentScene scene;
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QVERIFY2(scene.create(floatPanel ? kFloatPanelQml : kSliderRowQml, QStringLiteral("/SliderProbe.qml")),
                 qPrintable(scene.errors));
        auto *window = scene.window();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        auto *control = mrtest::findVisualItem(window->contentItem(), QStringLiteral("control"));
        auto *handle = mrtest::findVisualItem(window->contentItem(),
            floatPanel ? QStringLiteral("floatingOpacityHandle") : QStringLiteral("sliderRowHandle"));
        QVERIFY(control && handle);
        const auto stored = [&scene] { return scene.root->property("stored").toInt(); };
        QCOMPARE(stored(), 50);
        const QPoint start = handle->mapToScene(QPointF(handle->width() / 2, handle->height() / 2)).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
        for (int step = 1; step <= 8; ++step) {
            QTest::mouseMove(window, start + QPoint(6 * step, 0));
            QTest::qWait(5);
        }
        QTRY_VERIFY(stored() > 50);
        QQuickWindow other;
        if (way == QLatin1String("esc")) {
            QTest::keyClick(window, Qt::Key_Escape);
        } else if (way == QLatin1String("focus")) {
            other.resize(160, 100);
            other.show();
            other.requestActivate();
            QVERIFY(QTest::qWaitFor([window] { return !window->isActive(); }));
        } else {
            control->setVisible(false);
        }
        QCOMPARE(stored(), 50);
        QTest::mouseMove(window, start + QPoint(80, 0));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, start + QPoint(80, 0));
        QTest::qWait(30);
        QCOMPARE(stored(), 50);
        if (floatPanel && way == QLatin1String("esc")) {
            // The float's own Esc yielded to the held slider: the panel stayed open, and the
            // next Esc closes it as before.
            QCOMPARE(scene.root->property("panelClosed").toInt(), 0);
            QVERIFY(control->isVisible());
            QTest::keyClick(window, Qt::Key_Escape);
            QCOMPARE(scene.root->property("panelClosed").toInt(), 1);
        }
    }
    /// A module turned off in the float's 自定义 reads in quieter colours; nothing in its row is
    /// faded at rest (docs/ui-design.md §6.4: text at rest stays opaque).
    // Review 2026-12-16 (R2 #4): Space and the arrows change the theme, the language or the
    // scale on a segmented row or a slider that showed no focus at all.
    void segmentsAndSlidersShowTheKeyboardFocus()
    {
        mrtest::QmlComponentScene scene;
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 420; height: 200; visible: true
    Button { objectName: "before"; text: "Before"; focusPolicy: Qt.TabFocus }
    SegmentedControl { objectName: "segments"; x: 20; y: 50; width: 200; currentValue: 1
        options: [{ value: 1, label: "日" }, { value: 2, label: "周" }] }
    SliderRow { objectName: "slider"; x: 20; y: 110; width: 360; label: "缩放"; from: 0; to: 10; value: 5 }
})", QStringLiteral("/components/FocusRingProbe.qml")), qPrintable(scene.errors));
        auto *window = scene.window();
        QVERIFY(window);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        auto *before = scene.root->findChild<QQuickItem *>(QStringLiteral("before"));
        auto *segments = scene.root->findChild<QQuickItem *>(QStringLiteral("segments"));
        auto *slider = scene.root->findChild<QQuickItem *>(QStringLiteral("slider"));
        QVERIFY(before && segments && slider);
        auto *segmentRing = mrtest::findVisualItem(segments, QStringLiteral("segmentFocusRing"));
        auto *sliderRing = mrtest::findVisualItem(slider, QStringLiteral("sliderRowFocusRing"));
        QVERIFY(segmentRing && sliderRing);
        QVERIFY(!segmentRing->isVisible());
        before->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(segmentRing->isVisible());
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(sliderRing->isVisible());
        QVERIFY(!segmentRing->isVisible());
    }

    void aTurnedOffFloatModuleIsQuieterNotFaded()
    {
        mrtest::QmlComponentScene scene;
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
        QVERIFY2(scene.create(kFloatPanelQml, QStringLiteral("/FloatPanelProbe.qml")), qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        auto *content = scene.window()->contentItem();
        const auto item = [content](const char *name) {
            return mrtest::findVisualItem(content, QString::fromLatin1(name));
        };
        auto *panel = item("control");
        auto *onTitle = item("floatingModuleTitle_progress");
        auto *offTitle = item("floatingModuleTitle_jobs");
        auto *onIcon = item("floatingModuleIcon_progress");
        auto *offIcon = item("floatingModuleIcon_jobs");
        QVERIFY(panel && onTitle && offTitle && onIcon && offIcon);
        for (QQuickItem *at = offTitle; at && at != panel; at = at->parentItem())
            QVERIFY2(qFuzzyCompare(at->opacity(), 1.0), at->metaObject()->className());
        QVERIFY(qFuzzyCompare(offIcon->opacity(), 1.0));
        QVERIFY(offTitle->property("color").value<QColor>() != onTitle->property("color").value<QColor>());
        QVERIFY(offIcon->property("color").value<QColor>() != onIcon->property("color").value<QColor>());
    }
};
} // namespace
MR_DESKTOP_TEST_SUITE(ToggleSwitch)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    ToggleSwitchTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "ToggleSwitchTests.moc"
