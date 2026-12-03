pragma ComponentBehavior: Bound

import QtQuick

// One-time-code boxes. The host feeds `value` (the digits typed so far) and
// sets `verified` when the code is accepted; this item does the motion:
// - a typed digit's box pops (scales up from ~0.6 with a small overshoot) while
//   the digit rolls up into it from below; the digit itself never scales or fades;
// - the focus ring sits on the next empty box while `focused`, easing its colour in;
// - `verified` fills the boxes with `verifiedColor` left to right with a small
//   hop each, and the line below rolls from `hint` to a tick and `verifiedText`;
// - clearing `value` empties the boxes right to left (digits roll down out,
//   boxes dip and come back empty) and the line rolls back to `hint`.
// Put a hidden TextInput (or any key handling) on top and bind `value` to it.
// Usage: MotionOtp { value: input.text; verified: server.ok; focused: input.activeFocus }
//        MotionOtp { demo: true }   // the card's loop, for previews
// Reproduces UI Moments Issue 08, card 22 "OTP", 2 s loop: clear right to left
// ~300 ms; focus ring on box 1 at ~0.45 s; digits 80 ms apart from ~1.05 s;
// verify at ~1.55 s (fill + hop staggered 40 ms, line rolls to "✓ Verified").
// The video fades the old digits and the helper text; here they roll instead
// (owner rule: content text is never faded or scaled in or out).
Item {
    id: root

    property int length: 6
    property string value: ""
    property bool verified: false
    property bool focused: true
    property string hint: "Enter the 6-digit code"
    property string verifiedText: "Verified"
    property real boxWidth: 22
    property real boxHeight: 28
    property real spacing: 5
    property real radius: 7
    property font font: Qt.font({ pixelSize: 15, weight: Font.DemiBold })
    property font statusFont: Qt.font({ pixelSize: 10 })
    property color emptyColor: "#26272c"
    property color emptyBorderColor: "#36373d"
    property color filledColor: "#303137"
    property color filledBorderColor: "#45464d"
    property color focusColor: "#7fd3e6"
    property color verifiedColor: "#f2f3f5"
    property color digitColor: "#f2f3f5"
    property color verifiedDigitColor: "#1c1d21"
    property color statusColor: "#8a8d94"
    property bool showStatus: true
    property bool animated: true
    property int popDuration: 200
    property int rollDuration: 170
    property int clearStagger: 45
    property int verifyStagger: 40
    // Plays the card's 2 s loop with `demoCode`, driving value/verified/focused.
    property bool demo: false
    property string demoCode: "482913"
    readonly property int focusIndex: focused && !verified && value.length < length ? value.length : -1
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property bool moving: animated && presentable
    property bool _ready: false

    function clear() { verified = false; value = "" }

    implicitWidth: length * boxWidth + (length - 1) * spacing
    implicitHeight: boxHeight + (showStatus ? 8 + status.height : 0)

    Component.onCompleted: {
        // The demo loop starts from (and, without motion, stays at) the verified code.
        if (demo) { value = demoCode.slice(0, length); verified = true }
        _ready = true
    }

    Row {
        id: boxes
        anchors.horizontalCenter: parent.horizontalCenter
        spacing: root.spacing
        Repeater {
            model: root.length
            delegate: Item {
                id: slot
                required property int index
                readonly property string digit: index < root.value.length ? root.value.charAt(index) : ""
                property string shown: digit
                property string leaving: ""
                // 1 → 0 while a digit rolls; +1 rolls up into the box, -1 rolls down out of it.
                property real roll: 0
                property int way: 1
                property real pop: 1
                property real hop: 0
                // 0 → 1 as the box takes the verified fill.
                property real done: root.verified ? 1 : 0
                readonly property bool focusHere: root.focusIndex === index
                width: root.boxWidth
                height: root.boxHeight

                function mix(a, b, t) {
                    return Qt.rgba(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t)
                }

                onDigitChanged: {
                    if (!root._ready || !root.moving) {
                        shown = digit
                        roll = 0
                        pop = 1
                        return
                    }
                    leaving = shown
                    shown = digit
                    if (digit !== "") {
                        way = 1
                        enter.restart()
                    } else {
                        way = -1
                        leave.restart()
                    }
                }
                Connections {
                    target: root
                    function onVerifiedChanged() {
                        if (!root._ready || !root.moving) {
                            slot.done = root.verified ? 1 : 0
                            return
                        }
                        if (root.verified) {
                            confirm.restart()
                        } else {
                            confirm.stop()
                            slot.hop = 0
                            unconfirm.restart()
                        }
                    }
                    // Hidden or with motion turned off mid-way: the end state at once,
                    // the same one the instant path gives.
                    function onMovingChanged() {
                        if (root.moving)
                            return
                        enter.stop(); leave.stop(); confirm.stop(); unconfirm.stop()
                        slot.roll = 0
                        slot.pop = 1
                        slot.hop = 0
                        slot.done = root.verified ? 1 : 0
                    }
                }

                ParallelAnimation {
                    id: enter
                    SequentialAnimation {
                        NumberAnimation { target: slot; property: "pop"; from: 0.62; to: 1.06; duration: root.popDuration * 0.55; easing.type: Easing.OutCubic }
                        NumberAnimation { target: slot; property: "pop"; to: 1; duration: root.popDuration * 0.45; easing.type: Easing.InOutSine }
                    }
                    NumberAnimation { target: slot; property: "roll"; from: 1; to: 0; duration: root.rollDuration; easing.type: Easing.OutCubic }
                }
                SequentialAnimation {
                    id: leave
                    // Right to left when the whole code is cleared at once.
                    PauseAnimation { duration: root.value.length === 0 ? (root.length - 1 - slot.index) * root.clearStagger : 0 }
                    ParallelAnimation {
                        NumberAnimation { target: slot; property: "roll"; from: 1; to: 0; duration: root.rollDuration; easing.type: Easing.InCubic }
                        // The fill follows `verified` only: a box emptied while the code
                        // stays verified keeps its fill, as it does without motion.
                        NumberAnimation { target: slot; property: "done"; to: root.verified ? 1 : 0; duration: root.rollDuration }
                        SequentialAnimation {
                            NumberAnimation { target: slot; property: "pop"; to: 0.82; duration: root.rollDuration * 0.5; easing.type: Easing.InCubic }
                            NumberAnimation { target: slot; property: "pop"; to: 1; duration: root.popDuration; easing.type: Easing.OutBack }
                        }
                    }
                }
                SequentialAnimation {
                    id: confirm
                    PauseAnimation { duration: slot.index * root.verifyStagger }
                    ParallelAnimation {
                        NumberAnimation { target: slot; property: "done"; to: 1; duration: 150; easing.type: Easing.OutCubic }
                        SequentialAnimation {
                            NumberAnimation { target: slot; property: "hop"; to: 1; duration: 110; easing.type: Easing.OutCubic }
                            NumberAnimation { target: slot; property: "hop"; to: 0; duration: 170; easing.type: Easing.InOutSine }
                        }
                    }
                }
                NumberAnimation { id: unconfirm; target: slot; property: "done"; to: 0; duration: 150 }

                Rectangle {
                    id: box
                    width: parent.width
                    height: parent.height
                    y: -slot.hop * Math.max(2, root.boxHeight * 0.12)
                    radius: root.radius
                    scale: slot.pop
                    antialiasing: true
                    readonly property color base: slot.shown !== "" ? root.filledColor : root.emptyColor
                    color: slot.mix(base, root.verifiedColor, slot.done)
                    // 0..1: how much of the focus ring is shown.
                    property real ring: slot.focusHere ? 1 : 0
                    Behavior on ring {
                        enabled: root._ready && root.moving
                        NumberAnimation { duration: 180 }
                    }
                    border.width: 1 + 0.5 * ring
                    border.color: slot.mix(slot.mix(slot.shown !== "" ? root.filledBorderColor : root.emptyBorderColor,
                                                    root.verifiedColor, slot.done), root.focusColor, ring)
                }
                // Digits ride with the box's hop but not its scale.
                Item {
                    width: parent.width
                    height: parent.height
                    y: box.y
                    clip: true
                    Text {
                        visible: slot.roll > 0 && slot.leaving !== ""
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: (parent.height - height) / 2 + (slot.way > 0 ? -(1 - slot.roll) : (1 - slot.roll)) * parent.height
                        text: slot.leaving
                        textFormat: Text.PlainText
                        font: root.font
                        color: slot.mix(root.digitColor, root.verifiedDigitColor, slot.done)
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: (parent.height - height) / 2 + (slot.way > 0 ? slot.roll * parent.height : 0)
                        text: slot.shown
                        textFormat: Text.PlainText
                        font: root.font
                        color: slot.mix(root.digitColor, root.verifiedDigitColor, slot.done)
                    }
                }
            }
        }
    }

    // Status line: hint ↔ tick + verifiedText, rolling inside a clip.
    Item {
        id: status
        visible: root.showStatus
        y: root.boxHeight + 8
        width: root.width
        height: Math.ceil(hintText.implicitHeight)
        clip: true
        // 0 = hint shown, 1 = verified line shown.
        property real at: root.verified ? 1 : 0
        Behavior on at {
            enabled: root._ready && root.moving
            NumberAnimation { duration: 260; easing.type: Easing.OutCubic }
        }
        Text {
            id: hintText
            anchors.horizontalCenter: parent.horizontalCenter
            y: -status.at * status.height
            text: root.hint
            textFormat: Text.PlainText
            font: root.statusFont
            color: root.statusColor
        }
        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            y: (1 - status.at) * status.height
            spacing: 3
            MotionCheckMark {
                anchors.verticalCenter: parent.verticalCenter
                width: Math.round(hintText.implicitHeight * 0.75)
                height: width
                checked: root.verified
                color: root.statusColor
                animated: root.animated
                delay: 120
            }
            Text {
                text: root.verifiedText
                textFormat: Text.PlainText
                font: root.statusFont
                color: root.statusColor
            }
        }
    }

    // The card's loop, for previews and galleries.
    Timer {
        id: demoClock
        property int step: 0
        // [time in the 2 s loop, action]
        readonly property var plan: [[0, "clear"], [450, "focus"], [1050, "type"], [1130, "type"], [1210, "type"],
                                     [1290, "type"], [1370, "type"], [1450, "type"], [1550, "verify"]]
        property double started: 0
        interval: 16
        repeat: true
        running: root.demo && root.moving
        onRunningChanged: {
            if (running) { started = Date.now(); step = 0 }
            else if (root.demo) { root.focused = true; root.value = root.demoCode.slice(0, root.length); root.verified = true }
        }
        onTriggered: {
            const t = Date.now() - started
            while (step < plan.length && plan[step][0] <= t) {
                const action = plan[step][1]
                if (action === "clear") { root.verified = false; root.focused = false; root.value = "" }
                else if (action === "focus") root.focused = true
                else if (action === "type") root.value = root.demoCode.slice(0, root.value.length + 1)
                else if (action === "verify") root.verified = true
                ++step
            }
            if (t >= 2000) { started += 2000; step = 0 }
        }
    }
    Component.onDestruction: demoClock.stop()
}
