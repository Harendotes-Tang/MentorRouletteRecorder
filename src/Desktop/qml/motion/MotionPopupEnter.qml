import QtQuick

// A menu or dropdown opening from its trigger: it fades in while growing the
// last few percent. Set the Popup's transformOrigin to the edge that touches
// the trigger (Popup.Top below it, Popup.Bottom above it).
//   enter: MotionPopupEnter { animated: <motion allowed>; duration: <ms> }
Transition {
    id: root

    // Off, the transition does not run at all: the popup is shown or gone in the same step.
    property bool animated: true
    enabled: animated
    property int duration: 160
    property real fromScale: 0.96

    ParallelAnimation {
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: root.duration; easing.type: Easing.OutCubic }
        NumberAnimation { property: "scale"; from: root.fromScale; to: 1; duration: root.duration; easing.type: Easing.OutCubic }
    }
}
