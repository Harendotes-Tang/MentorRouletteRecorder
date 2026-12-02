pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// ① 选择区服和网卡: the game must be closed, the region and the adapter are the
// Collector's own override and adapter choice, 开始采证 starts the round. The
// optional checks of the interface fold out beneath.
EvidenceStep {
    id: step

    required property EvidenceSession session
    signal openDataSettingsRequested()

    property bool preChecksOpen: false

    // What the game is doing, whatever the round is doing; the advice to quit
    // it, and the 可以开始, only while a round could be started (review K4-7).
    readonly property string gameTone: !step.session.npcapInstalled ? "bad"
                                       : step.session.gameRunning && step.session.idle ? "warn" : "ok"
    readonly property string gameText: !step.session.npcapInstalled ? qsTr("未安装 Npcap，暂时不能采证")
                                       : step.session.gameRunning
                                       ? (step.session.idle ? qsTr("游戏正在运行：先完全退出游戏，再开始采证")
                                                            : qsTr("游戏正在运行"))
                                       : step.session.idle ? qsTr("游戏未运行，可以开始") : qsTr("游戏未运行")
    readonly property bool lockFields: step.session.active || Runtime.app.capturing || Runtime.app.captureCommandBusy

    number: 1
    title: step.session.stepTitles[0]

    // `.ev-check`
    RowLayout {
        Layout.fillWidth: true
        spacing: 8
        StatusLed { tone: step.gameTone }
        Text {
            objectName: "evidenceGameCheck"
            textFormat: Text.PlainText
            text: step.gameText
            color: Theme.toneColor(step.gameTone)
            font.pixelSize: Theme.fs(13)
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
            Layout.fillWidth: true
        }
        AppButton {
            objectName: "evidenceRecheckGameButton"
            visible: step.gameTone === "warn"
            variant: "ghost"
            compact: true
            text: qsTr("已经退出了，重新检测")
            enabled: !Runtime.app.captureCommandBusy
            onClicked: Runtime.app.rescanGame()
        }
    }

    // A round that did not complete: the Collector's sentence, a failed command,
    // and the code - the code itself only for a maintainer, or when there is no
    // sentence to read instead (K2-4).
    Text {
        Layout.fillWidth: true
        visible: step.session.phase === "failed" && !!step.session.status.message
        textFormat: Text.PlainText
        text: step.session.status.message
              ? Theme.live(Runtime.fmt.collectorText(step.session.status.message_ref, step.session.status.message)) : ""
        color: Theme.red
        font.pixelSize: Theme.fs(12)
        font.weight: Font.DemiBold
        wrapMode: Text.Wrap
    }
    // The wait was cancelled, or ran out of time: the Collector's sentence, in
    // the ordinary colour - nothing went wrong.
    Text {
        objectName: "evidenceCancelledText"
        Layout.fillWidth: true
        visible: step.session.phase === "cancelled" && !!step.session.status.message
        textFormat: Text.PlainText
        text: step.session.status.message
              ? Theme.live(Runtime.fmt.collectorText(step.session.status.message_ref, step.session.status.message)) : ""
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(12)
        wrapMode: Text.Wrap
    }
    Text {
        Layout.fillWidth: true
        visible: Runtime.app.validationError.length > 0
        textFormat: Text.PlainText
        text: qsTr("采证操作失败：") + Runtime.app.validationError
        color: Theme.red
        font.pixelSize: Theme.fs(12)
        font.weight: Font.DemiBold
        wrapMode: Text.Wrap
    }
    Text {
        objectName: "evidenceFailureCode"
        Layout.fillWidth: true
        visible: step.session.phase === "failed" && !!step.session.status.error_code
                 && (step.session.technical || !step.session.status.message)
        textFormat: Text.PlainText
        text: step.session.technical ? qsTr("错误码：") + step.session.status.error_code
                                     : Runtime.app.errorText("", step.session.status.error_code)
        color: Theme.red
        font.pixelSize: Theme.fs(12)
        font.weight: Font.DemiBold
        wrapMode: Text.Wrap
    }
    Text {
        objectName: "evidenceCandidateRoundBlocks"
        Layout.fillWidth: true
        visible: step.session.idle && step.session.candidateRoundRunning
        textFormat: Text.PlainText
        // Phase-neutral: the card above offers 结束并导出, 重试结束并导出 or 结束采证
        // depending on its phase (audit 2026-11-26 K4-4).
        text: qsTr("第二轮正在进行，先在上方结束这一轮，才能开始采证。")
        color: Theme.orangeText
        font.pixelSize: Theme.fs(12)
        wrapMode: Text.Wrap
    }
    Text {
        Layout.fillWidth: true
        visible: step.session.formalRecording
        textFormat: Text.PlainText
        text: qsTr("当前正在正式记录，不能切换为采证。已有版本的校准核实请用「工具 › 共享校准证据」。")
        color: Theme.orangeText
        font.pixelSize: Theme.fs(12)
        wrapMode: Text.Wrap
    }
    // The maintainer's view keeps the trace of a failed round here (K2-4).
    Text {
        Layout.fillWidth: true
        visible: step.session.technical && step.session.phase === "failed" && !!step.session.status.trace_path
        textFormat: Text.PlainText
        text: qsTr("Trace：%1\nSHA256 文件：%2\nSHA256：%3")
              .arg(Runtime.fmt.foldUserPath(step.session.status.trace_path || "") || Runtime.fmt.dash())
              .arg(Runtime.fmt.foldUserPath(step.session.status.sha256_path || "") || Runtime.fmt.dash())
              .arg(step.session.status.sha256 || Runtime.fmt.dash())
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(11)
        font.family: Theme.monoFamily
        wrapMode: Text.WrapAnywhere
    }

    // `.ev-form`: label column, field column at most 360 px
    GridLayout {
        Layout.fillWidth: true
        columns: 2
        columnSpacing: 16
        rowSpacing: 10

        FieldLabel { text: qsTr("采证目的"); Layout.alignment: Qt.AlignTop; Layout.topMargin: 8 }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.maximumWidth: 360
            spacing: 4
            SegmentedControl {
                objectName: "evidencePurposeControl"
                Layout.fillWidth: true
                options: [
                    { value: "region", label: qsTr("新区服适配") },
                    { value: "identity", label: qsTr("角色识别") }
                ]
                // A round under way, or over and still on the page, is what the Collector
                // says it is; the purpose is chosen only while there is none.
                currentValue: step.session.identity ? "identity" : "region"
                enabled: step.session.blank && !step.lockFields
                onActivated: function(value) { step.session.purpose = value }
            }
            EvidenceHint {
                text: step.session.identity
                      ? qsTr("核实软件能否区分你的不同角色：需要两个角色，按步骤轮流登录。文件里不含角色名。")
                      : qsTr("帮助适配尚未支持的区服：排一把随机，按事件标记。")
            }
        }

        FieldLabel { text: qsTr("区服"); Layout.alignment: Qt.AlignTop; Layout.topMargin: 8 }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.maximumWidth: 360
            spacing: 4
            CaptureRegionSelector {
                objectName: "evidenceRegionControl"
                Layout.fillWidth: true
                interactionAllowed: !step.lockFields
            }
            EvidenceHint { text: qsTr("和界面语言分开设置；监听或采证期间不能修改") }
        }

        FieldLabel { text: qsTr("网络适配器"); Layout.alignment: Qt.AlignTop; Layout.topMargin: 8 }
        StyledComboBox {
            id: adapterBox
            objectName: "evidenceAdapterControl"
            Layout.fillWidth: true
            Layout.maximumWidth: 360
            model: step.session.adapterChoices
            textRole: "label"
            valueRole: "adapter_id"
            // Qt Quick Controls writes currentIndex before it emits activated, which
            // destroys an inline binding; the Binding keeps the box on the adapter
            // StartCaptureValidation will actually be sent for. Delayed, so a
            // change of the rows themselves (an adapter that is gone gets one)
            // cannot reset the box after the index was written.
            Binding {
                target: adapterBox
                property: "currentIndex"
                value: step.session.adapterIndex(Runtime.app.captureAdapterId)
                restoreMode: Binding.RestoreNone
                delayed: true
            }
            enabled: !step.lockFields
            onActivated: function(index) {
                Runtime.app.captureAdapterId = step.session.adapterChoices[index].adapter_id
            }
            Accessible.name: qsTr("采证网络适配器")
        }

        // The chosen adapter is no longer listed (review I4-2).
        Item { visible: !step.session.adapterAvailable; implicitWidth: 1; implicitHeight: 1 }
        Text {
            objectName: "evidenceAdapterUnavailable"
            Layout.fillWidth: true
            Layout.maximumWidth: 360
            visible: !step.session.adapterAvailable
            textFormat: Text.PlainText
            text: qsTr("之前选择的网卡现在不可用。请改选「自动选择」或其他网卡后再开始。")
            color: Theme.orangeText
            font.pixelSize: Theme.fs(12)
            wrapMode: Text.Wrap
        }
    }

    // `.ev-acts`
    Flow {
        Layout.fillWidth: true
        spacing: 12
        AppButton {
            // The one action button of the round carries the test name while the
            // round has not started; 停止采证 takes it over once it has.
            objectName: step.session.idle ? "templateObservationActionButton" : "evidenceStartButton"
            text: Runtime.app.captureCommandBusy ? qsTr("处理中…") : qsTr("开始采证")
            variant: "primary"
            iconName: "radio"
            enabled: step.session.canStart
            busy: step.session.commandBusy && step.session.commandBy === "start"
            onClicked: { step.session.start(); step.session.claimCommand("start") }
        }
        AppButton {
            objectName: "evidencePreChecksButton"
            // The interface checks belong to adapting a new region.
            visible: !step.session.identity
            variant: "ghost"
            text: qsTr("采证前可选检查") + "  " + step.session.preChecksDone + " / " + step.session.preCheckDefs.length
            // The chevron turns down while the checks are folded out.
            trailingIconName: "chevron-right"
            trailingIconRotation: step.preChecksOpen ? 90 : 0
            onClicked: step.preChecksOpen = !step.preChecksOpen
            Accessible.description: step.preChecksOpen ? qsTr("收起") : qsTr("展开")
        }
    }

    // `.ev-prel`
    InsetBox {
        Layout.fillWidth: true
        visible: step.preChecksOpen && !step.session.identity
        implicitHeight: preChecks.implicitHeight + 24
        ColumnLayout {
            id: preChecks
            anchors.fill: parent
            anchors.margins: 12
            spacing: 6
            Repeater {
                model: step.session.preCheckDefs
                delegate: SelectionCheckBox {
                    required property var modelData
                    Layout.fillWidth: true
                    text: modelData.label
                    checked: !!step.session.preChecks[modelData.key]
                    onToggled: step.session.togglePreCheck(modelData.key)
                }
            }
            EvidenceHint { text: qsTr("测成就设置前先记下原值，测完恢复；不方便就跳过，回传时注明。") }
            AppButton {
                objectName: "evidenceBackupButton"
                text: qsTr("去「设置 › 数据」备份")
                compact: true
                onClicked: step.openDataSettingsRequested()
            }
        }
    }
}
