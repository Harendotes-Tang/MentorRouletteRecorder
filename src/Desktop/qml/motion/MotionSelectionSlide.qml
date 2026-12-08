import QtQuick

// One highlight that glides from the last chosen cell to the next (a day in a
// calendar, a tab, a segment), instead of each cell switching its own plate.
// Give it the chosen cell's box in this item's parent coordinates; `shown`
// false hides it (nothing chosen in view). The first placement and a placement
// after being hidden are immediate - only a move between two cells glides.
//
//     MotionSelectionSlide { targetX: cell.x; targetY: cell.y; targetWidth: cell.width; targetHeight: cell.height }
//
// Reproduces UI Moments Issue 08, card 02 "Day Picker": the plate's leading
// edge leaves first and the trailing edge follows `lag` ms later, so the plate
// stretches along the way (about 1.4 x its width on a four-day jump), lands a
// few pixels past the new day and settles back.
//
// cover(x, width) tells a cell how much of it the plate covers right now, so a
// label on top can switch to its "on plate" colour as the plate passes.
Rectangle {
    id: root

    property real targetX: 0
    property real targetY: 0
    property real targetWidth: 0
    property real targetHeight: 0
    property bool shown: true
    property bool animated: true
    property int duration: 300
    // The trailing edge starts this much later than the leading one; 0 = rigid plate.
    property int lag: 20
    // Easing.Bezier control points (x1, y1, x2, y2, 1, 1); y above 1 overshoots.
    // The default lands about 4 % of the way past the cell and settles back, and with
    // `lag` stretches the plate by about a fifth of the distance travelled, on both axes
    // (a move to another row stretches it vertically, a diagonal one both ways).
    property var easingCurve: [0.3, 0.8, 0.2, 1.18, 1.0, 1.0]
    // Glides only once it has rested on a cell while shown.
    property bool settled: false
    readonly property bool gliding: glide.running
    // A minimised window stops a glide too (hiding the plate already does, through `settled`).
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property bool glides: animated && duration > 0 && settled && shown && presentable

    // Edges the plate left from and is heading to, and how far each edge has gone.
    // Plain values set by retarget(), never bound to the targets.
    property real fromLeft: 0
    property real fromRight: 0
    property real fromTop: 0
    property real fromBottom: 0
    property real toLeft: 0
    property real toRight: 0
    property real toTop: 0
    property real toBottom: 0
    property real leadT: 1
    property real trailT: 1

    readonly property real leftEdge: fromLeft + (toLeft - fromLeft) * (toLeft < fromLeft ? leadT : trailT)
    readonly property real rightEdge: fromRight + (toRight - fromRight) * (toRight > fromRight ? leadT : trailT)
    readonly property real topEdge: fromTop + (toTop - fromTop) * (toTop < fromTop ? leadT : trailT)
    readonly property real bottomEdge: fromBottom + (toBottom - fromBottom) * (toBottom > fromBottom ? leadT : trailT)

    // Share (0-1) of the horizontal span [cellX, cellX + cellWidth] under the plate now.
    function cover(cellX, cellWidth) {
        if (!visible || cellWidth <= 0)
            return 0
        const overlap = Math.min(rightEdge, cellX + cellWidth) - Math.max(leftEdge, cellX)
        return Math.max(0, Math.min(1, overlap / cellWidth))
    }

    function retarget() {
        const left = targetX, right = targetX + targetWidth
        const top = targetY, bottom = targetY + targetHeight
        if (left === toLeft && right === toRight && top === toTop && bottom === toBottom)
            return
        if (!glides) {
            glide.stop()
            fromLeft = left; fromRight = right; fromTop = top; fromBottom = bottom
            toLeft = left; toRight = right; toTop = top; toBottom = bottom
            leadT = 1; trailT = 1
            return
        }
        // Leave from wherever the plate is drawn now (also mid-glide).
        const nowLeft = leftEdge, nowRight = rightEdge, nowTop = topEdge, nowBottom = bottomEdge
        glide.stop()
        fromLeft = nowLeft; fromRight = nowRight; fromTop = nowTop; fromBottom = nowBottom
        toLeft = left; toRight = right; toTop = top; toBottom = bottom
        leadT = 0; trailT = 0
        glide.start()
    }

    visible: shown && targetWidth > 0 && targetHeight > 0
    x: leftEdge
    y: topEdge
    width: rightEdge - leftEdge
    height: bottomEdge - topEdge

    Component.onCompleted: retarget()
    onTargetXChanged: Qt.callLater(retarget)
    onTargetYChanged: Qt.callLater(retarget)
    onTargetWidthChanged: Qt.callLater(retarget)
    onTargetHeightChanged: Qt.callLater(retarget)
    onGlidesChanged: if (!glides && glide.running) { glide.stop(); leadT = 1; trailT = 1 }
    onVisibleChanged: settled = false
    Timer { interval: 0; running: root.visible && !root.settled; onTriggered: root.settled = true }

    ParallelAnimation {
        id: glide
        NumberAnimation {
            target: root; property: "leadT"; from: 0; to: 1
            duration: root.duration
            easing.type: Easing.Bezier; easing.bezierCurve: root.easingCurve
        }
        SequentialAnimation {
            PauseAnimation { duration: Math.max(0, root.lag) }
            NumberAnimation {
                target: root; property: "trailT"; from: 0; to: 1
                duration: root.duration
                easing.type: Easing.Bezier; easing.bezierCurve: root.easingCurve
            }
        }
        onStopped: { root.leadT = 1; root.trailT = 1 }
    }
}
