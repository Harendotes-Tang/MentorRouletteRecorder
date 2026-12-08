import QtQuick

// A ring that fills clockwise from the top to `ratio` and glides to each new
// value. Put the figure in its centre yourself (it fills the item); bind it to
// `shownPercent` so the figure counts along with the arc while it glides.
// Usage:
//   MotionRing {
//       width: 64; height: 64; ratio: 0.67
//       MotionRollingNumber { anchors.centerIn: parent; text: parent.shownPercent + "%" }
//   }
// Reproduces UI Moments Issue 08, card 16 "Percent": round-capped arc from the
// top over a faint full track; at 0 % the round cap is still drawn as a dot at
// the top; the centre figure always shows the value of the drawn arc.
Item {
    id: root

    property real ratio: 0
    property color color: "#3b82f6"
    property color trackColor: "#22888888"
    property real lineWidth: Math.max(2, Math.min(width, height) / 10)
    property bool animated: true
    property int duration: 600
    // Draw the round cap as a dot at the top when the ratio is 0 (card 16).
    property bool capAtZero: true
    // A ratio that is no number (done / total with total 0) shows 0 %.
    readonly property real targetRatio: isFinite(ratio) ? Math.max(0, Math.min(1, ratio)) : 0
    property real shownRatio: targetRatio
    // The drawn arc as a whole percent, for the figure in the middle.
    readonly property int shownPercent: Math.round(shownRatio * 100)
    readonly property bool gliding: glide.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    implicitWidth: 48
    implicitHeight: 48

    Behavior on shownRatio {
        id: glideBehavior
        enabled: root.animated && root.duration > 0 && root.presentable
        NumberAnimation { id: glide; duration: root.duration; easing.type: Easing.OutCubic }
    }
    // Disabling a Behavior alone leaves its current job running. Enter the
    // static state after it is disabled, so the bound value takes effect now.
    StateGroup {
        states: State {
            when: !glideBehavior.enabled
            PropertyChanges { root.shownRatio: root.targetRatio }
        }
    }
    onShownRatioChanged: canvas.requestPaint()
    onColorChanged: canvas.requestPaint()
    onTrackColorChanged: canvas.requestPaint()
    onLineWidthChanged: canvas.requestPaint()
    onCapAtZeroChanged: canvas.requestPaint()

    Canvas {
        id: canvas
        anchors.fill: parent
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const radius = Math.min(width, height) / 2 - root.lineWidth / 2
            ctx.lineWidth = root.lineWidth
            ctx.strokeStyle = root.trackColor
            ctx.beginPath()
            ctx.arc(width / 2, height / 2, radius, 0, Math.PI * 2, false)
            ctx.stroke()
            if (root.shownRatio <= 0) {
                if (!root.capAtZero)
                    return
                ctx.fillStyle = root.color
                ctx.beginPath()
                ctx.arc(width / 2, height / 2 - radius, root.lineWidth / 2, 0, Math.PI * 2, false)
                ctx.fill()
                return
            }
            ctx.strokeStyle = root.color
            ctx.lineCap = "round"
            ctx.beginPath()
            ctx.arc(width / 2, height / 2, radius, -Math.PI / 2, -Math.PI / 2 + Math.PI * 2 * root.shownRatio, false)
            ctx.stroke()
        }
    }
}
