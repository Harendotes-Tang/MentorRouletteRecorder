import QtQuick
import MentorRecorder 1.0

// `.plus`: "+1" after a completion, popping in beside the figure it raised.
// Only the plate pops; the "+N" on it stays at its size, because motion never
// scales text (docs/ui-design.md, 动效).
Item {
    id: root

    property int count: 1
    property color tone: Theme.green

    implicitWidth: label.implicitWidth + 12
    implicitHeight: 16
    onVisibleChanged: if (visible && Theme.motion) pop.restart()

    Rectangle {
        id: plate
        objectName: "plusPillPlate"
        anchors.fill: parent
        radius: 8
        color: root.tone
        scale: 1
    }

    SequentialAnimation {
        id: pop
        NumberAnimation { target: plate; property: "scale"; from: 0.4; to: 1.15; duration: 270; easing.type: Easing.OutCubic }
        NumberAnimation { target: plate; property: "scale"; to: 1; duration: 180 }
    }

    Text {
        id: label
        objectName: "plusPillLabel"
        anchors.centerIn: parent
        textFormat: Text.PlainText
        text: "+" + root.count
        color: Theme.badgeForeground
        font.pixelSize: 10
        font.weight: Font.ExtraBold
    }
}
