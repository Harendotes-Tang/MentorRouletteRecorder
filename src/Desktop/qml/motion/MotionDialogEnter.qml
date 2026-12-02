import QtQuick

// A dialog arriving: it fades in while growing from slightly smaller, the
// growth easing out a little after the fade has finished.
//   enter: MotionDialogEnter { animated: <motion allowed>; duration: <ms> }
// Reproduces UI Moments Issue 08, card 08 "Dialog" (the card also blurs the
// dialog while it arrives; QtQuick alone has no blur, so that part is left out).
Transition {
    id: root

    // Off, the transition does not run at all: the popup is shown or gone in the same step.
    // (Popup in Qt 6.11 still runs a disabled Transition, so the durations drop to 0 as well.)
    property bool animated: true
    enabled: animated
    // Length of the growth; the fade takes `fadeDuration`.
    property int duration: 280
    property int fadeDuration: Math.round(duration * 0.6)
    property real fromScale: 0.95

    ParallelAnimation {
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: root.animated ? root.fadeDuration : 0; easing.type: Easing.OutCubic }
        NumberAnimation { property: "scale"; from: root.fromScale; to: 1; duration: root.animated ? root.duration : 0; easing.type: Easing.OutCubic }
    }
}
