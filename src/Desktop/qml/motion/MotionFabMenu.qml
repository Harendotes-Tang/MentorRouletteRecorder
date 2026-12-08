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
// A tap on the button (or Space while it has the keyboard focus) asks for the
// other state with toggled(open); a tap on an action (or Space on it) emits
// `actionTriggered` and asks to close with toggled(false); Esc asks to close
// an open menu. Closing from an action that has the keyboard focus moves the
// focus to the button first (the action hides with the menu). Return, Esc on
// a closed menu and every key while `interactive` is false go on to the parent.
// Assistive technology reads the button as `accessibleName` and each action
// by its name.
// The host writes `open` back, so its binding stays in place; a host that does
// not bind `open` sets `autoToggle: true` and the menu writes it itself
// (`interactive: false` turns input off). `actionDelegate` replaces the built-in glyphs; it is loaded inside the
// round action plate, and its parent (a Loader) carries `actionIndex` and
// `actionName`.
Item {
    id: root

    property bool open: false
    property bool interactive: true
    // True: taps also write `open` (only for a host that does not bind it).
    property bool autoToggle: false
    // Ring drawn around the button or action that has the keyboard focus.
    property color focusColor: "#8ab4f8"
    // What assistive technology calls the button; its checked state says
    // whether the menu is open.
    property string accessibleName: "Actions"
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
    // The user asked for `open` to become this value.
    signal toggled(bool open)

    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property bool plays: animated && presentable

    implicitWidth: 160
    implicitHeight: 130

    // Asks for `open` to become `next`; false (nothing asked) while input is
    // off or when it already is.
    function request(next) {
        if (!root.interactive || next === root.open)
            return false
        // An action hides as the menu closes: one that holds the keyboard
        // focus hands it to the button first, so the focus stays in the menu
        // instead of falling to the window.
        if (!next) {
            for (let i = 0; i < actionList.count; ++i) {
                const entry = actionList.itemAt(i)
                if (entry && entry.activeFocus) {
                    fab.forceActiveFocus()
                    break
                }
            }
        }
        root.toggled(next)
        if (root.autoToggle)
            root.open = next
        return true
    }
    // False (nothing done) while input is off or the menu is closed.
    function trigger(index, name) {
        if (!root.interactive || !root.open)
            return false
        root.actionTriggered(index, name)
        root.request(false)
        return true
    }

    Keys.onEscapePressed: event => { event.accepted = root.request(false) }
    onOpenChanged: {
        if (open && interactive && enabled && presentable)
            fab.forceActiveFocus()
    }

    function offsetOf(i) {
        if (actionOffsets && i < actionOffsets.length)
            return actionOffsets[i]
        const angle = (180 - 90 * i / Math.max(1, actions.length - 1)) * Math.PI / 180
        return [Math.cos(angle) * 1.8, -Math.sin(angle) * 1.8]
    }

    Repeater {
        id: actionList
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
            activeFocusOnTab: root.interactive && root.open
            Accessible.role: Accessible.Button
            Accessible.name: action.modelData
            Accessible.onPressAction: root.trigger(action.index, action.modelData)
            Keys.onSpacePressed: event => { event.accepted = root.trigger(action.index, action.modelData) }

            Behavior on progress {
                id: travel
                enabled: root.plays
                SequentialAnimation {
                    PauseAnimation { duration: travel.targetValue > 0.5 ? action.index * root.stagger : 0 }
                    NumberAnimation {
                        duration: travel.targetValue > 0.5 ? root.openDuration : root.closeDuration
                        easing.type: travel.targetValue > 0.5 ? Easing.OutCubic : Easing.OutQuad
                    }
                }
            }
            states: State {
                when: !travel.enabled
                PropertyChanges { action.progress: root.open ? 1 : 0 }
            }

            Rectangle {
                anchors.fill: parent
                radius: width / 2
                color: root.actionColor
                border.width: action.activeFocus ? 2 : 0
                border.color: root.focusColor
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
                onTapped: root.trigger(action.index, action.modelData)
            }
        }
    }

    // The button: a rounded square that becomes a circle while open.
    Rectangle {
        id: fab
        objectName: "motionFab"
        width: root.fabSize
        height: root.fabSize
        x: root.fabX - width / 2
        y: root.fabY - height / 2
        color: root.fabColor
        radius: root.open ? width / 2 : width * 0.3
        activeFocusOnTab: root.interactive
        Accessible.role: Accessible.Button
        Accessible.name: root.accessibleName
        Accessible.checkable: true
        Accessible.checked: root.open
        Accessible.onPressAction: root.request(!root.open)
        Accessible.onToggleAction: root.request(!root.open)
        Keys.onSpacePressed: event => { event.accepted = root.request(!root.open) }
        border.width: activeFocus ? 2 : 0
        border.color: root.focusColor
        Behavior on radius { id: roundBehavior; enabled: root.plays; NumberAnimation { duration: root.turnDuration * 2 / 3; easing.type: Easing.OutCubic } }

        // The plus; at 135 degrees it reads as a close mark.
        Item {
            id: mark
            anchors.centerIn: parent
            width: parent.width * 0.42
            height: width
            rotation: root.open ? 135 : 0
            Behavior on rotation { id: turnBehavior; enabled: root.plays; NumberAnimation { duration: root.turnDuration; easing.type: Easing.OutCubic } }
            Rectangle { anchors.centerIn: parent; width: parent.width; height: Math.max(1.2, root.fabSize / 16); radius: height / 2; color: root.fabIconColor }
            Rectangle { anchors.centerIn: parent; height: parent.height; width: Math.max(1.2, root.fabSize / 16); radius: width / 2; color: root.fabIconColor }
        }
        TapHandler {
            enabled: root.interactive
            onTapped: root.request(!root.open)
        }
        states: State {
            when: !roundBehavior.enabled && !turnBehavior.enabled
            PropertyChanges { fab.radius: root.open ? fab.width / 2 : fab.width * 0.3 }
            PropertyChanges { mark.rotation: root.open ? 135 : 0 }
        }
    }
    // Read-only views of the motion for hosts and tests.
    readonly property real markAngle: mark.rotation
    readonly property real fabRadius: fab.radius
}
