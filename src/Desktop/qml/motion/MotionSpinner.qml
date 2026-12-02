import QtQuick

// A ring of rounded ticks with a bright head going round clockwise and a tail
// that dims behind it: "working, no figure to show".
// Usage: MotionSpinner { width: 18; height: 18; color: "white"; running: busy }
// Reproduces UI Moments Issue 08, card 14 "Spinner": eight thick pill-shaped
// ticks; the tick the head reaches lights fully at once, then fades back to
// the dim level over about half a turn; one turn takes ~0.8 s.
// Still (an even ring) when the host allows no motion, so it still reads as
// busy. Nothing is animated while it is hidden.
Item {
    id: root

    property color color: "#888888"
    property bool running: true
    property bool animated: true
    property int ticks: 8
    // One full turn of the head, in ms.
    property int period: 800
    // Fraction of a turn over which a lit tick fades back to `dimOpacity`.
    property real tail: 0.55
    property real dimOpacity: 0.25
    // Opacity of every tick while the ring stands still.
    property real stillOpacity: 0.45
    // Inner end of a tick as a fraction of the outer radius.
    property real innerRatio: 0.5
    property real tickWidth: Math.max(1.5, Math.min(width, height) / 7.5)
    property real phase: 0
    readonly property bool turning: turn.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    implicitWidth: 18
    implicitHeight: 18

    onPhaseChanged: canvas.requestPaint()
    onColorChanged: canvas.requestPaint()
    onTurningChanged: canvas.requestPaint()
    onTicksChanged: canvas.requestPaint()
    onTickWidthChanged: canvas.requestPaint()

    NumberAnimation {
        id: turn
        target: root
        property: "phase"
        from: 0
        to: 1
        duration: root.period
        loops: Animation.Infinite
        running: root.running && root.animated && root.presentable && root.period > 0
    }

    Canvas {
        id: canvas
        anchors.fill: parent
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const count = Math.max(1, root.ticks)
            const size = Math.min(width, height)
            const outer = size / 2 - root.tickWidth / 2
            const inner = outer * root.innerRatio
            ctx.strokeStyle = root.color
            ctx.lineCap = "round"
            ctx.lineWidth = root.tickWidth
            // The head steps from tick to tick; a lit tick dims continuously.
            const head = Math.floor(root.phase * count) % count
            const within = root.phase * count - Math.floor(root.phase * count)
            for (let index = 0; index < count; ++index) {
                const behind = (head - index + count) % count
                const since = (behind + within) / count
                const fade = root.tail > 0 ? Math.min(1, since / root.tail) : 1
                ctx.globalAlpha = root.turning
                    ? 1 - (1 - root.dimOpacity) * fade
                    : root.stillOpacity
                const angle = Math.PI * 2 * index / count - Math.PI / 2
                ctx.beginPath()
                ctx.moveTo(width / 2 + Math.cos(angle) * inner, height / 2 + Math.sin(angle) * inner)
                ctx.lineTo(width / 2 + Math.cos(angle) * outer, height / 2 + Math.sin(angle) * outer)
                ctx.stroke()
            }
        }
    }
}
