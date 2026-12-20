import QtQuick
import MentorRecorder 1.0

// `.tag.chip[data-on]` of the record wizard: one choice of a single-choice row
// (等级区间, 难度, 最近打过, 未知职业). Unlike Chip it never flips itself - the
// owner binds `checked` and answers `picked()` - so a row of them always shows
// the owner's value.
Rectangle {
    id: root
    readonly property bool feedbackVisible: visible && (!Window.window || Window.window.visible)



    property string text: ""
    property bool checked: false

    signal picked()

    implicitHeight: Theme.eorzea ? 26 : 22
    implicitWidth: label.implicitWidth + 16 + tickSlot.width
    radius: Theme.eorzea ? Theme.radiusS : Theme.radiusXs
    // UI Moments card 11 (filter chips): the chosen chip widens while a tick
    // grows in at its left and the row makes room; the one let go loses its tick
    // and extra width quickly while its colour fades back more slowly.
    readonly property int tickSize: 10
    property real tickLevel: root.checked ? 1 : 0
    Behavior on tickLevel {
        enabled: Theme.motion && root.feedbackVisible
        NumberAnimation { duration: root.checked ? 260 : 140; easing.type: Easing.OutCubic }
    }
    // How far the chosen colours have come in, eased when the choice changes. The
    // colours are bindings, not Behaviors: without motion they are final at once.
    property real selectionLevel: root.checked ? 1 : 0
    Behavior on selectionLevel {
        enabled: Theme.motion && root.feedbackVisible
        NumberAnimation { duration: 320; easing.type: Easing.Bezier; easing.bezierCurve: Theme.curveStandard }
    }
    // Off in eorzea is the chosen plate at zero alpha, so the fade never passes through grey.
    readonly property color restPlate: Theme.eorzea ? Theme.clear(Theme.accentMuted) : Theme.fill
    readonly property color restFrame: hover.hovered ? Theme.gold3 : Theme.border
    // One of a group with a gliding plate (ChoiceGlide, UI Moments card 02): the group's
    // plate glides to the chosen chip, so the chip itself keeps its resting look and only
    // draws the part of that plate passing over it (ChoiceGlideWindow). The tick and the
    // widening stay the chip's own.
    property ChoiceGlide glide: null
    // How much of the chosen look the chip shows now (0-1): under a group's plate, the
    // share of the chip the plate covers; alone, the eased selection. The label follows it.
    readonly property real plateLevel: glide ? glide.coverOf(root)
                                             : (Theme.motion ? selectionLevel : (root.checked ? 1 : 0))
    // The chosen look a group's plate takes on this chip.
    readonly property real plateRadius: radius
    readonly property int plateBorderWidth: Theme.eorzea ? 1 : 0
    readonly property color plateBorderColor: Theme.gold
    color: glide ? restPlate
                 : Theme.motion ? Theme.blend(restPlate, Theme.accentMuted, selectionLevel)
                                : (root.checked ? Theme.accentMuted : restPlate)
    border.width: Theme.eorzea ? 1 : 0
    border.color: glide ? restFrame
                        : Theme.motion ? Theme.blend(restFrame, Theme.gold, selectionLevel)
                                       : (root.checked ? Theme.gold : restFrame)
    property real visualScale: Theme.motion && tap.pressed ? 0.96 : 1.0

    Behavior on visualScale { enabled: root.feedbackVisible && Theme.motion; SmoothedAnimation { id: pressMotion; velocity: -1; duration: root.feedbackVisible ? Theme.motionFast : 0; easing.type: Easing.OutCubic } }

    activeFocusOnTab: true
    Accessible.role: Accessible.RadioButton
    Accessible.name: root.text
    Accessible.checkable: true
    Accessible.checked: root.checked
    Accessible.onPressAction: root.picked()
    Keys.onSpacePressed: root.picked()
    Keys.onReturnPressed: root.picked()
    Keys.onEnterPressed: root.picked()

    // The part of the group's plate over this chip, above its fill and under its label.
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

    Row {
        anchors.centerIn: parent
        scale: root.visualScale
        // The tick's room (tick plus gap), grown with tickLevel; the label moves
        // beside it. Always visible (width 0 when off) so the tick is drawn, not
        // snapped, as the room opens.
        Item {
            id: tickSlot
            width: Math.round((root.tickSize + 4) * root.tickLevel)
            height: label.height
            clip: true
            MotionCheckMark {
                objectName: "pickChipTick"
                width: root.tickSize
                height: root.tickSize
                y: (parent.height - height) / 2
                checked: root.checked
                color: label.color
                animated: Theme.motion
                delay: 80
            }
        }
        Text {
            id: label
            text: root.text
            textFormat: Text.PlainText
            // The label's colour follows the plate's.
            readonly property color onInk: Theme.eorzea ? (Theme.dark ? Theme.gold2 : Theme.accent700) : Theme.accent
            color: Theme.blend(Theme.textSecondary, onInk, root.plateLevel)
            font.pixelSize: Theme.fs(11)
            font.weight: root.checked || Theme.eorzea ? Font.DemiBold : Font.Normal
        }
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
