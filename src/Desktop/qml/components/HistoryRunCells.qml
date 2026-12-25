import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// The cells of one history row (docs/ui-design.md §4.2), shared by the table on
// screen and the image of a page (HistorySharePage), so the two cannot drift
// apart. The image has no controls: no checkbox, and no 有笔记 disclosure.
Item {
    id: cells

    required property var run
    /// HistoryPage.columnLayout.
    required property var layout
    /// HistoryPage: dateLabel, characterLabel, runMarks and isChecked.
    required property var host
    property bool interactive: true
    property bool reflectionExpanded: false
    readonly property bool hasReflection: !!(cells.run.reflection && cells.run.reflection.text)
    /// x of the first column: the checkbox's 32 px, which the image leaves out.
    readonly property real origin: interactive ? 32 : 0
    readonly property alias reflectionToggle: reflectionToggle
    signal reflectionToggled(bool expanded)

    // Measure the wrapped contents, not the cells anchored to this row.
    // The marks and disclosure share a column and stack vertically.
    implicitHeight: {
        let tallest = 0
        for (const cell of children) {
            if (!(cell instanceof HistoryCell) || cell.width <= 0)
                continue
            let needed = 0
            for (const item of cell.children) {
                // Effective visibility also changes when the page is hidden.
                // Only these two children have conditional content in a shown column.
                if ((item === marksText && !marksText.text.length)
                        || (item === reflectionToggle && !(cells.interactive && cells.hasReflection)))
                    continue
                needed += item.implicitHeight
            }
            tallest = Math.max(tallest, needed)
        }
        return Math.max(host.rowHeight, Math.ceil(tallest) + 6)
    }

    RunSelectionBox {
        objectName: "historyRunCheck_" + cells.run.run_id
        visible: cells.interactive
        x: 0
        width: 32
        anchors.verticalCenter: parent.verticalCenter
        checked: cells.host.isChecked(cells.run.run_id)
        runs: Runtime.app.runs
        busy: Runtime.app.historyBatchRunning || (!checked && !Runtime.app.historyMigrationReady)
        Accessible.name: qsTr("勾选记录 %1 %2").arg(Theme.dutyName(cells.run) || qsTr("未知副本"),
                                                cells.host.dateLabel(cells.run))
        onClicked: Runtime.app.setHistoryRunChecked(cells.run, checked)
    }

    HistoryCell {
        columnKey: "date"
        layout: cells.layout
        origin: cells.origin
        Text {
            anchors.fill: parent
            textFormat: Text.PlainText
            text: cells.host.dateLabel(cells.run)
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.Wrap
            color: Theme.textPrimary
            font.pixelSize: Theme.fs(12)
            font.weight: Theme.figureWeight(true)
            font.family: Theme.figureFamily
            font.features: ({ "tnum": 1 })
        }
    }
    HistoryCell {
        columnKey: "entered"
        layout: cells.layout
        origin: cells.origin
        Text {
            anchors.fill: parent
            textFormat: Text.PlainText
            text: Runtime.fmt.localTime(cells.run.entered_at_utc)
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.Wrap
            color: Theme.textPrimary
            font.pixelSize: Theme.fs(12)
            font.family: Theme.figureFamily
            font.weight: Theme.figureWeight(false)
            font.features: ({ "tnum": 1 })
        }
    }
    HistoryCell {
        columnKey: "ended"
        layout: cells.layout
        origin: cells.origin
        Text {
            anchors.fill: parent
            textFormat: Text.PlainText
            text: Runtime.fmt.localTime(cells.run.ended_at_utc)
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.Wrap
            color: Theme.textPrimary
            font.pixelSize: Theme.fs(12)
            font.family: Theme.figureFamily
            font.weight: Theme.figureWeight(false)
            font.features: ({ "tnum": 1 })
        }
    }

    HistoryCell {
        columnKey: "duty"
        layout: cells.layout
        origin: cells.origin
        RowLayout {
            anchors.fill: parent
            spacing: 7

            CategoryIcon {
                category: cells.run.duty_category || ""
                size: 22
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 0
                Text {
                    Layout.fillWidth: true
                    text: Theme.dutyName(cells.run) || qsTr("未知副本")
                    textFormat: Text.PlainText
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fs(12)
                    font.bold: true
                    wrapMode: Text.Wrap
                }
                Text {
                    Layout.fillWidth: true
                    text: cells.run.duty_expansion
                          ? qsTr("%1 · %2级").arg(Theme.expansionName(cells.run.duty_expansion),
                                                 cells.run.duty_level || 0)
                          : Runtime.fmt.dash()
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(11)
                    font.family: Theme.figureFamily
                    font.weight: Theme.figureWeight(false)
                    font.features: ({ "tnum": 1 })
                    wrapMode: Text.Wrap
                }
            }
        }
    }

    HistoryCell {
        columnKey: "category"
        layout: cells.layout
        origin: cells.origin
        Text {
            anchors.fill: parent
            text: Theme.categoryName(cells.run.duty_category) || qsTr("未识别")
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            color: Theme.textSecondary
            font.pixelSize: Theme.fs(12)
            wrapMode: Text.Wrap
        }
    }

    HistoryCell {
        id: jobCell
        columnKey: "job"
        layout: cells.layout
        origin: cells.origin

        // No room for the role glyph at the default 112 px,
        // so the role only shows up on hover.
        HoverHandler { id: jobHover }
        AppToolTip {
            id: jobTip
            visible: jobHover.hovered
            text: (Theme.jobName(cells.run) || qsTr("未知")) + " · "
                  + Theme.roleGroupName(Runtime.jobs.roleGroup(cells.run.job_id))
        }

        RowLayout {
            anchors.centerIn: parent
            width: Math.min(implicitWidth, parent.width)
            spacing: 7

            JobIcon { jobId: cells.run.job_id; size: 22 }
            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: Theme.jobName(cells.run) || qsTr("未知")
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.pixelSize: Theme.fs(12)
                wrapMode: Text.Wrap
            }
        }
    }

    HistoryCell {
        columnKey: "result"
        layout: cells.layout
        origin: cells.origin
        Tag {
            anchors.centerIn: parent
            maxWidth: parent.width
            wrapText: true
            text: Theme.live(Runtime.fmt.runResultLabel(cells.run))
            variant: Runtime.fmt.runInProgress(cells.run)
                     ? "outline" : Runtime.fmt.resultTagVariant(cells.run.result || "UNKNOWN")
        }
    }

    HistoryCell {
        columnKey: "duration"
        layout: cells.layout
        origin: cells.origin
        Text {
            anchors.fill: parent
            textFormat: Text.PlainText
            text: Runtime.fmt.duration(cells.run.duration_ms)
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.Wrap
            color: Theme.textPrimary
            font.pixelSize: Theme.fs(12)
            font.family: Theme.figureFamily
            font.weight: Theme.figureWeight(false)
            font.features: ({ "tnum": 1 })
        }
    }
    HistoryCell {
        columnKey: "source"
        layout: cells.layout
        origin: cells.origin
        Text {
            anchors.fill: parent
            textFormat: Text.PlainText
            text: Theme.live(Runtime.fmt.sourceLabel(cells.run.source || "AUTO_NETWORK"))
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            color: Theme.textSecondary
            font.pixelSize: Theme.fs(12)
            wrapMode: Text.Wrap
        }
    }
    HistoryCell {
        columnKey: "character"
        layout: cells.layout
        origin: cells.origin
        Text {
            objectName: "historyCharacterCell"
            anchors.fill: parent
            textFormat: Text.PlainText
            text: cells.host.characterLabel(cells.run)
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            color: cells.run.profile_id === null ? Theme.orangeText : Theme.textSecondary
            font.pixelSize: Theme.fs(12)
            wrapMode: Text.Wrap
        }
    }
    HistoryCell {
        columnKey: "marks"
        layout: cells.layout
        origin: cells.origin
        Text {
            id: marksText
            objectName: "historyMarksCell"
            readonly property var marks: cells.host.runMarks(cells.run)
            anchors.left: parent.left
            anchors.right: parent.right
            height: reflectionToggle.visible ? parent.height - reflectionToggle.height : parent.height
            visible: text.length > 0
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            textFormat: Text.PlainText
            text: marks.map(function(mark) { return mark.label }).join(" · ")
            color: Theme.orangeText
            font.pixelSize: Theme.fs(11)
            wrapMode: Text.Wrap
            HoverHandler { id: marksHover }
            AppToolTip {
                objectName: "historyMarksTip"
                visible: marksHover.hovered && marksText.marks.length > 0
                text: marksText.marks.map(function(mark) {
                    return mark.label + qsTr("：") + mark.tip
                }).join("\n")
            }
        }

        AppButton {
            id: reflectionToggle
            objectName: "historyReflectionToggle_" + cells.run.run_id
            visible: cells.interactive && cells.hasReflection
            anchors.horizontalCenter: parent.horizontalCenter
            y: marksText.visible ? marksText.height : Math.round((parent.height - height) / 2)
            width: Math.min(parent.width, implicitWidth)
            height: implicitHeight
            compact: true
            wrapLabel: true
            implicitHeight: Math.max(24, contentItem.implicitHeight + 4)
            variant: "ghost"
            checkable: true
            checked: cells.reflectionExpanded
            onClicked: cells.reflectionToggled(checked)
            text: qsTr("有笔记")
            // One chevron turned down while open (AppButton animates the turn).
            trailingIconName: "chevron-right"
            trailingIconRotation: checked ? 90 : 0
            tip: checked ? qsTr("收起心得") : qsTr("展开心得")
            Accessible.name: tip
            Accessible.description: Theme.dutyName(cells.run)
        }
    }
}
