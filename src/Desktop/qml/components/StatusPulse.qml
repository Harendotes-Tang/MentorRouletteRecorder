import QtQuick
import MentorRecorder 1.0

// A ring that breathes out of a status mark while what the mark stands for is under way:
// it grows from the mark and fades, rests, and sets off again (StatusLed's pulsing LED on
// the capture page, the 「近」 step of the calibration card). It is drawn apart from the
// mark, so the mark keeps its size and place, and it carries no text.
//
// It plays only while `active`, `animated` (the application's motion switch) and seen:
// a hidden page, a window in the tray and a minimised window stop it. A stopped ring is
// gone (opacity 0) and back at its resting size.
//
// The application draws two more breathing rings, each tuned for its place:
// - evidence/EvidencePulse (新区服采证's live dot) grows further (2.4 x) with a 2 px
//   border, starts at .55 and beats faster while its tone is bad (840 + 360 ms);
// - overlay/OverlayStatusIcon (the float's 进行中 / 已匹配 mark) grows only to 1.9 x,
//   the room the float's clipped row end leaves, and the same animation swings the
//   已匹配 bell on each beat, so ring and bell never drift apart.
// The defaults here are smaller, thinner and quicker than both because this ring sits in
// dense rows (an 8 px LED before its label, a 24 px step ring beside the next step),
// where a wider ring would run into its neighbours. `growth`, `peakOpacity`, `beat`,
// `rest` and `border.width` give EvidencePulse's ring as well; the float's keeps its own
// animation for the bell.
Rectangle {
    id: pulse

    /// What the ring stands for is under way.
    property bool active: false
    /// The application's motion switch; a host may add a condition of its own.
    property bool animated: Theme.motion
    property color ringColor: Theme.accent
    /// How large the ring grows, as a multiple of its resting size.
    property real growth: 1.65
    /// The ring's opacity as it sets off; it fades to 0 while it grows.
    property real peakOpacity: 0.65
    /// One breath: the ring grows and fades for `beat` ms, then nothing for `rest` ms.
    property int beat: 1050
    property int rest: 450

    // Seen: neither on a hidden page nor in a hidden (tray) or minimised window.
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property bool running: breath.running

    height: width
    radius: width / 2
    border.width: 1
    border.color: ringColor
    color: "transparent"
    opacity: 0

    SequentialAnimation {
        id: breath
        running: pulse.active && pulse.animated && pulse.presentable
        loops: Animation.Infinite
        ParallelAnimation {
            NumberAnimation { target: pulse; property: "scale"; from: 1; to: pulse.growth; duration: pulse.beat; easing.type: Easing.OutCubic }
            NumberAnimation { target: pulse; property: "opacity"; from: pulse.peakOpacity; to: 0; duration: pulse.beat }
        }
        PauseAnimation { duration: pulse.rest }
        // Stopped part-way, the ring is gone and back at its resting size.
        onRunningChanged: {
            if (running)
                return
            pulse.opacity = 0
            pulse.scale = 1
        }
    }
}
