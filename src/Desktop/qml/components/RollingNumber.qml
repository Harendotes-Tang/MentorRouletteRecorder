import QtQuick
import MentorRecorder 1.0

// A figure whose changed characters roll one line (motion/MotionRollingNumber),
// on the application's motion switch, duration and curve. Used by StatCard, the
// achievement ring and the float's 累计进度.
MotionRollingNumber {
    animated: Theme.motion
    duration: Theme.motionRoll
    easingCurve: Theme.curveStandard
    color: Theme.textPrimary
    // Every digit as wide as the next: a count that changes does not push its neighbours.
    font.features: ({ "tnum": 1 })
}
