import QtQuick
import MentorRecorder 1.0
import "Lucide.js" as Lucide

// Shared by the standard check box and compact job choices. The owner
// supplies the check state and owns all activation and focus handling.
Rectangle {
    id: box
    required property int checkState
    property color fillColour: Theme.accent
    property color emptyColour: Theme.insetBackground
    property color markColour: Theme.eorzea ? Theme.inverseText : "#ffffff"
    readonly property bool filled: checkState !== Qt.Unchecked

    implicitWidth: 18
    implicitHeight: implicitWidth
    radius: Theme.radiusXs
    color: filled ? fillColour : emptyColour
    border.color: Theme.textSecondary
    border.width: filled ? 0 : 1
    onFilledChanged: {
        pop.stop()
        scale = 1
        if (filled && Theme.motion && visible && (!Window.window || Window.window.visible))
            pop.start()
    }
    SequentialAnimation {
        id: pop
        NumberAnimation { target: box; property: "scale"; to: 1.12; duration: 110; easing.type: Easing.OutCubic }
        NumberAnimation { target: box; property: "scale"; to: 1; duration: 160; easing.type: Easing.InOutCubic }
    }
    Connections {
        target: Theme
        function onMotionChanged() {
            if (!Theme.motion && pop.running) {
                pop.stop()
                box.scale = 1
            }
        }
    }
    MotionCheckMark {
        objectName: "selectionTick"
        anchors.centerIn: parent
        width: box.width - 4
        height: width
        checked: box.checkState === Qt.Checked
        color: box.markColour
        animated: Theme.motion
        delay: 60
    }
    Image {
        anchors.centerIn: parent
        width: box.width - 4
        height: width
        visible: box.checkState === Qt.PartiallyChecked
        source: visible ? Lucide.source("minus", box.markColour) : ""
        sourceSize: Qt.size(24, 24)
    }
}
