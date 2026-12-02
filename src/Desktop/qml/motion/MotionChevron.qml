import QtQuick

// A down chevron that turns half a turn to point up while `open`, and back on
// close - always through "pointing left", as on UI Moments Issue 08, card 32
// "Dropdown" (~200 ms each way).
//   MotionChevron { width: 12; height: 12; open: popup.visible; color: "white" }
Item {
    id: root

    property bool open: false
    property color color: "white"
    property real strokeWidth: Math.max(1.2, Math.min(width, height) / 7)
    property bool animated: true
    property int duration: 200
    // 0 = pointing down, 180 = pointing up.
    readonly property real angle: glyph.rotation
    readonly property bool turning: turn.running

    implicitWidth: 12
    implicitHeight: 12

    onColorChanged: glyph.requestPaint()
    onStrokeWidthChanged: glyph.requestPaint()

    Canvas {
        id: glyph
        readonly property real side: Math.min(root.width, root.height)
        width: side
        height: side
        anchors.centerIn: parent
        rotation: root.open ? 180 : 0
        Behavior on rotation {
            enabled: root.animated
            NumberAnimation { id: turn; duration: root.duration; easing.type: Easing.OutCubic }
        }
        onWidthChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const s = width
            ctx.strokeStyle = root.color
            ctx.lineWidth = root.strokeWidth
            ctx.lineCap = "round"
            ctx.lineJoin = "round"
            ctx.beginPath()
            ctx.moveTo(s * 0.22, s * 0.38)
            ctx.lineTo(s * 0.5, s * 0.64)
            ctx.lineTo(s * 0.78, s * 0.38)
            ctx.stroke()
        }
    }
}
