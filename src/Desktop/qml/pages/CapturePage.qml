import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0

// ---------------------------------------------------------------------------
// 捕获诊断（docs/ui-design.md §4.4）
//
// One left-aligned column, at most 1080 px wide, 12 px between cards:
//   标题行 ............ player: the state as a badge; maintainer: 开始 / 停止
//   CaptureHeroPanel ... what the capture is doing now (降级模式 included), then
//                        链路: FF14 进程 → Npcap → 适配器 → 协议档案
//   GameSelectionPanel . 记录对象, only while there is something to choose
//   CaptureNotices ..... adapter and readiness notices, the calibration row
//                        (本机校准 | 共享校准), 协议档案
//   解析 | 工具 ........ continue the left/right calibration columns independently;
//                        without calibration, use the same 2:1 split
//   CaptureMaintainerSection  维护者工具, only with App.maintainerToolsVisible
//
// 工具 › 帮助适配其他区服 › 采证步骤 swaps the whole column for the 新区服采证
// sub-page (evidence/EvidencePage.qml, observationGuideExpanded); its 捕获诊断
// link swaps back.
//
// Every value is a contract field ($defs/CaptureStatus, GetStatus extras,
// ListCaptureAdapters, GetProtocolProfileStatus). A field the Collector did not
// send renders as an em dash or a sentence saying so, never as a 0 this page
// invented (App.captureCounters copies only what arrived). The page reads App,
// Fmt and Theme only - no Settings - so tests can load it in isolation.
// ---------------------------------------------------------------------------
Item {
    id: page

    function tourSteps() {
        page.observationGuideExpanded = false
        return [
            { target: hero.tourHeadline,
              title: qsTr("判断能否自动记录"),
              text: qsTr("先看自动记录状态和下方提示。遇到异常时，按提示检查游戏、Npcap 或网络连接。") },
            { target: hero.tourChain,
              title: qsTr("逐项排查捕获环境"),
              text: qsTr("从左到右检查游戏进程、Npcap、网卡和版本支持，先处理提示异常的环节。") },
            { target: parsePanel.tourHeader,
              title: qsTr("查看数据读取情况"),
              text: qsTr("这里显示数据读取情况。即使有读取计数，也要看上方状态才能判断能否自动记录。") },
            { target: toolsPanel.tourExport,
              title: qsTr("导出诊断报告"),
              text: qsTr("仍然无法记录时，可以导出诊断报告。报告保存在本机，由你决定是否提供给维护者。") }
        ]
    }


    // 校准对话框与其它模态一样挂在 Main.qml 的 Overlay 上，故此处仅发出信号。
    signal openCalibrationRequested()
    signal openRegionSettingsRequested()
    // 新区服采证 › 去「设置 › 数据」备份
    signal openDataSettingsRequested()

    readonly property int contentMaxWidth: 1080
    readonly property bool maintainerTools: Runtime.app.maintainerToolsVisible
    property bool observationGuideExpanded: false
    onObservationGuideExpandedChanged: scroll.contentY = 0

    function openObservationGuide() {
        page.observationGuideExpanded = true
    }

    // The page is opened for one purpose. A round that is over and still on the page
    // stays there with what was filled in for its hand-over (加速器, 副本, 职业, 标签, the
    // file ticks) until the player puts it away with 开始下一轮; a purpose of the other
    // kind waits for the round after it, and the page and its row say so. Putting it away
    // here lost all that without asking (review 2026-12-14, #35). One under way stays too,
    // and the row that would have replaced it is disabled.
    function chooseEvidencePurpose(purpose) {
        evidencePage.session.choosePurpose(purpose)
    }

    // Screenshot mode (--mock-open-evidence steps|report).
    readonly property string forceOpenEvidence: typeof Runtime.forceOpenEvidence !== "undefined"
                                                ? Runtime.forceOpenEvidence : ""
    Component.onCompleted: {
        if (page.forceOpenEvidence.length > 0) {
            page.observationGuideExpanded = true
            evidencePage.session.reportOpen = page.forceOpenEvidence === "report"
            if (page.forceOpenEvidence === "identity")
                evidencePage.session.purpose = "identity"
        }
    }

    Connections {
        target: Runtime.app
        function onCurrentPageChanged() {
            if (Runtime.app.currentPage === 4)
                Qt.callLater(function() { scroll.contentY = 0 })
        }
    }

    Flickable {
        id: scroll
        anchors.fill: parent
        contentWidth: width
        contentHeight: page.observationGuideExpanded ? evidencePage.implicitHeight : contentColumn.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {
            policy: scroll.contentHeight > scroll.height ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff
        }

        // 新区服采证 in place of the diagnostics column; it slides in from the right
        // (设计规范 §5: 切换对象内容 300 ms).
        EvidencePage {
            id: evidencePage
            width: Math.min(page.contentMaxWidth, scroll.width - Theme.scrollGutter)
            visible: page.observationGuideExpanded
            onBackRequested: page.observationGuideExpanded = false
            onOpenDataSettingsRequested: page.openDataSettingsRequested()
            transform: Translate { id: evidenceShift }
            onVisibleChanged: if (visible) evidenceEntrance.restart()
            ParallelAnimation {
                id: evidenceEntrance
                NumberAnimation { target: evidenceShift; property: "x"; from: 32; to: 0
                                  duration: Theme.motionPage; easing.bezierCurve: Theme.curveStandard }
                NumberAnimation { target: evidencePage; property: "opacity"; from: 0; to: 1
                                  duration: Theme.motionPage }
            }
        }

        ColumnLayout {
            id: contentColumn
            visible: !page.observationGuideExpanded
            width: Math.min(page.contentMaxWidth, scroll.width - Theme.scrollGutter)
            spacing: 12

            PageHeader {
                title: qsTr("捕获诊断")
                subtitle: qsTr("被动监听 · 不发包 · 不注入")

                // Decision 2: a player has nothing to start or stop - the
                // capture follows the game - so the corner says what it is
                // doing, in the words the hero card and the sidebar use.
                StatusTag {
                    objectName: "captureHeaderStatus"
                    visible: !page.maintainerTools
                    Layout.bottomMargin: 4
                    text: hero.badgeText
                    tone: hero.badgeTone
                    labelObjectName: "captureHeaderStatusText"
                }

                AppButton {
                    objectName: "captureHeaderAction"
                    visible: page.maintainerTools
                    text: Runtime.app.captureActionLabel
                    // The label stays that of the action under way; the ring shows the wait.
                    busy: Runtime.app.captureCommandBusy || Runtime.app.validationState === "STOPPING"
                    variant: "primary"
                    enabled: Runtime.app.captureActionEnabled
                    onClicked: Runtime.app.toggleCapture()
                }
            }

            CaptureHeroPanel {
                id: hero
                Layout.fillWidth: true
                Layout.topMargin: 4
            }

            GameSelectionPanel {}

            CaptureNotices {
                id: notices
                Layout.fillWidth: true
                // While the hero card talks about something else (Npcap, a game
                // to choose, a silent capture, an error) the calibration row
                // says its own sentence.
                chain: hero.chain
                heroSpeaksCalibration: hero.copy.kind === "calibration"
                onOpenCalibrationRequested: page.openCalibrationRequested()
                onOpenRegionSettingsRequested: page.openRegionSettingsRequested()
                // 版本支持 › 采证步骤 offers the region round, like 工具 › 帮助适配其他区服
                // (audit 2026-11-20, K4-1).
                onEvidenceGuideRequested: {
                    page.chooseEvidencePurpose("region")
                    page.openObservationGuide()
                }
            }

            // Keep the same card instances while calibration appears/disappears.
            // Wide calibration owns their columns; otherwise this grid owns them.
            GridLayout {
                id: lowerRow
                Layout.fillWidth: true
                visible: !notices.calibrationLocalColumn
                columns: contentColumn.width >= 640 ? 2 : 1
                columnSpacing: 12
                rowSpacing: 12
                readonly property int available: contentColumn.width - lowerRow.columnSpacing

                CaptureParsePanel {
                    id: parsePanel
                    parent: notices.calibrationLocalColumn || lowerRow
                    Layout.fillWidth: true
                    Layout.preferredWidth: lowerRow.columns === 2 ? Math.round(lowerRow.available * 2 / 3)
                        : contentColumn.width
                    Layout.alignment: Qt.AlignTop
                }

                CaptureToolsPanel {
                    id: toolsPanel
                    parent: notices.calibrationSideColumn || lowerRow
                    evidenceSession: evidencePage.session
                    // The hero already says the unread-connections warning; one place for it.
                    shownAbove: hero.copy.kind === "partial" ? hero.chain.unreadConnectionsText : ""
                    Layout.fillWidth: true
                    Layout.preferredWidth: lowerRow.columns === 2
                        ? lowerRow.available - Math.round(lowerRow.available * 2 / 3) : contentColumn.width
                    Layout.alignment: Qt.AlignTop
                    onToggleObservationGuideRequested: {
                        if (!page.observationGuideExpanded)
                            page.chooseEvidencePurpose("region")
                        page.observationGuideExpanded = !page.observationGuideExpanded
                    }
                    onOpenIdentityEvidenceRequested: {
                        page.chooseEvidencePurpose("identity")
                        page.observationGuideExpanded = true
                    }
                }
            }

            Loader {
                Layout.fillWidth: true
                active: page.maintainerTools
                visible: active
                sourceComponent: CaptureMaintainerSection {}
            }
        }
    }
}
