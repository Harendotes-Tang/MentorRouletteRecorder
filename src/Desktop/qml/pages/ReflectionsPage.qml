pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls 6.8
import QtQuick.Layouts
import MentorRecorder 1.0

ColumnLayout {
    id: page
    objectName: "reflectionsPage"
    property var controller: typeof Runtime.reflections !== "undefined" ? Runtime.reflections : null
    property real reservedBottom: 0
    readonly property var runs: controller ? controller.runs : null
    signal reflectRequested(var run)
    signal shareRequested(var run)
    signal shareBatchRequested(var runs)
    signal openRunRequested(var run)
    spacing: 16

    // True while applyFilter hands its own filter over: the change comes straight
    // back through filterChanged, trimmed, and mirroring it would delete the space
    // the player just typed (review K1-4; HistoryPage does the same).
    property bool applying: false
    // True while syncFilters mirrors the applied filter into the date fields:
    // their change handlers must not schedule another request for it.
    property bool syncing: false

    /// The UTC instant that starts (or, with \a endOfDay, ends) the local day
    /// \a dateText names, as the history page computes it; null when blank or
    /// not a real date.
    function toUtcRange(dateText, endOfDay) {
        if (!dateText || dateText.length === 0) return null
        const date = dateRange.parse(dateText)
        if (date === null) return null
        // The day of the 显示时区, not of the system (Fmt.dayBoundaryUtc).
        return Runtime.fmt.dayBoundaryUtc(dateText.trim(), endOfDay) || null
    }
    function scheduleDateFilter() {
        if (page.syncing) return
        if (page.runs) {
            page.runs.ensureCalendarDay(dateRange.startText.trim())
            page.runs.ensureCalendarDay(dateRange.endText.trim())
        }
        debounce.restart()
    }

    function applyFilter() {
        if (!controller) return
        // A half-picked mouse range, a date that is not whole and an inverted range
        // (开始 after 结束, which the Collector refuses) are neither queried nor
        // left out of the query: the field reads red and the list keeps its last
        // answer until the range is whole, as on the history page (review
        // 2026-12-14, #11). Leaving the dates out would show every reflection, or
        // ask to clear the selection, for a range still being picked.
        if (dateRange.selectionPending || !dateRange.valid) return
        // Keep note words as typed and add the recorded names the text names.
        const text = search.text.trim()
        const filter = { text: text }
        // 日期范围: both bounds go out as UTC instants plus the typed local days
        // (imported records may only have a day).
        const fromDay = dateRange.startText.trim(), toDay = dateRange.endText.trim()
        const from = page.toUtcRange(fromDay, false), to = page.toUtcRange(toDay, true)
        if (from) { filter.from_utc = from; filter.history_from_day = fromDay }
        if (to) { filter.to_utc = to; filter.history_to_day = toDay }
        // The names come from the language the text was typed in: while it is
        // unchanged, the applied filter's names stand, so a language switch alone
        // never turns the same search into another filter (review K3-4).
        const applied = controller.filter || ({})
        const names = applied.text === text ? (applied.name_exact || [])
                      : typeof Runtime.names !== "undefined" && Runtime.names
                      ? Runtime.names.recordedSearchNames(text) : []
        if (names.length > 0)
            filter.name_exact = Array.from(names)
        // A note that is only a mood's word is shown as the mood's label in the
        // interface language ("Rough" for 糟心); the label on screen asks the
        // notes' body for the stored word, as name_exact does for names, and from
        // the same language as the text (re-review RV6-3).
        const body = applied.text === text && applied.reflection_text ? applied.reflection_text
                     : page.storedMoodWord(text)
        if (body.length > 0)
            filter.reflection_text = body
        if (job.currentIndex > 0)
            filter.job_id = [job.model[job.currentIndex].job_id]
        if (category.currentIndex > 0)
            filter.duty_category = [category.model[category.currentIndex].value]
        page.applying = true
        controller.setFilter(filter)
        page.applying = false
    }
    /// The stored word (顺利 / 一般 / 糟心) whose mood label in the interface
    /// language is \a text, ignoring case; empty for any other text.
    function storedMoodWord(text) {
        const moods = ["good", "ok", "bad"]
        const words = ["顺利", "一般", "糟心"]
        const folded = String(text).toLowerCase()
        for (let i = 0; i < moods.length; ++i) {
            if (folded.length > 0 && Theme.moodLabel(moods[i]).toLowerCase() === folded)
                return words[i]
        }
        return ""
    }
    function dateLabel(run) {
        const played = Runtime.fmt.playedAtUtc(run)
        if (played)
            return Runtime.fmt.localDateTime(played)
        const source = run.import_metadata || ({})
        if (source.source_recorded_at_utc)
            return qsTr("原站记录时间：%1").arg(Runtime.fmt.localDateTime(source.source_recorded_at_utc))
        if (source.source_recorded_at)
            return qsTr("原站记录时间：%1").arg(source.source_recorded_at)
        return qsTr("游玩时间未知")
    }
    function syncFilters() {
        if (!controller || page.applying) return
        search.text = controller.filter.text || ""
        page.syncing = true
        dateRange.selectionPending = false
        dateRange.startText = controller.filter.history_from_day || ""
        dateRange.endText = controller.filter.history_to_day || ""
        page.syncing = false
        const jobs = controller.filter.job_id || []
        job.currentIndex = 0
        for (let i = 1; i < job.model.length; ++i)
            if (jobs.indexOf(job.model[i].job_id) >= 0) job.currentIndex = i
        const categories = controller.filter.duty_category || []
        category.currentIndex = 0
        for (let j = 1; j < category.model.length; ++j)
            if (categories.indexOf(category.model[j].value) >= 0) category.currentIndex = j
    }
    Connections {
        target: page.controller
        function onFilterChanged() { page.syncFilters() }
        function onFilterChangeNeedsConfirmation() { debounce.stop(); filterConfirmation.open() }
    }
    // 显示时区 changed: ReflectionLibraryController keeps the picked days and
    // recomputes their UTC bounds itself, without the selection confirmation
    // (audit 2026-11-26, K1-1).

    PageHeader {
        title: qsTr("全部心得")
        subtitle: !page.runs ? qsTr("暂时无法读取心得")
                  : page.runs.loadError.length > 0 ? qsTr("读取失败")
                  : page.runs.loading ? qsTr("正在读取…")
                  : qsTr("%1 条心得 · 第 %2 / %3 页").arg(page.runs.total, page.runs.page, page.runs.pageCount)
        // Newest or oldest first. The list is always sorted by its date, so a
        // click only turns the direction; the share dialog starts from it too.
        AppButton {
            id: sortOrder
            objectName: "reflectionSortOrder"
            text: !!page.runs && page.runs.sortAscending ? qsTr("最早在前") : qsTr("最新在前")
            iconName: "clock"
            enabled: !!page.runs && !page.runs.loading
            Accessible.name: qsTr("切换心得排列顺序")
            onClicked: if (page.runs) page.runs.sortBy("history_date")
        }
        AppButton {
            text: qsTr("刷新")
            iconName: "refresh-cw"
            // Only a reload this button asked for turns its arrow; paging and sorting load too.
            iconSpinning: page.reloading && !!page.runs && page.runs.loading
            enabled: !!page.runs && !page.runs.loading
            onClicked: {
                page.controller.reload()
                page.reloading = !!page.runs && page.runs.loading
            }
        }
    }
    // True from a press of 刷新 until the reload it started has finished.
    property bool reloading: false
    Connections {
        target: page.runs
        function onLoadingChanged() { if (!page.runs.loading) page.reloading = false }
    }

    Flow {
        id: toolbar
        objectName: "reflectionToolbar"
        readonly property real fixedWidth: dateRange.width + job.width + category.width + clearFilter.implicitWidth
            + selectPage.implicitWidth + clearSelection.implicitWidth + shareSelected.implicitWidth + spacing * 7
        readonly property real flexibleWidth: width - fixedWidth
        Layout.fillWidth: true
        spacing: 8
        SelectionCheckBox {
            id: selectPage
            objectName: "selectCurrentReflectionPage"
            height: search.height
            Accessible.name: qsTr("全选当前页心得")
            checked: !!page.controller && page.controller.currentPageSelected
            enabled: !!page.runs && !page.runs.loading && page.runs.loadError.length === 0 && page.runs.total > 0
            onToggled: page.controller.setPageSelected(checked)
            AppToolTip { visible: selectPage.hovered; text: qsTr("全选当前页心得") }
        }
        StyledTextField {
            id: search
            objectName: "reflectionSearchField"
            // Beside the date range the 1280 px default window leaves this about
            // 190 px on one row; the placeholder is short enough to read whole there.
            width: Math.min(toolbar.width, Math.max(150, Math.min(300, toolbar.flexibleWidth)))
            searchField: true
            placeholderText: qsTr("搜索心得、副本、职业、备注")
            onTextEdited: debounce.restart()
            onAccepted: { debounce.stop(); page.applyFilter() }
        }
        // The history page's range picker over this list's own calendar: the
        // month grid offers only days that have a reflection under the other
        // filters (RunListModel::setCalendarFilter drops the dates themselves).
        DateField {
            id: dateRange
            objectName: "reflectionDateRange"
            // Narrower than the history page's 238: with it the toolbar still
            // fits one row at the 1100 px minimum window (ReflectionLibraryTests).
            width: 200
            rangeMode: true
            restrictToRecords: true
            availableDays: page.runs ? page.runs.calendarAvailableDays : []
            knownMonths: page.runs ? page.runs.calendarKnownMonths : []
            availabilityLoading: !!page.runs && page.runs.calendarLoading
            availabilityError: page.runs
                ? Theme.live(page.runs.calendarError || page.runs.calendarDayError(startText.trim())
                             || page.runs.calendarDayError(endText.trim()))
                : ""
            onCalendarRequested: function(month) {
                if (!page.runs) return
                for (const date of [startText.trim(), endText.trim()]) {
                    if (page.runs.calendarDayError(date).length > 0)
                        page.runs.requestCalendarDays(date.slice(0, 7))
                }
                page.runs.requestCalendarDays(month)
            }
            onEndpointRequested: function(date) { if (page.runs) page.runs.ensureCalendarDay(date) }
            Accessible.name: qsTr("心得日期范围")
            onStartTextChanged: page.scheduleDateFilter()
            onEndTextChanged: page.scheduleDateFilter()
            onSelectionPendingChanged: page.scheduleDateFilter()
        }
        StyledComboBox {
            id: job
            width: 120
            // The label is the job in the interface language; the filter sends job_id.
            model: [{ job_id: null, job_name: qsTr("全部职业"), label: qsTr("全部职业") }]
                   .concat(Theme.labelledJobs(typeof Runtime.app !== "undefined" ? Runtime.app.battleJobOptions : []))
            textRole: "label"
            onActivated: page.applyFilter()
        }
        StyledComboBox {
            id: category
            objectName: "reflectionCategoryFilter"
            width: 110
            // value: the Chinese category RunFilter.duty_category carries; label: as shown.
            model: [{ value: null, label: qsTr("全部类型") }]
                   .concat(Theme.labelledCategories(typeof Runtime.app !== "undefined" ? Runtime.app.categoryOptions : []))
            textRole: "label"
            onActivated: page.applyFilter()
        }
        AppButton {
            id: clearFilter
            text: qsTr("清除筛选")
            iconName: "filter-x"
            onClicked: {
                debounce.stop()
                search.text = ""
                page.syncing = true
                dateRange.selectionPending = false
                dateRange.startText = ""
                dateRange.endText = ""
                page.syncing = false
                job.currentIndex = 0
                category.currentIndex = 0
                page.applyFilter()
            }
        }
        AppButton {
            id: clearSelection
            objectName: "clearReflectionSelection"
            text: qsTr("清空选择")
            enabled: !!page.controller && page.controller.selectedCount > 0
            onClicked: page.controller.clearSelection()
        }
        AppButton {
            id: shareSelected
            objectName: "shareSelectedReflections"
            text: qsTr("生成分享图片")
            iconName: "image"
            variant: "primary"
            enabled: !!page.controller && page.controller.canShareSelection
            onClicked: if (page.controller.canShareSelection)
                           page.shareBatchRequested(page.controller.selectedRuns)
        }
    }
    Timer { id: debounce; interval: 300; onTriggered: page.applyFilter() }

    QtObject {
        readonly property Dialog filterPrompt: MotionDialog {
            id: filterConfirmation
            objectName: "reflectionFilterConfirmation"
            property bool confirmed: false
            modal: true
            anchors.centerIn: Overlay.overlay
            width: Math.min(440, Overlay.overlay ? Overlay.overlay.width - 48 : 440)
            padding: 20
            closePolicy: Popup.CloseOnEscape
            background: DialogFrame {}
            Overlay.modal: Rectangle { color: Theme.modalScrim(filterConfirmation.palette.shadow) }
            onOpened: { confirmed = false; keepFilter.forceActiveFocus() }
            onClosed: if (!confirmed && page.controller) page.controller.cancelFilterChange()
            contentItem: ColumnLayout {
                spacing: 16
                HeadingLabel { text: qsTr("更改筛选将清空选择"); font.pixelSize: Theme.dialogTitleSize(18) }
                Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: qsTr("当前已选 %1 条心得。清空选择后再应用新筛选？").arg(page.controller ? page.controller.selectedCount : 0)
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(13)
                    wrapMode: Text.Wrap
                }
                RowLayout {
                    Layout.fillWidth: true
                    AppButton { id: keepFilter; objectName: "keepReflectionFilter"; text: qsTr("保留当前筛选"); onClicked: filterConfirmation.close() }
                    Item { Layout.fillWidth: true }
                    AppButton {
                        objectName: "confirmReflectionFilter"
                        text: qsTr("清空并筛选")
                        variant: "primary"
                        onClicked: {
                            filterConfirmation.confirmed = true
                            page.controller.confirmFilterChange()
                            filterConfirmation.close()
                        }
                    }
                }
            }
        }
    }

    Item {
        Layout.fillWidth: true
        Layout.fillHeight: true
        implicitHeight: 180
        ListView {
            id: list
            objectName: "reflectionLibraryList"
            anchors.fill: parent
            clip: true
            spacing: 12
            model: page.runs
            visible: !!page.runs && !page.runs.loading && page.runs.loadError.length === 0
            ScrollBar.vertical: ScrollBar {}
            delegate: InsetBox {
                id: entry
                required property var run
                readonly property var reflection: run.reflection || ({})
                width: list.width - Theme.scrollGutter
                implicitHeight: contents.implicitHeight + 32
                ColumnLayout {
                    id: contents
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 16
                    spacing: 10
                    RowLayout {
                        Layout.fillWidth: true
                        SelectionCheckBox {
                            objectName: "reflectionSelectionCheckBox"
                            Accessible.name: qsTr("选择心得：%1").arg(Theme.dutyName(entry.run) || qsTr("未知副本"))
                            checked: !!page.controller && page.controller.selectedIds.indexOf(entry.run.run_id) >= 0
                            onToggled: page.controller.toggleSelected(entry.run)
                        }
                        JobIcon { jobId: entry.run.job_id; size: 28 }
                        Text {
                            Layout.fillWidth: true
                            text: Theme.dutyName(entry.run) || qsTr("未知副本")
                            textFormat: Text.PlainText
                            color: Theme.textPrimary
                            font.pixelSize: Theme.fs(15)
                            font.bold: true
                            wrapMode: Text.Wrap
                        }
                        Tag {
                            text: Theme.moodLabel(entry.reflection.mood)
                            variant: Theme.moodVariant(entry.reflection.mood)
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        text: (Theme.jobName(entry.run) || qsTr("未知职业")) + " · " + page.dateLabel(entry.run)
                        textFormat: Text.PlainText
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fs(12)
                        wrapMode: Text.Wrap
                    }
                    Text {
                        objectName: "reflectionImportIncomplete"
                        Layout.fillWidth: true
                        // The history page's 待补充 rule, older Collectors' records included.
                        visible: Theme.importIncomplete(entry.run)
                        text: qsTr("导入记录 · 待补充")
                        color: Theme.orangeText
                        font.pixelSize: Theme.fs(12)
                        wrapMode: Text.Wrap
                    }
                    Text {
                        objectName: "reflectionLibraryFullText"
                        Layout.fillWidth: true
                        text: Theme.reflectionDisplayText(entry.reflection.text)
                        textFormat: Text.PlainText
                        color: Theme.textPrimary
                        font.family: Qt.fontFamilies().indexOf("Noto Sans SC") >= 0
                                     ? "Noto Sans SC"
                                     : (typeof Runtime.lang !== "undefined" && Runtime.lang
                                        ? Runtime.lang.displayFamily(Runtime.lang.code) : Theme.bodyFamily)
                        font.pixelSize: Theme.fs(14)
                        wrapMode: Text.Wrap
                        lineHeight: 1.5
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8
                        AppButton { text: qsTr("编辑心得"); onClicked: page.reflectRequested(entry.run) }
                        AppButton { text: qsTr("生成分享图片"); iconName: "image"; onClicked: page.shareRequested(entry.run) }
                        AppButton { text: qsTr("记录详情"); onClicked: page.openRunRequested(entry.run) }
                    }
                }
            }
        }
        ColumnLayout {
            anchors.centerIn: parent
            width: Math.min(parent.width - 24, 440)
            visible: !page.runs || page.runs.loading || page.runs.loadError.length > 0 || page.runs.total === 0
            spacing: 12
            // The first read of the library fills this area for a moment.
            CompassLoader {
                objectName: "reflectionLibraryLoader"
                Layout.alignment: Qt.AlignHCenter
                visible: !!page.runs && page.runs.loading
            }
            Text {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                text: !page.runs ? qsTr("暂时无法读取心得")
                      : page.runs.loading ? qsTr("正在读取心得…")
                      : page.runs.loadError.length > 0 ? qsTr("无法读取心得：%1").arg(page.runs.loadError)
                      : Object.keys(page.controller.filter).length > 1 ? qsTr("没有符合筛选条件的心得，请调整或清除筛选。")
                      : qsTr("还没有心得，可以从历史记录中补录。")
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: page.runs && page.runs.loadError.length > 0 ? Theme.red : Theme.textSecondary
                font.pixelSize: Theme.fs(14)
            }
            AppButton {
                Layout.alignment: Qt.AlignHCenter
                visible: !!page.runs && page.runs.loadError.length > 0
                text: qsTr("重试")
                onClicked: page.controller.reload()
            }
        }
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 8
        // 每页条数 on the left, the pager at the right edge: where 历史记录 has its own.
        StyledComboBox {
            objectName: "reflectionPageSize"
            Layout.preferredWidth: 110
            model: [qsTr("每页 10 条"), qsTr("每页 20 条"), qsTr("每页 50 条")]
            onActivated: if (page.runs) page.runs.pageSize = [10, 20, 50][currentIndex]
        }
        Item { Layout.fillWidth: true }
        AppButton { objectName: "reflectionPreviousPage"; text: qsTr("上一页"); iconName: "chevron-left"; enabled: !!page.runs && !page.runs.loading && page.runs.page > 1; onClicked: page.runs.previousPage() }
        PageNumberInput { objectName: "reflectionPageJump"; paginationModel: page.runs }
        AppButton { objectName: "reflectionNextPage"; text: qsTr("下一页"); iconName: "chevron-right"; iconAfterText: true; enabled: !!page.runs && !page.runs.loading && page.runs.page < page.runs.pageCount; onClicked: page.runs.nextPage() }
    }
    Item { Layout.fillWidth: true; Layout.preferredHeight: Math.max(0, page.reservedBottom) }
}
