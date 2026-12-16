import QtQuick
import MentorRecorder 1.0
import "Lucide.js" as Lucide

// `.chip`: a tag-shaped toggle used by the history filter row. Classic is a
// 4x8-padded fill plate with a 4 px radius; accent-100 + accent when on.
Rectangle {
    id: root

    property string text: ""
    // A pure view of the owner's state, like ToggleSwitch: the chip never flips
    // itself, since assigning to `checked` from inside would destroy the
    // caller's binding for good (review L3-1).
    property bool checked: false
    // A chip that only removes a filter (e.g. the duty drill-down) shows a ×.
    property bool removable: false

    /// Emitted with the value the user asked for. The owner stores it; the
    /// binding on checked brings it back.
    signal toggled(bool checked)
    // Emitted instead of toggled when the chip is removable.
    signal removed()

    implicitHeight: Theme.eorzea ? 28 : 22
    implicitWidth: label.implicitWidth + 16 + (root.removable ? 12 : 0) + tickSlot.width
    /// A row narrower than the chip (a filter naming several duties): the chip stops here and its label is cut.
    property real maxWidth: 0
    width: root.maxWidth > 0 ? Math.min(root.implicitWidth, root.maxWidth) : root.implicitWidth
    radius: Theme.eorzea ? Theme.radiusS : Theme.radiusXs
    // UI Moments card 11 (filter chips): switched on, the chip widens while a
    // tick grows in at its left and the row makes room; switched off, the tick
    // and the extra width go quickly and the colour fades back more slowly. A
    // removable chip (always on, with its ×) carries no tick.
    readonly property bool ticked: root.checked && !root.removable
    readonly property int tickSize: 10
    // Animated only while it can be seen (a hidden window or item lands at once), as AppButton does.
    readonly property bool feedbackVisible: visible && (!Window.window || Window.window.visible)
    property real tickLevel: ticked ? 1 : 0
    Behavior on tickLevel {
        enabled: Theme.motion && root.feedbackVisible
        NumberAnimation { duration: root.ticked ? 260 : 140; easing.type: Easing.OutCubic }
    }
    // How far the "on" colours have come in, eased when the chip is switched. The
    // colours are bindings, not Behaviors: without motion they are final at once.
    property real selectionLevel: root.checked ? 1 : 0
    Behavior on selectionLevel {
        enabled: Theme.motion && root.feedbackVisible
        NumberAnimation { duration: 320; easing.type: Easing.Bezier; easing.bezierCurve: Theme.curveStandard }
    }
    // Off in eorzea is the "on" plate at zero alpha, so the fade never passes through grey.
    readonly property color restPlate: Theme.eorzea ? Theme.clear(Theme.accentMuted) : Theme.fill
    readonly property color restFrame: hover.hovered ? Theme.gold3 : Theme.border
    color: Theme.motion ? Theme.blend(restPlate, Theme.accentMuted, selectionLevel)
                        : (root.checked ? Theme.accentMuted : restPlate)
    border.width: Theme.eorzea ? 1 : 0
    border.color: Theme.motion ? Theme.blend(restFrame, Theme.gold, selectionLevel)
                               : (root.checked ? Theme.gold : restFrame)

    HoverHandler { id: hover }

    /// What a click asks for: the chip's removal, or the other state.
    function activate() {
        if (root.removable)
            root.removed()
        else
            root.toggled(!root.checked)
    }
    // Reached and used from the keyboard and named for a screen reader, like PickChip
    // (review 2026-12-16: the evidence page's 这一轮的情况 and the history filter chips
    // answered the mouse only).
    activeFocusOnTab: true
    Accessible.role: root.removable ? Accessible.Button : Accessible.CheckBox
    Accessible.name: root.text
    Accessible.checkable: !root.removable
    Accessible.checked: root.checked
    Accessible.onPressAction: root.activate()
    Accessible.onToggleAction: root.activate()
    Keys.onSpacePressed: root.activate()
    Keys.onReturnPressed: root.activate()
    Keys.onEnterPressed: root.activate()

    Row {
        anchors.centerIn: parent
        // Gaps are padding, not spacing, so the tick's room grows from nothing.
        spacing: 0
        // The tick's room (tick plus gap), grown with tickLevel; the label
        // beside it moves, it is never scaled or faded. Always visible (width 0
        // when off) so the tick is drawn, not snapped, as the room opens.
        Item {
            id: tickSlot
            width: Math.round((root.tickSize + 4) * root.tickLevel)
            height: label.height
            clip: true
            MotionCheckMark {
                objectName: "chipTick"
                width: root.tickSize
                height: root.tickSize
                y: (parent.height - height) / 2
                checked: root.ticked
                color: label.color
                animated: Theme.motion
                delay: 80
            }
        }
        Text {
            id: label
            textFormat: Text.PlainText
            text: root.text
            width: Math.min(implicitWidth, Math.max(0, root.width - 16 - (root.removable ? 12 : 0) - tickSlot.width))
            elide: Text.ElideRight
            ElideTip {}
            rightPadding: root.removable ? 6 : 0
            // The label's colour follows the plate's.
            readonly property color onInk: Theme.eorzea ? (Theme.dark ? Theme.gold2 : Theme.accent700) : Theme.accent
            color: Theme.motion ? Theme.blend(Theme.textSecondary, onInk, root.selectionLevel)
                                : (root.checked ? onInk : Theme.textSecondary)
            font.pixelSize: Theme.fs(11)
            font.weight: Theme.eorzea ? Font.Bold : Font.Normal
        }
        Image {
            visible: root.removable
            width: 12
            height: 12
            y: (label.height - height) / 2
            source: Lucide.source("x", label.color)
            sourceSize: Qt.size(24, 24)
            Accessible.ignored: true
        }
    }

    TapHandler {
        onTapped: root.activate()
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: -2
        radius: root.radius + 2
        color: "transparent"
        border.width: 2
        border.color: Theme.eorzea ? Theme.gold2 : Theme.accent
        visible: root.activeFocus
    }
}
