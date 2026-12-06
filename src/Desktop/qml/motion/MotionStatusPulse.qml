import QtQuick

// 扩散的提示环独立于静态标记，不改变标记的尺寸或位置。
Rectangle {
    id: pulse

    required property bool active
    required property color ringColor
    readonly property bool running: beat.running

    height: width
    radius: width / 2
    border.width: 1
    border.color: ringColor
    color: "transparent"
    opacity: 0

    SequentialAnimation {
        id: beat
        running: pulse.active && pulse.visible && (!pulse.Window.window
            || (pulse.Window.window.visible && pulse.Window.window.visibility !== Window.Minimized))
        loops: Animation.Infinite
        ParallelAnimation {
            NumberAnimation { target: pulse; property: "scale"; from: 1; to: 1.65; duration: 1050; easing.type: Easing.OutCubic }
            NumberAnimation { target: pulse; property: "opacity"; from: 0.65; to: 0; duration: 1050 }
        }
        PauseAnimation { duration: 450 }
        onStopped: pulse.opacity = 0
    }
}
