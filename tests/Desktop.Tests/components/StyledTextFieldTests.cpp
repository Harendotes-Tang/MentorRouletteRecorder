// components/StyledTextField.qml: a reason or note field whose placeholder is an
// example takes that example on Tab while it is empty (owner's request B3-2).
// Every other Tab - on a field that holds text, Shift+Tab, a field without an
// example, a Tab while an input method is composing - moves focus as before.
// Real QML from src/Desktop/qml, in a Window, driven by real key events.
#include "DesktopTestRunner.h"
#include "QmlComponentTestSupport.h"
#include "QmlRuntime.h"
#include <QCoreApplication>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTest>

namespace {

const char kExample[] = "调整开始记录前已完成的导随次数";

struct Scene : mrtest::QmlComponentScene
{
    bool create()
    {
        // The middle field is shaped like the call sites: its text is bound to a
        // property the page owns, and its onTextChanged writes back to it.
        return QmlComponentScene::create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window {
    width: 480; height: 360; visible: true
    property string reason: ""
    property int reasonWrites: 0
    Column {
        x: 20; y: 20; width: 300; spacing: 8
        StyledTextField { objectName: "before"; width: 300 }
        StyledTextField {
            objectName: "example"
            width: 300
            exampleText: "调整开始记录前已完成的导随次数"
            placeholderText: "例如：调整开始记录前已完成的导随次数" + exampleHint
            text: reason
            onTextChanged: { reason = text; reasonWrites += 1 }
        }
        StyledTextField { objectName: "after"; width: 300 }
    }
})", QStringLiteral("/components/StyledTextFieldProbe.qml"));
    }

    QQuickItem *field(const char *name) const
    {
        return root->findChild<QQuickItem *>(QString::fromLatin1(name));
    }

    /// Focuses \a name the way Tab would and waits until it holds focus.
    bool focus(const char *name) const
    {
        if (!QTest::qWaitForWindowExposed(window()))
            return false;
        QQuickItem *item = field(name);
        if (!item)
            return false;
        item->forceActiveFocus(Qt::TabFocusReason);
        return QTest::qWaitFor([item] { return item->hasActiveFocus(); }, 2000);
    }
};

} // namespace

namespace {
class StyledTextFieldTests final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();

    void tabOnAnEmptyFieldEntersItsExampleAsIfTyped();
    void tabOnAFieldThatHoldsTextMovesFocus();
    void shiftTabOnAnEmptyFieldMovesFocusBack();
    void tabOnAFieldWithoutAnExampleMovesFocus();
    void tabWhileAnInputMethodComposesIsNotSwallowed();
    void thePlaceholderEndsWithTheHint();
    void aHiddenFieldShowsItsClearButtonAtOnce();
    void tabLeavesAMultiLineField();
};
} // namespace

void StyledTextFieldTests::initTestCase()
{
    QVERIFY(mrtest::registerSourceQmlComponents());
}

void StyledTextFieldTests::tabOnAnEmptyFieldEntersItsExampleAsIfTyped()
{
    Scene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.focus("example"));
    QQuickItem *field = scene.field("example");

    QTest::keyClick(scene.window(), Qt::Key_Tab);
    const QString example = QString::fromUtf8(kExample);
    QCOMPARE(field->property("text").toString(), example);
    QCOMPARE(field->property("cursorPosition").toInt(), example.size());
    QVERIFY(field->hasActiveFocus());
    QVERIFY(!scene.field("after")->hasActiveFocus());
    // What reacts to the text changing reacted once, as to typing.
    QCOMPARE(scene.root->property("reason").toString(), example);
    QCOMPARE(scene.root->property("reasonWrites").toInt(), 1);

    // Entered the way typing enters text: the page's binding still drives the field.
    scene.root->setProperty("reason", QString());
    QCOMPARE(field->property("text").toString(), QString());
    scene.root->setProperty("reason", QString::fromUtf8("核对"));
    QCOMPARE(field->property("text").toString(), QString::fromUtf8("核对"));
}

void StyledTextFieldTests::tabOnAFieldThatHoldsTextMovesFocus()
{
    Scene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.focus("example"));
    QTest::keyClick(scene.window(), Qt::Key_A);
    QQuickItem *field = scene.field("example");
    QCOMPARE(field->property("text").toString(), QStringLiteral("a"));

    QTest::keyClick(scene.window(), Qt::Key_Tab);
    QTRY_VERIFY(scene.field("after")->hasActiveFocus());
    QCOMPARE(field->property("text").toString(), QStringLiteral("a"));
}

void StyledTextFieldTests::shiftTabOnAnEmptyFieldMovesFocusBack()
{
    Scene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QQuickItem *field = scene.field("example");

    // Windows reports Shift+Tab as Backtab; a test harness may send Tab with Shift.
    QVERIFY(scene.focus("example"));
    QTest::keyClick(scene.window(), Qt::Key_Backtab, Qt::ShiftModifier);
    QTRY_VERIFY(scene.field("before")->hasActiveFocus());
    QCOMPARE(field->property("text").toString(), QString());

    QVERIFY(scene.focus("example"));
    QTest::keyClick(scene.window(), Qt::Key_Tab, Qt::ShiftModifier);
    QTRY_VERIFY(scene.field("before")->hasActiveFocus());
    QCOMPARE(field->property("text").toString(), QString());
    QCOMPARE(scene.root->property("reasonWrites").toInt(), 0);
}

void StyledTextFieldTests::tabOnAFieldWithoutAnExampleMovesFocus()
{
    Scene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.focus("before"));
    QTest::keyClick(scene.window(), Qt::Key_Tab);
    QTRY_VERIFY(scene.field("example")->hasActiveFocus());
    QCOMPARE(scene.field("before")->property("text").toString(), QString());
    // One Tab, one move: the field it lands on is not filled by the same key.
    QCOMPARE(scene.field("example")->property("text").toString(), QString());
}

void StyledTextFieldTests::tabWhileAnInputMethodComposesIsNotSwallowed()
{
    Scene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QVERIFY(scene.focus("example"));
    QQuickItem *field = scene.field("example");

    // Pinyin being composed: the field is still empty, but it is not idle.
    QInputMethodEvent composing(QStringLiteral("bu"), {});
    QCoreApplication::sendEvent(field, &composing);
    QCOMPARE(field->property("preeditText").toString(), QStringLiteral("bu"));
    QCOMPARE(field->property("length").toInt(), 0);

    QTest::keyClick(scene.window(), Qt::Key_Tab);
    QVERIFY(field->property("text").toString() != QString::fromUtf8(kExample));
    QTRY_VERIFY(scene.field("after")->hasActiveFocus());
}

void StyledTextFieldTests::thePlaceholderEndsWithTheHint()
{
    Scene scene;
    QVERIFY2(scene.create(), qPrintable(scene.errors));
    QCOMPARE(scene.field("example")->property("exampleHint").toString(),
             QString::fromUtf8("（按 Tab 填入）"));
    QCOMPARE(scene.field("example")->property("placeholderText").toString(),
             QString::fromUtf8("例如：调整开始记录前已完成的导随次数（按 Tab 填入）"));
}

// The clear button slides in only where it can be seen: in a hidden window it is there at once,
// as every other control's feedback (AppButton, PickChip, NavItem) is.
void StyledTextFieldTests::aHiddenFieldShowsItsClearButtonAtOnce()
{
    mrtest::QmlComponentScene scene;
    mr::QmlRuntime::forEngine(&scene.engine)->setValue(mr::QmlRuntime::Field::ReduceMotion, false);
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window { width: 320; height: 120; visible: true
    StyledTextField { objectName: "search"; x: 20; y: 20; width: 240; searchField: true }
})", QStringLiteral("/components/StyledTextFieldProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *field = scene.root->findChild<QQuickItem *>(QStringLiteral("search"));
    QVERIFY(field);
    // Seen: it slides in.
    field->setProperty("text", QStringLiteral("a"));
    QVERIFY(field->property("clearReveal").toReal() < 1.0);
    QTRY_COMPARE(field->property("clearReveal").toReal(), 1.0);
    field->setProperty("text", QString());
    QTRY_COMPARE(field->property("clearReveal").toReal(), 0.0);

    // The window hidden (to the tray): the field is still `visible`, but nothing slides.
    scene.window()->hide();
    QVERIFY(field->isVisible());
    field->setProperty("text", QStringLiteral("a"));
    QCOMPARE(field->property("clearReveal").toReal(), 1.0);
}

// Review 2026-12-16 (R2 #5): Tab in a note, reason or macro body typed a tab character, so only
// Shift+Tab ever left the field.
void StyledTextFieldTests::tabLeavesAMultiLineField()
{
    mrtest::QmlComponentScene scene;
    QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Window
import MentorRecorder
Window {
    width: 480; height: 360; visible: true
    Column {
        x: 20; y: 20; width: 300; spacing: 8
        StyledTextArea { objectName: "note"; width: 300; height: 80; text: "心得" }
        StyledTextField { objectName: "after"; width: 300 }
    }
})", QStringLiteral("/components/StyledTextAreaProbe.qml")), qPrintable(scene.errors));
    QVERIFY(QTest::qWaitForWindowExposed(scene.window()));
    auto *note = scene.root->findChild<QQuickItem *>(QStringLiteral("note"));
    auto *after = scene.root->findChild<QQuickItem *>(QStringLiteral("after"));
    QVERIFY(note && after);
    note->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(note->hasActiveFocus());
    QTest::keyClick(scene.window(), Qt::Key_Tab);
    QTRY_VERIFY(after->hasActiveFocus());
    QCOMPARE(note->property("text").toString(), QString::fromUtf8("心得"));
}

MR_DESKTOP_TEST_SUITE(StyledTextField)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    StyledTextFieldTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "StyledTextFieldTests.moc"
