import QtQuick

// The entrance of a confirming mark (a tick in a button, a done badge): it
// swings in from small and tilted and settles a touch past its size. Non-visual:
// bind the mark's `scale` to `markScale` and its tilt to `markAngle`, and call
// play() when the mark appears.
Item {
    id: root

    property bool animated: true
    property int duration: 520
    property real overshoot: 2.2
    property real fromScale: 0.3
    property real fromAngle: -50

    // 0 -> 1 while it plays; 1 at rest.
    property real value: 1
    readonly property bool running: motion.running
    readonly property real markScale: fromScale + (1 - fromScale) * value
    readonly property real markAngle: fromAngle * (1 - value)

    visible: false

    function play() {
        if (animated && duration > 0)
            motion.restart()
    }
    function stop() { motion.stop() }

    onAnimatedChanged: if (!animated) motion.stop()

    NumberAnimation {
        id: motion
        target: root
        property: "value"
        from: 0
        to: 1
        duration: root.duration
        easing.type: Easing.OutBack
        easing.overshoot: root.overshoot
        onStopped: root.value = 1
    }
}
