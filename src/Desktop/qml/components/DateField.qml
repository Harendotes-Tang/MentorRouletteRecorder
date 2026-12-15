pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0
import "Lucide.js" as Lucide

// Single-date callers retain text/valid. Range callers share this calendar and
// expose the two editable dates; an unfinished mouse range is never committed.
StyledTextField {
    id: field
    property bool rangeMode: false
    // Restriction is opt-in for history; the new-record wizard stays unrestricted.
    property bool restrictToRecords: false
    property var availableDays: []
    property var knownMonths: []
    property bool availabilityLoading: false
    property string availabilityError: ""
    readonly property string shownMonth: String(grid.year).padStart(4, "0") + "-" + String(grid.month + 1).padStart(2, "0")
    signal calendarRequested(string month)
    signal endpointRequested(string date)
    // Record days only decide what the calendar lets you pick. A whole date
    // already in a field stays valid and is queried even when a narrower
    // filter leaves that day without records (review K1-1).
    onShownMonthChanged: { if (pickerPopup.visible && restrictToRecords) calendarRequested(shownMonth) }
    property bool selectionPending: false
    property bool monthView: false
    property string savedStart: ""
    property string savedEnd: ""
    property alias startField: fromInput
    property alias endField: toInput
    property alias startText: fromInput.text
    property alias endText: toInput.text
    // 开始 later than 结束, typed so (the calendar orders its two picks): the Collector
    // refuses such a query, so the range is not valid and reads red, as the history page's
    // pair of dates does (HistoryDateFilter.inverted).
    readonly property bool rangeInverted: rangeMode && fromInput.valid && toInput.valid
                                          && fromInput.text.trim().length > 0 && toInput.text.trim().length > 0
                                          && fromInput.text.trim() > toInput.text.trim()
    readonly property bool valid: rangeMode ? fromInput.valid && toInput.valid && !rangeInverted
                                           : text.length === 0 || parse(text) !== null
    readonly property alias calendarOpen: pickerPopup.visible
    readonly property real pixelRatio: Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
    readonly property var years: Array.from({length: 9900}, (_, i) => String(i + 100))

    placeholderText: rangeMode ? qsTr("日期范围") : qsTr("年/月/日")
    readOnly: rangeMode
    leftPadding: 8
    rightPadding: 28
    color: valid ? Theme.textPrimary : Theme.red
    Binding {
        target: field
        property: "text"
        when: field.rangeMode
        value: fromInput.text.length || toInput.text.length
               ? (fromInput.text || qsTr("开始")) + " — " + (toInput.text || qsTr("结束")) : ""
    }

    function parse(value) {
        const match = /^(\d{4})-(\d{2})-(\d{2})$/.exec(value.trim())
        if (!match) return null
        const year = Number(match[1]), month = Number(match[2]), day = Number(match[3])
        const date = new Date(year, month - 1, day)
        if (date.getFullYear() !== year || date.getMonth() !== month - 1 || date.getDate() !== day)
            return null
        return date
    }
    function cancelSelection() {
        if (!selectionPending) return
        fromInput.text = savedStart
        toInput.text = savedEnd
        selectionPending = false
    }
    function select(date) {
        const chosen = Qt.formatDate(date, "yyyy-MM-dd")
        if (rangeMode && restrictToRecords && availableDays.indexOf(chosen) < 0) return
        if (!rangeMode) {
            text = chosen
            pickerPopup.close()
        } else if (!selectionPending) {
            savedStart = fromInput.text
            savedEnd = toInput.text
            selectionPending = true
            fromInput.text = chosen
            toInput.text = ""
        } else {
            const start = fromInput.text
            fromInput.text = start < chosen ? start : chosen
            toInput.text = start < chosen ? chosen : start
            selectionPending = false
            pickerPopup.close()
        }
    }
    function openCalendar() {
        // An empty field opens on today's month in the 显示时区 (Fmt; the system's without it).
        const today = typeof Runtime.fmt !== "undefined" && Runtime.fmt ? parse(Runtime.fmt.todayLocal()) : null
        const shown = parse(rangeMode ? fromInput.text : text) || today || new Date()
        grid.year = shown.getFullYear()
        grid.month = shown.getMonth()
        monthView = false
        pickerPopup.open()
    }
    // A containing popup can close this nested calendar before restoring its own focus.
    function closeCalendar() { pickerPopup.close() }
    function shiftMonth(delta) {
        const shown = new Date(grid.year, grid.month + delta, 1)
        if (shown.getFullYear() < 100 || shown.getFullYear() > 9999) return
        grid.year = shown.getFullYear()
        grid.month = shown.getMonth()
    }
    function navigate(delta) {
        if (monthView) grid.year = Math.max(100, Math.min(9999, grid.year + delta))
        else shiftMonth(delta)
    }
    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_Down && (event.modifiers & Qt.AltModifier)
                || rangeMode && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space)) {
            openCalendar()
            event.accepted = true
        }
    }
    TapHandler {
        enabled: field.rangeMode
        onTapped: field.calendarOpen ? pickerPopup.close() : field.openCalendar()
    }
    Image {
        objectName: "calendarIcon"
        anchors.right: parent.right
        anchors.rightMargin: 8
        anchors.verticalCenter: parent.verticalCenter
        width: 14; height: 14
        sourceSize: Qt.size(Math.round(14 * field.pixelRatio), Math.round(14 * field.pixelRatio))
        source: Lucide.source("calendar", calendarHover.hovered || field.calendarOpen ? Theme.textPrimary : Theme.textSecondary)
        fillMode: Image.PreserveAspectFit
        smooth: true
        HoverHandler { id: calendarHover; cursorShape: Qt.PointingHandCursor }
        TapHandler {
            enabled: !field.rangeMode
            onTapped: field.calendarOpen ? pickerPopup.close() : field.openCalendar()
        }
    }
    Popup {
        id: pickerPopup
        objectName: "calendarPopup"
        y: pickerPlacement.above ? -height - pickerPlacement.gap : field.height + pickerPlacement.gap
        property PopupPlacement placement: PopupPlacement { id: pickerPlacement; anchor: field; popup: pickerPopup }
        onAboutToShow: pickerPlacement.place(implicitHeight)
        padding: 12
        focus: true
        modal: false
        dim: false
        // UI Moments 08, card 32: grows out of the field's edge (below it, left edges
        // aligned) while fading in. It closes at once, as StyledComboBox's list does: a
        // Popup still fading out takes every press inside its outline, so a click on what
        // the calendar covered would be lost. `enabled` stays unbound: MotionDropdownEnter
        // sets it. The calendar is not a list: no row reveal.
        transformOrigin: pickerPlacement.above ? Popup.BottomLeft : Popup.TopLeft
        enter: MotionDropdownEnter { animated: Theme.motion; duration: Theme.motionMedium }
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
        // As it starts to show, not once the entrance has played (onOpened): keys
        // pressed straight after opening must already reach the calendar.
        onVisibleChanged: {
            if (!visible)
                return
            monthTitle.forceActiveFocus()
            if (field.restrictToRecords) field.calendarRequested(field.shownMonth)
        }
        // As it closes: an unfinished range is dropped and the keys go back to the field.
        onAboutToHide: {
            field.cancelSelection()
            field.forceActiveFocus()
        }
        background: Rectangle {
            radius: Theme.radiusS
            color: Theme.surface
            border.width: 1
            border.color: Theme.border
            // Accept popup background presses so history rows never receive them.
            TapHandler { acceptedButtons: Qt.AllButtons; gesturePolicy: TapHandler.ReleaseWithinBounds }
        }
        contentItem: Column {
            width: field.rangeMode ? 284 : 252
            spacing: 8
            WheelHandler {
                target: null
                onWheel: function(wheel) {
                    const delta = wheel.angleDelta.y || wheel.angleDelta.x
                    if (delta !== 0) field.navigate(delta > 0 ? -1 : 1)
                    wheel.accepted = true
                }
            }
            Row {
                visible: field.rangeMode
                spacing: 8
                Column {
                    spacing: 4
                    Text { text: qsTr("开始日期"); color: Theme.textSecondary; font.pixelSize: Theme.fs(12) }
                    StyledTextField {
                        id: fromInput
                        objectName: field.rangeMode ? "fromDateField" : ""
                        width: 138
                        placeholderText: qsTr("开始 · 年/月/日")
                        readonly property bool valid: text.length === 0 || field.parse(text) !== null
                        color: valid && !field.rangeInverted ? Theme.textPrimary : Theme.red
                        Accessible.name: qsTr("开始日期")
                        onTextEdited: field.selectionPending = false
                        onTextChanged: { if (field.restrictToRecords && field.parse(text) !== null) field.endpointRequested(text.trim()) }
                    }
                }
                Column {
                    spacing: 4
                    Text { text: qsTr("结束日期"); color: Theme.textSecondary; font.pixelSize: Theme.fs(12) }
                    StyledTextField {
                        id: toInput
                        objectName: field.rangeMode ? "toDateField" : ""
                        width: 138
                        placeholderText: qsTr("结束 · 年/月/日")
                        readonly property bool valid: text.length === 0 || field.parse(text) !== null
                        color: valid && !field.rangeInverted ? Theme.textPrimary : Theme.red
                        Accessible.name: qsTr("结束日期")
                        onTextEdited: field.selectionPending = false
                        onTextChanged: { if (field.restrictToRecords && field.parse(text) !== null) field.endpointRequested(text.trim()) }
                    }
                }
            }
            Text {
                objectName: "calendarSelectionStatus"
                visible: field.rangeMode
                width: parent.width
                textFormat: Text.PlainText
                text: field.availabilityError.length ? qsTr("日期加载失败，请重试")
                    : field.restrictToRecords && field.availabilityLoading ? qsTr("正在加载有记录的日期…")
                    : field.restrictToRecords && field.knownMonths.indexOf(field.shownMonth) >= 0
                      && !field.availableDays.some(day => day.slice(0, 7) === field.shownMonth) ? qsTr("本月没有匹配记录")
                    : field.selectionPending ? qsTr("选择结束日期 · 同日再点一次选单日")
                    : qsTr("选择开始日期，再选择结束日期")
                color: field.availabilityError.length ? Theme.red : Theme.textSecondary
                font.pixelSize: Theme.fs(11)
                wrapMode: Text.Wrap
                Accessible.role: Accessible.StaticText
                // While the record days are read, a turning ring leads the sentence.
                leftPadding: calendarBusy.visible ? calendarBusy.width + 6 : 0
                BusyMark {
                    id: calendarBusy
                    visible: field.restrictToRecords && field.availabilityLoading && field.availabilityError.length === 0
                    y: Math.round((Theme.fs(11) * 1.35 - height) / 2)
                }
            }
            AppButton {
                objectName: "calendarRetry"
                visible: field.rangeMode && field.availabilityError.length > 0
                text: qsTr("重新加载")
                compact: true
                onClicked: field.calendarRequested(field.shownMonth)
            }
            Row {
                width: parent.width
                height: 30
                AppButton {
                    objectName: "calendarPrevMonth"
                    variant: "ghost"; compact: true
                    width: 30; height: 30
                    iconName: "chevron-left"
                    Accessible.name: field.monthView ? qsTr("上一年") : qsTr("上一月")
                    onClicked: field.navigate(-1)
                }
                Item {
                    width: parent.width - 60
                    height: 30
                    AppButton {
                        id: monthTitle
                        objectName: "calendarMonthLabel"
                        anchors.fill: parent
                        visible: !field.monthView
                        variant: "ghost"; compact: true
                        text: qsTr("%1 年 %2 月").arg(grid.year, grid.month + 1)
                        contentItem: Item {
                            Row {
                                anchors.centerIn: parent
                                spacing: 6
                                Text {
                                    textFormat: Text.PlainText
                                    text: monthTitle.text
                                    color: monthTitle.foreground
                                    font.pixelSize: Theme.fs(11)
                                    font.weight: Theme.eorzea ? Font.Bold : Font.Normal
                                }
                                Image {
                                    objectName: "calendarMonthChevron"
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: 12; height: 12
                                    sourceSize: Qt.size(Math.round(12 * field.pixelRatio), Math.round(12 * field.pixelRatio))
                                    // Rotate the project's bundled Lucide chevron; no new asset dependency.
                                    source: Lucide.source("chevron-right", monthTitle.foreground)
                                    rotation: 90
                                    Accessible.ignored: true
                                }
                            }
                        }
                        background: Rectangle {
                            radius: Theme.radiusS
                            color: monthTitle.hovered || monthTitle.down ? Theme.fill : "transparent"
                            border.width: monthTitle.visualFocus ? 1 : 0
                            border.color: Theme.accent
                        }
                        Accessible.name: qsTr("选择月份和年份")
                        onClicked: {
                            field.monthView = true
                            yearSelect.forceActiveFocus()
                        }
                    }
                    StyledComboBox {
                        id: yearSelect
                        objectName: "calendarYearSelect"
                        anchors.fill: parent
                        visible: field.monthView
                        model: field.years
                        currentIndex: grid.year - 100
                        Accessible.name: qsTr("选择年份")
                        // Its own light row; it takes part in the shared list's row reveal,
                        // and carries its own fading plate like the box's rows (see
                        // StyledComboBox, motion/MotionRowHighlight).
                        delegate: ItemDelegate {
                            id: yearOption
                            required property string modelData
                            required property int index
                            readonly property real revealProgress: yearReveal.progress
                            width: ListView.view ? ListView.view.width : yearSelect.width
                            height: 34
                            highlighted: yearSelect.highlightedIndex === index
                            text: modelData
                            font.pixelSize: Theme.fs(13)
                            contentItem: MotionRowReveal {
                                id: yearReveal
                                row: yearSelect.revealRow(yearOption)
                                count: yearSelect.revealCount
                                shown: yearSelect.rowsShown
                                animated: Theme.motion && yearSelect.rowsRevealing
                                implicitWidth: yearLabel.implicitWidth
                                implicitHeight: yearLabel.implicitHeight
                                Text {
                                    id: yearLabel
                                    anchors.fill: parent
                                    textFormat: Text.PlainText
                                    text: yearOption.text
                                    color: Theme.textPrimary
                                    font: yearOption.font
                                    verticalAlignment: Text.AlignVCenter
                                }
                            }
                            background: MotionRowHighlight {
                                objectName: "comboRowHighlight"
                                radius: Theme.radiusXs
                                color: Theme.fill
                                active: yearOption.highlighted
                                animated: Theme.motion
                                opacity: level * yearOption.revealProgress
                                transform: Translate { y: (yearOption.revealProgress - 1) * yearReveal.offset }
                            }
                        }
                        onActivated: grid.year = currentIndex + 100
                    }
                }
                AppButton {
                    objectName: "calendarNextMonth"
                    variant: "ghost"; compact: true
                    width: 30; height: 30
                    iconName: "chevron-right"
                    Accessible.name: field.monthView ? qsTr("下一年") : qsTr("下一月")
                    onClicked: field.navigate(1)
                }
            }
            Column {
                width: parent.width
                visible: !field.monthView
                spacing: 4
                DayOfWeekRow {
                    width: grid.width
                    locale: grid.locale
                    delegate: Text {
                        required property var model
                        textFormat: Text.PlainText
                        text: model.narrowName
                        color: Theme.textMuted
                        font.pixelSize: Theme.fs(11)
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        height: 20
                    }
                }
                MonthGrid {
                    id: grid
                    objectName: "calendarGrid"
                    width: parent.width
                    height: 204
                    locale: Qt.locale(Theme.localeName)
                    spacing: 2
                    // A single date's chosen day of the shown month sits on one plate that
                    // glides from day to day (motion/MotionSelectionSlide), under the cells.
                    // The cell is found from the field's text and the cells' own dates, not
                    // from their `selected` flags, so a move never passes through "no cell".
                    // A range keeps each endpoint's own plate.
                    MotionSelectionSlide {
                        id: dayPlate
                        objectName: "calendarSelectionPlate"
                        readonly property Item cell: {
                            if (field.rangeMode || field.monthView || !grid.contentItem) return null
                            const key = field.text.trim()
                            const cells = grid.contentItem.children
                            for (let i = 0; i < cells.length; ++i) {
                                const candidate = cells[i]
                                if (candidate.dateKey === key && candidate.inMonth) return candidate
                            }
                            return null
                        }
                        z: -1
                        radius: Theme.radiusS
                        color: Theme.accent
                        shown: cell !== null
                        targetX: cell ? grid.contentItem.x + cell.x : 0
                        targetY: cell ? grid.contentItem.y + cell.y : 0
                        targetWidth: cell ? cell.width : 0
                        targetHeight: cell ? cell.height : 0
                        // UI Moments card 02: the kit's own stretch, overshoot and 300 ms.
                        animated: Theme.motion
                        // Share (0-1) of a cell under the plate now, across and down, so
                        // a day's number turns white as the plate reaches it.
                        function coverCell(cellX, cellY, cellWidth, cellHeight) {
                            if (!dayPlate.visible || cellHeight <= 0)
                                return 0
                            const down = Math.min(dayPlate.bottomEdge, cellY + cellHeight) - Math.max(dayPlate.topEdge, cellY)
                            return dayPlate.cover(cellX, cellWidth) * Math.max(0, Math.min(1, down / cellHeight))
                        }
                    }
                    delegate: AppButton {
                        id: day
                        required property var model
                        readonly property bool inMonth: model.month === grid.month
                        enabled: model.year >= 100 && model.year <= 9999
                            && (!field.rangeMode || !field.restrictToRecords
                                || field.availableDays.indexOf(dateKey) >= 0)
                        readonly property string dateKey: Qt.formatDate(model.date, "yyyy-MM-dd")
                        // Today of the 显示时区 (Fmt); MonthGrid's own flag follows the system.
                        readonly property bool isToday: typeof Runtime.fmt !== "undefined" && Runtime.fmt
                            ? dateKey === Runtime.fmt.todayLocal() : model.today
                        readonly property bool selected: field.rangeMode
                            ? dateKey === fromInput.text || dateKey === toInput.text
                            : dateKey === field.text.trim()
                        readonly property bool inRange: field.rangeMode && fromInput.text.length > 0
                            && toInput.text.length > 0 && dateKey > fromInput.text && dateKey < toInput.text
                        // The shared plate (dayPlate) shows this cell's selection.
                        readonly property bool onSharedPlate: selected && inMonth && !field.rangeMode
                        readonly property real plateCover: field.rangeMode || !grid.contentItem ? 0
                            : dayPlate.coverCell(grid.contentItem.x + day.x, grid.contentItem.y + day.y, day.width, day.height)
                        objectName: inMonth ? "calendarDay" + model.day : "calendarOtherDay"
                        width: 34; height: 32
                        compact: true
                        text: String(model.day)
                        Accessible.name: !enabled ? qsTr("%1 无匹配记录").arg(dateKey)
                                         : selected ? qsTr("%1 已选").arg(dateKey) : dateKey
                        onClicked: field.select(model.date)
                        background: Rectangle {
                            radius: Theme.radiusS
                            color: day.onSharedPlate ? "transparent"
                                   : day.selected ? Theme.accent : day.inRange ? Theme.accentMuted
                                   : day.hovered ? Theme.fill : "transparent"
                            border.width: day.visualFocus ? 2 : day.isToday && day.enabled && !day.selected ? 1 : 0
                            border.color: Theme.accent
                        }
                        contentItem: Text {
                            textFormat: Text.PlainText
                            text: day.text
                            readonly property color restInk: !day.enabled || !day.inMonth ? Theme.textMuted : Theme.textPrimary
                            // A cell on its own plate (a range's endpoints, a chosen day of
                            // the next or last month) is white outright.
                            color: field.rangeMode || (day.selected && !day.onSharedPlate)
                                   ? (day.selected && day.enabled ? Theme.accentInk : restInk)
                                   : Theme.blend(restInk, Theme.accentInk, day.plateCover)
                            font.pixelSize: Theme.fs(12)
                            font.family: Theme.figureFamily
                            font.features: ({ "tnum": 1 })
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }
            }
            Grid {
                objectName: "calendarMonths"
                visible: field.monthView
                width: parent.width
                columns: 3
                spacing: 6
                Repeater {
                    model: 12
                    AppButton {
                        required property int index
                        objectName: "calendarMonth" + (index + 1)
                        width: (parent.width - 12) / 3
                        height: 51
                        compact: true
                        text: qsTr("%1 月").arg(index + 1)
                        onClicked: {
                            grid.month = index
                            field.monthView = false
                            monthTitle.forceActiveFocus()
                        }
                    }
                }
            }
        }
    }
}
