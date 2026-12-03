import QtQuick

// A loader for a wait of several seconds: a trail of points runs along a closed
// mathematical curve over its faint outline, while the curve slowly breathes
// (and, for the round ones, turns). `curve` picks the shape; `a` and `b` are its
// parameters where it has any (0 = the curve's own default).
//   "thinking"     x = 7 cos t − 3s cos(a·t), y likewise with sin   a = petals (7; 5, 9…)
//   "rose"         r = (0.72 + 0.28s) cos(a·θ)                       a = 5 (2, 3, 4…)
//   "lissajous"    x = sin(a·t + π/2), y = 0.92 sin(b·t)             a : b = 3 : 4
//   "lemniscate"   Bernoulli's figure of eight
//   "hypotrochoid" inner spirograph, R = a, r = 1, d = b             3…6, d = 3
//   "cardioid"     r = 1 − cos θ
//   "heart"        the cardioid stood on its point
//   "butterfly"    the butterfly curve over 12π
//   "spiral"       r = 1 − cos t while the angle runs a turns        a = 4
//   "fourier"      three harmonics per axis
//   "circle"       a plain orbit
// s is the breathing factor, 0.52…1 over `pulsePeriod`.
//
// The curves, their parameters and the presentation (point trail, faint path,
// breathing, slow rotation) follow Paidax01/math-curve-loaders
// (https://github.com/Paidax01/math-curve-loaders), whose gallery offers each
// formula and snippet for copying; this is a QML Canvas port, not its code.
// Still (outline plus a resting trail) without motion or while hidden.
Item {
    id: root

    property string curve: "thinking"
    property real a: 0
    property real b: 0
    property color color: "#3b82f6"
    property color pathColor: Qt.rgba(color.r, color.g, color.b, 0.12)
    property int particles: 64
    // The trail's length as a share of the whole curve.
    property real trail: 0.38
    property real strokeWidth: Math.max(1.6, Math.min(width, height) / 18)
    property bool running: true
    property bool animated: true
    // One lap of the trail, one breath, one turn of the whole figure.
    property int period: 4600
    property int pulsePeriod: 4200
    property int rotationPeriod: 28000
    // Round figures turn; the others (figure of eight, butterfly, heart…) keep upright.
    property bool rotates: ["thinking", "rose", "hypotrochoid", "circle"].indexOf(curve) >= 0

    property real phase: 0
    property real breath: 0
    property real turn: 0
    readonly property bool travelling: run.running
    readonly property bool active: running && animated && presentable
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    // The breathing factor s.
    readonly property real detail: travelling ? 0.52 + (Math.sin(breath * Math.PI * 2 + 0.55) + 1) / 2 * 0.48 : 1

    implicitWidth: 64
    implicitHeight: 64

    NumberAnimation { id: run; target: root; property: "phase"; from: 0; to: 1; duration: root.period; loops: Animation.Infinite; running: root.active }
    NumberAnimation { target: root; property: "breath"; from: 0; to: 1; duration: root.pulsePeriod; loops: Animation.Infinite; running: root.active }
    NumberAnimation { target: root; property: "turn"; from: 0; to: 1; duration: root.rotationPeriod; loops: Animation.Infinite; running: root.active && root.rotates }
    // Stopped, the figure rests upright with its trail at the start, whatever
    // angle the motion had reached; the next start begins from there too.
    onActiveChanged: if (!active) { phase = 0; breath = 0; turn = 0; canvas.requestPaint() }
    onPhaseChanged: canvas.requestPaint()
    onColorChanged: canvas.requestPaint()
    onPathColorChanged: canvas.requestPaint()
    onCurveChanged: canvas.requestPaint()
    onAChanged: canvas.requestPaint()
    onBChanged: canvas.requestPaint()
    onParticlesChanged: canvas.requestPaint()
    onTrailChanged: canvas.requestPaint()
    onStrokeWidthChanged: canvas.requestPaint()
    onRotatesChanged: canvas.requestPaint()
    onTravellingChanged: canvas.requestPaint()

    // The curve's point at t in [0, 1) for breathing factor s, in a box of about [-1, 1].
    function point(t, s) {
        const tau = Math.PI * 2, u = t * tau
        switch (curve) {
        case "rose": {
            const k = a > 0 ? Math.round(a) : 5
            const r = (0.72 + 0.28 * s) * Math.cos(k * u)
            return [r * Math.cos(u), r * Math.sin(u)]
        }
        case "lissajous": {
            const ka = a > 0 ? Math.round(a) : 3, kb = b > 0 ? Math.round(b) : 4
            const amp = (24 + 6 * s) / 30
            return [Math.sin(ka * u + 1.57) * amp, Math.sin(kb * u) * amp * 0.92]
        }
        case "lemniscate": {
            const scale = (20 + 7 * s) / 27, d = 1 + Math.sin(u) * Math.sin(u)
            return [scale * Math.cos(u) / d, scale * Math.sin(u) * Math.cos(u) / d]
        }
        case "hypotrochoid": {
            const big = a > 0 ? Math.round(a) : 5, d = b > 0 ? b : 3
            const scale = (2.2 + 0.45 * s) / 2.65 / (big - 1 + d)
            return [((big - 1) * Math.cos(u) + d * Math.cos((big - 1) * u)) * scale,
                    ((big - 1) * Math.sin(u) - d * Math.sin((big - 1) * u)) * scale]
        }
        case "cardioid": {
            const r = (8.4 + 0.8 * s) / 9.2 * (1 - Math.cos(u)) / 2
            return [Math.cos(u) * r + 0.5, Math.sin(u) * r]
        }
        case "heart": {
            const r = (8.8 + 0.8 * s) / 9.6 * (1 + Math.cos(u)) / 2
            return [-Math.sin(u) * r, 0.5 - Math.cos(u) * r]
        }
        case "butterfly": {
            const v = t * Math.PI * 12
            const w = Math.exp(Math.cos(v)) - 2 * Math.cos(4 * v) - Math.pow(Math.sin(v / 12), 5)
            const scale = (4.6 + 0.45 * s) / 5.05 / 4.4
            return [Math.sin(v) * w * scale, -Math.cos(v) * w * scale + 0.18]
        }
        case "spiral": {
            const turns = a > 0 ? a : 4
            const r = (1 - Math.cos(u)) / 2 * (8.5 + 2.4 * s) / 10.9
            return [Math.cos(u * turns) * r, Math.sin(u * turns) * r]
        }
        case "fourier": {
            const mix = 1 + 0.16 * s
            return [(17 * Math.cos(u) + 7.5 * Math.cos(3 * u + 0.6 * mix) + 3.2 * Math.sin(5 * u - 0.4)) / 28,
                    (15 * Math.sin(u) + 8.2 * Math.sin(2 * u + 0.25) - 4.2 * Math.cos(4 * u - 0.5 * mix)) / 28]
        }
        case "circle":
            return [Math.cos(u), Math.sin(u)]
        default: {
            const k = a > 0 ? Math.round(a) : 7
            return [(7 * Math.cos(u) - 3 * s * Math.cos(k * u)) / 10, (7 * Math.sin(u) - 3 * s * Math.sin(k * u)) / 10]
        }
        }
    }

    Canvas {
        id: canvas
        anchors.fill: parent
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const reach = Math.min(width, height) / 2 - root.strokeWidth
            const s = root.detail
            ctx.translate(width / 2, height / 2)
            if (root.rotates)
                ctx.rotate(root.turn * Math.PI * 2)
            ctx.lineCap = "round"
            ctx.lineJoin = "round"
            ctx.lineWidth = root.strokeWidth
            ctx.strokeStyle = root.pathColor
            ctx.beginPath()
            const steps = root.curve === "butterfly" ? 480 : 200
            for (let i = 0; i <= steps; ++i) {
                const p = root.point(i / steps, s)
                if (i === 0) ctx.moveTo(p[0] * reach, p[1] * reach)
                else ctx.lineTo(p[0] * reach, p[1] * reach)
            }
            ctx.stroke()
            ctx.fillStyle = root.color
            for (let i = root.particles - 1; i >= 0; --i) {
                // The head leads; each point behind it is smaller and fainter.
                const behind = i / Math.max(1, root.particles - 1)
                const fade = Math.pow(1 - behind, 0.56)
                const at = ((root.phase - behind * root.trail) % 1 + 1) % 1
                const p = root.point(at, s)
                ctx.globalAlpha = 0.04 + fade * 0.96
                ctx.beginPath()
                ctx.arc(p[0] * reach, p[1] * reach, root.strokeWidth * (0.18 + 0.5 * fade), 0, Math.PI * 2, false)
                ctx.fill()
            }
        }
    }
}
