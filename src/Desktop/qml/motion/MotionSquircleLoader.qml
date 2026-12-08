import QtQuick

// A squircle outline with two strokes running round it clockwise, a bright one
// and a shorter dim one on the opposite side, and a rounded-square dot in the
// middle that turns and breathes. For a compact "working on it" mark.
// Usage: MotionSquircleLoader { width: 72; height: 72; color: "white" }
// Reproduces UI Moments Issue 08, card 23 "Squircle": one lap every 2 s at an
// even speed (the bright stroke is a quarter of the outline, the dim one about a
// tenth, half a lap behind); the dot turns a quarter every 0.5 s and swells from
// ~0.72 to 1 and back once a second, largest when square to the outline.
// Still (strokes at rest, dot full size) without motion or while hidden.
Item {
    id: root

    property color color: "#eeeeee"
    property color trackColor: "#33ffffff"
    property color tailColor: Qt.rgba(color.r, color.g, color.b, 0.4)
    property color dotColor: color
    // Superellipse exponent: 2 is a circle, larger values square it up.
    property real exponent: 3.2
    property real strokeWidth: Math.max(1.5, Math.min(width, height) / 24)
    // Stroke lengths as shares of the outline.
    property real arc: 0.25
    property real tail: 0.1
    // The dot's side as a share of the outline's side; 0 hides it.
    property real dotSize: 0.2
    property bool running: true
    property bool animated: true
    property int period: 2000
    property int dotPeriod: 1000
    // 0..1 round the outline (0 = the bright stroke centred low on the right).
    property real phase: 0
    property real dotPhase: 0
    readonly property bool spinning: lap.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    implicitWidth: 64
    implicitHeight: 64

    NumberAnimation {
        id: lap
        target: root
        property: "phase"
        from: 0
        to: 1
        duration: Math.max(1, root.period)
        loops: Animation.Infinite
        running: root.running && root.animated && root.presentable
        onStopped: root.phase = 0
    }
    NumberAnimation {
        target: root
        property: "dotPhase"
        from: 0
        to: 1
        duration: Math.max(1, root.dotPeriod)
        loops: Animation.Infinite
        running: lap.running
        onStopped: root.dotPhase = 0
    }

    onPhaseChanged: canvas.requestPaint()
    onColorChanged: canvas.requestPaint()
    onTrackColorChanged: canvas.requestPaint()
    onTailColorChanged: canvas.requestPaint()
    onExponentChanged: canvas.requestPaint()
    onStrokeWidthChanged: canvas.requestPaint()
    onArcChanged: canvas.requestPaint()
    onTailChanged: canvas.requestPaint()

    Canvas {
        id: canvas
        anchors.fill: parent
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        // Points round the outline, clockwise from the bottom centre, with
        // their running length, so strokes can be cut by length.
        property var outline: []
        property real perimeter: 1
        function build() {
            const n = 240
            const side = Math.min(width, height) - root.strokeWidth - 1
            const cx = width / 2, cy = height / 2, r = side / 2, e = 2 / root.exponent
            const pts = []
            let total = 0
            for (let i = 0; i <= n; ++i) {
                // Angle from the bottom (screen y down), turning clockwise: bottom, left, top, right.
                const t = Math.PI / 2 + i / n * Math.PI * 2
                const c = Math.cos(t), s = Math.sin(t)
                const x = cx + r * Math.sign(c) * Math.pow(Math.abs(c), e)
                const y = cy + r * Math.sign(s) * Math.pow(Math.abs(s), e)
                if (pts.length)
                    total += Math.hypot(x - pts[pts.length - 1][0], y - pts[pts.length - 1][1])
                pts.push([x, y, total])
            }
            outline = pts
            perimeter = total
        }
        function stroke(ctx, from, length, style) {
            if (length <= 0)
                return
            const pts = outline, total = perimeter
            ctx.strokeStyle = style
            ctx.beginPath()
            let started = false
            for (let k = 0; k <= 64; ++k) {
                let d = ((from + length * k / 64) % 1 + 1) % 1 * total
                let i = 1
                while (i < pts.length - 1 && pts[i][2] < d)
                    ++i
                const a = pts[i - 1], b = pts[i]
                const f = b[2] > a[2] ? (d - a[2]) / (b[2] - a[2]) : 0
                const x = a[0] + (b[0] - a[0]) * f, y = a[1] + (b[1] - a[1]) * f
                if (!started) { ctx.moveTo(x, y); started = true } else ctx.lineTo(x, y)
            }
            ctx.stroke()
        }
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            build()
            ctx.lineWidth = root.strokeWidth
            ctx.lineCap = "round"
            ctx.lineJoin = "round"
            ctx.strokeStyle = root.trackColor
            ctx.beginPath()
            for (let i = 0; i < outline.length; ++i) {
                if (i === 0) ctx.moveTo(outline[i][0], outline[i][1])
                else ctx.lineTo(outline[i][0], outline[i][1])
            }
            ctx.closePath()
            ctx.stroke()
            // At phase 0 the bright stroke is centred an eighth past the bottom
            // centre on the right side (as at the card's first frame).
            const centre = root.phase - 0.08
            stroke(ctx, centre + 0.5 - root.tail / 2, root.tail, root.tailColor)
            stroke(ctx, centre - root.arc / 2, root.arc, root.color)
        }
    }

    Rectangle {
        readonly property real side: Math.min(root.width, root.height) * root.dotSize
        // Square (and largest) at dotPhase 0 and 0.5 of each quarter turn pair.
        readonly property real swell: root.spinning ? 0.86 + 0.14 * Math.cos(root.dotPhase * Math.PI * 2) : 1
        visible: root.dotSize > 0
        anchors.centerIn: parent
        width: side
        height: side
        radius: side * 0.3
        color: root.dotColor
        antialiasing: true
        scale: swell
        rotation: root.spinning ? root.dotPhase * 180 : 0
    }
}
