pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0

// All period statistics share this range; achievement and live modules stay cumulative/live.
Rectangle {
    id: root

    required property var controller
    objectName: "floatingAttemptPeriods"
    implicitHeight: optionRow.implicitHeight + 4
    radius: Theme.radiusS
    color: Theme.fill
    Accessible.role: Accessible.Grouping
    Accessible.name: qsTr("统计时间范围")

    function selectNeighbor(index, direction) {
        const next = (index + direction + options.count) % options.count
        const button = options.itemAt(next)
        if (!button) return
        controller.attemptPeriod = options.model[next].key
        button.forceActiveFocus(Qt.TabFocusReason)
    }

    // Card 02 (Day Picker): one plate glides to the chosen period, its leading edge
    // first so it stretches on the way, and settles with a slight overshoot; a label
    // takes the chosen colour as the plate passes under it.
    MotionSelectionSlide {
        id: periodPlate
        readonly property Item chosen: {
            for (let i = 0; i < options.count; ++i) {
                const option = options.itemAt(i)
                if (option && options.model[i].key === root.controller.attemptPeriod) return option
            }
            return null
        }
        targetX: chosen ? optionRow.x + chosen.x : 0
        targetY: chosen ? optionRow.y + chosen.y : 0
        targetWidth: chosen ? chosen.width : 0
        targetHeight: chosen ? chosen.height : 0
        shown: !!chosen
        animated: Theme.motion
        radius: Theme.radiusXs
        color: Theme.dark ? Theme.fillStrong : Theme.surface
        border.width: 1
        border.color: Theme.border
    }

    RowLayout {
        id: optionRow
        anchors.fill: parent
        anchors.margins: 2
        spacing: 2

        Repeater {
            id: options
            model: root.controller.attemptPeriodOptions

            delegate: Button {
                id: option
                required property var modelData
                required property int index
                objectName: "floatingAttemptPeriod_" + modelData.key
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: 1
                Layout.minimumWidth: 0
                implicitHeight: Math.max(28, label.implicitHeight + 10)
                leftPadding: 3
                rightPadding: 3
                topPadding: 5
                bottomPadding: 5
                text: modelData.title
                checkable: true
                autoExclusive: true
                checked: root.controller.attemptPeriod === modelData.key
                focusPolicy: Qt.TabFocus
                hoverEnabled: true
                Accessible.role: Accessible.RadioButton
                Accessible.name: text
                Keys.onLeftPressed: function(event) { root.selectNeighbor(index, -1); event.accepted = true }
                Keys.onRightPressed: function(event) { root.selectNeighbor(index, 1); event.accepted = true }
                onClicked: root.controller.attemptPeriod = modelData.key

                // The chosen option's plate is the one that glides (periodPlate); an option
                // draws only its hover fill and its focus ring.
                readonly property bool covered: periodPlate.cover(x, width) > 0.5
                background: Rectangle {
                    radius: Theme.radiusXs
                    color: !option.checked && option.hovered ? Theme.fillStrong : Theme.clear(Theme.fillStrong)
                    Behavior on color { enabled: Theme.motion; ColorAnimation { duration: Theme.motionControl } }
                    border.width: option.activeFocus ? 2 : 0
                    border.color: Theme.eorzea ? Theme.gold2 : Theme.accent
                }
                contentItem: Text {
                    id: label
                    objectName: option.objectName + "Label"
                    text: option.text
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    color: option.covered ? (Theme.eorzea ? Theme.gold2 : Theme.accent) : Theme.textSecondary
                    font.family: Theme.bodyFamily
                    font.pixelSize: Theme.fs(11)
                    font.weight: option.checked ? Font.DemiBold : Font.Normal
                }
            }
        }
    }
}
