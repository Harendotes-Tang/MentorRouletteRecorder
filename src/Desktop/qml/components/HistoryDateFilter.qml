pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0
import "Lucide.js" as Lucide

HistoryFilterButton {
    id: control
    property var facets: null
    property string preset: "all"
    // The same endpoints may mean a fixed range, today, last 7/30 days or this
    // month. Keep the applied choice separate from a proposal awaiting confirmation.
    property var appliedRange: null
    property bool updating: false
    signal relativeRangeChanged()
    // While true a relative range is not moved on: the page has records ticked or a batch
    // running, and a new day would be a filter change nobody asked for, answered with a
    // "change the filter and clear the ticks?" dialog (audit 2026-11-19, K3-1). The dates
    // stay as applied and the preset says 自定义 until this is released; then it slides again.
    property bool holdRelativeRange: false
    property string heldPreset: ""
    // Released once the event that released it is over: when 「取消勾选并更改」 clears the
    // ticks, the page first applies the filter the player confirmed, and only then does the
    // range slide to today - instead of sliding in the middle and being overwritten by the
    // confirmed filter's old dates, which lost the preset (audit 2026-11-20, K3-3). A filter
    // with other dates mirrored meanwhile clears heldPreset (the fields' onTextChanged).
    onHoldRelativeRangeChanged: if (!holdRelativeRange) Qt.callLater(control.releaseHeldPreset)
    function releaseHeldPreset() {
        if (holdRelativeRange || heldPreset.length === 0) return
        preset = heldPreset
        heldPreset = ""
        refreshRelativeRange()
    }
    // Pages remain alive in the tray. Re-evaluate the selected relative range
    // even while hidden, and immediately when the window/page returns.
    Timer {
        interval: 1000
        repeat: true
        running: control.preset !== "all" && control.preset !== "custom"
        onTriggered: control.refreshRelativeRange()
    }
    Connections {
        target: control
        function onWindowActiveChanged() { if (control.windowActive) control.refreshRelativeRange() }
        function onVisibleChanged() { if (control.visible) control.refreshRelativeRange() }
    }
    // Compatibility with the page's atomic filter edit guard; single inputs do not stage a mouse range.
    property bool selectionPending: false
    property alias startField: fromInput
    property alias endField: toInput
    property alias startText: fromInput.text
    property alias endText: toInput.text
    readonly property bool inverted: fromInput.valid && toInput.valid
                                    && fromInput.text.length > 0 && toInput.text.length > 0
                                    && fromInput.text.trim() > toInput.text.trim()
    readonly property bool valid: fromInput.valid && toInput.valid && !inverted
    readonly property var options: [
        { key: "all", label: qsTr("全部时间") }, { key: "today", label: qsTr("今天") },
        { key: "last7", label: qsTr("近 7 天") }, { key: "last30", label: qsTr("近 30 天") },
        { key: "month", label: qsTr("本月") }, { key: "custom", label: qsTr("自定义") }
    ]
    iconName: "calendar"
    selected: preset !== "all"
    invalid: !valid
    text: invalid ? qsTr("日期有误") : options.find(row => row.key === preset).label
    valueOrder: Math.max(0, options.findIndex(row => row.key === preset))
    menuWidth: 292
    Accessible.name: qsTr("历史日期范围") + " · " + text
    AppToolTip { visible: control.hovered && control.invalid; text: qsTr("日期尚未应用，请检查格式与起止顺序") }
    Connections {
        target: control.menu
        // As the menu starts to leave, not once its exit has played (HistoryFilterButton).
        function onAboutToHide() {
            fromInput.closeCalendar()
            toInput.closeCalendar()
            // 自定义 chosen and left without a date filters nothing: the button says so
            // instead of staying highlighted (audit 2026-11-20, K3-4).
            if (control.preset === "custom" && !fromInput.text && !toInput.text)
                control.syncPreset()
            if (control.visible && control.windowActive)
                control.forceActiveFocus(Qt.PopupFocusReason)
        }
    }

    function rememberPreset() {
        const start = fromInput.text.trim()
        const end = toInput.text.trim()
        appliedRange = { start: start, end: end, key: start || end ? (heldPreset || preset) : "all" }
    }
    function matchesApplied(start, end) {
        return appliedRange !== null && appliedRange.start === start && appliedRange.end === end
    }
    function syncAppliedRange(start, end) {
        if (start !== fromInput.text || end !== toInput.text) {
            fromInput.text = start
            toInput.text = end
            if (matchesApplied(start, end)) {
                preset = appliedRange.key
                // Midnight may have passed while the confirmation was open.
                if (holdRelativeRange) refreshRelativeRange()
            } else {
                syncPreset()
            }
        }
        rememberPreset()
    }
    function choose(key) {
        heldPreset = ""
        preset = key
        if (key === "custom") {
            fromInput.forceActiveFocus(Qt.TabFocusReason)
        } else if (facets) {
            const range = facets.dateRange(key)
            updating = true
            fromInput.text = range.start || ""
            toInput.text = range.end || ""
            updating = false
            menu.close()
        }
        // Choosing a different key with identical dates emits no text change.
        if (matchesApplied(fromInput.text, toInput.text)) rememberPreset()
    }
    function refreshRelativeRange() {
        if (!facets || updating || preset === "all" || preset === "custom") return
        const range = facets.dateRange(preset)
        const start = range.start || ""
        const end = range.end || ""
        if (fromInput.text === start && toInput.text === end) return
        if (holdRelativeRange) {
            heldPreset = preset
            preset = "custom"
            return
        }
        updating = true
        fromInput.text = start
        toInput.text = end
        updating = false
        // Both endpoints are ready before the page applies its query/export filter.
        relativeRangeChanged()
    }
    function syncPreset() {
        if (!fromInput.text && !toInput.text) { preset = "all"; return }
        if (facets) {
            for (const option of options) {
                if (option.key === "custom" || option.key === "all") continue
                const range = facets.dateRange(option.key)
                if (range.start === fromInput.text && range.end === toInput.text) {
                    preset = option.key
                    return
                }
            }
        }
        preset = "custom"
    }
    function countText(key) {
        if (key === "custom") return ""
        if (!facets || facets.loading) return "…"
        return facets.dateCounts[key] === undefined ? "—" : String(facets.dateCounts[key])
    }
    menuContent: ColumnLayout {
        spacing: 2
        RowLayout {
            Layout.fillWidth: true
            Layout.bottomMargin: 6
            Text { renderType: Theme.bodyRenderType; text: qsTr("日期"); color: Theme.textPrimary; font.bold: true; font.pixelSize: Theme.fs(13) }
            Text { renderType: Theme.bodyRenderType; text: qsTr("按匹配时间"); color: Theme.textMuted; font.pixelSize: Theme.fs(12) }
            Item { Layout.fillWidth: true }
        }
        Repeater {
            model: control.options
            HistoryFilterChoice {
                trigger: control
                count: control.options.length
                buttonName: "historyDatePreset_" + modelData.key
                selected: control.preset === modelData.key
                countText: control.countText(modelData.key)
                loading: !!control.facets && control.facets.loading && modelData.key !== "custom"
                onPicked: key => control.choose(key)
            }
        }
        RowLayout {
            visible: control.preset === "custom"
            Layout.topMargin: 8
            Layout.fillWidth: true
            spacing: 6
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                Text { renderType: Theme.bodyRenderType; text: qsTr("开始日期"); color: Theme.textSecondary; font.pixelSize: Theme.fs(12) }
                DateField {
                    id: fromInput
                    objectName: "fromDateField"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 116
                    Accessible.name: qsTr("开始日期")
                    onTextChanged: if (!control.updating) { control.preset = "custom"; control.heldPreset = "" }
                }
            }
            Image {
                Layout.topMargin: 20
                Layout.preferredWidth: 12; Layout.preferredHeight: 12
                sourceSize: Qt.size(24, 24)
                source: Lucide.source("chevron-right", Theme.textSecondary)
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                Text { renderType: Theme.bodyRenderType; text: qsTr("结束日期"); color: Theme.textSecondary; font.pixelSize: Theme.fs(12) }
                DateField {
                    id: toInput
                    objectName: "toDateField"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 116
                    Accessible.name: qsTr("结束日期")
                    onTextChanged: if (!control.updating) { control.preset = "custom"; control.heldPreset = "" }
                }
            }
        }
        Text { renderType: Theme.bodyRenderType;
            visible: control.preset === "custom" && (!fromInput.valid || !toInput.valid || control.inverted)
            Layout.fillWidth: true
            Layout.topMargin: 4
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: control.inverted ? qsTr("开始日期不能晚于结束日期") : qsTr("请输入完整日期：年-月-日")
            color: Theme.red; font.pixelSize: Theme.fs(12)
        }
        Text { renderType: Theme.bodyRenderType;
            visible: !!control.facets && control.facets.error.length > 0
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: control.facets ? control.facets.error : ""
            color: Theme.red; font.pixelSize: Theme.fs(12)
        }
        AppButton {
            visible: !!control.facets && control.facets.error.length > 0
            text: qsTr("重试")
            onClicked: control.facets.refresh()
        }
    }
}
