pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0

Item {
    id: page

    function tourSteps() {
        return [
            { target: regionPicker,
              title: qsTr("查看副本概况"),
              text: qsTr("选好统计区服，先看页首的副本数、尝试次数和通关次数。") },
            { target: limitPicker,
              title: qsTr("调整排行显示数量"),
              text: qsTr("前 10、前 20 和全部只改变下方列表的显示数量。占比图仍按所选分类的通关次数计算。") },
            { target: customizeButton,
              title: qsTr("自定义通关占比图"),
              text: qsTr("选择显示哪些占比图和分类，调整会自动保存。需要核对某个副本时，点击下方列表中的副本查看历史。") }
        ]
    }


    property int topLimit: 0
    property var rowsCache: []
    property var categoriesCache: []
    property var specialDutiesCache: []
    property bool presentationActive: true
    property bool initialized: false
    readonly property bool pageActive: initialized && presentationActive && visible
    property bool rowsDirty: true
    property bool categoriesDirty: true
    property bool specialDutiesDirty: true
    property int maxAttempts: 1
    property int totalAttempts: 0
    property bool customizingCharts: false
    readonly property bool wideStatistics: contentColumn.width >= 1000
    // The table's 类型 column: 55 px fits every Chinese category; the names in
    // another language (Alliance Raids, 討伐・討滅戦) widen it up to 110 px and
    // the duty column gives way.
    readonly property int typeColumnWidth: Math.min(110, Math.max(55, Math.ceil(typeMeasure.implicitWidth)))
    // The 中途加入 column: 58 px holds the four CJK characters; the English
    // header ("Joined late") is wider and takes the room it needs.
    readonly property int joinedColumnWidth: Math.max(58, Math.ceil(joinedHeaderMeasure.implicitWidth))

    function typeLabel(row) {
        return Theme.categoryName(row.duty_category) || qsTr("未识别")
    }

    // Never shown: lays the rows' category names out in the cell's font so its
    // implicit width is the widest of them.
    Column {
        id: typeMeasure
        visible: false

        Repeater {
            model: page.rowsCache

            Text {
                required property var modelData
                text: page.typeLabel(modelData)
                textFormat: Text.PlainText
                font.pixelSize: Theme.fs(11)
            }
        }
    }

    // Never shown: the 中途加入 header in the header row's font, so the
    // column can be as wide as its own title.
    Text {
        id: joinedHeaderMeasure
        visible: false
        text: qsTr("中途加入")
        textFormat: Text.PlainText
        font.pixelSize: Theme.fs(11)
        font.weight: Theme.eorzea ? Font.Bold : Font.Normal
        font.letterSpacing: Theme.eorzea ? 0.7 : 0
    }

    component DungeonActionRow: ActionRow {
        required property var modelData
        required property int index
        viewport: scroll
        text: (Theme.dutyChoiceLabel(modelData) || qsTr("未知副本"))
              + (Runtime.app.recordRegion === "" ? " · " + Theme.live(Runtime.fmt.regionLabel(modelData.region || "UNKNOWN")) : "")
        onClicked: Runtime.app.showHistoryForContent(modelData.content_id, modelData.region || "")
    }

    function reloadRows() {
        rowsDirty = !pageActive
        if (rowsDirty)
            return
        // Keep the bars on the same snapshot as their rows, including while
        // hidden. A background refresh then leaves their bindings alone.
        maxAttempts = Runtime.app.dungeons.maxAttemptCount
        totalAttempts = Runtime.app.dungeons.totalAttemptCount
        const unknown = Theme.dutyLabel(null, "未知副本")
        rowsCache = Runtime.app.dungeons.topRows(topLimit)
            .filter(row => Number(row.attempt_count || 0) !== 0
                           || (Theme.dutyName(row) || unknown) !== unknown)
    }

    readonly property bool needsCategories: pageActive && (Runtime.settings.dungeonCategoryChartVisible || customizingCharts)
    readonly property bool needsSpecialDuties: pageActive && (Runtime.settings.dungeonSpecialChartVisible || customizingCharts)
    onNeedsCategoriesChanged: reloadCategories()
    onNeedsSpecialDutiesChanged: if (needsSpecialDuties && specialDutiesDirty) reloadSpecialDuties()

    function reloadCategories() {
        Runtime.app.dungeons.ensureCategoryBreakdown(page.needsCategories)
        if (needsCategories && categoriesDirty) {
            categoriesCache = Runtime.app.dungeons.categoryBreakdown()
            categoriesDirty = false
        }
    }

    function reloadSpecialDuties() {
        specialDutiesDirty = !needsSpecialDuties
        if (needsSpecialDuties)
            specialDutiesCache = Runtime.app.dungeons.specialDutyBreakdown()
    }

    function setBucketSelected(special, key, selected) {
        const hidden = (special ? Runtime.settings.dungeonSpecialHiddenBuckets
                                : Runtime.settings.dungeonCategoryHiddenBuckets).slice()
        const index = hidden.indexOf(key)
        if (selected && index >= 0)
            hidden.splice(index, 1)
        else if (!selected && index < 0)
            hidden.push(key)
        if (special)
            Runtime.settings.dungeonSpecialHiddenBuckets = hidden
        else
            Runtime.settings.dungeonCategoryHiddenBuckets = hidden
    }

    Component.onCompleted: initialized = true
    onPageActiveChanged: {
        if (!pageActive) {
            barsEntryWindow.stop()
            barsEntering = false
        } else if (rowsDirty) {
            reloadRows()
        }
    }
    onTopLimitChanged: reloadRows()

    // The 出现次数 bars rise one after another when the page is entered, within
    // Theme.motionListReveal; bars a later reload builds (new statistics, a
    // language switch) take their length without rising again (audit
    // 2026-12-02, K3-3).
    property bool barsEntering: false
    signal barsEnter()
    function enterBars() {
        if (!pageActive)
            return
        barsEntering = true
        barsEntryWindow.restart()
        barsEnter()
    }
    Timer {
        id: barsEntryWindow
        interval: Theme.motionListReveal
        onTriggered: page.barsEntering = false
    }
    Connections {
        target: dungeonAttemptsCard.pageHost
        enabled: dungeonAttemptsCard.pageHost !== null
        function onEntered() { page.enterBars() }
    }

    Connections {
        target: Runtime.app.dungeons
        function onSnapshotReady() {
            if (page.needsCategories)
                Runtime.app.dungeons.ensureCategoryBreakdown(true)
            else
                page.categoriesDirty = true
        }
        function onCategoryBreakdownChanged() {
            page.categoriesDirty = true
            if (page.needsCategories)
                page.reloadCategories()
        }
        function onCountChanged() {
            page.reloadRows()
            page.categoriesDirty = true
            if (page.needsCategories)
                page.reloadCategories()
            page.reloadSpecialDuties()
        }
    }

    MentorPoolDialog {
        id: mentorPoolDialog
        onClosed: if (page.pageActive) poolButton.forceActiveFocus(Qt.TabFocusReason)
    }

    Flickable {
        id: scroll
        anchors.fill: parent
        contentWidth: width
        contentHeight: contentColumn.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {
            policy: scroll.contentHeight > scroll.height ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff
        }

        ColumnLayout {
            id: contentColumn
            width: scroll.width - Theme.scrollGutter
            spacing: 16

            PageHeader {
                objectName: "dungeonsHeader"
                title: qsTr("副本统计")
                // Both counters describe the complete statistics snapshot;
                // the Top-N selector only limits the rows drawn below. A failed
                // read has no counters to report.
                subtitle: Runtime.app.dungeons.loadError.length > 0
                          ? qsTr("读取失败")
                          : qsTr("%1 个副本 · %2 次尝试 · %3 次通关").arg(Runtime.app.dungeons.distinctCount,
                                                                 Runtime.app.dungeons.totalAttemptCount,
                                                                 Runtime.app.dungeons.totalCompletedCount)

                SegmentedControl {
                    id: limitPicker
                    Layout.preferredWidth: 230
                    options: [
                        { value: 10, label: qsTr("前 10") },
                        { value: 20, label: qsTr("前 20") },
                        { value: 0, label: qsTr("全部") }
                    ]
                    currentValue: page.topLimit
                    onActivated: function(value) { page.topLimit = value }
                }

                AppButton {
                    id: customizeButton
                    objectName: "customizeDungeonCharts"
                    text: qsTr("自定义显示")
                    iconName: "settings"
                    checkable: true
                    checked: page.customizingCharts
                    onClicked: page.customizingCharts = !page.customizingCharts
                    Accessible.description: qsTr("设置两张占比图的显示和分类")
                }
            }

            Text {
                objectName: "dungeonsLoadError"
                Layout.fillWidth: true
                visible: Runtime.app.dungeons.loadError.length > 0
                text: qsTr("副本统计读取失败，下方没有统计结果：%1").arg(Runtime.app.dungeons.loadError)
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                color: Theme.orangeText
                font.pixelSize: Theme.fs(13)
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                Text {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    visible: Runtime.app.dungeons.loadError.length === 0
                    text: qsTr("占比按所选分类的导随通关次数计算；前 10 / 前 20 只限制下方列表。")
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                }
                RecordRegionSelector {
                    id: regionPicker
                    objectName: "statisticsRegionFilter"
                    Layout.preferredWidth: 150
                    selection: Runtime.app.recordRegion
                    onRegionPicked: function(region) { Runtime.app.recordRegion = region }
                }
                AppButton {
                    id: poolButton
                    objectName: "openMentorPool"
                    text: qsTr("导随池")
                    iconName: "book-open-text"
                    onClicked: mentorPoolDialog.open()
                }
            }

            Card {
                objectName: "dungeonChartCustomization"
                Layout.fillWidth: true
                visible: page.customizingCharts
                padding: 16
                spacing: 12

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 12
                    Text {
                        Layout.fillWidth: true
                        text: qsTr("仅调整本页图表，选择会自动保存。")
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fs(12)
                        wrapMode: Text.WordWrap
                    }
                    AppButton {
                        objectName: "resetDungeonCharts"
                        text: qsTr("恢复默认")
                        onClicked: Runtime.settings.resetDungeonCharts()
                    }
                }

                GridLayout {
                    Layout.fillWidth: true
                    columns: width >= 640 ? 2 : 1
                    columnSpacing: 24
                    rowSpacing: 16

                    Repeater {
                        model: [
                            { special: false, title: qsTr("副本类型占比"), buckets: page.categoriesCache },
                            { special: true, title: qsTr("主线副本与行会令占比"), buckets: page.specialDutiesCache }
                        ]
                        delegate: ColumnLayout {
                            id: chartOptions
                            required property var modelData
                            readonly property bool special: modelData.special
                            readonly property var hiddenKeys: special
                                ? Runtime.settings.dungeonSpecialHiddenBuckets
                                : Runtime.settings.dungeonCategoryHiddenBuckets
                            Layout.fillWidth: true
                            Layout.alignment: Qt.AlignTop
                            spacing: 4

                            RowLayout {
                                Layout.fillWidth: true
                                Layout.bottomMargin: 4
                                Text {
                                    Layout.fillWidth: true
                                    text: chartOptions.modelData.title
                                    textFormat: Text.PlainText
                                    wrapMode: Text.WordWrap
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.fs(13)
                                    font.bold: true
                                }
                                ToggleSwitch {
                                    objectName: chartOptions.special ? "specialChartVisibility" : "categoryChartVisibility"
                                    accessibleName: qsTr("显示%1").arg(chartOptions.modelData.title)
                                    checked: chartOptions.special
                                        ? Runtime.settings.dungeonSpecialChartVisible
                                        : Runtime.settings.dungeonCategoryChartVisible
                                    onToggled: function(value) {
                                        if (chartOptions.special)
                                            Runtime.settings.dungeonSpecialChartVisible = value
                                        else
                                            Runtime.settings.dungeonCategoryChartVisible = value
                                    }
                                }
                            }

                            Repeater {
                                model: chartOptions.modelData.buckets
                                delegate: SelectionCheckBox {
                                    required property var modelData
                                    objectName: (chartOptions.special ? "specialBucket:" : "categoryBucket:") + modelData.key
                                    Layout.fillWidth: true
                                    text: modelData.label
                                    checked: chartOptions.hiddenKeys.indexOf(modelData.key) < 0
                                    onToggled: page.setBucketSelected(chartOptions.special, modelData.key, checked)
                                }
                            }
                        }
                    }
                }
            }

            GridLayout {
                objectName: "dungeonCompositionGrid"
                Layout.fillWidth: true
                visible: Runtime.app.dungeons.loadError.length === 0
                columns: page.wideStatistics ? 2 : 1
                columnSpacing: 12
                rowSpacing: 12

                ColumnLayout {
                    objectName: "dungeonChartsColumn"
                    Layout.fillWidth: true
                    Layout.preferredWidth: page.wideStatistics ? 400 : contentColumn.width
                    Layout.minimumWidth: page.wideStatistics ? 400 : 0
                    Layout.maximumWidth: page.wideStatistics ? 400 : Number.POSITIVE_INFINITY
                    Layout.alignment: Qt.AlignTop
                    spacing: 12
                Text {
                    Layout.fillWidth: true
                    visible: Runtime.settings.dungeonCategoryChartVisible && page.categoriesCache.length === 0
                    textFormat: Text.PlainText
                    text: qsTr("副本类型占比") + " · " + (Runtime.app.dungeons.categoryLoadFailed
                          ? qsTr("读取失败") : qsTranslate("OverlayDutyStatsModule", "读取中…"))
                    color: Runtime.app.dungeons.categoryLoadFailed ? Theme.orangeText : Theme.textSecondary
                    font.pixelSize: Theme.fs(13)
                    wrapMode: Text.WordWrap
                }
                CompletionPieChart {
                    id: categoryPie
                    objectName: "dungeonCategoryPie"
                    Layout.fillWidth: true
                    visible: Runtime.settings.dungeonCategoryChartVisible && page.categoriesCache.length > 0
                    title: qsTr("副本类型占比")
                    detail: Runtime.app.dungeons.categoryLoadFailed ? qsTr("读取失败") : ""
                    buckets: page.categoriesCache
                    hiddenBucketKeys: Runtime.settings.dungeonCategoryHiddenBuckets
                    sortByCount: true
                    onBucketActivated: function(bucket) { Runtime.app.showHistoryForCompletions(bucket.history_filter) }
                }

                CompletionPieChart {
                    id: specialPie
                    objectName: "dungeonSpecialPie"
                    Layout.fillWidth: true
                    visible: Runtime.settings.dungeonSpecialChartVisible
                    title: qsTr("主线副本与行会令占比")
                    detail: qsTr("主线副本包含南方堡、天幕魔导城和究极神兵破坏作战。")
                    buckets: page.specialDutiesCache
                    hiddenBucketKeys: Runtime.settings.dungeonSpecialHiddenBuckets
                    onBucketActivated: function(bucket) { Runtime.app.showHistoryForCompletions(bucket.history_filter) }
                }

                Card {
                    id: dungeonAttemptsCard
                    objectName: "dungeonAttemptsCard"
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    padding: 0
                    spacing: 0

                    CardKicker {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 40
                        Layout.leftMargin: 16
                        Layout.rightMargin: 16
                        text: qsTr("出现次数 · 点击筛选历史")
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 1
                        color: Theme.eorzea ? Theme.gold3 : Theme.border
                    }

                    Repeater {
                        model: page.rowsCache

                        delegate: DungeonActionRow {
                            id: attemptRow
                            objectName: "dungeonAttemptRow" + index
                            Layout.fillWidth: true
                            Layout.preferredHeight: 32
                            Layout.leftMargin: 16
                            Layout.rightMargin: 16
                            contentItem: RowLayout {
                                spacing: 10

                                Text {
                                    Layout.preferredWidth: Math.max(110, Math.min(160, dungeonAttemptsCard.width * 0.38))
                                    Layout.minimumWidth: 0
                                    text: attemptRow.text
                                    textFormat: Text.PlainText
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.fs(12)
                                    elide: Text.ElideMiddle
                                    ElideTip {}
                                }

                                StatBar {
                                    id: attemptBar
                                    objectName: "dungeonAttemptBar"
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 8
                                    opacity: attemptRow.hovered ? 1.0 : 0.92
                                    // The bars fill one after another, top row first.
                                    growsIn: page.barsEntering
                                    delay: attemptBar.staggered(attemptRow.index, page.rowsCache.length)
                                    ratio: Number(attemptRow.modelData.attempt_count || 0)
                                           / page.maxAttempts
                                    Connections {
                                        target: page
                                        function onBarsEnter() { attemptBar.grow() }
                                    }
                                }

                                Text {
                                    Layout.preferredWidth: 72
                                    horizontalAlignment: Text.AlignRight
                                    textFormat: Text.PlainText
                                    text: qsTr("%1  %2%").arg(attemptRow.modelData.attempt_count || 0,
                                                              Math.round(1000 * Number(attemptRow.modelData.attempt_count || 0)
                                                                          / Math.max(1, page.totalAttempts)) / 10)
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.fs(12)
                                    font.weight: Theme.figureWeight(true)
                                    font.family: Theme.figureFamily
                                    font.features: ({ "tnum": 1 })
                                }
                            }
                        }
                    }
                }
                }

                Card {
                    objectName: "dungeonTableCard"
                    Layout.fillWidth: true
                    Layout.preferredWidth: page.wideStatistics ? contentColumn.width - 412 : contentColumn.width
                    Layout.alignment: Qt.AlignTop
                    padding: 0
                    spacing: 0

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 40
                        Layout.leftMargin: 16
                        Layout.rightMargin: 16
                        spacing: 8

                        Repeater {
                            model: [
                                { label: qsTr("副本"), width: 120, align: Text.AlignLeft },
                                { label: qsTr("类型"), width: page.typeColumnWidth, align: Text.AlignLeft },
                                { label: qsTr("次数"), width: 36, align: Text.AlignRight },
                                { label: qsTr("中途加入"), width: page.joinedColumnWidth, align: Text.AlignRight },
                                { label: qsTr("完成率"), width: 52, align: Text.AlignRight },
                                { label: qsTr("平均耗时"), width: 58, align: Text.AlignRight },
                                { label: qsTr("最近出现"), width: 68, align: Text.AlignRight }
                            ]

                            delegate: Text {
                                required property var modelData
                                required property int index
                                objectName: "dungeonTableHeader" + index
                                Layout.preferredWidth: modelData.width
                                Layout.fillWidth: modelData.width === 120
                                textFormat: Text.PlainText
                                text: modelData.label
                                // workbench `.table th`: t6, regular, text-3.
                                color: Theme.eorzea ? Theme.gold : Theme.textMuted
                                font.pixelSize: Theme.fs(11)
                                font.weight: Theme.eorzea ? Font.Bold : Font.Normal
                                font.letterSpacing: Theme.eorzea ? 0.7 : 0
                                horizontalAlignment: modelData.align
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 1
                        color: Theme.eorzea ? Theme.gold3 : Theme.border
                    }

                    Repeater {
                        model: page.rowsCache

                        delegate: DungeonActionRow {
                            id: dungeonRow
                            objectName: "dungeonTableRow" + index
                            Layout.fillWidth: true
                            Layout.preferredHeight: 51
                            horizontalPadding: 16
                            contentItem: RowLayout {
                                spacing: 8

                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.preferredWidth: 120
                                    spacing: 8

                                    CategoryIcon {
                                        category: dungeonRow.modelData.duty_category || ""
                                        size: 24
                                    }

                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 0

                                        Text {
                                            Layout.fillWidth: true
                                            text: dungeonRow.text
                                            textFormat: Text.PlainText
                                            color: Theme.textPrimary
                                            font.pixelSize: Theme.fs(12)
                                            font.bold: true
                                            elide: Text.ElideRight
                                            ElideTip {}
                                        }

                                        Text {
                                            Layout.fillWidth: true
                                            text: dungeonRow.modelData.duty_meta || Runtime.fmt.dash()
                                            textFormat: Text.PlainText
                                            color: Theme.textSecondary
                                            font.pixelSize: Theme.fs(10)
                                            font.family: Theme.figureFamily
                                            font.weight: Theme.figureWeight(false)
                                            font.features: ({ "tnum": 1 })
                                            elide: Text.ElideRight
                                            ElideTip {}
                                        }
                                    }
                                }

                                Text {
                                    Layout.preferredWidth: page.typeColumnWidth
                                    text: page.typeLabel(dungeonRow.modelData)
                                    textFormat: Text.PlainText
                                    color: Theme.textSecondary
                                    font.pixelSize: Theme.fs(11)
                                    elide: Text.ElideRight
                                    ElideTip {}
                                }

                                Text {
                                    Layout.preferredWidth: 36
                                    textFormat: Text.PlainText
                                    text: String(dungeonRow.modelData.attempt_count || 0)
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.fs(12)
                                    horizontalAlignment: Text.AlignRight
                                    font.family: Theme.figureFamily
                                    font.weight: Theme.figureWeight(false)
                                    font.features: ({ "tnum": 1 })
                                }

                                // 中途加入 (docs/statistics-definitions.md §12.2); an
                                // older Collector sends no such field, which reads
                                // as 0 like a duty nobody joined late.
                                Text {
                                    objectName: "dungeonRowJoinedInProgress"
                                    Layout.preferredWidth: page.joinedColumnWidth
                                    textFormat: Text.PlainText
                                    text: String(dungeonRow.modelData.joined_in_progress_count || 0)
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.fs(12)
                                    horizontalAlignment: Text.AlignRight
                                    font.family: Theme.figureFamily
                                    font.weight: Theme.figureWeight(false)
                                    font.features: ({ "tnum": 1 })
                                }

                                Text {
                                    Layout.preferredWidth: 52
                                    textFormat: Text.PlainText
                                    text: Runtime.fmt.percent(dungeonRow.modelData.completion_rate)
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.fs(12)
                                    horizontalAlignment: Text.AlignRight
                                    font.family: Theme.figureFamily
                                    font.weight: Theme.figureWeight(false)
                                    font.features: ({ "tnum": 1 })
                                }

                                Text {
                                    Layout.preferredWidth: 58
                                    textFormat: Text.PlainText
                                    text: Runtime.fmt.duration(dungeonRow.modelData.avg_duration_ms)
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.fs(12)
                                    horizontalAlignment: Text.AlignRight
                                    font.family: Theme.figureFamily
                                    font.weight: Theme.figureWeight(false)
                                    font.features: ({ "tnum": 1 })
                                }

                                Text {
                                    Layout.preferredWidth: 68
                                    text: dungeonRow.modelData.last_seen_utc
                                          ? Runtime.fmt.localDate(dungeonRow.modelData.last_seen_utc).substring(5) : "—"
                                    textFormat: Text.PlainText
                                    color: Theme.textSecondary
                                    font.pixelSize: Theme.fs(11)
                                    horizontalAlignment: Text.AlignRight
                                    font.family: Theme.figureFamily
                                    font.weight: Theme.figureWeight(false)
                                    font.features: ({ "tnum": 1 })
                                }
                            }

                            Rectangle {
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                height: 1
                                color: Theme.border
                            }
                        }
                    }
                }
            }
        }
    }
}
