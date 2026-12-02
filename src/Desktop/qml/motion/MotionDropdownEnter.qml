import QtQuick

// A dropdown panel opening from its trigger as on UI Moments Issue 08, card 32
// "Dropdown": the panel fades in while growing from ~95 % out of the edge that
// touches the trigger (~220 ms); its rows follow top to bottom with
// MotionRowReveal. Use with MotionDropdownExit.
//   enter: MotionDropdownEnter { animated: <motion allowed> }
// Host: set the Popup's transformOrigin to the edge touching the trigger
// (Popup.Top below it, Popup.Bottom above it), and leave the Popup's `enabled`
// unbound: MotionDropdownExit switches it off while the panel fades out and
// this transition switches it back on.
// MotionPopupEnter stays the plain fade for menus that do not want this.
Transition {
    id: root

    // Off, the panel is shown at once at full size. The transition still runs
    // its first step (zero time), so a panel switched off by an earlier
    // MotionDropdownExit takes input again even if motion was turned off since.
    property bool animated: true
    property int duration: 220
    property real fromScale: 0.95
    readonly property int effectiveDuration: animated ? duration : 0

    SequentialAnimation {
        PropertyAction { property: "enabled"; value: true }
        ParallelAnimation {
            NumberAnimation { property: "opacity"; from: root.animated ? 0 : 1; to: 1; duration: root.effectiveDuration; easing.type: Easing.OutCubic }
            NumberAnimation { property: "scale"; from: root.animated ? root.fromScale : 1; to: 1; duration: root.effectiveDuration; easing.type: Easing.OutCubic }
        }
    }
}
