pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls 6.8
import QtQuick.Layouts
import MentorRecorder 1.0

MotionDialog {
    id: dialog
    objectName: "mentorPoolDialog"
    parent: Overlay.overlay
    modal: true
    focus: true
    padding: 20
    width: Math.min(720, parent ? parent.width - 24 : 720)
    height: Math.min(680, parent ? parent.height - 24 : 680)
    anchors.centerIn: parent
    background: DialogFrame {}
    Overlay.modal: Rectangle { color: Theme.modalScrim(dialog.palette.shadow) }

    readonly property var pool: Runtime.app.mentorPool
    readonly property var snapshot: pool ? pool.snapshot : ({})
    readonly property bool online: snapshot.consent === "enabled"
    readonly property bool asking: snapshot.consent === "ask"
    readonly property bool blocked: snapshot.status === "blocked"
    readonly property bool refreshing: snapshot.status === "refreshing"
    readonly property bool failed: snapshot.status === "failed"
    readonly property bool unavailable: !!pool && pool.unavailable
    readonly property bool canAct: !!pool && !pool.busy && !unavailable
    readonly property var duties: pool ? pool.duties : []
    readonly property bool nativeNames: (region === "CN" && Theme.localeName === "zh_CN")
        || (region === "TC" && Theme.localeName === "zh_TW")
        || (region === "GLOBAL" && Theme.localeName === "en_US")

    // A newly published regional name can supersede a bundled name for the same ID.
    function displayName(row) {
        return nativeNames ? row.name : Theme.dutyLabel(row.content_id, row.name)
    }
    readonly property var matches: {
        const query = search.text.trim().toLowerCase()
        if (!query) return duties
        return duties.filter(row => Theme.nameMatches(
            [row.content_id, row.name, displayName(row)], query))
    }
    readonly property var regions: ["CN", "TC", "GLOBAL"]
    property string region: "CN"

    onAboutToShow: {
        const selected = Runtime.app.recordRegion
        const detected = Runtime.app.captureStatus?.region
        region = regions.includes(selected) ? selected : regions.includes(detected) ? detected : "CN"
        search.clear()
        pool.browse(region)
    }
    onOpened: search.forceActiveFocus(Qt.TabFocusReason)
    onClosed: pool.stopPolling()

    contentItem: ColumnLayout {
        spacing: 12
        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            HeadingLabel {
                Layout.fillWidth: true
                text: qsTr("导随池")
                wrapMode: Text.Wrap
            }
            AppButton {
                objectName: "mentorPoolClose"
                text: qsTr("关闭")
                iconName: "x"
                variant: "ghost"
                onClicked: dialog.close()
            }
        }
        SegmentedControl {
            Layout.fillWidth: true
            compact: true
            options: dialog.regions.map(code => ({
                value: code, label: Theme.live(Runtime.fmt.regionLabel(code)), objectName: "mentorPool" + code
            }))
            currentValue: dialog.region
            onActivated: function(value) {
                if (dialog.region === value) return
                dialog.region = value
                dialog.pool.browse(value)
            }
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            RunSearchField {
                id: search
                objectName: "mentorPoolSearch"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                placeholderText: qsTr("按副本名称或编号搜索")
                Accessible.name: placeholderText
            }
            Text {
                objectName: "mentorPoolCount"
                visible: dialog.duties.length > 0
                textFormat: Text.PlainText
                text: qsTr("%1 / %2 个副本").arg(dialog.matches.length, dialog.duties.length)
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(13)
            }
        }
        Text {
            objectName: "mentorPoolVersion"
            Layout.fillWidth: true
            visible: dialog.duties.length > 0
            text: qsTr("%1 · 游戏版本 %2").arg(dialog.snapshot.source === "cache"
                    ? qsTr("本地缓存") : qsTr("随包数据"), dialog.snapshot.game_version || "")
            textFormat: Text.PlainText
            color: Theme.textSecondary
            font.pixelSize: Theme.fs(12)
            elide: Text.ElideRight
            ElideTip {}
        }
        InsetBox {
            Layout.fillWidth: true
            Layout.fillHeight: true
            ListView {
                id: list
                objectName: "mentorPoolList"
                anchors.fill: parent
                anchors.margins: 6
                clip: true
                model: dialog.matches
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}
                onModelChanged: positionViewAtBeginning()
                delegate: RowLayout {
                    id: dutyRow
                    required property var modelData
                    width: list.width - Theme.scrollGutter
                    height: Math.max(32, implicitHeight + 8)
                    spacing: 12
                    Text {
                        Layout.preferredWidth: 84
                        textFormat: Text.PlainText
                        text: dutyRow.modelData.content_id
                        color: Theme.textSecondary
                        font.family: Theme.figureFamily
                        font.pixelSize: Theme.fs(12)
                        horizontalAlignment: Text.AlignRight
                    }
                    Text {
                        objectName: "mentorPoolDuty"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: dialog.displayName(dutyRow.modelData)
                        textFormat: Text.PlainText
                        color: Theme.textPrimary
                        font.pixelSize: Theme.fs(13)
                        wrapMode: Text.Wrap
                    }
                }
            }
            Text {
                objectName: "mentorPoolEmpty"
                anchors.centerIn: parent
                width: parent.width - 24
                horizontalAlignment: Text.AlignHCenter
                visible: !list.count
                textFormat: Text.PlainText
                text: dialog.duties.length ? qsTr("没有匹配的副本")
                    : dialog.pool && dialog.pool.busy ? qsTr("正在读取导随池…") : qsTr("暂无导随池数据")
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(13)
                wrapMode: Text.Wrap
            }
        }
        Text {
            objectName: "mentorPoolStatus"
            Layout.fillWidth: true
            visible: text.length > 0
            textFormat: Text.PlainText
            text: dialog.unavailable ? qsTr("无法确认导随池状态，请重新读取。")
                : dialog.blocked ? qsTr("当前环境已禁止导随池联网。")
                : dialog.refreshing ? qsTr("正在检查导随池更新…")
                : dialog.failed ? (dialog.duties.length ? qsTr("刷新失败，继续显示上次可用的名单。") : qsTr("刷新失败，请稍后重试。"))
                : dialog.online ? (dialog.snapshot.status === "ready" ? qsTr("已检查更新。") : "")
                : dialog.asking ? qsTr("允许联网更新导随池吗？开启后会从 GitHub 或 GitCode 的公共数据仓库自动获取各区服名单，不上传游戏版本或记录。")
                : dialog.snapshot.consent === "disabled" ? qsTr("仅离线查看。开启后会从 GitHub 或 GitCode 自动获取各区服名单。") : ""
            color: dialog.unavailable || dialog.failed ? Theme.orangeText : Theme.textSecondary
            font.pixelSize: Theme.fs(13)
            wrapMode: Text.Wrap
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            visible: !!dialog.snapshot.consent || dialog.unavailable
            AppButton {
                objectName: "mentorPoolDisable"
                visible: !dialog.unavailable && (dialog.online || dialog.asking)
                text: dialog.online ? qsTr("关闭联网更新") : qsTr("仅离线查看")
                enabled: dialog.canAct
                onClicked: dialog.pool.setOnline(false)
            }
            Item { Layout.fillWidth: true }
            AppButton {
                objectName: "mentorPoolRetry"
                visible: dialog.unavailable
                text: qsTr("重新读取")
                onClicked: dialog.pool.browse(dialog.region)
            }
            AppButton {
                objectName: "mentorPoolEnable"
                visible: !dialog.unavailable && !dialog.blocked && !dialog.online
                variant: "primary"
                text: qsTr("允许联网更新")
                enabled: dialog.canAct
                onClicked: dialog.pool.setOnline(true)
            }
            AppButton {
                objectName: "mentorPoolRefresh"
                visible: !dialog.unavailable && dialog.online && !dialog.blocked
                text: qsTr("刷新")
                iconName: "refresh-cw"
                iconSpinning: dialog.refreshing
                enabled: dialog.canAct && !dialog.refreshing
                onClicked: dialog.pool.refresh()
            }
        }
    }
}
