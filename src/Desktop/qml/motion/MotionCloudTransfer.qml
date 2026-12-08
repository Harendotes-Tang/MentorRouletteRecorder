import QtQuick

// A cloud with an arrow passing through the opening in its base: upwards for
// an upload, downwards for a download. While `running` the arrow keeps
// travelling; `done` replaces it with a tick drawn in its place. Still (arrow
// at rest) without motion.
//   MotionCloudTransfer { width: 24; height: 24; direction: "up"; running: busy; done: finished }
// Reproduces UI Moments Issue 08, card 34 "Cloud": every 0.5 s the arrow rises
// from low in the opening (its tail below the cloud's base) about a sixth of
// the icon, decelerating, stays whole while it travels, then vanishes for
// about a frame and starts again from below. The arrow may have its own
// colour (`arrowColor`; the card's is the accent, the cloud stays light).
Item {
    id: root

    // "down" = download, "up" = upload.
    property string direction: "down"
    property bool running: false
    property bool done: false
    property color color: "#888888"
    property color arrowColor: color
    property real strokeWidth: Math.max(1.4, Math.min(width, height) / 26)
    property bool animated: true
    // One pass of the arrow, in ms.
    property int period: 500
    // The arrow's travel, 0 -> 1 per pass.
    property real phase: 0
    // The tick, 0 -> 1 once done.
    property real tick: done ? 1 : 0
    readonly property bool travelling: pass.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    implicitWidth: 24
    implicitHeight: 24

    NumberAnimation {
        id: pass
        target: root
        property: "phase"
        from: 0
        to: 1
        duration: root.period
        loops: Animation.Infinite
        running: root.running && !root.done && root.animated && root.presentable
        onStopped: root.phase = 0
    }
    Behavior on tick {
        id: tickBehavior
        enabled: root.animated && root.presentable
        NumberAnimation { duration: 220; easing.type: Easing.OutCubic }
    }
    // Disabling a Behavior alone leaves its current job running. Enter the
    // static state after it is disabled, so the bound value takes effect now.
    StateGroup {
        states: State {
            when: !tickBehavior.enabled
            PropertyChanges { root.tick: root.done ? 1 : 0 }
        }
    }
    onPhaseChanged: canvas.requestPaint()
    onTickChanged: canvas.requestPaint()
    onColorChanged: canvas.requestPaint()
    onArrowColorChanged: canvas.requestPaint()
    onStrokeWidthChanged: canvas.requestPaint()
    onDirectionChanged: canvas.requestPaint()
    onTravellingChanged: canvas.requestPaint()

    Canvas {
        id: canvas
        anchors.fill: parent
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const s = Math.min(width, height)
            const ox = (width - s) / 2, oy = (height - s) / 2
            const px = v => ox + s * v, py = v => oy + s * v
            const deg = Math.PI / 180
            ctx.strokeStyle = root.color
            ctx.lineWidth = root.strokeWidth
            ctx.lineCap = "round"
            ctx.lineJoin = "round"
            // The cloud (measured from the card): a right lobe, a tall middle
            // bump and a left lobe, open at the base between x 0.29 and 0.70.
            ctx.beginPath()
            ctx.moveTo(px(0.70), py(0.75))
            ctx.arc(px(0.7075), py(0.50), s * 0.25, 92 * deg, -95 * deg, true)
            ctx.arc(px(0.47), py(0.37), s * 0.2456, -26 * deg, -168 * deg, true)
            ctx.arc(px(0.258), py(0.52), s * 0.218, -98 * deg, -270 * deg, true)
            ctx.lineTo(px(0.29), py(0.738))
            ctx.stroke()

            if (root.tick > 0) {
                const a = [px(0.38), py(0.58)], b = [px(0.47), py(0.68)], c = [px(0.63), py(0.49)]
                const first = Math.hypot(b[0] - a[0], b[1] - a[1]), second = Math.hypot(c[0] - b[0], c[1] - b[1])
                const drawn = (first + second) * root.tick
                ctx.strokeStyle = root.arrowColor
                ctx.beginPath()
                ctx.moveTo(a[0], a[1])
                if (drawn <= first) {
                    ctx.lineTo(a[0] + (b[0] - a[0]) * drawn / first, a[1] + (b[1] - a[1]) * drawn / first)
                } else {
                    const t = (drawn - first) / second
                    ctx.lineTo(b[0], b[1])
                    ctx.lineTo(b[0] + (c[0] - b[0]) * t, b[1] + (c[1] - b[1]) * t)
                }
                ctx.stroke()
                return
            }

            // The arrow: shaft 0.35 long, head 0.11 deep. Upwards it rises from
            // tip 0.53 to tip 0.355 over the first 70 % of a pass (easing out),
            // is gone for the last 15 %; downwards the same travel mirrored.
            const up = root.direction === "up"
            const p = root.travelling ? root.phase : 0.5
            const k = Math.min(1, p / 0.7)
            const eased = 1 - Math.pow(1 - k, 3)
            const travel = 0.175 * eased
            const alpha = root.travelling ? Math.max(0, Math.min(1, (0.85 - p) / 0.15)) : 1
            if (alpha <= 0)
                return
            const tip = up ? 0.53 - travel : 0.70 + travel
            const tail = up ? tip + 0.35 : tip - 0.35
            const back = up ? 0.11 : -0.11
            ctx.globalAlpha = alpha
            ctx.strokeStyle = root.arrowColor
            ctx.beginPath()
            ctx.moveTo(px(0.49), py(tail))
            ctx.lineTo(px(0.49), py(tip))
            ctx.moveTo(px(0.375), py(tip + back))
            ctx.lineTo(px(0.49), py(tip))
            ctx.lineTo(px(0.605), py(tip + back))
            ctx.stroke()
        }
    }
}
