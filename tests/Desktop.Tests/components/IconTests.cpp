// Button icons (components/Lucide.js, docs/third-party-licenses.md section 3.4):
// the JavaScript library turns a bundled Lucide icon and a colour into a data:
// URL, and AppButton draws that beside its label in the label's own colour.
//
// Real QML from src/Desktop/qml, loaded from source the way MotionTests does.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include <QGuiApplication>
#include <QImage>
#include <QPair>
#include <QPointer>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>
#include <QUrl>

namespace {

/// One engine, one root object created from inline QML placed inside the
/// components directory so `import "Lucide.js"` resolves like AppButton's does.
struct Scene : mrtest::QmlComponentScene
{
    bool create(const QByteArray &qml)
    {
        return QmlComponentScene::create(qml, QStringLiteral("/components/IconProbe.qml"));
    }
};

QQuickItem *childNamed(QObject *root, const QString &name)
{
    return root->findChild<QQuickItem *>(name);
}

/// The SVG text of a Lucide data: URL.
QString svgOf(const QString &dataUrl)
{
    return QUrl::fromPercentEncoding(dataUrl.mid(dataUrl.indexOf(u',') + 1).toUtf8());
}

using mrtest::findVisualItem;

} // namespace

namespace {
class IconTests final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();

    void library_buildsADataUrlOnlyForBundledIcons();
    void library_writesTranslucentColoursAsStrokeOpacity();
    void appButton_drawsTheIconInTheLabelColour();
    void appButton_withoutAnIconIsTheOldTextButton();
    void appButton_drawsATrailingIconAfterTheLabel();
    void appButton_ignoresAnUnknownIconName();
    void navItem_showsThePageIconInsteadOfTheNumber();
    void eorzeaStatesAreColouredNotFaded();
    void noteImages_keyboardActions_data();
    void noteImages_keyboardActions();
    void hourglass_drawsTheSandWhereItIs();
};

/// Dark pixels in the upper and the lower half of \a image.
QPair<int, int> darkHalves(const QImage &image)
{
    int upper = 0;
    int lower = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (qGray(image.pixel(x, y)) < 128) (y < image.height() / 2 ? upper : lower) += 1;
    return {upper, lower};
}
} // namespace

void IconTests::initTestCase()
{
    // OverlayHourglass: QmlRuntimeTestRegistration.cpp registers every /overlay type at start-up.
    QVERIFY(mrtest::registerSourceQmlComponents());
}

// Audit 2026-11-10 L3-1: the float's hourglass animated a `sand` value that nothing
// drew. Full upper bulb, then full lower bulb: the dark pixels move from top to bottom.
void IconTests::hourglass_drawsTheSandWhereItIs()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window {
    width: 64; height: 64; visible: true; color: "white"
    OverlayHourglass { objectName: "hourglass"; anchors.centerIn: parent; size: 48; color: "black" }
})"), qPrintable(scene.errors));
    QQuickWindow *window = scene.window();
    QVERIFY(window);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QObject *hourglass = scene.root->findChild<QObject *>(QStringLiteral("hourglass"));
    QVERIFY(hourglass);

    // Positive: the sand sits in the upper bulb; negative: in the lower one.
    const auto upperMinusLower = [window] {
        const auto halves = darkHalves(window->grabWindow());
        return halves.first - halves.second;
    };
    hourglass->setProperty("sand", 0.0);
    QTRY_VERIFY_WITH_TIMEOUT(upperMinusLower() > 40, 5000);
    hourglass->setProperty("sand", 1.0);
    QTRY_VERIFY_WITH_TIMEOUT(upperMinusLower() < -40, 5000);
}

void IconTests::library_buildsADataUrlOnlyForBundledIcons()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import "Lucide.js" as Lucide
QtObject {
    readonly property string plus: Lucide.source("plus", "#ffffff")
    readonly property string unknown: Lucide.source("no-such-icon", "#ffffff")
    readonly property string traversal: Lucide.source("../fonts/OFL", "#ffffff")
    readonly property bool hasPlus: Lucide.has("plus")
    readonly property bool hasProto: Lucide.has("constructor")
    readonly property int count: Object.keys(Lucide.icons).length
    readonly property string version: Lucide.version
})"), qPrintable(scene.errors));

    const QString plus = scene.root->property("plus").toString();
    QVERIFY2(plus.startsWith(QStringLiteral("data:image/svg+xml;utf8,")), qPrintable(plus));
    const QString svg = svgOf(plus);
    QVERIFY2(svg.contains(QStringLiteral("stroke=\"#ffffff\"")), qPrintable(svg));
    QVERIFY2(svg.contains(QStringLiteral("<path d=\"M5 12h14\"/>")), qPrintable(svg));
    QVERIFY2(!svg.contains(QStringLiteral("currentColor")), qPrintable(svg));
    QVERIFY2(!svg.contains(QStringLiteral("stroke-opacity")), qPrintable(svg));

    QCOMPARE(scene.root->property("unknown").toString(), QString());
    QCOMPARE(scene.root->property("traversal").toString(), QString());
    QVERIFY(scene.root->property("hasPlus").toBool());
    // Object.prototype members are not icons.
    QVERIFY(!scene.root->property("hasProto").toBool());
    QVERIFY(scene.root->property("count").toInt() >= 9);
    QVERIFY(!scene.root->property("version").toString().isEmpty());
}

void IconTests::library_writesTranslucentColoursAsStrokeOpacity()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import "Lucide.js" as Lucide
QtObject {
    // A QML color, not a string: the way AppButton hands its foreground over.
    readonly property color translucent: Qt.rgba(1, 0, 0, 0.5)
    readonly property string source: Lucide.source("x", translucent)
})"), qPrintable(scene.errors));
    const QString svg = svgOf(scene.root->property("source").toString());
    QVERIFY2(svg.contains(QStringLiteral("stroke=\"#ff0000\"")), qPrintable(svg));
    QVERIFY2(svg.contains(QStringLiteral("stroke-opacity=\"0.502\"")), qPrintable(svg));
    // Never a nine-digit colour the SVG renderer would not understand.
    QVERIFY2(!svg.contains(QStringLiteral("#80ff0000")), qPrintable(svg));
}

void IconTests::appButton_drawsTheIconInTheLabelColour()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import MentorRecorder
Item {
    width: 400; height: 200
    AppButton { id: primary; objectName: "primary"; text: "新增记录"; iconName: "plus"; variant: "primary" }
    AppButton { id: plain; objectName: "plain"; text: "下一页"; iconName: "chevron-right"; iconAfterText: true; y: 60 }
})"), qPrintable(scene.errors));

    for (const char *name : {"primary", "plain"}) {
        QQuickItem *button = childNamed(scene.root.get(), QString::fromLatin1(name));
        QVERIFY2(button, name);
        QVERIFY(button->property("hasIcon").toBool());
        QQuickItem *icon = button->findChild<QQuickItem *>(QStringLiteral("buttonIcon"));
        QQuickItem *label = button->findChild<QQuickItem *>(QStringLiteral("buttonLabel"));
        QVERIFY2(icon && label, name);
        QVERIFY(icon->isVisible());
        QCOMPARE(icon->width(), 14.0);

        // The icon really loads (data: URL through the image pipeline)...
        QTRY_COMPARE_WITH_TIMEOUT(icon->property("status").toInt(), 1 /* Image.Ready */, 5000);
        QVERIFY(icon->property("sourceSize").toSize().width() >= 14);

        // ...and its stroke is the label's colour.
        const QColor foreground = label->property("color").value<QColor>();
        const QString svg = svgOf(icon->property("source").toUrl().toString());
        QVERIFY2(svg.contains(QStringLiteral("stroke=\"") + foreground.name(QColor::HexRgb) + u'"'),
                 qPrintable(QString::fromLatin1(name) + u' ' + svg));

        // The button is wide enough for both, with the gap between them.
        QVERIFY(button->implicitWidth() >= icon->width() + 6 + label->implicitWidth() + 28);
    }

    // The primary button is white-on-accent in every style; the icon follows.
    QQuickItem *primary = childNamed(scene.root.get(), QStringLiteral("primary"));
    QQuickItem *primaryIcon = primary->findChild<QQuickItem *>(QStringLiteral("buttonIcon"));
    QVERIFY(primaryIcon->property("source").toUrl().toString().contains(QStringLiteral("%23ffffff")));

    // iconAfterText: the icon's x is to the right of the label's.
    QQuickItem *plain = childNamed(scene.root.get(), QStringLiteral("plain"));
    QQuickItem *plainIcon = plain->findChild<QQuickItem *>(QStringLiteral("buttonIcon"));
    QQuickItem *plainLabel = plain->findChild<QQuickItem *>(QStringLiteral("buttonLabel"));
    QTRY_VERIFY(plainIcon->x() > plainLabel->x());
    QQuickItem *primaryLabel = primary->findChild<QQuickItem *>(QStringLiteral("buttonLabel"));
    QTRY_VERIFY(primaryIcon->x() < primaryLabel->x());
}

void IconTests::appButton_withoutAnIconIsTheOldTextButton()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import MentorRecorder
AppButton { text: "导出 CSV" })"), qPrintable(scene.errors));
    QQuickItem *button = qobject_cast<QQuickItem *>(scene.root.get());
    QVERIFY(button);
    QVERIFY(!button->property("hasIcon").toBool());
    QQuickItem *icon = button->findChild<QQuickItem *>(QStringLiteral("buttonIcon"));
    QQuickItem *label = button->findChild<QQuickItem *>(QStringLiteral("buttonLabel"));
    QVERIFY(icon && label);
    QVERIFY(!icon->isVisible());
    QCOMPARE(icon->property("source").toUrl(), QUrl());
    QVERIFY(label->isVisible());
    // Same width rule as before: text plus 28 px, at least 80.
    QCOMPARE(button->implicitWidth(), std::max(80.0, label->implicitWidth() + 28));
}

// 「攻略目录 ↗」 drew its arrow as text (owner, 2026-11-26): a link that has its own icon puts
// the external-link icon after the label, and a menu button its chevron, the same way.
void IconTests::appButton_drawsATrailingIconAfterTheLabel()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import MentorRecorder
Item {
    width: 400; height: 120
    AppButton { objectName: "link"; text: "攻略目录"; iconName: "book-open-text"; trailingIconName: "external-link" }
    AppButton { objectName: "plain"; text: "攻略目录"; iconName: "book-open-text"; trailingIconName: "no-such-icon"; y: 60 }
})"), qPrintable(scene.errors));
    QQuickItem *link = childNamed(scene.root.get(), QStringLiteral("link"));
    QQuickItem *plain = childNamed(scene.root.get(), QStringLiteral("plain"));
    QVERIFY(link && plain);
    QQuickItem *icon = link->findChild<QQuickItem *>(QStringLiteral("buttonIcon"));
    QQuickItem *label = link->findChild<QQuickItem *>(QStringLiteral("buttonLabel"));
    QQuickItem *trailing = link->findChild<QQuickItem *>(QStringLiteral("buttonTrailingIcon"));
    QVERIFY(icon && label && trailing);
    QVERIFY(icon->isVisible() && trailing->isVisible());
    QCOMPARE(trailing->width(), 14.0);
    QTRY_COMPARE_WITH_TIMEOUT(trailing->property("status").toInt(), 1 /* Image.Ready */, 5000);
    const QString svg = svgOf(trailing->property("source").toUrl().toString());
    QVERIFY2(svg.contains(QStringLiteral("stroke=\"") + label->property("color").value<QColor>().name(QColor::HexRgb) + u'"'),
             qPrintable(svg));
    // Leading icon, label, trailing icon, left to right, with a 6 px gap before the trailing one.
    QTRY_VERIFY(icon->x() < label->x());
    QTRY_COMPARE(trailing->x(), label->x() + label->width() + 6);
    // An unknown trailing icon takes no room.
    QVERIFY(!plain->findChild<QQuickItem *>(QStringLiteral("buttonTrailingIcon"))->isVisible());
    QCOMPARE(link->implicitWidth(), plain->implicitWidth() + 14 + 6);
}

void IconTests::appButton_ignoresAnUnknownIconName()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import MentorRecorder
AppButton { text: "清除"; iconName: "no-such-icon" })"), qPrintable(scene.errors));
    QQuickItem *button = qobject_cast<QQuickItem *>(scene.root.get());
    QVERIFY(button);
    QVERIFY(!button->property("hasIcon").toBool());
    QQuickItem *icon = button->findChild<QQuickItem *>(QStringLiteral("buttonIcon"));
    QVERIFY(icon);
    QVERIFY(!icon->isVisible());
    QCOMPARE(icon->property("source").toUrl(), QUrl());
}

void IconTests::navItem_showsThePageIconInsteadOfTheNumber()
{
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import MentorRecorder
Item {
    width: 200; height: 120
    NavItem { objectName: "withIcon"; width: 180; iconName: "history"; number: "02"; label: "历史记录"; current: true }
    NavItem { objectName: "numbered"; width: 180; y: 50; number: "07"; label: "对照核对" }
})"), qPrintable(scene.errors));

    QQuickItem *withIcon = childNamed(scene.root.get(), QStringLiteral("withIcon"));
    QVERIFY(withIcon);
    QVERIFY(withIcon->property("hasIcon").toBool());
    QQuickItem *icon = withIcon->findChild<QQuickItem *>(QStringLiteral("navIcon"));
    QQuickItem *number = withIcon->findChild<QQuickItem *>(QStringLiteral("navNumber"));
    QVERIFY(icon);
    QVERIFY(number);
    QVERIFY(icon->isVisible());
    QVERIFY(!number->isVisible());
    QTRY_COMPARE_WITH_TIMEOUT(icon->property("status").toInt(), 1 /* Image.Ready */, 5000);
    // The current page's icon is drawn in the label's colour.
    QQuickItem *label = nullptr;
    for (QQuickItem *child : withIcon->findChildren<QQuickItem *>()) {
        if (child->property("text").toString() == QStringLiteral("历史记录")) {
            label = child;
            break;
        }
    }
    if (!label)
        QFAIL("no navigation label with the text 历史记录 under withIcon");
    const QColor labelColor = label->property("color").value<QColor>();
    QVERIFY(icon->property("source").toUrl().toString().contains(
        QStringLiteral("stroke%3D%22") + QUrl::toPercentEncoding(labelColor.name(QColor::HexRgb))));

    // A caller that only has a number (the settings sub-navigation) still gets it.
    QQuickItem *numbered = childNamed(scene.root.get(), QStringLiteral("numbered"));
    QVERIFY(numbered);
    QVERIFY(!numbered->property("hasIcon").toBool());
    QVERIFY(!numbered->findChild<QQuickItem *>(QStringLiteral("navIcon"))->isVisible());
    QVERIFY(numbered->findChild<QQuickItem *>(QStringLiteral("navNumber"))->isVisible());
}

// docs/ui-design.md §6.4: a state is never shown by fading text at rest. In the Eorzea style a
// disabled button was drawn at 0.4 and the other pages' numbers at 0.6; both say it by colour.
void IconTests::eorzeaStatesAreColouredNotFaded()
{
    Scene scene;
    scene.engine.rootContext()->setContextProperty(QStringLiteral("ForceUiStyle"), QStringLiteral("eorzea"));
    QVERIFY2(scene.create(R"(import QtQuick
import MentorRecorder
Item {
    width: 400; height: 220
    AppButton { objectName: "on"; text: "保存" }
    AppButton { objectName: "off"; text: "保存"; enabled: false; y: 50 }
    NavItem { objectName: "current"; width: 180; y: 100; number: "01"; label: "总览"; current: true }
    NavItem { objectName: "other"; width: 180; y: 160; number: "02"; label: "历史记录" }
})"), qPrintable(scene.errors));
    QQuickItem *on = childNamed(scene.root.get(), QStringLiteral("on"));
    QQuickItem *off = childNamed(scene.root.get(), QStringLiteral("off"));
    QQuickItem *current = childNamed(scene.root.get(), QStringLiteral("current"));
    QQuickItem *other = childNamed(scene.root.get(), QStringLiteral("other"));
    QVERIFY(on && off && current && other);
    QVERIFY(qFuzzyCompare(off->opacity(), 1.0));
    const auto colourOf = [](QQuickItem *item, const char *name) {
        return item->findChild<QQuickItem *>(QString::fromLatin1(name))->property("color").value<QColor>();
    };
    QVERIFY(colourOf(off, "buttonLabel") != colourOf(on, "buttonLabel"));
    QQuickItem *otherNumber = other->findChild<QQuickItem *>(QStringLiteral("navNumber"));
    QVERIFY(otherNumber && otherNumber->isVisible());
    QVERIFY(qFuzzyCompare(otherNumber->opacity(), 1.0));
    QVERIFY(colourOf(other, "navNumber") != colourOf(current, "navNumber"));
}

void IconTests::noteImages_keyboardActions_data()
{
    QTest::addColumn<bool>("editable");
    QTest::newRow("editable") << true;
    QTest::newRow("read-only") << false;
}

void IconTests::noteImages_keyboardActions()
{
    QFETCH(bool, editable);
    Scene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
import "Lucide.js" as Lucide
ApplicationWindow {
    width: 480; height: 320; visible: true
    property bool editableImages: true
    property int removedCount: 0
    property int addedCount: 0
    property string removedName: ""
    Button { objectName: "beforeImages"; text: "Before"; focusPolicy: Qt.TabFocus }
    NoteImageStrip {
        id: strip; y: 60; width: 300
        editable: editableImages
        rows: [{name: "example.svg", url: Lucide.source("plus", "#ffffff")}]
        onRemoveRequested: function(row) {
            removedName = row.name
            removedCount += 1
            rows = []
        }
        onAddRequested: addedCount += 1
    }
    Button { objectName: "afterImages"; y: 220; text: "After"; focusPolicy: Qt.TabFocus }
})"), qPrintable(scene.errors));
    auto *window = qobject_cast<QQuickWindow *>(scene.root.get());
    QVERIFY(window);
    scene.root->setProperty("editableImages", editable);
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window));
    auto *before = childNamed(scene.root.get(), QStringLiteral("beforeImages"));
    auto *after = childNamed(scene.root.get(), QStringLiteral("afterImages"));
    auto *thumb = findVisualItem(window->contentItem(), QStringLiteral("noteImageThumb"));
    auto *remove = findVisualItem(window->contentItem(), QStringLiteral("noteImageRemove"));
    auto *add = childNamed(scene.root.get(), QStringLiteral("noteImageAdd"));
    auto *viewer = scene.root->findChild<QObject *>(QStringLiteral("noteImageViewer"));
    QVERIFY(before);
    QVERIFY(after);
    QVERIFY(thumb);
    QVERIFY(remove);
    QVERIFY(add);
    QVERIFY(viewer);
    before->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY(thumb->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(viewer->property("visible").toBool());
    QCOMPARE(scene.root->property("removedCount").toInt(), 0);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!viewer->property("visible").toBool());
    QTRY_VERIFY(thumb->hasActiveFocus());

    QTest::keyClick(window, Qt::Key_Tab);
    if (editable) {
        QTRY_VERIFY(remove->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(scene.root->property("removedCount").toInt(), 1);
        QCOMPARE(scene.root->property("removedName").toString(), QStringLiteral("example.svg"));
        QTRY_VERIFY(add->hasActiveFocus());
        QVERIFY(!viewer->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(scene.root->property("addedCount").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(after->hasActiveFocus());
    } else {
        QVERIFY(!remove->isVisible());
        QVERIFY(!add->isVisible());
        QTRY_VERIFY(after->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Tab, Qt::ShiftModifier);
        QTRY_VERIFY(thumb->hasActiveFocus());
        QCOMPARE(scene.root->property("removedCount").toInt(), 0);
        QCOMPARE(scene.root->property("addedCount").toInt(), 0);
    }
}

MR_DESKTOP_TEST_SUITE(Icon)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    IconTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "IconTests.moc"
