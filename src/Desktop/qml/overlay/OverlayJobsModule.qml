pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// 每个职业保留自己的次数，柱色沿用该职业的职能配色。
ColumnLayout {
    id: root
    objectName: "floatingJobStatistics"

    required property var ov
    readonly property var stats: ov.controller.jobs
    readonly property bool ready: ov.controller.statisticsConnected && !stats.loading && stats.loadError.length === 0
    property var columns: []
    spacing: 0

    function reload() {
        if (!ready) { columns = []; return }
        const total = Number(stats.totalAttemptCount || 0)
        columns = stats.topRows(0)
            .filter(function(row) { return Number(row.attempt_count || 0) > 0 })
            .map(function(row) {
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
                readonly property color tone: Theme.token(Runtime.jobs.tokenForRoleGroup(modelData.role_group))
                readonly property string jobName: Theme.jobName(modelData) || qsTr("未知")
                width: Math.max(52, attemptCount.implicitWidth + 4)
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
                        Behavior on fillRatio { NumberAnimation { duration: Theme.motion ? 400 : 0; easing.type: Easing.OutCubic } }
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
                    elide: Text.ElideRight
                    color: Theme.textSecondary
                    font.pixelSize: 10
                }
                HoverHandler { id: columnHover }
                OverlayToolTip {
                    visible: columnHover.hovered
                    text: qsTr("%1 · 尝试 %2 次（%3）").arg(column.jobName).arg(column.modelData.count)
                          .arg(Runtime.fmt.percent(column.modelData.share, 1))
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
