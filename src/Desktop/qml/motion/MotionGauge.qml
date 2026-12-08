import QtQuick

// A half-circle gauge: a track with nine ticks outside it, a filled arc from
// the left end to the value, and a needle on a hub pointing at the value. A
// new `value` is swung to smoothly.
//   MotionGauge { width: 120; height: 80; value: load; valueColor: accent }
// Reproduces UI Moments Issue 08, card 36 "Gauge": the needle swings back and
// forth between ~5 % and ~87 % of the scale (a sine, 2 s per round) and the
// filled arc grows and shrinks with it; `sweeping: true` plays that demo.
Item {
    id: root

    // 0 = left end, 1 = right end.
    property real value: 0
    property bool animated: true
    // Time to swing to a new value, in ms.
    property int duration: 600
    property bool sweeping: false
    property real sweepFrom: 0.05
    property real sweepTo: 0.87
    property int sweepPeriod: 2000
    property int ticks: 9
    property color trackColor: "#393940"
    property color tickColor: "#393940"
    property color valueColor: "#ececf0"
    property color needleColor: "#ececf0"
    property color hubColor: valueColor

    // A value that is no number shows the gauge at its left end.
    readonly property real targetValue: isFinite(value) ? Math.max(0, Math.min(1, value)) : 0
    property real shownValue: targetValue
    property real sweepPhase: 0
    // What the needle points at now, 0 -> 1. While the demo sweep is stopped
    // (no motion, hidden) the needle shows `value`, as with `sweeping` false.
    readonly property real reading: sweep.running
        ? sweepFrom + (sweepTo - sweepFrom) * (0.5 - 0.5 * Math.cos(sweepPhase * 2 * Math.PI))
        : shownValue
    readonly property bool swinging: swing.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    // Geometry: the arc's radius fits the width (with the ticks) and the height.
    // From the tick tops (1.28 r above the centre) to the hub's foot (0.12 r below).
    readonly property real dialRadius: Math.max(1, Math.min(width / 2 / 1.3, (height - 4) / 1.42))
    readonly property real centreX: width / 2
    readonly property real centreY: (height - dialRadius * 1.40) / 2 + dialRadius * 1.28

    implicitWidth: 120
    implicitHeight: 82

    Behavior on shownValue {
        id: swingBehavior
        enabled: root.animated && root.presentable
        NumberAnimation { id: swing; duration: root.duration; easing.type: Easing.InOutCubic }
    }
    // Disabling a Behavior alone leaves its current job running. Enter the
    // static state after it is disabled, so the bound value takes effect now.
    StateGroup {
        states: State {
            when: !swingBehavior.enabled
            PropertyChanges { root.shownValue: root.targetValue }
        }
    }
    NumberAnimation {
        id: sweep
        target: root
        property: "sweepPhase"
        from: 0
        to: 1
        duration: root.sweepPeriod
        loops: Animation.Infinite
        running: root.sweeping && root.animated && root.presentable
        onStopped: root.sweepPhase = 0
    }

    onReadingChanged: dial.requestPaint()
    onTrackColorChanged: dial.requestPaint()
    onValueColorChanged: dial.requestPaint()
    onNeedleColorChanged: dial.requestPaint()
    onHubColorChanged: dial.requestPaint()
    onTicksChanged: dial.requestPaint()

    Canvas {
        id: dial
        anchors.fill: parent
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const r = root.dialRadius, cx = root.centreX, cy = root.centreY
            const line = Math.max(1.5, r * 0.09)
            ctx.lineCap = "round"
            // Ticks: the two ends lie flat, the others point at the centre.
            ctx.strokeStyle = root.tickColor
            ctx.lineWidth = Math.max(1, r * 0.04)
            const n = Math.max(2, root.ticks)
            for (let i = 0; i < n; ++i) {
                const a = Math.PI + Math.PI * i / (n - 1)
                const inner = i === 0 || i === n - 1 ? r * 1.08 : r * 1.16
                ctx.beginPath()
                ctx.moveTo(cx + Math.cos(a) * inner, cy + Math.sin(a) * inner)
                ctx.lineTo(cx + Math.cos(a) * r * 1.28, cy + Math.sin(a) * r * 1.28)
                ctx.stroke()
            }
            // Track, then the filled part up to the reading.
            const end = Math.PI + Math.PI * root.reading
            ctx.lineWidth = line
            ctx.strokeStyle = root.trackColor
            ctx.beginPath()
            ctx.arc(cx, cy, r, Math.PI, 2 * Math.PI, false)
            ctx.stroke()
            if (root.reading > 0) {
                ctx.strokeStyle = root.valueColor
                ctx.beginPath()
                ctx.arc(cx, cy, r, Math.PI, end, false)
                ctx.stroke()
            }
            // Needle and hub.
            ctx.strokeStyle = root.needleColor
            ctx.lineWidth = Math.max(1.2, r * 0.055)
            ctx.beginPath()
            ctx.moveTo(cx, cy)
            ctx.lineTo(cx + Math.cos(end) * r * 0.78, cy + Math.sin(end) * r * 0.78)
            ctx.stroke()
            ctx.fillStyle = root.hubColor
            ctx.beginPath()
            ctx.arc(cx, cy, Math.max(2, r * 0.12), 0, 2 * Math.PI)
            ctx.fill()
        }
    }
}
