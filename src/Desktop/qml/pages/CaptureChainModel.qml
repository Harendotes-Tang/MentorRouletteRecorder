import QtQuick
import MentorRecorder 1.0

// 链路 as data: FF14 进程 → Npcap → 适配器 → 协议档案, read off the contract and
// turned into the four nodes of the hero card and its one-line summary. No
// layout here, so the hero card and the page's copy (CaptureHeroCopy) read the
// same verdicts.
//   FF14 进程  capture.ffxiv_running / ffxiv_process_id, and while the game is
//              closed the installed capture.game_build the Collector read off disk
//   Npcap      GetStatus.npcap.version / status, capture.npcap_*
//   适配器     capture.adapter_id joined on ListCaptureAdapters; captureSettings.adapter_id;
//              whether 网卡选择 is offered (adapterChoiceOffered)
//   协议档案   capture.profile_status / profile_origin, App.calibration.state;
//              maintainers read the profile id and the raw status
// A node's tone is "ok", "warn", "bad" or "off"; the summary's is "ok", "wait",
// "warn" or "bad" (a waiting summary reads in the same grey as the nodes' sub
// lines; "warn" - running, but needing attention - reads like "bad").
QtObject {
    id: chain

    /// The hero card's copy: a sentence of the recording controller's is shown in its words.
    property CaptureHeroCopy copy: null

    readonly property var capture: Runtime.app.captureStatus
    readonly property var npcap: Runtime.app.npcapInfo
    readonly property var profile: Runtime.app.protocolProfile
    readonly property bool maintainer: Runtime.app.maintainerToolsVisible

    readonly property bool gameRunning: !!chain.capture.ffxiv_running
    // The 记录对象 card's own verdict, so the two never disagree: a choice is
    // asked for only while a client is listed to choose from. With the only
    // client closed the list is empty and this is ordinary waiting.
    readonly property bool choosingGame: Runtime.app.gameSelection.selectionRequired
    readonly property int gameCount: Runtime.app.gameSelection.choices.length
    readonly property string npcapStatus: String(chain.npcap.status || "")
    // npcap_installed is required in every capture status, so without it - no
    // pipe yet, a Collector that refused to start or exited, a status read that
    // failed - nothing is known about Npcap and nothing is said about it
    // (review K2-1). CaptureHeroCopy reads the same verdict.
    readonly property bool statusKnown: Runtime.app.backendConnected
                                        && Runtime.app.captureStatus.npcap_installed !== undefined
    readonly property bool npcapReady: Runtime.app.npcapInstalled
                                       && (chain.npcapStatus === "" || chain.npcapStatus === "READY")
    readonly property string adapterId: String(chain.capture.adapter_id || "")
    readonly property var adapterRow: adapterById(chain.adapterId)
    function adapterById(id) {
        for (let index = 0; index < Runtime.app.captureAdapters.length; ++index) {
            if (Runtime.app.captureAdapters[index].adapter_id === id)
                return Runtime.app.captureAdapters[index]
        }
        return null
    }
    readonly property bool adapterStale: {
        for (let index = 0; index < Runtime.app.captureAdapters.length; ++index) {
            if (Runtime.app.captureAdapters[index].preference_stale)
                return true
        }
        return false
    }
    readonly property string profileStatus: String(chain.capture.profile_status || "")
    // The region has no support at all (not a patched build of a supported one).
    readonly property bool regionUnsupported: Runtime.app.regionUnsupported === true
                                              && chain.profileStatus === "UNSUPPORTED_BUILD"
    readonly property string profileOrigin: String(chain.capture.profile_origin || "")
    readonly property bool profileReady: chain.profileStatus === "VERIFIED"
    readonly property string calibrationState: Runtime.app.calibration ? Runtime.app.calibration.state : "IDLE"
    // A shared profile records while calibration stays armed beside it, so a
    // verified profile is never "calibrating".
    readonly property bool calibrating: !chain.profileReady
        && ["WAITING", "OBSERVING", "READY", "BLOCKED"].indexOf(chain.calibrationState) >= 0
    // The Collector reads the installed version off disk, so a closed game no
    // longer means an unknown one: only a build it has never located leaves the
    // chain unable to say anything about the profile.
    readonly property bool regionUnknown: !chain.capture.region || chain.capture.region === "UNKNOWN"
    readonly property bool buildUnknown: !chain.capture.game_build || chain.regionUnknown
    // 已安装的游戏版本: the launcher may still patch over it, so it is never
    // called 当前 or 最新 while the game is closed.
    readonly property string installedVersion: Runtime.fmt.gameVersionLabel(chain.capture.game_build)
    // 共享校准 is fetching, verifying or waiting for consent: the calibration
    // row below says what happens next, and this summary must not talk past it.
    readonly property var sharedCalibration: Runtime.app.calibration ? Runtime.app.calibration.shared : null
    readonly property string sharedView: chain.sharedCalibration
                                         ? String(chain.sharedCalibration.view || "none") : "none"
    readonly property bool sharedPending: ["fetching", "verifying", "consent"]
                                          .indexOf(chain.sharedView) >= 0
    readonly property string errorCode: {
        const code = String(chain.capture.last_error_code || "")
        return code === "NONE" ? "" : code
    }
    // The Collector's own sentence behind the code (last_error_text, with
    // last_error_ref for the interface language; contracts/CHANGELOG.md
    // 2026-11-04). A Collector before that sends neither key.
    readonly property bool errorSentenceKnown: chain.capture.last_error_text !== undefined
    readonly property string errorRefKey: chain.capture.last_error_ref && chain.capture.last_error_ref.key
                                          ? String(chain.capture.last_error_ref.key) : ""
    // A function rather than a property: read inside the bindings that say it,
    // so a language switch re-renders it with them. Empty for a code this
    // build words itself, and from a Collector that sent no sentence.
    function collectorErrorSentence() {
        return Runtime.app.recording.collectorErrorSentence(chain.capture, chain.errorCode)
    }
    // The 2026-11-03 report: the Collector refused its own start because it
    // could not tell which card carries the game, and asked for a choice this
    // page did not offer. The catalogue key says which refusal it was; an
    // older Collector sends none, and the only ERR_BAD_REQUEST it records
    // while the game runs is about the card (CaptureController.ChooseAdapter,
    // CapturePathPlan.IsUsable, NpcapPacketReader.AdapterListChanged).
    readonly property bool adapterRefused: chain.errorCode === "ERR_BAD_REQUEST"
        && (!chain.errorSentenceKnown || chain.errorRefKey.indexOf("capture.start.adapter_") === 0)
    // Where the Collector's TCP-table reading put the game's connections:
    // UNMAPPED (on no card of Npcap's) and LOOPBACK (an accelerator's or VPN's
    // local proxy) leave the automatic choice nothing to go on. IPV6_ONLY is not
    // offered: the Collector reads IPv4 only, so no card choice can help, and the
    // hero already says the IPv6 connection cannot be read; nor is LOOPBACK when
    // the Collector says loopback cannot be captured (audit 2026-11-26 K2-1).
    readonly property string pathKind: chain.capture.network_path
                                       ? String(chain.capture.network_path.kind || "") : ""
    readonly property bool adapterOpenFailed: chain.errorRefKey === "capture.start.adapter_candidates_unavailable"
    readonly property bool pathNeedsChoice: chain.pathKind === "UNMAPPED"
        || (chain.pathKind === "LOOPBACK" && chain.capture.network_path.loopback_capture_available !== false)

    /// Mirrors the Collector's CapturePathPlan.IsUsable: a card that is up and
    /// is the loopback card or has an IPv4 address. Any other card the
    /// Collector ignores, so it cannot be chosen either (audit 2026-11-26 K2-2).
    function adapterUsable(row) {
        return !!row && !!row.is_up && (!!row.is_loopback || (row.ipv4_addresses || []).length > 0)
    }
    // An automatic plan tries the selected card and every usable card, at most
    // eight (CapturePathPlan.Create). When every card of the plan failed to
    // open (adapter_candidates_unavailable), a choice can only bring in a card
    // that was not tried, which needs more than eight usable cards; with eight
    // or fewer every one of them has just failed, and 网卡选择 cannot help
    // (audit 2026-12-02, K2-2). The status cannot say which cards failed: the
    // Collector releases the source after this refusal.
    readonly property int usableAdapterCount: {
        let count = 0
        for (let index = 0; index < Runtime.app.captureAdapters.length; ++index) {
            if (chain.adapterUsable(Runtime.app.captureAdapters[index]))
                ++count
        }
        return count
    }
    readonly property bool noAdapterOpens: chain.adapterOpenFailed && chain.usableAdapterCount <= 8

    // The card the Collector recommends: the routed card before login, the one
    // carrying the game after it.
    readonly property string recommendedAdapterId: {
        for (let index = 0; index < Runtime.app.captureAdapters.length; ++index) {
            if (Runtime.app.captureAdapters[index].recommended === true)
                return String(Runtime.app.captureAdapters[index].adapter_id || "")
        }
        return ""
    }
    // Before login the recommended card is only Windows' route for the connection
    // about to open, and the client's web connections at the title screen are not the
    // game's own traffic. A game connection is on the card read when the measured path
    // puts connections there and, from a Collector that counts them
    // (network_path.game_traffic_connections), some are the game's own. Without a
    // measured path (an older Collector) the recommendation is all there is (audit
    // 2026-12-06, K2-2).
    readonly property bool gameConnectionOnReadCard: {
        const path = chain.capture.network_path
        if (!path)
            return true
        if (chain.pathKind !== "SELECTED_INTERFACE" && chain.pathKind !== "MULTIPLE_INTERFACES")
            return false
        if (typeof path.selected_interface_connections !== "number" || path.selected_interface_connections <= 0)
            return false
        return path.game_traffic_connections === undefined
            || (typeof path.game_traffic_connections === "number" && path.game_traffic_connections > 0)
    }
    readonly property int captureOpenFailures: chain.capture.network_path
        && typeof chain.capture.network_path.capture_open_failures === "number"
        ? chain.capture.network_path.capture_open_failures : 0
    // The automatic fallback (audit 2026-12-02, K2-1): the card the game uses,
    // or that was selected for it, could not be opened, and the Collector
    // listens on another one. No status field says so exactly; a running
    // capture whose card is not the recommended one while a planned card
    // failed to open is the closest the contract allows (fix report F1). A
    // path the Collector measured on the card it reads (SELECTED_INTERFACE)
    // means the game is being read, so it is not called a fallback. Known
    // false positive: the game moved to another card that is read fine while
    // some other planned card had failed.
    readonly property bool listeningElsewhere: Runtime.app.capturing && !chain.recovering
        && chain.adapterId.length > 0 && chain.captureOpenFailures > 0 && chain.adaptersFresh
        && chain.recommendedAdapterId.length > 0 && chain.adapterId !== chain.recommendedAdapterId
        && chain.pathKind !== "SELECTED_INTERFACE"
    // The recommendation comes from ListCaptureAdapters, which the app reads
    // again on its own events (a start, a capture state, a region), not on the
    // status poll; after a login the Collector may recommend the card that now
    // carries the game. So when the measured path, the card read or its open
    // failures change during a capture with a card that failed to open (the only
    // time listeningElsewhere can hold), the list is read again with the status,
    // and listeningElsewhere waits for that answer instead of weighing the card
    // against the old recommendation (audit 2026-12-02, RV-QML L-5).
    readonly property string pathFacts: [chain.pathKind, chain.adapterId, chain.captureOpenFailures].join("|")
    property string adaptersReadFor: ""
    readonly property bool adaptersFresh: chain.adaptersReadFor === chain.pathFacts
    function readAdaptersAgain() {
        if (Runtime.app.capturing && chain.captureOpenFailures > 0 && !chain.adaptersFresh)
            Runtime.app.refreshStatus()
    }
    onPathFactsChanged: Qt.callLater(chain.readAdaptersAgain)
    Component.onCompleted: Qt.callLater(chain.readAdaptersAgain)
    property Connections adapterListWatch: Connections {
        target: Runtime.app
        function onAdaptersChanged() { chain.adaptersReadFor = chain.pathFacts }
    }
    // 网卡选择 (CaptureAdapterPicker): while the game runs and the Collector
    // either refused to pick a card, cannot map the game's connections to one,
    // or listens on another card because the game's could not be opened, and
    // nothing else owns the problem - a running recovery is the Collector's own
    // search, and a capture that reads the game has no card problem. A refusal
    // after every card of the plan failed to open is not offered the cards
    // when all of them were tried (noAdapterOpens). The stale-card notice, with
    // its one-click answer, takes its place (adapterPickerShown).
    readonly property bool adapterChoiceOffered: chain.gameRunning && !chain.choosingGame
        && chain.npcapReady && !Runtime.app.validationActive
        && chain.pathRecoveryState !== "RECOVERING"
        && ((chain.adapterRefused && !chain.noAdapterOpens)
            || (chain.pathNeedsChoice && (!Runtime.app.capturing || chain.silent))
            || chain.listeningElsewhere)
    // The stale-card notice (CaptureNotices): the remembered card now carries no
    // game traffic and the Collector recommends another, while the player can
    // act on it (a maintainer, or a Collector that leaves path actions to the
    // player). Not after every card failed to open: the notice would offer a
    // card that has just failed.
    readonly property bool staleNoticeShown: (chain.maintainer
            || (chain.pathRecoveryState !== "NONE" && chain.pathRecoveryState !== "RECOVERING"))
        && !chain.adapterOpenFailed && chain.adapterStale && chain.recommendedAdapterId.length > 0
    // 网卡选择 is on the page: offered, and not answered by the stale-card
    // notice. The hero and the 网卡 node point at it only then (audit
    // 2026-12-02, RV-QML L-4).
    readonly property bool adapterAttention: chain.adapterChoiceOffered && !chain.staleNoticeShown
    property bool adapterExpanded: false
    readonly property bool adapterPickerShown: chain.adapterAttention || chain.adapterExpanded
    readonly property bool adapterBusy: Runtime.app.validationActive || Runtime.app.captureCommandBusy
        || chain.pathRecoveryState === "RECOVERING" || chain.choosingGame
    readonly property bool adapterWritable: Runtime.app.backendConnected && Runtime.app.captureSettingsSupported
        && Runtime.app.captureSettingsLoaded && !Runtime.app.captureSettingsPending && !chain.adapterBusy
    readonly property bool canRetryCapture: chain.capture.state === "FAILED" && chain.gameRunning
        && chain.npcapReady && chain.profileStatus === "VERIFIED" && !chain.adapterBusy
        && Runtime.app.backendConnected && !Runtime.app.capturing
    readonly property bool silent: Runtime.app.captureMidstreamSuspected || Runtime.app.captureSilent
                                   || Runtime.app.recording.silent
    // Some of the game's connections were already open when the reader started on their
    // card, and they are not read until the player logs in again, even while other
    // connections decode. The Collector's only signal for it is the warning
    // capture.warning.preexisting (audit 2026-12-06, K2-1); a silent capture and a running
    // recovery say it in their own words. It is the page's verdict only once game data has
    // been decoded in this session (App.captureConnectionsUnread): before login nothing can be
    // missed, and the warning is then a line in 后台服务提示 (review RV-QML-2).
    readonly property string unreadConnectionsText:
        String(Theme.live(Runtime.app.captureUnreadConnectionsWarning) || "")
    readonly property bool connectionsUnread: Runtime.app.captureConnectionsUnread === true
        && !chain.recovering && !chain.silent && chain.unreadConnectionsText.length > 0
    readonly property string pathRecoveryState: chain.capture.path_recovery
        ? String(chain.capture.path_recovery.state || "") : ""
    readonly property bool recovering: Runtime.app.recording.recovering
        || (Runtime.app.maintainerToolsVisible && chain.pathRecoveryState === "RECOVERING")
    // New Collectors own automatic retries; absent/unknown summaries keep legacy actions.
    readonly property bool pathActionAvailable: chain.maintainer
        || (chain.pathRecoveryState !== "NONE" && chain.pathRecoveryState !== "RECOVERING")
    // Every IPv4 connection of the game is measured on a card the capture reads, and the capture
    // only missed the start of those connections (MIDSTREAM): no rescan reads a connection that is
    // already open, logging in again does. A card that failed to open does not change that when
    // no connection of the game is on it. 「重新检测网卡」 has nothing to do then, and the hint
    // says to log in again (owner 2026-12-03). Unmeasured counts keep the button.
    readonly property bool reloginOnly: {
        const path = chain.capture.network_path
        return Runtime.app.captureMidstreamSuspected && !!path
            && path.other_interface_connections === 0 && path.unmapped_ipv4_connections === 0
            && typeof path.selected_interface_connections === "number"
            && path.selected_interface_connections > 0
    }
    // A recovery hint cannot override a separate driver/profile/database prerequisite.
    readonly property bool recoveryBlocked: !!chain.capture.path_recovery
        && chain.capture.path_recovery.state === "RECOVERING"
        && !chain.recovering && Runtime.app.recording.blocked

    // -- 总结 ----------------------------------------------------------------
    // The first thing in the chain that stops a record, in the order the
    // chain is walked. Returns [sentence, tone]; tone is "ok", "wait" or "bad".
    function summary() {
        if (!chain.statusKnown)
            return [Runtime.app.backendConnected ? qsTr("正在获取自动记录状态…") : qsTr("正在连接自动记录服务…"), "wait"]
        if (Runtime.app.validationActive && String(Runtime.app.validationStatus.reason || "") === "WAITING_RESTART")
            return [qsTr("验证正在等待所选游戏重启"), "wait"]
        if (chain.choosingGame)
            return [Runtime.app.gameSelection.selectionMessage, "bad"]
        if (!chain.npcapReady)
            return Runtime.app.npcapInstalled
                   ? [qsTr("Npcap 暂时用不了 · 按上方说明处理后点“重新检测”"), "bad"]
                   : [qsTr("Npcap 未安装 · 安装前只能手动记录"), "bad"]
        // A 采证 round holds the capture: nothing below starts until it stops,
        // whether the game runs or not (review K2-4). Only a supported version
        // records again afterwards (review RV4-2).
        if (Runtime.app.validationActive)
            return [chain.profileReady ? qsTr("正在采证 · 停止采证后恢复自动记录")
                                       : qsTr("正在采证 · 停止采证后恢复正常检测"), "wait"]
        // 游戏未运行. The chain is never whole here, but with the installed
        // version known the profile question already has a real answer, so it
        // is given instead of being deferred to the game's launch.
        if (!chain.gameRunning) {
            if (chain.buildUnknown)
                return [qsTr("等待游戏启动 · 启动后会检查能否自动记录"), "wait"]
            if (chain.profileStatus === "")
                return [qsTr("等待游戏启动 · 正在检查已安装的游戏版本"), "wait"]
            if (chain.profileReady)
                return [qsTr("等待游戏启动 · 已支持安装的游戏版本，启动后会自动记录"), "wait"]
            if (chain.calibrationState === "READY")
                return [qsTr("等待游戏启动 · 请先在「本机校准」中核对结果"), "bad"]
            if (chain.calibrationState === "BLOCKED")
                return [qsTr("等待游戏启动 · 校准遇到问题，请查看「本机校准」"), "bad"]
            if (chain.sharedPending)
                return [qsTr("等待游戏启动 · 请查看「共享校准」中的进度"), "bad"]
            if (chain.calibrating)
                return [qsTr("等待游戏启动 · 当前安装的游戏版本需要校准"), "bad"]
            if (chain.regionUnsupported)
                return [qsTr("等待游戏启动 · 已安装游戏所在的区服暂不支持自动记录"), "bad"]
            return [qsTr("等待游戏启动 · 当前安装的游戏版本暂不支持自动记录"), "bad"]
        }
        if (chain.recovering)
            return [Runtime.app.captureHealthText || Runtime.app.recording.message, "wait"]
        // Cleaned as on the card above it: no pointer to this very page, no 「（代码 ERR_…）」
        // (review 2026-12-16).
        if (chain.recoveryBlocked)
            return [chain.copy ? chain.copy.blockedText() : Runtime.app.recording.message, "bad"]
        if (chain.silent)
            return [qsTr("暂时读不到游戏数据 · 请查看上方说明"), "bad"]
        if (chain.calibrating) {
            if (Runtime.app.recording.blocked)
                return [qsTr("暂时不会自动记录 · 见上方说明"), "bad"]
            if (chain.calibrationState === "READY")
                return [qsTr("请在「本机校准」中核对结果"), "bad"]
            if (chain.calibrationState === "BLOCKED")
                return [qsTr("校准遇到问题，请查看「本机校准」"), "bad"]
            // DEGRADED keeps recording, so it calibrates as RUNNING does (audit 2026-12-06, K4-2).
            return [chain.calibrationState === "OBSERVING" && Runtime.app.capturing
                    ? qsTr("正在校准 · 进度见「本机校准」")
                    : qsTr("等待开始校准 · 进度见「本机校准」"), "bad"]
        }
        if (chain.profileStatus === "")
            return [qsTr("正在检查当前游戏版本能否自动记录…"), "wait"]
        if (!chain.profileReady) {
            // The same words as the 协议档案 card below.
            if (chain.regionUnknown && chain.capture.game_build)
                return [qsTr("尚未识别游戏区服 · 暂时不会自动记录"), "bad"]
            if (chain.buildUnknown)
                return [qsTr("尚未识别游戏版本或区服 · 暂时不会自动记录"), "bad"]
            if (chain.regionUnsupported)
                return [qsTr("这个区服暂不支持自动记录"), "bad"]
            if (chain.profileStatus === "UNSUPPORTED_BUILD")
                return [qsTr("当前游戏版本暂不支持自动记录"), "bad"]
            return [qsTr("还没找到适用的游戏版本支持文件，暂时不能自动记录"), "bad"]
        }
        if (chain.adapterStale && chain.pathActionAvailable && !chain.adapterOpenFailed)
            return [qsTr("之前选择的网卡收不到游戏数据 · 请查看下方提示"), "bad"]
        // Every card was tried and none opened: the Collector's sentence asks for
        // a choice below, which is not offered then (audit 2026-12-02, K2-2).
        if (chain.noAdapterOpens)
            return [qsTr("暂时无法读取游戏数据 · Npcap 未能打开任何一张网卡"), "bad"]
        if (chain.errorCode.length > 0) {
            // This build's wording for a code it knows, else the Collector's own
            // sentence, else the generic line; never the raw token.
            const sentence = chain.collectorErrorSentence() || Runtime.fmt.captureErrorLabel(chain.errorCode)
            return [qsTr("暂时无法读取游戏数据 · %1").arg(sentence.replace(/。$/, "")), "bad"]
        }
        // The hero card above already carries the controller's sentence. A
        // blocked controller does not start listening, so it is said before
        // 正在启动监听 (review K2-4).
        if (Runtime.app.recording.blocked)
            return [qsTr("暂时不会自动记录 · 见上方说明"), "bad"]
        if (chain.adapterId.length === 0 || !Runtime.app.capturing)
            return [qsTr("正在启动监听…"), "wait"]
        // Listening, but not on the card the game uses: not ready, not failed.
        if (chain.listeningElsewhere)
            return [qsTr("游戏使用的网卡暂时无法监听，正在监听另一张网卡 · 见上方说明"), "warn"]
        // Listening, but some of the game's connections cannot be read until a new login.
        if (chain.connectionsUnread)
            return [qsTr("部分游戏连接读不到，进出副本可能漏记 · 见上方说明"), "warn"]
        return [qsTr("游戏、驱动、网卡和版本支持均已就绪"), "ok"]
    }
    readonly property var summaryLine: chain.summary()

    // -- 四个节点 ------------------------------------------------------------
    function npcapSub() {
        if (!Runtime.app.npcapInstalled)
            return qsTr("驱动缺失")
        switch (chain.npcapStatus) {
        case "READY": return qsTr("WinPcap 兼容模式")
        case "NOT_WINPCAP_COMPATIBLE": return qsTr("未启用 WinPcap 兼容模式")
        case "NPCAP_ADMIN_ONLY": return qsTr("仅限管理员使用")
        case "LOAD_FAILED": return qsTr("驱动文件无法加载")
        case "": return qsTr("已就绪")
        default: return qsTr("暂时用不了")
        }
    }

    function adapterValue() {
        if (chain.recovering && chain.adapterId.length === 0)
            return qsTr("自动寻找中")
        if (chain.adapterId.length === 0)
            return qsTr("未选择")
        // The card's name is in ListCaptureAdapters only: CaptureStatus carries
        // its id, no description.
        const row = chain.adapterRow
        const name = row && (row.friendly_name || row.description)
        if (name)
            return name
        // The opaque id is a maintainer's detail.
        return chain.maintainer ? chain.adapterId : qsTr("已选择")
    }

    function adapterTone() {
        if (chain.recovering)
            return "off"
        if (chain.adapterStale || chain.silent || chain.adapterChoiceOffered || chain.listeningElsewhere
                || chain.connectionsUnread)
            return "warn"
        // Every card of the plan failed to open.
        if (chain.noAdapterOpens)
            return "bad"
        return chain.adapterId.length > 0 && Runtime.app.capturing ? "ok" : "off"
    }

    function profileValue() {
        if (chain.choosingGame)
            return qsTr("等待选择游戏")
        if (chain.maintainer)
            return chain.profile.profile_id || qsTr("无")
        // Plain words a player can read, never an id.
        if (!chain.gameRunning && chain.buildUnknown)
            return qsTr("待游戏启动")
        if (chain.profileReady)
            return chain.profileOrigin === "LOCAL_CALIBRATION" ? qsTr("本机校准")
                 : chain.profileOrigin === "SHARED_CALIBRATION" ? qsTr("共享校准")
                 : qsTr("版本已支持")
        if (chain.calibrating)
            return chain.calibrationState === "READY" ? qsTr("待核对")
                 : chain.calibrationState === "BLOCKED" ? qsTr("需要处理")
                 // Nothing is observed until the game runs and the capture reads it: the
                 // same split as the summary's 正在校准 / 等待开始校准 (audit 2026-12-06, K2-3).
                 : chain.calibrationState === "OBSERVING" && chain.gameRunning && Runtime.app.capturing
                 ? qsTr("校准中") : qsTr("待校准")
        if (chain.profileStatus === "")
            return qsTr("检查中")
        if (chain.buildUnknown)
            return chain.regionUnknown && chain.capture.game_build
                ? qsTr("未识别区服") : qsTr("未识别版本")
        if (chain.regionUnsupported)
            return qsTr("区服未适配")
        if (chain.profileStatus === "UNSUPPORTED_BUILD")
            return qsTr("版本不支持")
        return qsTr("未匹配")
    }

    function profileSub() {
        if (chain.choosingGame)
            return qsTr("选定游戏后检查对应版本")
        if (chain.maintainer)
            return qsTr("%1 · build %2").arg(Runtime.app.protocolProfileStatus,
                                             chain.profile.game_build || chain.capture.game_build || Runtime.fmt.dash())
        if (!chain.gameRunning && chain.buildUnknown)
            return qsTr("启动游戏后自动检查")
        if (chain.profileReady)
            return chain.gameRunning ? qsTr("与游戏版本匹配") : qsTr("与已安装的游戏版本匹配")
        if (chain.calibrating)
            return chain.gameRunning ? qsTr("进度见下方本机校准") : qsTr("启动游戏后开始校准")
        if (chain.profileStatus === "")
            return qsTr("正在核对")
        if (chain.buildUnknown)
            return chain.regionUnknown && chain.capture.game_build
                ? qsTr("尚未识别游戏区服") : qsTr("尚未识别游戏版本或区服")
        if (chain.regionUnsupported)
            return qsTr("这个区服暂时不会自动记录")
        return chain.gameRunning ? qsTr("当前版本暂时不会自动记录")
                                 : qsTr("已安装版本暂时不会自动记录")
    }

    function profileTone() {
        if (chain.choosingGame)
            return "off"
        if (chain.profileStatus === "" || (!chain.gameRunning && chain.buildUnknown))
            return "off"
        if (chain.profileReady)
            return "ok"
        if (chain.calibrating)
            return chain.calibrationState === "BLOCKED" ? "bad" : "warn"
        return "bad"
    }

    readonly property var nodes: [
        {
            key: "game", label: qsTr("FF14"),
            value: chain.choosingGame && chain.gameCount > 0 ? qsTr("待选择")
                   : chain.gameRunning ? "ffxiv_dx11.exe" : qsTr("未运行"),
            // With the game closed the installed version is what the profile is
            // matched against, and it is the one fact worth the line.
            sub: chain.choosingGame && chain.gameCount > 0 ? qsTr("检测到 %1 个客户端").arg(chain.gameCount)
                 : chain.gameRunning ? qsTr("PID %1").arg(chain.capture.ffxiv_process_id || Runtime.fmt.dash())
                 : chain.buildUnknown ? qsTr("启动游戏后自动检测")
                                      : qsTr("已安装版本 %1").arg(chain.installedVersion),
            tone: chain.gameRunning ? "ok" : "off"
        },
        {
            key: "npcap", label: qsTr("Npcap"),
            value: !chain.statusKnown ? Runtime.fmt.dash()
                   : Runtime.app.npcapInstalled
                   ? ((chain.npcap.version || chain.capture.npcap_version)
                      ? Runtime.fmt.npcapVersionLabel(chain.npcap.version || chain.capture.npcap_version)
                      : qsTr("已安装"))
                   : qsTr("未安装"),
            sub: chain.statusKnown ? chain.npcapSub() : qsTr("尚未读取"),
            tone: !chain.statusKnown ? "off" : chain.npcapReady ? "ok" : "bad"
        },
        {
            key: "adapter", label: qsTr("网卡"),
            value: chain.adapterValue(),
            sub: chain.recovering ? qsTr("自动寻找中")
                 : chain.adapterStale ? qsTr("之前选择的网卡收不到游戏数据")
                 : chain.listeningElsewhere ? qsTr("游戏使用的网卡打不开，正在监听这一张")
                 : chain.noAdapterOpens ? qsTr("所有网卡都没能打开")
                 : chain.adapterAttention ? qsTr("请在下方选择网卡")
                 : chain.connectionsUnread ? qsTr("部分游戏连接读不到")
                 : Runtime.app.captureSettings.adapter_id ? qsTr("已保存网卡偏好")
                 : chain.silent ? ""
                 // The FF14 connection is claimed only for the card the
                 // Collector recommends (audit 2026-12-02, K2-1), and only once a
                 // game connection is measured on it (audit 2026-12-06, K2-2).
                 : chain.adapterRow && chain.adapterRow.recommended === true && chain.gameConnectionOnReadCard
                 ? qsTr("自动选择（有 FF14 连接）") : qsTr("自动选择"),
            tone: chain.adapterTone()
        },
        {
            key: "profile", label: qsTr("版本支持"),
            value: chain.profileValue(),
            sub: chain.profileSub(),
            tone: chain.profileTone()
        }
    ]
}
