pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls 6.8
import QtQuick.Layouts
import MentorRecorder 1.0

// Network preferences stay accessible below the hero. Notices follow the capture state.
//   adapterPreferenceStaleNotice  the remembered card lost the game's traffic
//   captureAdapterPicker ........ 网卡选择: the Collector could not pick the card,
//                                 or listens on another one (CaptureAdapterPicker)
//   captureReadinessNotice ...... maintainer only: 自动跟随 is off
//   calibrationCard ............ 本机校准 beside 共享校准 while calibration is not IDLE
//   protocolProfileCard ........ 协议档案: calibrated profile, sharing, mismatch
// A capture that decodes nothing is said by the hero card itself.
ColumnLayout {
    id: notices

    signal openCalibrationRequested()
    signal openRegionSettingsRequested()
    /// 版本支持 › 采证步骤, offered when the region itself is not supported.
    signal evidenceGuideRequested()

    // The hero card is saying the calibration sentence, so the row need not.
    property bool heroSpeaksCalibration: false
    // Which of this card's buttons started the calibration request under way
    // ("share", "restore" or "recalibrate"), so only that one shows it is busy:
    // the controllers are busy for requests started elsewhere too.
    property string sentBy: ""
    Connections {
        target: Runtime.app.calibration
        function onChanged() { notices.clearSentBy() }
    }
    Connections {
        target: notices.sharedCalibration
        function onChanged() { notices.clearSentBy() }
    }
    function clearSentBy() {
        const calibrationBusy = !!Runtime.app.calibration && Runtime.app.calibration.busy
        const sharedBusy = !!notices.sharedCalibration && notices.sharedCalibration.busy
        if (notices.sentBy === "share" ? !sharedBusy : !calibrationBusy)
            notices.sentBy = ""
    }
    // The chain's verdicts (CaptureChainModel), for 网卡选择.
    property var chain: null

    readonly property var capture: Runtime.app.captureStatus
    readonly property var profile: Runtime.app.protocolProfile
    readonly property string profileStatus: String(notices.capture.profile_status || "")
    readonly property string profileOrigin: String(notices.capture.profile_origin || "")

    // 校准暂停时仍需保留已损坏的共享状态的本地恢复入口。
    readonly property var sharedCalibration: Runtime.app.calibration ? Runtime.app.calibration.shared : null
    readonly property bool calibrationCardVisible: !!Runtime.app.calibration
        && (Runtime.app.calibration.state !== "IDLE" || calibration.recoveryOnly)
    readonly property Item calibrationLocalColumn: notices.calibrationCardVisible && calibration.width >= 640
        ? calibration.localPanelColumn : null
    readonly property Item calibrationSideColumn: notices.calibrationLocalColumn
        ? calibration.sidePanelColumn : null
    // 校准卡片可见时由其提供「分享给其他玩家」（或「这份校准好用，告诉其他玩家」，见 shareKind），
    // 协议档案卡片让位，避免同屏出现两个相同按钮；校准卡片消失后，分享入口由协议档案卡片承担。
    readonly property bool offersShare: !!notices.sharedCalibration && notices.sharedCalibration.canShare
                                        && !notices.calibrationCardVisible
    readonly property bool calibratedProfile: notices.profileStatus === "VERIFIED"
        && (notices.profileOrigin === "LOCAL_CALIBRATION" || notices.profileOrigin === "SHARED_CALIBRATION")
    // The Collector knows the installed version with the game closed, so the
    // build is no longer unknown then; the version is still only 已安装 - the
    // launcher may patch over it before the next login.
    readonly property bool buildUnknown: !notices.capture.game_build || !notices.capture.region
                                         || notices.capture.region === "UNKNOWN"
    // The region has no support at all: nothing here will calibrate by itself, and the
    // only thing the player can do about it is in 新区服采证.
    readonly property bool regionUnsupported: Runtime.app.regionUnsupported === true
                                              && notices.profileStatus === "UNSUPPORTED_BUILD"
                                              && !notices.buildUnknown
    readonly property bool offersRegionSetting: Runtime.app.ffxivRunning
        && (!notices.capture.region || notices.capture.region === "UNKNOWN")
        && notices.capture.install_path_readable !== false
        && !Runtime.app.gameSelection.selectionRequired
    // An unidentified executable leaves the path and manual selection to decide the region.
    // Older Collectors may also report a path/executable disagreement.
    readonly property var regionMismatchRef: {
        const status = Runtime.app.collectorStatus
        const refs = status.warning_refs || []
        const lines = status.warnings || []
        for (let index = 0; index < refs.length; ++index) {
            const key = refs[index] ? refs[index].key : ""
            if (key === "capture.game.region_override_mismatch"
                    || key === "capture.game.region_path_executable_mismatch")
                return { key: key, text: Runtime.fmt.collectorText(refs[index], String(lines[index] || "")) }
        }
        return null
    }
    readonly property string regionMismatchText: notices.regionMismatchRef ? notices.regionMismatchRef.text : ""
    // A manual choice cannot resolve a path/executable disagreement reported by an older Collector.
    readonly property bool regionPathMismatch: !!notices.regionMismatchRef
        && notices.regionMismatchRef.key === "capture.game.region_path_executable_mismatch"
    // 本机校准出来的档案生效后，校准卡片连同「清空校准进度」「导入校准码」一起消失，
    // 玩家再无入口可用。「重新校准」只在这种情况下出现：别人分享的校准由「不用共享的，
    // 我自己校准」停用，随包档案不是本机的猜测，没有档案时也无从停用。
    readonly property bool offersRecalibrate: notices.profileStatus === "VERIFIED"
                                              && notices.profileOrigin === "LOCAL_CALIBRATION"
    // 「重新校准」的退路：上次停用的那份本机校准还在磁盘上。采集服务只在没有本机档案
    // 生效时报 true，因此这两个按钮天然互斥，这里再显式排除一次。
    readonly property bool offersRestore: !!Runtime.app.calibration && Runtime.app.calibration.retiredLocalProfileAvailable
                                          && !notices.offersRecalibrate
    // 恢复时采集服务用同一个拒绝码回答两种情况：真没换回来，或者文件已经放回、只是这一版
    // 另有排在它前面的档案在用。回答之后状态会重读：退路还在，说明没有放回，按错误显示；
    // 退路没了，说明文件已经放回，这句话是说明，不是错误（审查 CS8-D1）。
    readonly property string restoreAnswer: Runtime.app.calibration ? Runtime.app.calibration.restoreAnswer : ""
    readonly property bool restoreNoticeVisible: notices.restoreAnswer.length > 0 && !notices.offersRestore
    readonly property string calibrationError: !Runtime.app.calibration ? ""
        : Runtime.app.calibration.error.length > 0 ? Runtime.app.calibration.error
        : notices.offersRestore ? notices.restoreAnswer : ""
    // 停用档案会把正在进行的记录按停止捕获收尾，等于让玩家白打这一把。
    readonly property bool runInFlight: Runtime.app.currentRunState === "MENTOR_MATCHED"
                                        || Runtime.app.currentRunState === "ENTERED_DUTY"
    // 对话框可能在排队时打开、副本恰在此时开始：确认按钮随之停用，对话框也关掉（审查 K2-2）。
    onRunInFlightChanged: {
        if (notices.runInFlight) {
            recalibrateDialog.close()
            restoreDialog.close()
        }
    }
    // A known, non-verified profile while the game runs is the reason nothing is
    // recorded. While calibration runs its own card explains that instead, and
    // with the game closed the hero already says it once - a second card there
    // would only nag about something the player cannot act on yet.
    readonly property bool profileProblem: Runtime.app.ffxivRunning && notices.profileStatus.length > 0
                                           && notices.profileStatus !== "VERIFIED"
                                           && !notices.calibrationCardVisible
    // 停用本机校准之后校准卡片会重新出现，于是 profileProblem 为假；若不把退路算进来，
    // 协议档案卡就会整张隐藏，「恢复上一份本机校准」也随之不可达——正是本功能要堵的洞。
    readonly property bool profileCardVisible: notices.offersShare || notices.calibratedProfile
                                               || notices.profileProblem || notices.offersRestore
                                               || notices.restoreNoticeVisible || notices.offersRegionSetting

    /// The remembered adapter the Collector now reports as carrying no game
    /// traffic, and the one it recommends instead. The notice appears only when
    /// both are known.
    readonly property var staleAdapter: notices.findAdapter("preference_stale")
    readonly property var recommendedAdapter: notices.findAdapter("recommended")
    // When the stale-card notice and 网卡选择 show is the chain's call
    // (staleNoticeShown, adapterPickerShown), which the hero reads too.
    readonly property bool staleVisible: !!notices.chain && notices.chain.staleNoticeShown
                                         && !!notices.staleAdapter && !!notices.recommendedAdapter
    readonly property bool adapterPickerVisible: !!notices.chain && notices.chain.adapterPickerShown

    readonly property bool followOn: !Runtime.app.captureSettingsLoaded || !!Runtime.app.captureSettings.follow_game
    readonly property bool readinessVisible: Runtime.app.maintainerToolsVisible && !Runtime.app.capturing

    visible: !!notices.chain || notices.calibrationCardVisible || notices.profileCardVisible
             || notices.staleVisible || notices.adapterPickerVisible || notices.readinessVisible
    spacing: 12

    function findAdapter(flag) {
        for (let index = 0; index < Runtime.app.captureAdapters.length; ++index) {
            if (Runtime.app.captureAdapters[index][flag])
                return Runtime.app.captureAdapters[index]
        }
        return null
    }

    /// Keep device identifiers out of player-facing notices.
    function adapterName(row) {
        if (!row)
            return Runtime.fmt.dash()
        return picker.adapterName(row)
    }

    // Players never read a profile id or a status token here
    // (SharedCalibrationCardTests.verifyPlayerCopy).
    function profileHeadline() {
        const status = notices.profileStatus
        if (Runtime.app.maintainerToolsVisible && status === "VERIFIED")
            return qsTr("已就绪：%1").arg(notices.profile.profile_id || qsTr("已验证档案"))
        if (notices.profileOrigin === "LOCAL_CALIBRATION" && status === "VERIFIED")
            return qsTr("正在使用这台电脑完成的校准")
        if (notices.profileOrigin === "SHARED_CALIBRATION" && status === "VERIFIED")
            return qsTr("正在使用其他玩家分享的校准")
        if (status === "VERIFIED")
            return Runtime.app.ffxivRunning ? qsTr("已支持当前游戏版本")
                                    : qsTr("已支持安装在这台电脑上的游戏版本")
        if (notices.offersRegionSetting)
            return qsTr("尚未识别游戏区服")
        if (notices.buildUnknown)
            return qsTr("尚未识别游戏版本或区服")
        if (notices.regionUnsupported)
            return Runtime.app.ffxivRunning ? qsTr("这个区服暂不支持自动记录")
                                    : qsTr("已安装游戏所在的区服暂不支持自动记录")
        if (status === "UNSUPPORTED_BUILD")
            return Runtime.app.ffxivRunning ? qsTr("当前游戏版本暂不支持自动记录")
                                    : qsTr("已安装的游戏版本暂不支持自动记录")
        return qsTr("还没找到适用的游戏版本支持文件")
    }

    function profileExplanation() {
        // 本机校准生成的档案与随包档案同等对待，但须向用户说明其来源。
        if (notices.profileOrigin === "LOCAL_CALIBRATION" && notices.profileStatus === "VERIFIED")
            return qsTr("本机校准与当前游戏版本匹配。自动记录状态见上方。"
                        + "如果没有自动识别到通关，请在离开副本后打开记录补上结果。")
        if (notices.profileOrigin === "SHARED_CALIBRATION" && notices.profileStatus === "VERIFIED")
            return qsTr("其他玩家分享的校准已通过检查，适用于当前游戏版本。自动记录状态见上方。")
        if (notices.profileStatus === "VERIFIED")
            return qsTr("能自动记录指导者任务的匹配、进入和离开；副本内收到通关结算时自动记为通关。"
                        + "没有收到结算就离开副本时，记录会标为“待复核”，在记录里用“手动修正”填上结果。")
        if (notices.offersRegionSetting)
            return notices.regionMismatchText.length > 0 ? notices.regionMismatchText
                 : qsTr("无法从安装路径判断区服。请在「设置 → 通用」中选择实际使用的国服、繁中服或国际服，保存后会重新检查。")
        // message_ref renders the Collector's sentence in the interface language.
        const detail = notices.profile.message
            ? " " + Runtime.fmt.collectorText(notices.profile.message_ref, notices.profile.message) : ""
        const stale = Runtime.app.protocolProfileStale ? qsTr("（以下是上次检查的结果）") : ""
        if (notices.buildUnknown)
            return qsTr("还没确认当前游戏版本能否自动记录，请先手动记录。") + stale + detail
        // The Collector's own sentence says the same; it is not repeated after this one.
        if (notices.regionUnsupported)
            return qsTr("这个区服还没有适配，暂时不能自动记录，请先手动记录。校准不会自动开始；"
                        + "愿意帮忙适配的话，可以按「采证步骤」采集线索。") + stale
        return qsTr("暂时不能自动记录，请先手动记录。") + stale + detail
    }

    // $defs/CaptureAdapter.preference_stale - the 加速器 / VPN case. The button
    // writes the recommended card into CaptureSettings.adapter_id, which is what
    // the automatic capture reads.
    Card {
        objectName: "adapterPreferenceStaleNotice"
        Layout.fillWidth: true
        visible: notices.staleVisible
        horizontalPadding: 20
        verticalPadding: 14
        borderColor: Theme.orange

        RowLayout {
            Layout.fillWidth: true
            spacing: 16

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4

                Text {
                    objectName: "adapterPreferenceStaleTitle"
                    Layout.fillWidth: true
                    text: qsTr("记住的网卡上已经没有游戏流量了")
                    color: Theme.orangeText
                    font.pixelSize: Theme.fs(15)
                    font.bold: true
                    wrapMode: Text.WordWrap
                }

                Text {
                    Layout.fillWidth: true
                    text: qsTr("「%1」上收不到游戏数据（常见于开着加速器或 VPN），当前游戏使用的是「%2」。")
                          .arg(notices.adapterName(notices.staleAdapter),
                               notices.adapterName(notices.recommendedAdapter))
                    textFormat: Text.PlainText
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fs(12)
                    wrapMode: Text.WordWrap
                }

                Text {
                    Layout.fillWidth: true
                    visible: !Runtime.app.captureSettingsSupported
                    text: qsTr("当前后台服务版本无法保存网卡选择，请更新软件后重试。")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(11)
                    wrapMode: Text.WordWrap
                }
            }

            AppButton {
                objectName: "useRecommendedAdapterButton"
                text: qsTr("使用推荐网卡")
                variant: "primary"
                enabled: !!notices.chain && notices.chain.adapterWritable
                onClicked: {
                    const recommended = notices.recommendedAdapter
                    if (!recommended)
                        return
                    picker.choose(recommended.adapter_id)
                }
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        visible: !!notices.chain && !notices.chain.adapterAttention
        spacing: 10

        Text {
            objectName: "adapterPreferenceSummary"
            Layout.fillWidth: true
            text: {
                if (!notices.chain || !Runtime.app.captureSettingsLoaded)
                    return qsTr("网卡选择")
                const id = Runtime.app.captureSettings.adapter_id
                const saved = id ? notices.chain.adapterById(id) : null
                const preference = id ? (saved ? picker.adapterName(saved) : qsTr("已选网卡不可用"))
                                      : qsTr("自动选择")
                return qsTr("当前网卡：%1　偏好：%2").arg(notices.chain.adapterValue(), preference)
            }
            textFormat: Text.PlainText
            font.pixelSize: Theme.fs(12)
            color: Theme.textSecondary
            wrapMode: Text.Wrap
        }

        AppButton {
            objectName: "toggleAdapterPickerButton"
            compact: true
            text: notices.chain && notices.chain.adapterExpanded ? qsTr("收起网卡列表") : qsTr("选择网卡")
            onClicked: {
                notices.chain.adapterExpanded = !notices.chain.adapterExpanded
                if (notices.chain.adapterExpanded)
                    Runtime.app.refreshStatus()
            }
        }
    }

    CaptureAdapterPicker {
        id: picker
        Layout.fillWidth: true
        visible: notices.adapterPickerVisible
        adapterOpenFailed: !!notices.chain && notices.chain.adapterOpenFailed
        chain: notices.chain
    }

    // Nothing has to be done before login while follow-the-game is on. The Oodle
    // stream can only be decoded from the start of a connection, so only the
    // "off" case is a warning.
    Card {
        objectName: "captureReadinessNotice"
        Layout.fillWidth: true
        visible: notices.readinessVisible
        horizontalPadding: 20
        verticalPadding: 10
        borderColor: notices.followOn ? Theme.border : Theme.orange

        RowLayout {
            Layout.fillWidth: true
            spacing: 12

            Text {
                objectName: "captureReadinessText"
                Layout.fillWidth: true
                text: notices.followOn
                      ? qsTr("游戏启动后会自动开始监听，登录前不需要任何操作；只要本软件先于游戏运行即可。")
                      : qsTr("自动跟随已关闭：必须在登录游戏之前手动开始捕获，否则本次登录不会有任何记录。")
                textFormat: Text.PlainText
                color: notices.followOn ? Theme.textSecondary : Theme.orangeText
                font.pixelSize: Theme.fs(12)
                font.bold: !notices.followOn
                wrapMode: Text.WordWrap
            }

            AppButton {
                objectName: "enableFollowGameButton"
                visible: !notices.followOn
                compact: true
                variant: "primary"
                text: qsTr("开启自动跟随")
                enabled: Runtime.app.captureSettingsSupported && Runtime.app.captureSettingsLoaded
                onClicked: Runtime.app.updateCaptureSetting("follow_game", true)
            }
        }
    }

    // 对玩家可见，不置于维护者工具之后：游戏更新后此行即为全部说明。
    // The headline of the state is the hero card's; the row keeps the progress.
    CalibrationCard {
        id: calibration
        Layout.fillWidth: true
        visible: notices.calibrationCardVisible
        headlineInHero: notices.heroSpeaksCalibration
        onConfirmRequested: notices.openCalibrationRequested()
    }

    // 协议档案: one line - the kicker, the sentence with its explanation under
    // it, the buttons on the right.
    Card {
        objectName: "protocolProfileCard"
        Layout.fillWidth: true
        visible: notices.profileCardVisible
        horizontalPadding: 20
        verticalPadding: 14
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            spacing: 16

            CardKicker {
                Layout.alignment: Qt.AlignTop
                Layout.topMargin: 2
                Layout.fillWidth: false
                text: qsTr("版本支持")
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                Text {
                    objectName: "protocolProfileHeadline"
                    Layout.fillWidth: true
                    text: notices.profileHeadline()
                    textFormat: Text.PlainText
                    color: notices.profileStatus === "VERIFIED" ? Theme.green : Theme.orangeText
                    font.pixelSize: Theme.fs(13)
                    font.bold: true
                    wrapMode: Text.WordWrap
                }

                Text {
                    objectName: "protocolProfileExplanation"
                    Layout.fillWidth: true
                    text: Theme.live(notices.profileExplanation())
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                    wrapMode: Text.WordWrap
                }

                // 共享校准：文案与动作均来自 App.calibration.shared，与校准卡片上的按钮
                // 同一路径；本进程不联网。
                Text {
                    objectName: "protocolShareHint"
                    Layout.fillWidth: true
                    visible: notices.offersShare
                    text: notices.sharedCalibration ? notices.sharedCalibration.shareHintText : ""
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                    wrapMode: Text.WordWrap
                }

                Text {
                    objectName: "protocolRecalibrateHint"
                    Layout.fillWidth: true
                    visible: notices.runInFlight && (notices.offersRecalibrate || notices.offersRestore)
                    text: qsTr("副本进行中，结束后再试")
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                    wrapMode: Text.WordWrap
                }

                // 采集服务拒绝时，它给的句子本身就是写给玩家看的，原样显示。
                // 校准卡片此时可能并不在场，这一行是唯一能说明原因的地方。
                Text {
                    objectName: "protocolCalibrationError"
                    Layout.fillWidth: true
                    visible: (notices.offersRecalibrate || notices.offersRestore)
                             && notices.calibrationError.length > 0
                    text: notices.calibrationError
                    textFormat: Text.PlainText
                    color: Theme.orangeText
                    font.pixelSize: Theme.fs(12)
                    wrapMode: Text.WordWrap
                }

                // 上一份本机校准已经放回，但仍在用排在它前面的档案：采集服务的原话，按说明显示。
                // 退路此时已经消失，所以不跟按钮绑在一起。
                Text {
                    objectName: "protocolCalibrationNotice"
                    Layout.fillWidth: true
                    visible: notices.restoreNoticeVisible
                    text: notices.restoreAnswer
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                    wrapMode: Text.WordWrap
                }
            }

            // 本机校准的档案认错了报文时，「重新校准」是唯一的退路：停用它，软件回到观察状态，
            // 之后可以重新校准，也可以导入其他玩家的校准码。停用之后，同一处改为提供反向的退路：
            // 把上次停用的那一份换回来。
            RowLayout {
                Layout.alignment: Qt.AlignTop
                spacing: 8

                AppButton {
                    objectName: "openRegionSettingsButton"
                    visible: notices.offersRegionSetting && !notices.regionPathMismatch
                    text: qsTr("设置区服")
                    onClicked: notices.openRegionSettingsRequested()
                }

                AppButton {
                    objectName: "protocolEvidenceButton"
                    visible: notices.regionUnsupported
                    text: qsTr("采证步骤")
                    onClicked: notices.evidenceGuideRequested()
                }

                AppButton {
                    objectName: "protocolShareButton"
                    visible: notices.offersShare
                    variant: "primary"
                    text: notices.sharedCalibration ? notices.sharedCalibration.shareButtonText : ""
                    busy: notices.sentBy === "share" && !!notices.sharedCalibration && notices.sharedCalibration.busy
                    enabled: !!notices.sharedCalibration && !notices.sharedCalibration.busy
                    onClicked: {
                        notices.sentBy = "share"
                        notices.sharedCalibration.share()
                        notices.clearSentBy()
                    }
                }

                AppButton {
                    objectName: "protocolRestoreButton"
                    visible: notices.offersRestore
                    text: qsTr("恢复上一份本机校准")
                    // The confirmation closes at once; the request it sent shows here.
                    busy: notices.sentBy === "restore" && !!Runtime.app.calibration && Runtime.app.calibration.busy
                    enabled: !notices.runInFlight
                             && (!Runtime.app.calibration || !Runtime.app.calibration.busy)
                    onClicked: restoreDialog.open()
                }

                AppButton {
                    objectName: "protocolRecalibrateButton"
                    visible: notices.offersRecalibrate
                    text: qsTr("重新校准")
                    busy: notices.sentBy === "recalibrate" && !!Runtime.app.calibration && Runtime.app.calibration.busy
                    enabled: !notices.runInFlight
                             && (!Runtime.app.calibration || !Runtime.app.calibration.busy)
                    onClicked: recalibrateDialog.open()
                }
            }
        }
    }

    // 停用一份还在记录的档案，先把代价说清楚再问一次。
    QtObject {
        readonly property Dialog recalibrationPrompt: MotionDialog {
            id: recalibrateDialog
            objectName: "protocolRecalibrateDialog"
            parent: Overlay.overlay
            anchors.centerIn: parent
            modal: true
            Overlay.modal: Rectangle { color: Theme.modalScrim(recalibrateDialog.palette.shadow) }
            width: 460
            padding: 20
            closePolicy: Popup.CloseOnEscape

            background: DialogFrame {}

            contentItem: ColumnLayout {
                spacing: 12

                HeadingLabel {
                    Layout.fillWidth: true
                    text: qsTr("重新校准这一版游戏？")
                    font.pixelSize: Theme.dialogTitleSize(20)
                }

                Text {
                    Layout.fillWidth: true
                    text: qsTr("将停止使用当前的本机校准，并重新开始校准。旧校准会保留，之后可以恢复。"
                               + "重新校准完成前暂时不能自动记录；也可以导入校准码，通过检查后使用。"
                               + "已保存的记录不受影响。")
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
                        onClicked: recalibrateDialog.close()
                    }

                    AppButton {
                        objectName: "protocolRecalibrateConfirm"
                        variant: "primary"
                        text: qsTr("停用并重新校准")
                        enabled: !notices.runInFlight && !!Runtime.app.calibration && !Runtime.app.calibration.busy
                        onClicked: {
                            notices.sentBy = "recalibrate"
                            Runtime.app.calibration.recalibrate()
                            notices.clearSentBy()
                            recalibrateDialog.close()
                        }
                    }
                }
            }
        }
    }

    // 换回上次停用的那一份，同样先说清楚会发生什么。
    QtObject {
        readonly property Dialog restorePrompt: MotionDialog {
            id: restoreDialog
            objectName: "protocolRestoreDialog"
            parent: Overlay.overlay
            anchors.centerIn: parent
            modal: true
            Overlay.modal: Rectangle { color: Theme.modalScrim(restoreDialog.palette.shadow) }
            width: 460
            padding: 20
            closePolicy: Popup.CloseOnEscape

            background: DialogFrame {}

            contentItem: ColumnLayout {
                spacing: 12

                HeadingLabel {
                    Layout.fillWidth: true
                    text: qsTr("恢复上一份本机校准？")
                    wrapMode: Text.Wrap
                    font.pixelSize: Theme.dialogTitleSize(20)
                }

                // 两种结果都要说到：放回的那份可能立刻用上，也可能因为现在用的档案比它优先而
                // 留作备用（审查 CS8-D1）。
                Text {
                    Layout.fillWidth: true
                    text: qsTr("将恢复你上次停用的本机校准。如果可以使用，软件会用它替换当前的校准来记录。"
                               + "如果当前使用的校准优先级更高（例如软件自带的版本），则继续使用当前校准，"
                               + "恢复的这份留作备用。已保存的记录不受影响。")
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
                        onClicked: restoreDialog.close()
                    }

                    AppButton {
                        objectName: "protocolRestoreConfirm"
                        variant: "primary"
                        text: qsTr("恢复")
                        enabled: !notices.runInFlight && !!Runtime.app.calibration && !Runtime.app.calibration.busy
                        onClicked: {
                            notices.sentBy = "restore"
                            Runtime.app.calibration.restoreLocalProfile()
                            notices.clearSentBy()
                            restoreDialog.close()
                        }
                    }
                }
            }
        }
    }
}
