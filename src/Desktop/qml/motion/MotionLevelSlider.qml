pragma ComponentBehavior: Bound
import QtQuick

// A vertical pill slider (brightness, volume): the fill rises and falls from
// the bottom with a flat top edge, easing in and out, and the sun at the foot
// grows longer rays the higher the level. Dragging or clicking sets the
// level; while dragging the fill follows the pointer directly. Up/Right and
// Down/Left change it by `stepSize`, Home/End go to 0/1.
// Input asks for a level with moved(value); the host writes it back, so its
// binding on `value` stays in place. A host that does not bind `value` sets
// `autoToggle: true` and the slider writes it itself.
//   MotionLevelSlider { animated: <motion allowed>; value: brightness; onMoved: value => brightness = value }
// Reproduces UI Moments Issue 08, card 12 "Brightness".
Item {
    id: root

    property bool animated: true
    // 0..1.
    property real value: 0.5
    property bool interactive: true
    // True: input also writes `value` (only for a host that does not bind it).
    property bool autoToggle: false
    // One key press.
    property real stepSize: 0.1
    // Ring drawn around the slider while it has the keyboard focus.
    property color focusColor: "#8ab4f8"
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

    // The user asked for this level (0..1); `value` holds it only with autoToggle.
    signal moved(real value)

    implicitWidth: 48
    implicitHeight: 112

    activeFocusOnTab: interactive
    Accessible.role: Accessible.Slider
    Accessible.focusable: root.interactive
    Accessible.onIncreaseAction: root.request(root.value + root.stepSize)
    Accessible.onDecreaseAction: root.request(root.value - root.stepSize)
    // A key that would not change the level (Up at the top, Home at 0, any key
    // while input is off) goes on to the parent, so a list or scroll view
    // around the slider still moves.
    Keys.onUpPressed: event => { event.accepted = root.request(root.value + root.stepSize) }
    Keys.onRightPressed: event => { event.accepted = root.request(root.value + root.stepSize) }
    Keys.onDownPressed: event => { event.accepted = root.request(root.value - root.stepSize) }
    Keys.onLeftPressed: event => { event.accepted = root.request(root.value - root.stepSize) }
    Keys.onPressed: event => {
        if (event.key === Qt.Key_Home)
            event.accepted = root.request(0)
        else if (event.key === Qt.Key_End)
            event.accepted = root.request(1)
    }

    // Asks for `level` (kept within 0..1); false (nothing asked) while input
    // is off or when it is the current level.
    function request(level) {
        const next = Math.max(0, Math.min(1, level))
        if (!root.interactive || next === root.value)
            return false
        root.moved(next)
        if (root.autoToggle)
            root.value = next
        return true
    }

    Behavior on shownValue {
        id: glideBehavior
        enabled: root.animated && root.presentable && root.duration > 0 && !drag.pressed
        NumberAnimation { id: glide; duration: root.duration; easing.type: root.easingType }
    }
    // Disabling a Behavior alone leaves its running animation going; the
    // still state puts the level at its end at once.
    StateGroup {
        states: State {
            when: !glideBehavior.enabled
            PropertyChanges { root.shownValue: Math.max(0, Math.min(1, root.value)) }
        }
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
        onPressed: mouse => root.request(levelAt(mouse.y))
        onPositionChanged: mouse => { if (pressed) root.request(levelAt(mouse.y)) }
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: -3
        radius: track.radius + 3
        color: "transparent"
        border.width: 2
        border.color: root.focusColor
        visible: root.activeFocus
    }
}
