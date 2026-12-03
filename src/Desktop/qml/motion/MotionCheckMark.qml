import QtQuick

// A tick that is drawn, stroke by stroke (short leg first, then the long one),
// when `checked` turns true: the mark of a checkbox, a radio card, a filter
// chip. Fills its item; the tick's box is the item's smaller side.
// Usage: MotionCheckMark { width: 12; height: 12; checked: box.checked; color: "white" }
// Reproduces UI Moments Issue 08, card 17 "Checkbox": the box fills, the tick
// is drawn over the next ~200 ms (`delay` lets it start just after the fill),
// and on uncheck the tick goes at once together with the fill
// (`eraseDuration: 0`); give `eraseDuration` a time to wipe it back instead.
Item {
    id: root

    property bool checked: false
    property color color: "white"
    property real strokeWidth: Math.max(1.6, Math.min(width, height) / 7)
    property bool animated: true
    // Drawing time of the whole tick, in ms.
    property int duration: 180
    // Wait before drawing starts (e.g. while the host's box fills).
    property int delay: 0
    // Time to wipe the tick back on uncheck; 0 removes it at once.
    property int eraseDuration: 0
    // 0 = nothing drawn, 1 = the whole tick. Follows `checked`; not a binding.
    property real progress: 0
    readonly property bool drawing: draw.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    property bool _ready: false

    implicitWidth: 12
    implicitHeight: 12

    Component.onCompleted: { progress = checked ? 1 : 0; _ready = true }

    onCheckedChanged: {
        const target = checked ? 1 : 0
        const time = checked ? duration : eraseDuration
        draw.stop()
        if (!_ready || !animated || !presentable || time <= 0) {
            progress = target
            return
        }
        stroke.from = progress
        stroke.to = target
        stroke.duration = time
        wait.duration = checked ? Math.max(0, delay) : 0
        draw.start()
    }
    onAnimatedChanged: if (!animated && draw.running) { draw.stop(); progress = checked ? 1 : 0 }
    onPresentableChanged: if (!presentable && draw.running) { draw.stop(); progress = checked ? 1 : 0 }

    SequentialAnimation {
        id: draw
        PauseAnimation { id: wait; duration: 0 }
        NumberAnimation {
            id: stroke
            target: root
            property: "progress"
            easing.type: Easing.OutCubic
        }
    }

    onProgressChanged: canvas.requestPaint()
    onColorChanged: canvas.requestPaint()
    onStrokeWidthChanged: canvas.requestPaint()

    Canvas {
        id: canvas
        anchors.fill: parent
        visible: root.progress > 0
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            if (root.progress <= 0)
                return
            const size = Math.min(width, height)
            const left = (width - size) / 2, top = (height - size) / 2
            // Short leg down to the elbow, long leg up to the tip.
            const a = [left + size * 0.16, top + size * 0.54]
            const b = [left + size * 0.41, top + size * 0.78]
            const c = [left + size * 0.86, top + size * 0.26]
            const first = Math.hypot(b[0] - a[0], b[1] - a[1])
            const second = Math.hypot(c[0] - b[0], c[1] - b[1])
            const drawn = (first + second) * Math.min(1, root.progress)
            ctx.strokeStyle = root.color
            ctx.lineWidth = root.strokeWidth
            ctx.lineCap = "round"
            ctx.lineJoin = "round"
            ctx.beginPath()
            ctx.moveTo(a[0], a[1])
            if (drawn <= first) {
                const t = drawn / first
                ctx.lineTo(a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t)
            } else {
                const t = (drawn - first) / second
                ctx.lineTo(b[0], b[1])
                ctx.lineTo(b[0] + (c[0] - b[0]) * t, b[1] + (c[1] - b[1]) * t)
            }
            ctx.stroke()
        }
    }
}
