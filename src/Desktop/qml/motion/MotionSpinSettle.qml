import QtQuick

// Turns `target` while `spinning`, and when the work ends lets it finish the
// turn it is in instead of snapping back: a sync icon that comes to rest.
// `settled()` follows once it stands still again. Non-visual.
//   MotionSpinSettle { target: icon; spinning: busy; animated: <motion allowed> }
// Reproduces UI Moments Issue 08, card 31 "Sync": one clockwise revolution
// every 2 s that starts slowly, is fastest just before half way and eases out
// over a long tail, so the icon seems to stop briefly between turns.
// `easingType: Easing.Linear` gives a constant-speed spin; `pause` adds a
// real rest between turns.
// MotionSyncIcon draws the card's whole icon with this motion.
//
// Host contract: `spinning` already includes the host's visibility and motion
// conditions; `animated` is the host's "motion allowed" switch.
Item {
    id: root

    property Item target: null
    property bool spinning: false
    property bool animated: true
    // One full turn, in ms.
    property int period: 2000
    // Rest between two turns while still spinning, in ms (0: none).
    property int pause: 0
    // Easing of each turn. The card's curve was fitted to its frames.
    property int easingType: Easing.Bezier
    // Easing.Bezier control points (x1, y1, x2, y2, 1, 1).
    property var easingCurve: [0.55, 0.0, 0.3, 1.0, 1.0, 1.0]
    property real angle: 0
    // The work is on and the icon is turning.
    readonly property bool running: spinning && cycle.running
    // The work has ended and the icon is finishing the turn it is in.
    readonly property bool settling: !spinning && cycle.running

    signal settled()

    visible: false

    Binding {
        target: root.target
        property: "rotation"
        value: root.angle
        when: root.target !== null
    }

    // One turn, then - unless the work has ended - the rest and the next turn.
    SequentialAnimation {
        id: cycle
        loops: Animation.Infinite
        NumberAnimation {
            target: root
            property: "angle"
            from: 0
            to: 360
            duration: Math.max(1, root.period)
            easing.type: root.easingType
            easing.bezierCurve: root.easingCurve
        }
        ScriptAction { script: root.turnDone() }
        PauseAnimation { duration: Math.max(0, root.pause) }
    }

    function turnDone() {
        angle = 0
        if (!spinning)
            finish()
    }

    // Stops at rest; `settled()` when a turn was in progress or pending.
    function finish() {
        const wasRunning = cycle.running
        cycle.stop()
        angle = 0
        if (wasRunning)
            settled()
    }

    onSpinningChanged: {
        if (spinning) {
            if (animated && !cycle.running)
                cycle.start()
        } else if (angle === 0) {
            // Resting between two turns (or never started): done now.
            finish()
        }
        // Otherwise the turn in progress plays out; turnDone() stops.
    }
    onAnimatedChanged: {
        if (!animated)
            finish()
        else if (spinning && !cycle.running)
            cycle.start()
    }
    Component.onCompleted: if (spinning && animated) cycle.start()

    // Stand still at once: the icon is about to become another one. While the
    // work is still on the turning goes on.
    function rest() {
        if (spinning)
            return
        finish()
    }
}
