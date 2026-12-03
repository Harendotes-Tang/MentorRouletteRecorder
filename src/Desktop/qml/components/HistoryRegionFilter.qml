pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0

HistoryFilterButton {
    id: control
    property var facets: null
    property string selection: ""
    signal regionPicked(string region)
    signal helpRequested()
    // The menu offers no 未知区服 (owner, 2026-11-10). A statistics page showing that region
    // still opens the list filtered by it; the menu then lists it, checked, for as long as it is
    // the filter, so the menu never shows a filter that none of its rows admits to (K3-2).
    readonly property var choices: {
        const rows = [
            { key: "", label: qsTr("全部区服") }, { key: "CN", label: qsTr("国服 CN") },
            { key: "TC", label: qsTr("繁中服 TC") }, { key: "GLOBAL", label: qsTr("国际服 GLOBAL") }
        ]
        if (selection.length > 0 && !rows.some(row => row.key === selection))
            rows.push({ key: selection, label: Theme.live(Runtime.fmt.regionLabel(selection)) })
        return rows
    }
    iconName: "globe"
    selected: selection.length > 0
    text: {
        const choice = choices.find(row => row.key === selection)
        return choice ? choice.label : Theme.live(Runtime.fmt.regionLabel(selection))
    }
    valueOrder: Math.max(0, choices.findIndex(row => row.key === selection))
    menuWidth: 264
    Accessible.name: qsTr("记录区服") + " · " + text
    function countText(key) {
        if (!facets || facets.loading) return "…"
        const value = facets.regionCounts[key || "all"]
        return value === undefined ? "—" : String(value)
    }
    menuContent: ColumnLayout {
        spacing: 2
        Text { renderType: Theme.bodyRenderType; Layout.bottomMargin: 6; text: qsTr("区服"); color: Theme.textPrimary; font.bold: true; font.pixelSize: Theme.fs(13) }
        Repeater {
            model: control.choices
            // The rows resolve top to bottom as the menu opens (card 32).
            MotionRowReveal {
                id: regionRow
                required property var modelData
                required property int index
                row: index
                count: control.choices.length
                shown: control.rowsShown
                animated: Theme.motion && control.rowsRevealing
                Layout.fillWidth: true
                implicitWidth: choice.implicitWidth
                implicitHeight: choice.implicitHeight
                RadioButton {
                    id: choice
                    readonly property var modelData: regionRow.modelData
                    objectName: "historyRegionChoice_" + (modelData.key || "all")
                    anchors.fill: parent
                    implicitHeight: 32
                    checked: control.selection === modelData.key
                    text: modelData.label
                    focusPolicy: Qt.StrongFocus
                    // Closed first: picking another row may take this one out of the list.
                    onClicked: { const key = modelData.key; control.menu.close(); control.regionPicked(key) }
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
                        BusyMark { Layout.preferredWidth: 12; Layout.preferredHeight: 12; visible: !!control.facets && control.facets.loading }
                        RollingNumber { visible: !(control.facets && control.facets.loading); text: control.countText(choice.modelData.key); color: Theme.textSecondary; font.pixelSize: Theme.fs(12) }
                    }
                    // UI Moments 08, card 32: each row has its own plate; the row the pointer
                    // or the keys reach fades its plate in while the one they left fades out.
                    onHoveredChanged: if (hovered) control.hotRow = choice
                    onActiveFocusChanged: if (activeFocus) control.hotRow = choice
                    background: MotionRowHighlight {
                        objectName: "filterRowHighlight"
                        radius: Theme.radiusXs
                        color: Theme.fill
                        active: control.hotRow === choice && (choice.hovered || choice.activeFocus)
                        animated: Theme.motion
                    }
                }
            }
        }
        Rectangle { Layout.fillWidth: true; Layout.topMargin: 8; Layout.bottomMargin: 5; implicitHeight: 1; color: Theme.neutral300 }
        RowLayout {
            Layout.fillWidth: true
            Text { renderType: Theme.bodyRenderType; Layout.fillWidth: true; text: qsTr("未适配区服可协助采证"); color: Theme.textMuted; font.pixelSize: Theme.fs(11) }
            Button {
                id: helpButton
                objectName: "historyRegionHelp"
                text: qsTr("帮助适配")
                focusPolicy: Qt.StrongFocus
                padding: 4
                contentItem: Text { renderType: Theme.bodyRenderType; text: helpButton.text; textFormat: Text.PlainText; color: control.filterAccent; font.pixelSize: Theme.fs(12) }
                background: Rectangle { color: helpButton.hovered || helpButton.activeFocus ? control.filterTint : "transparent"; radius: Theme.radiusXs }
                onClicked: { control.menu.close(); control.helpRequested() }
            }
        }
        Text { renderType: Theme.bodyRenderType;
            visible: !!control.facets && control.facets.error.length > 0
            Layout.fillWidth: true; wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: control.facets ? control.facets.error : ""
            color: Theme.red; font.pixelSize: Theme.fs(12)
        }
        AppButton { visible: !!control.facets && control.facets.error.length > 0; text: qsTr("重试"); onClicked: control.facets.refresh() }
    }
}
