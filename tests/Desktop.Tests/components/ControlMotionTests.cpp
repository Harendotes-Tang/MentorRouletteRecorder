#include "DesktopTestRunner.h"
#include "MotionSceneFixture.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include "QmlRuntime.h"
#include <QGuiApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

#include <cmath>
#include <memory>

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
    void busyIconFinishesItsTurnOrGivesWayToTheTick();
    void barGlidesToItsRatioAndGrowsInOnRequest();
    void resortedRowsSlideFromTheirOldPlaces();
    void neighboursLeanAwayFromTheDropLine();
    void haloAppliesItsChangeWithOrWithoutShaders();
    void dropdownLeavesDisabledAndRollsItsValue();
    void longListOpensInTheSameTimeAsAShortOne();
    void singleChoicePlateGlidesAcrossRows();
    void hoverFadeRestsOnTheHoverColour_data();
    void hoverFadeRestsOnTheHoverColour();
    void guideTipIsTheApplicationBubble_data();
    void guideTipIsTheApplicationBubble();
    void onlyAButtonWithATipCarriesABubble();
    void noTipFallsBackToTheBasicBox();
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
        QCOMPARE(knob->width(), 16.0 + 16.0 * 0.32 * std::sin(3.14159265358979323846 * travel));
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
// at zero, and an icon that becomes the tick stands still at once.
void ControlMotionTests::busyIconFinishesItsTurnOrGivesWayToTheTick()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 240; height: 120; visible: true
    AppButton { objectName: "sync"; x: 30; y: 30; iconName: "refresh-cw"; text: "Sync" }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *button = scene.root->findChild<QQuickItem *>(QStringLiteral("sync"));
    QVERIFY(button);
    auto *spin = button->findChild<QObject *>(QStringLiteral("buttonIconSpin"));
    auto *icon = button->findChild<QQuickItem *>(QStringLiteral("buttonIcon"));
    QVERIFY(spin && icon);
    QVERIFY(!spin->property("running").toBool());

    button->setProperty("iconSpinning", true);
    QVERIFY(spin->property("running").toBool());
    QTRY_VERIFY(icon->rotation() > 0);
    button->setProperty("iconSpinning", false);
    QVERIFY(!spin->property("running").toBool());
    QVERIFY(spin->property("settling").toBool());
    QTRY_VERIFY(!spin->property("settling").toBool());
    QCOMPARE(icon->rotation(), 0.0);

    button->setProperty("iconSpinning", true);
    QTRY_VERIFY(icon->rotation() > 0);
    button->setProperty("iconSpinning", false);
    button->setProperty("iconName", QStringLiteral("check"));
    QVERIFY(!spin->property("settling").toBool());
    QCOMPARE(icon->rotation(), 0.0);

    // Without motion it neither turns nor settles.
    button->setProperty("iconName", QStringLiteral("refresh-cw"));
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    button->setProperty("iconSpinning", true);
    QVERIFY(!spin->property("running").toBool());
    button->setProperty("iconSpinning", false);
    QVERIFY(!spin->property("settling").toBool());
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
    for (const auto &error : component.errors())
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

// The 查看攻略 / 攻略目录 button's tip is the application's bubble (AppToolTip, the float's
// `.ov-tip`): themed fill, border and corners in both themes, not Qt's square white box with a
// black border, which stood out on the light dashboard (2026-11-27).
void ControlMotionTests::guideTipIsTheApplicationBubble_data()
{
    QTest::addColumn<QString>("theme");
    QTest::newRow("light") << QStringLiteral("light");
    QTest::newRow("dark") << QStringLiteral("dark");
}

void ControlMotionTests::guideTipIsTheApplicationBubble()
{
    QFETCH(QString, theme);
    QuietBackend backend;
    mr::AppController controller{&backend, nullptr};
    controller.setThemeMode(theme);
    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("App"), &controller);
    engine.rootContext()->setContextProperty(QStringLiteral("ForceUiStyle"), QStringLiteral("classic"));
    engine.rootContext()->setContextProperty(QStringLiteral("ReduceMotion"), true);
    QQmlComponent component(&engine);
    component.setData(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 480; height: 240; visible: true
    readonly property color surface: Theme.surface
    readonly property color border: Theme.border
    readonly property color ink: Theme.textPrimary
    readonly property int radius: Theme.radiusS
    DutyGuideButton { objectName: "dashboardDutyGuide"; x: 180; y: 120; compact: true; showSource: false }
})", QUrl());
    const std::unique_ptr<QObject> root(component.create());
    QString errors;
    for (const auto &error : component.errors())
        errors += error.toString() + QLatin1Char('\n');
    QVERIFY2(root, qPrintable(errors));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    auto *button = root->findChild<QQuickItem *>(QStringLiteral("dashboardDutyGuide"));
    QVERIFY(button);
    QObject *tip = root->findChild<QObject *>(QStringLiteral("dashboardDutyGuideTip"));
    QVERIFY(tip);
    QVERIFY(!tip->property("visible").toBool());

    // Qt drops a move to where the pointer already is (the previous row left it there).
    QTest::mouseMove(window, QPoint(5, 5));
    QTest::mouseMove(window, button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint());
    QTRY_VERIFY(button->property("hovered").toBool());
    QTRY_VERIFY(tip->property("opened").toBool());
    QCOMPARE(tip->property("text").toString(), QString::fromUtf8("在浏览器打开「新大陆见闻录」的攻略目录"));

    const auto *bubble = tip->property("background").value<QObject *>();
    auto *label = tip->property("contentItem").value<QObject *>();
    QVERIFY(bubble && label);
    QCOMPARE(bubble->property("color").value<QColor>(), root->property("surface").value<QColor>());
    QCOMPARE(bubble->property("radius").toReal(), root->property("radius").toReal());
    QCOMPARE(bubble->property("border").value<QObject *>()->property("color").value<QColor>(),
             root->property("border").value<QColor>());
    QCOMPARE(label->property("color").value<QColor>(), root->property("ink").value<QColor>());
    // The surface follows the theme: a pale bubble in light, a dark one in dark.
    const int lightness = root->property("surface").value<QColor>().lightness();
    QVERIFY2(theme == QLatin1String("light") ? lightness > 200 : lightness < 80, qPrintable(QString::number(lightness)));
    // Drawn in the window, above the button, so a screenshot of the page shows it.
    auto *tipItem = qobject_cast<QQuickItem *>(label)->parentItem();
    QVERIFY(tipItem);
    QCOMPARE(tipItem->window(), window);
    QVERIFY(tipItem->mapToScene(QPointF(0, tipItem->height())).y() <= button->mapToScene(QPointF(0, 0)).y());
}

// AppButton's `tip` is the bubble of a button: it shows while the pointer rests on the
// button, as plain text, named <objectName>Tip. Most buttons have none and carry none, so
// a page of buttons does not build a popup for each (2026-11-27).
void ControlMotionTests::onlyAButtonWithATipCarriesABubble()
{
    mrtest::QmlComponentScene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 360; height: 200; visible: true
    AppButton { objectName: "plain"; x: 20; y: 130; text: "Plain" }
    AppButton { objectName: "tipped"; x: 200; y: 130; text: "Tipped"; tip: "<b>Ctrl + S</b>" }
})", QStringLiteral("/components/ControlMotionProbe.qml")), qPrintable(scene.errors));
    auto *window = scene.window();
    QVERIFY(QTest::qWaitForWindowExposed(window));
    auto *plain = scene.root->findChild<QQuickItem *>(QStringLiteral("plain"));
    auto *tipped = scene.root->findChild<QQuickItem *>(QStringLiteral("tipped"));
    QVERIFY(plain && tipped);
    const auto bubblesOf = [](const QObject *button) {
        QObjectList bubbles;
        for (QObject *child : button->findChildren<QObject *>())
            if (child->inherits("QQuickToolTip"))
                bubbles.append(child);
        return bubbles;
    };
    QVERIFY(bubblesOf(plain).isEmpty());
    QCOMPARE(bubblesOf(tipped).size(), 1);
    QObject *tip = tipped->findChild<QObject *>(QStringLiteral("tippedTip"));
    QVERIFY(tip);
    QVERIFY(!tip->property("visible").toBool());

    QTest::mouseMove(window, QPoint(5, 5));
    QTest::mouseMove(window, tipped->mapToScene(QPointF(tipped->width() / 2, tipped->height() / 2)).toPoint());
    QTRY_VERIFY(tip->property("opened").toBool());
    auto *label = tip->property("contentItem").value<QQuickItem *>();
    QVERIFY(label);
    QCOMPARE(label->property("text").toString(), QStringLiteral("<b>Ctrl + S</b>"));
    const auto format = label->metaObject()->property(label->metaObject()->indexOfProperty("textFormat"));
    QCOMPARE(label->property("textFormat").toInt(), format.enumerator().keyToValue("PlainText"));
    // Placed against the button, not the corner of the window.
    const QRectF bubble = label->parentItem()->mapRectToScene(
        QRectF(0, 0, label->parentItem()->width(), label->parentItem()->height()));
    const QRectF face = tipped->mapRectToScene(QRectF(0, 0, tipped->width(), tipped->height()));
    QVERIFY2(bubble.bottom() <= face.top() && qAbs(bubble.center().x() - face.center().x()) < 2,
             qPrintable(QStringLiteral("bubble %1,%2 %3x%4").arg(bubble.x()).arg(bubble.y())
                            .arg(bubble.width()).arg(bubble.height())));
    QTest::mouseMove(window, QPoint(5, 5));
    QTRY_VERIFY(!tip->property("visible").toBool());

    // A tip given later brings its bubble; one taken away takes it along.
    plain->setProperty("tip", QStringLiteral("Later"));
    QCOMPARE(bubblesOf(plain).size(), 1);
    QVERIFY(plain->findChild<QObject *>(QStringLiteral("plainTip")));
    tipped->setProperty("tip", QString());
    QTRY_VERIFY(bubblesOf(tipped).isEmpty());
}

// Qt's attached ToolTip and a bare ToolTip { } are the Basic style's square box with a black
// border, in both themes. Every tip is the application's bubble - AppToolTip, AppButton's
// `tip`, or the float's OverlayToolTip built on it - and only AppToolTip derives from ToolTip.
void ControlMotionTests::noTipFallsBackToTheBasicBox()
{
    static const QRegularExpression attached(QStringLiteral("\\bToolTip\\s*\\."));
    static const QRegularExpression bare(QStringLiteral("(^|[^A-Za-z0-9_])(ToolTip|PlainToolTip)\\s*\\{"));
    const QDir qmlRoot(QString::fromUtf8(MR_DESKTOP_QML_DIR));
    QDirIterator files(qmlRoot.path(), {QStringLiteral("*.qml")}, QDir::Files, QDirIterator::Subdirectories);
    int read = 0;
    QStringList found;
    while (files.hasNext()) {
        QFile file(files.next());
        QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(file.fileName()));
        const QString relative = qmlRoot.relativeFilePath(file.fileName());
        const QStringList lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
        ++read;
        for (qsizetype i = 0; i < lines.size(); ++i) {
            const QString code = lines.at(i).section(QStringLiteral("//"), 0, 0);
            if (attached.match(code).hasMatch()
                || (bare.match(code).hasMatch() && relative != QLatin1String("components/AppToolTip.qml")))
                found.append(QStringLiteral("%1:%2: %3").arg(relative).arg(i + 1).arg(lines.at(i).trimmed()));
        }
    }
    // Every page, dialog and component, not an empty or wrong directory.
    QVERIFY2(read >= 80, qPrintable(QString::number(read)));
    QVERIFY2(found.isEmpty(), qUtf8Printable(found.join(QLatin1Char('\n'))));
}

} // namespace

void ControlMotionTests::dropdownLeavesDisabledAndRollsItsValue()
{
    mrtest::QmlComponentScene scene;
    auto *runtime = mr::QmlRuntime::forEngine(&scene.engine);
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 320; height: 320; visible: true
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
    QVERIFY(popup->property("enabled").toBool());
    // Card 32: a choice further down rolls the value up; the list leaves disabled while the
    // chevron already turns back.
    box->setProperty("currentIndex", 1);
    QVERIFY(roll->property("rolling").toBool());
    QCOMPARE(roll->property("direction").toInt(), 1);
    QVERIFY(QMetaObject::invokeMethod(popup, "close"));
    QTRY_VERIFY(!popup->property("enabled").toBool());
    QVERIFY(popup->property("visible").toBool());
    QTRY_VERIFY(chevron->rotation() < 180.0);
    QTRY_VERIFY(!popup->property("visible").toBool());
    QTRY_VERIFY(!roll->property("rolling").toBool());
    QCOMPARE(roll->property("shown").toString(), QStringLiteral("Popular"));
    // Reopened it takes input again; with reduced motion it goes in one step and stays enabled.
    QVERIFY(QMetaObject::invokeMethod(popup, "open"));
    QTRY_VERIFY(popup->property("enabled").toBool());
    QTRY_VERIFY(popup->property("opened").toBool());
    runtime->setValue(mr::QmlRuntime::Field::ReduceMotion, true);
    QVERIFY(QMetaObject::invokeMethod(popup, "close"));
    QVERIFY(!popup->property("visible").toBool());
    QVERIFY(popup->property("enabled").toBool());
    box->setProperty("currentIndex", 0);
    QVERIFY(!roll->property("rolling").toBool());
    QCOMPARE(roll->property("shown").toString(), QStringLiteral("Newest"));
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
        {"longBox", 4, 12},
        {"shortBox", 3, 3},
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
