import QtQuick
import MentorRecorder 1.0

// "Working on it": the turning ring that leads a waiting sentence or stands in
// an empty area while its content is fetched (motion/MotionSpinner), on the
// application's motion switch. 14 px beside a line of text; give it a size for
// a larger place.
MotionSpinner {
    implicitWidth: 14
    implicitHeight: 14
    animated: Theme.motion
    color: Theme.textSecondary
}
