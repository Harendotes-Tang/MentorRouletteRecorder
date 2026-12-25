pragma ComponentBehavior: Bound
import QtQuick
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
            HistoryFilterChoice {
                trigger: control
                count: control.choices.length
                buttonName: "historyRegionChoice_" + (modelData.key || "all")
                selected: control.selection === modelData.key
                countText: control.countText(modelData.key)
                loading: !!control.facets && control.facets.loading
                // A selection can remove this row. Close before notifying the page.
                onPicked: function(key) { control.menu.close(); control.regionPicked(key) }
            }
        }
        Rectangle { Layout.fillWidth: true; Layout.topMargin: 8; Layout.bottomMargin: 5; implicitHeight: 1; color: Theme.neutral300 }
        RowLayout {
            Layout.fillWidth: true
            Text { renderType: Theme.bodyRenderType; Layout.fillWidth: true; wrapMode: Text.Wrap; text: qsTr("未适配区服可协助采证"); color: Theme.textMuted; font.pixelSize: Theme.fs(11) }
            AppButton {
                objectName: "historyRegionHelp"
                text: qsTr("帮助适配")
                variant: "ghost"
                compact: true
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
