pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

ColumnLayout {
    id: content
    property int limit: 0
    property bool prominentHeader: false
    signal chosen()
    spacing: 10
    readonly property var recovery: typeof Runtime.app !== "undefined" && Runtime.app.recovery ? Runtime.app.recovery : null
    RollingNumber {
        objectName: "pendingWorkTitle"
        Layout.fillWidth: true
        text: qsTr("待处理 · %1").arg(content.recovery ? content.recovery.count : 0)
        color: content.prominentHeader ? Theme.textPrimary : Theme.textSecondary
        font.pixelSize: Theme.fs(content.prominentHeader ? 14 : 12)
        font.bold: content.prominentHeader
    }
    Text {
        id: pendingReading
        Layout.fillWidth: true
        visible: !!content.recovery && content.recovery.busy
        text: qsTr("正在读取待处理记录…")
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(12)
        // A turning ring leads the sentence while the list is read.
        leftPadding: pendingBusy.width + 6
        BusyMark {
            id: pendingBusy
            y: Math.round((pendingReading.font.pixelSize * 1.35 - height) / 2)
        }
    }
    Text {
        Layout.fillWidth: true
        visible: !!content.recovery && content.recovery.error.length > 0
        textFormat: Text.PlainText
        text: content.recovery ? content.recovery.error : ""
        wrapMode: Text.WordWrap
        color: Theme.red
        font.pixelSize: Theme.fs(12)
    }
    Repeater {
        model: content.recovery ? (content.limit > 0 ? content.recovery.items.slice(0, content.limit) : content.recovery.items) : []
        delegate: ColumnLayout {
            id: pendingRow
            required property var modelData
            Layout.fillWidth: true
            spacing: 3
            Text {
                Layout.fillWidth: true
                text: Theme.dutyName(pendingRow.modelData) || qsTr("未知副本")
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.pixelSize: Theme.fs(13)
                wrapMode: Text.WordWrap
            }
            Text {
                Layout.fillWidth: true
                text: [Theme.jobName(pendingRow.modelData) || qsTr("未知职业"),
                       Runtime.fmt.localDateTime(pendingRow.modelData.ended_at_utc || pendingRow.modelData.matched_at_utc)].join(" · ")
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(11)
            }
            RowLayout {
                Layout.fillWidth: true
                Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: [pendingRow.modelData.needsResult ? qsTr("待复核") : "",
                           pendingRow.modelData.needsReflection ? qsTr("待补笔记") : "",
                           pendingRow.modelData.hasDraft ? qsTr("有草稿") : ""].filter(function(t) { return t.length > 0 }).join(" · ")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(11)
                    wrapMode: Text.WordWrap
                }
                // A record that is gone, or could not be read, can always be taken
                // off the list. A kept draft is deleted with it, so that asks once
                // more (review I2-1).
                AppButton {
                    id: dismissButton
                    property bool confirming: false
                    objectName: "dismissPendingWork_" + (pendingRow.modelData.runId || pendingRow.modelData.run_id)
                    visible: pendingRow.modelData.recoveryUnavailable === true
                    text: confirming ? qsTr("确认移除（草稿一并删除）") : qsTr("移除提醒")
                    variant: "ghost"
                    compact: true
                    enabled: !content.recovery.busy
                    onClicked: {
                        if (pendingRow.modelData.hasDraft && !confirming) {
                            confirming = true
                            return
                        }
                        content.recovery.dismiss(pendingRow.modelData.runId || pendingRow.modelData.run_id)
                    }
                }
                AppButton {
                    objectName: "openPendingWork_" + (pendingRow.modelData.runId || pendingRow.modelData.run_id)
                    text: qsTr("继续处理")
                    compact: true
                    enabled: !content.recovery.busy
                    onClicked: {
                        const scope = content.recovery.databaseKey
                        const runId = pendingRow.modelData.runId || pendingRow.modelData.run_id
                        content.chosen()
                        Qt.callLater(function() {
                            if (scope === content.recovery.databaseKey)
                                content.recovery.requestOpen(runId)
                        })
                    }
                }
            }
        }
    }
    Text {
        Layout.fillWidth: true
        visible: !!content.recovery && !content.recovery.busy && content.recovery.count === 0
                 && content.recovery.error.length === 0
        text: qsTr("没有待处理的记录。关闭提醒不会丢失记录，之后可从这里继续。")
        color: Theme.textSecondary
        wrapMode: Text.WordWrap
        font.pixelSize: Theme.fs(12)
    }
    AppButton {
        objectName: "pendingWorkAllButton"
        visible: content.limit > 0 && !!content.recovery
                 && (content.recovery.count > content.limit || content.recovery.error.length > 0)
        text: qsTr("查看全部待处理")
        compact: true
        onClicked: content.recovery.requestInbox()
    }
}
