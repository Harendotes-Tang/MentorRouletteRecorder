pragma ComponentBehavior: Bound
import QtQuick

// A brushed-metal voice button: a disc with a conic sheen that turns slowly
// and breathes, with thin rings leaving its edge and fading into a faint outer
// halo. `active` (listening) tints the metal blue in ~300 ms; releasing it
// lets the tint drain back to silver over about a second. `level` (0-1, e.g.
// the microphone level) deepens the breathing.
//
//     MotionVoiceOrb { active: recorder.listening; level: recorder.level }
//
// Reproduces UI Moments Issue 08, card 06 "Voice Orb": breathing period ~1 s
// (disc about 12 % larger at the top of a breath), a ring leaves the disc edge
// every ~0.5 s and reaches the halo at ~1.35 x the disc radius, silver -> blue
// in ~0.3 s, blue -> silver in ~1.2 s. The sheen's turning speed could not be
// read from the frames; `rotationPeriod` is a guess.
//
// Host contract (MotionKit): bind `animated` to the application's own "motion
// allowed" switch; with it false the orb is drawn still, in its end colour.
Item {
    id: root

    property bool active: false
    property real level: 0
    property bool running: true
    property bool animated: true
    property color color: "#d6d8de"
    property color activeColor: "#6e9cf2"
    property color ringColor: "#9a9ca6"
    // Disc diameter as a share of the item's smaller side, at rest.
    property real discShare: 0.56
    property int breathPeriod: 1000
    property int ringPeriod: 500
    property int rotationPeriod: 6000
    property int activateDuration: 300
    property int releaseDuration: 1200

    // 0 = silver, 1 = fully tinted.
    property real tint: 0
    Component.onCompleted: tint = active ? 1 : 0
    property real breath: 0
    property real ringPhase: 0
    property real spin: 0
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property bool moving: running && animated && presentable
    readonly property real baseRadius: Math.min(width, height) * discShare / 2
    readonly property real discRadius: baseRadius * (1 + (0.06 + 0.06 * Math.max(0, Math.min(1, level))) * (moving ? breath : 0))

    implicitWidth: 120
    implicitHeight: 120

    function mix(a, b, t) {
        return Qt.rgba(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
                       a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t)
    }

    onActiveChanged: {
        if (!animated || !presentable) {
            finishTint()
            return
        }
        tinting.stop()
        tinting.to = active ? 1 : 0
        tinting.duration = active ? activateDuration : releaseDuration
        tinting.easing.type = active ? Easing.OutCubic : Easing.InOutQuad
        tinting.start()
    }
    NumberAnimation { id: tinting; target: root; property: "tint" }
    // Without motion or while hidden the tint is at its end colour at once.
    function finishTint() {
        tinting.stop()
        tint = active ? 1 : 0
    }
    onAnimatedChanged: if (!animated) finishTint()
    onPresentableChanged: if (!presentable) finishTint()
    // Stopped, the disc rests unturned, as it is drawn with `animated` false.
    onMovingChanged: if (!moving) spin = 0
    // The disc is painted in `metal`, which follows `tint`, `color` and `activeColor`.
    onMetalChanged: disc.requestPaint()

    SequentialAnimation on breath {
        running: root.moving
        loops: Animation.Infinite
        NumberAnimation { from: -1; to: 1; duration: root.breathPeriod / 2; easing.type: Easing.InOutSine }
        NumberAnimation { from: 1; to: -1; duration: root.breathPeriod / 2; easing.type: Easing.InOutSine }
    }
    NumberAnimation on ringPhase { running: root.moving; from: 0; to: 1; duration: root.ringPeriod; loops: Animation.Infinite }
    NumberAnimation on spin { running: root.moving; from: 0; to: 360; duration: root.rotationPeriod; loops: Animation.Infinite }

    readonly property color metal: mix(color, activeColor, tint)

    // Faint outer halo.
    Rectangle {
        readonly property real r: root.baseRadius * 1.38
        x: root.width / 2 - r; y: root.height / 2 - r
        width: r * 2; height: r * 2; radius: r
        color: "transparent"
        border.width: 1.5
        border.color: Qt.rgba(root.ringColor.r, root.ringColor.g, root.ringColor.b, 0.35)
    }

    // Rings leaving the disc edge: one fresh, one half way out.
    Repeater {
        model: 2
        delegate: Rectangle {
            required property int index
            readonly property real age: root.moving ? (root.ringPhase + index * 0.5) % 1 : 0
            readonly property real r: root.discRadius * (1.06 + 0.3 * age)
            x: root.width / 2 - r; y: root.height / 2 - r
            width: r * 2; height: r * 2; radius: r
            color: "transparent"
            border.width: 1.6
            border.color: root.mix(root.ringColor, root.metal, 0.4)
            opacity: root.moving ? 0.9 * (1 - age) : (index === 0 ? 0.9 : 0)
            antialiasing: true
        }
    }

    Canvas {
        id: disc
        // Painted at rest size; breathing scales the painted disc.
        width: root.baseRadius * 2
        height: width
        x: root.width / 2 - width / 2
        y: root.height / 2 - height / 2
        scale: root.baseRadius > 0 ? root.discRadius / root.baseRadius : 1
        rotation: root.spin
        onWidthChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const r = width / 2
            const base = root.metal
            const light = Qt.lighter(base, 1.25)
            const dark = Qt.darker(base, 1.55)
            const sheen = ctx.createConicalGradient(r, r, 0)
            // Brushed metal: alternating bright and dull bands round the centre.
            const bands = [light, dark, light, base, dark, light, base, dark, light]
            for (let i = 0; i < bands.length; ++i)
                sheen.addColorStop(i / (bands.length - 1), bands[i])
            ctx.fillStyle = sheen
            ctx.beginPath()
            ctx.arc(r, r, r, 0, Math.PI * 2)
            ctx.fill()
        }
    }
}
