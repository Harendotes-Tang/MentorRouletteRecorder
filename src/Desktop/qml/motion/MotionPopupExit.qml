import QtQuick

// The counterpart of MotionPopupEnter: a short fade, no travel, so the page
// under the menu is back at once.
//   exit: MotionPopupExit { animated: <motion allowed>; duration: <ms> }
Transition {
    id: root

    // Off, the transition does not run at all: the popup is shown or gone in the same step.
    // (Popup in Qt 6.11 still runs a disabled Transition, so the durations drop to 0 as well.)
    property bool animated: true
    enabled: animated
    property int duration: 100

    NumberAnimation { property: "opacity"; to: 0; duration: root.animated ? root.duration : 0 }
}
