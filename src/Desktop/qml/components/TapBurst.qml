import QtQuick
import MentorRecorder 1.0

// The sparks around a tap that gave something (motion/MotionBurst), on the
// application's motion switch and accent.
MotionBurst {
    animated: Theme.motion
    duration: Theme.motionBurst
    color: Theme.accent
}
