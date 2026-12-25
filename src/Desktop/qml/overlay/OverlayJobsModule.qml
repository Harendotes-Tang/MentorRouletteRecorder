pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// 在一排内按排本次数展示能完整放下的职业，柱色沿用各职业的职能配色。
ColumnLayout {
    id: root
    objectName: "floatingJobStatistics"

    required property var ov
    readonly property var stats: ov.controller.jobs
    readonly property bool ready: ov.controller.statisticsConnected && !stats.loading && stats.loadError.length === 0
    // The float lives on while it is hidden or minimised: the bars glide only while someone
    // can see them, and otherwise stand at their new height at once (as OverlayBar).
    readonly property bool feedbackVisible: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    property var rankedJobs: []
    readonly property int barWidth: 24
    readonly property int columnWidth: Math.max(ov.labels ? 42 : barWidth,
                                                Math.ceil(countMetrics.advanceWidth) + 4)
    readonly property int maxCount: stats.maxAttemptCount
    readonly property var columns: rankedJobs.slice(0,
        Math.floor((jobRow.width + jobRow.spacing) / (columnWidth + jobRow.spacing)))
    spacing: 0

    function reload() {
        if (!ready) {
            rankedJobs = []
            return
        }
        const total = Number(stats.totalAttemptCount || 0)
        const played = stats.topRows(0)
            .filter(function(row) { return Number(row.attempt_count || 0) > 0 })
        rankedJobs = played.map(function(row) {
            const count = Number(row.attempt_count)
            return Object.assign({}, row, { count: count, share: count / total })
        })
    }
    Component.onCompleted: reload()
    onReadyChanged: reload()
    Connections {
        target: root.stats
        function onCountChanged() { root.reload() }
    }

    TextMetrics {
        id: countMetrics
        text: String(root.maxCount)
        font.pixelSize: Theme.fs(11.5)
        font.weight: Font.Bold
        font.family: Theme.figureFamily
        font.features: ({ "tnum": 1 })
    }

    OverlayModuleLabel {
        ov: root.ov
        text: qsTranslate("mr::StatisticsOverlayController", "职业统计")
        Layout.bottomMargin: 5
    }

    Row {
        id: jobRow
        objectName: "floatingJobState"
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        spacing: 6
        Repeater {
            model: root.columns
            delegate: ColumnLayout {
                id: column
                objectName: "floatingJobColumn"
                required property var modelData
                readonly property color tone: Theme.token(Runtime.jobs.tokenForRoleGroup(modelData.role_group))
                readonly property string jobName: Theme.jobName(modelData) || qsTr("未知")
                width: root.columnWidth
                spacing: 3
                Text {
                    Layout.alignment: Qt.AlignHCenter
                    textFormat: Text.PlainText
                    text: String(column.modelData.count)
                    color: Theme.textPrimary
                    font: countMetrics.font
                }
                Rectangle {
                    objectName: "floatingRoleBarTrack"
                    Layout.alignment: Qt.AlignHCenter
                    Layout.preferredWidth: root.barWidth
                    Layout.preferredHeight: 36
                    radius: Theme.radiusXs
                    color: Qt.rgba(column.tone.r, column.tone.g, column.tone.b, 0.14)
                    clip: true
                    Rectangle {
                        objectName: "floatingRoleBarFill"
                        // Animate the normalized value; transient layout heights
                        // must not become a long-lived pixel-height animation.
                        property real fillRatio: Math.max(0, Math.min(1, column.modelData.count / root.maxCount))
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: Math.min(parent.height, Math.max(2, Math.round(parent.height * fillRatio)))
                        radius: parent.radius
                        color: column.tone
                        // Timed as every bar's (StatBar, TrendBars, OverlayBar).
                        Behavior on fillRatio {
                            enabled: Theme.motion && root.feedbackVisible
                            NumberAnimation { duration: Theme.motionTrendHeight; easing.type: Easing.OutCubic }
                        }
                    }
                }
                JobIcon {
                    objectName: "floatingJobIcon"
                    Layout.alignment: Qt.AlignHCenter
                    Layout.preferredWidth: size
                    Layout.preferredHeight: size
                    jobId: column.modelData.job_id
                    size: 20
                }
                Text {
                    Layout.fillWidth: true
                    visible: root.ov.labels || Runtime.jobs.abbreviation(column.modelData.job_id) === "?"
                    textFormat: Text.PlainText
                    text: column.jobName
                    horizontalAlignment: Text.AlignHCenter
                    Layout.minimumWidth: 0
                    wrapMode: Text.Wrap
                    color: Theme.textSecondary
                    font.pixelSize: 10
                }
                HoverHandler { id: columnHover }
                OverlayToolTip {
                    visible: columnHover.hovered
                    // %n: the count picks its plural form (review 2026-12-14, #39).
                    text: qsTr("%1 · 尝试 %n 次（%2）", "", column.modelData.count)
                        .arg(column.jobName, Runtime.fmt.percent(column.modelData.share, 1))
                }
            }
        }
    }

    Text {
        objectName: "floatingJobMessage"
        visible: root.rankedJobs.length === 0
        text: !root.ov.controller.statisticsConnected ? qsTr("后台服务未连接")
            : root.stats.loading ? qsTr("读取中…")
            : root.stats.loadError.length > 0 ? root.stats.loadError : qsTr("暂无统计")
        textFormat: Text.PlainText
        color: root.stats.loadError.length > 0 ? Theme.orangeText : Theme.textSecondary
        font.pixelSize: Theme.fs(12)
        wrapMode: Text.WordWrap
        Layout.fillWidth: true
        // A small turning ring leads 读取中… while the statistics are read.
        leftPadding: jobBusy.visible ? jobBusy.width + 5 : 0
        BusyMark {
            id: jobBusy
            width: 12
            height: 12
            y: Math.round((parent.font.pixelSize * 1.35 - height) / 2)
            visible: parent.visible && root.ov.controller.statisticsConnected && root.stats.loading
        }
    }
}
