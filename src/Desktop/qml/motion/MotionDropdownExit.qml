import QtQuick

// The counterpart of MotionDropdownEnter, as on UI Moments Issue 08, card 32
// "Dropdown": the panel fades out while shrinking toward the trigger (~200 ms),
// accelerating, so it is mostly still there at the start and gone at the end.
//   exit: MotionDropdownExit { animated: <motion allowed> }
// The first step switches the Popup's `enabled` off: while it fades, the panel
// takes no clicks or keys and its rows cannot be chosen again. A host must:
//   - leave the Popup's `enabled` unbound (MotionDropdownEnter sets it back),
//   - keep `modal: false` and `dim: false` (a modal popup's overlay blocks the
//     window until the exit has finished, whatever this transition does),
//   - set transformOrigin as for MotionDropdownEnter.
// Without motion the popup goes in one step and stays enabled. (A Popup in Qt 6.11
// still runs a disabled Transition, so the steps themselves take no time and leave
// `enabled` alone when `animated` is off.)
Transition {
    id: root

    property bool animated: true
    enabled: animated
    property int duration: 200
    property real toScale: 0.94

    SequentialAnimation {
        PropertyAction { property: "enabled"; value: !root.animated }
        ParallelAnimation {
            NumberAnimation { property: "opacity"; to: 0; duration: root.animated ? root.duration : 0; easing.type: Easing.InQuad }
            NumberAnimation { property: "scale"; to: root.animated ? root.toScale : 1; duration: root.animated ? root.duration : 0; easing.type: Easing.OutQuad }
        }
    }
}
