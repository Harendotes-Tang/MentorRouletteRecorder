pragma ComponentBehavior: Bound

import QtQuick

// Three dots rising one after another: "something is being prepared for you"
// (an answer, a preview). Each dot brightens, swells slightly and lifts about
// half its size, then settles; after the third the row rests a moment before
// the next wave. Level and still without motion or while hidden. Reproduces
// UI Moments Issue 08, card 29 "Typing".
//
//   MotionTypingDots { color: theme.textMuted; running: reply.pending }
Row {
    id: root

    property color color: "#888888"
    property real dotSize: 5
    property bool running: true
    property bool animated: true
    property int period: 1000
    // Each dot's start, as a share of the period, after the previous one.
    property real stagger: 0.14
    // Share of the period one dot spends up.
    property real upShare: 0.45
    // How high a dot lifts, in dot sizes, and how much it swells at the top.
    property real lift: 0.5
    property real swell: 0.12
    property real restOpacity: 0.45
    property real phase: 0
    readonly property bool bouncing: wave.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    spacing: dotSize * 0.7
    height: dotSize * 2

    NumberAnimation {
        id: wave
        target: root
        property: "phase"
        from: 0
        to: 1
        duration: root.period
        loops: Animation.Infinite
        running: root.running && root.animated && root.presentable
        onStopped: root.phase = 0
    }

    Repeater {
        model: 3
        delegate: Item {
            id: slot
            required property int index
            width: root.dotSize
            height: root.height
            // This dot's own share of the cycle: up and down inside `upShare`.
            readonly property real local: (root.phase - index * root.stagger + 1) % 1
            readonly property real up: root.bouncing && local < root.upShare ? Math.sin(local / root.upShare * Math.PI) : 0
            Rectangle {
                width: root.dotSize
                height: root.dotSize
                radius: root.dotSize / 2
                color: root.color
                opacity: root.restOpacity + (1 - root.restOpacity) * slot.up
                scale: 1 + root.swell * slot.up
                y: (slot.height - height) - slot.up * Math.min(slot.height - height, root.lift * root.dotSize)
            }
        }
    }
}
