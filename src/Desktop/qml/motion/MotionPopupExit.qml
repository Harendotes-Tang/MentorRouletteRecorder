import QtQuick

// The counterpart of MotionPopupEnter: a short fade, no travel, so the page
// under the menu is back at once.
//   exit: MotionPopupExit { animated: <motion allowed>; duration: <ms> }
Transition {
    id: root

    // Off, the transition does not run at all: the popup is shown or gone in the same step.
    property bool animated: true
    enabled: animated
    property int duration: 100

    NumberAnimation { property: "opacity"; to: 0; duration: root.duration }
}
