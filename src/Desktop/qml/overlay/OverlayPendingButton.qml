import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0

// The row and the crest badge open the same queue. Only the mini bar asks
// the tooltip to clear the whole bar instead of its trigger.
AbstractButton {
    id: control

    required property var ov
    property Item tipClearOf: control
    focusPolicy: Qt.TabFocus
    hoverEnabled: true
    Accessible.name: ov.pendingTip
    onClicked: ov.openPending()

    Rectangle {
        anchors.fill: parent
        radius: Theme.radiusXs
        color: "transparent"
        visible: control.visualFocus
        border.width: 2
        border.color: control.ov.accent
    }

    OverlayToolTip {
        clearOf: control.tipClearOf
        visible: control.enabled && control.hovered
        text: control.ov.pendingTip
    }
}
