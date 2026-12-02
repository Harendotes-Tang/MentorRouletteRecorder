import QtQuick

// A dialog leaving: it fades out while shrinking a few percent toward its centre.
//   exit: MotionDialogExit { animated: <motion allowed>; duration: <ms> }
// Reproduces UI Moments Issue 08, card 08 "Dialog" (the card also blurs the
// dialog while it leaves; QtQuick alone has no blur, so that part is left out).
Transition {
    id: root

    // Off, the transition does not run at all: the popup is shown or gone in the same step.
    // (Popup in Qt 6.11 still runs a disabled Transition, so the durations drop to 0 as well.)
    property bool animated: true
    enabled: animated
    property int duration: 200
    // Scale at the end of the exit; 1 = fade only.
    property real toScale: 0.95

    ParallelAnimation {
        NumberAnimation { property: "opacity"; to: 0; duration: root.animated ? root.duration : 0; easing.type: Easing.InCubic }
        NumberAnimation { property: "scale"; to: root.toScale; duration: root.animated ? root.duration : 0; easing.type: Easing.InCubic }
    }
}
