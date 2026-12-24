pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// The hero card of 捕获诊断: one sentence on what the capture is doing (a LED,
// a headline, a line under it, the actions for that state), then 链路 - the
// summary line and the four nodes FF14 进程 → Npcap → 适配器 → 协议档案, each
// with a tone-coloured rule on top, a value and a sub line.
// 降级模式 lives here too: with Npcap missing the hero is the explanation, the
// four install steps on the right and 打开 npcap.com / 重新检测.
Card {
    id: hero
    readonly property alias tourHeadline: headline
    readonly property alias tourChain: nodesRow
    objectName: "captureHeroPanel"

    readonly property CaptureChainModel chain: CaptureChainModel { copy: hero.copy }
    readonly property CaptureHeroCopy copy: CaptureHeroCopy { chain: hero.chain }
    readonly property bool localCalibrationRunning: hero.copy.calibration.observingLocally
        && hero.chain.calibrating && !hero.chain.choosingGame
        && !hero.chain.silent && !hero.chain.recovering && !Runtime.app.recording.blocked
    // The page header's badge reads these.
    readonly property string badgeText: hero.copy.badge
    readonly property string badgeTone: hero.copy.tone
    readonly property bool broken: hero.copy.kind === "broken"

    // Optional in IPC v1: an older Collector has no measured network-path facts.
    // Only closed diagnostic tokens are translated here; endpoints and device
    // identities never become player-facing text.
    readonly property var networkPath: hero.chain.capture.network_path
    function networkPathSummary() {
        const path = hero.networkPath
        if (!hero.chain.statusKnown || !path)
            return ""
        const measured = function (query) {
            return query === "OK" || query === "FAILED" || query === "TRUNCATED"
        }
        if (!measured(path.query_ipv4) && !measured(path.query_ipv6))
            return ""

        let description = qsTr("网络路径：暂时无法确认。")
        if (path.query_ipv4 === "OK" && path.query_ipv6 === "OK") {
            switch (path.kind) {
            case "LOOPBACK":
                description = qsTr("网络路径：游戏通过本机回环连接转接。")
                break
            case "LOCAL":
                description = qsTr("网络路径：游戏通过本机转接。")
                break
            case "MULTIPLE_INTERFACES":
                description = qsTr("网络路径：游戏连接经过多个网卡。")
                break
            case "SELECTED_INTERFACE":
                description = qsTr("网络路径：游戏连接在正在读取的网卡上。")
                break
            case "OTHER_INTERFACE":
                description = qsTr("网络路径：游戏连接所在的网卡没有在读取。")
                break
            case "UNMAPPED":
                description = qsTr("网络路径：暂未找到游戏连接所在的网卡。")
                break
            case "IPV6_ONLY":
                description = qsTr("网络路径：仅检测到 IPv6 连接，当前暂不支持读取。")
                break
            case "NO_CONNECTIONS":
                description = qsTr("网络路径：暂未检测到游戏连接。")
                break
            }
        }
        const lines = [description]
        const ipv6OnlyDescription = path.kind === "IPV6_ONLY"
            && path.query_ipv4 === "OK" && path.query_ipv6 === "OK"
        if (path.query_ipv6 === "OK" && typeof path.ipv6_connections === "number"
                && path.ipv6_connections > 0 && path.ipv6_capture_supported === false
                && !ipv6OnlyDescription)
            lines.push(qsTr("检测到的 IPv6 连接暂不支持读取。"))
        if (!hero.chain.recovering && typeof path.capture_open_failures === "number" && path.capture_open_failures > 0)
            lines.push(hero.chain.pathActionAvailable && !hero.chain.reloginOnly
                ? qsTr("部分网络路径未能监听，请重新检测网卡或导出诊断报告。")
                : qsTr("部分网络路径未能监听。"))
        if (path.candidate_limit_reached === true)
            lines.push(qsTr("网卡较多，目前仅监听部分候选路径。"))
        return lines.join("\n")
    }

    horizontalPadding: 20
    verticalPadding: 16
    spacing: 12

    // -- dg-hero: LED + headline + text | install steps | actions ------------
    RowLayout {
        Layout.fillWidth: true
        spacing: 24

        RowLayout {
            Layout.fillWidth: true
            Layout.horizontalStretchFactor: 3
            Layout.alignment: Qt.AlignTop
            spacing: 10

            StatusLed {
                Layout.alignment: Qt.AlignTop
                Layout.topMargin: 6
                tone: hero.copy.tone
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                HeadingLabel {
                    id: headline
                    objectName: "captureHeroHeadline"
                    Layout.fillWidth: true
                    text: Theme.live(hero.copy.headline())
                    font.pixelSize: Theme.eorzea ? 17 : 15
                    wrapMode: Text.WordWrap
                }

                Text {
                    objectName: "captureHeroText"
                    Layout.fillWidth: true
                    visible: text.length > 0
                    // Collector sentences (hint, install hint) are built in C++ or
                    // through Fmt.collectorText: live() re-reads them on a switch.
                    text: Theme.live(hero.copy.text())
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(13)
                    lineHeight: 1.25
                    wrapMode: Text.WordWrap
                }

                Text {
                    objectName: "captureHeroDetail"
                    Layout.fillWidth: true
                    Layout.topMargin: 2
                    visible: text.length > 0
                    text: hero.copy.detail()
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                    font.family: Theme.figureFamily
                    font.weight: Theme.figureWeight(false)
                    font.features: ({ "tnum": 1 })
                    wrapMode: Text.WordWrap
                }

                Text {
                    objectName: "captureNetworkPathSummary"
                    Layout.fillWidth: true
                    Layout.topMargin: 2
                    visible: text.length > 0
                    text: Theme.live(hero.networkPathSummary())
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                    lineHeight: 1.25
                    wrapMode: Text.WordWrap
                }
            }
        }

        // 降级模式: the four install steps, in the design's short sentences.
        ColumnLayout {
            objectName: "captureNpcapPanel"
            visible: hero.broken
            Layout.fillWidth: true
            Layout.horizontalStretchFactor: 2
            Layout.maximumWidth: 380
            Layout.alignment: Qt.AlignTop
            spacing: 4

            Repeater {
                model: [
                    qsTr("从 npcap.com 下载安装包（需要管理员权限）。"),
                    qsTr("勾选 “Install Npcap in WinPcap API-compatible Mode”。"),
                    qsTr("不要勾选 “Restrict … to Administrators only”。"),
                    qsTr("安装完成后点“重新检测”；已登录的话回到标题画面重新登录一次，不用重启游戏。")
                ]

                delegate: RowLayout {
                    id: installStep
                    required property string modelData
                    required property int index

                    Layout.fillWidth: true
                    spacing: 8

                    Text {
                        Layout.alignment: Qt.AlignTop
                        Layout.preferredWidth: 14
                        text: String(installStep.index + 1) + "."
                        textFormat: Text.PlainText
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fs(13)
                        font.family: Theme.figureFamily
                        font.weight: Theme.figureWeight(false)
                        font.features: ({ "tnum": 1 })
                    }

                    Text {
                        Layout.fillWidth: true
                        text: installStep.modelData
                        textFormat: Text.PlainText
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fs(13)
                        lineHeight: 1.25
                        wrapMode: Text.WordWrap
                    }
                }
            }
        }

        GridLayout {
            Layout.alignment: Qt.AlignTop
            columns: hero.chain.canRetryCapture ? 2 : 4
            columnSpacing: 8
            rowSpacing: 8

            AppButton {
                objectName: "openNpcapButton"
                visible: hero.broken
                text: qsTr("打开 npcap.com")
                variant: "primary"
                onClicked: Runtime.app.openNpcapWebsite()
            }

            AppButton {
                objectName: "redetectNpcapButton"
                visible: hero.broken
                text: qsTr("重新检测")
                onClicked: Runtime.app.rescanAdapters()
            }

            AppButton {
                objectName: "retryFailedCaptureButton"
                visible: hero.chain.canRetryCapture
                enabled: Runtime.app.captureRetryEnabled
                text: qsTr("重试采集")
                onClicked: Runtime.app.retryFailedCapture()
            }

            AppButton {
                objectName: "rescanGameButton"
                visible: !hero.broken && !hero.chain.recovering
                variant: "ghost"
                text: qsTr("重新检测游戏")
                onClicked: Runtime.app.rescanGame()
            }

            AppButton {
                objectName: "rescanAdaptersButton"
                // Also when no card opened at all: choosing one cannot help then
                // (audit 2026-12-02, K2-2), a fresh look at the cards can. Not when
                // only logging in again can help (reloginOnly, owner 2026-12-03).
                visible: !hero.broken && !hero.chain.reloginOnly
                         && (hero.chain.pathActionAvailable || hero.chain.noAdapterOpens)
                variant: "ghost"
                text: qsTr("重新检测网卡")
                onClicked: Runtime.app.rescanAdapters()
            }

            AppButton {
                objectName: "resetCaptureAdapterPreferenceButton"
                // 网卡选择 carries its own 「改回自动选择」 while it is on the page; one
                // button for the one action (audit 2026-12-06, K2-4).
                visible: Runtime.app.captureSettingsLoaded && !!Runtime.app.captureSettings.adapter_id
                         && !hero.chain.adapterPickerShown
                enabled: hero.chain.adapterWritable
                variant: "ghost"
                text: qsTranslate("CaptureAdapterPicker", "改回自动选择")
                onClicked: Runtime.app.resetCaptureAdapterPreference()
            }
        }
    }

    // -- dg-chain: the kicker and the summary over a divider ----------------
    Rectangle {
        Layout.fillWidth: true
        Layout.preferredHeight: 1
        color: Theme.border
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 12

        CardKicker {
            Layout.alignment: Qt.AlignTop
            Layout.fillWidth: false
            text: qsTr("连接状态")
        }

        // How far along the chain FF14 进程 → Npcap → 适配器 → 协议档案 is sound:
        // one bar per node, counted from the game until the first one that is not.
        MotionSignalBars {
            objectName: "captureChainSignal"
            Layout.alignment: Qt.AlignVCenter
            Layout.preferredWidth: 18
            Layout.preferredHeight: 14
            bars: hero.chain.nodes.length
            level: {
                const nodes = hero.chain.nodes
                let reached = 0
                while (reached < nodes.length && nodes[reached].tone === "ok")
                    ++reached
                return reached
            }
            color: Theme.toneColor("ok")
            idleColor: Theme.border
            animated: Theme.motion
        }

        Text {
            objectName: "captureChainSummary"
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignVCenter
            text: hero.chain.summaryLine[0]
            textFormat: Text.PlainText
            color: hero.chain.summaryLine[1] === "bad" || hero.chain.summaryLine[1] === "warn"
                   ? Theme.orangeText : Theme.textSecondary
            font.pixelSize: Theme.fs(12)
            wrapMode: Text.WordWrap
        }
    }

    // -- dg-nodes: four equal columns, each under a 2 px rule in its tone -----
    RowLayout {
        id: nodesRow
        Layout.fillWidth: true
        spacing: 16

        Repeater {
            // Four slots that stay: the nodes are a new list on every status read, and a list as
            // the model made the four columns again each time, so a tone never faded (review
            // 2026-12-16). Each slot reads its node.
            model: hero.chain.nodes.length

            delegate: ColumnLayout {
                id: node
                required property int index
                readonly property var modelData: hero.chain.nodes[node.index] || ({})

                objectName: "captureChain_" + modelData.key
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                Layout.alignment: Qt.AlignTop
                spacing: 0

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 2
                    color: Theme.toneColor(node.modelData.tone)
                    Behavior on color { ColorAnimation { duration: Theme.motionControl } }
                }

                RowLayout {
                    Layout.fillWidth: true
                    Layout.topMargin: 10
                    spacing: 8

                    StatusLed {
                        objectName: "captureChainLed_" + node.modelData.key
                        Layout.alignment: Qt.AlignVCenter
                        tone: node.modelData.tone
                        pulsing: node.modelData.key === "profile" && hero.localCalibrationRunning
                                 && tone === "warn"
                    }

                    Text {
                        Layout.fillWidth: true
                        text: node.modelData.label
                        textFormat: Text.PlainText
                        color: Theme.eorzea ? Theme.textSecondary : Theme.textMuted
                        font.pixelSize: Theme.fs(11)
                        elide: Text.ElideRight
                        ElideTip {}
                    }
                }

                Text {
                    objectName: "captureChainValue_" + node.modelData.key
                    Layout.fillWidth: true
                    Layout.topMargin: 6
                    text: node.modelData.value
                    textFormat: Text.PlainText
                    color: node.modelData.tone === "bad" ? Theme.red
                           : node.modelData.tone === "warn" ? Theme.orangeText
                           : node.modelData.tone === "off" ? Theme.textSecondary
                           : Theme.textPrimary
                    font.family: Theme.figureFamily
                    font.pixelSize: Theme.fs(16)
                    font.weight: Theme.figureWeight(true)
                    font.features: ({ "tnum": 1 })
                    elide: Text.ElideRight
                    ElideTip {}
                }

                Text {
                    objectName: "captureChainSub_" + node.modelData.key
                    Layout.fillWidth: true
                    Layout.topMargin: 2
                    text: node.modelData.sub
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                    wrapMode: Text.WordWrap
                }
            }
        }
    }
}
