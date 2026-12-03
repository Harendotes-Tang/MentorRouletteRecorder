import QtQuick
import MentorRecorder 1.0

// `.pick`: a selectable card or chip of the record wizard. An inset plate with
// a gold-3 hover frame (eorzea) or no frame at rest (classic); the chosen one
// is accent-100 with a doubled accent frame.
//
// A pure view like ToggleSwitch: `selected` is never written from inside, so
// the owner's binding survives every click. `picked()` asks the owner to
// select this one.
Rectangle {
    id: root
    readonly property bool feedbackVisible: visible && (!Window.window || Window.window.visible)



    property bool selected: false
    property string accessibleName: ""

    signal picked()

    readonly property bool hovered: hover.hovered

    radius: Theme.radiusS
    // `.row-c:active`: accent-100 while pressed, as a selected row.
    // How far the chosen colours have come in, eased when the selection changes. The
    // colours below are bindings, not Behaviors: without motion they are the final
    // colours at once, even in the middle of a fade.
    // A card on its own (no `glide`) follows UI Moments card 27 (radio): the old
    // choice's frame and plate fade out while the new one's fade in, ~220 ms. A card of
    // a group with a gliding plate leaves the chosen look to that plate (see `glide`).
    property real selectionLevel: selected ? 1 : 0
    Behavior on selectionLevel {
        enabled: Theme.motion && root.feedbackVisible
        NumberAnimation { duration: Theme.motionMedium; easing.type: Easing.Bezier; easing.bezierCurve: Theme.curveStandard }
    }
    readonly property color restPlate: tap.pressed ? Theme.accentMuted : Theme.insetBackground
    readonly property color restFrame: hover.hovered || activeFocus
                                       ? (Theme.eorzea ? Theme.gold3 : Theme.neutral300)
                                       : (Theme.eorzea ? Theme.insetBorder : Theme.clear(Theme.border))
    readonly property color chosenFrame: Theme.eorzea ? Theme.gold : Theme.accent
    // One of a group with a gliding plate (ChoiceGlide, UI Moments card 02): the group's
    // plate glides to the chosen card, so the card itself keeps its resting look and only
    // draws the part of that plate passing over it (ChoiceGlideWindow).
    property ChoiceGlide glide: null
    // How much of the chosen look the card shows now (0-1): under a group's plate, the
    // share of the card the plate covers; alone, the eased selection. A label that takes
    // the chosen colour follows this, so it turns as the plate arrives.
    readonly property real plateLevel: glide ? glide.coverOf(root)
                                             : (Theme.motion ? selectionLevel : (selected ? 1 : 0))
    // The chosen look a group's plate takes on this card.
    readonly property real plateRadius: radius
    readonly property int plateBorderWidth: 2
    readonly property color plateBorderColor: chosenFrame
    color: glide ? restPlate
                 : Theme.motion ? Theme.blend(restPlate, Theme.accentMuted, selectionLevel)
                                : (selected ? Theme.accentMuted : restPlate)
    border.width: !glide && selected ? 2 : 1
    border.color: glide ? restFrame
                        : Theme.motion ? Theme.blend(restFrame, chosenFrame, selectionLevel)
                                       : (selected ? chosenFrame : restFrame)
    // The pressed colour provides feedback without shrinking the input area.


    activeFocusOnTab: true
    Accessible.role: Accessible.RadioButton
    Accessible.name: root.accessibleName
    Accessible.checkable: true
    Accessible.checked: root.selected
    Accessible.onPressAction: root.picked()
    Keys.onSpacePressed: root.picked()
    Keys.onReturnPressed: root.picked()
    Keys.onEnterPressed: root.picked()

    // The part of the group's plate over this card, above its fill and under its content.
    ChoiceGlideWindow {
        glide: root.glide
    }

    HoverHandler {
        id: hover
        cursorShape: Qt.PointingHandCursor
    }

    TapHandler {
        id: tap
        onTapped: root.picked()
    }

    // Keyboard focus ring, outside the frame so it never hides the selection.
    Rectangle {
        anchors.fill: parent
        anchors.margins: -3
        radius: root.radius + 3
        color: "transparent"
        border.width: 2
        border.color: Theme.eorzea ? Theme.gold2 : Theme.accent
        visible: root.activeFocus
    }
}
