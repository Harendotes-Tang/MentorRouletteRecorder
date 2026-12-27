pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls 6.8
import QtQuick.Layouts
import MentorRecorder 1.0
import "components/Lucide.js" as Lucide

ApplicationWindow {
    id: window
    readonly property bool chartsActive: window.visible && window.visibility !== Window.Minimized
    readonly property bool recordEditorOccupied: editDialog.editingActive
        || reflectionDialog.editingActive || reflectionDialog.busy
    // An editor the player can see. One parked on the record page with 「返回」 or another page
    // is not, and holds no 本次更新 back (audit 2026-11-26 L2-2).
    readonly property bool recordEditorOnScreen: (editDialog.editingActive
        && (editDialog.visible || Runtime.app.currentPage === 8))
        || reflectionDialog.editorOnScreen || reflectionDialog.busy
    // A 新增记录 form can be left behind: 「返回」, another page, minimising or the tray keep its
    // draft. Only one the player is looking at holds an automatic popup back; a parked one must
    // not swallow every 本次导随结果 / 心得 popup until it is found again (audit 2026-11-10 K1-1).
    // A window left behind the game is not looked at either (audit 2026-11-20 K1-1). The test is
    // on the application, not this window: the form's own file chooser (添加图片) is a window of
    // its own and takes the focus while the player is still working in the form (re-review
    // 2026-11-20, R4-1).
    readonly property bool manualFormOnScreen: editDialog.editingActive && window.visible
        && Application.state === Qt.ApplicationActive && window.visibility !== Window.Minimized
        && (editDialog.visible || Runtime.app.currentPage === 8)
    // offerReminder held a popup back for the form on show; it is offered again as soon as
    // the form is parked, not only when it is finished (audit 2026-11-20 K1-1).
    property bool popupHeldByManualForm: false
    onManualFormOnScreenChanged: {
        // A form that is closing re-offers through editDialog.onEditorClosed.
        if (!window.manualFormOnScreen && window.popupHeldByManualForm && editDialog.editingActive)
            window.releaseHeldPopups()
    }
    /// Lets the coordinator offer again what it marked as offered while a popup was held back.
    function releaseHeldPopups() {
        // A popup that opened meanwhile is still being answered.
        if (reflectionDialog.editingActive || reflectionDialog.busy) return
        window.popupHeldByManualForm = false
        Runtime.app.resultConfirmationClosed()
        Runtime.app.reflectionPromptClosed()
    }

    // Keep the page visible at ordinary sizes and center its working area on wide windows.
    component WorkspacePageHost: PageHost {
        required property int contentWidthLimit
        objectName: "mainWorkspacePage_" + index
        width: Math.min(parent.width, contentWidthLimit)
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.horizontalCenter: parent.horizontalCenter
    }

    width: 1280
    height: 800
    minimumWidth: 1100
    minimumHeight: 720
    // Started by the Windows Run entry (--autostart) with a system tray present:
    // the program sits in the tray until the player asks for it. Everything that
    // waits for window.visible (release notes, reminders) waits with it.
    readonly property bool startInTray: typeof Runtime.startInTray !== "undefined" ? Runtime.startInTray : false
    visible: !startInTray
    color: Theme.contentBackground
    title: qsTr("FF14 导随记录器")

    // Frameless: the 40 px chrome bar below is the title bar (drag, double
    // click to maximise) and carries its own minimise / maximise / close
    // controls; the edges resize through the platform (startSystemResize).
    flags: Qt.Window | Qt.FramelessWindowHint | Qt.WindowMinimizeButtonHint
           | Qt.WindowMaximizeButtonHint | Qt.WindowCloseButtonHint
    readonly property bool maximized: window.visibility === Window.Maximized
                                      || window.visibility === Window.FullScreen
    // For icons rendered through a data: URL (components/Lucide.js): request them
    // at device pixels so the strokes stay crisp on a scaled display.
    readonly property real pixelRatio: Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
    StatisticsFloatingWindow {
        id: statisticsFloat
        community: dashboard.communityDialog
        onDutyCommunityRequested: {
            window.bringToFront()
            dashboard.communityDialog.openFor()
        }
    }

    // UI acknowledgement is separate from the tray's delivery of this episode.
    // Source-QML fixtures predating the warning API still use the old property.
    readonly property bool recordingWarningPending: typeof Runtime.app.recording.warningPending !== "undefined"
                                                    ? Runtime.app.recording.warningPending
                                                    : Runtime.app.recording.pendingAlert
    function acknowledgeRecordingWarning() {
        if (Runtime.app.recording.acknowledgeWarning) Runtime.app.recording.acknowledgeWarning()
        else Runtime.app.recording.acknowledge()
    }
    function presentRecordingAlert() {
        if (Runtime.app.maintainerToolsVisible || !window.visible || !window.active
            || window.visibility === Window.Minimized) return
        if (recordingWarningPending && Runtime.app.recording.pendingAlert
            && Runtime.app.recording.blocked && (!recordingAlert.visible || recordingAlert.exiting))
            recordingAlert.open()
    }
    onVisibilityChanged: {
        Qt.callLater(window.presentRecordingAlert)
        Qt.callLater(updateMirrorDialog.presentOffer)
    }
    onActiveChanged: Qt.callLater(window.presentRecordingAlert)
    RecordingWarningWindow {
        id: recordingWarning
        recording: Runtime.app.recording
        anchorWindow: window
        foregroundDialogVisible: window.active && window.visible
                                 && window.visibility !== Window.Minimized && recordingAlert.visible
        mainWindowForeground: window.active && window.visible && window.visibility !== Window.Minimized
        onRecoveryShownInMainWindow: Runtime.app.showToast(qsTr("自动记录已恢复，可以继续自动记录。"))
        onDiagnosisRequested: {
            window.acknowledgeRecordingWarning()
            recordingAlert.close()
            Runtime.app.navigate(4)
            if (window.visibility === Window.Minimized) window.showNormal()
            else window.show()
            // Only the player's explicit action may bring the main window forward.
            if (Qt.platform.pluginName !== "offscreen") window.raise()
            window.requestActivate()
        }
    }
    // A note editor left open in this window when it goes to the tray would
    // hold every automatic popup back; it is put away like 稍后补录, its draft
    // kept (review L2-10).
    onVisibleChanged: {
        if (!window.visible && reflectionDialog.editingActive && !reflectionDialog.standalone && !reflectionDialog.busy)
            reflectionDialog.defer()
    }
    Connections {
        target: Runtime.app.recording
        function onChanged() {
            if (!Runtime.app.recording.blocked || !window.recordingWarningPending) recordingAlert.close()
            Qt.callLater(window.presentRecordingAlert)
        }
    }
    MotionDialog {
        id: recordingAlert
        objectName: "automaticRecordingAlert"
        anchors.centerIn: parent
        width: Math.min(520, window.width - 48)
        modal: true
        Overlay.modal: Rectangle { color: Theme.modalScrim(recordingAlert.palette.shadow) }
        title: qsTr("无法自动记录")
        padding: 24
        background: DialogFrame {}
        header: Label {
            textFormat: Text.PlainText
            text: recordingAlert.title
            color: Theme.textPrimary
            font.pixelSize: Theme.dialogTitleSize(18)
            font.bold: true
            padding: 24
        }
        closePolicy: Popup.NoAutoClose
        contentItem: ColumnLayout {
            spacing: 16
            Label {
                Layout.fillWidth: true
                text: Runtime.app.recording.message
                color: Theme.textPrimary
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton {
                    text: qsTr("查看诊断")
                    onClicked: { window.acknowledgeRecordingWarning(); recordingAlert.close(); Runtime.app.navigate(4) }
                }
                AppButton {
                    objectName: "automaticRecordingAcknowledge"
                    text: qsTr("我知道了")
                    variant: "primary"
                    onClicked: { window.acknowledgeRecordingWarning(); recordingAlert.close() }
                }
            }
        }
    }

    function toggleMaximized() {
        if (window.maximized)
            window.showNormal()
        else
            window.showMaximized()
    }

    readonly property bool suppressOnboarding: typeof Runtime.suppressOnboarding !== "undefined" ? Runtime.suppressOnboarding : false
    // 每次启动只调度一次；首次引导及业务弹窗优先，普通截图保持原画面。
    property bool releaseNotesWaiting: false
    property bool dashboardTourWaiting: false
    readonly property var releaseNotesController: typeof Runtime.releaseNotes !== "undefined" ? Runtime.releaseNotes : null
    function presentStartupPopup() {
        if ((!dashboardTourWaiting && !releaseNotesWaiting) || !window.visible || window.visibility === Window.Minimized)
            return
        // An inline editor on the record page is no overlay child, but is still being written
        // in (audit 2026-11-10 L2-1); one parked there is not (audit 2026-11-26 L2-2).
        if (baselineDialog.visible || recordingAlert.visible || window.recordEditorOnScreen)
            return
        const children = Overlay.overlay.children
        for (let i = 0; i < children.length; ++i) {
            if (children[i].visible) return
        }
        if (dashboardTourWaiting) {
            dashboardTourWaiting = false
            pageTour.start(pageTour.pages.find(entry => entry.tourPage === dashboard))
            return
        }
        releaseNotesWaiting = false
        releaseNotesDialog.open()
    }
    function openCurrentReleaseNotes() {
        if (!releaseNotesController || releaseNotesController.text.length === 0)
            return
        releaseNotesWaiting = false
        releaseNotesDialog.open()
    }
    // Polls for a moment free of overlays and editors, only while the window is on show: a
    // launch with --autostart after an update keeps the window in the tray for the whole
    // session, and the notes wait without waking the program four times a second
    // (audit 2026-12-06, L2-3).
    Timer {
        objectName: "releaseNotesPoll"
        interval: 250
        repeat: true
        running: (window.dashboardTourWaiting || window.releaseNotesWaiting)
                 && window.visible && window.visibility !== Window.Minimized
        onTriggered: window.presentStartupPopup()
    }
    readonly property bool forceBaselineDialog: typeof Runtime.forceBaselineDialog !== "undefined" ? Runtime.forceBaselineDialog : false
    readonly property bool forceDisclosure: typeof Runtime.forceDisclosure !== "undefined" ? Runtime.forceDisclosure : false
    readonly property bool forceOpenDetail: typeof Runtime.forceOpenDetail !== "undefined" ? Runtime.forceOpenDetail : false
    readonly property bool forceOpenEdit: typeof Runtime.forceOpenEdit !== "undefined" ? Runtime.forceOpenEdit : false
    readonly property bool forceOpenReflection: typeof Runtime.forceOpenReflection !== "undefined" ? Runtime.forceOpenReflection : false
    readonly property string forceDetailTab: typeof Runtime.forceDetailTab !== "undefined" ? Runtime.forceDetailTab : ""

    property string reasonAction: ""
    property string reasonDialogError: ""
    property bool reasonSubmitting: false
    // The run the 原因 dialog's request was sent for. A reply names only its
    // kind and run (a failure not even that), so the dialog takes a success
    // only for its own action and run, and a failure only while its request is
    // out: a 通关 answered in 本次导随结果 meanwhile is not its reply (review
    // OK-6 / OL-5). Both are taken when the dialog opens: the action is sent
    // for the record and the revision the user was looking at, never for a
    // revision that arrived while the reason was typed (review L1-3).
    property string reasonRunId: ""
    property int reasonRevision: -1

    // npcap_installed is in every capture status; without one (no pipe, a
    // failed read) the side panel claims nothing about Npcap (review K2-1).
    readonly property bool npcapKnown: Runtime.app.backendConnected && Runtime.app.captureStatus.npcap_installed !== undefined

    // Colour of the title bar's Collector dot; the state comes from
    // CollectorProcess through AppController.
    function collectorColor() {
        switch (Runtime.app.collectorState) {
        case "running":
        case "reused": return Theme.green
        case "starting": return Theme.accent
        case "missing":
        case "exited": return Theme.orange
        default: return Theme.neutral400
        }
    }

    // "监听中" only while something is actually being decoded: a capture started
    // after the client logged in stays RUNNING and decodes nothing
    // (docs/live-validation-guide.md section 6).
    function captureBadgeText() {
        if (Runtime.app.maintainerToolsVisible) return Runtime.app.captureModeCompactText
        return Runtime.app.recording.state === "listening" ? qsTr("自动监听中")
             : Runtime.app.recording.silent ? qsTr("读不到游戏数据")
             : Runtime.app.recording.state === "waiting" ? qsTr("等待游戏")
             : Runtime.app.recording.state === "choosing_game" ? qsTr("等待选择游戏")
             : Runtime.app.recording.state === "calibrating" ? qsTr("校准中")
             : Runtime.app.recording.state === "calibration_ready" ? qsTr("待核对")
             : Runtime.app.recording.state === "calibration_blocked" ? qsTr("无法自动记录")
             // The page badge's words for the same states (audit 2026-11-03 K1-7).
             : Runtime.app.recording.state === "recovering" ? qsTr("自动寻找网络路径")
             : Runtime.app.recording.state === "observing" ? qsTr("采证中")
             : Runtime.app.recording.blocked ? qsTr("无法自动记录") : qsTr("检查中")
    }

    // Green claims that something is being recorded, so it is reserved for the
    // listening state; states needing attention are amber, the rest neutral.
    function captureBadgeColor() {
        return Runtime.app.recording.attention ? Theme.orange
             : Runtime.app.recording.state === "listening" ? Theme.green : Theme.neutral400
    }

    property int recordWorkspaceReturnPage: 0
    // Keep the editors and any parked drafts after the first visit.
    readonly property RecordWorkspacePage recordWorkspace: workspaceLoader.item as RecordWorkspacePage
    function showRecordWorkspace() {
        workspaceLoader.active = true
        if (Runtime.app.currentPage !== 8)
            recordWorkspaceReturnPage = Runtime.app.currentPage
        window.bringToFront()
        Runtime.app.navigate(8)
    }
    function leaveRecordWorkspace() {
        if (Runtime.app.currentPage === 8 && !editDialog.inlineActive && !reflectionDialog.inlineActive)
            Runtime.app.navigate(recordWorkspaceReturnPage)
    }
    // Keep the last controls reachable when the recording notice covers a page.
    function noticeOverlap(page: Item): real {
        if (!recordingNotice.visible) return 0
        // Mapping coordinates alone does not track the items' size changes.
        Theme.trackBindingDependency(recordingNotice.height)
        Theme.trackBindingDependency(window.height)
        Theme.trackBindingDependency(window.width)
        return Math.max(0, page.height - page.mapFromItem(recordingNotice, 0, 0).y)
    }

    function openCreateDialog() {
        if (editDialog.editingActive || reflectionDialog.editingActive) {
            window.raiseEditorHost()
            return
        }
        editDialog.inlinePresentation = true
        window.showRecordWorkspace()
        editDialog.openForCreate()
    }

    function openCorrectDialog() {
        if (!Runtime.app.hasSelection)
            return
        if (editDialog.editingActive || reflectionDialog.editingActive) {
            window.raiseEditorHost()
            return
        }
        editDialog.inlinePresentation = false
        editDialog.openForRun(Runtime.app.selectedRun)
    }

    // Used by the dashboard's 导随心得 panel and the history detail panel. The
    // automatic prompt after a COMPLETED run goes through openForPrompt, which
    // tells the controller whether it really opened.
    function openReflection(run, kicker) {
        // The editor is open for a record already, maybe in the popup beside
        // the float: show it rather than doing nothing (audit 2026-11-03 K1-5).
        if (window.recordEditorOccupied) {
            window.raiseEditorHost()
            return
        }
        prepareReflection(false, false)
        reflectionDialog.openForRun(run, kicker || "")
    }

    function prepareReflection(independent, automatic) {
        recoveryNotice.hide()
        reflectionDialog.standalone = independent
        reflectionDialog.inlinePresentation = !independent
        reflectionDialog.automaticOpen = automatic
        reflectionDialog.automaticKind = ""
        reflectionDialog.parent = independent ? recoveryReminder.contentItem : Overlay.overlay
        if (independent) recoveryReminder.prepare(!automatic)
        else window.showRecordWorkspace()
    }

    function offerReminder(run, kind) {
        if (!Runtime.app.recovery.identityVerified) return
        const mode = typeof Runtime.settings !== "undefined" && Runtime.settings.promptPresentation
                     ? Runtime.settings.promptPresentation : "window"
        // 独立小窗 always opens the popup; 浮窗提示 opens it beside the float
        // while the float is up and otherwise only keeps the prompt in 待处理,
        // as 仅保留待办 always does (review L2-8).
        const silent = mode === "floating" ? !statisticsFloat.visible : mode !== "window"
        if (silent) {
            if (kind === "result") Runtime.app.resultConfirmationDeferred(run.run_id)
            else Runtime.app.reflectionPromptDeferred(run.run_id)
            return
        }
        // A note editor parked on the record page (补录笔记 → 返回) is put away like 稍后补录,
        // its draft kept, as when the window goes to the tray: it must not hold every popup
        // back until it is found again (audit 2026-11-26 L2-2). The popup is the same editor.
        if (reflectionDialog.editingActive && !reflectionDialog.editorOnScreen
            && !reflectionDialog.standalone && !reflectionDialog.busy)
            reflectionDialog.defer()
        if (reflectionDialog.editingActive || reflectionDialog.busy) return
        if (window.manualFormOnScreen) {
            window.popupHeldByManualForm = true
            return
        }
        prepareReflection(true, true)
        if (kind === "result") reflectionDialog.openForResultPrompt(run)
        else reflectionDialog.openForPrompt(run, qsTr("刚刚完成"))
    }

    /// Bring this window forward. showNormal() only restores a hidden or
    /// minimised window; a maximised one stays maximised (review K1-6).
    function bringToFront() {
        if (!window.visible)
            window.show()
        else if (window.visibility === Window.Minimized)
            window.showNormal()
        // Offscreen has no stacking operation, but it still supports focus activation.
        if (Qt.platform.pluginName !== "offscreen") window.raise()
        window.requestActivate()
    }

    /// The editor is open, possibly for another record: show where it is
    /// rather than doing nothing (review K1-7).
    function raiseEditorHost() {
        // The popup beside the float is the only editor outside this window. Its parent is
        // left pointing at that window after it closes, so it is asked for only while the
        // popup is open; 手动修正 shown as a dialog is in this window (audit 2026-11-10 K1-3).
        if (editDialog.inlineActive || reflectionDialog.inlineActive) {
            window.showRecordWorkspace()
        } else if (reflectionDialog.standalone && reflectionDialog.editingActive) {
            recoveryReminder.show()
            if (Qt.platform.pluginName !== "offscreen") recoveryReminder.raise()
            recoveryReminder.requestActivate()
        } else {
            window.bringToFront()
        }
    }

    Connections {
        target: Runtime.app.recovery
        function onScopeChanging() {
            recoveryInbox.close()
            recoveryNotice.hide()
            if (reasonDialog.visible) {
                window.reasonSubmitting = false
                window.reasonRunId = ""
                reasonDialog.close()
            }
        }
        function onInboxRequested() {
            // The inbox is only a list and needs no editor: an editor left open, even a form
            // parked with 「返回」, does not turn 待处理 into "show the editor". Only an editor
            // open as a dialog in this window is shown instead of a second modal over it, and
            // opening an item still brings the open editor forward (onOpenRequested; audit
            // 2026-11-26 K1-2).
            if (editDialog.visible || (reflectionDialog.visible && !reflectionDialog.standalone)) {
                window.raiseEditorHost()
                return
            }
            window.bringToFront()
            recoveryInbox.open()
            Runtime.app.recovery.refresh()
        }
        function onOpenRequested(run, kind) {
            // The popup's pager: the open window takes the record it asked for.
            if (reflectionDialog.editingActive && reflectionDialog.pendingSwitchId.length > 0
                && reflectionDialog.pendingSwitchId === run.run_id) {
                reflectionDialog.switchTo(run, kind)
                return
            }
            // Another record's open supersedes the page read still out: its
            // reply is dropped, so nothing is awaited any more (audit 2026-11-03 L2-4).
            reflectionDialog.pendingSwitchId = ""
            if (window.recordEditorOccupied) {
                window.raiseEditorHost()
                return
            }
            // Opened by the player: not reported to the controller as an automatic question.
            window.prepareReflection(false, false)
            if (kind === "result") reflectionDialog.openForResult(run)
            else reflectionDialog.openForRun(run, qsTr("继续处理"))
        }
    }

    function openShare(run) {
        reflectionShareDialog.openForRun(run)
    }

    function openImportDialog() {
        Runtime.app.refreshAchievementRegions()
        importLoader.active = true
        const dialog = importLoader.item as ImportRecordsDialog
        if (dialog)
            dialog.openDialog()
    }

    Connections {
        target: Runtime.app
        function onCurrentPageChanged() {
            // A warning or reminder may take the user elsewhere during a tour.
            window.dashboardTourWaiting = false
            if (pageTour.visible && (pageTour.choosing || pageTour.chapter.index !== Runtime.app.currentPage))
                pageTour.close()
            if (typeof Runtime.reflections !== "undefined")
                Runtime.reflections.setActive(Runtime.app.currentPage === 7)
        }
        function onReflectionSaved(runId) {
            if (typeof Runtime.reflections !== "undefined")
                Runtime.reflections.reload()
        }
    }

    // Every reason-carrying action shares one dialog: 软删除 / 恢复 / 撤销修正 /
    // 确认复核. All four are refused by the Collector without a reason
    // (ERR_REASON_REQUIRED), so none of them may have a one-click path.
    function reasonDialogTitle(actionName) {
        switch (actionName) {
        case "restore": return qsTr("恢复记录")
        case "undo": return qsTr("撤销上一次修正")
        case "review": return qsTr("确认待复核记录")
        default: return qsTr("删除记录")
        }
    }

    function reasonDialogHint(actionName) {
        switch (actionName) {
        case "restore":
            return qsTr("恢复后，这条记录会重新显示在历史记录中，并按原有规则参与统计。")
        case "undo":
            return qsTr("撤销后，上次修正的内容会恢复为修改前的值。此次撤销也会留在修改记录中，"
                        + "既有的修正记录不会被删除。")
        case "review":
            return qsTr("确认表示你已核对这条记录。结果不会被改写，"
                        + "只会取消“待复核”标记，并记入修改记录。"
                        + "要改成“通关”或“离开”，请用“手动修正”填写结果。")
        default:
            return qsTr("删除后，这条记录会移到“已删除”，不再计入默认统计。永久删除前仍可恢复；自动清理期限可在设置中查看。")
        }
    }

    function reasonDialogConfirm(actionName) {
        switch (actionName) {
        case "restore": return qsTr("确认恢复")
        case "undo": return qsTr("确认撤销")
        case "review": return qsTr("确认已复核")
        default: return qsTr("确认删除")
        }
    }

    function openReasonDialog(actionName) {
        if (!Runtime.app.hasSelection)
            return
        reasonAction = actionName
        reasonDialogError = ""
        reasonSubmitting = false
        reasonRunId = Runtime.app.selectedRun.run_id || ""
        reasonRevision = Runtime.app.selectedRun.revision !== undefined ? Number(Runtime.app.selectedRun.revision) : -1
        reasonField.text = ""
        reasonDialog.title = window.reasonDialogTitle(actionName)
        reasonDialog.open()
    }

    Connections {
        target: Runtime.app

        // Both dialogs stay open until the Collector answers, so its refusal is
        // shown in the form the user is looking at; the toast only repeats it.
        // A refusal names the kind and the run of the request it answers, so a
        // form takes only its own - not one from 本次导随结果 or 设置 meanwhile
        // (review DT3-X1).
        function onMutationFailed(code, message, kind, runId, neverSent, uncertain) {
            const text = Runtime.app.errorText(message, code)
            if (reasonDialog.visible && window.reasonSubmitting
                && kind === window.reasonAction && runId === window.reasonRunId) {
                window.reasonDialogError = text
                window.reasonSubmitting = false
            }
            if (editDialog.editingActive && (kind === "create" || kind === "correct")) {
                editDialog.rejectSubmission(runId, code, text, neverSent, uncertain)
            }
            // The guide sends only while no other baseline save is out, and nothing
            // else can send one while it is open: a baseline refusal now is its own.
            // It stays open with what was typed (audit 2026-10-03, DT6-X1).
            if (baselineDialog.saving && kind === "baseline") {
                baselineDialog.saving = false
                baselineDialog.errorText = text
            }
        }

        // Only its own accepted save ends the guide, and only then is the first
        // run answered.
        function onBaselineSaved(goal, baseline) {
            if (!baselineDialog.saving)
                return
            baselineDialog.saving = false
            if (Runtime.app.firstRun && Runtime.app.currentPage === 0 && !baselineDialog.reopened
                    && !window.suppressOnboarding && !window.forceBaselineDialog)
                window.dashboardTourWaiting = true
            Runtime.app.completeFirstRun()
            baselineDialog.close()
        }

        function onMutationSucceeded(kind, runId, revision, auditEventId) {
            if (kind === "create" || kind === "correct") {
                // 回应带着它属于哪一条记录，交由对话框核对后才生效：迟到的回应
                // 不能把用户此刻正在填的另一张表单静默关掉（审查第 4 条）。
                if (!editDialog.acceptSubmission(runId))
                    return
                if (kind === "create" && !editDialog.inlinePresentation)
                    Runtime.app.navigate(1)
                return
            }
            // The 原因 actions answer with their own name as the kind.
            if (!reasonDialog.visible || !window.reasonSubmitting
                || kind !== window.reasonAction || runId !== window.reasonRunId)
                return
            window.reasonSubmitting = false
            reasonDialog.close()
        }
    }

    // DUTY_RESULT arrived and the run has no reflection yet: ask for one now.
    Connections {
        target: Runtime.app
        ignoreUnknownSignals: true

        function onReflectionPromptRequested(run) {
            window.offerReminder(run, "reflection")
        }
        function onResultConfirmationRequested(run) { window.offerReminder(run, "result") }
    }

    Rectangle {
        id: shell

        anchors.fill: parent
        radius: 0
        border.width: 0
        clip: true

        color: Theme.contentBackground

        // The two radial washes over --color-bg, painted on a Canvas because
        // Rectangle.gradient is linear only. The ellipses come from scaling the
        // context; the stops copy the CSS (colour at the centre, transparent
        // at 70 %).
        Canvas {
            id: backdropWash
            objectName: "backdropWash"
            anchors.fill: parent

            readonly property color topWash: Theme.washTop
            readonly property color bottomWash: Theme.washBottom
            readonly property real bottomRadiusX: Theme.washBottomRadiusX
            readonly property real bottomRadiusY: Theme.washBottomRadiusY
            onTopWashChanged: requestPaint()
            onBottomWashChanged: requestPaint()
            onBottomRadiusXChanged: requestPaint()
            onBottomRadiusYChanged: requestPaint()
            onWidthChanged: requestPaint()
            onHeightChanged: requestPaint()

            function rgba(color, alpha) {
                return "rgba(" + Math.round(color.r * 255) + "," + Math.round(color.g * 255) + ","
                       + Math.round(color.b * 255) + "," + alpha + ")"
            }

            function wash(ctx, cx, cy, rx, ry, color) {
                ctx.save()
                ctx.translate(cx, cy)
                ctx.scale(1, ry / rx)
                const gradient = ctx.createRadialGradient(0, 0, 0, 0, 0, rx)
                gradient.addColorStop(0, rgba(color, color.a))
                gradient.addColorStop(0.7, rgba(color, 0))
                ctx.fillStyle = gradient
                const stretch = rx / ry
                ctx.fillRect(-cx, -cy * stretch, width, height * stretch)
                ctx.restore()
            }

            onPaint: {
                const ctx = getContext("2d")
                ctx.reset()
                ctx.clearRect(0, 0, width, height)
                wash(ctx, width * 0.5, -height * 0.2, 1000, 600, topWash)
                wash(ctx, width, height, bottomRadiusX, bottomRadiusY, bottomWash)
            }
        }


        // The recording notice: a card floating over the page rather than a strip
        // in the window chrome, so it reads as a message from the software.
        Rectangle {
            id: recordingNotice
            objectName: "automaticRecordingBanner"

            readonly property string message: Runtime.app.recording.message
            // Dismissal lasts until the software has something else to say: the
            // serial moves then, and not on a language switch, which re-renders the
            // same message in other words. The same trouble come back later is
            // said again; matching the text kept it away until a restart, unless
            // the language changed (review 2026-12-16).
            property int dismissedSerial: -1
            readonly property bool dismissedNow: recordingNotice.dismissedSerial === Runtime.app.recording.messageSerial

            visible: !Runtime.app.maintainerToolsVisible
                     && (Runtime.app.recording.attention || Runtime.app.recording.retryAvailable)
                     && !recordingNotice.dismissedNow
            // Bottom right, clear of the page title and of the sidebar: the notice
            // must not cover the heading of the page it is talking about.
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.rightMargin: 20
            anchors.bottomMargin: 20
            width: Math.min(720, parent.width - 260)
            height: noticeRow.implicitHeight + 24
            radius: Theme.radiusM
            color: Theme.surface
            border.color: Theme.orange
            border.width: 1
            z: 50

            RowLayout {
                id: noticeRow
                anchors.fill: parent
                anchors.margins: 12
                spacing: 10

                Text {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignVCenter
                    text: recordingNotice.message
                    textFormat: Text.PlainText
                    color: Theme.orangeText
                    wrapMode: Text.WordWrap
                    font.pixelSize: Theme.fs(12)
                }
                AppButton {
                    objectName: "calibrationBannerConfirmButton"
                    visible: Runtime.app.calibration.state === "READY"
                    variant: "primary"
                    text: qsTr("核对并启用")
                    onClicked: calibrationDialog.openDialog()
                }
                AppButton {
                    visible: Runtime.app.recording.retryAvailable
                    text: qsTr("重试自动记录")
                    onClicked: Runtime.app.recording.retry()
                }
                AppButton { text: qsTr("查看诊断"); onClicked: Runtime.app.navigate(4) }
                AppButton {
                    objectName: "automaticRecordingNoticeDismiss"
                    text: qsTr("收起")
                    onClicked: recordingNotice.dismissedSerial = Runtime.app.recording.messageSerial
                }
            }
        }

        // Resize grips of the frameless window: 6 px on each edge and corner,
        // handed to the platform so Windows snapping keeps working.
        Repeater {
            model: [
                { e: Qt.LeftEdge, x: 0, y: 6, w: 6, h: -12, c: Qt.SizeHorCursor },
                { e: Qt.RightEdge, x: -6, y: 6, w: 6, h: -12, c: Qt.SizeHorCursor },
                { e: Qt.TopEdge, x: 6, y: 0, w: -12, h: 6, c: Qt.SizeVerCursor },
                { e: Qt.BottomEdge, x: 6, y: -6, w: -12, h: 6, c: Qt.SizeVerCursor },
                { e: Qt.TopEdge | Qt.LeftEdge, x: 0, y: 0, w: 6, h: 6, c: Qt.SizeFDiagCursor },
                { e: Qt.BottomEdge | Qt.RightEdge, x: -6, y: -6, w: 6, h: 6, c: Qt.SizeFDiagCursor },
                { e: Qt.TopEdge | Qt.RightEdge, x: -6, y: 0, w: 6, h: 6, c: Qt.SizeBDiagCursor },
                { e: Qt.BottomEdge | Qt.LeftEdge, x: 0, y: -6, w: 6, h: 6, c: Qt.SizeBDiagCursor }
            ]

            delegate: MouseArea {
                required property var modelData
                z: 1000
                visible: !window.maximized
                x: modelData.x < 0 ? shell.width + modelData.x : modelData.x
                y: modelData.y < 0 ? shell.height + modelData.y : modelData.y
                width: modelData.w < 0 ? shell.width + modelData.w : modelData.w
                height: modelData.h < 0 ? shell.height + modelData.h : modelData.h
                cursorShape: modelData.c
                acceptedButtons: Qt.LeftButton
                onPressed: (mouse) => {
                    mouse.accepted = true
                    window.startSystemResize(modelData.e)
                }
            }
        }

        ColumnLayout {
            id: shellColumn
            anchors.fill: parent
            spacing: 0

            // Frameless window: the title bar is drawn here; the simulated window controls follow below.
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 40
                border.width: 0

                gradient: Gradient {
                    GradientStop { position: 0.0; color: Theme.titlebarTop }
                    GradientStop { position: 1.0; color: Theme.titlebarBottom }
                }

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 1
                    color: Theme.eorzea ? Theme.gold3 : Theme.border
                }

                // Harendotes: the flame -> old gold line of its panels, along
                // the bar's lower edge.
                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 1
                    visible: Theme.harendotes
                    gradient: Gradient {
                        orientation: Gradient.Horizontal
                        GradientStop { position: 0.0; color: Theme.accent }
                        GradientStop { position: 0.45; color: Theme.oldGold }
                        GradientStop { position: 1.0; color: Theme.clear(Theme.oldGold) }
                    }
                }

                // Title-bar behaviour of the frameless window. Sits under the
                // row so the buttons keep priority.
                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton
                    onPressed: (mouse) => {
                        mouse.accepted = true
                        window.startSystemMove()
                    }
                    onDoubleClicked: window.toggleMaximized()
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 14
                    anchors.rightMargin: 8
                    spacing: 12

                    // The gilded diamond of the prototype's title bar.
                    Item {
                        Layout.preferredWidth: 14
                        Layout.preferredHeight: 14
                        visible: Theme.eorzea

                        Rectangle {
                            anchors.centerIn: parent
                            width: 11
                            height: 11
                            rotation: 45
                            color: "transparent"
                            border.width: 1.5
                            border.color: Theme.titlebarMark

                            Rectangle {
                                anchors.centerIn: parent
                                width: 5
                                height: 5
                                color: Theme.titlebarMark
                            }
                        }
                    }

                    RowLayout {
                        spacing: 8

                        Text {
                            text: qsTr("导随记录器")
                            color: Theme.titlebarBrand
                            font.family: Theme.headingFamilyFor(text)
                            font.pixelSize: Theme.fs(12)
                            font.bold: true
                            // letter-spacing: .1em in the prototype's title bar.
                            font.letterSpacing: Theme.eorzea ? 1.2 : 0
                        }

                        // 版本号常驻标题栏：确认所用版本无需查看安装包或导出诊断报告。
                        Text {
                            objectName: "titleBarVersion"
                            textFormat: Text.PlainText
                            text: "v" + Runtime.app.appVersion
                            color: Theme.titlebarTextSecondary
                            font.pixelSize: Theme.fs(11)
                            font.letterSpacing: 0.3
                        }
                    }

                    Item {
                        Layout.fillWidth: true
                    }

                    // Collector status: the state dot, then the full lifecycle
                    // sentence including the restart countdown after a crash.
                    Rectangle {
                        Layout.preferredHeight: 8
                        Layout.preferredWidth: 8
                        radius: Theme.eorzea ? Theme.radiusXxs : 4
                        color: window.collectorColor()
                    }

                    Text {
                        id: collectorStatusLabel
                        objectName: "titleBarCollectorStatus"
                        text: Runtime.app.collectorStatusText
                        textFormat: Text.PlainText
                        color: Theme.titlebarTextSecondary
                        font.pixelSize: Theme.fs(11)
                        font.features: ({ "tnum": 1 })
                        elide: Text.ElideRight
                        Layout.maximumWidth: 420
                        // A refused start explains itself in several sentences; the bar
                        // has room for the first, the rest is a hover away.
                        AppToolTip {
                            objectName: "titleBarCollectorStatusToolTip"
                            visible: collectorStatusHover.hovered && collectorStatusLabel.truncated
                            maxTextWidth: 460
                            text: collectorStatusLabel.text
                        }
                        HoverHandler { id: collectorStatusHover }
                    }

                    // `.ev-pill`: a 采证 round in progress, with its clock; the page
                    // is one click away from anywhere.
                    EvidenceClock { id: evidenceClock }
                    AppButton {
                        objectName: "evidenceTitlePill"
                        visible: Runtime.app.validationActive
                        compact: true
                        variant: "secondary"
                        text: qsTr("采证中") + "  " + evidenceClock.elapsedText
                        onClicked: {
                            Runtime.app.navigate(4)
                            capturePage.openObservationGuide()
                        }
                        Accessible.description: qsTr("打开新区服采证")
                    }

                    AppButton {
                        id: themeToggleButton
                        objectName: "themeToggleButton"
                        compact: true
                        variant: "inverse"
                        text: Runtime.app.dark ? qsTr("浅色") : qsTr("深色")
                        iconName: Runtime.app.dark ? "sun" : "moon"
                        onClicked: window.revealThemeChange(function() { Runtime.app.toggleTheme() },
                                                            themeToggleButton)
                    }

                    // Window controls (frameless window).
                    AppButton {
                        objectName: "statisticsFloatingWindowButton"
                        compact: true
                        variant: Runtime.app.statisticsOverlay.visible ? "primary" : "secondary"
                        text: Runtime.app.statisticsOverlay.locked ? qsTr("解锁浮窗") : qsTr("统计浮窗")
                        iconName: Runtime.app.statisticsOverlay.locked ? "lock-open" : "chart-column"
                        onClicked: {
                            if (Runtime.app.statisticsOverlay.locked) Runtime.app.statisticsOverlay.unlock()
                            else Runtime.app.statisticsOverlay.toggle()
                        }
                    }

                    Row {
                        spacing: 2
                        Layout.leftMargin: 6

                        Repeater {
                            model: [
                                { icon: "minus", action: "min" },
                                { icon: "square", action: "max" },
                                { icon: "x", action: "close" }
                            ]

                            delegate: Rectangle {
                                id: control
                                required property var modelData
                                readonly property bool isClose: modelData.action === "close"
                                width: 36
                                height: 28
                                radius: Theme.radiusS
                                color: controlArea.containsMouse
                                       ? (isClose ? "#e81123" : Theme.titlebarFill)
                                       : "transparent"

                                Image {
                                    anchors.centerIn: parent
                                    width: 14
                                    height: 14
                                    sourceSize: Qt.size(28, 28)
                                    source: Lucide.source(control.modelData.action === "max" && window.maximized
                                                          ? "copy" : control.modelData.icon,
                                                          controlArea.containsMouse && control.isClose
                                                          ? "#ffffff" : Theme.titlebarText)
                                }

                                MouseArea {
                                    id: controlArea
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    onClicked: {
                                        if (control.modelData.action === "min")
                                            window.showMinimized()
                                        else if (control.modelData.action === "max")
                                            window.toggleMaximized()
                                        else
                                            window.close()
                                    }
                                }
                            }
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0

                Rectangle {
                    id: sidebar

                    Layout.preferredWidth: 200
                    Layout.fillHeight: true
                    border.width: 0

                    gradient: Gradient {
                        GradientStop { position: 0.0; color: Theme.chromeTop }
                        GradientStop { position: 1.0; color: Theme.chromeBottom }
                    }

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 8

                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.topMargin: 10
                            Layout.leftMargin: 6
                            Layout.rightMargin: 6
                            spacing: 2

                            HeadingLabel {
                                Layout.topMargin: 2
                                text: qsTr("导随\n记录器")
                                font.pixelSize: Theme.fs(22)
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                Layout.topMargin: 12
                                Layout.preferredHeight: 1

                                gradient: Gradient {
                                    orientation: Gradient.Horizontal
                                    GradientStop {
                                        position: 0.0
                                        color: Theme.eorzea ? Theme.ruleAccent : Theme.border
                                    }
                                    GradientStop {
                                        position: 1.0
                                        color: "transparent"
                                    }
                                }
                            }
                        }

                        // The entries sit in a layout of their own inside a plain item,
                        // so the plate behind the current one is not one of its rows.
                        Item {
                            Layout.fillWidth: true
                            Layout.topMargin: 6
                            implicitHeight: pageNav.implicitHeight

                            NavPlate {
                                objectName: "navCurrentPlate"
                                width: parent.width
                                target: {
                                    // Delegate highlights update separately. Select the destination from one page value.
                                    const page = Runtime.app.currentPage
                                    const row = pageEntries.model.findIndex(entry => entry.index === page)
                                    const entry = row >= 0 && row < pageEntries.count ? pageEntries.itemAt(row) : null
                                    return entry && entry.visible ? entry : null
                                }
                            }

                            ColumnLayout {
                                id: pageNav
                                anchors.left: parent.left
                                anchors.right: parent.right
                                spacing: 2

                                Repeater {
                                    id: pageEntries
                                    // Lucide icons (components/Lucide.js) where the
                                    // prototype had 01-06.
                                    model: [
                                        { index: 0, icon: "layout-dashboard", tourPage: dashboard, label: qsTr("总览"),
                                          hint: qsTr("检查捕获状态，补录场次，查看成就进度") },
                                        { index: 1, icon: "history", tourPage: historyPage, label: qsTr("历史记录"),
                                          hint: qsTr("筛选场次、查看详情和导出记录") },
                                        { index: 7, icon: "notebook-pen", tourPage: reflectionsPage, label: qsTr("全部心得"),
                                          hint: qsTr("查找心得，生成分享图片") },
                                        { index: 2, icon: "swords", tourPage: dungeonsPage, label: qsTr("副本统计"),
                                          hint: qsTr("查看副本排行，调整通关占比图") },
                                        { index: 3, icon: "chart-column", tourPage: jobsPage, label: qsTr("职业统计"),
                                          hint: qsTr("查看职能分布，对比各职业完成率") },
                                        { index: 4, icon: "activity", tourPage: capturePage, label: qsTr("捕获诊断"),
                                          hint: qsTr("排查自动记录问题，导出诊断报告") },
                                        { index: 5, icon: "settings", tourPage: settingsPage, label: qsTr("设置"),
                                          hint: qsTr("调整界面、语音播报和成就目标") },
                                        { index: 6, icon: "clipboard-check", label: qsTr("对照核对") }
                                    ]

                                    delegate: NavItem {
                                        required property var modelData

                                        objectName: "mainNavPage_" + modelData.index
                                        visible: modelData.index !== 6 || Runtime.app.maintainerToolsVisible
                                        Layout.fillWidth: true
                                        iconName: modelData.icon
                                        label: modelData.label
                                        current: modelData.index === Runtime.app.currentPage
                                        plateExternal: true
                                        onClicked: Runtime.app.navigate(modelData.index)
                                    }
                                }
                            }
                        }

                        Item {
                            Layout.fillHeight: true
                        }

                        NavItem {
                            objectName: "feedbackEntry"
                            Layout.fillWidth: true
                            iconName: "flag"
                            label: qsTr("意见反馈")
                            onClicked: feedbackDialog.open()
                        }

                        // .status-panel: its own tint and border so it reads
                        // as a plate on the chrome rather than a nav card.
                        Card {
                            id: sidebarStatus
                            Layout.fillWidth: true
                            padding: 12
                            spacing: 7
                            flat: true
                            // Eorzea keeps the plate bare; harendotes frames it
                            // like its cards (the flame -> gold diagonal frame).
                            decorated: Theme.harendotes
                            fillColor: Theme.statusPanelBackground
                            borderColor: Theme.statusPanelBorder
                            borderWidth: 1

                            FontMetrics {
                                id: statusMetrics
                                font.pixelSize: Theme.fs(11)
                            }

                            Repeater {
                                id: statusRows
                                // Share one column across translated labels, including キャプチャ.
                                readonly property real labelWidth: {
                                    let widest = 0
                                    for (const row of statusRows.rows)
                                        widest = Math.max(widest, statusMetrics.advanceWidth(row.key))
                                    return Math.ceil(widest)
                                }

                                // Three rows only: FF14 / Npcap / 捕获. Collector, 协议 and
                                // 当前场次 belong to the capture page and the dashboard's
                                // 当前导随 card. Update the three slots in place on each poll.
                                model: rows.length
                                readonly property var rows: [
                                    { icon: "gamepad-2", key: qsTr("FF14"), value: Runtime.app.gameSelection.selectionRequired && Runtime.app.gameSelection.choices.length > 0 ? qsTr("待选择") : Runtime.app.ffxivRunning ? qsTr("运行中") : qsTr("未运行"), color: Runtime.app.gameSelection.selectionRequired && Runtime.app.gameSelection.choices.length > 0 ? Theme.orange : Runtime.app.ffxivRunning ? Theme.green : Theme.neutral400 },
                                    // Without a capture status nothing is known about Npcap (review K2-1).
                                    { icon: "network", key: qsTr("Npcap"), value: !window.npcapKnown ? Runtime.fmt.dash() : Runtime.app.npcapInstalled ? qsTr("就绪") : qsTr("未安装"), color: !window.npcapKnown ? Theme.neutral400 : Runtime.app.npcapInstalled ? Theme.green : Theme.orange },
                                    { icon: "radio", key: qsTr("捕获"), value: window.captureBadgeText(), color: window.captureBadgeColor() }
                                ]

                                delegate: RowLayout {
                                    id: statusRow
                                    required property int index
                                    readonly property var modelData: statusRows.rows[index]

                                    Layout.fillWidth: true
                                    // Tighter than the prototype's 8: the icon column
                                    // must not cost the value its room (无法自动记录).
                                    spacing: 6

                                    // The row's Lucide icon is the status light: drawn in
                                    // the state colour.
                                    Image {
                                        objectName: "statusIcon"
                                        visible: Lucide.has(statusRow.modelData.icon)
                                        Layout.preferredWidth: 14
                                        Layout.preferredHeight: 14
                                        Layout.alignment: Qt.AlignVCenter
                                        sourceSize: Qt.size(Math.round(14 * window.pixelRatio), Math.round(14 * window.pixelRatio))
                                        source: visible ? Lucide.source(statusRow.modelData.icon, statusRow.modelData.color) : ""
                                        fillMode: Image.PreserveAspectFit
                                        smooth: true
                                    }

                                    Text {
                                        objectName: "sidebarLabel_" + statusRow.modelData.icon
                                        Layout.minimumWidth: statusRows.labelWidth
                                        textFormat: Text.PlainText
                                        text: statusRow.modelData.key
                                        color: Theme.textSecondary
                                        font: statusMetrics.font
                                    }

                                    // Let longer states grow the card, including network recovery.
                                    Text {
                                        Layout.fillWidth: true
                                        textFormat: Text.PlainText
                                        objectName: "sidebarValue_" + statusRow.modelData.icon
                                        text: statusRow.modelData.value
                                        color: Theme.textPrimary
                                        font.pixelSize: Theme.fs(11)
                                        font.bold: true
                                        wrapMode: Text.Wrap
                                    }
                                }
                            }
                        }
                    }
                }

                Rectangle {
                    Layout.preferredWidth: 1
                    Layout.fillHeight: true
                    color: Theme.eorzea ? Theme.gold3 : Theme.border
                }

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true

                    Item {
                        anchors.fill: parent
                        anchors.leftMargin: 28
                        anchors.rightMargin: 28
                        anchors.topMargin: 22
                        anchors.bottomMargin: 32

                        PageHost {
                            index: 0
                            anchors.fill: parent

                        DashboardPage {
                            presentationActive: window.chartsActive
                            id: dashboard
                            captureStatus: sidebarStatus
                            anchors.fill: parent
                            // Keep the scrollbar in the shell's outer gutter.
                            anchors.rightMargin: -16
                            onOpenManualRequested: window.openCreateDialog()
                            onOpenCaptureRequested: Runtime.app.navigate(4)
                            // 成就卡片上的「修改」：要改的是安装前已完成次数，所以打开
                            // 设置 · 成就，光标放进那个输入框。
                            onOpenSettingsRequested: {
                                Runtime.app.navigate(5)
                                settingsPage.editBaseline()
                            }
                            onOpenReflectionsRequested: Runtime.app.navigate(7)
                            onReflectRequested: function(run, kicker) {
                                window.openReflection(run, kicker)
                            }
                            onOpenRunHistoryRequested: function(run) {
                                historyPage.detailTab = "refl"
                                if (Runtime.app.openHistoryForRun)
                                    Runtime.app.openHistoryForRun(run)
                                else {
                                    Runtime.app.navigate(1)
                                    Runtime.app.selectRun(run)
                                }
                            }
                        }
                        }

                        WorkspacePageHost {
                            index: 1
                            contentWidthLimit: 1440

                        HistoryPage {
                            id: historyPage
                            tourActive: pageTour.visible && !pageTour.choosing && pageTour.chapter.tourPage === historyPage

                            anchors.fill: parent
                            // The notice floats over the page's bottom-right corner,
                            // where the pagination row is. Whatever of the page lies
                            // below the notice's top edge is kept clear of rows, so a
                            // full page and its pager stay visible while it shows.
                            reservedBottom: window.noticeOverlap(historyPage)
                            onOpenManualRequested: window.openCreateDialog()
                            onOpenImportRequested: window.openImportDialog()
                            onHelpAdaptationRequested: {
                                Runtime.app.navigate(4)
                                capturePage.chooseEvidencePurpose("region")
                                capturePage.openObservationGuide()
                            }
                            onOpenCorrectRequested: window.openCorrectDialog()
                            onOpenDeleteRequested: window.openReasonDialog("delete")
                            onOpenRestoreRequested: window.openReasonDialog("restore")
                            onOpenUndoRequested: window.openReasonDialog("undo")
                            onOpenReviewRequested: window.openReasonDialog("review")
                            onReflectRequested: function(run) {
                                window.openReflection(run, "")
                            }
                            onShareRequested: function(run) { window.openShare(run) }
                        }
                        }

                        WorkspacePageHost {
                            index: 2
                            contentWidthLimit: 1440

                        DungeonsPage {
                            id: dungeonsPage
                            presentationActive: window.chartsActive
                            anchors.fill: parent
                        }
                        }

                        WorkspacePageHost {
                            index: 3
                            contentWidthLimit: 1280

                        JobsPage {
                            id: jobsPage
                            presentationActive: window.chartsActive
                            anchors.fill: parent
                        }
                        }

                        WorkspacePageHost {
                            index: 4
                            contentWidthLimit: 1096

                        CapturePage {
                            id: capturePage
                            anchors.fill: parent
                            onOpenCalibrationRequested: calibrationDialog.openDialog()
                            onOpenRegionSettingsRequested: {
                                Runtime.app.navigate(5)
                                settingsPage.openRegionSettings()
                            }
                            onOpenDataSettingsRequested: {
                                Runtime.app.navigate(5)
                                settingsPage.selectTab("data")
                            }
                        }
                        }

                        WorkspacePageHost {
                            index: 6
                            contentWidthLimit: 1340

                        CandidateReviewPage {
                            anchors.fill: parent
                        }
                        }

                        WorkspacePageHost {
                            index: 7
                            contentWidthLimit: 1280
                            ReflectionsPage {
                                id: reflectionsPage
                                anchors.fill: parent
                                reservedBottom: window.noticeOverlap(reflectionsPage)
                                onReflectRequested: function(run) { window.openReflection(run, "") }
                                onShareRequested: function(run) { window.openShare(run) }
                                onShareBatchRequested: function(runs) { reflectionShareDialog.openForRuns(runs) }
                                onOpenRunRequested: function(run) {
                                    Runtime.app.openHistoryForRun(run)
                                    historyPage.detailTab = "refl"
                                }
                            }
                        }

                        WorkspacePageHost {
                            index: 8
                            contentWidthLimit: 1160
                            Loader {
                                id: workspaceLoader
                                anchors.fill: parent
                                active: false
                                sourceComponent: RecordWorkspacePage {
                                    manualEditor: editDialog
                                    reflectionEditor: reflectionDialog
                                    onBackRequested: Runtime.app.navigate(window.recordWorkspaceReturnPage)
                                }
                            }
                        }

                        WorkspacePageHost {
                            index: 5
                            contentWidthLimit: 1040

                        SettingsPage {
                            id: settingsPage
                            reservedBottom: window.noticeOverlap(settingsPage)

                            anchors.fill: parent
                            onOpenBaselineRequested: baselineDialog.openDialog(true)
                            onOpenDisclosureRequested: disclosureDialog.openDialog()
                            onOpenPageTourRequested: pageTour.choose()
                            onOpenImportRequested: window.openImportDialog()
                            releaseNotesAvailable: window.releaseNotesController !== null
                                && window.releaseNotesController.text.length > 0
                            onOpenReleaseNotesRequested: window.openCurrentReleaseNotes()
                        }
                        }
                    }
                }
            }
        }
    }

    // The circular 深色 / 浅色 switch over the whole shell (docs/ui-design.md 动效).
    ThemeReveal {
        id: themeReveal
        objectName: "themeReveal"
        anchors.fill: parent
        source: shell
    }

    // The halo that uncovers a change of language (docs/ui-design.md 动效): outside
    // its front the window as it was, inside it the new language.
    MotionShockwave {
        id: languageWave
        objectName: "languageWave"
        anchors.fill: parent
        source: shell
        animated: Theme.motion
        dark: Theme.dark
        ring0: Theme.haloRings[0]
        ring1: Theme.haloRings[1]
        ring2: Theme.haloRings[2]
        ring3: Theme.haloRings[3]
        duration: Theme.motionShockwave
        // Small CJK text: a gentler lens than the kit's, and no colour split.
        bend: 5
        split: 0
    }

    /// Runs `change` (a switch of interface language) under the halo, which
    /// spreads from `origin` - the control that asked for it.
    function revealLanguageChange(change, origin) {
        const point = origin
                ? origin.mapToItem(languageWave, origin.width / 2, origin.height / 2)
                : Qt.point(languageWave.width / 2, languageWave.height / 2)
        themeReveal.finish()
        languageWave.reveal(change, point.x, point.y)
    }

    /// Runs `change` (a theme switch) behind the circular reveal, centred on
    /// `origin` - the control that asked for it.
    function revealThemeChange(change, origin) {
        const point = origin
                ? origin.mapToItem(themeReveal, origin.width / 2, origin.height / 2)
                : Qt.point(themeReveal.width - 40, 20)
        languageWave.finish()
        themeReveal.run(change, point.x, point.y)
    }

    EditRunDialog {
        id: editDialog
        objectName: "editRunDialog"
        anchors.centerIn: Overlay.overlay
        inlineContent: window.recordWorkspace ? window.recordWorkspace.manualContent : null
        onEditorClosed: {
            window.leaveRecordWorkspace()
            window.releaseHeldPopups()
        }
        // Correcting a record needs the full duty and battle-job catalogues, not only
        // what this player has already recorded: the record worth correcting is
        // usually the one whose duty the software could not name.
        dutyOptions: Runtime.app.dutyChoicesForRegion(editDialog.recordRegion)
        jobOptions: Runtime.app.battleJobOptions
        onCreateRequested: function(fields, reason) {
            Runtime.app.createManualRun(fields, reason)
        }
        onCorrectRequested: function(changes, reason) {
            Runtime.app.correctSelectedRun(changes, reason, editDialog.runData ? editDialog.runData.run_id : "",
                                   editDialog.runData ? editDialog.runData.revision : -1)
        }
    }

    ReflectionDialog {
        id: reflectionDialog
        objectName: "reflectionDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        managedPresentation: true
        inlineContent: window.recordWorkspace ? window.recordWorkspace.reflectionContent : null
        onEditorClosed: window.leaveRecordWorkspace()
        onReviewRequested: function(run) {
            window.bringToFront()
            // openHistoryForRun never toggles an already selected record off,
            // which selectRun does (review K1-3 / L1-2).
            Runtime.app.openHistoryForRun(run)
            Qt.callLater(function() { window.openReasonDialog("review") })
        }
        onHostClosing: recoveryReminder.hide()
        onDismissing: function(runId, completed) {
            // Only the popup is a reminder put away; the editor in the main
            // window just closes (review K1-4 / L2-5). A record found deleted
            // with no draft left nothing in 待处理 to reopen (review RV3-3).
            if (completed || !runId || !reflectionDialog.standalone) return
            const pending = Runtime.app.recovery ? Runtime.app.recovery.items : []
            let kept = false
            for (let i = 0; i < pending.length && !kept; ++i)
                kept = (pending[i].runId || pending[i].run_id) === runId
            if (!kept) return
            recoveryNotice.runId = runId
            recoveryNotice.x = recoveryReminder.x
            recoveryNotice.y = recoveryReminder.y
            recoveryNotice.show()
            recoveryNoticeTimer.restart()
        }
    }

    RecoveryReminderWindow { id: recoveryReminder; editor: reflectionDialog; overlayWindow: statisticsFloat }
    RecoveryInbox { id: recoveryInbox; anchors.centerIn: parent }
    Window {
        id: recoveryNotice
        objectName: "recoveryNoticeWindow"
        property string runId: ""
        transientParent: null
        flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint
        visible: false
        // `.ov-toast`: a pill where the popup was - 已收起到待处理, with a way back.
        width: Math.min(420, noticeContent.implicitWidth + 24)
        height: noticeContent.implicitHeight + 16
        color: "transparent"
        title: qsTr("导随记录器 · 已收起提醒")
        Rectangle {
            anchors.fill: parent
            radius: height / 2
            color: Qt.rgba(Theme.surface.r, Theme.surface.g, Theme.surface.b, 0.94)
            border.width: 1
            border.color: Theme.eorzea ? Theme.gold3 : Theme.borderStrong
        }
        RowLayout {
            id: noticeContent
            anchors.fill: parent
            anchors.leftMargin: 14
            anchors.rightMargin: 6
            anchors.topMargin: 8
            anchors.bottomMargin: 8
            spacing: 8
            OverlayIcon { name: "crest"; color: Theme.eorzea ? Theme.gold2 : Theme.accent; Layout.alignment: Qt.AlignVCenter }
            Text {
                Layout.fillWidth: true
                Layout.maximumWidth: 260
                textFormat: Text.PlainText
                text: Runtime.app.recovery.error.length > 0 ? Runtime.app.recovery.error : qsTr("已收起到待处理，记录和草稿已保留")
                color: Theme.textPrimary
                font.pixelSize: Theme.fs(12.5)
                font.weight: Font.DemiBold
                wrapMode: Text.WordWrap
            }
            AppButton {
                objectName: "reopenDeferredButton"
                text: qsTr("重新打开")
                variant: "ghost"
                compact: true
                onClicked: { recoveryNotice.hide(); Runtime.app.recovery.requestOpen(recoveryNotice.runId) }
            }
            OverlayIconButton { iconName: "close"; tip: qsTr("关闭"); onClicked: recoveryNotice.hide() }
        }
    }
    Timer { id: recoveryNoticeTimer; interval: 6000; onTriggered: recoveryNotice.hide() }

    ReflectionShareWindow {
        id: reflectionShareDialog
    }

    Loader {
        id: importLoader
        active: false
        sourceComponent: ImportRecordsDialog {
            parent: window.contentItem
            anchors.centerIn: Overlay.overlay
        }
    }

    CalibrationDialog {
        id: calibrationDialog
        anchors.centerIn: Overlay.overlay
    }

    // 这个软件做什么、不做什么: an information window opened from 设置 · 关于. It
    // is no step of the first start (owner's decision, 2026-10-04).
    DisclosureDialog {
        id: disclosureDialog
        anchors.centerIn: Overlay.overlay
    }

    MotionDialog {
        id: feedbackDialog
        objectName: "feedbackDialog"
        anchors.centerIn: Overlay.overlay
        width: 420
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        padding: 20
        title: qsTr("意见反馈")

        property bool emailOpenFailed: false
        onAboutToShow: emailOpenFailed = false

        background: DialogFrame {}
        Overlay.modal: Rectangle { color: Theme.modalScrim(feedbackDialog.palette.shadow) }
        header: RowLayout {
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: feedbackDialog.title
                color: Theme.textPrimary
                font.pixelSize: Theme.dialogTitleSize(18)
                font.bold: true
                padding: 20
            }
            AppButton {
                Layout.rightMargin: 20
                compact: true
                variant: "ghost"
                text: qsTr("关闭")
                onClicked: feedbackDialog.close()
            }
        }
        contentItem: ColumnLayout {
            spacing: 12

            RowLayout {
                Layout.fillWidth: true
                AppButton {
                    objectName: "feedbackGithubButton"
                    Layout.fillWidth: true
                    iconName: "globe"
                    text: qsTr("在 GitHub 反馈")
                    onClicked: {
                        feedbackDialog.close()
                        Runtime.app.openFeedbackPage()
                    }
                }
                AppButton {
                    objectName: "feedbackEmailButton"
                    Layout.fillWidth: true
                    text: qsTr("写邮件")
                    onClicked: {
                        if (Runtime.app.openFeedbackEmail())
                            feedbackDialog.close()
                        else
                            feedbackDialog.emailOpenFailed = true
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Text {
                    Layout.fillWidth: true
                    text: Runtime.app.feedbackEmail
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(13)
                }
                AppButton {
                    id: feedbackCopyEmail
                    objectName: "feedbackCopyEmailButton"
                    compact: true
                    variant: "ghost"
                    // The copy mark turns into the tick for a moment (AppButton pops it in).
                    property bool copied: false
                    iconName: copied ? "check" : "copy"
                    text: qsTr("复制邮箱")
                    onClicked: {
                        Runtime.app.copyToClipboard(Runtime.app.feedbackEmail)
                        copied = true
                        copiedReset.restart()
                    }
                    Timer {
                        id: copiedReset
                        interval: 1600
                        onTriggered: feedbackCopyEmail.copied = false
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                visible: feedbackDialog.emailOpenFailed
                text: qsTr("没能打开邮件应用。可以复制邮箱后手动发邮件。")
                color: Theme.orangeText
                wrapMode: Text.Wrap
            }
        }
    }

    MotionDialog {
        id: updateMirrorDialog
        objectName: "updateMirrorDialog"
        anchors.centerIn: Overlay.overlay
        width: Math.min(480, window.width - 48)
        padding: 20
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        background: DialogFrame {}
        Overlay.modal: Rectangle { color: Theme.modalScrim(updateMirrorDialog.palette.shadow) }

        readonly property string pendingOfferId: Runtime.app.update.mirrorOfferId ?? ""
        property string displayedOfferId: ""

        function presentOffer() {
            if (visible && displayedOfferId !== pendingOfferId) {
                close()
            } else if (!visible && pendingOfferId.length > 0 && window.visible
                       && window.visibility !== Window.Minimized) {
                displayedOfferId = pendingOfferId
                open()
            }
        }

        function chooseGitCode() {
            const offerId = displayedOfferId
            displayedOfferId = ""
            Runtime.app.update.resolveMirrorOffer(offerId, true)
            close()
        }

        onPendingOfferIdChanged: Qt.callLater(presentOffer)
        Component.onCompleted: Qt.callLater(presentOffer)
        onOpened: keepGitHub.forceActiveFocus()
        onClosed: {
            const offerId = displayedOfferId
            displayedOfferId = ""
            if (offerId.length > 0 && offerId === pendingOfferId)
                Runtime.app.update.resolveMirrorOffer(offerId, false)
            Qt.callLater(presentOffer)
        }

        contentItem: ColumnLayout {
            spacing: 12

            HeadingLabel {
                Layout.fillWidth: true
                text: qsTr("切换到 GitCode 下载？")
                wrapMode: Text.WordWrap
            }
            Text {
                Layout.fillWidth: true
                text: qsTr("GitCode 预计更早下载完成。切换后会从头下载，等待选择时 GitHub 会继续下载。")
                color: Theme.textPrimary
                font.pixelSize: Theme.fs(13)
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton {
                    id: keepGitHub
                    objectName: "keepGitHubDownloadButton"
                    text: qsTr("继续 GitHub")
                    onClicked: updateMirrorDialog.close()
                }
                AppButton {
                    objectName: "switchToGitCodeButton"
                    variant: "primary"
                    text: qsTr("切换到 GitCode")
                    onClicked: updateMirrorDialog.chooseGitCode()
                }
            }
        }
    }

    ReleaseNotesDialog {
        id: releaseNotesDialog
        notesController: window.releaseNotesController
        onLanguageSettingsRequested: {
            Runtime.app.navigate(5)
            settingsPage.openLanguageSettings()
        }
    }

    CalibrationEvidenceDialog {
        evidenceController: typeof Runtime.calibrationEvidence !== "undefined" ? Runtime.calibrationEvidence : null
    }

    PageTour {
        id: pageTour
        objectName: "pageTour"
        parent: Overlay.overlay
        pages: pageEntries.model.filter(entry => entry.tourPage)
        onClosed: {
            if (Runtime.app.currentPage !== 5 && Runtime.app.currentPage !== 8) {
                const row = pageEntries.model.findIndex(entry => entry.index === Runtime.app.currentPage)
                if (row >= 0)
                    pageEntries.itemAt(row).forceActiveFocus(Qt.TabFocusReason)
            }
        }
    }

    BaselineDialog {
        id: baselineDialog
        objectName: "baselineDialog"
        anchors.centerIn: Overlay.overlay
        goalCount: Runtime.app.goalCount
        baselineCount: Runtime.app.baselineCount
        recordedCount: {
            Theme.trackBindingDependency(Runtime.app.dashboard)
            const achievement = Runtime.app.achievementForRegion(Runtime.app.baselineRegion)
            return Math.max(0, Number(achievement.achievement_progress || 0) - Runtime.app.baselineCount)
        }
        settingsLoaded: Runtime.app.achievementSettingsLoaded && Runtime.app.backendConnected
                        && Runtime.app.recovery.identityVerified
        busy: Runtime.app.baselineSaving
        // The goal typed in the dialog travels with the signal: writing it into
        // goalCount would cut that binding, and a guide reopened after 设置 · 目标
        // changed the goal would offer, and save, the old one (review OL-1).
        // The guide stays open until the answer (onMutationFailed / onBaselineSaved
        // above): a save that fails must not complete the first run (DT6-X1).
        onSaved: function(baseline, goal, reason) {
            Runtime.app.updateAchievementBaseline(goal, baseline, reason)
        }
        onSkipped: function(goal, reason) {
            Runtime.app.updateAchievementBaseline(goal, 0, reason)
        }
    }

    MotionDialog {
        id: reasonDialog
        objectName: "reasonDialog"
        modal: true
        Overlay.modal: Rectangle { color: Theme.modalScrim(reasonDialog.palette.shadow) }
        width: 460
        padding: 20
        anchors.centerIn: Overlay.overlay
        // While its request is out the window cannot be dismissed, so the reply
        // lands on the form that sent it; a stray click outside never discards a
        // half-written reason either.
        closePolicy: window.reasonSubmitting ? Popup.NoAutoClose : Popup.CloseOnEscape

        background: DialogFrame {}

        contentItem: ColumnLayout {
            spacing: 12

            HeadingLabel {
                Layout.fillWidth: true
                text: window.reasonDialogTitle(window.reasonAction)
                font.pixelSize: Theme.dialogTitleSize(20)
            }

            Text {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: window.reasonDialogHint(window.reasonAction)
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(13)
                wrapMode: Text.WordWrap
            }

            FieldLabel {
                text: qsTr("原因")
            }

            StyledTextArea {
                id: reasonField
                objectName: "reasonField"
                readonly property string reason: text.trim()
                readonly property bool tooLong: reason.length > Runtime.runForm.maxReasonLength
                readOnly: window.reasonSubmitting
                Layout.fillWidth: true
                Layout.preferredHeight: 100
                placeholderText: qsTr("请填写原因，方便以后查看这次修改。")
            }

            Text {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: reasonField.tooLong
                      ? qsTranslate("mr::RunFormValidator", "%1最多 %2 个字，当前 %3 个字。")
                            .arg(qsTr("原因"), Runtime.runForm.maxReasonLength, reasonField.reason.length)
                      : window.reasonDialogError
                visible: text.length > 0
                color: Theme.red
                font.pixelSize: Theme.fs(12)
                wrapMode: Text.WordWrap
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                Layout.topMargin: 4
                color: Theme.border
            }

            RowLayout {
                Layout.fillWidth: true

                AppButton {
                    objectName: "reasonCancelButton"
                    text: qsTr("取消")
                    enabled: !window.reasonSubmitting
                    onClicked: reasonDialog.close()
                }

                Item { Layout.fillWidth: true }

                AppButton {
                    objectName: "reasonConfirmButton"
                    variant: "primary"
                    enabled: !window.reasonSubmitting && !reasonField.tooLong
                             && window.reasonRunId.length > 0 && Runtime.app.recovery.identityVerified
                    busy: window.reasonSubmitting
                    text: window.reasonDialogConfirm(window.reasonAction)
                    onClicked: {
                        const reason = reasonField.reason
                        if (!reason) {
                            window.reasonDialogError = qsTr("请先填写这次操作的原因。")
                            return
                        }
                        // The request goes to the selected record; without one
                        // nothing would answer and the locked window would stay.
                        if (!Runtime.app.hasSelection || !Runtime.app.selectedRun.run_id) {
                            window.reasonDialogError = qsTr("没有选中的记录，请关闭后重新选择。")
                            return
                        }
                        window.reasonSubmitting = true
                        const runId = window.reasonRunId
                        const revision = window.reasonRevision
                        switch (window.reasonAction) {
                        case "restore": Runtime.app.restoreSelectedRun(reason, runId, revision); break
                        case "undo": Runtime.app.undoSelectedRunRevision(reason, runId, revision); break
                        case "review": Runtime.app.confirmSelectedRunReview(reason, runId, revision); break
                        default: Runtime.app.softDeleteSelectedRun(reason, runId, revision); break
                        }
                    }
                }
            }
        }
    }

    Toast {
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        anchors.margins: 24
        message: Runtime.app.toastMessage
    }

    // Screenshot helpers: --mock-open-detail / --mock-open-edit select the first
    // history row once the mock data has arrived, so the panel and the dialog are
    // captured without a human clicking.
    Timer {
        id: screenshotSetup
        interval: 220
        repeat: true
        running: window.forceOpenDetail
        onTriggered: {
            const run = Runtime.app.runs.runAt(0)
            if (!run || !run.run_id)
                return
            running = false
            Runtime.app.navigate(1)
            Runtime.app.selectRun(run)
            if (window.forceDetailTab.length > 0)
                historyPage.detailTab = window.forceDetailTab
            if (window.forceOpenEdit)
                Qt.callLater(function() {
                    window.openCorrectDialog()
                    editDialog.goToStep(window.forceWizardStep)
                })
            if (window.forceOpenReflection)
                Qt.callLater(function() { window.openReflection(run, qsTr("补录笔记")) })
        }
    }

    // --mock-open-create [--mock-wizard-step N]: the 新增遗漏记录 wizard, once
    // the 最近打过 query had time to answer.
    readonly property bool forceOpenCreate: typeof Runtime.forceOpenCreate !== "undefined" ? Runtime.forceOpenCreate : false
    readonly property int forceWizardStep: typeof Runtime.forceWizardStep !== "undefined" ? Runtime.forceWizardStep : 1

    Timer {
        interval: 220
        running: window.forceOpenCreate
        onTriggered: {
            window.openCreateDialog()
            editDialog.goToStep(window.forceWizardStep)
        }
    }

    Component.onCompleted: {
        const previewNotes = typeof Runtime.forceReleaseNotes !== "undefined" && Runtime.forceReleaseNotes
        const suppressNotes = typeof Runtime.suppressReleaseNotes !== "undefined" && Runtime.suppressReleaseNotes
        releaseNotesWaiting = releaseNotesController !== null
            && releaseNotesController.text.length > 0
            && (previewNotes || (!suppressNotes && releaseNotesController.pending))
        if (typeof Runtime.reflections !== "undefined")
            Runtime.reflections.setActive(Runtime.app.currentPage === 7)
        if (typeof Runtime.forceOpenImport !== "undefined" && Runtime.forceOpenImport) {
            Qt.callLater(window.openImportDialog)
            return
        }
        if (typeof Runtime.forceOpenShare !== "undefined" && Runtime.forceOpenShare) {
            shareSetup.start()
            return
        }
        // --show-disclosure opens the explanation for a screenshot.
        if (window.forceDisclosure) {
            disclosureDialog.openDialog()
            return
        }
        // A first start goes straight to the baseline question; --mock-first-run
        // asks for it on any run.
        if (window.forceBaselineDialog || (Runtime.app.firstRun && !window.suppressOnboarding))
            baselineDialog.openDialog()
    }

    Timer {
        id: shareSetup
        interval: 150
        repeat: true
        running: false
        onTriggered: {
            const recent = Runtime.app.reflectionSummary.recent || []
            if (recent.length === 0) return
            stop()
            const run = Object.assign({}, recent[0].run)
            // GetReflectionSummary stores its entry separately from the run.
            run.reflection = recent[0].reflection
            window.openShare(run)
        }
    }
}
