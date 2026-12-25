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
              title: qsTr("确认统计范围"),
              text: qsTr("先确定要比较的区服。若页首提示有未知职业，核对次数时也要留意这些记录。") },
            { target: roleCard,
              title: qsTr("查看职能分布"),
              text: qsTr("职能占比按导随次数统计。点击有数据的职能，可以查看对应的历史记录。") },
            { target: jobHeadings,
              title: qsTr("对比职业表现"),
              text: qsTr("逐行对比职业的次数、中途加入、完成率和平均耗时。点击职业行可回看具体场次。") }
        ]
    }


    property var rowsCache: []
    property var rolesCache: []
    property bool presentationActive: true
    property bool initialized: false
    readonly property bool pageActive: initialized && presentationActive && visible
    property bool rowsDirty: true
    property int maxAttempts: 1
    // The 中途加入 column: 58 px holds the four CJK characters; the English
    // header ("Mid-run join") is wider and takes the room it needs.
    readonly property int joinedColumnWidth: Math.max(58, Math.ceil(joinedHeaderMeasure.implicitWidth))
    // The table's columns. 职业 is the only flexible one; every other column
    // pins its minimum to its width to keep the header and data aligned.
    // In a narrow window stack the chart above the table before job names
    // lose the room beside their icons.
    readonly property int jobColumnWidth: 150
    readonly property int roleColumnWidth: 120
    readonly property int rateColumnWidth: 58
    readonly property int durationColumnWidth: 68
    readonly property int tableColumnSpacing: 10
    readonly property int chartWidth: 320
    readonly property int tableBaseWidth: 32 + 5 * tableColumnSpacing + jobColumnWidth + roleColumnWidth
                                          + joinedColumnWidth + rateColumnWidth + durationColumnWidth
    readonly property bool chartBesideTable: contentColumn.width >= chartWidth + 12 + tableBaseWidth + 48
    readonly property int runsColumnWidth: Math.max(48, Math.min(180,
        contentColumn.width - (chartBesideTable ? chartWidth + 12 : 0) - tableBaseWidth))

    readonly property int unknownCount: {
        const unknown = Theme.jobLabel(null, "未知")
        let count = 0
        for (let index = 0; index < rowsCache.length; ++index) {
            if ((Theme.jobName(rowsCache[index]) || unknown) === unknown)
                count += Number(rowsCache[index].attempt_count || 0)
        }
        return count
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

    function reloadRows() {
        rowsDirty = !pageActive
        if (rowsDirty)
            return
        maxAttempts = Runtime.app.jobs.maxAttemptCount
        const unknown = Theme.jobLabel(null, "未知")
        rowsCache = Runtime.app.jobs.topRows(0).filter(row => Number(row.attempt_count || 0) !== 0
            || (Theme.jobName(row) || unknown) !== unknown)
        rolesCache = Runtime.app.jobs.roleBreakdown().filter(row => row.role_group !== "未知"
            || Number(row.attempt_count || 0) !== 0)
    }

    // The role ring and its legend (ShareDonut): the groups in the model's
    // order, each in its palette colour with the game's role glyph. 未知 is the
    // neutral remainder.
    readonly property var roleItems: rolesCache.map(row => ({
        key: row.role_group,
        label: Theme.roleGroupName(row.role_group),
        color: Theme.token(row.color_token || "neutral500"),
        count: Number(row.attempt_count || 0),
        linkable: page.hasHistory(row),
        quiet: row.role_group === "未知",
        role: row.role_group
    }))

    function hasHistory(row) {
        const filter = row.history_filter
        return filter !== undefined && filter !== null && Object.keys(filter).length > 0
    }

    function showHistoryForRole(roleGroup) {
        for (const row of rolesCache) {
            if (row.role_group === roleGroup && hasHistory(row)) {
                Runtime.app.showHistoryForJobs(row.history_filter)
                return
            }
        }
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

    Connections {
        target: Runtime.app.jobs
        function onCountChanged() { page.reloadRows() }
    }

    // The table's bars rise one after another when the page is entered, within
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
        target: roleCard.pageHost
        enabled: roleCard.pageHost !== null
        function onEntered() { page.enterBars() }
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
                objectName: "jobsHeader"
                title: qsTr("职业统计")
                RecordRegionSelector {
                    id: regionPicker
                    objectName: "statisticsRegionFilter"
                    Layout.preferredWidth: 150
                    selection: Runtime.app.recordRegion
                    onRegionPicked: function(region) { Runtime.app.recordRegion = region }
                }
                subtitle: Runtime.app.jobs.loadError.length > 0
                          ? qsTr("读取失败")
                          : page.unknownCount !== 0 ? qsTr("未知职业 %1 次").arg(page.unknownCount) : ""
            }

            Text {
                objectName: "jobsLoadError"
                Layout.fillWidth: true
                visible: Runtime.app.jobs.loadError.length > 0
                text: qsTr("职业统计读取失败，下方没有统计结果：%1").arg(Runtime.app.jobs.loadError)
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                color: Theme.orangeText
                font.pixelSize: Theme.fs(13)
            }

            GridLayout {
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignTop
                columns: page.chartBesideTable ? 2 : 1
                columnSpacing: 12
                rowSpacing: 12

                // ------------------------------------------------ 职能占比 --
                Card {
                    id: roleCard
                    objectName: "jobsRoleCard"
                    Layout.preferredWidth: page.chartBesideTable ? page.chartWidth : contentColumn.width
                    Layout.fillWidth: !page.chartBesideTable
                    Layout.alignment: Qt.AlignTop
                    padding: 20
                    spacing: 12

                    Connections {
                        target: roleCard.pageHost
                        enabled: roleCard.pageHost !== null
                        function onEntered() { if (page.pageActive) donut.playEntrance() }
                    }

                    ShareDonutHead {
                        Layout.fillWidth: true
                        title: qsTr("职能占比")
                        hintVisible: donut.linkable
                    }

                    // The ring's colours are bound through roleItems, so a theme
                    // or a style switch rebuilds its segments (review OK-9).
                    ShareDonut {
                        id: donut
                        objectName: "jobsDonut"
                        Layout.fillWidth: true
                        stacked: page.chartBesideTable
                        title: qsTr("职能占比")
                        items: page.roleItems
                        caption: qsTr("导随次数")
                        emptyText: qsTr("还没有导随记录")
                        onActivated: function(key) { page.showHistoryForRole(key) }
                    }
                }

                // ---------------------------------------------------- 表格 --
                Card {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    Layout.minimumWidth: 0
                    padding: 0
                    spacing: 0

                    RowLayout {
                        id: jobHeadings
                        Layout.fillWidth: true
                        Layout.preferredHeight: 40
                        Layout.leftMargin: 16
                        Layout.rightMargin: 16
                        spacing: page.tableColumnSpacing

                        Text {
                            objectName: "jobsTableHeaderJob"
                            Layout.fillWidth: true
                            Layout.preferredWidth: page.jobColumnWidth
                            text: qsTr("职业")
                            // workbench `.table th`: t6, regular, text-3.
                            color: Theme.eorzea ? Theme.gold : Theme.textMuted
                            font.pixelSize: Theme.fs(11)
                            font.weight: Theme.eorzea ? Font.Bold : Font.Normal
                            font.letterSpacing: Theme.eorzea ? 0.7 : 0
                        }

                        Text {
                            Layout.preferredWidth: page.roleColumnWidth
                            Layout.minimumWidth: page.roleColumnWidth
                            text: qsTr("职能")
                            color: Theme.eorzea ? Theme.gold : Theme.textMuted
                            font.pixelSize: Theme.fs(11)
                            font.weight: Theme.eorzea ? Font.Bold : Font.Normal
                            font.letterSpacing: Theme.eorzea ? 0.7 : 0
                        }

                        Text {
                            objectName: "jobsTableHeaderRuns"
                            Layout.preferredWidth: page.runsColumnWidth
                            Layout.minimumWidth: page.runsColumnWidth
                            text: qsTr("次数")
                            color: Theme.eorzea ? Theme.gold : Theme.textMuted
                            font.pixelSize: Theme.fs(11)
                            font.weight: Theme.eorzea ? Font.Bold : Font.Normal
                            font.letterSpacing: Theme.eorzea ? 0.7 : 0
                        }

                        Text {
                            objectName: "jobsTableHeaderJoined"
                            Layout.preferredWidth: page.joinedColumnWidth
                            Layout.minimumWidth: page.joinedColumnWidth
                            text: qsTr("中途加入")
                            color: Theme.eorzea ? Theme.gold : Theme.textMuted
                            font.pixelSize: Theme.fs(11)
                            font.weight: Theme.eorzea ? Font.Bold : Font.Normal
                            font.letterSpacing: Theme.eorzea ? 0.7 : 0
                            horizontalAlignment: Text.AlignRight
                        }

                        Text {
                            Layout.preferredWidth: page.rateColumnWidth
                            Layout.minimumWidth: page.rateColumnWidth
                            text: qsTr("完成率")
                            color: Theme.eorzea ? Theme.gold : Theme.textMuted
                            font.pixelSize: Theme.fs(11)
                            font.weight: Theme.eorzea ? Font.Bold : Font.Normal
                            font.letterSpacing: Theme.eorzea ? 0.7 : 0
                            horizontalAlignment: Text.AlignRight
                        }

                        Text {
                            Layout.preferredWidth: page.durationColumnWidth
                            Layout.minimumWidth: page.durationColumnWidth
                            text: qsTr("平均耗时")
                            color: Theme.eorzea ? Theme.gold : Theme.textMuted
                            font.pixelSize: Theme.fs(11)
                            font.weight: Theme.eorzea ? Font.Bold : Font.Normal
                            font.letterSpacing: Theme.eorzea ? 0.7 : 0
                            horizontalAlignment: Text.AlignRight
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 1
                        color: Theme.eorzea ? Theme.gold3 : Theme.border
                    }

                    Repeater {
                        objectName: "jobsTableRows"
                        model: page.rowsCache

                        delegate: ActionRow {
                            id: jobRow
                            required property var modelData
                            required property int index
                            objectName: "jobsTableRow" + index
                            Layout.fillWidth: true
                            Layout.preferredHeight: Math.max(58, contentItem.implicitHeight + 12)
                            viewport: scroll
                            horizontalPadding: 16
                            text: Theme.jobName(modelData) || qsTr("未知")
                            onClicked: Runtime.app.showHistoryForJob(modelData.job_id)
                            contentItem: RowLayout {
                                spacing: page.tableColumnSpacing

                                RowLayout {
                                    objectName: "jobRowJob"
                                    Layout.fillWidth: true
                                    Layout.preferredWidth: page.jobColumnWidth
                                    spacing: 8

                                    JobIcon {
                                        jobId: jobRow.modelData.job_id
                                        size: 26
                                    }

                                    Text {
                                        Layout.fillWidth: true
                                        text: jobRow.text
                                        textFormat: Text.PlainText
                                        color: Theme.textPrimary
                                        font.pixelSize: Theme.fs(12)
                                        font.bold: true
                                        wrapMode: Text.Wrap
                                    }
                                }

                                RoleIcon {
                                    objectName: "jobRowRole"
                                    // RoleIcon is a layout and would fill by default, unlike the header Text.
                                    Layout.fillWidth: false
                                    Layout.preferredWidth: page.roleColumnWidth
                                    Layout.minimumWidth: page.roleColumnWidth
                                    // The fine-grained group of the legend
                                    // (坦克 / 治疗 / 近战 / 远程物理 / 魔法 /
                                    // 未知), never the coarse DPS bucket.
                                    role: jobRow.modelData.role_group || "未知"
                                    size: 20
                                    showLabel: true
                                    labelPixelSize: 11
                                }

                                RowLayout {
                                    objectName: "jobRowRuns"
                                    // A nested layout fills by default, unlike the header Text above it.
                                    Layout.fillWidth: false
                                    Layout.preferredWidth: page.runsColumnWidth
                                    Layout.minimumWidth: page.runsColumnWidth
                                    spacing: 8

                                    StatBar {
                                        id: jobBar
                                        objectName: "jobAttemptBar"
                                        Layout.fillWidth: true
                                        Layout.preferredHeight: 8
                                        opacity: jobRow.hovered ? 1.0 : 0.92
                                        // The bars fill one after another, top row first.
                                        growsIn: page.barsEntering
                                        delay: jobBar.staggered(jobRow.index, page.rowsCache.length)
                                        ratio: Number(jobRow.modelData.attempt_count || 0)
                                               / page.maxAttempts
                                        Connections {
                                            target: page
                                            function onBarsEnter() { jobBar.grow() }
                                        }
                                    }

                                    Text {
                                        Layout.preferredWidth: 28
                                        textFormat: Text.PlainText
                                        text: String(jobRow.modelData.attempt_count || 0)
                                        color: Theme.textPrimary
                                        font.pixelSize: Theme.fs(12)
                                        font.weight: Theme.figureWeight(true)
                                        font.family: Theme.figureFamily
                                        font.features: ({ "tnum": 1 })
                                        horizontalAlignment: Text.AlignRight
                                    }
                                }

                                // 中途加入 (docs/statistics-definitions.md §12.2); an
                                // older Collector sends no such field, which reads
                                // as 0 like a job that never joined late.
                                Text {
                                    objectName: "jobRowJoinedInProgress"
                                    Layout.preferredWidth: page.joinedColumnWidth
                                    Layout.minimumWidth: page.joinedColumnWidth
                                    textFormat: Text.PlainText
                                    text: String(jobRow.modelData.joined_in_progress_count || 0)
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.fs(12)
                                    horizontalAlignment: Text.AlignRight
                                    font.family: Theme.figureFamily
                                    font.weight: Theme.figureWeight(false)
                                    font.features: ({ "tnum": 1 })
                                }

                                Text {
                                    Layout.preferredWidth: page.rateColumnWidth
                                    Layout.minimumWidth: page.rateColumnWidth
                                    textFormat: Text.PlainText
                                    text: Runtime.fmt.percent(jobRow.modelData.completion_rate)
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.fs(12)
                                    horizontalAlignment: Text.AlignRight
                                    font.family: Theme.figureFamily
                                    font.weight: Theme.figureWeight(false)
                                    font.features: ({ "tnum": 1 })
                                }

                                Text {
                                    Layout.preferredWidth: page.durationColumnWidth
                                    Layout.minimumWidth: page.durationColumnWidth
                                    textFormat: Text.PlainText
                                    text: Runtime.fmt.duration(jobRow.modelData.avg_duration_ms)
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.fs(12)
                                    font.family: Theme.figureFamily
                                    font.weight: Theme.figureWeight(false)
                                    font.features: ({ "tnum": 1 })
                                    horizontalAlignment: Text.AlignRight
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
