import QtQuick
import MentorRecorder 1.0

// A vanished adapter remains selected: the Collector would still wait for
// that id. Only the empty id means automatic selection.
QtObject {
    id: adapters

    required property bool technical
    required property string automaticLabel

    readonly property var selectedRow: {
        const id = Runtime.app.captureAdapterId
        const rows = Runtime.app.captureAdapters
        for (const row of rows) {
            if (row.adapter_id === id)
                return row
        }
        return null
    }
    readonly property bool available: !Runtime.app.captureAdapterId || !!adapters.selectedRow
    readonly property string selectedLabel: adapters.selectedRow ? adapters.nameOf(adapters.selectedRow)
        : adapters.available ? qsTr("自动选择") : qsTr("已选网卡不可用")

    function nameOf(row) {
        return row.friendly_name || row.description || qsTr("未命名适配器")
    }

    readonly property var choices: {
        const items = [{ adapter_id: "", label: adapters.automaticLabel }]
        for (const row of Runtime.app.captureAdapters) {
            const name = adapters.nameOf(row)
            items.push({
                adapter_id: row.adapter_id,
                label: !adapters.technical
                       ? (row.recommended ? qsTr("%1 · 推荐").arg(name) : name)
                       : (row.recommended ? qsTr("%1 · %2 · 推荐") : qsTr("%1 · %2"))
                         .arg(name, row.adapter_id)
            })
        }
        if (!adapters.available) {
            const missingId = Runtime.app.captureAdapterId
            items.push({
                adapter_id: missingId,
                label: adapters.technical ? qsTr("%1 · %2").arg(adapters.selectedLabel, missingId)
                                          : adapters.selectedLabel
            })
        }
        return items
    }

    function indexOf(adapterId) {
        for (let index = 0; index < adapters.choices.length; ++index) {
            if (adapters.choices[index].adapter_id === adapterId)
                return index
        }
        return 0
    }
}
