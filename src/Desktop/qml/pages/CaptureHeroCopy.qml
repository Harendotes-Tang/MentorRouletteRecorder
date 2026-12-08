import QtQuick
import MentorRecorder 1.0

// What the hero card says: one headline, one line under it, at most one detail
// line, a tone and the page badge, for the state the page is in. A capture
// status not read yet comes first: nothing else is known then (review K2-1).
// The rest follows AutomaticRecordingController::project(): a missing Npcap,
// a game to choose, a capture that decodes nothing, 本机校准, the closed game,
// then the ordinary blocked / checking / listening states.
// Every sentence is written for the player: no opcode, no token, no id.
QtObject {
    id: copy

    // The CaptureChainModel the hero card reads; the waiting texts use its verdicts.
    property var chain: null
    readonly property CalibrationCopy calibration: CalibrationCopy {}

    readonly property var npcap: Runtime.app.npcapInfo
    readonly property string npcapStatus: String(copy.npcap.status || "")
    // The verdict of CaptureChainModel.statusKnown: without a capture status -
    // no pipe, a Collector that refused to start or exited, a failed read - a
    // missing npcap_installed is not a missing driver.
    readonly property bool statusKnown: Runtime.app.backendConnected
                                        && Runtime.app.captureStatus.npcap_installed !== undefined
    readonly property bool npcapNotInstalled: !Runtime.app.npcapInstalled || copy.npcapStatus === ""
                                              || copy.npcapStatus === "NOT_INSTALLED"
    // Installed is not enough: NOT_WINPCAP_COMPATIBLE, NPCAP_ADMIN_ONLY and
    // LOAD_FAILED are installed drivers this Collector still cannot open.
    readonly property bool npcapProblem: copy.statusKnown
        && (!Runtime.app.npcapInstalled || (copy.npcapStatus !== "" && copy.npcapStatus !== "READY"))
    readonly property bool choosingGame: Runtime.app.gameSelection.selectionRequired
    readonly property bool gameRunning: Runtime.app.ffxivRunning
    readonly property bool silent: Runtime.app.captureMidstreamSuspected || Runtime.app.captureSilent
                                   || Runtime.app.recording.silent
    readonly property string recordingState: Runtime.app.recording.state
    readonly property bool recovering: copy.chain ? copy.chain.recovering : Runtime.app.recording.recovering
    // A 采证 round holds the capture: the formal recording is paused on purpose
    // until it stops (review K2-4).
    readonly property bool observing: copy.recordingState === "observing" || Runtime.app.validationActive

    // 本机校准 speaks only while the recording controller agrees: the game is
    // closed (nothing else can be said), the controller projects a calibration
    // state, or calibration has produced a recording profile and the capture is
    // listening. A capture error or an unconfirmed setting outranks a finished
    // calibration, exactly as in project().
    readonly property bool calibrationSpeaks: copy.calibration.active
        && (!copy.gameRunning || Runtime.app.recording.calibrating
            || (copy.calibration.recording && copy.recordingState === "listening"))

    // connecting | broken | choosing | observing | recovering | silent | calibration
    // | waiting | blocked | elsewhere | partial | normal | checking
    // "elsewhere" is listening on another card because the game's could not be
    // opened (CaptureChainModel.listeningElsewhere, audit 2026-12-02 K2-1).
    // "partial" is listening while some of the game's connections cannot be read
    // until a new login, once game data has been decoded; before that it is "normal"
    // (CaptureChainModel.connectionsUnread, audit 2026-12-06 K2-1, review RV-QML-2).
    // An incident the recording controller keeps across a lost connection is
    // still what the sidebar says, so it stays the page's verdict too.
    readonly property string kind: !copy.statusKnown ? (Runtime.app.recording.blocked ? "blocked" : "connecting")
        : copy.npcapProblem ? "broken"
        : copy.choosingGame ? "choosing"
        : copy.observing ? "observing"
        : copy.recovering ? "recovering"
        : (copy.chain && copy.chain.recoveryBlocked) ? "blocked"
        : (copy.silent && copy.gameRunning) ? "silent"
        : copy.calibrationSpeaks ? "calibration"
        : !copy.gameRunning ? "waiting"
        : (Runtime.app.recording.blocked || copy.recordingState === "blocked") ? "blocked"
        : copy.recordingState === "listening"
          ? (copy.chain && copy.chain.listeningElsewhere ? "elsewhere"
             : copy.chain && copy.chain.connectionsUnread ? "partial" : "normal")
        : "checking"

    readonly property string tone: {
        switch (copy.kind) {
        case "broken":
        case "choosing":
        case "observing":
        case "silent":
        case "elsewhere":
        case "partial":
            return "warn"
        case "calibration":
            return copy.calibration.tone
        case "blocked":
            return "bad"
        case "normal":
            return "ok"
        default:
            return "off"
        }
    }

    // The page badge, in the words the sidebar uses for the same state.
    readonly property string badge: {
        switch (copy.kind) {
        case "broken":
            return qsTr("需手动记录")
        case "choosing":
            return qsTr("等待选择游戏")
        case "observing":
            return qsTr("采证中")
        case "silent":
            return qsTr("暂时读不到游戏数据")
        case "recovering":
            return qsTr("自动寻找网络路径")
        case "calibration":
            return copy.calibration.badge
        case "waiting":
            return qsTr("等待游戏启动")
        case "blocked":
            return qsTr("无法自动记录")
        // Still listening, as the sidebar says; the headline says what is missed.
        case "elsewhere":
        case "partial":
        case "normal":
            return qsTr("自动监听中")
        default:
            return qsTr("检查中")
        }
    }

    function headline() {
        switch (copy.kind) {
        case "connecting":
            // The recording controller's words for the same wait.
            return Runtime.app.backendConnected ? qsTr("正在获取自动记录状态…") : qsTr("正在连接自动记录服务…")
        case "broken":
            return copy.npcapNotInstalled ? qsTr("未安装 Npcap，自动记录已停用")
                                          : qsTr("Npcap 暂时用不了，自动记录已停用")
        case "choosing":
            return qsTr("等待选择游戏")
        case "observing":
            // Only a supported version records before and after the round
            // (review RV4-2); on a new region nothing is paused.
            return copy.chain && copy.chain.profileReady ? qsTr("新区服采证进行中，自动记录已暂停")
                                                         : qsTr("新区服采证进行中")
        case "recovering":
            return qsTr("正在自动寻找游戏网络路径")
        case "silent":
            return Runtime.app.captureMidstreamSuspected ? qsTr("已连接游戏，但还读不到游戏数据") : copy.badge
        case "calibration":
            return copy.calibration.headline()
        case "waiting":
            return qsTr("等待游戏启动")
        case "blocked":
            return qsTr("暂时不会自动记录")
        case "elsewhere":
            return qsTr("正在监听，但游戏使用的网卡暂时打不开")
        case "partial":
            return qsTr("部分游戏连接读不到，进出副本可能漏记")
        case "normal":
            return qsTr("自动记录已开启，正在读取游戏数据")
        default:
            return qsTr("正在检查能否自动记录")
        }
    }

    function text() {
        switch (copy.kind) {
        case "connecting":
            // Without a pipe the title bar's sentence says why: still starting,
            // refused to start, waiting to restart.
            return Runtime.app.backendConnected ? "" : Runtime.app.collectorStatusText
        case "broken":
            return copy.npcapExplanation()
        case "choosing":
            // The reason is on the 记录对象 card and in the chain summary.
            return qsTr("在下方「记录对象」里点选要记录的游戏窗口。")
        case "observing":
            // A region without any support is not called an unsupported version
            // (audit 2026-11-20, K4-2), as on the other cards of the page.
            return copy.chain && copy.chain.profileReady ? qsTr("停止采证后会恢复自动记录。")
                 : copy.chain && copy.chain.profileStatus !== "" && !copy.chain.buildUnknown
                   && copy.chain.regionUnsupported
                 ? qsTr("停止采证后恢复正常检测；这个区服暂不自动记录。")
                 : copy.chain && copy.chain.profileStatus !== ""
                 ? qsTr("停止采证后恢复正常检测；当前游戏版本暂不自动记录。")
                 : qsTr("停止采证后恢复正常检测。")
        case "silent":
            // The Collector's hint when it sent one, otherwise the sentence the
            // recording controller chose for this silent_reason.
            return copy.withoutPagePointer(Runtime.app.captureHealthText || Runtime.app.recording.message)
        case "recovering":
            return copy.withoutPagePointer(Runtime.app.captureHealthText || Runtime.app.recording.message)
        case "calibration":
            return copy.calibration.explanation()
        case "waiting":
            return copy.waitingText()
        case "blocked":
            return copy.blockedText()
        case "elsewhere":
            // 网卡选择 is named only while the page shows it.
            return copy.chain && copy.chain.adapterPickerShown
                ? qsTr("游戏使用的网卡暂时无法打开，软件正在监听另一张网卡，这期间可能记录不到导随。软件会自动重试，一般稍等即可；如果一直如此，可以在下方「网卡选择」里指定游戏使用的网卡。")
                : qsTr("游戏使用的网卡暂时无法打开，软件正在监听另一张网卡，这期间可能记录不到导随。软件会自动重试，一般稍等即可。")
        case "partial":
            // The Collector's sentence: what was missed and that a new login reads it.
            return copy.withoutPagePointer(copy.chain.unreadConnectionsText)
        case "normal":
            return qsTr("进本和出本会自动记录。识别到通关后会自动填写结果；如果没有识别到，请在离开副本后打开记录补上结果。")
        default:
            return Runtime.app.recording.message
        }
    }

    // A third, figure-bearing line: the decode counters while nothing decodes.
    function detail() {
        if (copy.kind !== "silent")
            return ""
        return qsTr("成功读取 %1 条 · 读取失败 %2 次")
               .arg(copy.counter("messages_decoded")).arg(copy.counter("decode_errors"))
    }

    function counter(key) {
        const value = Runtime.app.captureCounters[key]
        return (value === undefined || value === null) ? Runtime.fmt.dash() : Runtime.fmt.count(value)
    }

    // GetStatus.npcap.status (CaptureWire.StatusExtras), in words.
    function npcapReason() {
        switch (copy.npcapStatus) {
        case "NOT_WINPCAP_COMPATIBLE": return qsTr("Npcap 没有以 WinPcap 兼容模式安装。")
        case "NPCAP_ADMIN_ONLY": return qsTr("Npcap 被设为仅限管理员使用，而本软件没有以管理员身份运行。")
        case "LOAD_FAILED": return qsTr("Npcap 已登记，但驱动文件无法加载。")
        default: return qsTr("Npcap 暂时用不了。")
        }
    }

    // The fixed sentence covers a missing driver. For a driver that is present
    // but unusable, the Collector's own install_hint names the exact fix, so the
    // UI and --capture-doctor never disagree.
    function npcapExplanation() {
        const base = qsTr("自动记录需要 Npcap 驱动，请自行下载安装。安装前仍可手动记录、查看统计、导出和备份。")
        if (copy.npcapNotInstalled)
            return base
        // install_hint_ref renders the hint in the interface language
        // (contracts/collector-texts.md); its Chinese otherwise.
        const hint = copy.npcap.install_hint
            ? Runtime.fmt.collectorText(copy.npcap.install_hint_ref, copy.npcap.install_hint)
            : Runtime.app.adapterInfo.install_hint
            ? Runtime.fmt.collectorText(Runtime.app.adapterInfo.install_hint_ref, Runtime.app.adapterInfo.install_hint)
            : ""
        return copy.npcapReason() + (hint.length > 0 ? hint : base)
    }

    // 游戏未运行: with the installed version known the profile question already
    // has an answer; the version itself is never named here.
    function waitingText() {
        const chain = copy.chain
        if (!chain || chain.buildUnknown)
            return qsTr("启动游戏后会自动检查游戏版本，确认能否自动记录。无需手动操作。")
        if (chain.profileStatus === "")
            return qsTr("正在检查已安装的游戏版本。启动游戏后会自动继续。")
        if (chain.profileReady)
            return qsTr("已支持安装在这台电脑上的游戏版本。启动游戏后会自动记录。")
        if (chain.regionUnsupported)
            return qsTr("已安装游戏所在的区服暂不支持自动记录。启动游戏后会再次检查。")
        return qsTr("当前安装的游戏版本暂不支持自动记录。启动游戏后会再次检查。")
    }

    // The recording controller's sentences point at 「捕获诊断」 (since 5ee8133;
    // 「请查看诊断」 before), which is pointless on 捕获诊断 itself (review K2-3).
    // The pointer goes wherever it stands - a sentence of its own, a closing or
    // an opening clause, an alternative - and the rest of the sentence stays:
    // Chinese and Traditional Chinese by their phrasing (「查看 / 檢視」). Only
    // 查看 is a pointer; 「请在「捕获诊断」重新检测…」 is an instruction and stays.
    function withoutPagePointer(message) {
        const original = String(message || "").trim()
        const pointer = "(?:查看|檢視)(?:「捕获诊断」|「擷取診斷」)(?:中的(?:说明|說明))?"
        let text = original
        // 「…，请查看「捕获诊断」中的说明。」 / 「…，再查看「捕获诊断」。」: the clause goes, its stop stays.
        text = text.replace(new RegExp("[，,]\\s*(?:请|請|并|並|再)?" + pointer + "(?=[。.]|$)", "g"), "")
        // 「请点「重试自动记录」或查看「捕获诊断」」: the alternative goes.
        text = text.replace(new RegExp("或" + pointer, "g"), "")
        // 「请查看「捕获诊断」，期间可以先手动记录」 / 「…，也可以回到…」: the opening
        // clause goes, and the 也 that leaned on it.
        text = text.replace(new RegExp("(?:请|請|再)?" + pointer + "[，,]\\s*(?:也(?=可以))?", "g"), "")
        // A sentence of its own goes with its full stop.
        text = text.replace(new RegExp("\\s*(?:请|請|并|並|再)?" + pointer + "[。.]?", "g"), "")
        text = text.replace(/[，,]?\s*(?:请|并)?查看诊断。?\s*$/, "")
        // Another interface language: only a sentence that is nothing but the
        // pointer goes, as the translations (i18n/*.ts) word it; a sentence that
        // also says what to do stays whole (review RV4-1).
        const page = qsTranslate("CapturePage", "捕获诊断")
        if (page !== "捕获诊断") {
            const name = page.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")
            const alone = ["See (?:the instructions in )?“" + name + "”\\.",
                           "「" + name + "」(?:の説明)?を確認してください。"]
            for (let index = 0; index < alone.length; ++index)
                text = text.replace(new RegExp("(^|[。.!?！？])\\s*" + alone[index], "g"), "$1")
        }
        text = text.trim()
        if (text !== original && text.length > 0 && !/[。！？.!?]$/.test(text))
            //: The full stop that closes a sentence.
            text += qsTr("。")
        return text
    }

    // The recording controller's sentence is already written for the player.
    // Its pointer to this page goes (withoutPagePointer), and the raw code it
    // appends for an error this build has no wording for (「（代码 ERR_…）」)
    // never reaches a player's page.
    function blockedText() {
        // Every card the Collector tried failed to open, and those were all the
        // usable cards: its sentence asks for a choice that cannot help, so the
        // page says what can (audit 2026-12-02, K2-2).
        if (copy.chain && copy.chain.noAdapterOpens)
            return qsTr("Npcap 没能打开这台电脑上的任何一张网卡，换选网卡也无济于事，软件会自动重试。如果一直如此，请点「重新检测网卡」；仍然不行时，重新安装 Npcap（勾选「Install Npcap in WinPcap API-compatible Mode」），然后重新启动本软件。")
        let text = String(Runtime.app.recording.message || "")
        // Without a capture status the page hides the install steps a kept Npcap incident
        // points at, so its instruction goes and its verdict stays (audit 2026-11-20, K2-1).
        // The incident is recognised as the recording controller's own catalogue entry in
        // whatever language is on screen - the same lookup that produced the message - not by
        // a pattern over its wording, which missed zh-TW, en and ja (audit 2026-11-26, K2-4).
        if (!copy.statusKnown && text === qsTranslate("mr::AutomaticRecordingController",
                "尚未安装 Npcap 驱动，暂时不能自动记录。请按「捕获诊断」中的说明安装。"))
            return qsTr("尚未安装 Npcap 驱动，暂时不能自动记录。")
        text = text.replace(/（代码 [^）]*）/g, "")
        // The same bracket in another interface language, e.g. "(code ERR_…)".
        text = text.replace(/\s*[（(][^（）()]*\b[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+[）)]/g, "")
        text = copy.withoutPagePointer(text)
        if (text.length > 0 && !/[。！？.!?]$/.test(text))
            //: The full stop that closes a sentence.
            text += qsTr("。")
        return text
    }
}
