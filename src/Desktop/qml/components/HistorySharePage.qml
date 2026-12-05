pragma ComponentBehavior: Bound

import QtQuick
import MentorRecorder 1.0

// One page of 历史记录 as an image: the columns and rows the table shows, the 心得
// that are open in full, and none of the controls. ReflectionShareController
// grabs it whole, however tall, so it is laid out at its full height and never
// inside the window.
Rectangle {
    id: sheet
    objectName: "historySharePage"

    /// HistoryPage: its column layout, catalog and row helpers.
    required property var host
    /// App.runs: the page of records on show.
    required property var runs
    /// Today in the 显示时区; the controller refreshes it before each capture.
    property string exportDate: Runtime.fmt.todayLocal().replace(/-/g, ".")
    /// Read by ReflectionShareController: nothing transparent to restore, and the file's name.
    readonly property bool opaquePaper: true
    readonly property string fileStem: qsTr("导随历史记录_%1_第%2页").arg(Runtime.fmt.todayLocal()).arg(runs.page)

    readonly property var layout: host.columnLayout
    readonly property int margin: 24
    readonly property real tableWidth: {
        let right = 0
        for (const key of sheet.layout.keys)
            right = Math.max(right, sheet.layout[key].x + sheet.layout[key].width)
        return right
    }

    width: Math.ceil(tableWidth) + margin * 2
    height: body.height + margin * 2
    color: Theme.surface

    Column {
        id: body
        x: sheet.margin
        y: sheet.margin
        width: sheet.width - sheet.margin * 2
        spacing: 0

        HeadingLabel {
            objectName: "historyShareTitle"
            width: parent.width
            text: qsTr("导随记录 · 历史记录")
            elide: Text.ElideRight
        }
        Text {
            objectName: "historyShareSummary"
            width: parent.width
            topPadding: 4
            bottomPadding: 12
            text: qsTr("第 %1 / %2 页 · 共 %3 条").arg(sheet.runs.page).arg(sheet.runs.pageCount).arg(sheet.runs.total)
            textFormat: Text.PlainText
            color: Theme.textSecondary
            font.pixelSize: Theme.fs(12)
            elide: Text.ElideRight
        }
        Rectangle { width: parent.width; height: 1; color: Theme.border }

        Item {
            width: parent.width
            height: 32
            Repeater {
                model: sheet.layout.keys
                HistoryCell {
                    id: title
                    required property string modelData
                    columnKey: modelData
                    layout: sheet.layout
                    origin: 0
                    Text {
                        anchors.fill: parent
                        anchors.leftMargin: 2
                        anchors.rightMargin: 2
                        text: (sheet.host.columnCatalog[title.columnKey] || ({ label: title.columnKey })).label
                        textFormat: Text.PlainText
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        color: Theme.eorzea ? Theme.gold : Theme.textMuted
                        font.pixelSize: Theme.fs(12)
                        font.weight: Theme.eorzea ? Font.Bold : Font.Normal
                        font.letterSpacing: Theme.eorzea ? 0.7 : 0
                        elide: Text.ElideRight
                    }
                }
            }
        }
        Rectangle { width: parent.width; height: 1; color: Theme.border }

        Repeater {
            model: sheet.runs
            Rectangle {
                id: record
                required property var run
                required property int index
                width: body.width
                height: recordContents.implicitHeight
                color: sheet.host.recordBackground(record.index)
                opacity: run.soft_deleted ? 0.45 : 1

                Column {
                    id: recordContents
                    width: parent.width

                    HistoryRunCells {
                        width: parent.width
                        height: sheet.host.rowHeight
                        run: record.run
                        layout: sheet.layout
                        host: sheet.host
                        interactive: false
                    }
                    Loader {
                        width: parent.width
                        active: sheet.host.reflectionShown(record.run)
                        sourceComponent: HistoryReflectionNote {
                            bodyName: "historyShareReflection_" + record.run.run_id
                            reflectionText: record.run.reflection.text
                            leftInset: 24
                        }
                    }
                    Rectangle { width: parent.width; height: 1; color: Theme.border }
                }
            }
        }

        Text {
            objectName: "historyShareFooter"
            width: parent.width
            topPadding: 16
            horizontalAlignment: Text.AlignHCenter
            text: qsTr("导出于 %1 · Powered by 导随记录器").arg(sheet.exportDate)
            textFormat: Text.PlainText
            color: Theme.textSecondary
            font.pixelSize: Theme.fs(12)
            elide: Text.ElideRight
        }
    }
}
