pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// 迷你条: the goal progress on one line (crest, figure, bar, percentage) and,
// during a run, the duty and its time, then one optional pinned macro. The bar is the
// drag handle. The prototype's 2 px pace line along the bottom edge is not
// drawn (owner, 2026-10-28): the time against the average stays in the full
// float's 副本用时 module.
Item {
    id: root

    required property var ov
    required property var controller
    required property var community
    required property var pinnedItems
    required property var reminders
    required property string reminderStage
    onReminderStageChanged: reminderViewport.rewind()
    readonly property string pinSequence: pinnedItems.map(entry => entry.row.content.id).join("/")
    property int pinIndex: 0
    onPinSequenceChanged: pinIndex = 0
    readonly property var macro: pinnedItems[pinIndex]?.row.content ?? null
    readonly property string copyKey: macro ? macro.id + "macro" : ""
    readonly property string copyError: macro && community?.copyFailure?.key === copyKey
        ? community.copyFailure.message : ""
    property bool movingEnabled: true
    property bool secondaryActionsEnabled: true
    readonly property bool compactProgress: width < 270
    signal lockRequested()
    signal expandRequested()
    signal moveRequested()

    component MacroStep: AppButton {
        visible: !root.controller.locked && root.pinnedItems.length > 1
        compact: true
        variant: "ghost"
        implicitWidth: 24
        Accessible.name: tip
    }

    implicitHeight: column.implicitHeight + 6 + 6

    MouseArea {
        anchors.fill: parent
        enabled: !root.controller.locked && root.movingEnabled
        cursorShape: root.controller.locked ? Qt.ArrowCursor : Qt.SizeAllCursor
        onPressed: root.moveRequested()
    }

    ColumnLayout {
        id: column
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 6
        anchors.rightMargin: 3
        anchors.topMargin: 6
        spacing: 0

        RowLayout {
            objectName: "floatingMiniProgress"
            Layout.fillWidth: true
            Layout.preferredHeight: 24
            spacing: root.compactProgress ? 2 : 4

            Item {
                Layout.preferredWidth: 16
                Layout.preferredHeight: 16
                Layout.alignment: Qt.AlignVCenter
                OverlayIcon { anchors.fill: parent; name: "crest"; color: root.ov.accent; size: 16 }
                // `.mb-badge`: how many records wait; click to open them.
                OverlayPendingButton {
                    id: pendingBadge
                    objectName: "floatingMiniPendingBadge"
                    ov: root.ov
                    tipClearOf: root
                    visible: root.ov.pendingCount > 0
                    enabled: root.secondaryActionsEnabled
                    // Keep the original 3 px hit slop all around the 13 px badge.
                    x: parent.width - width + 10
                    y: -9
                    width: Math.max(13, badge.implicitWidth + 6) + 6
                    height: 19
                    background: Item {
                        Rectangle {
                            anchors.fill: parent
                            anchors.margins: 3
                            radius: 6.5
                            color: root.ov.warn
                            border.width: 1.5
                            border.color: Theme.surface
                        }
                    }
                    contentItem: Item {
                        RollingNumber {
                            id: badge
                            anchors.centerIn: parent
                            text: String(root.ov.pendingCount)
                            color: Theme.badgeForeground
                            font.pixelSize: 9
                            font.weight: Font.ExtraBold
                        }
                    }
                    HoverHandler { cursorShape: Qt.PointingHandCursor }
                }
            }
            RollingNumber {
                objectName: "floatingMiniCount"
                Layout.leftMargin: 3
                Layout.alignment: Qt.AlignBottom
                text: root.ov.progressKnown
                      ? (root.compactProgress ? "" : root.ov.primaryRegion + " ") + String(root.ov.progress)
                      : Runtime.fmt.dash()
                color: root.ov.figure
                font.family: Theme.numFamily
                font.pixelSize: Theme.fs(16)
                font.weight: Theme.eorzea ? Font.Bold : Font.DemiBold
                font.features: ({ "tnum": 1 })
            }
            RollingNumber {
                Layout.alignment: Qt.AlignBottom
                Layout.bottomMargin: 2
                text: "/" + root.ov.goal
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(11)
                font.family: Theme.figureFamily
                font.features: ({ "tnum": 1 })
            }
            OverlayPlusPill { visible: root.ov.plus > 0 && root.width >= 300; count: root.ov.plus; tone: root.ov.ok; Layout.alignment: Qt.AlignVCenter }
            OverlayBar {
                Layout.fillWidth: true
                Layout.minimumWidth: root.compactProgress ? 6 : 12
                Layout.alignment: Qt.AlignVCenter
                implicitHeight: 6
                ratio: root.ov.progressKnown ? root.ov.progressRatio : 0
                fillColor: root.ov.barFill
            }
            RollingNumber {
                Layout.alignment: Qt.AlignVCenter
                text: root.ov.progressKnown ? Runtime.fmt.percent(root.ov.progressRatio, 0) : ""
                color: Theme.textPrimary
                font.pixelSize: Theme.fs(11.5)
                font.weight: Font.Bold
                font.family: Theme.figureFamily
                font.features: ({ "tnum": 1 })
            }
            RowLayout {
                objectName: "floatingMiniActions"
                visible: !root.controller.locked
                spacing: root.compactProgress ? 2 : 4
                OverlayIconButton {
                    objectName: "floatingExpandButton"
                    iconName: "to-full"
                    tipClearOf: root
                    tip: qsTr("展开完整浮窗")
                    onClicked: root.expandRequested()
                }
                OverlayGuideButton {
                    enabled: root.secondaryActionsEnabled && action.enabled
                    tipClearOf: root
                }
                OverlayIconButton { objectName: "floatingLockButton"; enabled: root.secondaryActionsEnabled; iconName: "lock"; tipClearOf: root; tip: qsTr("锁定位置和大小，鼠标穿透；在主窗口或托盘解锁"); onClicked: root.lockRequested() }
                // The buttons sit inside the progress row: while the pointer rests
                // on one of them its own tip speaks, not the row's.
                HoverHandler { id: buttonsHover }
            }
            HoverHandler { id: progressHover }
            OverlayToolTip {
                objectName: "floatingMiniProgressTip"
                clearOf: root
                visible: progressHover.hovered && !buttonsHover.hovered && !pendingBadge.hovered && root.ov.progressKnown
                text: root.ov.progressTip
            }
        }

        Rectangle {
            visible: root.ov.inRun
            Layout.fillWidth: true
            Layout.topMargin: 6
            implicitHeight: 1
            color: Theme.border
        }

        RowLayout {
            objectName: "floatingMiniRun"
            visible: root.ov.inRun
            Layout.fillWidth: true
            Layout.topMargin: 6
            Layout.preferredHeight: 28
            Layout.rightMargin: 4
            spacing: 6

            OverlayRunRow {
                Layout.fillWidth: true
                ov: root.ov
                run: root.ov.run
                compact: true
                categoryArt: true
                nameSize: 12.5
                name: root.ov.matched ? qsTr("已匹配") : root.ov.runName
                status: root.ov.matched ? "" : root.ov.entered ? "live"
                      : root.ov.completed ? "done" : root.ov.ended ? "ended" : ""
            }
            Text {
                visible: root.ov.deltaText.length > 0
                textFormat: Text.PlainText
                text: root.ov.deltaText
                color: root.ov.underAverage ? root.ov.ok : root.ov.warn
                font.pixelSize: Theme.fs(11)
                font.weight: Font.ExtraBold
                font.family: Theme.figureFamily
                font.features: ({ "tnum": 1 })
            }
            Text {
                objectName: "floatingMiniElapsed"
                textFormat: Text.PlainText
                text: root.ov.elapsedText
                color: root.ov.completed ? root.ov.ok : root.ov.matched ? root.ov.accent
                     : root.ov.ended ? Theme.textSecondary : Theme.textPrimary
                font.family: Theme.numFamily
                font.pixelSize: Theme.fs(15)
                font.weight: Theme.eorzea ? Font.Bold : Font.DemiBold
                font.features: ({ "tnum": 1 })
            }
            HoverHandler { id: runHover }
            OverlayToolTip { clearOf: root; visible: runHover.hovered; text: root.ov.runTip + "\n" + root.ov.timeTip }
        }

        // Move by whole lines, so neither the first nor the last line is cut in half.
        Item {
            id: reminderViewport
            objectName: "floatingMiniReminders"
            visible: root.reminders.length > 0
            Layout.fillWidth: true
            Layout.rightMargin: 4
            Layout.topMargin: 4
            implicitHeight: Math.min(2, reminderBody.lineCount) * reminderBody.lineHeight
            clip: true
            property int firstLine: 0
            function rewind() {
                firstLine = 0
                if (advance.running) advance.restart()
            }

            Text {
                id: reminderBody
                objectName: "floatingMiniReminderText"
                width: parent.width
                font.pixelSize: Theme.fs(12)
                lineHeightMode: Text.FixedHeight
                lineHeight: Math.ceil(Theme.fs(20))
                wrapMode: Text.Wrap
                color: Theme.textPrimary
                // reminderText escapes each player's text before inserting local status icons.
                text: root.reminders.map(note => // markup: escaped reminders and local status icons
                    root.community.reminderText(note, note.body, font.pixelSize, true, true)).join("<br>")
                textFormat: Text.StyledText
                onTextChanged: reminderViewport.rewind()
                onWidthChanged: reminderViewport.rewind()
                y: -reminderViewport.firstLine * lineHeight
                Behavior on y {
                    enabled: Theme.motion && reminderViewport.firstLine > 0
                    NumberAnimation { duration: Theme.motionSlow; easing.type: Easing.InOutSine }
                }
            }
            HoverHandler { id: reminderHover; enabled: !root.controller.locked }
            Timer {
                id: advance
                interval: 4000
                repeat: true
                running: reminderViewport.visible && root.Window.window?.visible === true
                    && reminderBody.lineCount > 2 && (!reminderHover.hovered || root.controller.locked)
                onTriggered: {
                    const next = reminderViewport.firstLine + 2
                    reminderViewport.firstLine = next < reminderBody.lineCount ? next : 0
                }
            }
        }

        RowLayout {
            visible: !!root.macro
            enabled: !root.controller.locked && root.secondaryActionsEnabled
            Layout.fillWidth: true
            Layout.rightMargin: 4
            Layout.topMargin: 4
            spacing: 4

            MacroStep {
                objectName: "floatingMiniMacroPrevious"
                enabled: root.pinIndex > 0
                iconName: "chevron-left"
                tip: qsTr("上一个置顶宏")
                onClicked: --root.pinIndex
            }
            Text {
                objectName: "floatingMiniMacroTitle"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: root.macro ? root.macro.title : ""
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: Theme.textPrimary
                font.pixelSize: Theme.fs(12)
                font.weight: Font.DemiBold
                ElideTip { floating: true }
            }
            MacroStep {
                objectName: "floatingMiniMacroNext"
                enabled: root.pinIndex + 1 < root.pinnedItems.length
                iconName: "chevron-right"
                tip: qsTr("下一个置顶宏")
                onClicked: ++root.pinIndex
            }
            AppButton {
                objectName: "floatingMiniMacroCopy"
                readonly property bool copied: !!root.macro && root.community?.copiedKey === root.copyKey
                variant: enabled ? "secondary" : "ghost"
                compact: true
                text: copied ? qsTr("已复制") : qsTr("复制")
                iconName: copied ? "check" : "copy"
                // A phase change can replace the selected macro between press and release.
                property string pressedKey: ""
                onPressed: pressedKey = root.copyKey
                onClicked: if (root.macro && pressedKey === root.copyKey)
                    root.community.copyLocalMacro(root.macro.id)
            }
        }
        Text {
            objectName: "floatingMiniMacroError"
            visible: root.copyError.length > 0
            Layout.fillWidth: true
            text: root.copyError
            textFormat: Text.PlainText
            color: Theme.red
            font.pixelSize: Theme.fs(11)
            elide: Text.ElideRight
            ElideTip { floating: true }
        }
    }
}
