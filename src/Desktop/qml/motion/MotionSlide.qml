import QtQuick

// A row's own offset while it travels to a new place in a re-sorted list. Use
// it as the row's transform and let MotionReorder drive it:
//   transform: MotionSlide { id: slide; animated: <motion allowed> }
//   readonly property alias motionSlide: slide
//   readonly property string motionKey: <stable id of the row>
// Reproduces the row travel of UI Moments Issue 08, card 28 "Sort Table".
// `velocity` (px/s, signed, 0 at rest) lets a host draw the card's motion
// smear, e.g. a faint copy stretched behind the row: QtQuick alone has no blur.
Translate {
    id: root

    property bool animated: true
    property int duration: 320
    // Easing.Bezier control points (x1, y1, x2, y2, 1, 1).
    property var easingCurve: [0.2, 0.7, 0.2, 1.0, 1.0, 1.0]
    readonly property bool running: back.running || hold.running
    property real velocity: 0
    property real lastY: 0
    property real lastTime: 0

    // Start `distance` px away from the resting place and glide home, after
    // `delay` ms (optional) spent waiting at the old place.
    function from(distance, delay) {
        if (!animated || duration <= 0 || distance === 0)
            return
        back.stop()
        hold.stop()
        back.from = distance
        y = distance
        if (delay > 0) {
            hold.interval = delay
            hold.restart()
        } else {
            back.restart()
        }
    }
    function finish() {
        hold.stop()
        back.stop()
        y = 0
        velocity = 0
    }

    onYChanged: {
        const now = Date.now()
        const dt = now - lastTime
        velocity = back.running && dt > 0 && dt < 100 ? (y - lastY) * 1000 / dt : 0
        lastY = y
        lastTime = now
    }
    onAnimatedChanged: if (!animated) finish()

    property Timer hold: Timer {
        repeat: false
        onTriggered: root.back.restart()
    }

    property NumberAnimation back: NumberAnimation {
        target: root
        property: "y"
        to: 0
        duration: root.duration
        easing.type: Easing.Bezier
        easing.bezierCurve: root.easingCurve
        onStopped: {
            root.y = 0
            root.velocity = 0
        }
    }
}
