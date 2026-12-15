pragma ComponentBehavior: Bound

import QtQuick
import MentorRecorder 1.0

// ---------------------------------------------------------------------------
// 新区服采证 · one round as the page tells it.
//
// Everything the Collector knows comes from App.validationStatus
// ($defs/CaptureValidationStatus); this object only derives the five-step story
// from it (which step is current, is the data readable, is it anomalous) and
// keeps what the page itself remembers for the round: the moment each marker
// was pressed, the 这一轮的情况 chips, which files were copied, the few words the
// 回传说明 needs. None of that is sent anywhere: the report is a text the player
// copies and hands over privately.
//
// Every stored value is replaced, never mutated, so bindings re-evaluate.
// ---------------------------------------------------------------------------
QtObject {
    id: session

    // -------------------------------------------------- the Collector's facts --
    readonly property var status: Runtime.app.validationStatus
    readonly property string state: Runtime.app.validationState
    readonly property bool active: Runtime.app.validationActive
    readonly property bool recording: state === "RECORDING"
    readonly property bool loaded: Runtime.app.validationStatusLoaded
    readonly property bool fileSaved: Runtime.app.validationSaved
    readonly property var startedAt: status.started_at_utc || null
    readonly property var endedAt: status.ended_at_utc || null
    // One round = one Collector session. The id, else the start time, else "".
    readonly property string roundKey: status.session_id ? String(status.session_id)
                                     : (startedAt ? String(startedAt) : "")

    function counter(key) {
        const value = session.status[key]
        return (value === undefined || value === null) ? null : Number(value)
    }
    readonly property var messageCount: session.counter("message_count")
    readonly property var markerCount: session.counter("marker_count")
    readonly property var decodeErrors: session.counter("decode_error_count")
    readonly property var queueDropped: session.counter("queue_dropped")

    // ------------------------------------------------------- the purpose --
    // What a round is for: "region" (新区服适配, the template observation) or
    // "identity" (角色识别, the guided identity round). The player chooses while no
    // round is under way; once there is one, the Collector's identity_probe says
    // which it is, so a page reopened in the middle of a round shows the right steps.
    property string purpose: "region"
    // A purpose asked for (the other kind's entry on 捕获诊断) while a finished round is still on
    // the page: that round stays with what was filled in for its hand-over, and the round after it
    // is of this kind - from 开始下一轮, or from 开始采证 straight after a failed round. "" while
    // nothing waits (review 2026-12-14, #35).
    property string nextPurpose: ""
    readonly property string nextPurposeLabel: nextPurpose === "identity" ? qsTranslate("EvidenceSetupStep", "角色识别")
                                               : nextPurpose === "region" ? qsTranslate("EvidenceSetupStep", "新区服适配")
                                               : ""
    /// What an entry on 捕获诊断 asks for: the purpose itself while no round is on the page; while a
    /// finished one is, the round after it - nothing, if that is the kind already on screen. A
    /// round under way changes nothing.
    function choosePurpose(wanted) {
        if (session.blank) {
            session.purpose = wanted
            session.nextPurpose = ""
        } else if (session.ended) {
            session.nextPurpose = (wanted === "identity") === session.identity ? "" : wanted
        }
    }
    /// The round asked for while the last one was on the page becomes the page's purpose: once that
    /// round is put away, or once a new one is under way (it is then what the Collector says it is).
    function takeNextPurpose() {
        if (session.nextPurpose.length === 0)
            return
        session.purpose = session.nextPurpose
        session.nextPurpose = ""
    }
    onActiveChanged: if (session.active) session.takeNextPurpose()
    readonly property bool identity: (session.active || session.ended)
                                     ? !!session.status.identity_probe : session.purpose === "identity"
    // INCOMPLETE | DISTINGUISHED | SAME_IDENTITY | UNSTABLE, or "" outside an identity round.
    readonly property string identityResult: session.identity && session.status.identity_result
                                             ? String(session.status.identity_result) : ""
    readonly property bool identityJudged: identityResult.length > 0 && identityResult !== "INCOMPLETE"
    // The Collector's reading of each confirmed step ($defs/CaptureValidationStatus
    // identity_steps): true when it named someone, false when the step was confirmed
    // too early to tell, null while the step is not confirmed or not yet answered.
    function stepNamed(code) {
        const steps = session.identity ? (session.status.identity_steps || []) : []
        for (let index = 0; index < steps.length; ++index) {
            if (steps[index].marker === code)
                return !!steps[index].named
        }
        return null
    }
    // A confirmed step that named nobody is asked for again.
    function stepNeedsRetry(index) {
        const mark = session.marks[index]
        return session.identity && !!mark && mark !== "skip"
               && session.stepNamed(session.identityDefs[index].code) === false
    }
    // The three logins are confirmed: there is something to say, a verdict or why not.
    readonly property bool identityAnswered: identity && marks.slice(0, 3).every(function(mark) { return !!mark && mark !== "skip" })
    readonly property bool identityShown: identityJudged || (identityAnswered && identityResult === "INCOMPLETE")
    readonly property string identityTone: identityResult === "DISTINGUISHED" ? "ok"
                                           : identityResult === "INCOMPLETE" || identityResult === "" ? "warn" : "bad"
    // The verdict is about the connection identifier this round read, never about the login
    // identifier the automatic identification uses; every sentence says which (audit
    // 2026-11-20, K4-3), from step 3 on, not only in step 5's closing hint.
    readonly property string identityVerdict: {
        switch (session.identityResult) {
        case "DISTINGUISHED": return qsTr("可以区分：两个角色读到的连接标识不同，回到角色 A 时与第一次相同。")
        case "SAME_IDENTITY": return qsTr("不能区分：两个角色读到的连接标识相同。")
        case "UNSTABLE": return qsTr("连接标识不稳定：角色 A 前后读到的连接标识不一致。")
        case "INCOMPLETE":
            // Over, no step can be confirmed again: the round is to be done anew.
            return session.ended
                   ? qsTr("这一轮没有得出结论：前三步没有全部确认并读到数据。请退出游戏后重做一轮，每一步进入游戏后等十秒左右再确认。")
                   : qsTr("还不能判断：有的步骤确认得太早，没读到数据。在游戏里等十秒左右，再点那一步的「重新确认」。")
        default: return ""
        }
    }

    // -------------------------------------------------------- the round --
    // 「开始下一轮」: the Collector still reports the finished round, the page
    // is back at step 1 until a new session starts.
    property string dismissedRound: ""
    readonly property bool dismissed: dismissedRound.length > 0 && dismissedRound === roundKey && !active

    // "idle" | "failed" | "cancelled" | "waiting" | "cancelling" | "capturing"
    // | "stopping" | "saved"
    // A wait that is given up (取消等待, or the time limit ran out) passes through
    // STOPPING and ends COMPLETED with reason CANCELLED and no trace. The
    // Collector only counts once recording has started, so a null message_count
    // tells that STOPPING apart from one that is saving a file: the page stays at
    // step 2 meanwhile and is back at step 1 with the Collector's sentence after.
    readonly property string phase: {
        if (session.active)
            return session.state === "WAITING" ? "waiting"
                 : session.state === "STOPPING" ? (session.messageCount === null ? "cancelling" : "stopping")
                 : "capturing"
        if (session.dismissed)
            return "idle"
        if (session.state === "COMPLETED")
            return session.status.reason === "CANCELLED" ? "cancelled" : "saved"
        if (session.state === "FAILED")
            return "failed"
        return "idle"
    }
    readonly property bool idle: phase === "idle" || phase === "failed" || phase === "cancelled"
    // Nothing of a round to show: the clock, the counters and the summary rest.
    readonly property bool blank: phase === "idle" || phase === "cancelled"
    readonly property bool saved: phase === "saved"
    // A round that is over with something to hand over: saved, or failed with
    // whatever it left (review K4-4: 失败也照样回传已有的文件).
    readonly property bool ended: phase === "saved" || phase === "failed"

    // The game, as the Collector last saw it (GetStatus.game).
    readonly property bool gameRunning: Runtime.app.ffxivRunning
    readonly property bool npcapInstalled: Runtime.app.npcapInstalled
    // Formal recording of a verified build cannot be turned into 采证.
    readonly property bool formalRecording: Runtime.app.capturing
                                            && Runtime.app.protocolProfileStatus === "VERIFIED"
    // The second round (EvidenceCandidateRound) holds the ordinary capture while it is on;
    // the two rounds never run together.
    readonly property bool candidateRoundRunning: !!Runtime.app.captureSettings.candidate_validation_enabled
    readonly property bool canStart: idle && npcapInstalled && !gameRunning && !formalRecording
                                     && !candidateRoundRunning && adapterAvailable
                                     && Runtime.app.templateObservationActionEnabled
                                     && !Runtime.app.captureCommandBusy

    // Which button started the capture command now under way: only that one shows
    // the turning ring, though every button waits on the same flag. "" for a
    // command started elsewhere (the main window, the float).
    property string commandBy: ""
    readonly property bool commandBusy: Runtime.app.captureCommandBusy
    onCommandBusyChanged: if (!commandBusy) commandBy = ""
    // Call right after the button's action: the command flag is raised at once.
    function claimCommand(name) { session.commandBy = session.commandBusy ? name : "" }

    // ------------------------------------------------------ the clock --
    readonly property EvidenceClock clock: EvidenceClock {}
    readonly property int elapsedSeconds: blank ? 0 : clock.elapsedSeconds
    readonly property string elapsedText: clock.durationText(elapsedSeconds)
    readonly property int maxSeconds: 2 * 3600
    function durationText(seconds) { return session.clock.durationText(seconds) }

    // 报文 per second, from one status to the next.
    property real messageRate: 0
    property var lastRateSample: null
    onMessageCountChanged: {
        const now = Date.now()
        const sample = session.lastRateSample
        if (session.messageCount === null || !session.recording) {
            session.messageRate = 0
            session.lastRateSample = null
            return
        }
        if (sample && now > sample.at && session.messageCount >= sample.count)
            session.messageRate = (session.messageCount - sample.count) / ((now - sample.at) / 1000)
        session.lastRateSample = { at: now, count: session.messageCount }
    }

    // ----------------------------------------------------- readability --
    // 报文 never arriving, or decode failures outrunning them: stop and export.
    // The Collector starts recording at the title screen, where the game's own
    // traffic has no connection yet and nothing can arrive (review K4-1). The 60 s
    // therefore run from the first status that counts a TCP connection of the game
    // (GetStatus.capture.network_path), never from the start of the recording;
    // an unmeasured path (null counts) starts nothing. At the title screen the
    // client already holds web connections (23 to port 443 and 3 to port 80,
    // measured 2026-12-06), which are not the game's traffic: a Collector that
    // counts the game's own connections (game_traffic_connections, null when the
    // table was not read) decides by them, and an older one, which leaves the field
    // out, by every connection (audit 2026-12-06, K4-1). The total still has to be
    // above zero, so a game that talks only to a local proxy stays unmeasured.
    readonly property bool gameConnected: {
        const path = Runtime.app.captureStatus.network_path
        if (!path)
            return false
        const total = Number(path.ipv4_connections || 0) + Number(path.ipv6_connections || 0)
                      - Number(path.loopback_connections || 0)
        if (path.game_traffic_connections === undefined)
            return total > 0
        return typeof path.game_traffic_connections === "number" && path.game_traffic_connections > 0
               && total > 0
    }
    // Date.now() of that first status in this round; 0 while there has been none.
    property real connectedSince: 0
    function noteConnection() {
        if (session.recording && session.gameConnected && session.connectedSince === 0)
            session.connectedSince = Date.now()
    }
    onGameConnectedChanged: session.noteConnection()
    onRecordingChanged: {
        session.noteConnection()
        session.noteOodleSearch(Runtime.app.captureStatus)
        // Nothing else reads GetStatus during a round once 报文 arrive, and the
        // capture's own facts (how it reads the game's data) are first there now.
        if (session.recording)
            Runtime.app.refreshStatus()
    }
    readonly property int connectedSeconds: session.connectedSince > 0
                                            ? Math.max(0, Math.floor((session.clock.now - session.connectedSince) / 1000)) : 0
    // While a recording has counted nothing and the game is not yet known to be
    // online, GetStatus is read now and then: during a 采证 round nothing else
    // reads it (the recording controller is paused).
    readonly property Timer connectionProbe: Timer {
        interval: 10000
        repeat: true
        // A waiting round too: the sidebar would otherwise keep the "FF14 未运行" it had
        // when the round began, with the game on screen (2026-11-20).
        running: session.phase === "waiting"
                 || (session.recording && session.messageCount === 0 && session.connectedSince === 0)
        onTriggered: Runtime.app.refreshStatus()
    }
    readonly property bool stalled: recording && messageCount === 0 && connectedSince > 0 && connectedSeconds >= 60
    // The connection the 60 s wait for cannot be seen: the system's connection table
    // could not be read (null counts), or the game talks only to this machine (a local
    // proxy). Nothing then starts the 60 s, so a round that has recorded for five
    // minutes with no 报文 says so in amber - not the red verdict, which needs a
    // measured connection (audit 2026-11-10, K4-1).
    readonly property bool connectionUnmeasured: {
        const path = Runtime.app.captureStatus.network_path
        if (!path)
            return true
        const unread = function(value) { return value === null || value === undefined }
        if (unread(path.ipv4_connections) || unread(path.ipv6_connections))
            return true
        const loopback = Number(path.loopback_connections || 0)
        return loopback > 0 && Number(path.ipv4_connections) + Number(path.ipv6_connections) - loopback <= 0
    }
    readonly property int quietAfterSeconds: 300
    readonly property bool quiet: {
        if (!session.recording || session.messageCount !== 0 || session.connectedSince > 0
                || !session.connectionUnmeasured || !session.startedAt)
            return false
        const since = Date.parse(String(session.startedAt))
        return !isNaN(since) && session.clock.now - since >= session.quietAfterSeconds * 1000
    }
    readonly property bool decodeStorm: recording && decodeErrors !== null && decodeErrors > 0
                                        && decodeErrors >= Math.max(10, messageCount || 0)
    readonly property bool anomaly: stalled || decodeStorm
    readonly property string anomalyTitle: messageCount === 0
                                           ? (decodeErrors > 0 ? qsTr("报文一直为 0，解码失败在快速增加") : qsTr("报文一直为 0"))
                                           : qsTr("解码失败在快速增加")
    readonly property int readableAt: 100
    readonly property real readProgress: messageCount === null ? 0 : Math.min(1, messageCount / readableAt)
    readonly property bool readable: recording && !anomaly && (messageCount || 0) >= readableAt

    // ---------------------------------------------------------- steps --
    readonly property var stepTitles: session.identity ? [
        qsTr("选择区服和网卡"),
        qsTr("启动游戏，等到可以登录"),
        qsTr("轮流登录两个角色"),
        qsTr("停止采证，查看结论"),
        qsTr("打包回传给维护者")
    ] : [
        qsTr("选择区服和网卡"),
        qsTr("启动游戏，登录后确认数据可读"),
        qsTr("排一把随机，按事件标记"),
        qsTr("停止采证，保存文件"),
        qsTr("打包回传给维护者")
    ]
    // Set by 下一步：生成回传说明.
    property bool reportOpen: false
    readonly property int step: {
        switch (session.phase) {
        case "waiting": return 2
        case "cancelling": return 2
        case "capturing": return (session.identity || session.readable || session.markedAny) && !session.anomaly ? 3 : 2
        case "stopping": return 4
        case "saved":
        case "failed": return session.reportOpen ? 5 : 4
        default: return 1
        }
    }
    // Done steps the player reopened, by number.
    property var openedSteps: ({})
    function stepStatus(n) {
        // A round that failed never finished marking, and one that failed before its
        // data was readable never confirmed that either: neither step is ticked.
        if ((session.phase === "failed" || session.status.error_code)
                && (n === 3 || (n === 2 && n < session.step && (session.messageCount || 0) < session.readableAt)))
            return "todo"
        return n < session.step ? "done" : n === session.step ? "cur" : "todo"
    }
    function stepOpen(n) {
        const status = session.stepStatus(n)
        return status === "cur" || (status === "done" && !!session.openedSteps[n])
    }
    function toggleStep(n) {
        const copy = Object.assign({}, session.openedSteps)
        copy[n] = !copy[n]
        session.openedSteps = copy
    }

    // --------------------------------------------------- region / adapter --
    readonly property string regionSettingLabel: {
        const code = Runtime.app.captureSettings.region_override
        switch (code) {
        case "CN": return qsTr("国服 CN")
        case "TC": return qsTr("繁中服 TC")
        case "GLOBAL": return qsTr("国际服 GLOBAL")
        default: return qsTr("自动")
        }
    }
    // The maintainer's view keeps the adapter id beside the name (K2-4).
    readonly property bool technical: Runtime.app.maintainerToolsVisible
    // The adapter the player chose is still listed. StartCaptureValidation sends
    // the chosen id whatever the list says, and the Collector then waits for that
    // adapter until the round is cancelled, so a chosen adapter that is gone is
    // shown as such and blocks 开始采证 - never shown as 自动选择 (review I4-2).
    readonly property bool adapterAvailable: {
        const id = Runtime.app.captureAdapterId
        if (!id)
            return true
        for (let index = 0; index < Runtime.app.captureAdapters.length; ++index) {
            if (Runtime.app.captureAdapters[index].adapter_id === id)
                return true
        }
        return false
    }
    readonly property var adapterChoices: {
        const choices = [{ adapter_id: "", label: qsTr("自动选择（唯一推荐网卡）") }]
        for (let index = 0; index < Runtime.app.captureAdapters.length; ++index) {
            const row = Runtime.app.captureAdapters[index]
            const name = row.friendly_name || row.description || qsTr("未命名适配器")
            choices.push({
                adapter_id: row.adapter_id,
                label: !session.technical
                       ? (row.recommended ? qsTr("%1 · 推荐").arg(name) : name)
                       : (row.recommended ? qsTr("%1 · %2 · 推荐") : qsTr("%1 · %2"))
                         .arg(name, row.adapter_id)
            })
        }
        if (!session.adapterAvailable)
            choices.push({
                adapter_id: Runtime.app.captureAdapterId,
                label: !session.technical ? qsTr("已选网卡不可用")
                                          : qsTr("%1 · %2").arg(qsTr("已选网卡不可用"), Runtime.app.captureAdapterId)
            })
        return choices
    }
    function adapterIndex(adapterId) {
        for (let index = 0; index < session.adapterChoices.length; ++index) {
            if (session.adapterChoices[index].adapter_id === adapterId)
                return index
        }
        return 0
    }
    readonly property string adapterLabel: {
        const id = Runtime.app.captureAdapterId
        for (let index = 0; index < Runtime.app.captureAdapters.length; ++index) {
            const row = Runtime.app.captureAdapters[index]
            if (row.adapter_id === id)
                return row.friendly_name || row.description || qsTr("未命名适配器")
        }
        return id ? qsTr("已选网卡不可用") : qsTr("自动选择")
    }

    // ---------------------------------------------------------- markers --
    // An identity round has its own five: what to do in the game (trigger and
    // detail) and the button to press once it is done (label).
    readonly property var identityDefs: [
        { code: "character_a", label: qsTr("已进入游戏"), trigger: qsTr("登录角色 A"),
          detail: qsTr("任选一个角色登录，进入游戏"), optional: false },
        { code: "character_b", label: qsTr("已进入游戏"), trigger: qsTr("换成角色 B"),
          detail: qsTr("返回角色选择，登录另一个角色"), optional: false },
        { code: "character_a_again", label: qsTr("已进入游戏"), trigger: qsTr("换回角色 A"),
          detail: qsTr("再返回角色选择，登录第一步用的那个角色"), optional: false },
        { code: "after_teleport", label: qsTr("已传送"), trigger: qsTr("用角色 A 传送一次"),
          detail: qsTr("传送到任意以太之光，到达后再点"), optional: true },
        { code: "after_duty", label: qsTr("已离开副本"), trigger: qsTr("用角色 A 进出一次副本"),
          detail: qsTr("任意副本，进去再出来之后再点"), optional: true }
    ]
    readonly property var markerDefs: session.identity ? session.identityDefs : session.eventDefs
    readonly property var eventDefs: [
        { code: "queued", label: qsTr("已排队"), trigger: qsTr("开始排队") },
        { code: "pop", label: qsTr("已匹配"), trigger: qsTr("匹配弹窗出现") },
        { code: "entered", label: qsTr("已进入"), trigger: qsTr("读条结束进本") },
        { code: "victory", label: qsTr("已胜利"), trigger: qsTr("出现通关提示") },
        { code: "left", label: qsTr("已离开"), trigger: qsTr("离本回到外面") }
    ]
    // Per marker: null, "skip", or { at: <ISO 8601 UTC> }.
    property var marks: [null, null, null, null, null]
    readonly property bool markedAny: marks.some(function(mark) { return mark && mark !== "skip" })
    readonly property int markedCount: marks.filter(function(mark) { return mark && mark !== "skip" }).length
    readonly property int nextMarkIndex: marks.indexOf(null)
    // 角色识别 compares the three logins with each other, so none of them can be left
    // out or taken out of turn: a step is reached once every login before it is
    // confirmed and read (a login confirmed too early is confirmed again first), and
    // the two optional steps come after the three. The events of a run have no such order.
    function stepReachable(index) {
        if (!session.identity)
            return true
        for (let earlier = 0; earlier < Math.min(index, 3); ++earlier) {
            const mark = session.marks[earlier]
            if (!mark || mark === "skip" || session.stepNeedsRetry(earlier))
                return false
        }
        return true
    }
    function markerEnabled(index) {
        return session.recording && Runtime.app.validationMarkerEnabled && session.stepReachable(index)
               && (session.marks[index] === null || session.stepNeedsRetry(index))
    }
    // Pressing a later marker records the earlier ones as 漏按 (never back-dated).
    // The press is drawn at once but stays pending until the Collector answers:
    // a refusal or a lost answer puts back what the press changed, so a marker
    // trace.jsonl does not hold is never ticked or reported (review I4-1). One
    // marker is in flight at a time (validationMarkerEnabled waits for it).
    property var pendingMark: null
    function mark(index) {
        if (!session.markerEnabled(index))
            return
        const copy = session.marks.slice()
        let skipped = false
        for (let earlier = 0; earlier < index; ++earlier) {
            if (copy[earlier] === null) {
                copy[earlier] = "skip"
                skipped = true
            }
        }
        copy[index] = { at: new Date().toISOString() }
        // 漏按 is a word of the event round; a skipped step of an identity round is just skipped.
        skipped = skipped && !session.identity
        session.pendingMark = { marks: session.marks, missWasSet: !!session.chips.miss, skipped: skipped }
        session.marks = copy
        if (skipped)
            session.chips = Object.assign({}, session.chips, { miss: true })
        Runtime.app.addTemplateObservationMarker(session.markerDefs[index].code)
        // Not sent at all (no connection, another command running): nothing to wait for.
        if (session.pendingMark && !Runtime.app.markerCommandBusy)
            session.revertMark()
    }
    function revertMark() {
        const pending = session.pendingMark
        if (!pending)
            return
        session.pendingMark = null
        session.marks = pending.marks
        if (pending.skipped && !pending.missWasSet)
            session.chips = Object.assign({}, session.chips, { miss: false })
    }
    readonly property Connections markerReplies: Connections {
        target: Runtime.app
        // A refused or timed-out marker (AddCaptureValidationMarker's failure is
        // reported as a "validation" mutation).
        function onMutationFailed(code, message, kind) {
            if (kind === "validation")
                session.revertMark()
        }
        // The answer arrived: taken, unless the connection it was sent on is gone,
        // in which case nothing says it reached the trace.
        function onValidationChanged() {
            if (!session.pendingMark || Runtime.app.markerCommandBusy)
                return
            if (Runtime.app.validationStatusLoaded)
                session.pendingMark = null
            else
                session.revertMark()
        }
    }

    // --------------------------------------------- roulette and the round --
    property string rouletteType: "mentor"
    property string rouletteOther: ""
    readonly property string rouletteLabel: rouletteType === "mentor" ? qsTr("指导者随机")
                                            : rouletteOther.length > 0 ? qsTr("其他随机（%1）").arg(rouletteOther)
                                            : qsTr("其他随机")
    readonly property var chipDefs: [
        { key: "mid", label: qsTr("中途加入") },
        { key: "fail", label: qsTr("未通关") },
        { key: "miss", label: qsTr("漏按") },
        { key: "late", label: qsTr("点晚") },
        { key: "dc", label: qsTr("断线") }
    ]
    property var chips: ({})
    // \a value: what the chip asked for (Chip.toggled); a flip when omitted.
    function toggleChip(key, value) {
        const copy = Object.assign({}, session.chips)
        copy[key] = value === undefined ? !copy[key] : !!value
        session.chips = copy
    }
    readonly property var chipsOn: chipDefs.filter(function(chip) { return !!session.chips[chip.key] })
                                           .map(function(chip) { return chip.label })

    // ----------------------------------------------------------- files --
    // How this round's capture came to read the game's data
    // (GetStatus.capture.oodle_*), kept for the round because the capture stops
    // before the report is written: "found" when the Collector searched this
    // machine's game program and used what it found (a discovered.* id),
    // "failed" when a round fell back to the built-in table, which it does only
    // once that search came up short. The search's result is written nowhere
    // but collector-*.log, so the log is then required (audit 2026-11-20, I4-1).
    property string oodleSearch: ""
    function noteOodleSearch(capture) {
        if (!session.recording || !capture)
            return
        if (String(capture.oodle_profile_id || "").indexOf("discovered.") === 0)
            session.oodleSearch = "found"
        else if (capture.oodle_signature_source === "builtin")
            session.oodleSearch = "failed"
    }
    readonly property var captureNow: Runtime.app.captureStatus
    onCaptureNowChanged: session.noteOodleSearch(session.captureNow)
    // Both required cases are the ones in which the Collector writes excerpts of the
    // game program's instruction bytes into the log (docs/privacy-boundary.md §8), so
    // both say so (audit 2026-11-26 K4-1).
    readonly property string logFileDesc: session.oodleSearch === "found"
        ? qsTr("这一轮用了软件在本机找到的读取方法，维护者要用日志里的查找结果为这个区服适配；含几小段游戏主程序的指令字节，在数据目录 logs")
        : session.oodleSearch === "failed"
          ? qsTr("这一轮软件没能在本机找到读懂游戏数据的方法，维护者要用日志里的查找结果排查；含几小段游戏主程序的指令字节，在数据目录 logs")
          : qsTr("启动或采证出错时，在数据目录 logs；软件读不懂游戏数据格式时，含几小段游戏主程序的指令字节")
    // The real products of a round (docs/ui-design.md §4.4); the required ones
    // first, then those a maintainer asks for only when needed.
    readonly property var fileDefs: {
        // The order branches on this local, not on log.required: qmlcachegen 6.12.1 crashes
        // compiling a member read of an object literal whose object then goes into an array.
        const logRequired = session.oodleSearch.length > 0
        const log = { key: "log", name: "collector-*.log", desc: session.logFileDesc, mono: true,
                      required: logRequired, action: "logs", hint: "" }
        const ver = { key: "ver", name: "ffxivgame.ver", desc: qsTr("无法识别游戏版本时，在游戏目录"), mono: true, required: false, action: "", hint: "" }
        return [
            { key: "shot", name: qsTr("状态截图"), desc: qsTr("含状态和四项计数"), mono: false, required: true, action: "", hint: "Win + Shift + S" },
            { key: "trace", name: "trace.jsonl", desc: qsTr("本轮取证数据"), mono: true, required: true, action: "folder", hint: "" },
            { key: "sha", name: "trace.jsonl.sha256", desc: qsTr("校验文件，和上面同一目录"), mono: true, required: true, action: "", hint: "" },
            { key: "diag", name: qsTr("诊断报告 JSON"), desc: qsTr("不含游戏内容、网络地址与账号"), mono: false, required: true, action: "diagnostics", hint: "" }
        ].concat(logRequired ? [log, ver] : [ver, log])
    }
    property var files: ({})
    function toggleFile(key) {
        const copy = Object.assign({}, session.files)
        copy[key] = !copy[key]
        session.files = copy
    }
    readonly property var requiredFiles: fileDefs.filter(function(file) { return file.required })
    readonly property var missingFiles: requiredFiles.filter(function(file) { return !session.files[file.key] })
    readonly property int copiedRequired: requiredFiles.length - missingFiles.length

    // ------------------------------------------------ 采证前可选检查 --
    readonly property var preCheckDefs: [
        { key: "backup", label: qsTr("已在「设置 › 数据」备份正式记录（备份只留在本机）") },
        { key: "lang", label: qsTr("切换界面语言后，区服仍然正确") },
        { key: "split", label: qsTr("各区服的成就分开显示，设置互不影响") },
        { key: "manual", label: qsTr("手动补录能找到对应区服的副本") }
    ]
    property var preChecks: ({})
    function togglePreCheck(key) {
        const copy = Object.assign({}, session.preChecks)
        copy[key] = !copy[key]
        session.preChecks = copy
    }
    readonly property int preChecksDone: preCheckDefs.filter(function(check) { return !!session.preChecks[check.key] }).length

    // ------------------------------------------------------- the report --
    property string vpn: "none"
    property string vpnName: ""
    property string duty: ""
    property string job: ""

    // The offset of the clock the report's times are written in: the 显示时区 when the
    // round started (now before it has).
    function utcOffsetLabel() {
        return Runtime.fmt.localUtcOffset(session.startedAt || "")
    }
    function countText(value) { return value === null ? Runtime.fmt.dash() : Runtime.fmt.count(value) }
    // Why a failed round failed, in the Collector's words when it sent some
    // (message_ref), else the sentence for its code - never the code itself.
    readonly property string failureText: session.status.message
        ? Theme.live(Runtime.fmt.collectorText(session.status.message_ref, session.status.message))
        : Runtime.app.errorText("", session.status.error_code || "")
    readonly property string markerLine: {
        const parts = []
        for (let index = 0; index < session.markerDefs.length; ++index) {
            const mark = session.marks[index]
            const name = session.identity ? session.markerDefs[index].trigger : session.markerDefs[index].label
            if (mark === "skip")
                parts.push(name + " " + (session.identity ? qsTr("已跳过") : qsTr("漏按")))
            else if (mark)
                parts.push(name + " " + Runtime.fmt.localTime(mark.at))
        }
        return parts.length > 0 ? parts.join(" · ") : qsTr("无")
    }
    readonly property string report: session.identity ? session.identityReport : session.regionReport
    // 角色识别: what was done and what came of it. No character is named anywhere,
    // and no file is ticked off: the round hands over its trace and nothing else.
    readonly property string identityReport: {
        const unfilled = qsTr("（未填）")
        const lines = [
            qsTr("【导随记录器 · 角色识别采证回报】"),
            qsTr("软件版本：%1").arg("v" + Runtime.app.appVersion),
            qsTr("游戏版本：%1").arg(Theme.live(Runtime.fmt.gameVersionLabel(Runtime.app.captureStatus.game_build))),
            qsTr("系统：%1").arg(Runtime.app.systemVersion),
            qsTr("测试时间：%1 – %2（%3）")
                .arg(session.startedAt ? Runtime.fmt.localDateTime(session.startedAt) : unfilled,
                     session.endedAt ? Runtime.fmt.localTime(session.endedAt) : (session.active ? qsTr("进行中") : unfilled),
                     session.utcOffsetLabel()),
            qsTr("区服设置 / 网卡：%1 · %2").arg(session.regionSettingLabel, session.adapterLabel),
            qsTr("步骤：%1").arg(session.markerLine),
            qsTr("结论：%1").arg(session.identityVerdict || qsTr("无")),
            qsTr("计数：报文 %1 · 已写入标记 %2 · 解码失败 %3 · 队列丢弃 %4")
                .arg(session.countText(session.messageCount),
                     session.countText(session.markerCount),
                     session.countText(session.decodeErrors),
                     session.countText(session.queueDropped))
        ]
        if (session.phase === "failed")
            lines.push(qsTr("结果：%1").arg(session.failureText))
        return lines.join("\n")
    }
    readonly property string regionReport: {
        const unfilled = qsTr("（未填）")
        const vpnText = session.vpn === "none" ? qsTr("未使用")
                      : (session.vpn === "acc" ? qsTr("加速器") : "VPN") + (session.vpnName ? " · " + session.vpnName : "")
        const attached = session.fileDefs.filter(function(file) { return !!session.files[file.key] })
                                         .map(function(file) { return file.name })
        const lines = [
            qsTr("【导随记录器 · 新区服采证回报】"),
            qsTr("软件版本：%1").arg("v" + Runtime.app.appVersion),
            qsTr("游戏版本：%1").arg(Theme.live(Runtime.fmt.gameVersionLabel(Runtime.app.captureStatus.game_build))),
            qsTr("系统：%1").arg(Runtime.app.systemVersion),
            qsTr("测试时间：%1 – %2（%3）")
                .arg(session.startedAt ? Runtime.fmt.localDateTime(session.startedAt) : unfilled,
                     session.endedAt ? Runtime.fmt.localTime(session.endedAt) : (session.active ? qsTr("进行中") : unfilled),
                     session.utcOffsetLabel()),
            qsTr("区服设置 / 网卡：%1 · %2").arg(session.regionSettingLabel, session.adapterLabel),
            qsTr("加速器或 VPN：%1").arg(vpnText),
            qsTr("随机类型：%1").arg(session.rouletteLabel),
            qsTr("副本 / 职业：%1 · %2").arg(session.duty || unfilled, session.job || unfilled),
            qsTr("标记：%1").arg(session.markerLine),
            qsTr("情况：%1").arg(session.chipsOn.length > 0 ? session.chipsOn.join(qsTr("、")) : qsTr("无")),
            qsTr("计数：报文 %1 · 已写入标记 %2 · 解码失败 %3 · 队列丢弃 %4")
                .arg(session.countText(session.messageCount),
                     session.countText(session.markerCount),
                     session.countText(session.decodeErrors),
                     session.countText(session.queueDropped)),
            qsTr("附件：%1").arg(attached.length > 0 ? attached.join(qsTr("、")) : qsTr("无"))
        ]
        if (session.phase === "failed")
            lines.push(qsTr("结果：%1").arg(session.failureText))
        if (session.missingFiles.length > 0)
            lines.push(qsTr("缺失：%1").arg(session.missingFiles.map(function(file) { return file.name }).join(qsTr("、"))))
        return lines.join("\n")
    }

    // -------------------------------------------------------- summaries --
    function summary(n) {
        switch (n) {
        case 1:
            return session.regionSettingLabel + " · " + session.adapterLabel
                   + (session.startedAt ? " · " + qsTr("开始于 %1").arg(Runtime.fmt.localTime(session.startedAt)) : "")
        case 2:
            // A round stopped or failed before the data was readable says only its count.
            return session.anomaly ? qsTr("数据异常，已停止")
                 : (session.messageCount || 0) >= session.readableAt
                   ? qsTr("数据可读 · 报文 %1").arg(session.countText(session.messageCount))
                   : qsTr("报文 %1").arg(session.countText(session.messageCount))
        case 3:
            if (session.identity)
                // The steps confirmed, not the marker lines written: every 重新确认 writes one
                // more line for the same step (audit 2026-11-19, K4-2).
                return qsTr("已确认 %1 / 5 步").arg(Math.min(session.markedCount, 5))
            // The Collector's count of written markers outlives this page; the
            // page's own clicks stand in until it has reported one.
            return qsTr("%1 · 标记 %2 / 5").arg(session.rouletteLabel,
                                              session.markerCount !== null ? Math.max(session.markerCount, session.markedCount) : session.markedCount)
        case 4:
            if (session.identity)
                return !(session.saved && session.fileSaved) ? qsTr("已结束，文件不完整")
                     : session.identityResult === "DISTINGUISHED" ? qsTr("已保存 · 连接标识可以区分")
                     : session.identityJudged ? qsTr("已保存 · 连接标识未能区分") : qsTr("已保存 · 没有得出结论")
            return (session.saved && session.fileSaved ? qsTr("已保存 · 文件 %1 / %2") : qsTr("文件不完整 · 文件 %1 / %2"))
                   .arg(session.copiedRequired, session.requiredFiles.length)
        default:
            return ""
        }
    }

    // ------------------------------------------------------- the badge --
    readonly property string badgeTone: {
        switch (session.phase) {
        case "waiting": return "warn"
        case "cancelling": return "warn"
        case "capturing": return session.anomaly ? "bad" : session.quiet ? "warn" : "ok"
        case "stopping": return "warn"
        case "saved": return session.fileSaved ? "ok" : "warn"
        case "failed": return "bad"
        default: return "off"
        }
    }
    // What a waiting round waits for. The game has started in every case but the first
    // two, so "等待游戏启动" there contradicts the screen behind the window.
    readonly property string waitingTitle: {
        switch (String(session.status.reason || "")) {
        case "WAITING_ADAPTER": return qsTr("等待可用的网卡")
        case "WAITING_IDENTITY": return qsTr("等待读取游戏版本")
        case "WAITING_REGION": return qsTr("等待识别区服")
        case "WAITING_CONNECTION_CHECK": return qsTr("等待确认游戏连接")
        case "WAITING_RESTART": return qsTr("等待游戏重新启动")
        // The Collector waits with WAITING_GAME for a client to be chosen as well as for
        // one to start; with several on screen it is the choice (audit 2026-11-20, K4-4).
        default: return Runtime.app.gameSelection.selectionRequired ? qsTr("等待选择游戏") : qsTr("等待游戏启动")
        }
    }
    readonly property string badgeText: {
        switch (session.phase) {
        case "waiting": return session.waitingTitle
        case "cancelling": return qsTr("正在取消等待")
        case "capturing": return session.anomaly ? qsTr("数据异常") : session.quiet ? qsTr("还没有收到报文") : qsTr("正在取证")
        case "stopping": return qsTr("正在保存")
        case "saved": return session.fileSaved ? qsTr("已保存") : qsTr("已结束，文件不完整")
        case "failed": return qsTr("失败")
        default: return qsTr("尚未开始")
        }
    }

    // --------------------------------------------------------- actions --
    function start() {
        if (!session.canStart)
            return
        // The round asked for to come next, else what the page shows: after a failed round the
        // kind of the round still on screen, otherwise the purpose chosen.
        Runtime.app.setTemplateObservationIdentity(session.nextPurpose.length > 0
                                                   ? session.nextPurpose === "identity" : session.identity)
        Runtime.app.toggleTemplateObservation()
    }
    function stop() {
        if (session.active)
            Runtime.app.toggleTemplateObservation()
    }
    function stopAndExport() {
        session.stop()
        Runtime.app.exportDiagnosticsReport()
    }
    // A new Collector session clears what the page remembered of the last one.
    // The page remembers which round its data belongs to: a status that names no
    // round (the pipe dropped, the status was cleared) changes nothing, the same
    // round seen again keeps everything, and any other round starts clean -
    // whatever order its state and its id are notified in (review K4-3).
    property string dataRound: ""
    onRoundKeyChanged: {
        if (session.roundKey.length === 0 || session.roundKey === session.dataRound)
            return
        const first = session.dataRound.length === 0
        session.dataRound = session.roundKey
        if (!first)
            session.resetRound()
    }
    Component.onCompleted: {
        session.dataRound = session.roundKey
        session.noteConnection()
    }
    function resetRound() {
        session.takeNextPurpose()
        session.pendingMark = null
        session.connectedSince = 0
        session.oodleSearch = ""
        session.marks = [null, null, null, null, null]
        session.chips = {}
        session.files = {}
        session.openedSteps = {}
        session.reportOpen = false
        session.rouletteType = "mentor"
        session.rouletteOther = ""
        session.vpn = "none"
        session.vpnName = ""
        session.duty = ""
        session.job = ""
        session.messageRate = 0
        session.lastRateSample = null
    }
    function startNextRound() {
        session.dismissedRound = session.roundKey
        session.resetRound()
    }
}
