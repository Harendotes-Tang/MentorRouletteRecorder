import QtQuick
import MentorRecorder 1.0
import "Lucide.js" as Lucide

// A mark that says "done" - a tick by default - and swings in when it appears
// (motion/MotionPop): a finished step, a confirmed result. Shown without motion
// when it is already there as the view is built.
Image {
    id: root

    property string iconName: "check"
    property color color: Theme.textPrimary
    property bool shown: true
    readonly property alias pop: popMotion

    visible: shown
    width: 14
    height: 14
    sourceSize: Qt.size(width * 2, height * 2)
    source: Lucide.source(iconName, color)
    scale: popMotion.markScale
    rotation: popMotion.markAngle
    Accessible.ignored: true

    onShownChanged: if (shown) popMotion.play()
    MotionPop {
        id: popMotion
        animated: Theme.motion && (!root.Window.window || root.Window.window.visible)
        duration: Theme.motionBurst
    }
}
