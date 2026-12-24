import QtQuick
import MentorRecorder 1.0

// A single thin focus outline for both the first-run form and the page tours.
AppButton {
    id: button
    keyboardFocusVisible: false
    Rectangle {
        anchors.fill: parent
        anchors.margins: -3
        radius: Theme.radiusS + 3
        visible: button.activeFocus
        color: "transparent"
        border.color: Theme.accentStrong
        border.width: 1
    }
}
