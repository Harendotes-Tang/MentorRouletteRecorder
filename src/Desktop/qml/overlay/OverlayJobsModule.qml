pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// 每个职业保留自己的次数，柱色沿用该职业的职能配色。最多列出次数最多的 6 个职业，其余合成
// 一列「其余 N 个职业」，次数相加：职业多的导随者也不会让这个模块把后面的模块（提醒与宏）
// 挤出锁定后无法滚动的浮窗（audit 2026-12-06, L3-3）。
ColumnLayout {
    id: root
    objectName: "floatingJobStatistics"

    required property var ov
    readonly property var stats: ov.controller.jobs
    readonly property bool ready: ov.controller.statisticsConnected && !stats.loading && stats.loadError.length === 0
    /// Jobs listed one by one, most attempts first; the rest share one folded column.
    readonly property int shownJobs: 6
    // The float lives on while it is hidden or minimised: the bars glide only while someone
    // can see them, and otherwise stand at their new height at once (as OverlayBar).
    readonly property bool feedbackVisible: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    property var columns: []
    spacing: 0

    function reload() {
        if (!ready) { columns = []; return }
        const total = Number(stats.totalAttemptCount || 0)
        const played = stats.topRows(0)
            .filter(function(row) { return Number(row.attempt_count || 0) > 0 })
        const shown = played.slice(0, root.shownJobs).map(function(row) {
            const count = Number(row.attempt_count)
            return Object.assign({}, row, { count: count, share: count / total })
        })
        const rest = played.slice(root.shownJobs)
        if (rest.length > 0) {
            const count = rest.reduce(function(sum, row) { return sum + Number(row.attempt_count) }, 0)
            shown.push({ folded: true, jobs: rest.length, job_id: null, role_group: "",
                         count: count, share: count / total })
        }
        columns = shown
    }
    Component.onCompleted: reload()
    onReadyChanged: reload()
    Connections {
        target: root.stats
        function onCountChanged() { root.reload() }
    }

    readonly property int maxCount: {
        let max = 1
        for (let i = 0; i < columns.length; ++i) max = Math.max(max, columns[i].count)
        return max
    }

    OverlayModuleLabel {
        ov: root.ov
        text: qsTranslate("mr::StatisticsOverlayController", "职业统计")
        Layout.bottomMargin: 5
    }

    Flow {
        objectName: "floatingJobState"
        Layout.fillWidth: true
        spacing: 6
        Repeater {
            model: root.columns
            delegate: ColumnLayout {
                id: column
                required property var modelData
                readonly property bool folded: modelData.folded === true
                readonly property color tone: folded ? Theme.token("neutral500")
                                                     : Theme.token(Runtime.jobs.tokenForRoleGroup(modelData.role_group))
                readonly property string jobName: folded ? qsTr("其余 %1 个职业").arg(modelData.jobs)
                                                         : Theme.jobName(modelData) || qsTr("未知")
                // The folded column is as wide as its name, which it always shows: a locked
                // float takes no hover, so a tooltip cannot say what it holds.
                width: Math.max(52, attemptCount.implicitWidth + 4, folded ? jobLabel.implicitWidth + 4 : 0)
                spacing: 3
                Text {
                    id: attemptCount
                    Layout.alignment: Qt.AlignHCenter
                    textFormat: Text.PlainText
                    text: String(column.modelData.count)
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fs(11.5)
                    font.weight: Font.Bold
                    font.family: Theme.figureFamily
                    font.features: ({ "tnum": 1 })
                }
                Rectangle {
                    objectName: "floatingRoleBarTrack"
                    Layout.alignment: Qt.AlignHCenter
                    Layout.preferredWidth: 24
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
                    visible: !column.folded
                    Layout.alignment: Qt.AlignHCenter
                    Layout.preferredWidth: size
                    Layout.preferredHeight: size
                    jobId: column.modelData.job_id
                    size: 20
                }
                Text {
                    id: jobLabel
                    objectName: column.folded ? "floatingJobsFolded" : ""
                    Layout.fillWidth: true
                    visible: column.folded || root.ov.labels || Runtime.jobs.abbreviation(column.modelData.job_id) === "?"
                    textFormat: Text.PlainText
                    text: column.jobName
                    horizontalAlignment: Text.AlignHCenter
                    elide: Text.ElideRight
                    color: Theme.textSecondary
                    font.pixelSize: 10
                }
                HoverHandler { id: columnHover }
                OverlayToolTip {
                    visible: columnHover.hovered
                    text: qsTr("%1 · 尝试 %2 次（%3）").arg(column.jobName,
                                                       column.modelData.count,
                                                       Runtime.fmt.percent(column.modelData.share, 1))
                }
            }
        }
    }

    Text {
        objectName: "floatingJobMessage"
        visible: root.columns.length === 0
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
