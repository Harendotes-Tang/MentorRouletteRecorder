import QtQuick
import QtQuick.Controls 6.8
import MentorRecorder 1.0

// 手动修正 / 新增遗漏记录: a three-step wizard, 结果 → 副本与职业 → 时间与原因.
// The header, the step bar and the action row stay put; only the step body
// scrolls.
//
// Every validation rule lives in the C++ RunFormValidator, so the dialog and
// the unit tests agree by construction and a local refusal carries the same
// error code the Collector would have returned. The three step bodies are
// views only (RunWizardResultStep / RunWizardDutyStep / RunWizardTimeStep);
// the state, the option lists and the step 2 filtering all live here.
MotionDialog {
    font.family: Theme.bodyFamily
    id: dialog
    readonly property alias editorController: dialog
    property bool inlinePresentation: false
    property bool inlineActive: false
    property EditRunContent inlineContent: null
    readonly property bool editingActive: visible || inlineActive
    readonly property EditRunContent editorContent: inlinePresentation && inlineContent ? inlineContent : defaultBody
    signal editorClosed()

    function showEditor() {
        if (inlinePresentation) inlineActive = true
        else open()
    }
    function closeEditor() {
        if (inlineActive) {
            inlineActive = false
            editorClosed()
        } else close()
    }
    onClosed: editorClosed()


    property var dutyOptions: []
    property string recordRegion: "UNKNOWN"
    readonly property var regionOptions: [
        {value: "UNKNOWN", text: qsTr("未知区服")}, {value: "CN", text: qsTr("国服")},
        {value: "TC", text: qsTr("繁中服")}, {value: "GLOBAL", text: qsTr("国际服")}
    ]
    readonly property bool canCorrectRegion: editMode && !!runData && runData.source === "AUTO_NETWORK"
        && !importedHistory && !runData.soft_deleted
        && (!!runData.ended_at_utc || (runData.result || "UNKNOWN") !== "UNKNOWN" || runData.pending_review === true)
        && (Runtime.app.currentGuideRun || {}).run_id !== runData.run_id
    property string assignmentRegion: ""
    property int assignmentProfileId: 0
    property int assignmentExpectedBaseline: -1
    property bool assignmentBaselineIncludesRun: false
    property int originalDutyIndex: 0
    readonly property bool hasRegionAssignment: canCorrectRegion && assignmentRegion.length > 0
    readonly property var assignmentProfile: {
        if (assignmentProfileId <= 0) return ({})
        Theme.trackBindingDependency(Runtime.app.characterProfiles)
        return Runtime.app.characterProfile(assignmentProfileId)
    }
    /// The correction has gone out: in flight, saved with images or a 心得 still to apply, or
    /// waiting to be retried as it was sent. The Collector checks the baseline captured at the
    /// pick, and its own deduction moves the live one, so the comparison below would read that
    /// deduction as "changed" and ask for a pick the locked form cannot take (audit 2026-12-06,
    /// L1-3). From then on the step-3 line and the 修改前后对比 rows show what was sent.
    readonly property bool assignmentSent: submitting || recordSaved || awaitingRetry
    readonly property bool assignmentBaselineChanged: hasRegionAssignment && !assignmentSent
        && assignmentExpectedBaseline >= 0
        && assignmentProfile.region === assignmentRegion
        && assignmentProfile.baseline_completed_count !== assignmentExpectedBaseline
    readonly property bool assignmentProfileReady: hasRegionAssignment && assignmentProfile.region === assignmentRegion
        && assignmentExpectedBaseline >= 0 && !assignmentBaselineChanged
    readonly property bool assignmentHasDutyEdit: hasRegionAssignment && dutyIndex !== originalDutyIndex
    readonly property bool assignmentCounts: resultCode === "COMPLETED" && contributesToGoal && !!runData
        && runData.mentor_roulette_id !== null && runData.mentor_roulette_id !== undefined
    readonly property bool assignmentCanOverlap: assignmentProfileReady && assignmentCounts
        && assignmentExpectedBaseline > 0
    readonly property int assignmentOverlap: assignmentCanOverlap && assignmentBaselineIncludesRun ? 1 : 0
    readonly property CharacterNames characterNames: CharacterNames {}

    function selectAssignmentRegion(region) {
        assignmentRegion = region
        selectAssignmentProfile(0)
    }

    function selectAssignmentProfile(profileId) {
        assignmentProfileId = profileId
        const baseline = profileId > 0 ? Runtime.app.characterProfile(profileId).baseline_completed_count : -1
        assignmentExpectedBaseline = typeof baseline === "number" ? baseline : -1
        assignmentBaselineIncludesRun = false
    }

    onAssignmentCanOverlapChanged: if (!assignmentCanOverlap) assignmentBaselineIncludesRun = false

    readonly property string assignmentProgressText: {
        if (assignmentBaselineChanged) return qsTr("目标起始次数已改变，请重新选择目标角色。")
        if (!assignmentProfileReady) return qsTr("请选择目标区服的角色档案。")
        const gain = (assignmentCounts ? 1 : 0) - assignmentOverlap
        const countedAtSource = countedBefore && runData.mentor_roulette_id !== null
            && runData.mentor_roulette_id !== undefined
        const target = characterNames.label(assignmentProfile)
        if (countedAtSource)
            return qsTr("原角色成就 −1，%1 成就 +%2。").arg(target).arg(gain)
        return qsTr("%1 成就 +%2。").arg(target).arg(gain)
    }

    /// recordRegion as regionOptions words it.
    readonly property string recordRegionText: {
        for (let i = 0; i < regionOptions.length; ++i)
            if (regionOptions[i].value === recordRegion) return regionOptions[i].text
        return regionOptions[0].text
    }
    /// A new record's region: the region the dashboard shows, when it shows one
    /// named region, else 国服 - never 未知区服, whose progress is a separate
    /// achievement (audit 2026-11-03 L1-1).
    function defaultRecordRegion() {
        const shown = typeof Runtime.app !== "undefined" && Runtime.app && Runtime.app.recordRegion
                      ? Runtime.app.recordRegion : ""
        return shown === "CN" || shown === "TC" || shown === "GLOBAL" ? shown : "CN"
    }
    /// The goal of recordRegion's achievement as last read, or 0 while none was:
    /// never another region's goal.
    readonly property int regionalGoalCount: {
        // A record that belongs to a character counts toward that character's goal, which is
        // not the region row's when another character is the current one (audit 2026-11-19 L1-1).
        if (dialog.editMode && dialog.runData && typeof dialog.runData.profile_id === "number"
                && Runtime.app && typeof Runtime.app.achievementForRun === "function") {
            const own = Runtime.app.achievementForRun(dialog.runData)
            if (own && own.goal_count !== undefined) return Number(own.goal_count || 0)
        }
        const entries = Runtime.app && Runtime.app.achievements ? Runtime.app.achievements : []
        for (let i = 0; i < entries.length; ++i)
            if (entries[i].region === recordRegion) return Number(entries[i].goal_count || 0)
        return 0
    }
    function selectRegion(region) {
        if (editMode || region === recordRegion) return
        recordRegion = region
        dutyIndex = 0
        dutyQuery = ""
    }
    property var jobOptions: []
    property var runData: null
    property bool editMode: false
    readonly property bool canUseEditTarget: !editMode || (!!runData && Runtime.app.recovery.identityVerified)
    property string externalErrorText: ""
    /// The code of the failure written to externalErrorText next; set first.
    property string externalErrorCode: ""
    /// The run that failure names ("" for a creation); set first as well, so a
    /// correction's refusal for another record is not taken as this form's
    /// (review DT3-X1).
    property string externalErrorRunId: ""
    /// That failure is of a request that never left the Desktop - no
    /// connection, a refused write - so it cannot have been saved (review
    /// V4-1); set first as well.
    property bool externalErrorNeverSent: false
    // Compatibility properties project the non-visual submission owner.
    property alias awaitingRetry: submission.awaitingRetry
    property alias lastSubmission: submission.lastSubmission
    property alias submitting: submission.submitting
    property alias submissionTicket: submission.submissionTicket
    property alias openSerial: submission.openSerial
    readonly property alias currentTicket: submission.currentTicket

    ManualRunSubmission {
        id: submission
        sessionActive: dialog.editingActive
        editMode: dialog.editMode
        recordId: dialog.runData && dialog.runData.run_id ? dialog.runData.run_id : ""
        hasManualReflection: dialog.hasManualReflection
        reflectionMood: dialog.reflectionMood
        reflectionText: dialog.reflectionText
        databaseKey: Runtime.app.recovery.databaseKey
        identityVerified: Runtime.app.recovery.identityVerified
        reflectionBusy: Runtime.app.reflectionSaving === true
        imageStore: dialog.imageStore
        onCreateRequested: function(fields, reason) { dialog.createRequested(fields, reason) }
        onCorrectRequested: function(changes, reason) { dialog.correctRequested(changes, reason) }
        onReflectionRequested: function(runId, mood, text) { Runtime.app.saveReflection(runId, mood, text) }
        onCompleted: dialog.closeEditor()
        onImagesCommitted: function(added, removed) {
            if (typeof Runtime.app !== "undefined" && Runtime.app && Runtime.app.showToast) {
                Runtime.app.showToast(added > 0 && removed > 0
                    ? qsTr("已添加 %1 张图片，移除 %2 张").arg(added).arg(removed)
                    : added > 0 ? qsTr("已添加 %1 张图片").arg(added)
                                : qsTr("已移除 %1 张图片").arg(removed))
            }
        }
    }

    /// 1 结果, 2 副本与职业, 3 时间与原因.
    property int currentStep: 1
    // The step switch (docs/ui-design.md 动效): the incoming step fades in and
    // slides 16 px from the side it comes from - the right for 下一步, the left
    // for 上一步. Both styles; with reduced motion it lands at once.
    property real stepProgress: 1
    property int stepDirection: 1
    readonly property bool stepAnimates: Theme.motion
    readonly property NumberAnimation stepSwitch: NumberAnimation {
        target: dialog
        property: "stepProgress"
        from: 0
        to: 1
        duration: Theme.motionMedium
        easing.type: Easing.Bezier
        easing.bezierCurve: Theme.curveStandard
    }

    signal createRequested(var fields, string reason)
    signal correctRequested(var changes, string reason)

    readonly property real overlayWidth: Overlay.overlay && Overlay.overlay.width > 0
                                         ? Overlay.overlay.width : 760
    readonly property real overlayHeight: Overlay.overlay && Overlay.overlay.height > 0
                                          ? Overlay.overlay.height : 712

    modal: true
    width: Math.min(720, overlayWidth - 40)
    height: Math.min(680, overlayHeight - 32)
    // 提交未完成时不接受 Esc，也不接受点击窗口外关闭：各按钮早就用 submitting
    // 禁用了，唯独键盘这一路此前被漏掉，于是保护只做了一半（审查第 4 条）。
    // 连同「取消」「保存」的 enabled 一起，这条使得请求在途时没有任何途径关掉
    // 本窗口——submissionTicket 的核对因而只是第二道防线。若日后新增了别的关闭
    // 途径，请一并确认迟到的回应仍会被 ownsReply 挡住：采集服务的回应只带记录
    // id，不带这是第几次提交，同一条记录连着提交两次时它分辨不出先后。
    closePolicy: submitting ? Popup.NoAutoClose : Popup.CloseOnEscape
    padding: 0

    /// Kept for callers and tests: set when a result needs an entry time. The
    /// time fields themselves are always on step 3.
    property bool showTimeDetails: false
    property bool estimatedEntry: false
    /// The 进本 date and time 「估算进本」 wrote. The estimate stands only while
    /// the fields still hold them: a real entry time typed over it is a measured
    /// one, with a duration (review OL-2).
    property string estimatedEntryAt: ""
    /// The estimate added its explanation to 备注, and takes it back with it.
    property bool estimateNoted: false
    /// Like a reason the program fills in (Theme.storedReason), the explanation
    /// is stored in its Simplified-Chinese source text whatever the interface
    /// language (review L1-5). Its translation on screen is only recognised, so
    /// a line an older build wrote in the interface language is not added again.
    readonly property string estimateNote: "进本时间按匹配时间估算；实际耗时不详，不计入平均耗时。"
    readonly property string estimateNoteTranslated: qsTr("进本时间按匹配时间估算；实际耗时不详，不计入平均耗时。")
    function isEstimateNote(line) {
        return line === estimateNote || line === estimateNoteTranslated
    }
    // A zone change rewrites the same instant, which replaces no estimate (followDisplayTimeZone).
    onEnteredDateChanged: { if (!dialog.rezoning) dialog.dropReplacedEstimate(); dialog.rememberTypedInstants() }
    onEnteredTimeChanged: { if (!dialog.rezoning) dialog.dropReplacedEstimate(); dialog.rememberTypedInstants() }
    /// 跨天: shows the separate 进本日期 / 结束日期 fields even while they
    /// equal 日期. They show on their own whenever they differ.
    property bool dayFieldsOpen: false
    readonly property bool dayFieldsVisible: dayFieldsOpen || enteredDate !== matchedDate
                                             || endedDate !== matchedDate
    readonly property bool importedHistory: editMode && runData
        && (runData.source === "IMPORT" || !!runData.import_metadata)
    readonly property bool importAwaitingConfirmation: importedHistory
        && (runData.result === "UNKNOWN" || !!runData.pending_review)
    property bool importedResultSelected: false
    readonly property bool hasImportedTimeChanges: importAwaitingConfirmation
        && (fieldUtc(matchedDate, matchedTime, "matched_at_utc") !== (runData.matched_at_utc || null)
            || fieldUtc(enteredDate, enteredTime, "entered_at_utc") !== (runData.entered_at_utc || null)
            || fieldUtc(endedDate, endedTime, "ended_at_utc") !== (runData.ended_at_utc || null))
    // Reviewed imported outcomes can be confirmed without inventing endpoints.
    // Any supplied timestamps still go through format and ordering validation.
    readonly property bool confirmsImportedFacts: importAwaitingConfirmation
        && resultCode !== "UNKNOWN" && (importedResultSelected || resultCode !== runData.result
                                       || (hasImportedTimeChanges && !estimatedEntry))
        && Runtime.runForm.validate(confirmationFormState, {}).ok
    readonly property bool retainsIncompleteImportedFacts: importedHistory
    // RunFilterSql also admits an identified mentor roulette. An explicit false
    // import flag without that identity stays excluded after its facts are completed.
    // Older IPC projections did not carry the flag, so retain their existing fallback.
    readonly property bool importHasMentorQualification: !editMode || !runData
        || !importedHistory
        || (!!runData.import_metadata && runData.import_metadata.mentor_confirmed !== false)
        || (runData.mentor_roulette_id !== null && runData.mentor_roulette_id !== undefined)
    // A record assigned to no character counts in nobody's progress, whatever its result.
    // An older Collector sends no profile_id at all: its records count for their region.
    readonly property bool unassignedRecord: editMode && !!runData && runData.profile_id === null
    readonly property bool countsAfterSave: resultCode === "COMPLETED" && contributesToGoal
                                           && !unassignedRecord
                                           && importHasMentorQualification
                                           && !(editMode && runData && runData.soft_deleted)
                                           && (!importAwaitingConfirmation || confirmsImportedFacts)
    readonly property bool countedBefore: editMode && runData && runData.result === "COMPLETED"
                                          && !unassignedRecord
                                          && importHasMentorQualification
                                          && !!runData.contributes_to_goal && !runData.soft_deleted
                                          && !(importedHistory && runData.pending_review)
    readonly property int progressDelta: (countsAfterSave ? 1 : 0) - (countedBefore ? 1 : 0)
    readonly property string progressTitle: hasRegionAssignment ? qsTr("更正区服与角色")
        : progressDelta > 0 ? qsTr("保存后，成就进度 +1")
        : progressDelta < 0 ? qsTr("保存后，成就进度 −1") : qsTr("成就进度不变")
    readonly property string progressExplanation: hasRegionAssignment ? assignmentProgressText
        : editMode && runData && runData.soft_deleted
        ? qsTr("这条记录已删除，需要先恢复记录才能计入进度。")
        : resultCode !== "COMPLETED"
        ? qsTr("只有通关的指导者任务才会增加进度；当前结果为「%1」。").arg(resultLabel(resultCode))
        : !contributesToGoal ? qsTr("这条通关记录未选择计入导随成就。")
        : !importHasMentorQualification
        ? qsTr("这条导入记录还未确认是指导者任务，当前不计入成就进度。")
        : importAwaitingConfirmation && !confirmsImportedFacts
        ? qsTr("请确认这条导入记录的通关结果后保存；未知游戏时间可以留空。")
        : unassignedRecord
        ? qsTr("这条记录还没有分配角色，不计入任何角色的进度。可在历史记录勾选后用「改角色」归属。")
        : countedBefore ? qsTr("这条导随已经计入进度，修改其他信息不会重复计数。")
        // The achievement is the record's region's (audit 2026-11-03 L1-1).
        : recordRegion === "UNKNOWN" && editMode
        ? qsTr("这条通关记录将计入「未知区服」的单独进度，不计入国服、繁中服或国际服的导随成就。")
        : recordRegion === "UNKNOWN"
        ? qsTr("这条通关记录将计入「未知区服」的单独进度，不计入国服、繁中服或国际服的导随成就。可在「副本与职业」一步选择区服。")
        : dialog.regionalGoalCount > 0
        ? qsTr("这条通关记录将计入%1 %2 次导随成就的进度。填完必填信息后保存生效。")
              .arg(dialog.recordRegionText).arg(dialog.regionalGoalCount)
        : qsTr("这条通关记录将计入%1导随成就的进度。填完必填信息后保存生效。").arg(dialog.recordRegionText)

    property string matchedDate: ""
    property string matchedTime: ""
    property string enteredDate: ""
    property string enteredTime: ""
    property string endedDate: ""
    property string endedTime: ""
    property string resultCode: "COMPLETED"
    property string reasonText: ""
    property string noteText: ""
    property string reflectionMood: ""
    property string reflectionText: ""
    property alias reflectionPending: submission.reflectionPending
    property alias reflectionSubmitting: submission.reflectionSubmitting
    property alias reflectionDatabaseKey: submission.reflectionDatabaseKey
    property alias reflectionScopeChanged: submission.reflectionScopeChanged
    readonly property bool hasManualReflection: !editMode
        && (reflectionMood.length > 0 || reflectionText.trim().length > 0)

    function manualReflectionText() { return submission.manualReflectionText() }
    function finishSavedRecord() { submission.finishSavedRecord() }

    Connections {
        target: Runtime.app.recovery
        function onScopeChanging() {
            if (dialog.editMode && dialog.editingActive) {
                submission.resetSession()
                dialog.runData = null
                dialog.closeEditor()
            } else {
                submission.scopeChanging()
            }
        }
    }
    Connections {
        target: Runtime.app
        function onReflectionSaved(runId) { submission.reflectionSaved(runId) }
        function onReflectionFailed(code, message) { submission.reflectionFailed(code, message) }
        function onDisplayTimeZoneChanged() { dialog.followDisplayTimeZone() }
    }

    // A new record's form can stay open behind the sidebar while 显示时区 changes
    // (audit 2026-11-26, L1-2). Its texts are wall clocks of the zone they were typed
    // in, so the instants they name are kept here and, on a change, written back as
    // the new zone's wall clock; a date without a time that was that zone's today
    // becomes the new zone's today. A correction is a modal popup: no zone changes
    // under it.
    property var typedInstants: ({})
    property bool rezoning: false
    function rememberTypedInstants() {
        if (rezoning || editMode || !Runtime.runForm)
            return
        typedInstants = {
            matched: buildUtc(matchedDate, matchedTime),
            entered: buildUtc(enteredDate, enteredTime),
            ended: buildUtc(endedDate, endedTime),
            today: Runtime.fmt.todayLocal()
        }
    }
    onMatchedDateChanged: rememberTypedInstants()
    onMatchedTimeChanged: rememberTypedInstants()
    onEndedDateChanged: rememberTypedInstants()
    onEndedTimeChanged: rememberTypedInstants()
    function followDisplayTimeZone() {
        if (editMode || !editingActive || typedInstants.today === undefined)
            return
        const saved = typedInstants
        const today = Runtime.fmt.todayLocal()
        const estimateKept = estimatedEntry && enteredDate + " " + canonicalTime(enteredTime) === estimatedEntryAt
        const dayOf = function(utc, typed) { return utc ? dateOrEmpty(utc) : (typed === saved.today ? today : typed) }
        rezoning = true
        matchedDate = dayOf(saved.matched, matchedDate)
        enteredDate = dayOf(saved.entered, enteredDate)
        endedDate = dayOf(saved.ended, endedDate)
        if (saved.matched) matchedTime = timeOrEmpty(saved.matched)
        if (saved.entered) enteredTime = timeOrEmpty(saved.entered)
        if (saved.ended) endedTime = timeOrEmpty(saved.ended)
        if (estimateKept)
            estimatedEntryAt = enteredDate + " " + canonicalTime(enteredTime)
        rezoning = false
        rememberTypedInstants()
    }
    property bool contributesToGoal: true
    /// How the duty was entered, as $defs/Run.joined_in_progress carries it: true (中途加入),
    /// false (开局进入) or null (not known). Null is a value a player may pick on purpose.
    property var joinedInProgress: null
    /// Index into currentDutyOptions(); 0 is 未知副本.
    property int dutyIndex: 0
    /// Index into currentJobOptions(); 0 is 未知.
    property int jobIndex: 0
    property alias errorText: submission.errorText
    property alias errorCode: submission.errorCode

    // ------------------------------------------------------ 备注图片 --
    // Files under the install directory (NoteImageStore), not fields of the
    // record: the Collector never sees them and they never bump a revision.
    // The dialog stages adds and removals and applies them only once the
    // record itself is saved, so 取消 discards them like every other edit.
    /// The store, or null in a harness that registers no NoteImages.
    readonly property var imageStore: typeof Runtime.noteImages !== "undefined" ? Runtime.noteImages : null
    /// imagesFor(run_id) at open: { path, url, name, byte_count }.
    property var existingImages: []
    /// Files chosen this session, not yet copied: { path, url, name, pending: true }.
    property alias pendingImageAdds: submission.pendingImageAdds
    /// Absolute paths of existing images to delete on save.
    property alias removedImagePaths: submission.removedImagePaths
    /// Set once the Collector accepted the record but reflection/images remain.
    /// A retry applies only that work; a second CreateManualRun is a duplicate.
    property alias savedRunId: submission.savedRunId
    readonly property alias recordSaved: submission.recordSaved
    readonly property alias imagesDirty: submission.imagesDirty
    readonly property var noteImageRows: {
        const rows = []
        for (let i = 0; i < existingImages.length; ++i) {
            if (removedImagePaths.indexOf(existingImages[i].path) < 0)
                rows.push(existingImages[i])
        }
        return rows.concat(pendingImageAdds)
    }

    // The folder can change under an open dialog: the 心得 dialog pops up over
    // it after a run and adds or removes right away. Re-read the existing
    // images then, and forget a queued removal whose file is already gone, so
    // the strip never shows a thumbnail of a file that no longer exists and
    // 保存 never counts a removal that has nothing left to remove.
    Connections {
        target: dialog.imageStore
        ignoreUnknownSignals: true
        function onImagesChanged(runId) {
            if (!dialog.editingActive || !dialog.editMode || !dialog.runData || dialog.runData.run_id !== runId)
                return
            dialog.existingImages = dialog.imageStore.imagesFor(runId)
            const present = dialog.existingImages.map(function(row) { return row.path })
            dialog.removedImagePaths = dialog.removedImagePaths.filter(function(path) {
                return present.indexOf(path) >= 0
            })
        }
    }

    // ------------------------------------------------ 第 2 步的筛选状态 --
    /// "" 全部, "4", "8", "24", "0" 其他 - DutyCatalog's party_size group.
    property string partyFilter: ""
    /// "" or "lo-hi".
    property string levelFilter: ""
    /// "" 全部难度, 普通, 极, 零式. Ignored while the difficulty row is hidden.
    property string difficultyFilter: ""
    property string dutyQuery: ""

    readonly property var resultOptions: [
        { value: "COMPLETED", label: qsTr("通关"), desc: qsTr("打完并结算") },
        { value: "LEFT_OR_ABANDONED", label: qsTr("退出/放弃"), desc: qsTr("中途退出或队伍解散") },
        { value: "CANCELLED_BEFORE_ENTRY", label: qsTr("进本前取消"), desc: qsTr("匹配成功但未进本") },
        { value: "DISCONNECTED", label: qsTr("断线"), desc: qsTr("断线导致未完成") },
        { value: "INTERRUPTED", label: qsTr("中断"), desc: qsTr("程序或游戏异常中断") },
        { value: "UNKNOWN", label: qsTr("未知"), desc: qsTr("不确定发生了什么") }
    ]

    /// 进入方式: the three states of joined_in_progress, null included.
    readonly property var entryOptions: [
        { value: null, label: qsTr("不清楚"), desc: qsTr("不记得或没有留意") },
        { value: false, label: qsTr("开局进入"), desc: qsTr("副本在我进入后才开始") },
        { value: true, label: qsTr("中途加入"), desc: qsTr("进入时副本已经开始") }
    ]

    readonly property var partyOptions: [
        { value: "", label: qsTr("全部") },
        { value: "4", label: qsTr("4人本") },
        { value: "8", label: qsTr("8人本") },
        { value: "24", label: qsTr("24人本") },
        { value: "0", label: qsTr("其他") }
    ]

    readonly property var levelOptions: [
        { value: "", label: qsTr("全部等级") },
        { value: "1-50", label: "1–50" },
        { value: "51-60", label: "51–60" },
        { value: "61-70", label: "61–70" },
        { value: "71-80", label: "71–80" },
        { value: "81-90", label: "81–90" },
        { value: "91-100", label: "91–100" }
    ]

    readonly property var difficultyOptions: [
        { value: "", label: qsTr("全部难度") },
        { value: "普通", label: qsTr("普通") },
        { value: "极", label: qsTr("极") },
        { value: "零式", label: qsTr("零式") }
    ]

    readonly property bool showDifficultyFilter: partyFilter === "" || partyFilter === "8"
                                                 || partyFilter === "24"

    /// Search by expansion name as well as by "7.x": the Chinese client's names
    /// here, the interface language's through Theme.expansionName.
    readonly property var versionNames: ({
        "2.x": "重生之境", "3.x": "苍穹之禁城", "4.x": "红莲之狂潮",
        "5.x": "暗影之逆焰", "6.x": "晓月之终途", "7.x": "金曦之遗辉"
    })

    /// 随机任务可能派发的副本种类。金碟游乐场、深层迷宫、任务战斗、PVP、寻宝等
    /// 种类随机任务不会派发，列出只会增加翻找成本，故不纳入。
    /// Compared with the catalogue's duty_category, so they stay its Chinese
    /// words in every interface language.
    readonly property var dutyCategories: [
        "四人迷宫", "讨伐歼灭战", "大型任务", "团队任务", "行会令"
    ]

    readonly property string reasonLabel: editMode ? qsTr("修正原因") : qsTr("新增原因")

    // The form as the validator sees it. Times in one spelling (canonicalTime):
    // leaving a time field writes 20:41 for the 20:41:00 the record reads back as.
    readonly property var formState: validationState(retainsIncompleteImportedFacts)
    readonly property var confirmationFormState: validationState(importedHistory)
    function validationState(allowIncompleteImport) {
        return {
            reason: dialog.reasonText,
            reason_label: dialog.reasonLabel,
            date: dialog.matchedDate,
            matched: dialog.canonicalTime(dialog.matchedTime),
            entered_date: dialog.enteredDate,
            entered: dialog.canonicalTime(dialog.enteredTime),
            ended_date: dialog.endedDate,
            ended: dialog.canonicalTime(dialog.endedTime),
            utc_times: dialog.resolvedTimestamps(),
            result: dialog.resultCode,
            // duty_name + content_id / job_name decide whether the field changed; the
            // *_label pair is what the 修改前后对比 table shows (RunFormValidator::diff).
            duty_name: dialog.selectedDutyName(),
            content_id: (dialog.lookupByIndex(dialog.dutyOptionList, dialog.dutyIndex) || {}).content_id,
            job_name: dialog.selectedJobName(),
            duty_label: dialog.selectedDutyLabel(),
            job_label: dialog.selectedJobLabel(),
            contributes: dialog.contributesToGoal,
            entry: dialog.joinedInProgress,
            note: dialog.noteText,
            edit_mode: dialog.editMode,
            incomplete_import_context: allowIncompleteImport
        }
    }

    readonly property var beforeState: editMode && runData ? ({
        reason: "",
        date: Runtime.fmt.localDate(runData.matched_at_utc),
        matched: dialog.canonicalTime(dialog.timeOrEmpty(runData.matched_at_utc)),
        entered_date: dialog.dateOrEmpty(runData.entered_at_utc),
        entered: dialog.canonicalTime(dialog.timeOrEmpty(runData.entered_at_utc)),
        ended_date: dialog.dateOrEmpty(runData.ended_at_utc),
        ended: dialog.canonicalTime(dialog.timeOrEmpty(runData.ended_at_utc)),
        result: runData.result || "UNKNOWN",
        duty_name: runData.duty_name || dialog.unknownDutyValue,
        content_id: runData.content_id,
        job_name: runData.job_name || dialog.unknownJobValue,
        duty_label: Theme.dutyChoiceLabel(runData) || qsTr("未知副本"),
        job_label: Theme.jobName(runData) || qsTr("未知"),
        contributes: !!runData.contributes_to_goal,
        entry: runData.joined_in_progress === true ? true : (runData.joined_in_progress === false ? false : null),
        note: runData.note || ""
    }) : ({})

    readonly property var diffRows: {
        if (!editMode) return []
        const rows = Runtime.runForm.diff(beforeState, formState)
        if (assignmentProfileReady) {
            const destination = regionOptions.find(option => option.value === assignmentRegion)
            rows.push({ k: qsTr("区服"), a: recordRegionText, b: destination.text })
            rows.push({ k: qsTr("角色"), a: characterNames.labelOf(runData.profile_id) || qsTr("未分配"),
                        b: characterNames.label(assignmentProfile) })
            if (assignmentOverlap > 0) {
                const baseline = assignmentExpectedBaseline
                rows.push({ k: qsTr("目标起始次数"), a: String(baseline), b: String(baseline - assignmentOverlap) })
            }
        }
        return rows
    }

    /// Header row plus one entry per changed field. One model entry per row
    /// (rather than per cell) so a row can size itself to its own text.
    readonly property var diffTableRows: {
        const rows = [{
            k: qsTr("内容"),
            a: qsTr("修改前（保留自动识别的原始内容）"),
            b: qsTr("修改后"),
            head: true
        }]
        for (let i = 0; i < diffRows.length; ++i)
            rows.push({ k: diffRows[i].k, a: diffRows[i].a, b: diffRows[i].b, head: false })
        return rows
    }

    // ------------------------------------------------------ 选项列表 --
    /// 未知副本, then (when correcting a run whose duty the catalogue cannot
    /// name) that run's own duty, then every catalogue row a roulette can hand
    /// out. Each row carries option_index, its own position here, so a
    /// filtered view can still address it. The filters never change this list:
    /// dutyIndex keeps pointing at the same duty whatever is on screen.
    // The Collector's own placeholders for a record without a duty / job. They are
    // VALUES, compared with what is stored, so they stay in Simplified Chinese
    // whatever the interface language; only their labels are translated.
    readonly property string unknownDutyValue: "未知副本"
    readonly property string unknownJobValue: "未知"

    readonly property var dutyOptionList: {
        const unknown = dialog.unknownDutyValue
        const out = [{ content_id: null, duty_name: unknown, duty_label: qsTr("未知副本"), option_index: 0 }]
        const source = dialog.dutyOptions || []
        const run = dialog.editMode ? dialog.runData : null
        // Territory-only and retired catalogue entries still describe a known run.
        // Keep a selectable copy so an unrelated correction cannot erase that duty.
        if (run && ((run.duty_name && run.duty_name !== unknown) || run.territory_id || run.content_id)
                && !source.some(function(row) {
                    return run.content_id !== null && run.content_id !== undefined && row.content_id === run.content_id
                        && dialog.rouletteCategory(row.duty_category)
                })) {
            out.push(Object.assign({}, run, {
                preservesRunDuty: true,
                duty_label: run.duty_name || qsTr("未知副本"),
                option_index: out.length
            }))
        }
        for (let i = 0; i < source.length; ++i) {
            const row = source[i]
            // 仅排除确属随机任务不会派发的种类；缺少种类字段的行予以保留，
            // 否则一张缺该字段的副本表会使整个列表为空。
            if (!dialog.rouletteCategory(row.duty_category))
                continue
            out.push(Object.assign({}, row, {
                duty_label: row.duty_name || "",
                option_index: out.length
            }))
        }
        return out
    }

    readonly property var jobOptionList: {
        const out = [{ job_id: null, job_name: dialog.unknownJobValue, option_index: 0 }]
        const source = dialog.jobOptions || []
        for (let i = 0; i < source.length; ++i)
            out.push(Object.assign({}, source[i], { option_index: out.length }))
        // Older records can carry a job that is no longer offered for mentor
        // roulette. Keep that record's value while editing unrelated fields;
        // it is a separate retained choice, never a job offered for new runs.
        const run = dialog.editMode ? dialog.runData : null
        if (run && run.job_id > 0
                && !source.some(function(row) { return row.job_id === run.job_id })) {
            out.push({
                job_id: run.job_id,
                job_name: run.job_name || dialog.unknownJobValue,
                role: run.role,
                preservesRunJob: true,
                option_index: out.length
            })
        }
        return out
    }

    /// Step 2's list: dutyOptionList without 未知副本, filtered and sorted by
    /// level then content id. A filter that is set needs the row to carry the
    /// field it filters on; a row without it (a bare {content_id, duty_name})
    /// still shows while that filter is 全部.
    readonly property var visibleDuties: {
        const list = dialog.dutyOptionList
        const party = dialog.partyFilter
        const difficulty = dialog.showDifficultyFilter ? dialog.difficultyFilter : ""
        const range = dialog.levelRange(dialog.levelFilter)
        const query = dialog.dutyQuery.trim().toLowerCase()
        const rows = []
        for (let i = 1; i < list.length; ++i) {
            const row = list[i]
            if (party !== "" && !(typeof row.party_size === "number" && String(row.party_size) === party))
                continue
            if (difficulty !== "" && row.difficulty !== difficulty)
                continue
            if (range && !(typeof row.duty_level === "number"
                           && row.duty_level >= range[0] && row.duty_level <= range[1]))
                continue
            if (query.length > 0 && !dialog.dutyMatchesQuery(row, query))
                continue
            rows.push(row)
        }
        rows.sort(function(a, b) {
            if (!!a.preservesRunDuty !== !!b.preservesRunDuty)
                return a.preservesRunDuty ? -1 : 1
            const la = typeof a.duty_level === "number" ? a.duty_level : 1000
            const lb = typeof b.duty_level === "number" ? b.duty_level : 1000
            if (la !== lb)
                return la - lb
            const ia = typeof a.content_id === "number" ? a.content_id : 0
            const ib = typeof b.content_id === "number" ? b.content_id : 0
            return ia !== ib ? ia - ib : a.option_index - b.option_index
        })
        return rows
    }

    /// 最近打过: App.recentDuties mapped onto dutyOptionList, at most five.
    /// RunFormValidatorTests' stub App has no such property.
    readonly property var recentDutyOptions: {
        const recent = typeof Runtime.app !== "undefined" && Runtime.app && Runtime.app.recentDuties ? Runtime.app.recentDuties : []
        const list = dialog.dutyOptionList
        const out = []
        for (let r = 0; r < recent.length && out.length < 5; ++r) {
            if (recent[r].region && recent[r].region !== dialog.recordRegion) continue
            const id = recent[r].content_id
            if (id === null || id === undefined)
                continue
            for (let i = 1; i < list.length; ++i) {
                if (!list[i].preservesRunDuty && list[i].content_id === id) {
                    out.push(list[i])
                    break
                }
            }
        }
        return out
    }

    /// Jobs by 职能 in Roles.roleGroups() order; a job whose group is unknown
    /// (a bare {job_id, job_name}) is placed by the bundled job table, and
    /// anything left over goes last under 其他.
    readonly property var jobGroups: {
        const order = typeof Runtime.roles !== "undefined" ? Runtime.roles.roleGroups() : []
        const buckets = {}
        const named = []
        for (let g = 0; g < order.length; ++g) {
            if (order[g] === "未知")
                continue
            named.push(order[g])
            buckets[order[g]] = []
        }
        const other = []
        const retained = []
        const list = dialog.jobOptionList
        for (let i = 1; i < list.length; ++i) {
            const job = list[i]
            const hasCatalog = typeof Runtime.jobs !== "undefined"
            const group = job.role_group || (hasCatalog ? Runtime.jobs.roleGroup(job.job_id) : "")
            // label: the job as shown; job_name stays the record's.
            const entry = {
                job_id: job.job_id,
                job_name: job.job_name || "",
                label: Theme.jobName(job) || job.job_name || "",
                abbreviation: job.abbreviation || (hasCatalog ? Runtime.jobs.abbreviation(job.job_id) : "?"),
                option_index: job.option_index
            }
            if (job.preservesRunJob) {
                entry.job_name = qsTr("%1（保留）").arg(job.job_name)
                entry.label = qsTr("%1（保留）").arg(entry.label)
                retained.push(entry)
                continue
            }
            if (buckets[group] !== undefined)
                buckets[group].push(entry)
            else
                other.push(entry)
        }
        const out = []
        // role: the group (the legend's Chinese key for a named one); label: as shown.
        if (retained.length > 0)
            out.push({ role: qsTr("原记录"), label: qsTr("原记录"), token: "neutral400", jobs: retained })
        for (let n = 0; n < named.length; ++n) {
            if (buckets[named[n]].length > 0) {
                out.push({
                    role: named[n],
                    label: Theme.roleGroupName(named[n]),
                    token: typeof Runtime.jobs !== "undefined" ? Runtime.jobs.tokenForRoleGroup(named[n]) : "",
                    jobs: buckets[named[n]]
                })
            }
        }
        if (other.length > 0)
            out.push({ role: qsTr("其他"), label: qsTr("其他"), token: "neutral400", jobs: other })
        return Theme.live(out)
    }

    readonly property var stepItems: [
        { n: 1, label: qsTr("结果"), value: dialog.resultLabel(dialog.resultCode) },
        { n: 2, label: qsTr("副本与职业"),
          value: dialog.selectedDutyLabel() + " · " + dialog.selectedJobLabel() },
        { n: 3, label: qsTr("时间与原因"),
          value: dialog.matchedTime.trim().length > 0
                 ? dialog.matchedDate + " " + dialog.matchedTime : dialog.matchedDate }
    ]

    background: DialogFrame { opaque: true }
    Overlay.modal: Rectangle {
        color: Theme.eorzea ? (Theme.dark ? "#99060910" : "#66060910") : Theme.blackScrim
    }


    // ------------------------------------------------------------ 逻辑 --
    function rouletteCategory(category) {
        return !category || dialog.dutyCategories.indexOf(category) >= 0
    }

    function levelRange(value) {
        if (!value)
            return null
        const parts = value.split("-")
        return parts.length === 2 ? [Number(parts[0]), Number(parts[1])] : null
    }

    /// Name, category, exact level ("90"), or version: "7", "7.x" and "7.2"
    /// all mean the 7.x expansion (the catalogue knows expansions, not
    /// patches), and so does its name. Names match as recorded (Chinese) and
    /// as shown in the interface language.
    function dutyMatchesQuery(row, query) {
        if (Theme.nameMatches([row.duty_name, Theme.dutyChoiceLabel(row)], query))
            return true
        if (row.duty_category
                && Theme.nameMatches([row.duty_category, Theme.categoryName(row.duty_category)], query))
            return true
        if (typeof row.duty_level === "number" && String(row.duty_level) === query)
            return true
        const version = row.version || ""
        if (version.length === 0)
            return false
        const major = /^(\d)(?:\.(?:\d+|x)?)?$/i.exec(query)
        if (major && version.charAt(0) === major[1])
            return true
        return Theme.nameMatches([dialog.versionNames[version], Theme.expansionName(row.duty_expansion)],
                                 query)
    }

    /// A catalogue difficulty (普通 / 极 / 零式, its Chinese value) as shown.
    function difficultyLabel(value) {
        for (let i = 1; i < difficultyOptions.length; ++i) {
            if (difficultyOptions[i].value === value)
                return difficultyOptions[i].label
        }
        return value || ""
    }

    function partyIcon(size) {
        switch (size) {
        case 4: return "4"
        case 8: return "8"
        case 24: return "24"
        case 0: return qsTr("令")
        default: return "·"
        }
    }

    function selectResult(code) {
        if (importAwaitingConfirmation)
            importedResultSelected = code !== "UNKNOWN"
        resultCode = code
        if (code !== "CANCELLED_BEFORE_ENTRY" && !enteredTime.trim())
            showTimeDetails = true
    }

    function pickResult(code) {
        selectResult(code)
    }

    function pickDuty(index) {
        if (index >= 0 && index < dutyOptionList.length)
            dutyIndex = index
    }

    function pickJob(index) {
        if (index >= 0 && index < jobOptionList.length)
            jobIndex = index
    }

    function goToStep(step) {
        if ((recordSaved || awaitingRetry) && step !== 3)
            return
        const next = Math.max(1, Math.min(3, step))
        if (next === currentStep)
            return
        stepDirection = next > currentStep ? 1 : -1
        currentStep = next
        editorContent.viewport.contentY = 0
        stepSwitch.stop()
        if (dialog.stepAnimates) {
            stepProgress = 0
            stepSwitch.start()
        } else {
            stepProgress = 1
        }
        if (next === 2)
            Qt.callLater(editorContent.showDutySelection)
    }

    function nextStep() {
        goToStep(currentStep + 1)
    }

    function prevStep() {
        goToStep(currentStep - 1)
    }

    /// Only a user edit of 日期 moves the entry and end dates along, and only
    /// those that were still on the old day.
    function setMatchedDate(value) {
        if (value === matchedDate)
            return
        const previous = matchedDate
        if (enteredDate === previous) {
            // An estimate taken from the match moves with it: it is still the
            // same estimate on the new day, not a measured entry (review L1-1).
            if (estimatedEntry && enteredDate + " " + canonicalTime(enteredTime) === estimatedEntryAt)
                estimatedEntryAt = value + " " + canonicalTime(enteredTime)
            enteredDate = value
        }
        if (endedDate === previous)
            endedDate = value
        matchedDate = value
    }

    function markCompleted() {
        selectResult("COMPLETED")
        contributesToGoal = true
        // Only the reason this dialog pre-filled for a correction gives way: a
        // typed reason is the player's, and a new record corrects no
        // recognition (review L1-7).
        if (editMode && Theme.storedReason(reasonText) === "手动核对并修正记录")
            reasonText = qsTranslate("SystemReason", "实际已通关，修正识别结果")
    }

    function estimateEntryFromMatch() {
        if (!buildUtc(matchedDate, matchedTime))
            return
        enteredDate = matchedDate
        enteredTime = matchedTime
        estimatedEntry = true
        estimatedEntryAt = enteredDate + " " + canonicalTime(enteredTime)
        errorText = ""
        errorCode = ""
        if (noteText.indexOf(estimateNote) < 0 && noteText.indexOf(estimateNoteTranslated) < 0) {
            noteText = noteText.trim() ? noteText.trim() + "\n" + estimateNote : estimateNote
            estimateNoted = true
        }
    }

    function dropReplacedEstimate() {
        if (!estimatedEntry || enteredDate + " " + canonicalTime(enteredTime) === estimatedEntryAt)
            return
        estimatedEntry = false
        estimatedEntryAt = ""
        if (estimateNoted) {
            noteText = noteText.split("\n").filter(function(line) { return !isEstimateNote(line) })
                               .join("\n")
            estimateNoted = false
        }
    }

    function timeOrEmpty(utc) {
        const value = Runtime.fmt.localTime(utc)
        if (value === Runtime.fmt.dash())
            return ""
        const millis = new Date(utc).getMilliseconds()
        return millis > 0 ? value + "." + String(millis).padStart(3, "0") : value
    }

    function dateOrEmpty(utc) {
        const value = Runtime.fmt.localDate(utc)
        return value === Runtime.fmt.dash() ? "" : value
    }

    /// One spelling per time of day, HH:mm:ss[.zzz]: 20:41, 20:41:00 and
    /// 20:41:00.000 are the same instant. TimeField drops a zero ":00" when the
    /// player leaves it while a record reads back as HH:mm:ss, so the form
    /// compares and builds times in this spelling and an untouched field is no
    /// edit (review OL-3). Text that is not a time stays as typed, for the
    /// validator to refuse.
    function canonicalTime(value) {
        const text = value === undefined || value === null ? "" : String(value).trim()
        const match = /^(\d{1,2}):(\d{1,2})(?::(\d{1,2})(?:\.(\d{1,3}))?)?$/.exec(text)
        if (!match)
            return text
        const hour = Number(match[1]), minute = Number(match[2])
        const second = match[3] === undefined ? 0 : Number(match[3])
        if (hour > 23 || minute > 59 || second > 59)
            return text
        const msec = match[4] === undefined ? 0 : Number(match[4].padEnd(3, "0"))
        const pad = function(number) { return String(number).padStart(2, "0") }
        return pad(hour) + ":" + pad(minute) + ":" + pad(second)
               + (msec > 0 ? "." + String(msec).padStart(3, "0") : "")
    }

    function optionIndex(list, key, value) {
        if (value === null || value === undefined)
            return 0
        for (let i = 1; i < list.length; ++i) {
            if (list[i][key] === value)
                return i
        }
        return 0
    }

    function resultIndex(code) {
        for (let i = 0; i < resultOptions.length; ++i) {
            if (resultOptions[i].value === code)
                return i
        }
        return 0
    }

    /// The player-facing label for a result code; the raw token is a
    /// maintainer detail and never reaches the normal view.
    function resultLabel(code) {
        return resultOptions[resultIndex(code)].label
    }

    function currentDutyOptions() {
        return dutyOptionList
    }

    function currentJobOptions() {
        return jobOptionList
    }

    function lookupByIndex(list, index) {
        return index >= 0 && index < list.length ? list[index] : null
    }

    /// The record's (Chinese) name of the chosen duty: a value, never shown as is.
    function selectedDutyName() {
        const duty = lookupByIndex(dutyOptionList, dutyIndex)
        return duty ? (duty.duty_name || dialog.unknownDutyValue) : dialog.unknownDutyValue
    }

    /// The chosen duty as shown, in the interface language.
    function selectedDutyLabel() {
        const duty = lookupByIndex(dutyOptionList, dutyIndex)
        return duty && dutyIndex > 0 ? (Theme.dutyChoiceLabel(duty) || qsTr("未知副本")) : qsTr("未知副本")
    }

    /// 「伊弗利特讨伐战 · 20级 · 2.x」 for the step 2 header.
    function selectedDutySummary() {
        const duty = lookupByIndex(dutyOptionList, dutyIndex)
        if (!duty || dutyIndex === 0)
            return ""
        const parts = [Theme.dutyChoiceLabel(duty) || qsTr("未知副本")]
        if (typeof duty.duty_level === "number" && duty.duty_level > 0)
            parts.push(qsTr("%1级").arg(duty.duty_level))
        if (duty.version)
            parts.push(duty.version)
        return parts.join(" · ")
    }

    /// The record's (Chinese) name of the chosen job: a value, never shown as is.
    function selectedJobName() {
        const job = lookupByIndex(jobOptionList, jobIndex)
        return job ? (job.job_name || dialog.unknownJobValue) : dialog.unknownJobValue
    }

    /// The chosen job as shown, in the interface language.
    function selectedJobLabel() {
        const job = lookupByIndex(jobOptionList, jobIndex)
        return job && jobIndex > 0 ? (Theme.jobName(job) || qsTr("未知")) : qsTr("未知")
    }

    function buildUtc(dateText, timeText) {
        if (!timeText || timeText.trim().length === 0)
            return null
        // Typed in the 显示时区; C++ turns it into the UTC text, never a JavaScript Date
        // (which knows only the system zone).
        const value = Runtime.runForm.toUtcIso(dateText, canonicalTime(timeText))
        return value ? value : null
    }

    function fieldUtc(dateText, timeText, key) {
        const original = editMode && runData ? runData[key] : null
        // Leave untouched UTC text intact, including subsecond precision and
        // the original instant if local daylight-saving time is ambiguous.
        if (original && dateText.trim() === dateOrEmpty(original)
                && canonicalTime(timeText) === canonicalTime(timeOrEmpty(original)))
            return original
        return buildUtc(dateText, timeText)
    }

    // Use the same instants for order validation and submission. In particular,
    // an untouched time in a repeated hour keeps the offset it was recorded with.
    function resolvedTimestamps() {
        return {
            matched: fieldUtc(matchedDate, matchedTime, "matched_at_utc"),
            entered: fieldUtc(enteredDate, enteredTime, "entered_at_utc"),
            ended: fieldUtc(endedDate, endedTime, "ended_at_utc")
        }
    }

    function refreshRecentDuties() {
        if (typeof Runtime.app !== "undefined" && Runtime.app && typeof Runtime.app.refreshRecentDuties === "function")
            Runtime.app.refreshRecentDuties()
    }

    function resetWizard() {
        currentStep = 1
        partyFilter = ""
        levelFilter = ""
        difficultyFilter = ""
        dutyQuery = ""
        dayFieldsOpen = false
        editorContent.viewport.contentY = 0
    }

    function openForCreate() {
        importedResultSelected = false
        editMode = false
        runData = null
        recordRegion = defaultRecordRegion()
        matchedDate = Runtime.fmt.todayLocal()
        enteredDate = matchedDate
        endedDate = matchedDate
        matchedTime = ""
        enteredTime = ""
        endedTime = ""
        resultCode = "COMPLETED"
        reasonText = qsTranslate("SystemReason", "补录遗漏的导随记录")
        noteText = ""
        reflectionMood = ""
        reflectionText = ""
        resetNoteImages(null)
        contributesToGoal = true
        joinedInProgress = null
        dutyIndex = 0
        jobIndex = 0
        errorText = ""
        errorCode = ""
        externalErrorCode = ""
        externalErrorRunId = ""
        externalErrorNeverSent = false
        externalErrorText = ""
        submission.resetSession()
        estimatedEntry = false
        estimatedEntryAt = ""
        estimateNoted = false
        showTimeDetails = true
        resetWizard()
        refreshRecentDuties()
        // Prefilled texts equal to the last form's raise no change signal: the
        // instants that form remembered, in the zone of its day, must not carry over
        // (re-review RD-4).
        rememberTypedInstants()
        showEditor()
    }

    function openForRun(run) {
        importedResultSelected = false
        editMode = true
        runData = run
        selectAssignmentRegion("")
        recordRegion = run.region || "UNKNOWN"
        matchedDate = Runtime.fmt.localDate(run.matched_at_utc)
        matchedTime = timeOrEmpty(run.matched_at_utc)
        // A missing entry or end starts on the match day, so typing only its
        // time is enough. A date without a time is never sent (buildUtc).
        enteredDate = dateOrEmpty(run.entered_at_utc) || matchedDate
        enteredTime = timeOrEmpty(run.entered_at_utc)
        endedDate = dateOrEmpty(run.ended_at_utc) || matchedDate
        endedTime = timeOrEmpty(run.ended_at_utc)
        resultCode = run.result || "UNKNOWN"
        reasonText = qsTranslate("SystemReason", "手动核对并修正记录")
        noteText = run.note || ""
        resetNoteImages(run)
        contributesToGoal = !!run.contributes_to_goal
        joinedInProgress = run.joined_in_progress === true ? true : (run.joined_in_progress === false ? false : null)
        const duties = dutyOptionList
        const retainedIndex = duties.findIndex(function(row) { return row.preservesRunDuty === true })
        dutyIndex = retainedIndex >= 0 ? retainedIndex : optionIndex(duties, "content_id", run.content_id)
        originalDutyIndex = dutyIndex
        jobIndex = optionIndex(jobOptionList, "job_id", run.job_id)
        errorText = ""
        errorCode = ""
        externalErrorCode = ""
        externalErrorRunId = ""
        externalErrorNeverSent = false
        externalErrorText = ""
        submission.resetSession()
        estimatedEntry = false
        estimatedEntryAt = ""
        estimateNoted = false
        showTimeDetails = false
        resetWizard()
        refreshRecentDuties()
        showEditor()
    }

    // ------------------------------------------------------ 备注图片 --
    function resetNoteImages(run) {
        savedRunId = ""
        pendingImageAdds = []
        removedImagePaths = []
        existingImages = imageStore && run && run.run_id ? imageStore.imagesFor(run.run_id) : []
    }

    /// 添加图片: the system chooser, then stageNoteImage.
    function pickNoteImage() {
        if (!imageStore)
            return
        const path = imageStore.pickImage()
        if (path && path.length > 0)
            stageNoteImage(path)
    }

    /// Stages `path` for the next save. Refusals (not an image, too large,
    /// too many) land in the step 3 banner. Returns whether it was staged.
    function stageNoteImage(path) {
        if (!imageStore)
            return false
        const look = imageStore.inspect(path)
        if (!look.ok) {
            errorCode = "ERR_NOTE_IMAGE"
            errorText = look.error
            return false
        }
        if (noteImageRows.length >= imageStore.maxImagesPerRun) {
            errorCode = "ERR_NOTE_IMAGE"
            errorText = qsTr("一条记录最多保存 %1 张图片。").arg(imageStore.maxImagesPerRun)
            return false
        }
        for (let i = 0; i < pendingImageAdds.length; ++i) {
            if (pendingImageAdds[i].path === look.path)
                return true
        }
        pendingImageAdds = pendingImageAdds.concat([
            { path: look.path, url: look.url, name: look.name, byte_count: look.byte_count, pending: true }
        ])
        if (errorCode === "ERR_NOTE_IMAGE") {
            errorCode = ""
            errorText = ""
        }
        return true
    }

    /// Drops a staged file, or marks an existing image for deletion on save.
    function unstageNoteImage(row) {
        if (!row || !row.path)
            return
        if (row.pending) {
            pendingImageAdds = pendingImageAdds.filter(function(item) { return item.path !== row.path })
            return
        }
        if (removedImagePaths.indexOf(row.path) < 0)
            removedImagePaths = removedImagePaths.concat([row.path])
    }

    // Compatibility entry points; staging and partial-save state live in the
    // coordinator so a host can be replaced without replacing the workflow.
    function commitNoteImages(runId) { return submission.commitNoteImages(runId) }
    function finishWithImages(runId) { submission.finishWithImages(runId) }

    /// The fields a correction can carry: HistoryController's contractRunFields,
    /// less pending_review, which this form never edits.
    readonly property var correctionFields: [
        "content_id", "duty_name", "duty_category", "job_id", "matched_at_utc", "entered_at_utc",
        "ended_at_utc", "duration_ms", "result", "contributes_to_goal", "note", "joined_in_progress"
    ]

    function collectFields() {
        const duty = lookupByIndex(dutyOptionList, dutyIndex)
        const preserveDuty = editMode && runData && duty && (duty.preservesRunDuty
                || (runData.content_id !== null && runData.content_id !== undefined && duty.content_id === runData.content_id))
        const job = lookupByIndex(jobOptionList, jobIndex)
        const preserveJob = editMode && runData && job && job.preservesRunJob
        const times = resolvedTimestamps()
        const matchedUtc = times.matched
        const enteredUtc = times.entered
        const endedUtc = times.ended
        const durationUnchanged = editMode && runData
                && enteredUtc === runData.entered_at_utc && endedUtc === runData.ended_at_utc
        // A saved unknown duration stays unknown while its entry time is kept:
        // editing the end of an estimated run must not count queue time. A real
        // entry time restores the calculation. Only an entry estimated from the
        // match (entry = match) is such an estimate; a measured entry - a run
        // recovered after a crash, ended at the restart - gets its duration once
        // the real end is filled in (review L1-4). Qt can expose a null QVariant
        // as either null or undefined in QML; retain both forms.
        const unknownDurationRetained = editMode && runData && (runData.duration_ms === null || runData.duration_ms === undefined)
                && enteredUtc && enteredUtc === runData.entered_at_utc
                && runData.entered_at_utc === runData.matched_at_utc
        const durationMs = estimatedEntry || unknownDurationRetained ? null
                : durationUnchanged ? runData.duration_ms : enteredUtc && endedUtc
                ? Math.max(0, new Date(endedUtc) - new Date(enteredUtc))
                : null

        return {
            region: recordRegion,
            content_id: preserveDuty ? runData.content_id : duty && duty.content_id !== undefined ? duty.content_id : null,
            territory_id: preserveDuty ? runData.territory_id : duty && duty.territory_id !== undefined ? duty.territory_id : null,
            duty_name: preserveDuty ? runData.duty_name : duty && duty.content_id !== null && duty.duty_name !== undefined
                       ? duty.duty_name : null,
            duty_category: preserveDuty ? runData.duty_category : duty && duty.duty_category !== undefined ? duty.duty_category : null,
            duty_level: preserveDuty ? runData.duty_level : duty && duty.duty_level !== undefined ? duty.duty_level : null,
            duty_expansion: preserveDuty ? runData.duty_expansion : duty && duty.duty_expansion !== undefined ? duty.duty_expansion : null,
            job_id: preserveJob ? runData.job_id : job && job.job_id !== undefined ? job.job_id : null,
            job_name: preserveJob ? runData.job_name : job && job.job_id !== null && job.job_name !== undefined
                      ? job.job_name : dialog.unknownJobValue,
            role: preserveJob ? runData.role : job && job.role !== undefined ? job.role : "UNKNOWN",
            matched_at_utc: matchedUtc,
            entered_at_utc: enteredUtc,
            ended_at_utc: endedUtc,
            duration_ms: durationMs,
            result: resultCode,
            contributes_to_goal: contributesToGoal,
            joined_in_progress: joinedInProgress,
            note: noteText
        }
    }

    function submit() {
        if (!canUseEditTarget) return
        if (submission.resume()) return
        if (hasRegionAssignment && !assignmentProfileReady) {
            errorCode = "ERR_BAD_REQUEST"
            errorText = assignmentProgressText
            return
        }
        if (assignmentHasDutyEdit) {
            errorCode = "ERR_BAD_REQUEST"
            errorText = qsTr("请先保存区服与角色，再按目标区服更正副本。")
            return
        }
        if (!editMode && reflectionText.trim().length > 2000) {
            errorCode = "ERR_BAD_REQUEST"
            errorText = qsTr("心得不能超过 2000 个字符。")
            return
        }
        // A manual record's 心得 is stored with a mood the player chose; 不填写
        // beside a written 心得 was stored as 顺利 (audit 2026-11-03 L1-4).
        if (!editMode && reflectionText.trim().length > 0 && reflectionMood.length === 0) {
            errorCode = "ERR_BAD_REQUEST"
            errorText = qsTr("写了心得时，请在「这次感觉」中选择顺利、一般或糟心。")
            return
        }
        const verdict = Runtime.runForm.validate(validationState(retainsIncompleteImportedFacts), beforeState)
        const confirmationOnly = editMode && (confirmsImportedFacts || assignmentProfileReady)
            && !verdict.ok && verdict.code === "ERR_NO_CHANGES"
        // An unchanged form with staged images is not "nothing to do": the
        // images alone are applied, without a correction and without a revision.
        if (!verdict.ok && !confirmationOnly && verdict.code === "ERR_NO_CHANGES" && editMode && imagesDirty) {
            errorCode = ""
            errorText = ""
            finishWithImages(runData && runData.run_id ? runData.run_id : "")
            return
        }
        errorCode = verdict.ok || confirmationOnly ? "" : verdict.code
        errorText = verdict.ok || confirmationOnly ? "" : Runtime.app.errorText(verdict.message, verdict.code)
        if (!verdict.ok && !confirmationOnly)
            return

        const fields = collectFields()
        if (!editMode) {
            // The dialog stays open until AppController reports the outcome:
            // a Collector refusal (ERR_TIME_ORDER, ERR_REASON_REQUIRED …) has
            // to land in this form, not only in a toast that replaces it.
            // A pre-filled reason is stored in its source text.
            submission.begin(true, fields, Theme.storedReason(reasonText))
            return
        }

        const changes = { }
        for (const key in fields) {
            // Display-only fields (role, job_name, territory_id, duty_level …)
            // never reach the Collector - HistoryController sends only these -
            // so they can neither make a correction nor stop "no changes" from
            // being noticed (review OL-3).
            if (dialog.correctionFields.indexOf(key) < 0)
                continue
            // During a region move keep the captured duty identity verbatim, including legacy placeholders.
            if (assignmentProfileReady && (key === "content_id" || key === "duty_name" || key === "duty_category"))
                continue
            // An untouched empty note is "" here and null in the record: not a change.
            if (key === "note" && !fields.note && !runData.note)
                continue
            // "Not known" is null here and null or absent (an older Collector) in the record.
            if (key === "joined_in_progress"
                    && (fields[key] === null || fields[key] === undefined)
                    && (runData[key] === null || runData[key] === undefined))
                continue
            if (JSON.stringify(fields[key]) !== JSON.stringify(runData[key]))
                changes[key] = fields[key]
        }
        // A deliberate imported outcome decision clears legacy review while
        // retaining any unknown endpoints. Other corrections retain outcome state.
        if (confirmsImportedFacts)
            changes.result = fields.result
        // 未知副本 clears the duty, the zone it was recognised by included, and
        // the Collector does that only for an explicit content_id: null. A run
        // known by its zone alone already has a null content_id, so it is named
        // all the same (review OG-1).
        if (!assignmentProfileReady && dutyIndex === 0 && !("content_id" in changes)
                && ((runData.content_id !== null && runData.content_id !== undefined)
                    || (runData.territory_id !== null && runData.territory_id !== undefined) || !!runData.duty_name))
            changes.content_id = null
        // A null duration must be explicit when a timestamp changed, otherwise the
        // Collector derives it and counts queue time as if it were measured duty time.
        if (fields.duration_ms === null && (fields.entered_at_utc !== runData.entered_at_utc
                                           || fields.ended_at_utc !== runData.ended_at_utc))
            changes.duration_ms = null
        if (assignmentProfileReady)
            changes.region_assignment = { region: assignmentRegion, profile_id: assignmentProfileId,
                                          expected_baseline: assignmentExpectedBaseline,
                                          baseline_overlap: assignmentOverlap }
        if (Object.keys(changes).length === 0) {
            // Images alone are not a correction: nothing goes to the Collector
            // and no revision is written, the files are simply applied.
            if (imagesDirty) {
                finishWithImages(runData && runData.run_id ? runData.run_id : "")
                return
            }
            errorCode = "ERR_NO_CHANGES"
            errorText = qsTr("还没有修改记录内容。")
            return
        }

        submission.begin(false, changes, Theme.storedReason(reasonText))
    }

    /// Preserve the shell's reply ownership and acceptance surface.
    function ownsReply(runId) { return submission.ownsReply(runId) }
    function acceptSubmission(runId) { return submission.acceptSubmission(runId) }

    onExternalErrorTextChanged: {
        if (externalErrorText.length === 0)
            return
        const text = externalErrorText
        const code = externalErrorCode
        const neverSent = externalErrorNeverSent
        const runId = externalErrorRunId
        // Drain this inbox even when it belongs to a previous form session.
        externalErrorText = ""
        externalErrorCode = ""
        externalErrorRunId = ""
        externalErrorNeverSent = false
        submission.rejectSubmission(runId, code, text, neverSent)
    }

    /// Every field the validator and the Collector can refuse - reason, dates,
    /// times - and the error banner itself are on step 3, so a refusal brings
    /// that step up and scrolls the banner into view.
    onErrorTextChanged: {
        if (errorText.length === 0)
            return
        if (currentStep !== 3)
            goToStep(3)
        Qt.callLater(function() {
            if (editorContent.viewport.contentHeight > editorContent.viewport.height)
                editorContent.viewport.contentY = editorContent.viewport.contentHeight - editorContent.viewport.height
        })
    }

    // ------------------------------------------------------------ 视图 --
    contentItem: EditRunContent {
        id: defaultBody
        dialog: editorController
    }
}
