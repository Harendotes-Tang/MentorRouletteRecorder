import QtQuick
import QtQuick.Templates as T
import MentorRecorder 1.0

// `.sw`: 40x22 square-ish inset track in the eorzea style; in the classic one
// workbench's 36x20 pill, neutral-300 when off, accent when on, with a 16 px
// white knob.
FocusScope {
    id: root
    readonly property bool feedbackVisible: visible && (!Window.window || Window.window.visible)


    property string accessibleName: ""
    activeFocusOnTab: enabled

    // A pure view of the owning setting. The switch does NOT flip itself:
    // assigning to `checked` from inside destroys the caller's binding for
    // good, after which the knob shows the last tap instead of the stored
    // value, and a rejected, clamped or externally made change is never drawn.
    property bool checked: false

    /// Emitted with the value the user asked for. The owner writes it; the
    /// binding on checked brings it back.
    signal toggled(bool checked)

    // `.sw:active::after`: the knob stretches from 16 to 20 px while pressed,
    // growing away from the side it rests on.
    readonly property bool pressed: activation.pressed
    readonly property int knobSize: 16

    implicitWidth: Theme.eorzea ? 40 : 36
    implicitHeight: Theme.eorzea ? 22 : 20
    opacity: enabled ? 1.0 : 0.4

    // UI Moments card 04 (motion/MotionToggle, reproduced here for the two
    // styles' track and knob): the whole track takes the "on" colour in half the
    // knob's time, the knob slides across in ~300 ms and is about a third wider
    // mid-way, and its colour follows more slowly. No ink spreads from the knob.
    // 0 = off, 1 = on.
    // Set imperatively (settle() / the animations below), never bound: a
    // binding would jump to the end before the motion could start.
    property real travel: 0
    property real fill: 0
    property real shade: 0
    Component.onCompleted: settle()
    readonly property int travelDuration: 300
    readonly property real stretch: 0.32
    readonly property bool moving: travelMotion.running || fillMotion.running || shadeMotion.running
    readonly property bool plays: feedbackVisible && Theme.motion

    function mix(from, to, t) {
        // A colour written as text ("#8f97a6") has no channels to read: without the
        // conversion the result is no colour at all and the part is not drawn.
        const a = Qt.color(from), b = Qt.color(to)
        return Qt.rgba(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
                       a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t)
    }

    // Each motion leaves from what is drawn now, so a quick second flip turns
    // back mid-way; without motion (or unseen) the values are simply there.
    function settle() {
        travelMotion.stop()
        fillMotion.stop()
        shadeMotion.stop()
        travel = checked ? 1 : 0
        fill = checked ? 1 : 0
        shade = checked ? 1 : 0
    }
    onCheckedChanged: {
        if (!plays) {
            settle()
            return
        }
        // The end value is set here, not bound: a binding on `to` may still hold the
        // old value when this handler runs, and the motion would go nowhere.
        const end = checked ? 1 : 0
        travelMotion.to = end
        fillMotion.to = end
        shadeMotion.to = end
        travelMotion.restart()
        fillMotion.restart()
        shadeMotion.restart()
    }
    onPlaysChanged: if (!plays) settle()

    NumberAnimation {
        id: travelMotion
        target: root; property: "travel"
        duration: root.travelDuration
        easing.type: Easing.InOutCubic
    }
    NumberAnimation {
        id: fillMotion
        target: root; property: "fill"
        duration: root.travelDuration / 2
        easing.type: Easing.OutQuad
    }
    NumberAnimation {
        id: shadeMotion
        target: root; property: "shade"
        duration: root.travelDuration * 4 / 3
        easing.type: Easing.InOutQuad
    }

    Rectangle {
        id: track
        objectName: "toggleTrack"

        anchors.fill: parent
        radius: Theme.eorzea ? Theme.radiusS : height / 2
        color: Theme.eorzea
            ? root.mix(Theme.insetBackgroundStrong, Theme.switchTrackOn, root.fill)
            : root.mix(Theme.neutral300, Theme.accent, root.fill)
        border.width: Theme.eorzea ? 1 : 0
        border.color: root.mix(Theme.border, Theme.gold3, root.fill)
    }

    // box-shadow: 0 1px 3px rgba(0,0,0,.2) under the classic knob.
    Rectangle {
        visible: !Theme.eorzea
        width: knob.width
        height: knob.height
        radius: knob.radius
        x: knob.x
        y: knob.y + 1
        color: "#33000000"
    }

    Rectangle {
        id: knob
        objectName: "toggleKnob"

        // Wider mid-travel (card 04), never past the track ends; held, it also
        // stretches by 4 px away from the side it rests on (`.sw:active::after`).
        property real held: Theme.motion && root.pressed ? 4 : 0
        readonly property real extra: root.knobSize * root.stretch
            * Math.sin(Math.PI * Math.max(0, Math.min(1, root.travel)))
        width: root.knobSize + held + extra
        height: root.knobSize
        radius: Theme.eorzea ? Theme.radiusXxs : height / 2
        y: (root.height - height) / 2
        x: 2 + (root.width - 4 - width) * root.travel
        gradient: Gradient {
            GradientStop {
                position: 0.0
                color: Theme.eorzea ? root.mix("#8f97a6", Theme.switchKnobTop, root.shade) : "#ffffff"
            }
            GradientStop {
                position: 1.0
                color: Theme.eorzea ? root.mix("#5a6272", Theme.switchKnobBottom, root.shade) : "#ffffff"
            }
        }

        Behavior on held { enabled: root.plays;
            NumberAnimation { id: knobHoldMotion
                duration: Math.round(Theme.motionControl * 0.75)
                easing.type: Easing.Bezier
                easing.bezierCurve: Theme.curveStandard
            }
        }
    }

    // `.sw:hover { filter: brightness(.96) }`: a 4 % black veil over the whole
    // switch. It fades by opacity, never by colour.
    Rectangle {
        anchors.fill: parent
        radius: track.radius
        color: "#0a000000"
        visible: opacity > 0
        opacity: hover.hovered && root.enabled ? 1 : 0
        Behavior on opacity { enabled: root.feedbackVisible && Theme.motion; SmoothedAnimation { velocity: -1; id: hoverOpacityMotion; duration: root.feedbackVisible ? Theme.motionControl : 0 } }
    }

    HoverHandler {
        id: hover
    }

    // Native checkbox owns Space, press/release cancellation and accessibility.
    // Returning the owner's current value preserves rejected/asynchronous writes
    // instead of leaving an optimistic checked state inside the visual control.
    T.CheckBox {
        id: activation
        objectName: "toggleActivation"
        anchors.fill: parent
        focus: true
        focusPolicy: Qt.NoFocus
        checked: root.checked
        Accessible.name: root.accessibleName
        nextCheckState: function() {
            root.toggled(!root.checked)
            return root.checked ? Qt.Checked : Qt.Unchecked
        }
    }

    // Retain the record wizard's existing Return shortcut at the shared control.
    Keys.onReturnPressed: function(event) {
        if (!event.isAutoRepeat)
            root.toggled(!root.checked)
    }

    Rectangle {
        objectName: "toggleFocusRing"
        anchors.fill: parent
        anchors.margins: -3
        radius: track.radius + 3
        color: "transparent"
        border.width: 2
        border.color: Theme.eorzea ? Theme.gold2 : Theme.accent
        visible: root.activeFocus
    }
}
