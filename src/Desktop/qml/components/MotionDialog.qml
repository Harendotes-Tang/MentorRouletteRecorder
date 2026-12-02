import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0

// Qt owns the popup lifecycle and modal layer. Finite transitions reverse safely;
// the narrow native bridge completes their current target on reduced motion or
// window hiding without reopening the dialog or synthesizing lifecycle signals.
Dialog {
    id: dialog
    property bool exiting: false
    Connections {
        target: dialog
        function onAboutToShow() { dialog.exiting = false }
        function onAboutToHide() { dialog.exiting = true }
    }
    readonly property bool motionAllowed: Theme.motion && (!parent || parent.visible)
        && (!parent || !parent.Window.window || parent.Window.window.visible)
    readonly property bool motionRunning: entrance.running || departure.running
    onMotionAllowedChanged: if (!motionAllowed) PopupMotion.finish(dialog)

    // UI Moments card 08 (motion/MotionDialogEnter / MotionDialogExit, kit
    // timings): it fades in quickly while growing from 0.95 over ~280 ms, and
    // leaves fading out while shrinking back to 0.95 over ~200 ms. Off, the
    // transitions are disabled and their durations 0.
    enter: MotionDialogEnter {
        id: entrance
        animated: dialog.motionAllowed
    }
    exit: MotionDialogExit {
        id: departure
        animated: dialog.motionAllowed
    }
}
