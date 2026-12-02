// components/AppToolTip.qml and components/ElideTip.qml: when a tool tip shows. The first tip
// of a visit waits for the pointer to rest (a pointer crossing a toolbar opens nothing); once
// one has shown, a neighbour's tip shows at once, until no tip has been up for a moment. Text
// an ellipsis cut short shows in full in a tip; text that fits has none.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTest>

namespace {
class AppToolTipTests final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();

    void firstTipWaitsAndANeighbourShowsAtOnce();
    void onlyCutTextGetsATip();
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
        for (QObject *child : helper->findChildren<QObject *>()) {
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

MR_DESKTOP_TEST_SUITE(AppToolTip)
{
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
