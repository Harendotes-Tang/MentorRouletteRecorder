import QtQuick

// A ring of short sparks flying out from the centre and thinning to nothing: the
// answer to a tap that gave something (a like, a favourite). Input-transparent;
// nothing is painted or animated once it has finished or its view is hidden.
//
// Host contract (MotionKit): bind `animated` to the application's own "motion
// allowed" switch; call burst() when the action has taken effect.
Item {
    id: root

    property color color: "#3b82f6"
    property bool animated: true
    property int duration: 520
    property int sparks: 8
    property real strokeWidth: 1.6

    property real phase: 0
    readonly property bool running: flight.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    function burst() {
        if (animated && duration > 0 && presentable)
            flight.restart()
    }

    onPhaseChanged: canvas.requestPaint()
    onPresentableChanged: if (!presentable) flight.stop()
    onAnimatedChanged: if (!animated) flight.stop()

    NumberAnimation {
        id: flight
        target: root
        property: "phase"
        from: 0
        to: 1
        duration: root.duration
        easing.type: Easing.OutCubic
    }

    Canvas {
        id: canvas
        anchors.fill: parent
        visible: root.running

        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const reach = Math.min(width, height) / 2
            ctx.strokeStyle = root.color
            ctx.lineCap = "round"
            ctx.lineWidth = root.strokeWidth
            for (let index = 0; index < root.sparks; ++index) {
                // Alternate sparks are shorter and start a little later, so the
                // ring does not read as a drawn star.
                const late = index % 2 === 1
                const age = Math.max(0, Math.min(1, late ? root.phase * 1.15 - 0.15 : root.phase))
                if (age <= 0)
                    continue
                const angle = Math.PI * 2 * index / root.sparks - Math.PI / 2
                const head = reach * (0.42 + 0.58 * age)
                const length = reach * (late ? 0.16 : 0.26) * (1 - age)
                ctx.globalAlpha = Math.min(1, (1 - age) * 3)
                ctx.beginPath()
                ctx.moveTo(width / 2 + Math.cos(angle) * (head - length), height / 2 + Math.sin(angle) * (head - length))
                ctx.lineTo(width / 2 + Math.cos(angle) * head, height / 2 + Math.sin(angle) * head)
                ctx.stroke()
            }
        }
    }
}
