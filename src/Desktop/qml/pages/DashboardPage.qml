pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0

ScrollView {
    id: page

    property Item captureStatus
    function tourSteps() {
        return [
            { target: captureStatus,
              title: qsTr("检查自动记录状态"),
              text: qsTr("出发前先看左下角。确认游戏运行、Npcap 就绪，再看捕获状态。无法自动记录时，打开「捕获诊断」查看原因。") },
            { target: regionPicker,
              title: qsTr("选择统计区服"),
              text: qsTr("先选区服。选「全部区服」可以合并查看统计，各区服的成就进度仍分开显示。") },
            { target: manualEntry,
              title: qsTr("补录遗漏的场次"),
              text: qsTr("漏记了一场？用「新增记录」补上副本、职业、结果和时间。保存前先到历史记录确认，避免重复。") },
            { get target() {
                  return achievementCards.count > 0 ? achievementCards.itemAt(0) : waitingCards.itemAt(0)
              },
              title: qsTr("核对成就进度"),
              text: qsTr("成就进度包含起始次数和之后计入的通关次数。修改起始次数时，别把已记录的通关再算一次。") },
            { target: metricsGrid,
              title: qsTr("查看整体表现"),
              text: qsTr("对照尝试次数、完成次数和通关率看整体表现。想查某一场的结果，打开「历史记录」。") }
        ]
    }

    property bool presentationActive: true
    objectName: "dashboardPage"
    readonly property alias communityDialog: dutyCommunityDialog

    DutyCommunityDialog {
        id: dutyCommunityDialog
        parent: Overlay.overlay
        run: Runtime.app.activeCommunityRun || ({})
    }
    // --mock-open-community: the dialog as a screenshot or a test wants it.
    readonly property string forceOpenCommunity: typeof Runtime.forceOpenCommunity !== "undefined"
                                                 ? Runtime.forceOpenCommunity : ""
    Timer {
        interval: 400
        running: page.forceOpenCommunity.length > 0
        onTriggered: {
            dutyCommunityDialog.openFor()
            if (page.forceOpenCommunity === "public" || page.forceOpenCommunity === "offline")
                dutyCommunityDialog.tab = "public"
            else if (page.forceOpenCommunity === "review") {
                dutyCommunityDialog.tab = "public"
                dutyCommunityDialog.openReview()
            } else if (page.forceOpenCommunity === "new")
                dutyCommunityDialog.editNew("macro", null)
            else if (page.forceOpenCommunity === "reminder") {
                // A reminder that names statuses, the shorthand 易伤 among them: its form shows
                // 插入状态 and the preview with the icons (screenshot fixture).
                const item = Object.assign(dutyCommunityDialog.blankItem("reminder"), {
                    body: "踩入捕兽夹后会被眩晕4s，1s后会被附加15s切伤，并受到血量上限25%的固定伤害。\n吃到易伤后不要再站进圈里。" })
                dutyCommunityDialog.startEdit({ content: item, revision: 0, position: 0, favorite: false })
            }
            else if (page.forceOpenCommunity === "submit")
                dutyCommunityDialog.submitRows(dutyCommunityDialog.localRows.slice(0, 2).map(row => row.content.id))
        }
    }
    readonly property var visibleResultBuckets: Runtime.app.resultBuckets.filter(bucket =>
        bucket.result !== "UNKNOWN" || Number(bucket.count || 0) !== 0)
    readonly property var pendingAchievementRegions: {
        const expected = Runtime.app.recordRegion ? [Runtime.app.recordRegion] : ["CN", "TC", "GLOBAL"]
        return expected.filter(region => !Runtime.app.visibleAchievements.some(entry => entry.region === region))
    }
    readonly property bool recoveryBlocked: !!Runtime.app.captureStatus.path_recovery
        && Runtime.app.captureStatus.path_recovery.state === "RECOVERING"
        && !Runtime.app.recording.recovering && Runtime.app.recording.blocked

    readonly property int resultTotal: {
        let total = 0
        for (let index = 0; index < Runtime.app.resultBuckets.length; ++index)
            total += Number(Runtime.app.resultBuckets[index].count || 0)
        return total
    }

    // 总览's own read (audit 2026-12-06, K1-1): until an answer for this scope is in, the
    // figures are unknown and show a dash; a failed read says so instead of showing zeros.
    readonly property bool statisticsLoaded: Runtime.app.dashboardLoaded === true
    readonly property bool statisticsFailed: Runtime.app.dashboardLoadFailed === true
    readonly property var failedAchievementRegions: Runtime.app.failedAchievementRegions || []

    // 重试 reads the overview, the trend and every region whose own read failed; its buttons
    // turn until the overview read is answered (review RV-QML-5).
    readonly property bool statisticsRetrying: Runtime.app.dashboardRetrying === true
    /// The value of one cell of 当前导随, by its key; a dash with no duty under way.
    function currentRunValue(key) {
        const run = Runtime.app.currentRun.run
        if (!run)
            return Runtime.fmt.dash()
        switch (key) {
        case "matched": return Runtime.fmt.localTime(run.matched_at_utc)
        case "duty": return Theme.dutyName(run) || Runtime.fmt.dash()
        case "job": return run.job_id > 0 ? Theme.jobName(run) : qsTr("未知")
        case "elapsed": return Runtime.fmt.duration(Runtime.app.liveElapsedMs)
        case "entered": return Runtime.fmt.localTime(run.entered_at_utc)
        default: return Theme.live(Runtime.fmt.runConfidenceLabel(run))
        }
    }

    function retryStatistics() {
        Runtime.app.retryDashboard()
    }

    signal openManualRequested()
    signal openCaptureRequested()
    signal openSettingsRequested()

    function editAchievement(region) {
        Runtime.app.baselineRegion = region
        Runtime.app.baselineProfileId = 0
        page.openSettingsRequested()
    }
    // Opens ReflectionDialog for `run` with the given kicker.
    signal reflectRequested(var run, string kicker)
    // Jumps to the history page with `run` selected on the 心得 tab.
    signal openRunHistoryRequested(var run)
    signal openReflectionsRequested()

    readonly property var reflectionSummary: (typeof Runtime.app !== "undefined" && Runtime.app.reflectionSummary)
                                             ? Runtime.app.reflectionSummary : ({})
    readonly property var recentReflections: reflectionSummary.recent
                                             ? reflectionSummary.recent : []
    // True once GetReflectionSummary has answered; until then the counts are
    // unknown and render as a dash rather than a 0 this process invented.
    readonly property bool reflectionSummaryLoaded: reflectionSummary.reflection_count !== undefined
    readonly property string reflectionCountText: reflectionSummaryLoaded
        ? String(Number(reflectionSummary.reflection_count)) : Runtime.fmt.dash()
    readonly property string pendingReflectionCountText: reflectionSummaryLoaded
        ? String(Number(reflectionSummary.pending_completed_count)) : Runtime.fmt.dash()

    function backfillReflection() {
        if (!page.reflectionSummaryLoaded) {
            if (typeof Runtime.app !== "undefined" && Runtime.app.showToast)
                Runtime.app.showToast(qsTr("笔记数据尚未加载，请稍后再试"))
            return
        }
        const pending = page.reflectionSummary.next_pending
        if (pending && pending.run_id)
            page.reflectRequested(pending, qsTr("补录笔记"))
        else if (typeof Runtime.app !== "undefined" && Runtime.app.showToast)
            Runtime.app.showToast(qsTr("所有通关记录都已写过笔记"))
    }

    // The header's date. The app lives in the tray for days, so the date is
    // read again every minute instead of once at start (review OK-9), and after
    // a language switch: the weekday is a word.
    property string todayText: Theme.live(Runtime.fmt.dateWithWeekday(new Date().toISOString()))

    Timer {
        objectName: "dashboardDateTimer"
        interval: 60 * 1000
        repeat: true
        running: true
        // A fresh binding, evaluated now and again on the next language switch.
        onTriggered: page.todayText = Qt.binding(function() {
            return Theme.live(Runtime.fmt.dateWithWeekday(new Date().toISOString()))
        })
    }

    clip: true
    rightPadding: 16
    contentWidth: availableWidth
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

    ColumnLayout {
        id: dashboardContent
        objectName: "dashboardContent"
        width: Math.min(1440, page.availableWidth)
        x: Math.floor((page.availableWidth - width) / 2)
        spacing: 20

        PageHeader {
            objectName: "dashboardHeader"
            title: qsTr("总览")
            subtitle: page.todayText
            RecordRegionSelector {
                id: regionPicker
                objectName: "dashboardRegionFilter"
                Layout.preferredWidth: 170
                selection: Runtime.app.recordRegion
                onRegionPicked: function(region) { Runtime.app.recordRegion = region }
            }
        }

        // The Collector found a newer release. Notify only: nothing is
        // downloaded or installed by this software.
        UpdateNotice {}

        GameSelectionPanel {}

        Flow {
            Layout.fillWidth: true
            spacing: 8
            AppButton {
                id: manualEntry
                text: qsTr("新增记录")
                onClicked: page.openManualRequested()
            }

            AppButton {
                visible: Runtime.app.maintainerToolsVisible
                text: Runtime.app.captureActionLabel
                // The label stays that of the action under way; the ring shows the wait.
                busy: Runtime.app.captureCommandBusy || Runtime.app.validationState === "STOPPING"
                variant: "primary"
                enabled: Runtime.app.captureActionEnabled
                onClicked: Runtime.app.toggleCapture()
            }
        }

        // Capture started after the client logged in: nothing decodes while the
        // status stays a green RUNNING (docs/live-validation-guide.md section 6).
        // It also carries the capture page's 「部分游戏连接读不到」 once game data decodes
        // (App.captureConnectionsUnread), so the two pages agree (review RV-QML-4).
        Rectangle {
            id: captureHealth
            objectName: "dashboardCaptureHealth"
            readonly property bool troubled: Runtime.app.recording.recovering || Runtime.app.recording.silent
                || Runtime.app.captureMidstreamSuspected || Runtime.app.captureSilent
            readonly property bool connectionsUnread: !captureHealth.troubled
                && Runtime.app.captureConnectionsUnread === true
            Layout.fillWidth: true
            Layout.preferredHeight: visible ? midstreamRow.implicitHeight + 24 : 0
            visible: !page.recoveryBlocked && (captureHealth.troubled || captureHealth.connectionsUnread)
            radius: Theme.radiusM
            color: "transparent"
            border.width: 1
            border.color: Runtime.app.recording.recovering ? Theme.border : Theme.orange

            RowLayout {
                id: midstreamRow
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 16
                anchors.rightMargin: 12
                spacing: 16

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 3

                    Text {
                        objectName: "dashboardCaptureHealthTitle"
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: Runtime.app.recording.recovering ? qsTr("正在自动寻找游戏网络路径")
                              : captureHealth.connectionsUnread
                              ? qsTranslate("CaptureHeroCopy", "部分游戏连接读不到，进出副本可能漏记")
                              : Runtime.app.captureMidstreamSuspected
                              ? qsTr("可能错过了连接开头，暂时无法确认自动记录")
                              : qsTr("暂时读不到可识别的游戏数据")
                        color: Runtime.app.recording.recovering ? Theme.textPrimary : Theme.orangeText
                        font.pixelSize: Theme.fs(14)
                        font.bold: true
                        wrapMode: Text.WordWrap
                        // 正在自动寻找游戏网络路径: a turning ring leads it while the search runs.
                        leftPadding: captureHealthBusy.visible ? captureHealthBusy.width + 6 : 0
                        BusyMark {
                            id: captureHealthBusy
                            visible: Runtime.app.recording.recovering
                            y: Math.round((parent.font.pixelSize * 1.35 - height) / 2)
                        }
                    }

                    Text {
                        objectName: "dashboardCaptureHealthText"
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: Runtime.app.recording.recovering ? Runtime.app.recording.message
                              : captureHealth.connectionsUnread
                              ? String(Theme.live(Runtime.app.captureUnreadConnectionsWarning) || "")
                              : Runtime.app.captureHealthText
                        color: Theme.textPrimary
                        font.pixelSize: Theme.fs(12)
                        wrapMode: Text.WordWrap
                    }
                }

                AppButton {
                    objectName: "dashboardCaptureDiagnosticsButton"
                    visible: !Runtime.app.recording.recovering
                    variant: "primary"
                    text: qsTr("查看捕获诊断")
                    onClicked: page.openCaptureRequested()
                }
            }
        }

        // All task kinds share RecoveryController's unique-run projection and editor.
        Card {
            objectName: "dashboardPendingWorkCard"
            Layout.fillWidth: true
            visible: Runtime.app.recovery.count > 0 || Runtime.app.recovery.error.length > 0
            PendingWorkContent {
                Layout.fillWidth: true
                limit: 1
                prominentHeader: true
            }
        }

        Card {
            Layout.fillWidth: true
            visible: Runtime.app.maintainerToolsVisible && (Runtime.app.validationActive
                     || (!Runtime.app.capturing
                         && (Runtime.app.validationState === "COMPLETED"
                             || Runtime.app.validationState === "FAILED"
                             || (Runtime.app.protocolProfileStatus !== "VERIFIED"
                                 && Runtime.app.validationStatusLoaded))))
            padding: 16
            spacing: 6

            RowLayout {
                Layout.fillWidth: true
                Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: Runtime.app.captureModeStatusText
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fs(14)
                    font.bold: true
                    wrapMode: Text.WordWrap
                }
                AppButton {
                    text: qsTr("查看验证状态")
                    onClicked: page.openCaptureRequested()
                }
            }

            Text {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: Runtime.app.validationNotice
                color: Theme.orangeText
                font.pixelSize: Theme.fs(12)
                wrapMode: Text.WordWrap
            }

            Text {
                Layout.fillWidth: true
                visible: Runtime.app.validationError.length > 0
                textFormat: Text.PlainText
                text: qsTr("验证操作失败：") + Runtime.app.validationError
                color: Theme.red
                font.pixelSize: Theme.fs(12)
                wrapMode: Text.WordWrap
            }
        }

        // linear-gradient(90deg,rgba(232,148,74,.22),rgba(232,148,74,.06))
        // over a 1 px orange frame - the panel stays readable in both themes.
        // The tint is derived from Theme.orange rather than written out, so the
        // light 艾欧泽亚 skin gets its own darker gilded value instead of the dark
        // skin's (2026-09-21 audit, finding 21).
        Rectangle {
            objectName: "npcapMissingBanner"
            Layout.fillWidth: true
            // 68 px, or taller when a longer translation of the text below
            // takes its second line.
            Layout.preferredHeight: visible ? Math.max(68, npcapRow.implicitHeight + 20) : 0
            // Only on the Collector's own answer: without a capture status (no
            // pipe, a failed read) nothing is known about Npcap (review K2-1).
            visible: Runtime.app.backendConnected && Runtime.app.captureStatus.npcap_installed !== undefined
                     && !Runtime.app.npcapInstalled
            radius: Theme.radiusM
            border.width: 1
            border.color: Theme.orange

            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop {
                    position: 0.0
                    color: Theme.eorzea
                           ? Qt.rgba(Theme.orange.r, Theme.orange.g, Theme.orange.b, 0.22)
                           : Theme.orangeBackground
                }
                GradientStop {
                    position: 1.0
                    color: Theme.eorzea
                           ? Qt.rgba(Theme.orange.r, Theme.orange.g, Theme.orange.b, 0.06)
                           : Theme.orangeBackground
                }
            }

            RowLayout {
                id: npcapRow

                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 12
                spacing: 16

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2

                    Text {
                        text: qsTr("未检测到 Npcap，自动记录已停用")
                        color: Theme.textPrimary
                        font.family: Theme.headingFamilyFor(text)
                        font.pixelSize: Theme.fs(14)
                        font.bold: true
                    }

                    Text {
                        objectName: "npcapMissingHelp"
                        Layout.fillWidth: true
                        text: qsTr("程序不包含 Npcap。请从官方站点安装 Npcap（勾选 WinPcap 兼容模式），安装后点击“重新检测”。手动记录与统计功能不受影响。")
                        // Full opacity in every style: text at rest is never faded (ui-design
                        // §6.4; audit 2026-12-06, S3-1 / K1-4).
                        color: Theme.eorzea ? Theme.textPrimary : Theme.textSecondary
                        font.pixelSize: Theme.fs(12)
                        wrapMode: Text.WordWrap
                        maximumLineCount: 2
                        elide: Text.ElideRight
                        ElideTip {}
                    }
                }

                AppButton {
                    variant: "primary"
                    text: qsTr("查看安装说明")
                    onClicked: page.openCaptureRequested()
                }
            }
        }

        // 总览's own read failed or was refused (audit 2026-12-06, K1-1). Never answered,
        // the cards below show a dash; answered before, they keep those figures, and this
        // says they may be out of date.
        Rectangle {
            objectName: "dashboardLoadError"
            Layout.fillWidth: true
            Layout.preferredHeight: visible ? loadErrorRow.implicitHeight + 24 : 0
            visible: page.statisticsFailed
            radius: Theme.radiusM
            color: "transparent"
            border.width: 1
            border.color: Theme.orange

            RowLayout {
                id: loadErrorRow
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 16
                anchors.rightMargin: 12
                spacing: 16

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 3

                    Text {
                        objectName: "dashboardLoadErrorTitle"
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: page.statisticsLoaded ? qsTr("统计没能更新") : qsTr("统计暂时读不出来")
                        color: Theme.orangeText
                        font.pixelSize: Theme.fs(14)
                        font.bold: true
                        wrapMode: Text.WordWrap
                    }

                    Text {
                        objectName: "dashboardLoadErrorText"
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: page.statisticsLoaded
                              ? qsTr("下面是上次读到的数字，可能不是最新的。")
                              : qsTr("这不代表没有记录，只是这次没能读到。")
                        color: Theme.textPrimary
                        font.pixelSize: Theme.fs(12)
                        wrapMode: Text.WordWrap
                    }
                }

                AppButton {
                    objectName: "dashboardRetryButton"
                    text: qsTr("重试")
                    busy: page.statisticsRetrying
                    enabled: !page.statisticsRetrying
                    onClicked: page.retryStatistics()
                }
            }
        }

        RowLayout {
            objectName: "dashboardTopRow"
            Layout.fillWidth: true
            // At least 340, and as tall as the stat grid plus 当前导随 need: an extra grid
            // row in a narrower window would otherwise push 当前导随 into 完成趋势.
            // A preferred height is driven by the columns' own heights: the stat column and
            // the achievement column, which stacks one card per region in the all view.
            Layout.preferredHeight: Math.max(340, statColumn.implicitHeight, achievementColumn.implicitHeight)
            spacing: 12

            ColumnLayout {
                id: achievementColumn
                Layout.preferredWidth: 300
                Layout.alignment: Qt.AlignTop
                spacing: 12
                Repeater {
                    id: achievementCards
                    model: Runtime.app.visibleAchievements.length
                    delegate: RegionalAchievementCard {
                        required property int index
                        Layout.fillWidth: true
                        // A scope change can shrink the array before the old delegate is destroyed.
                        // Keep that outgoing card hidden; this placeholder never enters the cache.
                        visible: index < Runtime.app.visibleAchievements.length
                        achievement: Runtime.app.visibleAchievements[index] || ({ region: "", goal_count: 0,
                            baseline_completed_count: 0, achievement_progress: 0, remaining: 0 })
                        compact: Runtime.app.visibleAchievements.length > 1
                        onEditRequested: function(region) { page.editAchievement(region) }
                    }
                }
                // Editing remains reachable while the first authoritative snapshot is pending.
                // A waiting card carries only its region, never invented goal/progress numbers.
                // When the region's read failed it says so and offers 重试, rather than
                // turning for good (audit 2026-12-06, K1-1).
                Repeater {
                    id: waitingCards
                    model: page.pendingAchievementRegions
                    delegate: Card {
                        id: waitingCard
                        required property string modelData
                        readonly property bool failed: page.failedAchievementRegions.indexOf(waitingCard.modelData) >= 0
                        objectName: "achievementWaiting_" + waitingCard.modelData
                        Layout.fillWidth: true
                        padding: 20
                        spacing: 12
                        CardKicker { text: Theme.live(Runtime.fmt.regionLabel(waitingCard.modelData)) }
                        Text {
                            id: waitingText
                            objectName: "achievementWaitingText_" + waitingCard.modelData
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            text: waitingCard.failed
                                  ? qsTranslate("SettingsGoalTab", "暂时读不到已保存的目标和起始次数，读到之后才能修改和保存。")
                                  : qsTranslate("SettingsGoalTab", "正在读取已保存的目标和起始次数，读取完成后才能修改和保存。")
                            color: waitingCard.failed ? Theme.orangeText : Theme.textSecondary
                            font.pixelSize: Theme.fs(12)
                            wrapMode: Text.WordWrap
                            leftPadding: waitingBusy.visible ? waitingBusy.width + 6 : 0
                            BusyMark {
                                id: waitingBusy
                                visible: !waitingCard.failed
                                y: Math.round((waitingText.font.pixelSize * 1.35 - height) / 2)
                            }
                        }
                        RowLayout {
                            spacing: 8
                            AppButton {
                                text: qsTranslate("RegionalAchievementCard", "修改")
                                variant: "ghost"
                                onClicked: page.editAchievement(waitingCard.modelData)
                            }
                            AppButton {
                                objectName: "achievementRetry_" + waitingCard.modelData
                                visible: waitingCard.failed
                                text: qsTr("重试")
                                variant: "ghost"
                                busy: page.statisticsRetrying
                                enabled: !page.statisticsRetrying
                                onClicked: page.retryStatistics()
                            }
                        }
                    }
                }
            }

            ColumnLayout {
                id: statColumn
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 12

                GridLayout {
                    id: metricsGrid
                    // On wide windows, a fifth column keeps the optional metrics in the first two rows.
                    readonly property int cardRows: Math.max(1, Math.ceil(Runtime.app.statCards.length / columns))
                    Layout.fillWidth: true
                    Layout.preferredHeight: cardRows * 96 + (cardRows - 1) * 12
                    columns: dashboardContent.width >= 1360 && Runtime.app.statCards.length > 8 ? 5 : 4
                    uniformCellWidths: columns === 5
                    columnSpacing: 12
                    rowSpacing: 12

                    Repeater {
                        objectName: "dashboardStatCards"
                        model: Runtime.app.statCards

                        delegate: StatCard {
                            required property var modelData
                            required property int index
                            objectName: "dashboardStatCard" + index

                            Layout.fillWidth: true
                            Layout.preferredHeight: 96
                            padding: 16
                            title: modelData.k || ""
                            value: modelData.v || Runtime.fmt.dash()
                        }
                    }
                }

                Card {
                    objectName: "dashboardCurrentRunCard"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    // The row above has a preferred height, not a fixed one: with a two-line
                    // notice and the value grid the card needs more than its share, and the
                    // row must grow rather than let the values spill below the border
                    // (owner's report, 2026-10-09).
                    Layout.minimumHeight: implicitHeight
                    padding: 16

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12

                        CardKicker { text: qsTr("当前导随") }

                        Tag {
                            // 依据排本申请推断的档案在提交申请时即进入该状态，而非队伍
                            // 匹配成功时，因此此类档案下不得显示“已匹配”。
                            text: Runtime.app.currentRunState === "ENTERED_DUTY" ? qsTr("副本进行中")
                                : Runtime.app.currentRunState === "MENTOR_MATCHED"
                                  ? (Runtime.app.calibration && Runtime.app.calibration.provisional
                                     ? qsTr("已排本，等待进本") : qsTr("已匹配，等待进本"))
                                : qsTr("空闲")
                            variant: Runtime.app.currentRunState === "ENTERED_DUTY" ? "blue" : "neutral"
                        }

                        Item { Layout.fillWidth: true }

                        // The two entries sit at the end of the title row, off the card's body.
                        DutyGuideButton {
                            objectName: "dashboardDutyGuide"
                            compact: true
                            showSource: false
                            run: Runtime.app.currentGuideRun || ({})
                        }
                        AppButton {
                            id: communityEntry
                            objectName: "dashboardDutyCommunity"
                            compact: true
                            iconName: "clipboard-copy"
                            text: qsTr("提醒与宏")
                            enabled: !!Runtime.app.dutyCommunity
                            rightPadding: communityBadge.visible ? communityBadge.width + 6 : 0
                            implicitWidth: contentItem.implicitWidth + 20 + rightPadding
                            Accessible.name: communityEntry.tip
                            tip: dutyCommunityDialog.currentDutyCount > 0
                                ? qsTr("%1有 %2 条提醒与宏").arg(dutyCommunityDialog.currentDutyName,
                                                           dutyCommunityDialog.currentDutyCount)
                                : qsTr("副本提醒与导随宏")
                            onClicked: dutyCommunityDialog.openFor()

                            // The number of local entries written for the duty the player is in.
                            Rectangle {
                                id: communityBadge
                                objectName: "dashboardDutyCommunityBadge"
                                visible: dutyCommunityDialog.currentDutyCount > 0
                                anchors.right: parent.right
                                anchors.rightMargin: 6
                                anchors.verticalCenter: parent.verticalCenter
                                width: Math.max(18, badgeText.implicitWidth + 10)
                                height: 18
                                radius: 9
                                color: Theme.accent
                                RollingNumber {
                                    id: badgeText
                                    anchors.centerIn: parent
                                    text: String(dutyCommunityDialog.currentDutyCount)
                                    color: Theme.badgeForeground
                                    font.pixelSize: 11
                                    font.bold: true
                                }
                            }
                        }
                    }

                    // Why the card is empty: it separates "nothing happened" from
                    // "nothing is listening".
                    Text {
                        objectName: "currentRunCaptureStatus"
                        Layout.fillWidth: true
                        visible: !Runtime.app.currentRun.run
                        textFormat: Text.PlainText
                        text: Runtime.app.maintainerToolsVisible ? Runtime.app.captureModeStatusText : Runtime.app.recording.message
                        color: Runtime.app.recording.attention ? Theme.orangeText : Theme.textSecondary
                        font.pixelSize: Theme.fs(12)
                        wrapMode: Text.WordWrap
                        // The card sits in a fixed-height row: a long status (patch-day
                        // calibration) may take two lines, but must never push the grid
                        // below into the labels.
                        maximumLineCount: 2
                        elide: Text.ElideRight
                        ElideTip {}
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        columns: 6
                        columnSpacing: 16
                        rowSpacing: 4

                        Repeater {
                            // The cells, not their values: 已进行 changes every second, and a list
                            // carrying it was a new list each second, which made all six cells
                            // again (review 2026-12-16). Each cell reads its own value.
                            model: [
                                { key: "matched", label: qsTr("匹配时间") },
                                // The only value that may be shortened: a narrow window
                                // (or a longer translation) elides the duty name, never
                                // a time or the confidence.
                                { key: "duty", label: qsTr("当前副本"), shrinks: true },
                                // Always shown: a run whose job the software has not read yet says so,
                                // instead of the column disappearing and reappearing.
                                { key: "job", label: qsTr("当前职业"), kind: "job" },
                                { key: "elapsed", label: qsTr("已进行") },
                                { key: "entered", label: qsTr("进本时间") },
                                { key: "confidence", label: qsTr("识别可信度") }
                            ]

                            delegate: ColumnLayout {
                                id: runCell
                                required property var modelData
                                readonly property string value: page.currentRunValue(runCell.modelData.key)

                                readonly property bool isJob: modelData.kind === "job"
                                readonly property bool hasJob: liveJobId !== null
                                                               && liveJobId !== undefined
                                readonly property var liveJobId: Runtime.app.currentRun.run
                                                                 ? Runtime.app.currentRun.run.job_id : null

                                objectName: isJob ? "currentRunJob" : ""
                                Layout.fillWidth: true
                                spacing: 4

                                Text {
                                    textFormat: Text.PlainText
                                    text: runCell.modelData.label
                                    color: Theme.textSecondary
                                    font.pixelSize: Theme.fs(11)
                                }

                                Text {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: runCell.modelData.shrinks === true ? 0 : implicitWidth
                                    visible: !parent.isJob
                                    text: runCell.value
                                    textFormat: Text.PlainText
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.fs(13)
                                    font.bold: true
                                    // 已进行 ticks every second: equal-width digits keep the row still.
                                    font.features: ({ "tnum": 1 })
                                    elide: Text.ElideRight
                                    ElideTip {}
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    visible: parent.isJob
                                    spacing: 6

                                    // No run, no icons: an idle card shows a dash, not a
                                    // question-mark badge and an empty role glyph.
                                    JobIcon {
                                        visible: runCell.hasJob
                                        jobId: runCell.liveJobId
                                        size: 20
                                    }

                                    Text {
                                        text: runCell.value
                                        textFormat: Text.PlainText
                                        color: Theme.textPrimary
                                        font.pixelSize: Theme.fs(13)
                                        font.bold: true
                                        elide: Text.ElideRight
                                        ElideTip {}
                                    }

                                    RoleIcon {
                                        Layout.fillWidth: true
                                        visible: runCell.hasJob
                                        role: Runtime.jobs.roleGroup(runCell.liveJobId)
                                        size: 18
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: 224
            spacing: 12

            Card {
                objectName: "dashboardTrendCard"
                Layout.fillWidth: true
                Layout.fillHeight: true
                padding: 16

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 16

                    CardKicker { id: trendKicker; text: qsTr("完成趋势") }

                    RollingNumber {
                        objectName: "dashboardCompletedLast7Days"
                        // A dash until the scope has been read: 0 is a figure (audit 2026-12-06, K1-1).
                        text: page.statisticsLoaded ? String(Runtime.app.completedLast7Days) : Runtime.fmt.dash()
                        color: Theme.textPrimary
                        font.pixelSize: Theme.fs(13)
                        font.weight: Theme.figureWeight(true)
                        font.family: Theme.figureFamily
                        font.features: ({ "tnum": 1 })
                    }

                    Text {
                        text: qsTr("近 7 天")
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fs(13)
                    }

                    Item { Layout.fillWidth: true }

                    // A window, not a granularity: it decides how many of the day
                    // buckets already in hand are drawn. The week and month series
                    // are always shown whole.
                    SegmentedControl {
                        Layout.preferredWidth: Math.max(116, naturalWidth)
                        visible: Runtime.app.trendMode === "day"
                        options: [
                            { value: 7, label: qsTr("7 天") },
                            { value: 30, label: qsTr("30 天") }
                        ]
                        currentValue: Runtime.app.trendWindowDays
                        onActivated: function(value) { Runtime.app.setTrendWindowDays(value) }
                    }

                    SegmentedControl {
                        Layout.preferredWidth: Math.max(116, naturalWidth)
                        options: [
                            { value: "day", label: qsTr("日") },
                            { value: "week", label: qsTr("周") },
                            { value: "month", label: qsTr("月") }
                        ]
                        currentValue: Runtime.app.trendMode
                        onActivated: function(value) { Runtime.app.setTrendMode(value) }
                    }
                }

                // The Collector groups all matching runs by history date in
                // the selected display time zone.
                TrendChart {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Accessible.name: trendKicker.text
                    presentationActive: page.presentationActive && page.visible
                    buckets: presentationActive ? Runtime.app.trendBuckets : []
                }

                // When it could not (audit 2026-12-06, G2-1): the Collector did not take the
                // zone, or is older than the calendar and answered in UTC days.
                Text {
                    objectName: "dashboardTrendCalendarNote"
                    Layout.fillWidth: true
                    visible: Runtime.app.trendCalendar === "unresolved" || Runtime.app.trendCalendar === "utc"
                    textFormat: Text.PlainText
                    text: Runtime.app.trendCalendar === "utc"
                          ? qsTr("后台服务版本较旧，完成趋势按世界标准时间（UTC）分日，日期可能差一天。")
                          : qsTr("后台服务没有采用所选的显示时区，完成趋势的日期可能差一天。")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(11)
                    wrapMode: Text.WordWrap
                }
            }

            Card {
                Layout.preferredWidth: 360
                Layout.fillHeight: true
                padding: 16

                CardKicker {
                    text: qsTr("结果分布 · %1 条").arg(page.statisticsLoaded ? String(page.resultTotal)
                                                                            : Runtime.fmt.dash())
                }

                StackedResultBar {
                    Layout.fillWidth: true
                    buckets: Runtime.app.resultBuckets
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 5

                    Repeater {
                        objectName: "dashboardResultLegend"
                        model: page.visibleResultBuckets

                        delegate: RowLayout {
                            id: resultLegendRow
                            required property var modelData
                            required property int index
                            objectName: "dashboardResultLegendRow" + index
                            Layout.fillWidth: true
                            spacing: 8

                            Rectangle {
                                Layout.minimumWidth: 10
                                Layout.maximumWidth: 10
                                Layout.minimumHeight: 10
                                Layout.maximumHeight: 10
                                radius: Theme.radiusXxs
                                color: Theme.token(resultLegendRow.modelData.color_token || "")
                            }

                            Text {
                                Layout.fillWidth: true
                                textFormat: Text.PlainText
                                text: resultLegendRow.modelData.label || ""
                                color: Theme.textPrimary
                                font.pixelSize: Theme.fs(13)
                            }

                            Text {
                                textFormat: Text.PlainText
                                text: qsTr("%Ln 条", "", resultLegendRow.modelData.count || 0)
                                color: Theme.textPrimary
                                font.pixelSize: Theme.fs(13)
                                font.family: Theme.bodyFamily
                                font.features: ({ "tnum": 1 })
                                horizontalAlignment: Text.AlignRight
                                Layout.minimumWidth: implicitWidth
                            }
                        }
                    }
                }
            }
        }

        // ------------------------------------------------- 导随心得 --
        Card {
            Layout.fillWidth: true
            padding: 16
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                CardKicker { text: qsTr("导随笔记") }

                RollingNumber {
                    text: qsTr("%1 条笔记 · %2 次通关未写笔记")
                          .arg(page.reflectionCountText, page.pendingReflectionCountText)
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                    font.family: Theme.figureFamily
                    font.weight: Theme.figureWeight(false)
                    font.features: ({ "tnum": 1 })
                }

                Item { Layout.fillWidth: true }

                AppButton {
                    objectName: "openReflectionLibraryButton"
                    text: qsTr("全部心得")
                    onClicked: page.openReflectionsRequested()
                }
                AppButton {
                    text: qsTr("补录笔记")
                    onClicked: page.backfillReflection()
                }
            }

            RowLayout {
                Layout.fillWidth: true
                visible: page.recentReflections.length > 0
                spacing: 10

                Repeater {
                    model: page.recentReflections

                    delegate: ReflectionCard {
                        required property var modelData

                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        entry: modelData
                        onActivated: page.openRunHistoryRequested(modelData.run)
                    }
                }
            }

            Text {
                Layout.fillWidth: true
                visible: page.recentReflections.length === 0
                text: qsTr("还没有笔记。可以在历史记录中补录，也可以开启“通关后自动弹出”提醒。")
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(12)
                wrapMode: Text.WordWrap
            }
        }
    }
}
