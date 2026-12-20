pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0

// A single choice in a history facet. The trigger owns focus and reveal state.
// Only the page knows which choices need counts and when to close the menu.
MotionRowReveal {
    id: root
    required property HistoryFilterButton trigger
    required property var modelData
    required property int index
    required property string countText
    required property bool loading
    property alias buttonName: choice.objectName
    property alias selected: choice.checked
    signal picked(string key)

    row: index
    shown: trigger.rowsShown
    animated: Theme.motion && trigger.rowsRevealing
    Layout.fillWidth: true
    implicitWidth: choice.implicitWidth
    implicitHeight: choice.implicitHeight

    RadioButton {
        id: choice
        anchors.fill: parent
        implicitHeight: 32
        text: root.modelData.label
        focusPolicy: Qt.StrongFocus
        onClicked: root.picked(root.modelData.key)
        indicator: Rectangle {
            x: 1; y: (choice.height - height) / 2
            width: 18; height: 18; radius: 9
            color: choice.down ? Theme.fill : Theme.insetBackground
            border.width: choice.visualFocus ? 2 : 1
            border.color: choice.checked || choice.visualFocus ? Theme.accent : Theme.textSecondary
            Behavior on border.color { ColorAnimation { duration: Theme.motionControl } }
            Rectangle {
                anchors.centerIn: parent; width: 8; height: 8; radius: 4; color: Theme.accent
                scale: choice.checked ? 1 : 0
                Behavior on scale { enabled: Theme.motion; NumberAnimation { duration: Theme.motionControl; easing.type: Easing.Bezier; easing.bezierCurve: Theme.curveStandard } }
            }
        }
        contentItem: RowLayout {
            spacing: 8
            Text { renderType: Theme.bodyRenderType; Layout.leftMargin: 26; Layout.fillWidth: true; text: choice.text; textFormat: Text.PlainText; color: Theme.textPrimary; font.pixelSize: Theme.fs(13) }
            // While the counts are read a turning ring stands where they will be.
            BusyMark { Layout.preferredWidth: 12; Layout.preferredHeight: 12; visible: root.loading }
            RollingNumber { visible: !root.loading; text: root.countText; color: Theme.textSecondary; font.pixelSize: Theme.fs(12) }
        }
        // UI Moments 08, card 32: each row has its own plate; the row the pointer
        // or the keys reach fades its plate in while the one they left fades out.
        onHoveredChanged: if (hovered) root.trigger.hotRow = choice
        onActiveFocusChanged: if (activeFocus) root.trigger.hotRow = choice
        background: MotionRowHighlight {
            objectName: "filterRowHighlight"
            radius: Theme.radiusXs
            color: Theme.fill
            active: root.trigger.hotRow === choice && (choice.hovered || choice.activeFocus)
            animated: Theme.motion
        }
    }
}
