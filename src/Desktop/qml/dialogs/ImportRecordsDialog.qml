pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls 6.8
import QtQuick.Layouts
import MentorRecorder 1.0
import "../components/Lucide.js" as Lucide

MotionDialog {
    id: dialog
    objectName: "importRecordsDialog"
    property var controller: typeof Runtime.importRecords !== "undefined" ? Runtime.importRecords : null
    readonly property bool working: controller ? controller.busy : false
    readonly property bool inputLocked: working || (controller && controller.pendingCommitConfirmation)
    readonly property var candidate: currentVisibleRow >= 0 ? controller.currentCandidate : ({})
    readonly property var evidence: currentVisibleRow >= 0 ? controller.currentEvidence : ({})
    readonly property string iconEvidenceText: evidence.icon_evidence_type === "classifier"
        ? qsTr("图标识别得分 %1/100").arg(Math.round(Number(evidence.icon_confidence || 0) * 100))
        : qsTr("图形相似度 %1%").arg(Math.round(Number(evidence.icon_confidence || 0) * 100))
    readonly property var rowData: currentVisiblePosition >= 0 ? visibleRows[currentVisiblePosition].row : ({})
    readonly property bool sourceError: rowData.source_error === true
    readonly property int jobChoiceIndex: jobOptionIndex()
    readonly property bool unsupportedSourceJob: jobChoiceIndex < 0
    property bool showMapping: false

    property bool showGameFacts: false
    property bool wholeImage: false
    property bool customTimeZoneSelected: false
    readonly property var timeZoneOptions: [
        { text: qsTr("北京时间（中国）"), value: "+08:00" },
        { text: qsTr("日本时间"), value: "+09:00" },
        { text: qsTr("世界标准时间（UTC）"), value: "+00:00" },
        { text: qsTr("其他地区（自定义）"), value: "" }
    ]

    component ImportCheckBox: SelectionCheckBox { }

    readonly property bool hasRows: controller && controller.rows.length > 0
    readonly property bool canMapColumns: controller && ["CSV", "XLS", "XLSX", "PASTE"].indexOf(controller.sourceKind) >= 0
    readonly property var regionOptions: [
        {value: "UNKNOWN", text: qsTr("未知区服")}, {value: "CN", text: qsTr("国服")},
        {value: "TC", text: qsTr("繁中服")}, {value: "GLOBAL", text: qsTr("国际服")}
    ]
    property string activeFilter: "all"
    property string navigationHint: ""
    property bool showRecognitionHints: false
    readonly property var recognitionHints: Theme.live(uniqueHints())
    readonly property var resultOptions: [
        {text: qsTr("未知 / 待补充"), value: "UNKNOWN"},
        {text: qsTr("通关"), value: "COMPLETED"},
        {text: qsTr("离开 / 放弃"), value: "LEFT_OR_ABANDONED"},
        {text: qsTr("进本前取消"), value: "CANCELLED_BEFORE_ENTRY"},
        {text: qsTr("断线"), value: "DISCONNECTED"},
        {text: qsTr("中断"), value: "INTERRUPTED"}
    ]
    readonly property var moodOptions: [
        {text: qsTr("未记录心情"), value: "unknown"},
        {text: qsTr("顺利"), value: "good"},
        {text: qsTr("一般"), value: "ok"},
        {text: qsTr("糟心"), value: "bad"}
    ]
    readonly property var entryModeOptions: [
        {text: qsTr("未知"), value: null},
        {text: qsTr("正常"), value: false},
        {text: qsTr("中途"), value: true}
    ]
    readonly property var visibleRows: projectRows(activeFilter)
    readonly property int currentVisiblePosition: controller ? visiblePositionOf(controller.currentRow) : -1
    readonly property int currentVisibleRow: currentVisiblePosition < 0 ? -1 : visibleRows[currentVisiblePosition].originalIndex
    // The number a row goes by in the list and above the record under review alike: its row in
    // the original sheet (source_row_number, which can skip numbers), else its place in the
    // preview (review 2026-12-14, #34).
    function rowNumber(row, originalIndex) { return row.source_row_number || originalIndex + 1 }
    readonly property int reviewPageSize: 100
    property int reviewPage: 0
    readonly property int pageCount: Math.max(1, Math.ceil(visibleRows.length / reviewPageSize))
    readonly property var pageRows: visibleRows.slice(reviewPage * reviewPageSize, (reviewPage + 1) * reviewPageSize)
    readonly property var listItems: groupedRows()
    readonly property int attentionCount: projectRows("attention").length
    readonly property int pendingJobCount: projectRows("pendingJobs").length
    readonly property int unknownJobCount: projectRows("unknown").length
    readonly property int unselectedCount: projectRows("unselected").length
    readonly property bool allImportableSelected: allRowsSelected()
    onVisibleRowsChanged: Qt.callLater(syncPageToCurrent)
    Connections {
        target: dialog.controller
        function onChanged() { Qt.callLater(dialog.syncPageToCurrent) }
    }
    // Rows whose source names no region - no 区服 column, a blank cell, or a cell reading 未知区服, which
    // the Collector carries as UNKNOWN like a blank one - take the region the dashboard
    // shows, or 国服 while it shows every region or 未知区服; screenshot cards (dlog, a CN source) take
    // 国服. The controller sets it after the first reading (audit 2026-11-03 H1-1, re-review RV3-1).
    // Without the application object (the dialog on its own) nothing is defaulted. The start page
    // shows this region and lets the person pick another before anything is read (chosenRegion).
    property string chosenRegion: ""
    Binding {
        target: dialog.controller
        property: "defaultRegion"
        when: !!dialog.controller
        value: {
            if (dialog.chosenRegion.length > 0) return dialog.chosenRegion
            const app = typeof Runtime.app === "undefined" ? null : Runtime.app
            const shown = app && typeof app.recordRegion === "string" ? app.recordRegion : null
            if (shown === null) return ""
            return ["CN", "TC", "GLOBAL"].indexOf(shown) >= 0 ? shown : "CN"
        }
    }

    /// A field showing one stored value (of the current candidate, or the batch's time zone). Every
    /// re-read of the candidate writes the stored value in, as a binding would, but only while the
    /// field is not being edited: a re-read - the baseline chips, a dashboard update, a reconnect -
    /// never replaces what the user is typing (audit 2026-11-03 L2-1).
    component CandidateField: StyledTextField {
        id: candidateField
        property string storedText: ""
        function showStored() { if (!activeFocus) text = storedText }
        onStoredTextChanged: showStored()
        Component.onCompleted: text = storedText
        Connections {
            target: dialog
            function onCandidateChanged() { candidateField.showStored() }
        }
    }

    component FieldLabel: Text {
        textFormat: Text.PlainText
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(12)
        Layout.preferredWidth: 82
        Layout.maximumWidth: 82
        wrapMode: Text.WordWrap
    }
    component SectionHeading: Text {
        textFormat: Text.PlainText
        color: Theme.textPrimary
        font.pixelSize: Theme.fs(13)
        font.bold: true
    }
    component FilterButton: Button {
        id: filterControl
        property string filterKey
        property int count: 0
        property string label: ""
        // The ring that glides to the chosen filter (card 02); the fill and the count's
        // colour follow it as it passes over this button.
        property ChoiceGlide plate: null
        readonly property bool covered: !!plate && plate.coverOf(filterControl) > 0.5
        focusPolicy: Qt.TabFocus
        hoverEnabled: true
        // The button has no `text`, so a screen reader is told its label and count here.
        Accessible.name: filterControl.label + " " + filterControl.count
        implicitHeight: 27
        implicitWidth: filterText.implicitWidth + 14
        padding: 0
        // The count rolls as rows are ticked, re-checked or re-read; the label beside it
        // is plain text, so only the figure moves.
        contentItem: Item {
            implicitWidth: filterText.implicitWidth
            implicitHeight: filterText.implicitHeight
            Row {
                id: filterText
                anchors.centerIn: parent
                spacing: 4
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    textFormat: Text.PlainText
                    text: filterControl.label
                    font.pixelSize: Theme.fs(11)
                    color: filterControl.covered ? Theme.accent : Theme.textSecondary
                }
                RollingNumber {
                    anchors.verticalCenter: parent.verticalCenter
                    width: implicitWidth
                    height: implicitHeight
                    text: String(filterControl.count)
                    font.pixelSize: Theme.fs(11)
                    color: filterControl.covered ? Theme.accent : Theme.textSecondary
                }
            }
        }
        background: Rectangle {
            radius: Theme.radiusS
            color: filterControl.covered ? Theme.accentMuted
                   : filterControl.hovered ? Theme.fill : Theme.surface
            border.color: filterControl.visualFocus ? Theme.accent : filterControl.covered ? "transparent" : Theme.border
            border.width: filterControl.visualFocus ? 2 : 1
        }
        onClicked: dialog.chooseFilter(filterKey)
    }

    function rowNeedsAttention(row) {
        const e = row.evidence || {}
        return e.duty_candidate_pending === true || e.job_candidate_pending === true
                || (row.errors || []).length > 0 || row.status === "conflict"
                || row.status === "possible_duplicate" || row.status === "invalid"
                || row.status === "error"
    }
    function uniqueHints() {
        // The screenshot reader keeps its warnings in their source text
        // (ScreenshotImportParser.cpp); they are translated here, for the language
        // on screen. The Collector's own row warnings arrive in the interface
        // language as warning_texts (ImportRecordsController, from warning_refs),
        // with its Chinese still in warnings. A warning both of them give is shown
        // once: the two are compared by their Simplified Chinese, which is the same
        // in every interface language even where the two translations differ.
        const collector = rowData.warnings || []
        const shown = rowData.warning_texts || collector
        let sources = []
        let hints = []
        function add(source, text) {
            if (sources.indexOf(source) >= 0) return
            sources.push(source)
            hints.push(text)
        }
        for (let i = 0; i < collector.length; ++i)
            add(String(collector[i]), shown[i])
        for (let message of (evidence.warnings || []))
            add(String(message), qsTranslate("mr::ScreenshotImportParser", message))
        return hints
    }
    function projectRows(filter) {
        const rows = controller ? controller.rows : []
        let result = []
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            const c = row.candidate || {}
            if (filter === "attention" && !rowNeedsAttention(row)) continue
            if (filter === "pendingJobs" && !jobGuessPending(row)) continue
            const jobId = Object.prototype.hasOwnProperty.call(c, "job_id") ? c.job_id : (row.run || {}).job_id
            if (filter === "unknown" && jobId !== null && jobId !== undefined) continue
            if (filter === "unselected" && row.selected === true) continue
            result.push({originalIndex: i, row: row})
        }
        return result
    }
    function sourceName(path) {
        return String(path || "").replace(/\\/g, "/").split("/").pop()
    }
    function groupedRows() {
        let result = []
        let previousSource = null
        let sourceNumbers = {}
        let sourceCount = 0
        const all = controller ? controller.rows : []
        for (let i = 0; i < all.length; ++i) {
            const source = (all[i].evidence || {}).source_image || ""
            if (source && sourceNumbers[source] === undefined) sourceNumbers[source] = ++sourceCount
        }
        for (let item of pageRows) {
            const source = (item.row.evidence || {}).source_image || ""
            if (source !== previousSource) {
                let count = 0
                for (let entry of pageRows)
                    if (((entry.row.evidence || {}).source_image || "") === source) ++count
                result.push({originalIndex: -1, source: source,
                    label: source ? qsTr("截图 %1 · %2").arg(sourceNumbers[source], sourceName(source))
                                  : (controller ? controller.sourceLabel : qsTr("导入记录")), count: count})
                previousSource = source
            }
            result.push(item)
        }
        return result
    }
    function jobGuessPending(row) {
        return !!row && (row.evidence || {}).job_candidate_pending === true
    }
    function allRowsSelected() {
        const rows = controller ? controller.rows : []
        let importable = 0
        for (let row of rows) {
            if (row.can_import === true) {
                ++importable
                if (row.selected !== true) return false
            }
        }
        return importable > 0
    }
    function chooseFilter(filter) {
        flushEditors()
        activeFilter = filter
        navigationHint = ""
        showRecognitionHints = false
        if (currentVisiblePosition < 0) reviewPage = 0
        syncPageToCurrent()
        candidateList.forceActiveFocus(Qt.MouseFocusReason)
    }
    function syncPageToCurrent() {
        if (!controller) return
        if (currentVisiblePosition >= 0) {
            reviewPage = Math.floor(currentVisiblePosition / reviewPageSize)
            return
        }
        reviewPage = Math.max(0, Math.min(reviewPage, pageCount - 1))
        controller.currentRow = pageRows.length ? pageRows[0].originalIndex : -1
    }
    function choosePage(page) {
        flushEditors()
        reviewPage = Math.max(0, Math.min(page, pageCount - 1))
        if (pageRows.length) controller.currentRow = pageRows[0].originalIndex
        candidateList.forceActiveFocus(Qt.TabFocusReason)
    }
    function visiblePositionOf(row) {
        for (let i = 0; i < visibleRows.length; ++i)
            if (visibleRows[i].originalIndex === row) return i
        return -1
    }
    function navigateRow(delta) {
        const next = currentVisiblePosition < 0 ? reviewPage * reviewPageSize : currentVisiblePosition + delta
        if (next >= 0 && next < visibleRows.length) selectRow(visibleRows[next].originalIndex)
        candidateList.forceActiveFocus(Qt.MouseFocusReason)
    }
    function checkAndNext() {
        // Snapshot the filtered original indices before selecting hides a row.
        const rows = visibleRows.slice()
        const position = currentVisiblePosition
        const row = currentVisibleRow
        if (row < 0 || inputLocked) return
        flushEditors()
        if (row !== currentVisibleRow) return
        if (!controller.previewValid) {
            navigationHint = qsTr("内容有修改，请先重新校验再勾选。")
            return
        }
        // Nothing changed: the preview cannot import this row, and its status says why
        // (review 2026-12-16).
        if (!rowData.can_import) {
            navigationHint = qsTr("这一条不能勾选：%1").arg(statusLabel(rowData))
            return
        }

        controller.setRowSelected(row, true)
        navigationHint = ""
        if (position >= 0 && position + 1 < rows.length)
            controller.currentRow = rows[position + 1].originalIndex
        else if (visibleRows.length && activeFilter === "unselected")
            controller.currentRow = visibleRows[0].originalIndex
        syncPageToCurrent()
        candidateList.forceActiveFocus(Qt.MouseFocusReason)
    }
    function setChecked(row, selected) {
        if (row < 0 || inputLocked) return
        flushEditors()
        if (!controller.previewValid || visiblePositionOf(row) < 0) return
        const offset = candidateList.contentY - candidateList.originY
        const position = currentVisiblePosition
        controller.setRowSelected(row, selected)
        if (activeFilter !== "unselected" || !selected) return
        if (position >= 0 && currentVisiblePosition < 0 && visibleRows.length)
            controller.currentRow = visibleRows[Math.min(position, visibleRows.length - 1)].originalIndex
        candidateList.restoreOffset(offset)
    }
    function toggleCurrentSelection() {
        setChecked(currentVisibleRow, rowData.selected !== true)
        candidateList.forceActiveFocus(Qt.MouseFocusReason)
    }
    function editorOwnsPaste() {
        const window = dialog.contentItem.Window.window
        return isPasteEditor(window ? window.activeFocusItem : null)
    }
    function isPasteEditor(item: var): bool {
        // Keep custom input controls eligible by their editing properties.
        return !!item && (item.selectByMouse !== undefined || item.preeditText !== undefined
                         || item.editable !== undefined)
    }
    // The source button that started the current recognition or re-check shows it as busy; the
    // others it disables stay plain. A start that did not begin any work (a cancelled file
    // choice, an empty clipboard) leaves no one marked.
    property string workStarter: ""
    onWorkingChanged: if (!working) workStarter = ""
    function startedBy(name) {
        return working && !(controller && controller.committing) && workStarter === name
    }
    function startWork(name, action) {
        workStarter = name
        action()
        if (!working) workStarter = ""
    }
    function openBatch() {
        flushEditors()
        if (!controller.previewValid || controller.selectedCount === 0) return
        batchRegion.currentIndex = 0
        batchJob.currentIndex = 0
        batchResult.currentIndex = 0
        batchMood.currentIndex = 0
        batchDialog.open()
    }

    modal: true
    width: Math.min(hasRows ? 1240 : 760, parent ? parent.width - 32 : 1240)
    x: parent ? Math.round((parent.width - width) / 2) : 0
    y: parent ? Math.round((parent.height - height) / 2) : 0
    height: Math.min(hasRows ? 800 : 500, parent ? parent.height - 40 : 800)
    padding: 18
    closePolicy: controller && (controller.committing || controller.pendingCommitConfirmation)
                 ? Popup.NoAutoClose : Popup.CloseOnEscape
    background: DialogFrame {}
    Overlay.modal: Rectangle { color: Theme.modalScrim(dialog.palette.shadow) }

    function openDialog() {
        if (controller && !controller.committing && !controller.pendingCommitConfirmation)
            controller.reset()
        activeFilter = "all"
        reviewPage = 0
        navigationHint = ""
        showRecognitionHints = false
        showMapping = false
        wholeImage = false
        customTimeZoneSelected = false
        chosenRegion = ""
        mapDuty.text = ""
        mapJob.text = ""
        mapDate.text = ""
        mapReflection.text = ""
        mapEntryMode.text = ""
        pastedText.text = ""
        open()
    }
    function flushReflection() {
        const row = reflectionEditor.editingRow
        if (visiblePositionOf(row) >= 0 && reflectionEditor.text !== reflectionEditor.originalText) {
            const text = reflectionEditor.text
            reflectionEditor.originalText = text
            controller.updateCandidate(row, {reflection_text: text})
        }
    }
    function selectRow(row) {
        flushEditors()
        if (visiblePositionOf(row) < 0) return
        controller.currentRow = row
        syncPageToCurrent()
    }
    function flushEditors() {
        // AppButton accepts Tab focus, so clicking an action may leave a text
        // field focused. Blur it first to commit onEditingFinished values.
        importContent.forceActiveFocus(Qt.MouseFocusReason)
        flushReflection()
    }
    function edit(key, value) {
        let changes = {}
        changes[key] = value
        updateCurrentCandidate(changes)
    }
    function updateCurrentCandidate(changes) {
        const row = currentVisibleRow
        if (row < 0 || inputLocked) return
        flushReflection()
        if (row === currentVisibleRow) controller.updateCandidate(row, changes)
    }
    function value(key) { return candidate && candidate[key] !== null && candidate[key] !== undefined ? String(candidate[key]) : "" }
    /// 耗时（毫秒）as typed: digits, with or without thousands separators, become the number; any
    /// other entry goes to the Collector as typed and is refused on the row like the same cell of
    /// a file (import.row.field_not_count, "not a non-negative integer"). Number() made it NaN,
    /// stored as no duration, and erased a duration the source gave without a word
    /// (audit 2026-12-06, L2-1).
    function durationValue(text) {
        const typed = String(text).trim()
        if (typed.length === 0)
            return null
        const digits = typed.replace(/[,，_\s]/g, "")
        return /^\d+$/.test(digits) ? Number(digits) : typed
    }

    function entryModeIndex() {
        const raw = candidate ? candidate.joined_in_progress : null
        if (raw === true) return 2
        if (raw === false) return 1
        if (raw === null || raw === undefined || String(raw).trim() === "") return 0
        // Text belongs to the source candidate. Display the Collector's normalized
        // boolean without rewriting the original candidate during unrelated edits.
        const normalized = rowData && rowData.run ? rowData.run.joined_in_progress : undefined
        if (normalized === true) return 2
        if (normalized === false) return 1
        return -1
    }

    // ---------------------------------------------------------- 游戏名称 --
    // A candidate stores the Chinese client's names; the dialog shows them in
    // the interface language (Theme.dutyLabel / jobLabel). The 副本 and 副本类别
    // fields show the shown name, and what they write back is always a Chinese
    // name: left as shown they keep the stored one, and a name typed in the
    // interface language is mapped back to the catalogue's.
    /// The duty of candidate \a c as shown; "" without one.
    function dutyNameOf(c) {
        const name = c && c.duty_name !== null && c.duty_name !== undefined ? String(c.duty_name) : ""
        return name.length > 0 ? (Theme.dutyLabel(c.content_id, name) || name) : ""
    }
    /// The job of candidate \a c as shown; "" without one.
    function jobNameOf(c) {
        const name = c && c.job_name !== null && c.job_name !== undefined ? String(c.job_name) : ""
        return name.length > 0 ? (Theme.jobLabel(c.job_id, name) || name) : ""
    }
    readonly property string candidateDutyLabel: {
        const run = rowData.run || ({})
        const id = Theme.nameId(candidate.content_id) !== null ? candidate.content_id : run.content_id
        const choices = controller ? (controller.dutyChoices || []) : []
        for (let i = 0; i < choices.length; ++i) {
            if (id !== undefined && id !== null && choices[i].name_ambiguous === true
                    && Number(choices[i].content_id) === Number(id))
                return Theme.dutyChoiceLabel(Object.assign({}, choices[i], {duty_name: candidate.duty_name || choices[i].duty_name}))
        }
        return dutyNameOf(candidate)
    }
    readonly property string candidateCategoryLabel: Theme.categoryName(value("duty_category"))
    /// An explicit choice label, a unique exact name, or the sole preferred
    /// same-name entry. Ambiguous names never select the first catalogue row.
    function catalogueDutyShownAs(typed) {
        const query = String(typed || "").trim().toLowerCase()
        if (!query || !controller)
            return null
        const choices = controller.dutyChoices || []
        const matches = []
        for (let i = 0; i < choices.length; ++i) {
            const row = choices[i]
            if (row.name_ambiguous === true && Theme.dutyChoiceLabel(row).toLowerCase() === query)
                return row
            if (String(row.duty_name || "").toLowerCase() === query
                    || Theme.dutyName(row).toLowerCase() === query)
                matches.push(row)
        }
        if (matches.length === 1) return matches[0]
        const preferred = matches.filter(function(row) { return row.preferred_for_name_matching === true })
        return preferred.length === 1 ? preferred[0] : null
    }
    readonly property bool ambiguousDutyName: {
        const run = rowData.run || ({})
        if (Theme.nameId(candidate.content_id) !== null || Theme.nameId(run.content_id) !== null)
            return false
        if (!controller) return false
        const name = String(candidate.duty_name || "").trim().toLowerCase()
        if (!name) return false
        const choices = controller.dutyChoices || []
        let count = 0
        for (let i = 0; i < choices.length; ++i) {
            if (String(choices[i].duty_name || "").toLowerCase() === name
                    || Theme.dutyName(choices[i]).toLowerCase() === name)
                ++count
        }
        return count > 1 && !catalogueDutyShownAs(name)
    }
    /// Selecting a catalogue duty writes name and identity together.
    function acceptDuty(duty) {
        updateCurrentCandidate({
            duty_name: duty.duty_name, content_id: duty.content_id,
            territory_id: duty.territory_id, duty_category: duty.duty_category,
            duty_source: "manual"
        })
    }
    /// 副本 left: unchanged it re-sends the stored name (which still marks a
    /// pending candidate as looked at), a translated catalogue name stores the
    /// catalogue duty, anything else is free text as before.
    function finishDutyName(typed) {
        if (typed === candidateDutyLabel) {
            edit("duty_name", value("duty_name"))
            return
        }
        const duty = catalogueDutyShownAs(typed)
        if (duty)
            acceptDuty(duty)
        else
            edit("duty_name", typed)
    }
    /// The catalogue's (Chinese) category a typed one stands for; else as typed.
    function canonicalCategory(typed) {
        const text = String(typed || "").trim()
        if (!text || !controller)
            return text
        const lower = text.toLowerCase()
        const choices = controller.dutyChoices || []
        const seen = {}
        for (let i = 0; i < choices.length; ++i) {
            const category = String(choices[i].duty_category || "")
            if (!category || seen[category])
                continue
            seen[category] = true
            if (category === text || Theme.categoryName(category).toLowerCase() === lower)
                return category
        }
        return text
    }
    function finishCategory(typed) {
        if (typed === candidateCategoryLabel)
            return
        const category = canonicalCategory(typed)
        if (category !== value("duty_category"))
            edit("duty_category", category || null)
    }
    function optionIndex(options, field, current) {
        for (let i = 0; i < options.length; ++i)
            if (options[i][field] === current)
                return i
        return 0
    }
    function jobOptionIndex() {
        if (!controller || candidate.job_id === null || candidate.job_id === undefined)
            return 0
        const options = controller.jobChoices
        for (let i = 0; i < options.length; ++i)
            if (options[i].job_id === candidate.job_id)
                return i
        return -1
    }
    function timeZoneChoiceIndex() {
        if (!customTimeZoneSelected) {
            const zone = controller ? controller.timeZone : "+08:00"
            for (let i = 0; i < timeZoneOptions.length - 1; ++i)
                if (timeZoneOptions[i].value === zone)
                    return i
        }
        return timeZoneOptions.length - 1
    }
    function statusLabel(row) {
        if (!controller.previewValid)
            return qsTr("需重新校验")
        if (row.can_import) {
            const labels = []
            if (row.status === "possible_duplicate") labels.push(qsTr("可能重复，请核对"))
            if (jobGuessPending(row)) labels.push(qsTr("职业待确认"))
            if ((row.evidence || {}).duty_candidate_pending) labels.push(qsTr("副本待复核"))
            if (labels.length) return labels.join(" · ")
        }
        switch (row.status) {
        case "new": return row.incomplete ? qsTr("待补充信息") : qsTr("可导入")
        case "duplicate": return qsTr("重复，跳过")
        case "conflict": return qsTr("冲突，保留本地")
        default: return qsTr("需要修正")
        }
    }
    function applyMapping() {
        let mapping = {}
        const fields = [ [mapDuty.text, "duty_name"], [mapJob.text, "job_name"],
                         [mapDate.text, "source_recorded_at"], [mapReflection.text, "reflection_text"],
                         [mapEntryMode.text, "joined_in_progress"] ]
        for (let field of fields)
            if (field[0].trim().length > 0)
                mapping[field[0].trim()] = field[1]
        controller.columnMapping = mapping
        controller.revalidate()
    }

    onClosed: {
        if (!controller || controller.committing || controller.pendingCommitConfirmation)
            return
        if (controller.sourceKind === "SCREENSHOT")
            controller.reset()
        else
            controller.cancel()
    }
    // Opening and mouse row changes blur editors without highlighting a toolbar
    // action. Tab still enters the first button and retains its keyboard cue.
    onOpened: importContent.forceActiveFocus(Qt.PopupFocusReason)


    contentItem: ColumnLayout {
        id: importContent
        objectName: "importContent"
        KeyNavigation.tab: chooseInput
        spacing: 12
        ColumnLayout {
            Layout.fillWidth: true; spacing: 6
            RowLayout {
                Layout.fillWidth: true
                Text { textFormat: Text.PlainText; text: qsTr("导入本人记录"); color: Theme.textPrimary; font.pixelSize: Theme.fs(18); font.bold: true }
                Item { Layout.fillWidth: true }
                AppButton { objectName: "importTemplatesOpen"; text: qsTr("模板与填写说明"); iconName: "book-open-text"; variant: "ghost"; compact: true; enabled: !dialog.inputLocked; onClicked: templatesDialog.open() }
                AppButton { text: ""; iconName: "x"; variant: "ghost"; compact: true; Layout.preferredWidth: 26; focusPolicy: Qt.NoFocus; enabled: !dialog.controller || (!dialog.controller.committing && !dialog.controller.pendingCommitConfirmation); Accessible.name: qsTr("关闭导入记录"); onClicked: { dialog.controller.cancel(); dialog.close() } }
            }
            Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: dialog.hasRows ? qsTr("对照原图或原文件核对后再导入。未提供结果的记录会预填为通关，请确认；不知道的游戏时间可以留空，以后再补。") : qsTr("把以前记在别处的导随记录搬进来。导入前可以逐条核对，确认后才写入历史记录。"); color: Theme.textSecondary; font.pixelSize: Theme.fs(12); wrapMode: Text.WordWrap }
        }
        Rectangle {
            Layout.fillWidth: true; Layout.preferredHeight: timeZonePreset.currentIndex === dialog.timeZoneOptions.length - 1 ? 78 : 48
            visible: dialog.hasRows; color: Theme.contentBackground; radius: Theme.radiusS
            RowLayout {
                anchors.fill: parent; anchors.margins: 9; spacing: 12
                Text {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true; Layout.minimumWidth: 70
                    text: dialog.controller && dialog.controller.sourceKind === "SCREENSHOT" ? qsTr("%1 张截图 · %2 条记录").arg(dialog.controller.sourceImageCount, dialog.controller.rows.length) : dialog.controller ? dialog.controller.sourceLabel : ""
                    elide: Text.ElideMiddle; color: Theme.textPrimary; font.pixelSize: Theme.fs(12)
                    AppToolTip { visible: toolbarSourceHover.hovered; text: dialog.controller ? dialog.controller.sourceLabel : "" }
                    HoverHandler { id: toolbarSourceHover }
                }
                Item { id: reviewActions; Layout.preferredWidth: sourceActions.implicitWidth; Layout.preferredHeight: 30 }
                Item { id: reviewZone; Layout.preferredWidth: sourceZone.implicitWidth; Layout.fillHeight: true }
            }
        }
        Text {
            id: importStatusLabel
            textFormat: Text.PlainText; Layout.fillWidth: true; objectName: "importStatus"; visible: dialog.working || (dialog.controller && dialog.controller.phase === "complete") || (dialog.hasRows && !dialog.controller.previewValid); text: dialog.controller ? dialog.controller.statusText : ""; color: Theme.textSecondary; font.pixelSize: Theme.fs(12)
            // The import result keeps its per-region baseline lines whole; a long file name while
            // recognising stays clamped, its full text a hover away (audit 2026-11-03 L2-5).
            maximumLineCount: dialog.controller && dialog.controller.phase === "complete" ? 8 : 2; elide: Text.ElideRight; wrapMode: Text.WordWrap
            // While recognising, reading or saving, a turning ring leads the sentence.
            leftPadding: importBusy.visible ? importBusy.width + 6 : 0
            BusyMark { id: importBusy; objectName: "importBusySpinner"; visible: dialog.working; width: 14; height: 14; y: Math.round((importStatusLabel.font.pixelSize * 1.35 - height) / 2) }
            AppToolTip { objectName: "importStatusToolTip"; visible: importStatusHover.hovered && importStatusLabel.truncated; text: importStatusLabel.text }
            HoverHandler { id: importStatusHover }
        }
        Text {
            textFormat: Text.PlainText
            id: importErrorLabel
            objectName: "importError"; Layout.fillWidth: true; visible: text.length > 0
            text: dialog.controller ? dialog.controller.errorText : qsTr("暂时无法导入记录，请重新打开软件后重试。")
            color: Theme.red; font.pixelSize: Theme.fs(12); wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
            AppToolTip { objectName: "importErrorToolTip"; visible: importErrorHover.hovered; text: importErrorLabel.text }
            HoverHandler { id: importErrorHover }
        }
        Item {
            Layout.fillWidth: true; Layout.fillHeight: true; Layout.minimumHeight: 150
            DropArea {
                anchors.fill: parent; enabled: !dialog.inputLocked
                onDropped: function(drop) { dialog.flushEditors(); if (drop.hasUrls) { dialog.controller.importFiles(drop.urls); drop.acceptProposedAction() } else if (drop.hasText) { dialog.controller.importText(drop.text); drop.acceptProposedAction() } }
            }
            ColumnLayout {
                anchors.fill: parent; visible: !dialog.hasRows; spacing: 14
                Rectangle {
                    id: dropSurface
                    Layout.fillWidth: true; Layout.fillHeight: true; Layout.minimumHeight: 190
                    color: Theme.insetBackground; radius: Theme.radiusM
                    border.color: Theme.neutral300; border.width: 1
                    ColumnLayout {
                        anchors.centerIn: parent; width: parent.width - 32; spacing: 12
                        Image { Layout.alignment: Qt.AlignHCenter; Layout.preferredWidth: 30; Layout.preferredHeight: 30; source: Lucide.source("folder-open", Theme.accent) }
                        Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: qsTr("把截图或表格文件拖到这里"); color: Theme.textPrimary; font.pixelSize: Theme.fs(16); font.bold: true; horizontalAlignment: Text.AlignHCenter }
                        Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: qsTr("截图可以一次选多张；剪贴板里的截图或表格也能直接粘贴。"); color: Theme.textSecondary; font.pixelSize: Theme.fs(12); wrapMode: Text.WordWrap; horizontalAlignment: Text.AlignHCenter }
                        Item { id: startActions; Layout.alignment: Qt.AlignHCenter; Layout.preferredWidth: sourceActions.implicitWidth; Layout.preferredHeight: 32 }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true; spacing: 24
                    ColumnLayout {
                        Layout.fillWidth: true; Layout.preferredWidth: 1; Layout.alignment: Qt.AlignTop; spacing: 4
                        SectionHeading { text: qsTr("截图") }
                        Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: qsTr("每批最多 20 张，只在本机识别。预览时可对照原图核对识别结果。"); color: Theme.textSecondary; font.pixelSize: Theme.fs(12); wrapMode: Text.WordWrap }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true; Layout.preferredWidth: 1; Layout.alignment: Qt.AlignTop; spacing: 4
                        SectionHeading { text: qsTr("表格与备份") }
                        Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: qsTr("支持 CSV、Excel（.xls / .xlsx）、JSON 和数据库备份。可先保存模板填写；表头不一致时，点「列映射」指定各列的名称。"); color: Theme.textSecondary; font.pixelSize: Theme.fs(12); wrapMode: Text.WordWrap }
                    }
                }
                AppButton { objectName: "importManualPasteOpen"; text: qsTr("手动粘贴表格文字"); variant: "ghost"; compact: true; Layout.alignment: Qt.AlignLeft; enabled: !dialog.inputLocked; onClicked: pasteDialog.open() }
            }
            RowLayout {
                id: reviewColumns
                anchors.fill: parent; visible: dialog.hasRows; spacing: 12
                readonly property real leftWidth: Math.max(224, Math.min(350, width * 0.29))
                readonly property real remainder: width - leftWidth - 24
                readonly property real centerWidth: Math.max(270, Math.min(remainder * 0.51, remainder - 310))
                ColumnLayout {
                    Layout.preferredWidth: reviewColumns.leftWidth; Layout.minimumWidth: 224; Layout.maximumWidth: reviewColumns.leftWidth; Layout.fillHeight: true; spacing: 8
                    Item {
                        Layout.fillWidth: true; Layout.preferredHeight: filterFlow.childrenRect.height
                        Flow {
                            id: filterFlow
                            width: parent.width; spacing: 5
                            FilterButton { objectName: "importFilterAll"; filterKey: "all"; label: qsTr("全部"); count: dialog.controller ? dialog.controller.rows.length : 0; enabled: !dialog.inputLocked; plate: filterPlate }
                            FilterButton { objectName: "importFilterAttention"; filterKey: "attention"; label: qsTr("需处理"); count: dialog.attentionCount; enabled: !dialog.inputLocked; plate: filterPlate }
                            FilterButton {
                                objectName: "importFilterPendingJobs"; filterKey: "pendingJobs"
                                label: qsTr("职业待确认"); count: dialog.pendingJobCount
                                visible: count > 0 || dialog.activeFilter === filterKey
                                enabled: !dialog.inputLocked; plate: filterPlate
                            }
                            FilterButton { objectName: "importFilterUnknownJob"; filterKey: "unknown"; label: qsTr("职业未知"); count: dialog.unknownJobCount; enabled: !dialog.inputLocked; plate: filterPlate }
                            FilterButton { objectName: "importFilterUnselected"; filterKey: "unselected"; label: qsTr("未勾选"); count: dialog.unselectedCount; enabled: !dialog.inputLocked; plate: filterPlate }
                        }
                        // Card 02 (Day Picker): one accent ring glides, stretching, to the chosen filter,
                        // onto the other line of the wrapping row too (ChoiceGlide); a button counts as
                        // under it by the share of it the ring covers now, across and down.
                        ChoiceGlide {
                            id: filterPlate
                            objectName: "importFilterGlide"
                            chosen: {
                                for (let i = 0; i < filterFlow.children.length; ++i)
                                    if (filterFlow.children[i].filterKey === dialog.activeFilter) return filterFlow.children[i]
                                return null
                            }
                            radius: Theme.radiusS
                            color: "transparent"
                            border.width: 1
                            border.color: Theme.accent
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true; spacing: 5
                        ImportCheckBox { objectName: "importSelectAll"; text: qsTr("全选整批可导入"); checked: dialog.allImportableSelected; enabled: !dialog.inputLocked && dialog.controller && dialog.controller.previewValid; onClicked: { dialog.flushEditors(); dialog.controller.setAllImportableSelected(checked) } }
                        Item { Layout.fillWidth: true }
                        AppButton { objectName: "importBatchOpen"; text: qsTr("批量设置"); compact: true; Layout.preferredWidth: 72; enabled: !dialog.inputLocked && dialog.controller && dialog.controller.previewValid && dialog.controller.selectedCount > 0; onClicked: dialog.openBatch() }
                    }
                    RowLayout {
                        Layout.fillWidth: true; spacing: 4
                        AppButton {
                            objectName: "importPreviousPage"; text: ""; iconName: "chevron-left"; compact: true
                            enabled: !dialog.inputLocked && dialog.reviewPage > 0
                            Accessible.name: qsTr("上一页")
                            tip: qsTr("上一页")
                            onClicked: dialog.choosePage(dialog.reviewPage - 1)
                        }
                        Text {
                            objectName: "importPageLabel"; textFormat: Text.PlainText; Layout.fillWidth: true
                            text: qsTr("第 %1 / %2 页").arg(dialog.reviewPage + 1, dialog.pageCount) + "\n"
                                + qsTr("%1–%2 / %3 条").arg(dialog.visibleRows.length ? dialog.reviewPage * dialog.reviewPageSize + 1 : 0,
                                                           Math.min((dialog.reviewPage + 1) * dialog.reviewPageSize, dialog.visibleRows.length),
                                                           dialog.visibleRows.length)
                            color: Theme.textSecondary; font.pixelSize: Theme.fs(11); horizontalAlignment: Text.AlignHCenter
                        }
                        AppButton {
                            objectName: "importNextPage"; text: ""; iconName: "chevron-right"; compact: true
                            enabled: !dialog.inputLocked && dialog.reviewPage + 1 < dialog.pageCount
                            Accessible.name: qsTr("下一页")
                            tip: qsTr("下一页")
                            onClicked: dialog.choosePage(dialog.reviewPage + 1)
                        }
                    }
                    ListView {
                        id: candidateList
                        objectName: "importCandidates"
                        Layout.fillWidth: true; Layout.fillHeight: true; clip: true; spacing: 3; model: dialog.listItems.length; activeFocusOnTab: true
                        currentIndex: dialog.currentVisibleRow < 0 ? -1
                            : dialog.listItems.findIndex(item => item.originalIndex === dialog.currentVisibleRow)
                        highlightFollowsCurrentItem: false
                        function restoreOffset(offset) {
                            Qt.callLater(function() {
                                if (dialog.activeFilter !== "unselected" || !candidateList.count) return
                                candidateList.forceLayout()
                                candidateList.contentY = candidateList.originY
                                    + Math.max(0, Math.min(offset, candidateList.contentHeight - candidateList.height))
                            })
                        }
                        onCurrentIndexChanged: Qt.callLater(function() {
                            const row = candidateList.currentIndex
                            if (row < 0 || row >= dialog.listItems.length) return
                            const precedingGroup = row > 0 && dialog.listItems[row - 1].originalIndex < 0
                            candidateList.positionViewAtIndex(precedingGroup ? row - 1 : row, ListView.Contain)
                        })
                        ScrollBar.vertical: ScrollBar {}
                        Keys.onPressed: function(event) {
                            if (!activeFocus || dialog.inputLocked || dialog.visibleRows.length === 0) return
                            if (event.key === Qt.Key_Up) { dialog.navigateRow(-1); event.accepted = true }
                            else if (event.key === Qt.Key_Down) { dialog.navigateRow(1); event.accepted = true }
                            else if (event.key === Qt.Key_Space) { dialog.toggleCurrentSelection(); event.accepted = true }
                            else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) { dialog.checkAndNext(); event.accepted = true }
                        }
                        delegate: Item {
                            required property int index
                            // Keep the delegates and viewport when only row values change.
                            // A JS array as the model resets the list on every checkbox click.
                            readonly property var entry: dialog.listItems[index] || ({originalIndex: -1})
                            readonly property bool groupHeader: entry.originalIndex < 0
                            readonly property var importRow: entry.row || ({})
                            readonly property var importCandidate: importRow.candidate || ({})
                            readonly property int sourceRowNumber: dialog.rowNumber(importRow, entry.originalIndex)
                            width: candidateList.width; height: groupHeader ? 27 : 67
                            Text {
                                textFormat: Text.PlainText
                                anchors.fill: parent; anchors.leftMargin: 2; anchors.rightMargin: 3; visible: parent.groupHeader
                                text: qsTr("%1  %2 条").arg(entry.label || "", entry.count || 0)
                                color: Theme.textSecondary; font.pixelSize: Theme.fs(11); verticalAlignment: Text.AlignVCenter; elide: Text.ElideMiddle
                                AppToolTip { visible: groupHover.hovered; text: entry.label || "" }
                                HoverHandler { id: groupHover }
                            }
                            Rectangle {
                                objectName: "importRecordRow" + entry.originalIndex
                                anchors.fill: parent; visible: !parent.groupHeader; radius: Theme.radiusS
                                color: entry.originalIndex === dialog.currentVisibleRow ? Theme.accentMuted : rowHover.hovered ? Theme.fill : Theme.surface
                                border.color: entry.originalIndex === dialog.currentVisibleRow ? Theme.accent : Theme.border
                                HoverHandler { id: rowHover }
                                TapHandler { enabled: !dialog.inputLocked; onTapped: { dialog.selectRow(entry.originalIndex); candidateList.forceActiveFocus(Qt.MouseFocusReason) } }
                                RowLayout {
                                    anchors.fill: parent; anchors.margins: 6; spacing: 5
                                    ImportCheckBox {
                                        objectName: "importRowCheck" + entry.originalIndex
                                        checked: importRow.selected === true
                                        enabled: !dialog.inputLocked && dialog.controller && dialog.controller.previewValid && importRow.can_import === true
                                        focusPolicy: Qt.TabFocus
                                        onClicked: dialog.setChecked(entry.originalIndex, checked)
                                        Accessible.name: qsTr("选择导入第 %1 行").arg(sourceRowNumber)
                                    }
                                    ColumnLayout {
                                        Layout.fillWidth: true; spacing: 3
                                        Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: qsTr("%1. %2").arg(sourceRowNumber, dialog.dutyNameOf(importCandidate) || qsTr("副本待识别")); color: importRow.can_import === false ? Theme.orangeText : Theme.textPrimary; font.pixelSize: Theme.fs(12); elide: Text.ElideRight }
                                        Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: (dialog.jobNameOf(importCandidate) || qsTr("职业未知")) + (importCandidate.reflection_text ? " · " + importCandidate.reflection_text.replace(/\s+/g, " ") : ""); color: Theme.textSecondary; font.pixelSize: Theme.fs(11); elide: Text.ElideRight }
                                        Text {
                                            objectName: "importReviewStatus" + entry.originalIndex
                                            readonly property bool attention: dialog.rowNeedsAttention(importRow)
                                            readonly property string timeText: importCandidate.source_recorded_at || ""
                                            textFormat: Text.PlainText; Layout.fillWidth: true
                                            text: attention && timeText ? dialog.statusLabel(importRow) + " · " + timeText
                                                                        : timeText || dialog.statusLabel(importRow)
                                            color: attention ? Theme.orangeText : Theme.textMuted
                                            font.pixelSize: Theme.fs(10); elide: Text.ElideRight
                                        }
                                    }
                                }
                                AppToolTip { visible: rowHover.hovered; restDelay: 700; text: (dialog.dutyNameOf(importCandidate) || qsTr("副本待识别")) + "\n" + dialog.statusLabel(importRow) }
                            }
                        }
                        Text { textFormat: Text.PlainText; anchors.centerIn: parent; width: parent.width - 12; visible: dialog.visibleRows.length === 0; text: qsTr("没有符合此筛选的记录"); color: Theme.textSecondary; font.pixelSize: Theme.fs(12); wrapMode: Text.WordWrap; horizontalAlignment: Text.AlignHCenter }
                    }
                    Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: qsTr("列表聚焦后：↑↓ 切换 · 空格勾选 · Enter 下一条"); color: Theme.textMuted; font.pixelSize: Theme.fs(10); wrapMode: Text.WordWrap }
                }
                ColumnLayout {
                    Layout.fillWidth: true; Layout.fillHeight: true; spacing: 12
                    RowLayout {
                        Layout.fillWidth: true; spacing: 6
                        visible: dialog.currentVisibleRow >= 0
                        ColumnLayout {
                            Layout.fillWidth: true; spacing: 2
                            // 「第 %1 条」 is one plain sentence that elides; nothing in it rolls.
                            Text { objectName: "importRowNumber"; textFormat: Text.PlainText; Layout.fillWidth: true; text: (dialog.rowData.source_row_number ? qsTr("第 %1 行") : qsTr("第 %1 条")).arg(dialog.rowNumber(dialog.rowData, dialog.currentVisibleRow)); color: Theme.textPrimary; font.pixelSize: Theme.fs(13); font.bold: true; elide: Text.ElideRight }
                            Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: dialog.sourceName(dialog.evidence.source_image) || (dialog.controller ? dialog.controller.sourceLabel : ""); color: Theme.textSecondary; font.pixelSize: Theme.fs(11); elide: Text.ElideMiddle }
                        }
                        AppButton { objectName: "importPrevious"; text: qsTr("上一条"); iconName: "chevron-left"; compact: true; enabled: !dialog.inputLocked && dialog.currentVisiblePosition > 0; onClicked: dialog.navigateRow(-1) }
                        AppButton { objectName: "importNext"; text: qsTr("下一条"); iconName: "chevron-right"; compact: true; enabled: !dialog.inputLocked && dialog.currentVisiblePosition + 1 < dialog.visibleRows.length; onClicked: dialog.navigateRow(1) }
                        AppButton { objectName: "importSelectNext"; text: qsTr("勾选并下一条"); variant: "primary"; compact: true; enabled: !dialog.inputLocked && dialog.controller && dialog.controller.previewValid && dialog.rowData.can_import === true; onClicked: dialog.checkAndNext(); tip: qsTr("列表聚焦时也可按 Enter") }
                    }
                    Text { textFormat: Text.PlainText; Layout.fillWidth: true; visible: dialog.currentVisibleRow >= 0 && dialog.navigationHint.length > 0; text: dialog.navigationHint; color: Theme.orangeText; font.pixelSize: Theme.fs(11); wrapMode: Text.WordWrap }
                    RowLayout {
                        Layout.fillWidth: true; Layout.fillHeight: true; spacing: 12
                        visible: dialog.currentVisibleRow >= 0
                        enabled: dialog.currentVisibleRow >= 0
                        ScrollView {
                            id: sourcePane
                            objectName: "importSourcePane"
                            Layout.preferredWidth: reviewColumns.centerWidth; Layout.minimumWidth: 270; Layout.maximumWidth: reviewColumns.centerWidth; Layout.fillHeight: true; clip: true
                            contentWidth: availableWidth; ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                            ColumnLayout {
                                width: sourcePane.availableWidth; spacing: 10
                                RowLayout {
                                    Layout.fillWidth: true
                                    SectionHeading { text: qsTr("原图"); visible: !!dialog.evidence.source_url }
                                    Item { Layout.fillWidth: true }
                                    AppButton { objectName: "importViewWholeImage"; text: qsTr("查看整张"); compact: true; visible: !!dialog.evidence.source_url; enabled: !dialog.inputLocked; onClicked: { dialog.flushEditors(); imageDialog.zoom = 1; imageDialog.open() } }
                                }
                                Text { textFormat: Text.PlainText; Layout.fillWidth: true; visible: !!dialog.evidence.source_url; text: qsTr("文字识别参考分 %1 · %2").arg(Math.round(Number(dialog.evidence.ocr_confidence || 0) * 100), dialog.iconEvidenceText); color: Theme.textSecondary; font.pixelSize: Theme.fs(11); wrapMode: Text.WordWrap }
                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: Math.max(100, Math.min(220,
                                        dialog.evidence.source_rect && dialog.evidence.source_rect.width > 0
                                        ? sourcePane.availableWidth * dialog.evidence.source_rect.height / dialog.evidence.source_rect.width + 8 : 160))
                                    visible: !!dialog.evidence.source_url
                                    color: Theme.insetBackground; radius: Theme.radiusS; clip: true
                                    // The image and OCR coordinates refer to the same oriented PNG snapshot.
                                    Item {
                                        id: sourceCrop
                                        objectName: "importSourceCrop"
                                        property rect sourceRect: dialog.evidence.source_rect
                                            ? Qt.rect(dialog.evidence.source_rect.x || 0, dialog.evidence.source_rect.y || 0,
                                                      dialog.evidence.source_rect.width || 0, dialog.evidence.source_rect.height || 0)
                                            : Qt.rect(0, 0, 0, 0)
                                        readonly property rect cropRect: {
                                            const w = Math.max(0, sourceImage.sourceSize.width)
                                            const h = Math.max(0, sourceImage.sourceSize.height)
                                            if (sourceRect.width <= 0 || sourceRect.height <= 0)
                                                return Qt.rect(0, 0, w, h)
                                            const x = Math.max(0, Math.min(w, sourceRect.x))
                                            const y = Math.max(0, Math.min(h, sourceRect.y))
                                            const right = Math.max(x, Math.min(w, sourceRect.x + sourceRect.width))
                                            const bottom = Math.max(y, Math.min(h, sourceRect.y + sourceRect.height))
                                            return Qt.rect(x, y, right - x, bottom - y)
                                        }
                                        readonly property real imageScale: cropRect.width > 0 && cropRect.height > 0
                                            ? Math.max(0, Math.min((parent.width - 8) / cropRect.width,
                                                                 (parent.height - 8) / cropRect.height)) : 0
                                        anchors.centerIn: parent
                                        width: cropRect.width * imageScale
                                        height: cropRect.height * imageScale
                                        clip: true
                                        Image {
                                            id: sourceImage
                                            objectName: "importSourceImage"
                                            autoTransform: true
                                            // Leave sourceSize unset: its default is the oriented
                                            // physical pixel size; @2x only shrinks implicit size.
                                            source: dialog.evidence.source_url || ""
                                            x: -sourceCrop.cropRect.x * sourceCrop.imageScale
                                            y: -sourceCrop.cropRect.y * sourceCrop.imageScale
                                            width: Math.max(0, sourceSize.width) * sourceCrop.imageScale
                                            height: Math.max(0, sourceSize.height) * sourceCrop.imageScale
                                            asynchronous: true
                                            cache: false
                                        }
                                    }
                                }
                                Text { textFormat: Text.PlainText; Layout.fillWidth: true; visible: !dialog.evidence.source_url; text: qsTr("表格记录没有原图，请对照原文件核对右侧内容和心得。"); color: Theme.textSecondary; font.pixelSize: Theme.fs(12); wrapMode: Text.WordWrap }
                                SectionHeading { text: qsTr("心得全文") }
                                Text { textFormat: Text.PlainText; Layout.fillWidth: true; visible: !dialog.sourceError; text: qsTr("识别出的文字和原图不一致，直接在这里修改。"); color: Theme.textSecondary; font.pixelSize: Theme.fs(11); wrapMode: Text.WordWrap }
                                ScrollView {
                                    id: reflectionScroll
                                    objectName: "importReflectionScroll"
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 190
                                    clip: true
                                    contentWidth: availableWidth
                                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                                TextArea {
                                    id: reflectionEditor
                                    objectName: "importReflectionText"
                                    readOnly: dialog.sourceError
                                    property int editingRow: -1
                                    property string originalText: ""
                                    // Written in only while not being edited, as CandidateField (L2-1).
                                    property string storedText: dialog.value("reflection_text")
                                    function showStored() { if (!activeFocus) text = storedText }
                                    onStoredTextChanged: showStored()
                                    Component.onCompleted: text = storedText
                                    Connections {
                                        target: dialog
                                        function onCandidateChanged() { reflectionEditor.showStored() }
                                    }
                                    width: reflectionScroll.availableWidth
                                    height: Math.max(190, contentHeight + topPadding + bottomPadding)
                                    color: Theme.textPrimary; placeholderTextColor: Theme.textMuted; palette.placeholderText: Theme.textMuted
                                    font.pixelSize: Theme.fs(13); wrapMode: TextEdit.Wrap; selectByMouse: true; enabled: !dialog.inputLocked
                                    leftPadding: 10; rightPadding: 10; topPadding: 10; bottomPadding: 10
                                    Accessible.name: qsTr("导入记录心得全文")
                                    onActiveFocusChanged: { if (activeFocus) { editingRow = dialog.currentVisibleRow; originalText = text } else { dialog.flushReflection(); editingRow = -1 } }
                                    background: Rectangle { color: Theme.surface; border.color: Theme.neutral300; radius: Theme.radiusS }
                                }
                                }
                            }
                        }
                        Rectangle { Layout.preferredWidth: 1; Layout.fillHeight: true; color: Theme.border }
                        ScrollView {
                            id: fieldsPane
                            objectName: "importFieldsPane"
                            Layout.fillWidth: true; Layout.minimumWidth: 297; Layout.fillHeight: true; clip: true
                            contentWidth: availableWidth; ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                            ColumnLayout {
                                width: fieldsPane.availableWidth; spacing: 10; enabled: !dialog.inputLocked && !dialog.sourceError
                                SectionHeading { text: qsTr("识别结果") }
                                Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: (dialog.rowData.error_texts || dialog.rowData.errors || []).join("\n"); visible: text.length > 0; color: Theme.red; font.pixelSize: Theme.fs(11); wrapMode: Text.WordWrap }
                                AppButton {
                                    Layout.alignment: Qt.AlignLeft
                                    text: dialog.showRecognitionHints ? qsTr("收起识别提示") : qsTr("查看 %1 条识别提示").arg(dialog.recognitionHints.length)
                                    variant: "ghost"
                                    compact: true
                                    visible: !dialog.sourceError && dialog.recognitionHints.length > 0
                                    onClicked: dialog.showRecognitionHints = !dialog.showRecognitionHints
                                }
                                Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: dialog.recognitionHints.join("\n"); visible: (dialog.sourceError || dialog.showRecognitionHints) && text.length > 0; color: Theme.orangeText; font.pixelSize: Theme.fs(11); wrapMode: Text.WordWrap }
                                GridLayout {
                                    Layout.fillWidth: true; columns: 2; columnSpacing: 8; rowSpacing: 9
                                    Text { textFormat: Text.PlainText; objectName: "importDutyCandidateWarning"; Layout.columnSpan: 2; Layout.fillWidth: true; visible: dialog.evidence.duty_candidate_pending === true; text: qsTr("副本待复核：可能是「%1」。\n图片文字识别为「%2」，请对照原图确认。").arg(Theme.dutyLabel(null, dialog.evidence.duty_candidate_name), dialog.evidence.ocr_duty_name || ""); color: Theme.orangeText; font.pixelSize: Theme.fs(12); wrapMode: Text.WordWrap }
                                    FieldLabel { text: qsTr("记录区服") }
                                    StyledComboBox {
                                        objectName: "importRegion"
                                        Layout.fillWidth: true
                                        model: dialog.regionOptions; textRole: "text"
                                        currentIndex: dialog.optionIndex(model, "value", dialog.candidate.region || "UNKNOWN")
                                        Accessible.name: qsTr("记录区服")
                                        onActivated: function(index) { dialog.edit("region", model[index].value) }
                                    }
                                    Text {
                                        textFormat: Text.PlainText; Layout.columnSpan: 2; Layout.fillWidth: true
                                        visible: dialog.controller && dialog.controller.sourceKind === "SCREENSHOT" && dialog.candidate.region === "TC"
                                        text: qsTr("繁中服截图识别尚未验收，请对照原图逐项确认；副本候选仅使用繁中服目录。")
                                        color: Theme.orangeText; font.pixelSize: Theme.fs(11); wrapMode: Text.WordWrap
                                    }
                                    FieldLabel { text: qsTr("副本") }
                                    CandidateField {
                                        id: dutyNameField
                                        objectName: "importDutyName"
                                        Layout.fillWidth: true
                                        // Shown in the interface language; finishDutyName stores a Chinese name.
                                        storedText: dialog.candidateDutyLabel
                                        Accessible.description: qsTr("输入副本名称联想，方向键选择，Tab 填入候选。")
                                        property string suggestionQuery: ""
                                        property int suggestionIndex: 0
                                        readonly property var suggestions: {
                                            const query = suggestionQuery.trim().toLowerCase()
                                            if (!query || !dialog.controller) return []
                                            const choices = dialog.controller.dutyChoices || []
                                            const found = []
                                            // The recorded (Chinese) name or the one shown both find a duty.
                                            for (let i = 0; i < choices.length; ++i) {
                                                if (Theme.nameMatches([choices[i].duty_name, Theme.dutyChoiceLabel(choices[i])], query))
                                                    found.push(choices[i])
                                            }
                                            return found
                                        }
                                        function acceptSuggestion(index) {
                                            if (index < 0 || index >= suggestions.length || preeditText.length > 0) return
                                            // Selecting a catalog candidate writes name and identity together.
                                            // Free-text edits instead clear stale identity in the controller.
                                            dialog.acceptDuty(suggestions[index])
                                            dutySuggestions.close()
                                            suggestionQuery = ""
                                            text = storedText // The chosen duty, as it is now stored.
                                            cursorPosition = length
                                        }
                                        onTextEdited: {
                                            suggestionQuery = text
                                            suggestionIndex = 0
                                            if (suggestions.length > 0 && preeditText.length === 0) dutySuggestions.open()
                                            else dutySuggestions.close()
                                        }
                                        onPreeditTextChanged: if (preeditText.length > 0) dutySuggestions.close()
                                        onActiveFocusChanged: {
                                            if (activeFocus) suggestionQuery = String(dialog.value("duty_name") || text)
                                            else dutySuggestions.close()
                                        }
                                        onEditingFinished: dialog.finishDutyName(text.trim())
                                        Keys.onPressed: function(event) {
                                            if (preeditText.length > 0 || event.modifiers !== Qt.NoModifier) return
                                            if ((event.key === Qt.Key_Down || event.key === Qt.Key_Up) && suggestions.length > 0) {
                                                if (!dutySuggestions.visible) dutySuggestions.open()
                                                else suggestionIndex = (suggestionIndex + (event.key === Qt.Key_Down ? 1 : -1) + suggestions.length) % suggestions.length
                                                event.accepted = true
                                            } else if (event.key === Qt.Key_Escape && dutySuggestions.visible) {
                                                dutySuggestions.close()
                                                event.accepted = true
                                            }
                                        }
                                        Keys.onTabPressed: function(event) {
                                            event.accepted = dutySuggestions.visible && suggestions.length > 0
                                                && preeditText.length === 0 && event.modifiers === Qt.NoModifier
                                            if (event.accepted) acceptSuggestion(suggestionIndex)
                                        }
                                        // The suggestion on the keyboard's row, by its key in suggestionRows.
                                        readonly property string currentKey: suggestionIndex >= 0 && suggestionIndex < suggestions.length
                                                                             ? JSON.stringify(suggestions[suggestionIndex]) : ""
                                        onSuggestionsChanged: if (dutySuggestions.visible) dutySuggestions.sync(false)
                                        onCurrentKeyChanged: {
                                            const at = dutySuggestions.rowAt(currentKey)
                                            if (at >= 0) suggestionsList.positionViewAtIndex(at, ListView.Contain)
                                        }
                                        // Card 32 (Dropdown) for the panel; card 03 (Search) for its rows: a
                                        // duty that starts to match opens its row (top first) and its name
                                        // rises into it, one that stops matching closes its row (bottom
                                        // first), and the panel's height follows.
                                        Popup {
                                            id: dutySuggestions
                                            objectName: "importDutySuggestions"
                                            parent: dutyNameField
                                            x: 0; y: suggestionPlacement.above ? -height - 2 : dutyNameField.height + 2
                                            property PopupPlacement placement: PopupPlacement { id: suggestionPlacement; anchor: dutyNameField; popup: dutySuggestions; gap: 2 }
                                            width: dutyNameField.width
                                            height: Math.min(248, suggestionsList.contentHeight + 8)
                                            padding: 4
                                            focus: false
                                            modal: false
                                            dim: false
                                            closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
                                            // Opens from the field above it and closes at once, so a click on
                                            // what the suggestions covered is not taken by a list still fading out.
                                            transformOrigin: suggestionPlacement.above ? Popup.Bottom : Popup.Top
                                            enter: MotionDropdownEnter { animated: Theme.motion; duration: Theme.motionMedium }
                                            onAboutToShow: {
                                                sync(false)
                                                suggestionPlacement.place(248)
                                            }
                                            onClosed: { lateRows.stop(); suggestionRows.clear() }
                                            readonly property int rowHeight: 30
                                            readonly property int stagger: 50
                                            // As MotionSearchReveal: however many rows move, the last starts at
                                            // most `span` ms after the first (the same rule as every opening list).
                                            readonly property int span: 120
                                            readonly property int openDuration: 220
                                            // Rows that move: the eight a panel shows. A suggestion further down
                                            // joins once they have opened, so it never stands in their place.
                                            readonly property int movingRows: 8
                                            // The steps of the change under way, set by sync() before any row moves.
                                            property real openStep: stagger
                                            property real closeStep: stagger
                                            function stepFor(rows) {
                                                return rows > 1 ? Math.min(stagger, span / (rows - 1)) : 0
                                            }
                                            // The rows on show: the suggestions now (`live`) and those still
                                            // closing; `born` tells a row that opens from one a scroll brings back.
                                            ListModel { id: suggestionRows }
                                            Timer {
                                                id: lateRows
                                                interval: dutySuggestions.span + dutySuggestions.openDuration
                                                onTriggered: dutySuggestions.sync(true)
                                            }
                                            function rowAt(key) {
                                                for (let i = 0; i < suggestionRows.count; ++i)
                                                    if (suggestionRows.get(i).key === key) return i
                                                return -1
                                            }
                                            function sync(all) {
                                                const wanted = dutyNameField.suggestions.map(choice => JSON.stringify(choice))
                                                const rank = {}
                                                wanted.forEach((key, at) => rank[key] = at)
                                                let closing = 0
                                                for (let i = 0; i < suggestionRows.count; ++i)
                                                    if (rank[suggestionRows.get(i).key] === undefined && suggestionsList.itemAtIndex(i)) ++closing
                                                openStep = stepFor(Math.min(movingRows, wanted.length))
                                                closeStep = stepFor(closing)
                                                for (let i = suggestionRows.count - 1; i >= 0; --i) {
                                                    const row = suggestionRows.get(i)
                                                    const live = rank[row.key] !== undefined
                                                    // A row out of view that stops matching has nothing to show: it goes.
                                                    if (!live && (!Theme.motion || !suggestionsList.itemAtIndex(i))) suggestionRows.remove(i)
                                                    else if (row.live !== live) suggestionRows.setProperty(i, "live", live)
                                                }
                                                // Suggestions keep the catalogue's order, so each one missing goes
                                                // in after the suggestion before it.
                                                let at = 0, late = false
                                                const now = Date.now()
                                                for (let i = 0; i < wanted.length; ++i) {
                                                    const found = rowAt(wanted[i])
                                                    if (found >= 0) { at = found + 1; continue }
                                                    if (!all && Theme.motion && i >= movingRows) { late = true; continue }
                                                    suggestionRows.insert(at++, { key: wanted[i], label: Theme.dutyChoiceLabel(dutyNameField.suggestions[i]),
                                                                                  live: true, born: i >= movingRows ? -1 : now })
                                                }
                                                if (late) lateRows.restart()
                                            }
                                            // Closing rows below `index` that are in view: they close first.
                                            function closingBelow(index) {
                                                const last = suggestionsList.indexAt(0, suggestionsList.contentY + suggestionsList.height - 1)
                                                let count = 0
                                                for (let i = index + 1; i < suggestionRows.count && (last < 0 || i <= last); ++i)
                                                    if (!suggestionRows.get(i).live) ++count
                                                return count
                                            }
                                            function prune(key) {
                                                const at = rowAt(key)
                                                if (at >= 0 && !suggestionRows.get(at).live) suggestionRows.remove(at)
                                            }
                                            background: Rectangle { color: Theme.surface; radius: Theme.radiusS; border.color: Theme.border }
                                            contentItem: ListView {
                                                id: suggestionsList
                                                objectName: "importDutySuggestionList"
                                                implicitHeight: contentHeight
                                                clip: true
                                                model: suggestionRows
                                                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                                                delegate: ItemDelegate {
                                                    id: suggestion
                                                    required property string key
                                                    required property string label
                                                    required property bool live
                                                    required property double born
                                                    required property int index
                                                    // 0 = closed, 1 = open; the name rises into the row as it opens.
                                                    property real openness: 0
                                                    property real rise: 1
                                                    width: suggestionsList.width
                                                    height: dutySuggestions.rowHeight * openness
                                                    visible: openness > 0
                                                    clip: true
                                                    topPadding: 0
                                                    bottomPadding: 0
                                                    enabled: live
                                                    text: label
                                                    Accessible.name: text
                                                    focusPolicy: Qt.NoFocus
                                                    highlighted: key === dutyNameField.currentKey
                                                    function settle(created) {
                                                        motion.stop()
                                                        // A row opens only in the change that brought it; one a scroll
                                                        // brings back into view is simply there.
                                                        const fresh = born >= 0 && Date.now() - born < 200
                                                        if (!Theme.motion || (created && live && !fresh)) {
                                                            openness = live ? 1 : 0
                                                            rise = live ? 0 : 1
                                                            if (!live) Qt.callLater(dutySuggestions.prune, key)
                                                            return
                                                        }
                                                        wait.duration = Math.round(live
                                                            ? Math.max(0, Math.min(dutySuggestions.movingRows - 1,
                                                                  dutyNameField.suggestions.findIndex(choice => JSON.stringify(choice) === key)))
                                                              * dutySuggestions.openStep
                                                            : dutySuggestions.closingBelow(index) * dutySuggestions.closeStep)
                                                        motion.restart()
                                                    }
                                                    Component.onCompleted: settle(true)
                                                    onLiveChanged: settle(false)
                                                    SequentialAnimation {
                                                        id: motion
                                                        PauseAnimation { id: wait }
                                                        ParallelAnimation {
                                                            NumberAnimation {
                                                                target: suggestion; property: "openness"; to: suggestion.live ? 1 : 0
                                                                duration: dutySuggestions.openDuration; easing.type: Easing.OutCubic
                                                            }
                                                            NumberAnimation {
                                                                target: suggestion; property: "rise"; to: suggestion.live ? 0 : 1
                                                                duration: suggestion.live ? dutySuggestions.openDuration * 1.2 : dutySuggestions.openDuration
                                                                easing.type: Easing.OutCubic
                                                            }
                                                        }
                                                        onFinished: if (!suggestion.live) Qt.callLater(dutySuggestions.prune, suggestion.key)
                                                    }
                                                    contentItem: Item {
                                                        Text {
                                                            width: parent.width
                                                            height: dutySuggestions.rowHeight
                                                            y: dutySuggestions.rowHeight * 0.6 * suggestion.rise
                                                            text: suggestion.label; textFormat: Text.PlainText; color: Theme.textPrimary; font.pixelSize: Theme.fs(12)
                                                            verticalAlignment: Text.AlignVCenter; elide: Text.ElideMiddle
                                                        }
                                                    }
                                                    background: Rectangle { color: suggestion.highlighted || suggestion.hovered ? Theme.accentMuted : "transparent"; radius: Theme.radiusXs }
                                                    onClicked: dutyNameField.acceptSuggestion(dutyNameField.suggestions.findIndex(choice => JSON.stringify(choice) === suggestion.key))
                                                }
                                            }
                                        }
                                    }
                                    Text { objectName: "importDutyAmbiguityWarning"; textFormat: Text.PlainText; Layout.columnSpan: 2; Layout.fillWidth: true; visible: dialog.ambiguousDutyName; text: qsTr("该名称对应多个副本，请按编号选择；暂时无法确认时可保留未知。"); color: Theme.orangeText; font.pixelSize: Theme.fs(12); wrapMode: Text.WordWrap }
                                    FieldLabel { text: qsTr("副本类别") }
                                    CandidateField { objectName: "importDutyCategory"; Layout.fillWidth: true; storedText: dialog.candidateCategoryLabel; placeholderText: qsTr("根据副本自动填写"); Accessible.description: qsTr("根据匹配的副本资料自动填写类别"); onEditingFinished: dialog.finishCategory(text.trim()) }
                                    Text { textFormat: Text.PlainText; objectName: "importJobCandidateWarning"; Layout.columnSpan: 2; Layout.fillWidth: true; visible: dialog.evidence.job_candidate_pending === true || dialog.unsupportedSourceJob; text: dialog.unsupportedSourceJob ? qsTr("原记录中的职业不适用于指导者任务，请核对并重新选择。") : qsTr("职业待复核：可能是「%1」（%2），请对照原图确认。").arg(Theme.jobLabel(dialog.evidence.job_candidate_id, dialog.evidence.job_candidate_name), dialog.iconEvidenceText); color: Theme.orangeText; font.pixelSize: Theme.fs(12); wrapMode: Text.WordWrap }
                                    FieldLabel { text: qsTr("职业") }
                                    StyledComboBox {
                                        // label: the job as shown; onActivated stores job_id and the Chinese job_name.
                                        objectName: "importJob"; Layout.fillWidth: true; model: Theme.labelledJobs(dialog.controller ? dialog.controller.jobChoices : []); textRole: "label"; currentIndex: Theme.live(dialog.jobChoiceIndex)
                                        displayText: dialog.unsupportedSourceJob ? qsTr("%1（来源职业）").arg(dialog.jobNameOf(dialog.candidate) || qsTr("职业 %1").arg(dialog.value("job_id"))) : (model[currentIndex] ? model[currentIndex].label : "")
                                        onActivated: function(index) { dialog.updateCurrentCandidate({job_id: model[index].job_id, job_name: index ? model[index].job_name : null}) }
                                    }
                                    FieldLabel { text: qsTr("原记录时间") }
                                    CandidateField { objectName: "importSourceRecordedAt"; Layout.fillWidth: true; storedText: dialog.value("source_recorded_at"); placeholderText: "yyyy-MM-dd HH:mm:ss"; onEditingFinished: dialog.edit("source_recorded_at", text.trim() || null) }
                                    Text { textFormat: Text.PlainText; Layout.columnSpan: 2; Layout.fillWidth: true; text: qsTr("此时间按所选地区的时区读取，不代表实际匹配、进本或结束时间。"); color: Theme.textMuted; font.pixelSize: Theme.fs(11); wrapMode: Text.WordWrap }
                                    FieldLabel { text: qsTr("结果") }
                                    StyledComboBox { objectName: "importResult"; Layout.fillWidth: true; model: dialog.resultOptions; textRole: "text"; currentIndex: dialog.optionIndex(model, "value", dialog.candidate.result || "COMPLETED"); onActivated: function(index) { dialog.edit("result", model[index].value) } }
                                    Text { textFormat: Text.PlainText; Layout.columnSpan: 2; Layout.fillWidth: true; text: qsTr("来源未提供结果时按通关预填，可以修改。"); color: Theme.textMuted; font.pixelSize: Theme.fs(11); wrapMode: Text.WordWrap }
                                    FieldLabel { text: qsTr("进入方式") }
                                    StyledComboBox {
                                        id: entryModeChoice
                                        objectName: "importEntryMode"; Layout.fillWidth: true
                                        model: dialog.entryModeOptions; textRole: "text"
                                        currentIndex: dialog.entryModeIndex()
                                        displayText: currentIndex >= 0 ? model[currentIndex].text : dialog.value("joined_in_progress")
                                        onActivated: function(index) { dialog.edit("joined_in_progress", model[index].value) }
                                        Accessible.name: qsTr("进入方式")
                                        AppToolTip { visible: entryModeChoice.hovered; text: qsTr("未提供进入方式时保留未知，不会自动当作正常进入。") }
                                    }
                                    FieldLabel { text: qsTr("打本心情") }
                                    StyledComboBox { objectName: "importMood"; Layout.fillWidth: true; model: dialog.moodOptions; textRole: "text"; currentIndex: dialog.optionIndex(model, "value", dialog.candidate.reflection_mood || "unknown"); onActivated: function(index) { dialog.edit("reflection_mood", model[index].value) } }
                                }
                                ImportCheckBox { objectName: "importShowGameFacts"; text: qsTr("补充已知的实际游戏时间"); checked: dialog.showGameFacts; onToggled: dialog.showGameFacts = checked }
                                GridLayout {
                                    Layout.fillWidth: true; visible: dialog.showGameFacts; columns: 2; columnSpacing: 8; rowSpacing: 8
                                    FieldLabel { text: qsTr("匹配时间") }
                                    CandidateField { Layout.fillWidth: true; storedText: dialog.value("matched_at_utc"); placeholderText: qsTr("例如 2026-10-08 18:00"); onEditingFinished: dialog.edit("matched_at_utc", text.trim() || null) }
                                    FieldLabel { text: qsTr("进本时间") }
                                    CandidateField { Layout.fillWidth: true; storedText: dialog.value("entered_at_utc"); placeholderText: qsTr("例如 2026-10-08 18:00"); onEditingFinished: dialog.edit("entered_at_utc", text.trim() || null) }
                                    FieldLabel { text: qsTr("结束时间") }
                                    CandidateField { Layout.fillWidth: true; storedText: dialog.value("ended_at_utc"); placeholderText: qsTr("例如 2026-10-08 18:00"); onEditingFinished: dialog.edit("ended_at_utc", text.trim() || null) }
                                    Text { textFormat: Text.PlainText; Layout.columnSpan: 2; Layout.fillWidth: true; text: qsTr("未标注时区的时间按所选地区读取；也可填写带 Z 或 +08:00 的时间，例如 2026-10-08T18:00:00+08:00。不知道的时间可以留空。"); color: Theme.textSecondary; font.pixelSize: Theme.fs(11); wrapMode: Text.WordWrap }
                                    FieldLabel { text: qsTr("耗时（毫秒）") }
                                    CandidateField { Layout.fillWidth: true; storedText: dialog.value("duration_ms"); placeholderText: qsTr("未知可留空"); onEditingFinished: dialog.edit("duration_ms", dialog.durationValue(text)) }
                                }
                                Rectangle { Layout.fillWidth: true; Layout.preferredHeight: incompleteHint.implicitHeight + 18; color: Theme.insetBackground; radius: Theme.radiusS
                                    Text { textFormat: Text.PlainText; id: incompleteHint; anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 9; text: qsTr("确认是自己的指导者任务并核对结果后，通关才会计入成就。游戏时间和耗时不知道可以留空，以后再补，不影响已确认的通关计数。"); color: Theme.textSecondary; font.pixelSize: Theme.fs(12); wrapMode: Text.WordWrap }
                                }
                            }
                        }
                    }
                }
            }
        }
        // With several characters the player has to know whose records these become: the
        // Collector files an import under each region's current character.
        Text {
            objectName: "importCharacterHint"
            visible: dialog.hasRows && typeof Runtime.app !== "undefined" && Runtime.app
                     && typeof Runtime.app.characterFeaturesVisible === "function"
                     && Theme.trackBindingDependency(Runtime.app.characterProfiles) !== undefined
                     && Runtime.app.characterFeaturesVisible("")
            textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WordWrap
            text: qsTr("导入的记录会记在各区服的当前角色名下，起始次数也从当前角色扣除。要导入其他角色的记录，请先在总览把它设为当前角色；导入后也可以在历史记录里用「改角色」调整。")
            color: Theme.textSecondary; font.pixelSize: Theme.fs(12)
        }
        // 这些记录是否已包含在基数中: the baseline is the count the game showed before this
        // software was installed, so imported history of that time is already inside it. The
        // Collector deducts the contributing completions in the same commit when told so.
        Rectangle {
            objectName: "importBaselineChoice"
            visible: dialog.hasRows && dialog.controller && dialog.controller.baselineChoiceOffered
            Layout.fillWidth: true; Layout.preferredHeight: baselineChoice.implicitHeight + 18
            color: Theme.insetBackground; radius: Theme.radiusS
            ColumnLayout {
                id: baselineChoice
                anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 9; spacing: 6
                Text {
                    textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WordWrap
                    text: qsTr("勾选记录中有 %1 条通关会计入各自区服的进度。它们已包含在对应区服的起始次数中吗？").arg(dialog.controller ? dialog.controller.contributingSelectedCount : 0)
                    color: Theme.textPrimary; font.pixelSize: Theme.fs(12)
                }
                // One choice of two that may wrap onto two lines: one plate glides between them
                // (ChoiceGlide, card 02).
                Item {
                    Layout.fillWidth: true
                    implicitHeight: baselineChips.implicitHeight
                    ChoiceGlide { id: baselineGlide; objectName: "importBaselineGlide"; scope: baselineChips }
                    Flow {
                        id: baselineChips
                        width: parent.width; spacing: 8
                        PickChip {
                            objectName: "importBaselineDeduct"
                            glide: baselineGlide
                            checked: dialog.controller ? dialog.controller.deductFromBaseline : false
                            enabled: !dialog.inputLocked
                            text: qsTr("已包含：按区服扣除已计入的次数")
                            // A chip takes no focus: what an editor still holds is saved first (L2-1).
                            onPicked: { dialog.flushEditors(); if (dialog.controller) dialog.controller.deductFromBaseline = true }
                        }
                        PickChip {
                            objectName: "importBaselineKeep"
                            glide: baselineGlide
                            checked: dialog.controller ? !dialog.controller.deductFromBaseline : false
                            enabled: !dialog.inputLocked
                            text: qsTr("未包含：照常加在起始次数之上")
                            onPicked: { dialog.flushEditors(); if (dialog.controller) dialog.controller.deductFromBaseline = false }
                        }
                    }
                }
                Repeater {
                    model: dialog.controller ? dialog.controller.baselinePreviews : []
                    delegate: Text {
                        required property var modelData
                        textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WordWrap
                        text: dialog.controller.deductFromBaseline
                            ? qsTr("%1：起始次数 %2，扣除 %3 次后为 %4；本次计入 %5 条通关。")
                                .arg(modelData.label,
                                     modelData.baseline_count,
                                     modelData.deducted_count,
                                     modelData.remaining_baseline,
                                     modelData.contributing_count)
                            : qsTr("%1：保留起始次数 %2，本次另计 %3 条通关。")
                                .arg(modelData.label, modelData.baseline_count, modelData.contributing_count)
                        color: Theme.textSecondary; font.pixelSize: Theme.fs(11)
                    }
                }
            }
        }
        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.border }
        RowLayout {
            Layout.fillWidth: true; spacing: 10
            Item { id: startZone; visible: !dialog.hasRows; Layout.fillWidth: true; Layout.preferredHeight: sourceZone.implicitHeight }
            ColumnLayout {
                visible: dialog.hasRows; Layout.fillWidth: true; spacing: 2
                Text { objectName: "importSelectedCount"; textFormat: Text.PlainText; Layout.fillWidth: true; text: dialog.controller && dialog.controller.selectedCount > 0 ? qsTr("已勾选 %1 条").arg(dialog.controller.selectedCount) : qsTr("还没有勾选记录"); color: Theme.textSecondary; font.pixelSize: Theme.fs(11); elide: Text.ElideRight }
                Text {
                    objectName: "importSelectionHint"
                    readonly property int pendingJobs: dialog.controller ? dialog.controller.pendingJobSelectedCount : 0
                    readonly property bool waitingForBaseline: dialog.controller ? dialog.controller.waitingForBaseline : false
                    textFormat: Text.PlainText; Layout.fillWidth: true
                    text: waitingForBaseline ? qsTr("起始次数尚未读取，读取后才能导入")
                        : pendingJobs > 0 ? qsTr("%1 条已勾选记录的职业待确认，确认后才能导入").arg(pendingJobs)
                        : dialog.controller && dialog.controller.previewValid ? qsTr("核对后勾选需要导入的记录") : qsTr("修改后请重新校验")
                    color: waitingForBaseline || pendingJobs > 0 ? Theme.orangeText : Theme.textMuted; font.pixelSize: Theme.fs(10); elide: Text.ElideRight
                    AppToolTip { visible: selectionHintHover.hovered && parent.truncated; text: parent.text }
                    HoverHandler { id: selectionHintHover }
                }
            }
            AppButton {
                objectName: "importConfirmSelectedJobs"
                visible: dialog.hasRows && dialog.controller.pendingJobSelectedCount > 0
                enabled: !dialog.inputLocked && dialog.controller && dialog.controller.previewValid
                text: qsTr("全部确认职业"); compact: true
                tip: qsTr("保留已勾选记录各自的职业，确认后仍需点击导入。")
                onClicked: {
                    dialog.flushEditors()
                    dialog.controller.confirmSelectedJobs()
                    if (dialog.activeFilter === "pendingJobs" && dialog.pendingJobCount === 0)
                        dialog.chooseFilter("all")
                }
            }
            ImportCheckBox { objectName: "importOwnRecordsConfirmed"; visible: dialog.hasRows; text: qsTr("我确认这些是自己的记录"); checked: dialog.controller ? dialog.controller.ownRecordsConfirmed : false; enabled: !dialog.inputLocked; onToggled: if (dialog.controller) dialog.controller.ownRecordsConfirmed = checked }
            AppButton {
                objectName: "importCancel"; text: dialog.working ? qsTr("取消识别 / 预览") : qsTr("关闭")
                enabled: !dialog.controller || (!dialog.controller.committing && !dialog.controller.pendingCommitConfirmation)
                onClicked: {
                    // Cancelling an append or a re-check keeps the reviewed batch; closing as well
                    // would empty it when the dialog opens again (audit I3-6).
                    const keepBatch = dialog.working && dialog.hasRows
                    if (dialog.controller) dialog.controller.cancel()
                    if (!keepBatch) dialog.close()
                }
            }
            AppButton { objectName: "importRevalidate"; text: qsTr("重新校验"); visible: dialog.hasRows; busy: dialog.startedBy("revalidate"); enabled: !dialog.inputLocked && dialog.controller && dialog.controller.sourceKind.length > 0; onClicked: { dialog.flushEditors(); dialog.startWork("revalidate", function() { dialog.controller.revalidate() }) } }
            AppButton { objectName: "importCommit"; visible: dialog.hasRows; text: dialog.controller && dialog.controller.pendingCommitConfirmation ? qsTr("重试确认保存") : qsTr("导入选中的 %1 条").arg(dialog.controller ? dialog.controller.selectedCount : 0); variant: "primary"; busy: !!dialog.controller && dialog.controller.committing; enabled: dialog.controller && dialog.controller.canCommit && !(reflectionEditor.activeFocus && reflectionEditor.text !== reflectionEditor.originalText); onClicked: { dialog.flushEditors(); dialog.controller.commit() } }
        }
    }

    // Keep one identity for the source controls as they move between stages.
    RowLayout {
        id: sourceActions
        parent: dialog.hasRows ? reviewActions : startActions
        anchors.fill: parent; spacing: 6
        AppButton { id: chooseInput; objectName: "importChooseFiles"; text: dialog.hasRows ? qsTr("添加文件") : qsTr("选择文件 / 多张截图"); iconName: dialog.hasRows ? "plus" : "folder-open"; variant: dialog.hasRows ? "secondary" : "primary"; busy: dialog.startedBy("files"); enabled: !dialog.inputLocked; onClicked: { dialog.flushEditors(); dialog.startWork("files", function() { dialog.controller.chooseFiles() }) } }
        AppButton { objectName: "importPasteClipboard"; text: qsTr("粘贴截图或表格"); iconName: "clipboard-paste"; busy: dialog.startedBy("paste"); enabled: !dialog.inputLocked; onClicked: { dialog.flushEditors(); dialog.startWork("paste", function() { dialog.controller.pasteClipboard() }) } tip: qsTr("Ctrl+V（文本编辑框以外）") }
        AppButton { objectName: "importMappingOpen"; text: qsTr("列映射"); visible: dialog.canMapColumns; enabled: !dialog.inputLocked; onClicked: { dialog.flushEditors(); mappingDialog.open() } }
    }
    ColumnLayout {
        id: sourceZone
        parent: dialog.hasRows ? reviewZone : startZone
        anchors.fill: parent; spacing: 5
        RowLayout {
            Text {
                textFormat: Text.PlainText
                //: Label in front of the time-zone box: "times are read as <Beijing time / …>".
                text: qsTr("时间按")
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(12)
            }
            StyledComboBox {
                id: timeZonePreset
                objectName: "importTimeZonePreset"; Layout.preferredWidth: dialog.hasRows ? 174 : 200; enabled: !dialog.inputLocked
                model: dialog.timeZoneOptions; textRole: "text"; currentIndex: Theme.live(dialog.timeZoneChoiceIndex())
                onActivated: function(index) { const zone = model[index].value; dialog.customTimeZoneSelected = zone === ""; if (zone !== "" && dialog.controller) dialog.controller.timeZone = zone }
                Accessible.name: qsTr("截图或表格上的时间所在地区")
                AppToolTip { visible: timeZonePreset.hovered; text: qsTr("中国大陆来源通常使用北京时间，不会填补游戏进出时间。") }
            }
        }
        // The region of records whose source names none. Chosen before reading; once rows are
        // shown each keeps its own 记录区服, changed per row or with 批量设置.
        RowLayout {
            visible: !dialog.hasRows && dialog.controller && dialog.controller.defaultRegion.length > 0
            Text {
                textFormat: Text.PlainText
                text: qsTr("记录区服")
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(12)
            }
            StyledComboBox {
                id: defaultRegionChoice
                objectName: "importDefaultRegion"; Layout.preferredWidth: 200; enabled: !dialog.inputLocked
                model: dialog.regionOptions.slice(1); textRole: "text"
                currentIndex: Theme.live(dialog.optionIndex(model, "value", dialog.controller ? dialog.controller.defaultRegion : "CN"))
                onActivated: function(index) { dialog.chosenRegion = model[index].value }
                Accessible.name: qsTr("来源没有注明区服的记录归入的区服")
                AppToolTip { visible: defaultRegionChoice.hovered; text: qsTr("来源没有注明区服或注明为未知区服的记录会归入这里选的区服；截图识别的记录固定归入国服。读取后仍可逐条或批量修改。") }
            }
        }
        RowLayout {
            visible: timeZonePreset.currentIndex === dialog.timeZoneOptions.length - 1
            Text { textFormat: Text.PlainText; text: qsTr("自定义时区"); color: Theme.textSecondary; font.pixelSize: Theme.fs(12) }
            CandidateField { objectName: "importTimeZone"; Layout.fillWidth: true; Layout.preferredWidth: 130; enabled: !dialog.inputLocked; storedText: dialog.controller ? dialog.controller.timeZone : "+08:00"; placeholderText: qsTr("例如 +05:30"); onEditingFinished: if (dialog.controller) dialog.controller.timeZone = text.trim(); Accessible.name: qsTr("自定义原记录时区") }
        }
    }
    Shortcut {
        sequences: [StandardKey.Paste]
        enabled: dialog.opened && !dialog.inputLocked && !pasteDialog.visible && !batchDialog.visible
                 && !imageDialog.visible && !mappingDialog.visible && !templatesDialog.visible && !dialog.editorOwnsPaste()
        onActivated: {
            dialog.flushEditors(); dialog.controller.pasteClipboard()
        }
    }
    MotionDialog {
        id: templatesDialog
        objectName: "importTemplatesDialog"
        modal: true
        width: Math.min(640, dialog.width - 24)
        height: Math.min(540, dialog.height - 24)
        x: Math.round((dialog.width - width) / 2)
        y: Math.round((dialog.height - height) / 2)
        padding: 18
        background: DialogFrame {}
        contentItem: ColumnLayout {
            spacing: 12
            Text { textFormat: Text.PlainText; text: qsTr("保存导入模板"); color: Theme.textPrimary; font.pixelSize: Theme.fs(16); font.bold: true }
            Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: qsTr("保存到本地后填写，再回到这里导入。模板为空白，不包含示例记录。"); color: Theme.textSecondary; font.pixelSize: Theme.fs(12); wrapMode: Text.WordWrap }
            RowLayout {
                Layout.fillWidth: true; spacing: 8
                AppButton { objectName: "importSaveExcelTemplate"; text: qsTr("保存 Excel 模板"); iconName: "file-down"; enabled: !dialog.inputLocked; onClicked: dialog.controller.saveTemplate("XLSX") }
                AppButton { objectName: "importSaveJsonTemplate"; text: qsTr("保存 JSON 模板"); iconName: "file-json"; enabled: !dialog.inputLocked; onClicked: dialog.controller.saveTemplate("JSON") }
                Item { Layout.fillWidth: true }
            }
            Text {
                objectName: "importTemplateSaveStatus"
                textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WordWrap
                text: dialog.controller ? (dialog.controller.templateErrorText || dialog.controller.templateStatusText) : ""
                visible: text.length > 0
                color: dialog.controller && dialog.controller.templateErrorText.length > 0 ? Theme.red : Theme.textSecondary
                font.pixelSize: Theme.fs(12); maximumLineCount: 3; elide: Text.ElideMiddle
                AppToolTip { visible: templateStatusHover.hovered; text: parent.text }
                HoverHandler { id: templateStatusHover }
            }
            ScrollView {
                id: templateHelpScroll
                objectName: "importTemplateHelpScroll"
                Layout.fillWidth: true; Layout.fillHeight: true; clip: true
                Text {
                    objectName: "importTemplateHelp"
                    width: templateHelpScroll.availableWidth
                    textFormat: Text.PlainText; wrapMode: Text.WordWrap
                    text: dialog.controller ? dialog.controller.templateInstructions : ""
                    color: Theme.textPrimary; font.pixelSize: Theme.fs(12)
                }
            }
            AppButton { objectName: "importTemplatesClose"; text: qsTr("返回导入"); Layout.alignment: Qt.AlignRight; onClicked: templatesDialog.close() }
        }
    }

    MotionDialog {
        id: mappingDialog
        objectName: "importMappingDialog"
        modal: true
        width: Math.min(640, dialog.width - 24)
        x: Math.round((dialog.width - width) / 2)
        y: Math.round((dialog.height - height) / 2)
        padding: 18
        background: DialogFrame {}
        contentItem: ColumnLayout {
            spacing: 12
            SectionHeading { text: qsTr("对应表格列名") }
            Text {
                textFormat: Text.PlainText
                Layout.fillWidth: true
                text: qsTr("填写原表格中对应的列名。没有识别到记录时，也可以在这里指定列名后重新读取。")
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(12)
                wrapMode: Text.WordWrap
            }
            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 12
                rowSpacing: 10
                FieldLabel { text: qsTr("副本列名") }
                StyledTextField { id: mapDuty; objectName: "importMapDuty"; Layout.fillWidth: true; placeholderText: qsTr("如 %1").arg("副本"); Accessible.name: qsTr("原表副本列名") }
                FieldLabel { text: qsTr("职业列名") }
                StyledTextField { id: mapJob; objectName: "importMapJob"; Layout.fillWidth: true; placeholderText: qsTr("如 %1").arg("职业"); Accessible.name: qsTr("原表职业列名") }
                FieldLabel { text: qsTr("记录日期列名") }
                StyledTextField { id: mapDate; objectName: "importMapDate"; Layout.fillWidth: true; placeholderText: qsTr("原站记录时间"); Accessible.name: qsTr("原表记录日期列名") }
                FieldLabel { text: qsTr("心得列名") }
                StyledTextField { id: mapReflection; objectName: "importMapReflection"; Layout.fillWidth: true; placeholderText: qsTr("如 %1").arg("评论"); Accessible.name: qsTr("原表心得列名") }
                FieldLabel { text: qsTr("进入方式列名") }
                StyledTextField { id: mapEntryMode; objectName: "importMapEntryMode"; Layout.fillWidth: true; placeholderText: qsTr("如 %1").arg("进入方式"); Accessible.name: qsTr("原表进入方式列名") }
            }
            Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: qsTr("进入方式可填“正常”或“中途”，留空为未知。"); color: Theme.textMuted; font.pixelSize: Theme.fs(11); wrapMode: Text.WordWrap }
            Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: qsTr("记录日期只表示原记录的时间，不会用来补填匹配、进本或结束时间。"); color: Theme.textMuted; font.pixelSize: Theme.fs(11); wrapMode: Text.WordWrap }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                AppButton { text: qsTr("取消"); onClicked: mappingDialog.close() }
                AppButton {
                    objectName: "importMappingApply"
                    text: qsTr("应用并重新读取")
                    variant: "primary"
                    enabled: !dialog.inputLocked && dialog.canMapColumns
                    onClicked: { dialog.flushEditors(); mappingDialog.close(); dialog.applyMapping() }
                }
            }
        }
    }
    MotionDialog {
        id: pasteDialog
        objectName: "importManualPasteDialog"
        modal: true; width: Math.min(640, dialog.width - 24); height: Math.min(370, dialog.height - 24)
        x: Math.round((dialog.width - width) / 2); y: Math.round((dialog.height - height) / 2); padding: 18; background: DialogFrame {}
        contentItem: ColumnLayout {
            spacing: 12
            SectionHeading { text: qsTr("粘贴带表头的表格文字") }
            TextArea {
                id: pastedText
                objectName: "importPastedText"
                property string importPlaceholderHint: qsTr("也可以在这里粘贴带表头的表格文字")
                Layout.fillWidth: true; Layout.fillHeight: true; Accessible.description: importPlaceholderHint
                color: Theme.textPrimary; placeholderTextColor: Theme.textMuted; palette.placeholderText: Theme.textMuted
                font.pixelSize: Theme.fs(12); selectByMouse: true; wrapMode: TextEdit.Wrap; enabled: !dialog.inputLocked
                background: Rectangle { color: Theme.surface; radius: Theme.radiusS; border.color: Theme.border }
                Text { textFormat: Text.PlainText; objectName: "importPastePlaceholder"; x: pastedText.leftPadding; y: pastedText.topPadding; width: Math.max(0, pastedText.width - pastedText.leftPadding - pastedText.rightPadding); text: pastedText.importPlaceholderHint; font: pastedText.font; color: Theme.textMuted; visible: pastedText.length === 0 && pastedText.preeditText.length === 0; wrapMode: Text.WordWrap }
            }
            RowLayout { Layout.fillWidth: true; Item { Layout.fillWidth: true } AppButton { text: qsTr("取消"); onClicked: pasteDialog.close() } AppButton { text: qsTr("预览粘贴内容"); variant: "primary"; enabled: !dialog.inputLocked && pastedText.text.trim().length > 0; onClicked: { pasteDialog.close(); dialog.controller.importText(pastedText.text) } } }
        }
    }
    MotionDialog {
        id: batchDialog
        objectName: "importBatchDialog"
        modal: true; width: Math.min(430, dialog.width - 24); padding: 18
        x: Math.round((dialog.width - width) / 2); y: Math.round((dialog.height - height) / 2); background: DialogFrame {}
        contentItem: ColumnLayout {
            spacing: 12
            SectionHeading { text: qsTr("批量设置") }
            Text { textFormat: Text.PlainText; text: qsTr("只应用到已勾选的 %1 条记录").arg(dialog.controller ? dialog.controller.selectedCount : 0); color: Theme.textSecondary; font.pixelSize: Theme.fs(12) }
            GridLayout {
                columns: 2; Layout.fillWidth: true; columnSpacing: 10; rowSpacing: 10
                FieldLabel { text: qsTr("记录区服") }
                StyledComboBox { id: batchRegion; objectName: "importBatchRegion"; Layout.fillWidth: true; model: [{text: qsTr("不修改"), noChange: true}].concat(dialog.regionOptions); textRole: "text" }
                FieldLabel { text: qsTr("职业") }
                StyledComboBox { id: batchJob; objectName: "importBatchJob"; Layout.fillWidth: true; model: [{job_name: qsTr("不修改"), label: qsTr("不修改"), noChange: true}].concat(Theme.labelledJobs(dialog.controller ? dialog.controller.jobChoices : [])); textRole: "label" }
                FieldLabel { text: qsTr("结果") }
                StyledComboBox { id: batchResult; objectName: "importBatchResult"; Layout.fillWidth: true; model: [{text: qsTr("不修改"), noChange: true}].concat(dialog.resultOptions); textRole: "text" }
                FieldLabel { text: qsTr("打本心情") }
                StyledComboBox { id: batchMood; objectName: "importBatchMood"; Layout.fillWidth: true; model: [{text: qsTr("不修改"), noChange: true}].concat(dialog.moodOptions); textRole: "text" }
            }
            Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: qsTr("应用后会重新校验，仍可导入的记录会保留勾选。"); color: Theme.textMuted; font.pixelSize: Theme.fs(11); wrapMode: Text.WordWrap }
            RowLayout {
                Layout.fillWidth: true; Item { Layout.fillWidth: true }
                AppButton { text: qsTr("取消"); onClicked: batchDialog.close() }
                AppButton {
                    objectName: "importBatchApply"; text: qsTr("应用到已勾选记录"); variant: "primary"
                    enabled: !dialog.inputLocked && dialog.controller && dialog.controller.previewValid && dialog.controller.selectedCount > 0 && (batchRegion.currentIndex > 0 || batchJob.currentIndex > 0 || batchResult.currentIndex > 0 || batchMood.currentIndex > 0)
                    onClicked: {
                        let changes = {}
                        if (batchRegion.currentIndex > 0) changes.region = batchRegion.model[batchRegion.currentIndex].value
                        if (batchJob.currentIndex > 0) { const job = batchJob.model[batchJob.currentIndex]; changes.job_id = job.job_id; changes.job_name = job.job_id === null ? null : job.job_name }
                        if (batchResult.currentIndex > 0) changes.result = batchResult.model[batchResult.currentIndex].value
                        if (batchMood.currentIndex > 0) changes.reflection_mood = batchMood.model[batchMood.currentIndex].value
                        batchDialog.close(); dialog.controller.batchUpdateSelected(changes)
                    }
                }
            }
        }
    }
    MotionDialog {
        id: imageDialog
        objectName: "importWholeImageDialog"
        property real zoom: 1
        modal: true; width: Math.min(1000, dialog.parent ? dialog.parent.width - 40 : 1000); height: Math.min(820, dialog.parent ? dialog.parent.height - 40 : 820)
        x: Math.round((dialog.width - width) / 2); y: Math.round((dialog.height - height) / 2); padding: 14; background: DialogFrame {}
        contentItem: ColumnLayout {
            spacing: 10
            RowLayout {
                Layout.fillWidth: true
                SectionHeading { Layout.fillWidth: true; text: qsTr("完整截图 · %1").arg(dialog.sourceName(dialog.evidence.source_image)); elide: Text.ElideMiddle }
                AppButton { objectName: "importImageZoomOut"; text: qsTr("缩小"); compact: true; enabled: imageDialog.zoom > 0.25; onClicked: imageDialog.zoom = Math.max(0.25, imageDialog.zoom - 0.25) }
                Text { textFormat: Text.PlainText; text: Math.round(imageDialog.zoom * 100) + "%"; color: Theme.textSecondary; font.pixelSize: Theme.fs(12) }
                AppButton { objectName: "importImageZoomIn"; text: qsTr("放大"); compact: true; enabled: imageDialog.zoom < 3; onClicked: imageDialog.zoom = Math.min(3, imageDialog.zoom + 0.25) }
                AppButton { text: qsTr("100%"); compact: true; onClicked: imageDialog.zoom = 1 }
                AppButton {
                    objectName: "importWholeImageCloseButton"
                    Layout.preferredWidth: 28
                    Layout.preferredHeight: 28
                    text: ""
                    iconName: "x"
                    compact: true
                    variant: "ghost"
                    Accessible.name: qsTr("关闭")
                    onClicked: imageDialog.close()
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                }
            }
            Flickable {
                id: fullImageViewport
                objectName: "importWholeImageViewport"
                Layout.fillWidth: true; Layout.fillHeight: true; clip: true
                contentWidth: Math.max(width, fullImage.width); contentHeight: Math.max(height, fullImage.height)
                ScrollBar.vertical: ScrollBar {} ScrollBar.horizontal: ScrollBar {}
                Image { id: fullImage; objectName: "importWholeImage"; autoTransform: true; source: imageDialog.visible ? (dialog.evidence.source_url || "") : ""; width: implicitWidth * imageDialog.zoom; height: implicitHeight * imageDialog.zoom; x: Math.max(0, (fullImageViewport.width - width) / 2); asynchronous: true; cache: false }
            }
            Text { textFormat: Text.PlainText; Layout.fillWidth: true; text: qsTr("拖动或滚动查看截图，关闭后继续核对当前记录。"); color: Theme.textSecondary; font.pixelSize: Theme.fs(11) }
        }
    }
}
