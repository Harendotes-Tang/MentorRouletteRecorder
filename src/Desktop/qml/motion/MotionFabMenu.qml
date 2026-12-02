pragma ComponentBehavior: Bound

import QtQuick

// A floating action button that opens a small fan of actions: the button
// rounds from a rounded square into a circle while its plus turns 135 degrees
// into a close mark, and the actions spring out of it one after the other to
// the left and above. Closing pulls them back in together.
//   MotionFabMenu { width: 160; height: 130; actions: ["edit", "camera", "download"]; onActionTriggered: (i, name) => ... }
// Reproduces UI Moments Issue 08, card 35 "FAB Menu": opening takes ~0.4 s -
// the pencil (left) leaves first, the camera (up-left) ~70 ms later, the
// download (above) last, each easing into place in ~250 ms; closing takes
// ~150 ms with all three at once. The positions are the card's.
// Without a host, a tap on the button toggles `open` and a tap on an action
// emits `actionTriggered` and closes the menu (`interactive: false` turns this
// off). `actionDelegate` replaces the built-in glyphs; it is loaded inside the
// round action plate, and its parent (a Loader) carries `actionIndex` and
// `actionName`.
Item {
    id: root

    property bool open: false
    property bool interactive: true
    property bool animated: true
    // Names of the actions; "edit", "camera" and "download" have built-in glyphs.
    property var actions: ["edit", "camera", "download"]
    // Where each action rests, relative to the button's centre, in button sizes.
    // Actions beyond this list are laid on an arc to the left and above.
    property var actionOffsets: [[-1.92, 0.13], [-1.40, -1.25], [-0.10, -1.60]]
    property Component actionDelegate: null
    // The button's centre in this item.
    property real fabX: width / 2
    property real fabY: height / 2
    property real fabSize: 32
    property real actionSize: Math.round(fabSize * 0.76)
    property color fabColor: "#ececf0"
    property color fabIconColor: "#1b1b20"
    property color actionColor: "#2a2a31"
    property color actionIconColor: "#d6d6dc"
    property int openDuration: 260
    property int stagger: 70
    property int closeDuration: 150
    property int turnDuration: 300

    signal actionTriggered(int index, string name)

    implicitWidth: 160
    implicitHeight: 130

    function offsetOf(i) {
        if (actionOffsets && i < actionOffsets.length)
            return actionOffsets[i]
        const angle = (180 - 90 * i / Math.max(1, actions.length - 1)) * Math.PI / 180
        return [Math.cos(angle) * 1.8, -Math.sin(angle) * 1.8]
    }

    Repeater {
        model: root.actions
        Item {
            id: action
            required property int index
            required property string modelData
            // 0 = inside the button, 1 = at its place.
            property real progress: root.open ? 1 : 0
            readonly property var offset: root.offsetOf(index)

            width: root.actionSize
            height: root.actionSize
            x: root.fabX + offset[0] * root.fabSize * progress - width / 2
            y: root.fabY + offset[1] * root.fabSize * progress - height / 2
            opacity: Math.min(1, progress * 1.6)
            scale: 0.4 + 0.6 * progress
            visible: progress > 0

            // Decided by the value being animated to: the Behavior starts before
            // bindings on `open` elsewhere have been updated.
            Behavior on progress {
                id: travel
                enabled: root.animated
                SequentialAnimation {
                    PauseAnimation { duration: travel.targetValue > 0.5 ? action.index * root.stagger : 0 }
                    NumberAnimation {
                        duration: travel.targetValue > 0.5 ? root.openDuration : root.closeDuration
                        easing.type: travel.targetValue > 0.5 ? Easing.OutCubic : Easing.OutQuad
                    }
                }
            }

            Rectangle {
                anchors.fill: parent
                radius: width / 2
                color: root.actionColor
            }
            Loader {
                readonly property int actionIndex: action.index
                readonly property string actionName: action.modelData
                anchors.fill: parent
                sourceComponent: root.actionDelegate
            }
            Canvas {
                id: glyph
                visible: root.actionDelegate === null
                anchors.centerIn: parent
                width: parent.width * 0.5
                height: width
                Component.onCompleted: requestPaint()
                onPaint: {
                    const ctx = getContext("2d")
                    ctx.reset()
                    const s = width
                    ctx.strokeStyle = root.actionIconColor
                    ctx.fillStyle = root.actionIconColor
                    ctx.lineWidth = Math.max(1, s / 9)
                    ctx.lineCap = "round"
                    ctx.lineJoin = "round"
                    ctx.beginPath()
                    if (action.modelData === "edit") {
                        ctx.moveTo(s * 0.18, s * 0.82); ctx.lineTo(s * 0.22, s * 0.62)
                        ctx.lineTo(s * 0.66, s * 0.18); ctx.lineTo(s * 0.82, s * 0.34)
                        ctx.lineTo(s * 0.38, s * 0.78); ctx.closePath()
                        ctx.stroke()
                    } else if (action.modelData === "camera") {
                        ctx.moveTo(s * 0.1, s * 0.32); ctx.lineTo(s * 0.32, s * 0.32); ctx.lineTo(s * 0.4, s * 0.2)
                        ctx.lineTo(s * 0.6, s * 0.2); ctx.lineTo(s * 0.68, s * 0.32); ctx.lineTo(s * 0.9, s * 0.32)
                        ctx.lineTo(s * 0.9, s * 0.82); ctx.lineTo(s * 0.1, s * 0.82); ctx.closePath()
                        ctx.stroke()
                        ctx.beginPath(); ctx.arc(s * 0.5, s * 0.56, s * 0.15, 0, Math.PI * 2); ctx.stroke()
                    } else if (action.modelData === "download") {
                        ctx.moveTo(s * 0.5, s * 0.1); ctx.lineTo(s * 0.5, s * 0.62)
                        ctx.moveTo(s * 0.28, s * 0.42); ctx.lineTo(s * 0.5, s * 0.64); ctx.lineTo(s * 0.72, s * 0.42)
                        ctx.moveTo(s * 0.18, s * 0.88); ctx.lineTo(s * 0.82, s * 0.88)
                        ctx.stroke()
                    } else {
                        ctx.arc(s * 0.5, s * 0.5, s * 0.14, 0, Math.PI * 2)
                        ctx.fill()
                    }
                }
            }
            TapHandler {
                enabled: root.interactive && root.open
                onTapped: { root.actionTriggered(action.index, action.modelData); root.open = false }
            }
        }
    }

    // The button: a rounded square that becomes a circle while open.
    Rectangle {
        id: fab
        width: root.fabSize
        height: root.fabSize
        x: root.fabX - width / 2
        y: root.fabY - height / 2
        color: root.fabColor
        radius: root.open ? width / 2 : width * 0.3
        Behavior on radius { enabled: root.animated; NumberAnimation { duration: root.turnDuration * 2 / 3; easing.type: Easing.OutCubic } }

        // The plus; at 135 degrees it reads as a close mark.
        Item {
            id: mark
            anchors.centerIn: parent
            width: parent.width * 0.42
            height: width
            rotation: root.open ? 135 : 0
            Behavior on rotation { enabled: root.animated; NumberAnimation { duration: root.turnDuration; easing.type: Easing.OutCubic } }
            Rectangle { anchors.centerIn: parent; width: parent.width; height: Math.max(1.2, root.fabSize / 16); radius: height / 2; color: root.fabIconColor }
            Rectangle { anchors.centerIn: parent; height: parent.height; width: Math.max(1.2, root.fabSize / 16); radius: width / 2; color: root.fabIconColor }
        }
        TapHandler {
            enabled: root.interactive
            onTapped: root.open = !root.open
        }
    }
    // Read-only views of the motion for hosts and tests.
    readonly property real markAngle: mark.rotation
    readonly property real fabRadius: fab.radius
}
