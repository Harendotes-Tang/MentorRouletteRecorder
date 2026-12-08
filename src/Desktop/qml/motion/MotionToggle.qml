import QtQuick

// A switch: track plus knob. Turning on, the track takes the accent colour
// almost at once while the knob slides across, stretching a little on the way,
// and darkens so it sits in the coloured track as a dark disc with a bright rim;
// turning off runs the same backwards.
//
//     MotionToggle { checked: settings.sync; onToggled: checked => settings.sync = checked }
//
// A click or Space asks for the other state with toggled(checked); the host
// writes it back, so its binding on `checked` stays in place. A host that
// does not bind `checked` sets `autoToggle: true` and the switch flips itself.
// Return is left to the host (a dialog's default button), like Qt's Switch.
// Give the instance an `Accessible.name`; the role and state are set here.
//
// Reproduces UI Moments Issue 08, card 04 "Toggle": track tint ~150 ms, knob
// travel ~300 ms with the knob about a third wider mid-way, knob colour light ->
// dark over ~400 ms. `spread: true` instead grows the on colour out of the knob
// (MotionInkFill); the video shows a whole-track tint, so it is off by default.
//
// Host contract (MotionKit): bind `animated` to the application's own "motion
// allowed" switch; with it false the switch shows its end state at once.
Item {
    id: root

    property bool checked: false
    // Clicks and keys emit toggled(); false = the host handles input.
    property bool interactive: true
    // True: the switch also writes `checked` (only for a host that does not bind it).
    property bool autoToggle: false
    // Ring drawn around the switch while it has the keyboard focus.
    property color focusColor: "#8ab4f8"
    property bool animated: true
    property int duration: 300
    property color trackColor: "#3a3b41"
    property color onColor: "#ecb6e8"
    property color knobColor: "#eeeef2"
    property color knobOnColor: "#141418"
    // Gap between the knob and the track edge (the rim around the "on" knob).
    property real inset: 3
    // Extra knob width mid-travel, as a share of the knob size.
    property real stretch: 0.32
    property bool spread: false

    // 0 = off, 1 = on: knob position, track tint, knob colour.
    property real travel: checked ? 1 : 0
    property real fill: checked ? 1 : 0
    property real shade: checked ? 1 : 0
    readonly property bool moving: slide.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property bool plays: animated && duration > 0 && presentable
    readonly property real knobSize: height - inset * 2

    // The user asked for `checked` to become this value.
    signal toggled(bool checked)

    implicitWidth: 44
    implicitHeight: 24

    activeFocusOnTab: interactive
    Accessible.role: Accessible.CheckBox
    Accessible.checkable: true
    Accessible.checked: root.checked
    Accessible.focusable: root.interactive
    Accessible.onPressAction: root.flip()
    Accessible.onToggleAction: root.flip()
    // Space while input is off goes on to the parent, like every other key.
    Keys.onSpacePressed: event => { event.accepted = root.flip() }

    // Asks for the other state; false (nothing asked) while input is off.
    function flip() {
        if (!root.interactive)
            return false
        const next = !root.checked
        root.toggled(next)
        if (root.autoToggle)
            root.checked = next
        return true
    }

    function mix(a, b, t) {
        return Qt.rgba(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
                       a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t)
    }

    Behavior on travel { id: travelBehavior; enabled: root.plays; NumberAnimation { id: slide; duration: root.duration; easing.type: Easing.InOutCubic } }
    Behavior on fill { id: fillBehavior; enabled: root.plays; NumberAnimation { duration: root.duration / 2; easing.type: Easing.OutQuad } }
    Behavior on shade { id: shadeBehavior; enabled: root.plays; NumberAnimation { duration: root.duration * 4 / 3; easing.type: Easing.InOutQuad } }
    StateGroup {
        states: State {
            when: !travelBehavior.enabled && !fillBehavior.enabled && !shadeBehavior.enabled
            PropertyChanges {
                root.travel: root.checked ? 1 : 0
                root.fill: root.checked ? 1 : 0
                root.shade: root.checked ? 1 : 0
            }
        }
    }

    Rectangle {
        id: track
        anchors.fill: parent
        radius: height / 2
        color: root.spread ? root.trackColor : root.mix(root.trackColor, root.onColor, root.fill)

        MotionInkFill {
            visible: root.spread && progress > 0
            color: root.onColor
            progress: root.fill
            restX: root.inset
            restY: root.inset
            restSize: root.knobSize
        }
    }

    Rectangle {
        id: knob
        // Wider in the middle of the travel, never past the track ends.
        readonly property real extra: root.knobSize * root.stretch * Math.sin(Math.PI * Math.max(0, Math.min(1, root.travel)))
        width: root.knobSize + extra
        height: root.knobSize
        radius: height / 2
        x: root.inset + (root.width - root.inset * 2 - width) * root.travel
        y: root.inset
        color: root.mix(root.knobColor, root.knobOnColor, root.shade)
        antialiasing: true
    }

    MouseArea {
        anchors.fill: parent
        enabled: root.interactive
        cursorShape: Qt.PointingHandCursor
        onClicked: root.flip()
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: -3
        radius: height / 2
        color: "transparent"
        border.width: 2
        border.color: root.focusColor
        visible: root.activeFocus
    }
}
