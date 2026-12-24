import QtQuick
import MentorRecorder 1.0
import "Lucide.js" as Lucide

Rectangle {
    id: tile
    required property string iconName
    property string iconObjectName: ""
    implicitWidth: 34
    implicitHeight: 34
    radius: Theme.radiusS
    color: Theme.accentMuted
    Image {
        objectName: tile.iconObjectName
        anchors.centerIn: parent
        width: 18
        height: 18
        sourceSize: Qt.size(36, 36)
        source: Lucide.source(tile.iconName, Theme.accentStrong)
    }
}
