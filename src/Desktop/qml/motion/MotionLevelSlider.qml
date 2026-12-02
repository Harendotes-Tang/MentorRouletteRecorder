import QtQuick

// A vertical pill slider (brightness, volume): the fill rises and falls from
// the bottom with a flat top edge, easing in and out, and the sun at the foot
// grows longer rays the higher the level. Dragging or clicking sets the
// level; while dragging the fill follows the pointer directly.
//   MotionLevelSlider { animated: <motion allowed>; value: 0.5; onMoved: brightness = value }
// Reproduces UI Moments Issue 08, card 12 "Brightness".
Item {
    id: root

    property bool animated: true
    // 0..1.
    property real value: 0.5
    property bool interactive: true
    property color trackColor: "#3a3a3f"
    property color fillColor: "#e9e9ec"
    property color iconColor: "#1c1c22"
    property bool showIcon: true
    property int duration: 550
    property int easingType: Easing.InOutCubic

    // The level drawn (follows `value`, gliding when animated).
    property real shownValue: Math.max(0, Math.min(1, value))
    readonly property bool gliding: glide.running
    readonly property bool dragging: drag.pressed
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    // The user moved the level; `value` already holds the new level.
    signal moved()

    implicitWidth: 48
    implicitHeight: 112

    Behavior on shownValue {
        enabled: root.animated && root.presentable && root.duration > 0 && !drag.pressed
        NumberAnimation { id: glide; duration: root.duration; easing.type: root.easingType }
    }

    Rectangle {
        id: track
        anchors.fill: parent
        radius: Math.min(width, height) / 2
        color: root.trackColor
    }
    // Fill: a pill the size of the track, seen through a window that grows
    // from the bottom, so the top edge is flat and the corners follow the track.
    Item {
        objectName: "motionLevelFill"
        width: parent.width
        height: Math.max(0, parent.height * root.shownValue)
        y: parent.height - height
        clip: true
        Rectangle {
            width: track.width
            height: track.height
            y: parent.height - height
            radius: track.radius
            color: root.fillColor
        }
    }

    // Sun: a centre disc and eight rays whose length follows the level.
    Item {
        id: sun
        objectName: "motionLevelSun"
        visible: root.showIcon
        width: root.width * 0.5
        height: width
        anchors.horizontalCenter: parent.horizontalCenter
        y: root.height - root.width * 0.5 - height / 2
        readonly property real disc: width * 0.32
        readonly property real rayStart: width * 0.27
        readonly property real rayLength: width * (0.08 + 0.14 * root.shownValue)

        Rectangle {
            anchors.centerIn: parent
            width: sun.disc
            height: width
            radius: width / 2
            color: root.iconColor
        }
        Repeater {
            model: 8
            delegate: Item {
                id: ray
                required property int index
                anchors.fill: parent
                rotation: index * 45
                Rectangle {
                    x: (sun.width - width) / 2
                    y: sun.height / 2 - sun.rayStart - sun.rayLength
                    width: Math.max(1.5, sun.width * 0.07)
                    height: sun.rayLength
                    radius: width / 2
                    color: root.iconColor
                }
            }
        }
    }

    MouseArea {
        id: drag
        anchors.fill: parent
        enabled: root.interactive
        function levelAt(py) {
            return Math.max(0, Math.min(1, 1 - py / height))
        }
        onPressed: mouse => { root.value = levelAt(mouse.y); root.moved() }
        onPositionChanged: mouse => { if (pressed) { root.value = levelAt(mouse.y); root.moved() } }
    }
}
