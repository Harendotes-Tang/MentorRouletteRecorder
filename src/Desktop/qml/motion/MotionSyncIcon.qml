import QtQuick

// The sync icon of UI Moments Issue 08, card 31 "Sync": two arrowed arcs
// around a still centre dot, with a soft glow, turning with MotionSpinSettle's
// motion (one eased clockwise revolution every 2 s with a long slow tail) while
// `spinning`, and finishing its turn when the work ends.
//   MotionSyncIcon { width: 40; height: 40; spinning: busy; animated: <motion allowed> }
// The arrows point anticlockwise and the icon turns clockwise, as on the card.
Item {
    id: root

    property bool spinning: false
    property bool animated: true
    property color color: "#7fc4ef"
    // The halo around the strokes; `glowRadius: 0` draws none.
    property color glowColor: Qt.rgba(color.r, color.g, color.b, 0.55)
    property real glowRadius: Math.min(width, height) / 7
    property real strokeWidth: Math.max(1.4, Math.min(width, height) / 13)
    property bool centreDot: true
    property int period: 2000
    property int pause: 0
    readonly property bool running: spin.running
    readonly property bool settling: spin.settling
    readonly property real angle: spin.angle
    // Hidden, or in a hidden or minimised window, the icon stands still at once.
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    signal settled()

    implicitWidth: 40
    implicitHeight: 40

    function rest() { spin.rest() }
    // Called later, so `spinning` below has already followed `presentable`.
    onPresentableChanged: if (!presentable) Qt.callLater(root.rest)

    MotionSpinSettle {
        id: spin
        target: arrows
        // MotionSpinSettle expects the visibility to be folded into `spinning`.
        spinning: root.spinning && root.presentable
        animated: root.animated
        period: root.period
        pause: root.pause
        onSettled: root.settled()
    }

    onColorChanged: { arrows.requestPaint(); dot.requestPaint() }
    onGlowColorChanged: { arrows.requestPaint(); dot.requestPaint() }
    onGlowRadiusChanged: { arrows.requestPaint(); dot.requestPaint() }
    onStrokeWidthChanged: arrows.requestPaint()

    // The arcs turn; the canvas is a centred square so it turns about its middle.
    Canvas {
        id: arrows
        readonly property real side: Math.min(root.width, root.height)
        width: side
        height: side
        anchors.centerIn: parent
        onWidthChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const s = width, c = s / 2, r = s * 0.30
            ctx.strokeStyle = root.color
            ctx.lineWidth = root.strokeWidth
            ctx.lineCap = "round"
            ctx.lineJoin = "round"
            ctx.shadowColor = root.glowColor
            ctx.shadowBlur = root.glowRadius
            const rad = Math.PI / 180
            // Two arcs, each 122 degrees, the arrowhead at the anticlockwise end.
            for (let k = 0; k < 2; ++k) {
                const head = (228 + 180 * k) * rad
                const tail = (350 + 180 * k) * rad
                ctx.beginPath()
                ctx.arc(c, c, r, head, tail, false)
                // Anticlockwise tangent at the head, and its normal.
                const dx = Math.sin(head), dy = -Math.cos(head)
                const nx = -dy, ny = dx
                const px = c + r * Math.cos(head), py = c + r * Math.sin(head)
                const tipX = px + dx * s * 0.03, tipY = py + dy * s * 0.03
                const back = s * 0.12, wide = s * 0.10
                ctx.moveTo(tipX - dx * back + nx * wide, tipY - dy * back + ny * wide)
                ctx.lineTo(tipX, tipY)
                ctx.lineTo(tipX - dx * back - nx * wide, tipY - dy * back - ny * wide)
                ctx.stroke()
            }
        }
    }
    Canvas {
        id: dot
        anchors.fill: parent
        visible: root.centreDot
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const s = Math.min(width, height)
            ctx.fillStyle = root.color
            ctx.shadowColor = root.glowColor
            ctx.shadowBlur = root.glowRadius / 2
            ctx.beginPath()
            ctx.arc(width / 2, height / 2, s * 0.065, 0, Math.PI * 2)
            ctx.fill()
        }
    }
}
