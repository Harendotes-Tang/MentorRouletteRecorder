// components/AppToolTip.qml and components/ElideTip.qml: when a tool tip shows. The first tip
// of a visit waits for the pointer to rest (a pointer crossing a toolbar opens nothing); once
// one has shown, a neighbour's tip shows at once, until no tip has been up for a moment. Text
// an ellipsis cut short shows in full in a tip; text that fits has none. Every tip is the
// application's bubble, and only a button with a tip carries one.
#include "DesktopTestRunner.h"
#include "MotionSceneFixture.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "AppController.h"
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTest>

#include <memory>

namespace {
class AppToolTipTests final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();

    void firstTipWaitsAndANeighbourShowsAtOnce();
    void onlyCutTextGetsATip();
    void guideTipIsTheApplicationBubble_data();
    void guideTipIsTheApplicationBubble();
    void onlyAButtonWithATipCarriesABubble();
    void noTipFallsBackToTheBasicBox();
};

void hover(QQuickWindow *window, const QQuickItem *item)
{
    // Qt drops a move to where the pointer already is.
    QTest::mouseMove(window, QPoint(2, 2));
    QTest::mouseMove(window, item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
}
} // namespace

void AppToolTipTests::initTestCase()
{
    QVERIFY(mrtest::registerSourceQmlComponents());
}

void AppToolTipTests::firstTipWaitsAndANeighbourShowsAtOnce()
{
    mrtest::QmlComponentScene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 420; height: 200; visible: true
    readonly property bool warm: Theme.tipsWarm
    readonly property int rest: Theme.tipRestDelay
    readonly property int cool: Theme.tipCoolDown
    AppButton { objectName: "first"; x: 40; y: 120; text: "One"; tip: "First tip" }
    AppButton { objectName: "second"; x: 160; y: 120; text: "Two"; tip: "Second tip" }
})", QStringLiteral("/components/ToolTipProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *first = scene.root->findChild<QQuickItem *>(QStringLiteral("first"));
    auto *second = scene.root->findChild<QQuickItem *>(QStringLiteral("second"));
    QVERIFY(first && second);
    QObject *firstTip = scene.root->findChild<QObject *>(QStringLiteral("firstTip"));
    QObject *secondTip = scene.root->findChild<QObject *>(QStringLiteral("secondTip"));
    QVERIFY(firstTip && secondTip);
    const int rest = scene.root->property("rest").toInt();
    QVERIFY(rest >= 300);

    // Cold: the tip keeps away while the pointer has not rested.
    QVERIFY(!scene.root->property("warm").toBool());
    QCOMPARE(firstTip->property("delay").toInt(), rest);
    QElapsedTimer waited;
    waited.start();
    hover(scene.window(), first);
    QTRY_VERIFY(first->property("hovered").toBool());
    QTest::qWait(rest / 3);
    QVERIFY(!firstTip->property("visible").toBool());
    QTRY_VERIFY(firstTip->property("visible").toBool());
    QVERIFY2(waited.elapsed() >= rest - 20, qPrintable(QString::number(waited.elapsed())));

    // Warm: the neighbour's tip needs no wait.
    QVERIFY(scene.root->property("warm").toBool());
    QCOMPARE(secondTip->property("delay").toInt(), 0);
    QTest::mouseMove(scene.window(), second->mapToScene(QPointF(second->width() / 2, second->height() / 2)).toPoint());
    QTRY_VERIFY(secondTip->property("visible").toBool());
    QTRY_VERIFY(!firstTip->property("visible").toBool());

    // A pressed button's tip goes and stays away while the pointer stays on it.
    const QPoint onSecond = second->mapToScene(QPointF(second->width() / 2, second->height() / 2)).toPoint();
    QTest::mouseClick(scene.window(), Qt::LeftButton, Qt::NoModifier, onSecond);
    QTRY_VERIFY(!secondTip->property("visible").toBool());
    QTest::qWait(60);
    QVERIFY(!secondTip->property("visible").toBool());

    // Away from every tip for the cool-down: the wait is back.
    QTest::mouseMove(scene.window(), QPoint(2, 2));
    QTRY_VERIFY(!scene.root->property("warm").toBool());
    QCOMPARE(firstTip->property("delay").toInt(), rest);
}

void AppToolTipTests::onlyCutTextGetsATip()
{
    mrtest::QmlComponentScene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Controls
import QtQuick.Window
import MentorRecorder
Window { width: 420; height: 200; visible: true
    Text { objectName: "cut"; x: 20; y: 120; width: 80; elide: Text.ElideRight
           text: "A duty name far too long for its column"; ElideTip { objectName: "cutTip" } }
    Text { objectName: "whole"; x: 220; y: 120; width: 160; elide: Text.ElideRight
           text: "Short"; ElideTip { objectName: "wholeTip" } }
})", QStringLiteral("/components/ToolTipProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *cut = scene.root->findChild<QQuickItem *>(QStringLiteral("cut"));
    auto *whole = scene.root->findChild<QQuickItem *>(QStringLiteral("whole"));
    auto *cutTip = scene.root->findChild<QQuickItem *>(QStringLiteral("cutTip"));
    auto *wholeTip = scene.root->findChild<QQuickItem *>(QStringLiteral("wholeTip"));
    QVERIFY(cut && whole && cutTip && wholeTip);
    QVERIFY(cutTip->property("cut").toBool());
    QVERIFY(!wholeTip->property("cut").toBool());
    const auto tipOf = [](const QQuickItem *helper) -> QObject * {
        const QObjectList children = helper->findChildren<QObject *>();
        for (QObject *child : children) {
            if (child->inherits("QQuickToolTip"))
                return child;
        }
        return nullptr;
    };

    hover(scene.window(), whole);
    QTest::qWait(80);
    QVERIFY(!tipOf(wholeTip));

    hover(scene.window(), cut);
    QTRY_VERIFY(tipOf(cutTip));
    QObject *tip = tipOf(cutTip);
    QTRY_VERIFY(tip->property("visible").toBool());
    QCOMPARE(tip->property("text").toString(), cut->property("text").toString());
    QTest::mouseMove(scene.window(), QPoint(2, 2));
    QTRY_VERIFY(!tipOf(cutTip));
}

// The 查看攻略 / 攻略目录 button's tip is the application's bubble (AppToolTip, the float's
// `.ov-tip`): themed fill, border and corners in both themes, not Qt's square white box with a
// black border, which stood out on the light dashboard (2026-11-27).
void AppToolTipTests::guideTipIsTheApplicationBubble_data()
{
    QTest::addColumn<QString>("theme");
    QTest::newRow("light") << QStringLiteral("light");
    QTest::newRow("dark") << QStringLiteral("dark");
}

void AppToolTipTests::guideTipIsTheApplicationBubble()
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
    const QList<QQmlError> componentErrors = component.errors();
    for (const auto &error : componentErrors)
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
void AppToolTipTests::onlyAButtonWithATipCarriesABubble()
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
        const QObjectList children = button->findChildren<QObject *>();
        for (QObject *child : children)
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
void AppToolTipTests::noTipFallsBackToTheBasicBox()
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

MR_DESKTOP_TEST_SUITE(AppToolTip)
{
    // The guide-tip test builds an AppController: never against the user's Collector, data
    // folder (TestCollectorGuard.h) or settings. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_CONTROLS_HOVER_ENABLED", "1");
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR", "C:/Windows/Fonts");
    QGuiApplication app(argc, argv);
    AppToolTipTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "AppToolTipTests.moc"
