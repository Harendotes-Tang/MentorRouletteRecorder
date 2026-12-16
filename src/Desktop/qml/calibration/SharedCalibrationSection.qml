pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls 6.8
import QtQuick.Layouts
import MentorRecorder 1.0

// 共享校准：the narrow panel of the calibration row.
//
// 文案由 App.calibration.shared 在 C++ 侧生成并经用词校验，此处仅排布文案与按钮，
// 不显示校准码编号、十六进制或任何状态令牌。「分享给其他玩家」与共享档案在本机完整记录过
// 一次后出现的「这份校准好用，告诉其他玩家」（shareKind 为 local / verified）走同一个 share()：
// 仅将 github.com 地址交由系统浏览器打开，本进程不发起网络访问；是否提交由玩家在浏览器中决定。
Card {
    id: section

    readonly property var shared: Runtime.app.calibration ? Runtime.app.calibration.shared : null
    readonly property string view: section.shared ? section.shared.view : "none"
    readonly property bool captureSilent: !!Runtime.app.recording
        && (Runtime.app.recording.silent || Runtime.app.recording.blocked || Runtime.app.recording.recovering)
    // 已绑定并在记录，但排本与进本仍在核对（plan §18.4）。
    readonly property bool auditPending: !!section.shared && section.shared.auditPending
    // 页面已说明「已使用其他玩家分享的校准」时，此处不再重复标题。
    property bool headlineShownByCard: false
    readonly property int recoveryRevision: section.shared ? section.shared.recoveryRevision : 0
    onRecoveryRevisionChanged: {
        if (rejectDialogPopup && rejectDialogPopup.recovery)
            rejectDialogPopup.close()
    }
    onVisibleChanged: {
        if (!visible && rejectDialogPopup && rejectDialogPopup.recovery)
            rejectDialogPopup.close()
    }
    readonly property bool offersSomething: !!section.shared
        && (section.recoveryRevision !== 0 || section.shared.canCheck || section.shared.canImport
            || section.shared.canReject || section.shared.canShare || section.shared.rejectionNeedsSaving)
    readonly property bool hasOtherWays: !!section.shared
        && (section.shared.canImport || section.shared.canReject)
    // 停用正在记录的共享校准会把进行中的记录按停止捕获收尾，等于让玩家白打这一把；
    // 这时「改为本机校准」等副本结束再给，已打开的对话框随之关掉（审查 K2-2）。共享校准
    // 还没用来记录时（核对中、待同意），放弃它不动正在记录的档案，照常可点。
    readonly property bool runInFlight: Runtime.app.currentRunState === "MENTOR_MATCHED"
                                        || Runtime.app.currentRunState === "ENTERED_DUTY"
    readonly property bool rejectStopsRun: section.runInFlight && !!section.shared && section.shared.inUse
    onRejectStopsRunChanged: {
        if (section.rejectStopsRun)
            rejectDialogPopup.close()
    }
    // 换到另一阶段后重新折叠，避免已失效的备用操作留在主要提示旁。
    onViewChanged: {
        // 「改为本机校准」问的是打开时的那一阶段；阶段变了，确认会记在另一阶段上，问题随之关闭
        // （2026-12-16 审查），如同损坏文件换了版本时的备份重置问题。
        if (rejectDialogPopup && !rejectDialogPopup.recovery)
            rejectDialogPopup.close()
        if (!otherWaysButton)
            return
        const restoreFocus = (manualImportButton && manualImportButton.activeFocus)
                          || (localCalibrationButton && localCalibrationButton.activeFocus)
        otherWaysButton.checked = false
        if (restoreFocus) {
            if (otherWaysButton.visible)
                otherWaysButton.forceActiveFocus(Qt.OtherFocusReason)
            else
                section.forceActiveFocus(Qt.OtherFocusReason)
        }
    }
    // The Collector's own lines on the shared profile that records (when the
    // calibration row shows no local panel to list them under 下一步).
    property var retainingLines: []
    property alias importDialog: importDialog
    property alias rejectDialog: rejectDialogPopup
    // The button whose action set shared.busy: only it shows that it is working,
    // though every button here waits on the same flag.
    readonly property bool sharedBusy: !!section.shared && section.shared.busy
    property string busyBy: ""
    onSharedBusyChanged: if (!sharedBusy) busyBy = ""
    function claimBusy(name) { section.busyBy = section.sharedBusy ? name : "" }

    readonly property bool contentVisible: !!section.shared && (section.view !== "none" || section.offersSomething)
    visible: section.contentVisible
    horizontalPadding: 20
    verticalPadding: 16
    spacing: 8

    function toneColor() {
        if (section.view === "verified")
            return Theme.green
        if (["consent", "rejected", "unavailable", "damaged"].indexOf(section.view) >= 0)
            return Theme.orangeText
        return Theme.textPrimary
    }

    CardKicker { text: qsTr("共享校准") }

    Text {
        id: sharedHeadline
        objectName: "sharedCalibrationHeadline"
        Layout.fillWidth: true
        visible: text.length > 0 && !section.headlineShownByCard
                 && !(section.view === "verifying" && section.captureSilent)
        text: section.shared ? section.shared.headline : ""
        textFormat: Text.PlainText
        color: section.toneColor()
        font.pixelSize: Theme.fs(13)
        font.bold: true
        wrapMode: Text.WordWrap
        // While the shared calibrations are looked up, a turning ring leads the line.
        leftPadding: fetchBusy.visible ? fetchBusy.width + 6 : 0
        BusyMark {
            id: fetchBusy
            visible: section.view === "fetching"
            y: Math.round((sharedHeadline.font.pixelSize * 1.35 - height) / 2)
        }
    }

    Text {
        objectName: "sharedCalibrationDetail"
        Layout.fillWidth: true
        // 共享档案记录时，页面上方已原样显示采集服务的说明，此处不再重复；
        // 排本与进本仍在核对且捕获正常时保留说明；捕获故障期间不再派发验证指引。
        visible: text.length > 0 && (!section.headlineShownByCard || section.auditPending)
                 && !(section.view === "verifying" && section.captureSilent)
        text: section.shared ? section.shared.detail : ""
        textFormat: Text.PlainText
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(12)
        wrapMode: Text.WordWrap
    }

    Repeater {
        model: section.retainingLines

        delegate: Text {
            required property string modelData

            objectName: "sharedRetainingText"
            Layout.fillWidth: true
            text: modelData
            textFormat: Text.PlainText
            color: Theme.textSecondary
            font.pixelSize: Theme.fs(12)
            wrapMode: Text.WordWrap
        }
    }

    // 按排本推断的共享校准：先说清楚代价，同意一次才绑定（plan §4.2 末条）。
    InsetBox {
        objectName: "sharedConsentBox"
        Layout.fillWidth: true
        Layout.topMargin: 2
        implicitHeight: consentColumn.implicitHeight + 24
        visible: section.view === "consent"
        border.width: 1
        border.color: Theme.orange

        ColumnLayout {
            id: consentColumn
            anchors.fill: parent
            anchors.margins: 12
            spacing: 8

            Text {
                objectName: "sharedConsentText"
                Layout.fillWidth: true
                text: section.shared ? section.shared.consentText : ""
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.pixelSize: Theme.fs(12)
                lineHeight: 1.3
                wrapMode: Text.WordWrap
            }

            // 确认使用是这一阶段的主要操作；备用入口统一放在下方“其他方式”。
            Flow {
                Layout.fillWidth: true
                spacing: 8

                AppButton {
                    objectName: "sharedAcceptButton"
                    variant: "primary"
                    text: qsTr("同意，开始记录")
                    enabled: !!section.shared && !section.shared.busy
                    busy: section.sharedBusy && section.busyBy === "accept"
                    onClicked: { section.shared.acceptQueueInference(); section.claimBusy("accept") }
                }
            }
        }
    }

    Text {
        objectName: "sharedShareHint"
        Layout.fillWidth: true
        visible: !!section.shared && section.shared.canShare
        // 与协议档案卡共用同一份文案（C++ 的 shareHintText，随 shareKind 变化），避免两张卡出现不同说法。
        text: section.shared ? section.shared.shareHintText : ""
        textFormat: Text.PlainText
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(12)
        wrapMode: Text.WordWrap
    }

    Flow {
        objectName: "sharedCalibrationButtons"
        Layout.fillWidth: true
        Layout.topMargin: 4
        visible: section.offersSomething
        spacing: 8

        AppButton {
            objectName: "sharedShareButton"
            visible: !!section.shared && section.shared.canShare
            variant: "primary"
            // 「分享给其他玩家」或「这份校准好用，告诉其他玩家」，按 shareKind 由 C++ 给出。
            text: section.shared ? section.shared.shareButtonText : ""
            enabled: !!section.shared && !section.shared.busy
            busy: section.sharedBusy && section.busyBy === "share"
            onClicked: { section.shared.share(); section.claimBusy("share") }
        }

        AppButton {
            objectName: "sharedRetryRejectionButton"
            visible: !!section.shared && section.shared.rejectionNeedsSaving
            variant: "primary"
            text: qsTr("重试保存")
            enabled: !!section.shared && !section.shared.busy
            busy: section.sharedBusy && section.busyBy === "retryRejection"
            onClicked: { section.shared.reject(); section.claimBusy("retryRejection") }
        }

        AppButton {
            objectName: "sharedRecoveryButton"
            visible: section.recoveryRevision !== 0
            text: qsTr("备份并重置")
            enabled: !!section.shared && !section.shared.busy
            busy: section.sharedBusy && section.busyBy === "recovery"
            onClicked: {
                if (!section.recoveryRevision || !enabled) return
                rejectDialogPopup.revision = section.recoveryRevision
                rejectDialogPopup.open()
            }
        }

        AppButton {
            objectName: "sharedCheckButton"
            visible: !!section.shared && section.shared.canCheck
            variant: "primary"
            text: qsTr("立即检查")
            // A check fetches again: the arrows turn while it runs.
            iconName: "refresh-cw"
            iconSpinning: section.sharedBusy && section.busyBy === "check"
            enabled: !!section.shared && !section.shared.busy
            onClicked: { section.shared.checkNow(); section.claimBusy("check") }
        }

        AppButton {
            id: otherWaysButton
            objectName: "sharedOtherWaysButton"
            visible: section.hasOtherWays
            variant: "ghost"
            checkable: true
            text: checked ? qsTr("收起其他方式") : qsTr("其他方式")
            enabled: !!section.shared && !section.shared.busy
            Keys.onReturnPressed: checked = !checked
            Keys.onEnterPressed: checked = !checked
        }
    }

    Flow {
        objectName: "sharedOtherWaysActions"
        Layout.fillWidth: true
        visible: section.hasOtherWays && otherWaysButton.checked
        spacing: 8

        AppButton {
            id: manualImportButton
            objectName: "sharedImportButton"
            visible: !!section.shared && section.shared.canImport
            text: qsTr("手动导入校准码")
            enabled: !!section.shared && !section.shared.busy
            onClicked: importDialog.openDialog()
            Keys.onReturnPressed: clicked()
            Keys.onEnterPressed: clicked()
        }

        AppButton {
            id: localCalibrationButton
            objectName: "sharedRejectButton"
            visible: !!section.shared && section.shared.canReject
            text: qsTr("改为本机校准")
            enabled: !section.rejectStopsRun && !!section.shared && !section.shared.busy
            onClicked: {
                rejectDialogPopup.revision = 0
                rejectDialogPopup.open()
            }
            Keys.onReturnPressed: clicked()
            Keys.onEnterPressed: clicked()
        }
    }

    Text {
        objectName: "sharedRejectInFlightHint"
        Layout.fillWidth: true
        visible: section.rejectStopsRun && section.hasOtherWays && otherWaysButton.checked
                 && section.shared.canReject
        text: qsTr("副本进行中，结束后再试")
        textFormat: Text.PlainText
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(12)
        wrapMode: Text.WordWrap
    }

    ImportCalibrationCodeDialog {
        id: importDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
    }

    MotionDialog {
        id: rejectDialogPopup
        // Both actions switch to local calibration. Pin the confirmed file to the
        // revision shown on opening, even if only its contents change meanwhile.
        property int revision: 0
        readonly property bool recovery: revision !== 0
        objectName: recovery ? "sharedRecoveryDialog" : "sharedRejectDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        focus: true
        // Qt Basic's backdrop in eorzea, workbench's .dialog-backdrop in classic.
        Overlay.modal: Rectangle { color: Theme.modalScrim(rejectDialogPopup.palette.shadow) }
        width: parent ? Math.min(460, parent.width - 24) : 460
        padding: 20
        closePolicy: Popup.CloseOnEscape

        background: DialogFrame {}

        contentItem: ColumnLayout {
            spacing: 12

            HeadingLabel {
                Layout.fillWidth: true
                text: rejectDialogPopup.recovery ? qsTr("备份并重置共享校准状态？") : qsTr("改为本机校准？")
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.dialogTitleSize(20)
            }

            Text {
                Layout.fillWidth: true
                text: rejectDialogPopup.recovery && section.shared
                      ? qsTr("将备份 %1 的损坏文件，再重置共享校准状态。此版本将只用本机校准，已保存的记录不受影响。若要再次获取共享校准，请点「清空校准进度」重新观察，尚未完成的本机校准进度也会清空。").arg(section.shared.recoveryTarget)
                      : section.shared && section.shared.inUse
                      ? qsTr("将停止使用当前的共享校准。如果已有可用的本机校准，会改用它记录；否则需要重新校准，完成前暂时不能自动记录。已保存的记录不受影响。"
                             + "当前游戏版本将不再使用共享校准。想重新使用时，点「清空校准进度」"
                             + "，本机尚未完成的校准进度也会一起清空。")
                      : qsTr("将取消这份共享校准的检查，继续本机校准，已有进度会保留。"
                             + "当前游戏版本将不再使用共享校准。想重新使用时，点「清空校准进度」"
                             + "，本机尚未完成的校准进度也会一起清空。")
                textFormat: Text.PlainText
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(12)
                wrapMode: Text.WordWrap
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Item { Layout.fillWidth: true }

                AppButton {
                    text: qsTr("取消")
                    onClicked: rejectDialogPopup.close()
                }

                AppButton {
                    objectName: rejectDialogPopup.recovery ? "sharedRecoveryConfirm" : "sharedRejectConfirm"
                    variant: "primary"
                    text: rejectDialogPopup.recovery ? qsTr("备份并重置") : qsTr("改为本机校准")
                    enabled: !section.rejectStopsRun && !!section.shared && !section.shared.busy
                             && rejectDialogPopup.revision === section.recoveryRevision
                             && (rejectDialogPopup.recovery || section.shared.canReject)
                    onClicked: {
                        if (!enabled || !rejectDialogPopup.visible) return
                        if (rejectDialogPopup.recovery) {
                            section.shared.resetDamagedState(rejectDialogPopup.revision)
                            section.claimBusy("recovery")
                        } else {
                            section.shared.reject()
                        }
                        rejectDialogPopup.close()
                    }
                }
            }
        }
    }
}
