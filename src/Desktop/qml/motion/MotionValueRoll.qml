import QtQuick

// A value text that rolls to its new value inside a clip: the old text leaves
// by one line and the new one comes in behind it, up when the chosen entry is
// further down the list (`order` grew), down when it is further up. Nothing is
// scaled or faded.
//   MotionValueRoll { text: combo.currentText; order: combo.currentIndex; font.pixelSize: 13; color: "white" }
// Reproduces the trigger text of UI Moments Issue 08, card 32 "Dropdown":
// Newest -> Popular rolls upwards, Popular -> Newest downwards, ~250 ms.
Item {
    id: root

    property string text: ""
    // Position of the value in its list; decides the direction of the roll.
    property int order: 0
    // 1 = new text from below, -1 = from above, 0 = from `order`.
    property int rollDirection: 0
    property alias font: probe.font
    property color color: "black"
    property int horizontalAlignment: Text.AlignLeft
    property bool animated: true
    property int duration: 260
    // Easing.Bezier control points (x1, y1, x2, y2, 1, 1).
    property var easingCurve: [0.2, 0.7, 0.2, 1.0, 1.0, 1.0]

    // What is drawn: `shown` rolls in over `previous` while `phase` runs 0 -> 1.
    property string shown: ""
    property string previous: ""
    property int direction: 1
    property real phase: 1
    // `order` of the value now shown.
    property int _shownOrder: 0
    readonly property bool rolling: roll.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    implicitWidth: Math.max(current.implicitWidth, rolling ? old.implicitWidth : 0)
    implicitHeight: probe.implicitHeight
    baselineOffset: probe.baselineOffset
    clip: true

    Component.onCompleted: { shown = text; _shownOrder = order }

    onTextChanged: {
        if (text === shown)
            return
        const dir = rollDirection !== 0 ? rollDirection : (order < _shownOrder ? -1 : 1)
        _shownOrder = order
        roll.stop()
        previous = shown
        shown = text
        if (!animated || !presentable || duration <= 0 || previous === "") {
            phase = 1
            return
        }
        direction = dir
        phase = 0
        roll.start()
    }
    // The order may change just before or after the text; only a change that
    // comes without a new text (the list was re-sorted) is taken over here.
    onOrderChanged: Qt.callLater(root.adoptOrder)
    function adoptOrder() { if (text === shown) _shownOrder = order }
    onAnimatedChanged: if (!animated && roll.running) { roll.stop(); phase = 1 }

    NumberAnimation {
        id: roll
        target: root
        property: "phase"
        from: 0
        to: 1
        duration: root.duration
        easing.type: Easing.Bezier
        easing.bezierCurve: root.easingCurve
    }

    Text { id: probe; visible: false; text: "Ag" }
    // Values are host strings (names typed by a user, imported text): always
    // plain text, so markup is shown as typed and never fetches anything.
    Text {
        id: old
        width: root.width
        text: root.previous
        textFormat: Text.PlainText
        font: probe.font
        color: root.color
        horizontalAlignment: root.horizontalAlignment
        visible: root.phase < 1
        y: -root.direction * root.phase * root.height
    }
    Text {
        id: current
        width: root.width
        text: root.shown
        textFormat: Text.PlainText
        font: probe.font
        color: root.color
        horizontalAlignment: root.horizontalAlignment
        y: root.direction * (1 - root.phase) * root.height
    }
}
