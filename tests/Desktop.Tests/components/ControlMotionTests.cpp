#include "DesktopTestRunner.h"
#include "MotionSceneFixture.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "QmlRuntime.h"
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

#include <cmath>
#include <memory>
#include <utility>

namespace {
class ControlMotionTests final : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { mrtest::registerSourceQmlComponents(); }
    void pressedControlKeepsItsHitArea_data();
    void pressedControlKeepsItsHitArea();
    void reducedMotionSettlesSwitchKnob();
    void reducedMotionCompletesColourFeedback();
    void changedFigureRollsTowardsItsNewValue();
    void tickSwingsIntoAButtonThatConfirms();
    void tapBurstRunsOnlyWhileSeenAndMoving();
    void searchFieldOffersAClearButtonOnceItHoldsText();
    void busyIconTurnsOnceBeforeTheTick();
    void barGlidesToItsRatioAndGrowsInOnRequest();
    void resortedRowsSlideFromTheirOldPlaces();
    void neighboursLeanAwayFromTheDropLine();
    void haloAppliesItsChangeWithOrWithoutShaders();
    void dropdownClosesAtOnceAndRollsItsValue();
    void everyDropdownEntersOnTheThemeAndClosesAtOnce();
    void barsGlideOnlyWhileSeen();
    void statusPulseBreathesOnlyWhileAnimatedAndSeen();
    void longListOpensInTheSameTimeAsAShortOne();
    void singleChoicePlateGlidesAcrossRows();
    void hoverFadeRestsOnTheHoverColour_data();
    void hoverFadeRestsOnTheHoverColour();
};

void ControlMotionTests::pressedControlKeepsItsHitArea_data()
{
    QTest::addColumn<QByteArray>("control");
    QTest::addColumn<QByteArray>("signal");
    QTest::newRow("button") << QByteArray("AppButton { text: 'Action';") << QByteArray("clicked()");
    QTest::newRow("navigation") << QByteArray("NavItem { label: 'Page';") << QByteArray("clicked()");
    QTest::newRow("chip") << QByteArray("PickChip { text: 'Choice';") << QByteArray("picked()");
    QTest::newRow("surface") << QByteArray("PickSurface { accessibleName: 'Choice';") << QByteArray("picked()");
}

void ControlMotionTests::pressedControlKeepsItsHitArea()
{
    QFETCH(QByteArray, control);
    QFETCH(QByteArray, signal);
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    const QByteArray qml = "import QtQuick\nimport QtQuick.Window\nimport MentorRecorder\n"
        "Window { width: 320; height: 160; visible: true\n" + control
        + " objectName: 'control'; x: 30; y: 30; width: 160; height: 40 } }";
    QVERIFY2(scene.create(qml, QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *item = scene.root->findChild<QQuickItem *>(QStringLiteral("control"));
    QVERIFY(item);
    const auto methodIndex = item->metaObject()->indexOfSignal(signal.constData());
    QVERIFY(methodIndex >= 0);
    QSignalSpy actions(item, item->metaObject()->method(methodIndex));
    const QRectF original = item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
    const QPoint position = original.center().toPoint();
    QTest::mousePress(scene.window(), Qt::LeftButton, Qt::NoModifier, position);
    QTest::qWait(45);
    QCOMPARE(item->mapRectToScene(QRectF(0, 0, item->width(), item->height())), original);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    if (item->property("visualScale").isValid())
        QTRY_COMPARE_WITH_TIMEOUT(item->property("visualScale").toReal(), 1.0, 100);
    QCOMPARE(item->scale(), 1.0);
    QTest::mouseRelease(scene.window(), Qt::LeftButton, Qt::NoModifier, position);
    QCOMPARE(actions.count(), 1);
    item->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(scene.window(), Qt::Key_Space);
    QCOMPARE(actions.count(), 2);
}

void ControlMotionTests::reducedMotionSettlesSwitchKnob()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 200; height: 100; visible: true
    ToggleSwitch { objectName: "switch"; x: 30; y: 30 }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *control = scene.root->findChild<QQuickItem *>(QStringLiteral("switch"));
    auto *knob = scene.root->findChild<QQuickItem *>(QStringLiteral("toggleKnob"));
    auto *track = scene.root->findChild<QQuickItem *>(QStringLiteral("toggleTrack"));
    QVERIFY(control && knob && track);
    const QColor off = track->property("color").value<QColor>();
    // Card 04: the whole track tints (no ink spreading from the knob) ahead of the knob,
    // which is wider than at rest mid-way.
    control->setProperty("checked", true);
    QVERIFY(control->property("moving").toBool());
    QTest::qWait(90);
    QVERIFY(track->property("color").value<QColor>() != off);
    if (control->property("travel").toReal() < 1.0) {
        QVERIFY(control->property("fill").toReal() > control->property("travel").toReal());
        const qreal travel = control->property("travel").toReal();
        QCOMPARE(knob->width(), 16.0 + (16.0 * 0.32 * std::sin(3.14159265358979323846 * travel)));
    }
    QTRY_VERIFY_WITH_TIMEOUT(!control->property("moving").toBool(), 1000);
    QCOMPARE(knob->x(), control->width() - knob->width() - 2);
    QCOMPARE(knob->width(), 16.0);
    const QColor on = track->property("color").value<QColor>();
    QVERIFY(on != off);

    // Reduced motion mid-way: everything lands at once.
    control->setProperty("checked", false);
    QTest::qWait(45);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    QVERIFY(!control->property("moving").toBool());
    QCOMPARE(control->property("travel").toReal(), 0.0);
    QCOMPARE(knob->x(), 2.0);
    QCOMPARE(knob->width(), 16.0);
    QCOMPARE(track->property("color").value<QColor>(), off);
    control->setProperty("checked", true);
    QVERIFY(!control->property("moving").toBool());
    QCOMPARE(knob->x(), control->width() - knob->width() - 2);
    QCOMPARE(track->property("color").value<QColor>(), on);
}

void ControlMotionTests::reducedMotionCompletesColourFeedback()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 200; height: 100; visible: true
    PickSurface { objectName: "surface"; x: 20; y: 20; width: 160; height: 50
        property color selectedColour: Theme.accentMuted
    }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *surface = scene.root->findChild<QQuickItem *>(QStringLiteral("surface"));
    QVERIFY(surface);
    surface->setProperty("selected", true);
    QTest::qWait(30);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    QCOMPARE(surface->property("color").value<QColor>(), surface->property("selectedColour").value<QColor>());
}

// RollingNumber (StatCard, the achievement ring, the float's 累计进度): a changed figure rolls
// one line, up for a larger number and down for a smaller one; its `text` is the new value at
// once, and the first value and any change under reduced motion are simply there. A screen
// reader reads it as one text, its whole value, never the glyphs it draws one by one.
void ControlMotionTests::changedFigureRollsTowardsItsNewValue()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 240; height: 120; visible: true
    RollingNumber { id: figure; objectName: "figure"; x: 30; y: 30; text: "1,299"; font.pixelSize: 26 }
    // What assistive technology finds: the name of one StaticText, and how many drawn Texts it can reach.
    function spoken(unused) { return figure.Accessible.role === Accessible.StaticText ? figure.Accessible.name : "" }
    function exposedGlyphs(item) { const kids = (item || figure).children; let n = 0; for (let i = 0; i < kids.length; ++i)
        n += (kids[i] instanceof Text && !kids[i].Accessible.ignored ? 1 : 0) + exposedGlyphs(kids[i]); return n }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *figure = scene.root->findChild<QQuickItem *>(QStringLiteral("figure"));
    QVERIFY(figure);
    QVERIFY(!figure->property("rolling").toBool());
    QCOMPARE(figure->property("shown").toString(), QStringLiteral("1,299"));
    const qreal width = figure->implicitWidth();
    QVERIFY(width > 0 && figure->implicitHeight() > 0);

    const auto read = [&scene](const char *name) {
        QVariant result;
        QMetaObject::invokeMethod(scene.root.get(), name, Q_RETURN_ARG(QVariant, result), Q_ARG(QVariant, QVariant()));
        return result;
    };
    QCOMPARE(read("spoken").toString(), QStringLiteral("1,299"));
    QCOMPARE(read("exposedGlyphs").toInt(), 0);

    figure->setProperty("text", QStringLiteral("1,300"));
    QCOMPARE(figure->property("shown").toString(), QStringLiteral("1,300"));
    QVERIFY(figure->property("rolling").toBool());
    QCOMPARE(read("spoken").toString(), QStringLiteral("1,300"));
    QCOMPARE(read("exposedGlyphs").toInt(), 0);
    QCOMPARE(figure->property("direction").toInt(), 1);
    QTRY_VERIFY(!figure->property("rolling").toBool());
    QCOMPARE(figure->property("phase").toReal(), 1.0);
    // Tabular figures: the same number of digits takes the same room.
    QCOMPARE(figure->implicitWidth(), width);

    figure->setProperty("text", QStringLiteral("98"));
    QCOMPARE(figure->property("direction").toInt(), -1);
    QVERIFY(figure->property("rolling").toBool());
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    QVERIFY(!figure->property("rolling").toBool());
    QCOMPARE(figure->property("phase").toReal(), 1.0);
    // The row of characters is laid out again on the next polish.
    QTRY_VERIFY(figure->implicitWidth() < width);
    figure->setProperty("text", QStringLiteral("99"));
    QVERIFY(!figure->property("rolling").toBool());
    QCOMPARE(figure->property("shown").toString(), QStringLiteral("99"));
}


// 「复制」→「已复制」: the tick swings into the button. Any other icon change is simply there,
// and so is the tick under reduced motion.
void ControlMotionTests::tickSwingsIntoAButtonThatConfirms()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 240; height: 120; visible: true
    AppButton { objectName: "copy"; x: 30; y: 30; iconName: "copy"; text: "Copy" }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *button = scene.root->findChild<QQuickItem *>(QStringLiteral("copy"));
    QVERIFY(button);
    auto *motion = button->findChild<QObject *>(QStringLiteral("buttonConfirmMotion"));
    auto *icon = button->findChild<QQuickItem *>(QStringLiteral("buttonIcon"));
    QVERIFY(motion && icon);
    QVERIFY(!motion->property("running").toBool());
    QCOMPARE(icon->scale(), 1.0);

    button->setProperty("iconName", QStringLiteral("check"));
    QVERIFY(motion->property("running").toBool());
    QVERIFY(icon->scale() < 1.0);
    QTRY_VERIFY(!motion->property("running").toBool());
    QCOMPARE(icon->scale(), 1.0);
    button->setProperty("iconName", QStringLiteral("copy"));
    QVERIFY(!motion->property("running").toBool());

    button->setProperty("iconName", QStringLiteral("check"));
    QVERIFY(motion->property("running").toBool());
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    QVERIFY(!motion->property("running").toBool());
    QCOMPARE(icon->scale(), 1.0);
    button->setProperty("iconName", QStringLiteral("copy"));
    button->setProperty("iconName", QStringLiteral("check"));
    QVERIFY(!motion->property("running").toBool());
    QCOMPARE(icon->scale(), 1.0);
}

// The sparks around a like (TapBurst) fly once per burst, and never unseen or under reduced
// motion.
void ControlMotionTests::tapBurstRunsOnlyWhileSeenAndMoving()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 240; height: 120; visible: true
    TapBurst { objectName: "burst"; x: 30; y: 30; width: 40; height: 40 }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *burst = scene.root->findChild<QQuickItem *>(QStringLiteral("burst"));
    QVERIFY(burst);
    QVERIFY(!burst->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(burst, "burst"));
    QVERIFY(burst->property("running").toBool());
    QTRY_VERIFY(!burst->property("running").toBool());

    QVERIFY(QMetaObject::invokeMethod(burst, "burst"));
    burst->setVisible(false);
    QVERIFY(!burst->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(burst, "burst"));
    QVERIFY(!burst->property("running").toBool());
    burst->setVisible(true);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    QVERIFY(QMetaObject::invokeMethod(burst, "burst"));
    QVERIFY(!burst->property("running").toBool());
}

// A search box (StyledTextField.searchField): the clear button exists only while there is text,
// and clearing counts as an edit, so a field that stores what is typed stores the empty text.
void ControlMotionTests::searchFieldOffersAClearButtonOnceItHoldsText()
{
    mrtest::QmlComponentScene scene;
    scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 320; height: 120; visible: true
    property string stored: "seed"
    property int edits: 0
    StyledTextField { objectName: "search"; x: 20; y: 20; width: 240; searchField: true
        text: stored; onTextEdited: { stored = text; edits++ } }
    StyledTextField { objectName: "plain"; x: 20; y: 70; width: 240; text: "plain" }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *search = scene.root->findChild<QQuickItem *>(QStringLiteral("search"));
    auto *plain = scene.root->findChild<QQuickItem *>(QStringLiteral("plain"));
    QVERIFY(search && plain);
    auto *clear = search->findChild<QQuickItem *>(QStringLiteral("searchFieldClear"));
    auto *icon = search->findChild<QQuickItem *>(QStringLiteral("searchFieldIcon"));
    QVERIFY(clear && icon);
    QVERIFY(icon->isVisible());
    QVERIFY(clear->isVisible());
    // The text keeps clear of both the magnifier and the button.
    QVERIFY(search->property("leftPadding").toReal() >= icon->x() + icon->width());
    QVERIFY(search->width() - search->property("rightPadding").toReal() <= clear->x());
    // An ordinary field has neither.
    QVERIFY(!plain->findChild<QQuickItem *>(QStringLiteral("searchFieldIcon"))->isVisible());
    QVERIFY(!plain->findChild<QQuickItem *>(QStringLiteral("searchFieldClear"))->isVisible());
    QCOMPARE(plain->property("leftPadding").toReal(), 10.0);

    QTest::mouseClick(scene.window(), Qt::LeftButton, Qt::NoModifier,
                      clear->mapToScene(QPointF(clear->width() / 2, clear->height() / 2)).toPoint());
    QCOMPARE(search->property("text").toString(), QString());
    QCOMPARE(scene.root->property("stored").toString(), QString());
    QCOMPARE(scene.root->property("edits").toInt(), 1);
    QVERIFY(!clear->isVisible());
    QVERIFY(search->hasActiveFocus());
}

// A busy icon (AppButton.iconSpinning) turns; when the work ends it finishes its turn and rests
// at zero. However short the work - a refresh answered from a cache - the button keeps its busy
// look, greyed and taking no clicks, for at least 600 ms and until the turn is done, and a tick
// standing for the result comes after it (owner, 2026-12-08: 刷新时应当变灰后出现刷新的动效).
void ControlMotionTests::busyIconTurnsOnceBeforeTheTick()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 240; height: 120; visible: true
    AppButton { objectName: "sync"; x: 30; y: 30; iconName: "refresh-cw"; text: "Sync"
                property int clicks: 0; onClicked: ++clicks }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *button = scene.root->findChild<QQuickItem *>(QStringLiteral("sync"));
    QVERIFY(button);
    auto *spin = button->findChild<QObject *>(QStringLiteral("buttonIconSpin"));
    auto *icon = button->findChild<QQuickItem *>(QStringLiteral("buttonIcon"));
    QVERIFY(spin && icon);
    QVERIFY(!spin->property("running").toBool());
    const auto click = [&] {
        QTest::mouseClick(scene.window(), Qt::LeftButton, Qt::NoModifier,
                          button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint());
    };

    // Long work: it turns while the work lasts, then finishes the turn it is in.
    button->setProperty("iconSpinning", true);
    QVERIFY(spin->property("running").toBool());
    QTRY_VERIFY(icon->rotation() > 0);
    QTest::qWait(700);
    button->setProperty("iconSpinning", false);
    QVERIFY(!spin->property("running").toBool());
    QVERIFY(spin->property("settling").toBool());
    QVERIFY(button->property("busyShown").toBool());
    QTRY_VERIFY(!spin->property("settling").toBool());
    QCOMPARE(icon->rotation(), 0.0);
    QVERIFY(!button->property("busyShown").toBool());

    // Work over within a frame, its tick already set: the button stays greyed and turning, the
    // tick and a new click both wait.
    button->setProperty("iconSpinning", true);
    button->setProperty("iconSpinning", false);
    button->setProperty("iconName", QStringLiteral("check"));
    QVERIFY(button->property("busyShown").toBool());
    QVERIFY(!button->property("live").toBool());
    QCOMPARE(button->property("shownIconName").toString(), QStringLiteral("refresh-cw"));
    QTRY_VERIFY(icon->rotation() > 0);
    click();
    QCOMPARE(button->property("clicks").toInt(), 0);
    QTRY_VERIFY_WITH_TIMEOUT(!button->property("busyShown").toBool(), 4000);
    QCOMPARE(button->property("shownIconName").toString(), QStringLiteral("check"));
    QCOMPARE(icon->rotation(), 0.0);
    QVERIFY(button->property("live").toBool());
    click();
    QCOMPARE(button->property("clicks").toInt(), 1);

    // Without motion it neither turns nor settles, but still greys for a moment.
    button->setProperty("iconName", QStringLiteral("refresh-cw"));
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    button->setProperty("iconSpinning", true);
    QVERIFY(!spin->property("running").toBool());
    button->setProperty("iconSpinning", false);
    QVERIFY(!spin->property("settling").toBool());
    QVERIFY(button->property("busyShown").toBool());
    QTRY_VERIFY(!button->property("busyShown").toBool());
    QCOMPARE(icon->rotation(), 0.0);
}

// StatBar: a new ratio is glided to, and a bar asked to grow in starts from nothing; under reduced
// motion both are simply there.
void ControlMotionTests::barGlidesToItsRatioAndGrowsInOnRequest()
{
    for (const bool reduced : {false, true}) {
        mrtest::QmlComponentScene scene;
        // Set before the scene is built: growing in is decided as a bar is created.
        scene.engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), reduced);
        QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 320; height: 120; visible: true
    StatBar { objectName: "steady"; x: 20; y: 20; width: 200; ratio: 0.25 }
    StatBar { objectName: "rising"; x: 20; y: 50; width: 200; ratio: 0.5; growsIn: true; delay: 20 }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
        QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
        auto *steady = scene.root->findChild<QQuickItem *>(QStringLiteral("steady"));
        auto *rising = scene.root->findChild<QQuickItem *>(QStringLiteral("rising"));
        QVERIFY(steady && rising);
        QCOMPARE(steady->property("shownRatio").toReal(), 0.25);
        QCOMPARE(steady->property("grown").toReal(), 1.0);
        QCOMPARE(rising->property("growing").toBool(), !reduced);
        QTRY_VERIFY(!rising->property("growing").toBool());
        QCOMPARE(rising->property("grown").toReal(), 1.0);

        steady->setProperty("ratio", 0.75);
        if (reduced)
            QCOMPARE(steady->property("shownRatio").toReal(), 0.75);
        else
            QVERIFY(steady->property("shownRatio").toReal() < 0.75);
        QTRY_COMPARE(steady->property("shownRatio").toReal(), 0.75);
        // Out of range values stay inside the track.
        steady->setProperty("ratio", 3.0);
        QTRY_COMPARE(steady->property("shownRatio").toReal(), 1.0);
    }
}

// MotionReorder + MotionSlide (提醒与宏's list on a change of order): rows that keep their key
// start from where they stood and glide home; a row without a key, a new row and every row under
// reduced motion stay where they are.
void ControlMotionTests::resortedRowsSlideFromTheirOldPlaces()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { id: shell; width: 240; height: 240; visible: true
    property int moved: -1
    component Row: Rectangle {
        property string motionKey: ""
        readonly property alias motionSlide: slide
        width: 200; height: 30
        transform: MotionSlide { id: slide; animated: Theme.motion; duration: Theme.motionRoll }
    }
    Item { id: list; objectName: "list"; anchors.fill: parent
        Row { objectName: "a"; motionKey: "a"; y: 0 }
        Row { objectName: "b"; motionKey: "b"; y: 40 }
        Row { objectName: "head"; y: 80 }
        Row { objectName: "c"; motionKey: "c"; y: 120 }
    }
    MotionReorder { id: reorder; animated: Theme.motion; maxTravel: 60 }
    function capture() { reorder.capture(list.children, 0) }
    function play() { moved = reorder.play(list.children, 0) }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    const auto row = [&](const char *name) { return scene.root->findChild<QQuickItem *>(QLatin1String(name)); };
    const auto slide = [&](const char *name) { return row(name)->property("motionSlide").value<QObject *>(); };
    QVERIFY(row("a") && row("b") && row("c") && row("head"));

    QVERIFY(QMetaObject::invokeMethod(scene.root.get(), "capture"));
    row("a")->setY(40);
    row("b")->setY(0);
    row("c")->setY(200);
    row("head")->setY(120);
    QVERIFY(QMetaObject::invokeMethod(scene.root.get(), "play"));
    QCOMPARE(scene.root->property("moved").toInt(), 3);
    QCOMPARE(slide("a")->property("y").toReal(), -40.0);
    QCOMPARE(slide("b")->property("y").toReal(), 40.0);
    // Capped: it arrives from no further than maxTravel.
    QCOMPARE(slide("c")->property("y").toReal(), -60.0);
    QVERIFY(!slide("head")->property("running").toBool());
    QTRY_VERIFY(!slide("a")->property("running").toBool());
    QTRY_VERIFY(!slide("c")->property("running").toBool());
    QCOMPARE(slide("a")->property("y").toReal(), 0.0);
    QCOMPARE(slide("c")->property("y").toReal(), 0.0);

    // Nothing captured, nothing moves; and under reduced motion nothing moves either.
    QVERIFY(QMetaObject::invokeMethod(scene.root.get(), "play"));
    QCOMPARE(scene.root->property("moved").toInt(), 0);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    QVERIFY(QMetaObject::invokeMethod(scene.root.get(), "capture"));
    row("a")->setY(0);
    QVERIFY(QMetaObject::invokeMethod(scene.root.get(), "play"));
    QCOMPARE(scene.root->property("moved").toInt(), 0);
    QCOMPARE(slide("a")->property("y").toReal(), 0.0);
}

// MotionDragRipple + MotionRippleLean + MotionDropLine: the items on both sides of the drop
// line lean away from it, the nearest furthest (10, 7, 4.9 px) and first; the carried item
// never leans and is not counted; over its own slot, and under reduced motion, nothing leans.
void ControlMotionTests::neighboursLeanAwayFromTheDropLine()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { id: shell; width: 400; height: 120; visible: true
    MotionDragRipple { id: dropRipple; objectName: "ripple"; animated: Theme.motion; dragged: 0 }
    component Cell: Rectangle {
        property int place: 0
        readonly property alias lean: itemLean
        objectName: "item" + place
        x: 20 + place * 50; y: 20; width: 40; height: 40
        transform: MotionRippleLean { id: itemLean; group: dropRipple; index: place }
    }
    Cell { place: 0 } Cell { place: 1 } Cell { place: 2 } Cell { place: 3 } Cell { place: 4 } Cell { place: 5 }
    MotionDropLine { objectName: "line"; animated: Theme.motion; y: 20; length: 40
        position: 15 + dropRipple.gap * 50; shown: dropRipple.active }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *ripple = scene.root->findChild<QObject *>(QStringLiteral("ripple"));
    auto *line = scene.root->findChild<QQuickItem *>(QStringLiteral("line"));
    QVERIFY(ripple && line);
    const auto lean = [&](int index) {
        auto *item = scene.root->findChild<QQuickItem *>(QStringLiteral("item%1").arg(index));
        return item ? item->property("lean").value<QObject *>() : nullptr;
    };
    for (int index = 0; index < 6; ++index)
        QVERIFY(lean(index));
    QVERIFY(!line->isVisible());

    // The line before item 4: items 3, 2, 1 lean left, 4 and 5 lean right; 0 is being carried.
    ripple->setProperty("gap", 4);
    const QList<qreal> expected{0.0, -4.9, -7.0, -10.0, 10.0, 7.0};
    for (int index = 0; index < 6; ++index)
        QVERIFY(qAbs(lean(index)->property("target").toReal() - expected.at(index)) < 0.001);
    QTRY_VERIFY(line->isVisible());
    QTRY_VERIFY(qAbs(lean(3)->property("lean").toReal() + 10.0) < 0.001);
    QTRY_VERIFY(qAbs(lean(5)->property("lean").toReal() - 7.0) < 0.001);
    QCOMPARE(lean(0)->property("lean").toReal(), 0.0);

    // Over the carried item's own slot there is no line and everything springs home.
    ripple->setProperty("gap", 1);
    QVERIFY(!ripple->property("active").toBool());
    QTRY_COMPARE(lean(3)->property("lean").toReal(), 0.0);
    QTRY_VERIFY(!line->isVisible());

    // Reduced motion keeps only the line.
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    ripple->setProperty("gap", 4);
    QCOMPARE(lean(3)->property("lean").toReal(), 0.0);
    QVERIFY(line->isVisible());
}

// MotionShockwave.reveal(): the change always happens exactly once - at once where the halo
// cannot be drawn (the software renderer, reduced motion), after the capture where it can -
// and no frame is left behind.
void ControlMotionTests::haloAppliesItsChangeWithOrWithoutShaders()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { id: shell; width: 240; height: 160; visible: true
    property int changes: 0
    Rectangle { id: page; anchors.fill: parent; color: "white" }
    MotionShockwave { id: wave; objectName: "wave"; anchors.fill: page; source: page
        animated: Theme.motion; duration: 120 }
    function reveal() { wave.reveal(function() { shell.changes += 1 }, 20, 20) }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *wave = scene.root->findChild<QQuickItem *>(QStringLiteral("wave"));
    QVERIFY(wave);

    QVERIFY(QMetaObject::invokeMethod(scene.root.get(), "reveal"));
    if (!wave->property("supported").toBool()) {
        QCOMPARE(scene.root->property("changes").toInt(), 1);
        QCOMPARE(wave->property("playedCount").toInt(), 0);
    }
    QTRY_COMPARE(scene.root->property("changes").toInt(), 1);
    QTRY_VERIFY(!wave->property("running").toBool());
    QVERIFY(wave->property("frame").value<QObject *>() == nullptr);

    // Reduced motion: at once, and never a frame.
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    const int played = wave->property("playedCount").toInt();
    QVERIFY(QMetaObject::invokeMethod(scene.root.get(), "reveal"));
    QCOMPARE(scene.root->property("changes").toInt(), 2);
    QCOMPARE(wave->property("playedCount").toInt(), played);
    QVERIFY(!wave->property("running").toBool());
}

// ColorAnimation interpolates straight RGBA, and "transparent" is #00000000: a fade from it
// to the classic light fill (#f2f2f7) passes through half-opaque grey, so every sidebar
// item the pointer crosses flashes a dark plate. A control at rest must hold its hover
// colour at zero alpha, so the fade only ever changes alpha. Each control declares that
// colour as `hoverColor` (a classic ghost button hovers to accent-100, everything else to
// the fill).
void ControlMotionTests::hoverFadeRestsOnTheHoverColour_data()
{
    QTest::addColumn<QString>("style");
    QTest::addColumn<QString>("theme");
    for (const auto &style : {QStringLiteral("classic"), QStringLiteral("eorzea")}) {
        for (const auto &theme : {QStringLiteral("light"), QStringLiteral("dark")})
            QTest::newRow(qPrintable(style + QLatin1Char('-') + theme)) << style << theme;
    }
}

void ControlMotionTests::hoverFadeRestsOnTheHoverColour()
{
    QFETCH(QString, style);
    QFETCH(QString, theme);
    QuietBackend backend;
    mr::AppController controller{&backend, nullptr};
    controller.setThemeMode(theme);
    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("App"), &controller);
    engine.rootContext()->setContextProperty(QStringLiteral("ForceUiStyle"), style);
    engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
    QQmlComponent component(&engine);
    component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 400; height: 200; visible: true
    Column {
        NavItem { objectName: "nav"; width: 180; number: "01"; label: "nav" }
        AppButton { objectName: "ghost"; variant: "ghost"; text: "ghost" }
        AppButton { objectName: "primary"; variant: "primary"; text: "primary" }
    }
})", QUrl());
    const std::unique_ptr<QObject> root(component.create());
    QString errors;
    const auto componentErrors = component.errors();
    for (const auto &error : componentErrors)
        errors += error.toString() + QLatin1Char('\n');
    QVERIFY2(root, qPrintable(errors));

    for (const auto &name : {QStringLiteral("nav"), QStringLiteral("ghost")}) {
        const QObject *control = root->findChild<QObject *>(name);
        QVERIFY2(control, qPrintable(name));
        QVERIFY2(!control->property("hovered").toBool(), qPrintable(name));
        const QVariant hoverValue = control->property("hoverColor");
        QVERIFY2(hoverValue.isValid(), qPrintable(name + QStringLiteral(" declares no hoverColor")));
        const QColor hover = hoverValue.value<QColor>();
        QVERIFY2(hover.alpha() > 0, qPrintable(name));
        const auto *background = control->property("background").value<QObject *>();
        QVERIFY2(background, qPrintable(name));
        const QColor rest = background->property("color").value<QColor>();
        const QString detail = QStringLiteral("%1 rests on %2, hover is %3")
                                   .arg(name, rest.name(QColor::HexArgb), hover.name(QColor::HexArgb));
        QVERIFY2(rest.alpha() == 0, qPrintable(detail));
        QVERIFY2(rest.rgb() == hover.rgb(), qPrintable(detail));
    }

    // In eorzea the primary button's base sits under the gold gradient, which hides at
    // once when the style flips to classic; a base resting on transparent black then
    // fades up to the accent through black.
    const QObject *primary = root->findChild<QObject *>(QStringLiteral("primary"));
    QVERIFY(primary);
    const auto *primaryBackground = primary->property("background").value<QObject *>();
    QVERIFY(primaryBackground);
    const QColor primaryRest = primaryBackground->property("color").value<QColor>();
    QVERIFY2(primaryRest.rgba() != qRgba(0, 0, 0, 0),
             qPrintable(QStringLiteral("primary rests on %1").arg(primaryRest.name(QColor::HexArgb))));
}

} // namespace

// Card 32: a choice further down rolls the value up, and the chevron turns back. The list
// closes at once: a Popup still fading out takes every press inside its outline, so a click on
// what the list covered, straight after a choice, was lost (audit 2026-12-06, S3-3).
void ControlMotionTests::dropdownClosesAtOnceAndRollsItsValue()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 320; height: 320; visible: true
    property int taps: 0
    MouseArea { x: 20; y: 60; width: 160; height: 200; onClicked: taps += 1 }
    StyledComboBox { objectName: "box"; x: 20; y: 20; width: 160; model: ["Newest", "Popular", "Price"] }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *box = scene.root->findChild<QQuickItem *>(QStringLiteral("box"));
    auto *roll = scene.root->findChild<QQuickItem *>(QStringLiteral("comboValueRoll"));
    QVERIFY(box && roll);
    auto *popup = box->property("popup").value<QObject *>();
    auto *chevron = box->property("indicator").value<QQuickItem *>();
    QVERIFY(popup && chevron);
    QVERIFY(QMetaObject::invokeMethod(popup, "open"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QTRY_COMPARE(chevron->rotation(), 180.0);
    const QPoint underTheList(100, 110);
    box->setProperty("currentIndex", 1);
    QVERIFY(roll->property("rolling").toBool());
    QCOMPARE(roll->property("direction").toInt(), 1);
    QVERIFY(QMetaObject::invokeMethod(popup, "close"));
    QVERIFY(!popup->property("visible").toBool());
    QVERIFY(chevron->rotation() > 90.0);
    QTest::mouseClick(scene.window(), Qt::LeftButton, Qt::NoModifier, underTheList);
    QCOMPARE(scene.root->property("taps").toInt(), 1);
    QTRY_COMPARE(chevron->rotation(), 0.0);
    QTRY_VERIFY(!roll->property("rolling").toBool());
    QCOMPARE(roll->property("shown").toString(), QStringLiteral("Popular"));

    // Unseen (a hidden window), the chevron does not glide: it is at its angle at once.
    QObject *turn = nullptr;
    for (QObject *child : chevron->children())
        turn = child->inherits("QQuickBehavior") ? child : turn;
    QVERIFY(turn && turn->property("enabled").toBool());
    scene.window()->hide();
    QVERIFY(!turn->property("enabled").toBool());
    scene.window()->show();
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    QVERIFY(turn->property("enabled").toBool());

    // With reduced motion it opens in one step, and the value is simply there.
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    QVERIFY(QMetaObject::invokeMethod(popup, "open"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QVERIFY(QMetaObject::invokeMethod(popup, "close"));
    QVERIFY(!popup->property("visible").toBool());
    box->setProperty("currentIndex", 0);
    QVERIFY(!roll->property("rolling").toBool());
    QCOMPARE(roll->property("shown").toString(), QStringLiteral("Newest"));
}

// Every dropdown of the shared controls opens with the Theme's entrance and has no exit, so it
// is gone the moment it closes (audit 2026-12-06, S3-3).
void ControlMotionTests::everyDropdownEntersOnTheThemeAndClosesAtOnce()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 640; height: 480; visible: true
    readonly property int entrance: Theme.motionMedium
    StyledComboBox { objectName: "combo"; x: 20; y: 20; width: 120; model: ["One", "Two"] }
    ActionMenuButton { objectName: "actions"; x: 160; y: 20; text: "Insert"
        groups: [{ items: [{ key: "copy", icon: "copy", label: "Copy" }] }] }
    HistoryFilterButton { objectName: "filter"; x: 320; y: 20; text: "Filter" }
    DateField { objectName: "date"; x: 20; y: 200; width: 118 }
    TimeField { objectName: "time"; x: 320; y: 200; width: 140 }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    const auto item = [&](const char *name) { return scene.root->findChild<QQuickItem *>(QLatin1String(name)); };
    QVERIFY(item("combo") && item("actions") && item("filter") && item("date") && item("time"));
    const QList<std::pair<const char *, QObject *>> dropdowns{
        {"combo", item("combo")->property("popup").value<QObject *>()},
        {"actions", item("actions")->property("menu").value<QObject *>()},
        {"filter", item("filter")->property("menu").value<QObject *>()},
        {"date", item("date")->findChild<QObject *>(QStringLiteral("calendarPopup"))},
        {"time", item("time")->findChild<QObject *>(QStringLiteral("timePopup"))}};
    const int entrance = scene.root->property("entrance").toInt();
    QVERIFY(entrance > 0);
    for (const auto &[name, popup] : dropdowns) {
        QVERIFY2(popup, name);
        const auto *enter = popup->property("enter").value<QObject *>();
        QVERIFY2(enter && enter->property("duration").toInt() == entrance, name);
        QVERIFY2(!popup->property("exit").value<QObject *>(), name);
        QVERIFY(QMetaObject::invokeMethod(popup, "open"));
        QTRY_VERIFY2(popup->property("opened").toBool(), name);
        QVERIFY(QMetaObject::invokeMethod(popup, "close"));
        QVERIFY2(!popup->property("visible").toBool(), name);
        QVERIFY2(popup->property("enabled").toBool(), name);
    }
}

// The result bar and the float's bars glide to a new ratio while someone can see them; in a
// hidden window the new ratio is there at once (audit 2026-12-06, S3-3).
void ControlMotionTests::barsGlideOnlyWhileSeen()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 320; height: 120; visible: true
    StackedResultBar { objectName: "results"; x: 20; y: 20; width: 200
        buckets: [{ count: 1, color_token: "accent" }, { count: 1, color_token: "neutral500" }] }
    OverlayBar { objectName: "floatBar"; x: 20; y: 60; width: 200; ratio: 0.25 }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *results = scene.root->findChild<QQuickItem *>(QStringLiteral("results"));
    auto *bar = scene.root->findChild<QQuickItem *>(QStringLiteral("floatBar"));
    QVERIFY(results && bar);
    auto *segment = mrtest::findVisualItem(results, QStringLiteral("resultSegment"));
    auto *fill = mrtest::findVisualItem(bar, QStringLiteral("overlayBarFill"));
    QVERIFY(segment && fill);
    QCOMPARE(segment->property("share").toReal(), 0.5);
    QCOMPARE(fill->width(), 50.0);
    const auto change = [&](int first, qreal ratio) {
        results->setProperty("buckets", QVariantList{
            QVariantMap{{QStringLiteral("count"), first}, {QStringLiteral("color_token"), QStringLiteral("accent")}},
            QVariantMap{{QStringLiteral("count"), 1}, {QStringLiteral("color_token"), QStringLiteral("neutral500")}}});
        bar->setProperty("ratio", ratio);
    };

    change(3, 0.75);
    QVERIFY(segment->property("share").toReal() < 0.75);
    QVERIFY(fill->width() < 150.0);
    QTRY_COMPARE(segment->property("share").toReal(), 0.75);
    QTRY_COMPARE(fill->width(), 150.0);

    scene.window()->hide();
    change(1, 0.25);
    QCOMPARE(segment->property("share").toReal(), 0.5);
    QCOMPARE(fill->width(), 50.0);
}

// StatusPulse (StatusLed's pulsing LED, the calibration card's 「近」 step): the ring breathes
// while it is active, animated and seen. Reduced motion, a hidden window or `animated: false`
// stops it, and a stopped ring is gone and back at its resting size; no host has to fold the
// motion switch in (audit 2026-12-06, S1-1 / S3-2).
void ControlMotionTests::statusPulseBreathesOnlyWhileAnimatedAndSeen()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 200; height: 100; visible: true
    StatusLed { objectName: "led"; x: 30; y: 30; tone: "warn"; pulsing: true }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *led = scene.root->findChild<QQuickItem *>(QStringLiteral("led"));
    QVERIFY(led);
    auto *pulse = mrtest::findVisualItem(led, QStringLiteral("statusLedPulse"));
    QVERIFY(pulse);
    const auto atRest = [pulse] {
        return !pulse->property("running").toBool() && pulse->opacity() == 0.0 && pulse->scale() == 1.0;
    };
    QVERIFY(pulse->property("running").toBool());
    QTRY_VERIFY(pulse->scale() > 1.1);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    QVERIFY(atRest());
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY(pulse->property("running").toBool());
    QTRY_VERIFY(pulse->scale() > 1.1);
    scene.window()->hide();
    QVERIFY(atRest());
    scene.window()->show();
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    QVERIFY(pulse->property("running").toBool());
    QVERIFY(pulse->setProperty("animated", false));
    QVERIFY(atRest());
}

// However many rows a list shows, it opens in the same time (owner, 2026-12-02): the rows in
// view share the kit's span, so the last of them starts delay + span (40 + 120 ms) after the
// panel and every row has settled by totalDuration (340 ms), for three rows as for sixty.
void ControlMotionTests::longListOpensInTheSameTimeAsAShortOne()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 360; height: 480; visible: true
    StyledComboBox { objectName: "longBox"; x: 20; y: 20; width: 160
        model: Array.from({ length: 60 }, (unused, index) => "Option " + index) }
    StyledComboBox { objectName: "shortBox"; x: 220; y: 20; width: 120; model: ["One", "Two", "Three"] }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    const struct { const char *name; int minRows; int maxRows; } boxes[] = {
        {.name = "longBox", .minRows = 4, .maxRows = 12},
        {.name = "shortBox", .minRows = 3, .maxRows = 3},
    };
    for (const auto &entry : boxes) {
        auto *box = scene.root->findChild<QQuickItem *>(QLatin1String(entry.name));
        QVERIFY(box);
        auto *popup = box->property("popup").value<QObject *>();
        QVERIFY(popup);
        QVERIFY(QMetaObject::invokeMethod(popup, "open"));
        QTRY_VERIFY(box->property("rowsShown").toBool());
        const int rows = box->property("revealCount").toInt();
        QVERIFY2(rows >= entry.minRows && rows <= entry.maxRows, qPrintable(QString::number(rows)));
        auto *list = popup->property("contentItem").value<QQuickItem *>();
        QVERIFY(list);
        int latest = -1;
        int total = 0;
        for (int index = 0; index < list->property("count").toInt(); ++index) {
            QQuickItem *row = nullptr;
            QVERIFY(QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, index)));
            if (!row)
                continue;
            auto *reveal = row->property("contentItem").value<QQuickItem *>();
            QVERIFY(reveal);
            QCOMPARE(reveal->property("count").toInt(), rows);
            latest = qMax(latest, reveal->property("startDelay").toInt());
            total = reveal->property("totalDuration").toInt();
        }
        QCOMPARE(latest, 160);
        QCOMPARE(total, 340);
        QVERIFY(QMetaObject::invokeMethod(popup, "close"));
        QTRY_VERIFY(!popup->property("visible").toBool());
    }
}

// A single choice laid out in several rows (ChoiceGlide over a grid of PickSurface cards, as the
// record wizard's results and jobs): one plate glides from the chosen card to a card on another
// row and column, its leading edges first, so mid-way it is larger than a card both ways; it
// lands on the new card, and no card draws a chosen plate of its own. Without motion it lands at
// once (owner, 2026-12-02: 「保留高亮滑块的形变……推广到多排选一个」).
void ControlMotionTests::singleChoicePlateGlidesAcrossRows()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { id: shell; width: 320; height: 200; visible: true
    property int choice: 0
    Item { x: 20; y: 20; width: 220; height: cards.implicitHeight
        ChoiceGlide { id: cardGlide; objectName: "glide"; scope: cards }
        Grid { id: cards; columns: 3; spacing: 8
            Repeater { model: 6
                PickSurface { required property int index; objectName: "card" + index
                    width: 60; height: 40; glide: cardGlide; selected: shell.choice === index
                    onPicked: shell.choice = index }
            }
        }
    }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *glide = scene.root->findChild<QQuickItem *>(QStringLiteral("glide"));
    // The cards are Repeater delegates: reached through the visual tree, not QObject children.
    auto *first = mrtest::findVisualItem(scene.window()->contentItem(), QStringLiteral("card0"));
    auto *last = mrtest::findVisualItem(scene.window()->contentItem(), QStringLiteral("card5"));
    QVERIFY(glide && first && last);
    QTRY_VERIFY(glide->property("settled").toBool());
    QCOMPARE(QRectF(glide->x(), glide->y(), glide->width(), glide->height()), QRectF(0, 0, 60, 40));
    QCOMPARE(first->property("plateLevel").toReal(), 1.0);
    // The chosen card keeps its resting fill: the plate is the group's.
    QCOMPARE(first->property("color").value<QColor>(), first->property("restPlate").value<QColor>());

    // Down a row and two columns along: the plate travels diagonally.
    scene.root->setProperty("choice", 5);
    QTRY_VERIFY(glide->property("gliding").toBool());
    qreal widest = 0;
    qreal tallest = 0;
    for (int step = 0; step < 100 && glide->property("gliding").toBool(); ++step) {
        widest = qMax(widest, glide->width());
        tallest = qMax(tallest, glide->height());
        QTest::qWait(10);
    }
    QVERIFY2(widest > 60.5 && tallest > 40.5, qPrintable(QStringLiteral("%1 x %2").arg(widest).arg(tallest)));
    QVERIFY(!glide->property("gliding").toBool());
    QCOMPARE(QRectF(glide->x(), glide->y(), glide->width(), glide->height()), QRectF(136, 48, 60, 40));
    QCOMPARE(last->property("plateLevel").toReal(), 1.0);
    QCOMPARE(first->property("plateLevel").toReal(), 0.0);
    QCOMPARE(last->property("color").value<QColor>(), last->property("restPlate").value<QColor>());

    // Without motion it is on the new card in the same frame.
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    scene.root->setProperty("choice", 1);
    QVERIFY(!glide->property("gliding").toBool());
    QCOMPARE(QRectF(glide->x(), glide->y(), glide->width(), glide->height()), QRectF(68, 0, 60, 40));
    QTest::qWait(50);
    QVERIFY(!glide->property("gliding").toBool());
    QCOMPARE(glide->x(), 68.0);
}

MR_DESKTOP_TEST_SUITE(ControlMotion)
{
    // The hover test builds an AppController: never against the user's Collector, data
    // folder (TestCollectorGuard.h) or settings. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    ControlMotionTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "ControlMotionTests.moc"
