pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

ColumnLayout {
    id: root
    objectName: "floatingDutyNotes"

    required property var community
    required property var duty
    required property string selectedStage
    required property string automaticStage
    signal phaseSelected(string stage)
    signal manageRequested()

    readonly property var groups: community && duty ? community.overlayGroups(duty) : []
    readonly property var automaticKeys: ["trash1", "boss1", "trash2", "boss2", "trash3", "boss3"]
    readonly property var livePhase: community && automaticKeys.includes(automaticStage)
        ? community.overlayPhase(automaticStage) : null
    // The Collector sends duty_phase for every duty it tracks: a stage key, or "unknown" when it
    // cannot tell the stage (still learning a new build, after a decode gap). Any value it sends
    // that is not a stage key is treated like "unknown", so no stage is ever presented as detected
    // without a trusted key. Only an absent field (no tracking for this duty, region or build)
    // leaves the module in plain manual stepping, which starts at the first noted stage.
    readonly property bool canFollow: automaticStage.length > 0
    readonly property var manualPhase: community && selectedStage ? community.overlayPhase(selectedStage) : null
    readonly property var phases: selectablePhases()
    readonly property int manualIndex: phases.findIndex(group => manualPhase && group.key === manualPhase.key)
    readonly property bool automatic: canFollow && !manualPhase
    readonly property int phaseIndex: automatic
        ? phases.findIndex(group => livePhase && group.key === livePhase.key) : Math.max(0, manualIndex)
    readonly property var currentPhase: automatic ? livePhase : (phases[phaseIndex] || null)
    readonly property string phaseTitle: {
        if (!currentPhase) return qsTr("当前阶段待识别")
        const name = bossName()
        return name ? qsTr("%1 · %2").arg(currentPhase.label, name) : currentPhase.label
    }

    spacing: 6

    function bossName() {
        if (!duty || (currentPhase.code !== "boss" && currentPhase.code !== "last")) return ""
        const number = currentPhase.code === "last" ? 3 : currentPhase.n
        // Duty catalog IDs and encounter order, cross-checked against the two recorded runs.
        switch (Number(duty.content_id)) {
        case 32:
            return [qsTr("独爪妖禽"), qsTr("魔导炮艇"), qsTr("尘世幻龙")][number - 1] || ""
        case 676:
            return [qsTr("得到宽恕的失调"), qsTr("得到宽恕的泰丝琳"), qsTr("斐利亚")][number - 1] || ""
        }
        return ""
    }

    function alwaysShown(group) {
        return ["all", "none", "raw", "general"].includes(group.code)
    }
    function selectablePhases() {
        const noted = groups.filter(group => !alwaysShown(group))
        const stages = canFollow && community ? automaticKeys.map(key => community.overlayPhase(key)) : []
        const extras = noted.filter(group => !stages.some(stage => stage.key === group.key)
            && (!canFollow || (group.code !== "open" && group.code !== "last" && group.key !== "p:trash")))
        const available = stages.concat(extras)
        if (manualPhase && !available.some(group => group.key === manualPhase.key)) available.push(manualPhase)
        return available.sort((a, b) => a.order - b.order)
    }
    function belongsToCurrentPhase(group) {
        if (!currentPhase) return false
        if (group.key === currentPhase.key) return true
        if (!canFollow) return false
        if (currentPhase.code === "trash" && currentPhase.n === 1 && group.code === "open") return true
        if (currentPhase.code === "boss" && currentPhase.n === 3 && group.code === "last") return true
        return currentPhase.code === "trash" && group.key === "p:trash"
    }
    // Keep groups intact for navigation, even if every macro of a stage is pinned.
    // Both forms use this same selection, including manual overrides and stage aliases.
    readonly property var pinOrder: community ? community.pinnedMacros : []
    readonly property var activeItems: {
        // In the compact view show the new stage before repeating whole-duty advice.
        const stage = [], common = []
        for (const group of groups) {
            if (alwaysShown(group)) common.push(...group.items)
            else if (belongsToCurrentPhase(group)) stage.push(...group.items)
        }
        return stage.concat(common)
    }
    readonly property var pinnedItems: {
        if (!pinOrder.length) return []
        const visibleMacros = new Map()
        for (const entry of activeItems) {
            const note = entry.row.content
            if (note.type === "macro") visibleMacros.set(note.id, entry)
        }
        return pinOrder.filter(id => visibleMacros.has(id)).map(id => visibleMacros.get(id))
    }
    readonly property var reminders: activeItems.map(entry => entry.row.content).filter(note => note.type === "reminder")
    readonly property var displayGroups: {
        if (!pinOrder.length) return groups
        // Only the first section changes with the stage. Keep expanded general reminders alive.
        const ids = new Set(pinOrder)
        const result = [{ key: "pinned", code: "pinned", label: qsTr("置顶宏") }]
        for (const group of groups) {
            const items = group.items.filter(entry => !ids.has(entry.row.content.id))
            if (items.length) result.push(Object.assign({}, group, { items: items }))
        }
        return result
    }

    function selectStep(step) {
        const next = phases[phaseIndex + step]
        if (next) phaseSelected(next.raw)
    }

    component NotesButton: AppButton {
        compact: true
        visualScale: 1
        opacity: 1
    }
    component PhaseButton: NotesButton {
        variant: "ghost"
        iconStrokeWidth: 2.5
        implicitWidth: 26
        focusPolicy: Qt.NoFocus
        Accessible.name: tip
    }

    RowLayout {
        Layout.fillWidth: true

        Text {
            Layout.fillWidth: true
            text: qsTr("提醒与宏")
            color: Theme.textPrimary
            font.pixelSize: Theme.fs(12)
            font.weight: Font.DemiBold
        }
        NotesButton {
            objectName: "floatingDutyNotesResumeAuto"
            visible: root.canFollow && !root.automatic
            variant: "ghost"
            focusPolicy: Qt.NoFocus
            text: qsTr("恢复自动")
            onClicked: root.phaseSelected("")
        }
    }

    RowLayout {
        Layout.fillWidth: true
        visible: root.phases.length > 0
        spacing: 4

        PhaseButton {
            objectName: "floatingDutyNotesPrevious"
            iconName: "chevron-left"
            tip: qsTr("上一段")
            enabled: root.phaseIndex > 0
            onClicked: root.selectStep(-1)
        }
        Text {
            objectName: "floatingDutyNotesPhase"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            text: root.phaseTitle
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: Theme.textPrimary
            font.pixelSize: Theme.fs(12)
            font.weight: Font.DemiBold
        }
        PhaseButton {
            objectName: "floatingDutyNotesNext"
            iconName: "chevron-right"
            tip: qsTr("下一段")
            enabled: root.phaseIndex + 1 < root.phases.length
            onClicked: root.selectStep(1)
        }
    }

    Repeater {
        model: root.displayGroups
        delegate: ColumnLayout {
            id: section
            required property var modelData
            readonly property bool isPinGroup: modelData.code === "pinned"
            readonly property bool showLabel: isPinGroup || root.alwaysShown(modelData)
            readonly property bool open: isPinGroup ? root.pinnedItems.length > 0
                : showLabel || root.belongsToCurrentPhase(modelData)

            objectName: "floatingDutyNotesGroup_" + modelData.key
            visible: open
            Layout.fillWidth: true
            spacing: 4

            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.border }
            Text {
                visible: section.showLabel
                Layout.fillWidth: true
                text: section.modelData.label
                textFormat: Text.PlainText
                elide: Text.ElideRight
                ElideTip { floating: true }
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(11)
                font.weight: Font.DemiBold
            }
            Repeater {
                model: section.isPinGroup ? root.pinnedItems : section.open ? section.modelData.items : []
                delegate: ColumnLayout {
                    id: entry
                    required property var modelData
                    required property int index
                    readonly property var row: modelData.row
                    readonly property var note: row.content
                    readonly property bool macro: note.type === "macro"
                    // A reminder in a language with status icons is StyledText with the icons of the
                    // statuses it names (owner, 2026-12-06); any other is plain text, as a macro is.
                    readonly property bool iconed: !macro && root.community.statusMarks(note.language).length > 0
                    readonly property string copyKey: note.id + "macro"
                    property bool expanded: false

                    Layout.fillWidth: true
                    spacing: 2

                    Rectangle {
                        visible: entry.index > 0
                        Layout.fillWidth: true
                        Layout.topMargin: 3
                        implicitHeight: 1
                        color: Theme.border
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        visible: entry.macro
                        spacing: 4

                        Text {
                            Layout.fillWidth: true
                            text: entry.note.title
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            color: Theme.textPrimary
                            font.pixelSize: Theme.fs(11)
                            font.weight: Font.DemiBold
                        }
                        NotesButton {
                            objectName: "floatingDutyNotesCopy_" + entry.note.id
                            enabled: !Runtime.app.statisticsOverlay.locked
                            variant: enabled ? "secondary" : "ghost"
                            text: root.community.copiedKey === entry.copyKey ? qsTr("已复制") : qsTr("复制")
                            // The copy mark turns into the tick, which swings in (AppButton).
                            iconName: root.community.copiedKey === entry.copyKey ? "check" : "copy"
                            onClicked: root.community.copyLocalMacro(entry.note.id)
                        }
                    }
                    Text {
                        objectName: "floatingDutyNotesCopyError_" + entry.note.id
                        Layout.fillWidth: true
                        visible: text.length > 0
                        text: root.community.copyFailure?.key === entry.copyKey ? root.community.copyFailure.message : ""
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        color: Theme.red
                        font.pixelSize: Theme.fs(11)
                    }
                    Text {
                        id: body
                        objectName: "floatingDutyNotesBody_" + entry.note.id
                        Layout.fillWidth: true
                        // With status icons, every piece the player wrote is escaped and its spacing
                        // kept, which StyledText would fold (audit 2026-12-06, R2a-3). Its three lines
                        // end without an ellipsis, 「展开全文」 says there is more: Qt draws StyledText
                        // icons in the wrong places in elided text.
                        text: !entry.iconed ? entry.note.body // markup: escaped player text + local status icons (withStatusIcons)
                            : root.community.reminderText(entry.note, entry.note.body, font.pixelSize, true, true)
                        textFormat: entry.iconed ? Text.StyledText : Text.PlainText
                        wrapMode: Text.Wrap
                        maximumLineCount: entry.expanded ? 2147483647 : 3
                        elide: entry.expanded || entry.iconed ? Text.ElideNone : Text.ElideRight
                        color: Theme.textPrimary
                        font.pixelSize: Theme.fs(11)
                    }
                    NotesButton {
                        objectName: "floatingDutyNotesExpand_" + entry.note.id
                        visible: entry.expanded || body.truncated
                        variant: "ghost"
                        text: entry.expanded ? qsTr("收起") : qsTr("展开全文")
                        onClicked: entry.expanded = !entry.expanded
                    }
                }
            }
        }
    }

    Text {
        objectName: "floatingDutyNotesStageEmpty"
        visible: !!root.currentPhase && root.groups.length > 0
            && !root.groups.some(group => root.belongsToCurrentPhase(group))
        Layout.fillWidth: true
        text: qsTr("当前阶段暂无提醒或宏。")
        wrapMode: Text.WordWrap
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(11)
    }

    Text {
        objectName: "floatingDutyNotesEmpty"
        visible: root.groups.length === 0
        Layout.fillWidth: true
        text: qsTr("当前副本暂无提醒或宏。")
        wrapMode: Text.WordWrap
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(11)
    }
    NotesButton {
        objectName: "floatingDutyNotesManage"
        visible: root.groups.length === 0
        text: qsTr("打开提醒与宏")
        onClicked: root.manageRequested()
    }
}
