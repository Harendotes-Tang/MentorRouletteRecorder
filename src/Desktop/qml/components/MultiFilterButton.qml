pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// A filter capsule with a multi-select panel. An option may carry the number of entries it
// would leave with the other filters applied, so an empty choice is visible before it is made.
HistoryFilterButton {
    id: control

    property string title: ""
    /// [{ value, label, sub?, count?, objectName? }]
    property var options: []
    property var selection: []
    property bool searchable: false
    property string searchPlaceholder: ""
    property string emptyText: ""
    signal selectionEdited(var selection)

    readonly property int shownLimit: 12
    readonly property var chosenLabels: options.filter(option => selection.includes(option.value))
                                               .map(option => option.label)
    function summary(labels) {
        const separator = qsTr("、")
        return labels.length <= 2 ? labels.join(separator)
                                  : labels.slice(0, 2).join(separator) + " +" + (labels.length - 2)
    }
    /// The rows a searchable panel shows for `term`: the first dozen matches, then every one of
    /// `kept` (the chosen values) past them, so a choice always has its row. `hidden` counts the
    /// matches left out. `previous` are the options the panel listed when it opened (withLeft).
    function listed(term, kept, previous) {
        const wanted = searchable ? String(term || "").trim().toLowerCase() : ""
        // The second line counts too: a job is found by its abbreviation as well as its name.
        const matched = withLeft(previous).filter(option => !wanted || option.label.toLowerCase().includes(wanted)
                                                  || String(option.sub || "").toLowerCase().includes(wanted))
        const limit = searchable ? shownLimit : matched.length
        const rows = matched.slice(0, limit)
            .concat(matched.slice(limit).filter(option => kept.includes(option.value)))
        return { rows: rows, hidden: matched.length - rows.length }
    }
    /// `options`, with each of `previous` that the page has dropped since put back in its place and
    /// counted 0. A page may offer an option only while it is chosen (提醒与宏's 职业 lists a job
    /// no entry names while it is ticked): unticking it then removes neither its row nor, with the
    /// set of rows changed, every other row, and the keyboard focus stays on it (audit 2026-12-06,
    /// K3-3; docs/ui-design.md: 面板开着时勾选或取消勾选不增减行).
    function withLeft(previous) {
        const present = new Set(options.map(option => option.value))
        if (!previous || previous.every(option => present.has(option.value)))
            return options
        const out = []
        let next = 0
        for (const option of previous) {
            if (!present.has(option.value)) {
                out.push(Object.assign({}, option, { count: 0 }))
                continue
            }
            while (next < options.length) {
                const current = options[next++]
                out.push(current)
                if (current.value === option.value) break
            }
        }
        return out.concat(options.slice(next))
    }
    function toggle(value) {
        selectionEdited(selection.includes(value) ? selection.filter(entry => entry !== value)
                                                  : selection.concat([value]))
    }

    selected: selection.length > 0
    text: selected ? qsTr("%1：%2").arg(title, summary(chosenLabels)) : title
    menuWidth: 288
    Accessible.name: text

    menuContent: ColumnLayout {
        id: panel
        // The chosen values listed past the first dozen, and the options listed, are taken when the
        // panel opens and when the search changes, not on every tick: a tick then neither adds nor
        // removes a row, and the rows are kept by value (KeyedRows), so the check box that was
        // ticked keeps the keyboard focus and new counts from the page only update the rows in place.
        property var keptSelection: []
        property var keptOptions: []
        function relist() {
            panel.keptSelection = control.selection.slice()
            panel.keptOptions = control.options
        }
        readonly property var shown: control.listed(finder.text, panel.keptSelection, panel.keptOptions)
        spacing: 2
        Connections {
            target: control.menu
            function onAboutToShow() { panel.relist() }
        }
        Component.onCompleted: panel.relist()

        KeyedRows {
            id: keyedChoices
            records: panel.shown.rows
            keyRole: "value"
            view: choices
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.bottomMargin: 4
            spacing: 8
            Text {
                renderType: Theme.bodyRenderType
                textFormat: Text.PlainText
                text: control.title
                color: Theme.textPrimary
                font.bold: true
                font.pixelSize: Theme.fs(13)
            }
            // One plain label, read whole by a screen reader; nothing rolls glyph by glyph,
            // as with the list's own 「已选 %1 项」 (audit 2026-12-02, R2a-4).
            Text {
                objectName: "multiFilterCount"
                renderType: Theme.bodyRenderType
                Layout.fillWidth: true
                textFormat: Text.PlainText
                elide: Text.ElideRight
                text: control.selected ? qsTr("已选 %1 项").arg(control.selection.length) : qsTr("可多选")
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(12)
            }
            AppButton {
                compact: true
                variant: "ghost"
                text: qsTr("清空")
                enabled: control.selected
                onClicked: control.selectionEdited([])
            }
        }

        StyledTextField {
            id: finder
            visible: control.searchable
            searchField: true
            Layout.fillWidth: true
            Layout.bottomMargin: 4
            placeholderText: control.searchPlaceholder
            Accessible.name: control.searchPlaceholder
            onTextChanged: panel.relist()
        }

        Repeater {
            id: choices
            model: keyedChoices.order

            // The rows resolve top to bottom as the panel opens (card 32); rows a search
            // brings in later are simply there (HistoryFilterButton.rowsRevealing).
            delegate: MotionRowReveal {
                id: choiceRow
                required property string key
                required property int index
                readonly property var modelData: keyedChoices.byKey[choiceRow.key] || ({ value: "", label: "", count: 0 })
                row: index
                count: panel.shown.rows.length
                shown: control.rowsShown
                animated: Theme.motion && control.rowsRevealing
                Layout.fillWidth: true
                implicitWidth: choice.implicitWidth
                implicitHeight: choice.implicitHeight

                // UI Moments 08, card 32, as in every filter panel: each row has its own plate;
                // the row the pointer or the keys reach fades its plate in while the one they
                // left fades out (audit 2026-12-02, R2a-5).
                MotionRowHighlight {
                    objectName: "filterRowHighlight"
                    anchors.fill: parent
                    radius: Theme.radiusXs
                    color: Theme.fill
                    active: control.hotRow === box && (box.hovered || box.activeFocus)
                    animated: Theme.motion
                }

                RowLayout {
                    id: choice
                    readonly property var modelData: choiceRow.modelData
                    readonly property bool chosen: control.selection.includes(modelData.value)
                    anchors.fill: parent
                    spacing: 8

                    SelectionCheckBox {
                        id: box
                        objectName: choice.modelData.objectName || "multiFilterOption_" + choiceRow.key
                        Layout.fillWidth: true
                        implicitHeight: Math.max(30, contentItem.implicitHeight + 6)
                        topPadding: 3
                        bottomPadding: 3
                        focusPolicy: Qt.StrongFocus
                        text: choice.modelData.sub ? choice.modelData.label + " · " + choice.modelData.sub
                                                   : choice.modelData.label
                        checked: choice.chosen
                        onClicked: control.toggle(choice.modelData.value)
                        onHoveredChanged: if (hovered) control.hotRow = box
                        onActiveFocusChanged: if (activeFocus) control.hotRow = box
                    }
                    Text {
                        renderType: Theme.bodyRenderType
                        textFormat: Text.PlainText
                        visible: choice.modelData.count !== undefined
                        text: visible ? String(choice.modelData.count) : ""
                        color: choice.modelData.count > 0 || choice.chosen ? Theme.textSecondary : Theme.textMuted
                        font.pixelSize: Theme.fs(12)
                    }
                }
            }
        }

        Text {
            objectName: "multiFilterMore"
            renderType: Theme.bodyRenderType
            visible: panel.shown.hidden > 0
            Layout.fillWidth: true
            Layout.topMargin: 4
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: qsTr("还有 %1 项，输入名称查找").arg(panel.shown.hidden)
            color: Theme.textSecondary
            font.pixelSize: Theme.fs(12)
        }

        Text {
            renderType: Theme.bodyRenderType
            visible: choices.count === 0
            Layout.fillWidth: true
            Layout.topMargin: 4
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: control.emptyText
            color: Theme.textSecondary
            font.pixelSize: Theme.fs(12)
        }
    }
}
