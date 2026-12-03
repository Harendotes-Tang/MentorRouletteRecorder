import QtQuick
import MentorRecorder 1.0

// A figure whose changed characters roll one line (motion/MotionRollingNumber),
// on the application's motion switch, duration and curve. Assistive technology
// reads it as one text, its whole value (the kit's Accessible.name); the glyphs it
// draws are ignored, so a host adds no Accessible.name of its own unless it wants
// a different spoken form.
MotionRollingNumber {
    animated: Theme.motion
    duration: Theme.motionRoll
    easingCurve: Theme.curveStandard
    color: Theme.textPrimary
    // Every digit as wide as the next: a count that changes does not push its neighbours.
    font.features: ({ "tnum": 1 })
}
