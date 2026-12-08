pragma ComponentBehavior: Bound

import QtQuick

// Rising bars showing a level out of `bars` (signal, link quality, capture
// health). A change of level lights or dims the bars one after another, each in
// place at its full height. With `scanning` a pulse of light runs through the
// bars from the shortest to the tallest, over and over (searching, measuring).
// Usage: MotionSignalBars { width: 18; height: 14; level: 3 }
//        MotionSignalBars { width: 36; height: 30; scanning: true; color: "white" }
// Reproduces UI Moments Issue 08, card 21 "Signal": the bars keep their height;
// every 1 s each bar brightens in ~150 ms, holds ~100 ms and fades over
// ~500 ms, the next bar 100 ms later, so a wave of light climbs the steps.
Row {
    id: root

    property int bars: 4
    property int level: 0
    property color color: "#22c55e"
    property color idleColor: "#33888888"
    property bool animated: true
    property int duration: 160
    property int stagger: 50
    // The climbing pulse; while it runs `level` is not shown.
    property bool scanning: false
    property int period: 1000
    property int scanStagger: 100
    // 0..1 through the current pulse.
    property real phase: 0
    readonly property bool pulsing: pulse.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    // One bar's brightness, 0..1, at `u` (0..1) through its own pulse, read
    // from the video: rise, hold, long fade, rest.
    function envelope(u) {
        const keys = [[0, 0], [0.05, 0.23], [0.15, 0.8], [0.25, 1], [0.35, 1], [0.45, 0.69],
                      [0.55, 0.32], [0.65, 0.2], [0.75, 0.12], [0.85, 0.03], [0.95, 0], [1, 0]]
        for (let i = 1; i < keys.length; ++i) {
            if (u <= keys[i][0]) {
                const a = keys[i - 1], b = keys[i]
                return a[1] + (b[1] - a[1]) * (u - a[0]) / (b[0] - a[0])
            }
        }
        return 0
    }

    spacing: Math.max(1, width / (bars * 4))
    // A positioner's implicit size is its own; this is the size it has unless given one.
    width: 18
    height: 14

    NumberAnimation {
        id: pulse
        target: root
        property: "phase"
        from: 0
        to: 1
        duration: Math.max(1, root.period)
        loops: Animation.Infinite
        running: root.scanning && root.animated && root.presentable
        onStopped: root.phase = 0
    }

    Repeater {
        model: root.bars
        delegate: Item {
            id: slot
            required property int index
            readonly property bool lit: index < root.level
            // How lit the bar is for `level`, 0..1.
            property real glow: lit ? 1 : 0
            readonly property real wave: root.pulsing
                ? root.envelope(((root.phase - index * root.scanStagger / Math.max(1, root.period)) % 1 + 1) % 1) : 0
            width: (root.width - root.spacing * (root.bars - 1)) / root.bars
            height: root.height
            Behavior on glow {
                id: glowBehavior
                enabled: root.animated && root.presentable
                SequentialAnimation {
                    PauseAnimation { duration: root.stagger * (slot.lit ? slot.index : root.bars - 1 - slot.index) }
                    NumberAnimation { duration: root.duration; easing.type: Easing.OutCubic }
                }
            }
            // Disabling a Behavior alone leaves its current job running. Enter the
            // static state after it is disabled, so the bar shows `level` now.
            StateGroup {
                states: State {
                    when: !glowBehavior.enabled
                    PropertyChanges { slot.glow: slot.lit ? 1 : 0 }
                }
            }
            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: parent.height * (slot.index + 1) / root.bars
                radius: Math.min(2.5, width / 3)
                color: root.idleColor
            }
            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: parent.height * (slot.index + 1) / root.bars
                radius: Math.min(2.5, width / 3)
                color: root.color
                opacity: root.pulsing ? slot.wave : slot.glow
                visible: opacity > 0
            }
        }
    }
}
