pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0

MotionDialog {
    id: pane
    objectName: "dutyCommunityReviewDialog"
    required property var store

    property string filter: "community"
    /// Entries whose review run succeeded before the shared library shows it, by id: the status the
    /// workflow set and the revision it set it on. The library is read from GitHub's CDN and a
    /// mirror, which can serve the old snapshot for minutes; meanwhile the entry is listed under its
    /// new status (owner, 2026-12-06: 核验成功后没有从未核验里删去).
    property var settled: ({})
    function statusOf(entry) {
        const done = entry ? settled[entry.id] : null
        return done && entry.revision <= done.revision ? done.status : entry ? entry.status : ""
    }
    function settledOnly(entry) {
        return !!entry && statusOf(entry) !== entry.status
    }
    readonly property var rows: store.publicRows.map(row => row.content).filter(entry => statusOf(entry) === filter)
    /// The entry the maintainer picked, by id. The list is built anew whenever the library is read
    /// and when a run settles, and a list view then goes back to its first row: an index would send
    /// the next 改为已核验 for another entry (review 2026-12-14, #37). None picked yet: the first
    /// row. The picked entry gone from the list (its run moved it to the other status): none.
    property string pickedId: ""
    readonly property var current: pickedId.length === 0 ? rows[0] || null
        : rows.find(entry => entry.id === pickedId) || null
    /// Picks the entry at `index` of the list, as a click or ↑ ↓ does.
    function pick(index) {
        const entry = rows[index]
        if (!entry)
            return
        pickedId = entry.id
        entries.currentIndex = index
        entries.positionViewAtIndex(index, ListView.Contain)
    }
    function pickNext(step) {
        const at = current ? rows.findIndex(entry => entry.id === current.id) : -1
        pick(Math.max(0, Math.min(rows.length - 1, at + step)))
    }
    // Rows built anew send the list view back to its first row, and the keyboard and Space with
    // it: once it has, they go back to the picked entry, or to no row when it left the list.
    function followPick() {
        entries.currentIndex = current ? rows.findIndex(entry => entry.id === current.id) : -1
    }
    onRowsChanged: Qt.callLater(pane.followPick)
    property bool configured: false
    property bool busy: false
    property string reviewOutcome: ""
    property var submission: null
    property double runId: 0
    property int pollsRemaining: 0
    property bool refreshAfterSuccess: false
    /// Library refreshes left while waiting for a finished run's change to appear: one each 15 s,
    /// 6 minutes in all, past the CDN's cache time.
    property int publicationChecks: 0
    readonly property bool awaitingPublication: reviewOutcome === "review_waiting_publication"
        || reviewOutcome === "review_publication_slow"
    readonly property bool awaitingRun: reviewOutcome === "review_queued" || reviewOutcome === "review_pending"
        || reviewOutcome === "review_unavailable" || reviewOutcome === "review_poll_paused"
    readonly property bool trackingPaused: reviewOutcome === "review_unavailable" || reviewOutcome === "review_poll_paused"

    readonly property bool currentAwaitingPublication: awaitingPublication
        && !!current && current.id === submission?.id

    title: qsTr("核验管理")
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape
    width: Math.min(920, store.width - 36)
    height: Math.min(640, store.height - 36)
    padding: 20
    header: null
    background: DialogFrame {}
    onOpened: {
        filter = "community"
        pickedId = ""
        entries.currentIndex = 0
        entries.forceActiveFocus(Qt.PopupFocusReason)
        store.call("review_info", {}, reply => {
            // A busy Collector (ERR_DB_BUSY) answered nothing about the token: keep what is known.
            if (!reply.busy) configured = reply.status === "review_ready"
        })
    }

    function refreshLibrary() {
        if (store.online && !store.refreshing) {
            refreshAfterSuccess = false
            store.loadPublic(configured ? "review_refresh" : "refresh")
        }
    }

    // An entry listed under the status a finished run gave it, before the library shows that, is not
    // sent again: the snapshot still holds its old status and revision, so the target would be the
    // opposite of the button and the workflow would refuse the revision (audit 2026-12-06, R2b-3).
    // It can be changed once the library shows the run's result.
    function submit() {
        if (!current || !configured || !store.online || busy || awaitingRun || currentAwaitingPublication
                || settledOnly(current))
            return
        const target = current.status === "community" ? "verified" : "community"
        submission = { id: current.id, revision: current.revision, target_status: target }
        runId = 0
        pollsRemaining = 0
        busy = true
        reviewOutcome = "review_submitting"
        store.call("review_dispatch", submission, reply => {
            busy = false
            // ERR_DB_BUSY: refused before anything reached GitHub, so it can simply be sent again.
            reviewOutcome = reply.busy ? "review_not_sent"
                : reply.status === "transport_error" ? "review_unconfirmed"
                : reply.status === "review_unavailable" ? "temporarily_unavailable" : reply.status
            if (reviewOutcome === "review_queued") {
                runId = reply.workflow_run_id
                pollsRemaining = 40
            } else {
                submission = null
            }
        })
    }

    function queryRun() {
        if (!awaitingRun || busy || !runId)
            return
        busy = true
        const tracked = submission
        store.call("review_run", { workflow_run_id: runId }, reply => {
            busy = false
            switch (reply.status) {
            case "review_succeeded":
                settle(submission)
                reviewOutcome = "review_waiting_publication"
                publicationChecks = 24
                refreshAfterSuccess = true
                checkPublication()
                refreshLibrary()
                break
            case "review_pending":
                reviewOutcome = pollsRemaining > 0 ? "review_pending" : "review_poll_paused"
                break
            case "transport_error":
            case "temporarily_unavailable":
            case "auth_busy":
            case "review_unavailable":
                pollsRemaining = 0
                reviewOutcome = "review_unavailable"
                break
            default:
                reviewOutcome = reply.status
                submission = null
                pollsRemaining = 0
            }
        }, () => submission === tracked && awaitingRun)
    }

    function stopTracking() {
        if (!trackingPaused) return
        submission = null
        busy = false
        pollsRemaining = 0
        reviewOutcome = "review_tracking_stopped"
    }

    function settle(done) {
        const next = Object.assign({}, settled)
        next[done.id] = { status: done.target_status, revision: done.revision }
        settled = next
    }
    function unsettle(id) {
        const next = Object.assign({}, settled)
        delete next[id]
        settled = next
    }

    function checkPublication() {
        if (!awaitingPublication || !submission)
            return
        const published = store.publicRows.find(row => row.content.id === submission.id)?.content
        if (published ? published.revision <= submission.revision : !store.publicSnapshotCached)
            return
        reviewOutcome = published?.status === submission.target_status ? "review_visible" : "review_changed"
        unsettle(submission.id)
        submission = null
        publicationChecks = 0
    }

    function statusMessage() {
        switch (reviewOutcome) {
        case "review_submitting": return qsTr("正在提交核验更新…")
        case "review_queued":
        case "review_pending": return qsTr("GitHub 工作流正在处理。")
        case "review_poll_paused": return qsTr("工作流尚未完成。可继续查询或查看运行。")
        case "review_waiting_publication": return qsTr("工作流已完成，正在等待共享库刷新，可能要几分钟。")
        case "review_publication_slow":
            return qsTr("工作流已完成，但共享库还没显示新的核验状态（GitHub 的缓存可能要几分钟），请稍后点「刷新」。")
        case "review_visible": return qsTr("共享库已显示新的核验状态。")
        case "review_changed": return qsTr("条目又有更新，请以当前共享库状态为准。")
        case "review_stale": return qsTr("条目修订已改变，请刷新后重新核验。")
        case "review_failed": return qsTr("工作流未完成更新，请查看运行。")
        case "review_unconfirmed": return qsTr("提交结果无法确认，请先在 GitHub 检查工作流。")
        case "review_not_sent": return qsTr("记录服务正忙，这次核验没有提交，请稍后再试。")
        case "review_denied": return qsTr("GitHub 拒绝了请求，请检查此仓库的 Actions 写授权。")
        case "review_unavailable": return qsTr("暂时无法查询工作流，可继续查询。")
        case "review_tracking_stopped": return qsTr("已停止查询。可在 GitHub 查看运行，刷新共享库确认条目状态。")
        case "review_unconfigured":
        case "":
            if (!configured)
                return qsTr("配置维护者专用的 GitHub Actions 凭据后可更新状态。")
            return store.online ? "" : qsTr("请先在共享库允许联网，以便更新和刷新核验状态。")
        default: return store.statusText(reviewOutcome)
        }
    }

    Timer {
        interval: 4000
        running: pane.visible && pane.awaitingRun && pane.pollsRemaining > 0
        repeat: true
        onTriggered: {
            if (!pane.busy) {
                --pane.pollsRemaining
                pane.queryRun()
            }
        }
    }

    // A finished run's change waits on GitHub's CDN and the mirror: ask again until it shows.
    Timer {
        objectName: "dutyCommunityReviewPublicationTimer"
        interval: 15000
        running: pane.visible && pane.reviewOutcome === "review_waiting_publication" && pane.publicationChecks > 0
        repeat: true
        onTriggered: {
            // The last refresh is asked for after the pane says it is taking long: its answer,
            // whenever it comes, can still confirm the change (checkPublication).
            if (--pane.publicationChecks === 0)
                pane.reviewOutcome = "review_publication_slow"
            pane.refreshAfterSuccess = true
            pane.refreshLibrary()
        }
    }

    Connections {
        target: pane.store
        function onPublicRowsChanged() { pane.checkPublication() }
        function onRefreshingChanged() {
            if (pane.refreshAfterSuccess && !pane.store.refreshing)
                pane.refreshLibrary()
        }
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            HeadingLabel { Layout.fillWidth: true; text: pane.title }
            AppButton {
                objectName: "dutyCommunityReviewRefresh"
                text: qsTr("刷新")
                iconName: pane.store.refreshDone ? "check" : "refresh-cw"
                iconSpinning: pane.store.refreshing
                enabled: pane.store.online && !pane.store.refreshing
                onClicked: pane.refreshLibrary()
            }
            AppButton {
                variant: "ghost"
                implicitWidth: implicitHeight
                iconName: "x"
                Accessible.name: qsTr("关闭")
                tip: qsTr("关闭")
                onClicked: pane.close()
            }
        }

        SegmentedControl {
            objectName: "dutyCommunityReviewFilter"
            implicitWidth: naturalWidth
            currentValue: pane.filter
            options: [{ value: "community", label: qsTr("未核验") },
                      { value: "verified", label: qsTr("已核验") }]
            onActivated: value => { pane.filter = value; pane.pickedId = ""; entries.currentIndex = 0 }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 14

            Frame {
                Layout.preferredWidth: Math.min(280, pane.availableWidth * 0.38)
                Layout.fillHeight: true
                padding: 4
                background: Rectangle {
                    radius: Theme.radiusS
                    border.color: Theme.border
                    color: Theme.insetBackground
                }
                contentItem: ListView {
                    id: entries
                    objectName: "dutyCommunityReviewEntries"
                    model: pane.rows
                    clip: true
                    // ↑ ↓ pick by id (pane.pick); the view's own index goes back to 0 whenever the
                    // rows are built anew.
                    keyNavigationEnabled: false
                    Keys.onUpPressed: pane.pickNext(-1)
                    Keys.onDownPressed: pane.pickNext(1)
                    activeFocusOnTab: true
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                    delegate: ItemDelegate {
                        id: item
                        required property var modelData
                        required property int index
                        objectName: "dutyCommunityReviewEntry"
                        width: entries.width
                        highlighted: modelData.id === (pane.current || {}).id
                        text: pane.store.entryName(modelData)
                        onClicked: {
                            pane.pick(index)
                            entries.forceActiveFocus()
                        }
                        background: Rectangle {
                            radius: Theme.radiusXs
                            color: item.highlighted ? Theme.accentMuted : (item.hovered || item.activeFocus ? Theme.fill : "transparent")
                        }
                        contentItem: ColumnLayout {
                            spacing: 3
                            Text {
                                renderType: Theme.bodyRenderType
                                Layout.fillWidth: true
                                text: item.text
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                ElideTip {}
                                color: Theme.textPrimary
                                font.pixelSize: Theme.fs(13)
                            }
                            Text {
                                renderType: Theme.bodyRenderType
                                Layout.fillWidth: true
                                text: pane.store.dutyLabel(item.modelData)
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                ElideTip {}
                                color: Theme.textSecondary
                                font.pixelSize: Theme.fs(12)
                            }
                        }
                    }
                    Text {
                        id: entriesEmpty
                        anchors.centerIn: parent
                        visible: entries.count === 0
                        textFormat: Text.PlainText
                        text: pane.store.refreshing ? qsTr("正在刷新…") : qsTr("没有符合条件的条目")
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fs(12)
                    }
                    BusyMark {
                        objectName: "dutyCommunityReviewEmptyBusy"
                        visible: entriesEmpty.visible && pane.store.refreshing
                        width: 24
                        height: 24
                        anchors.horizontalCenter: entriesEmpty.horizontalCenter
                        anchors.bottom: entriesEmpty.top
                        anchors.bottomMargin: 8
                    }
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumWidth: 0
                spacing: 8
                visible: !!pane.current

                Text {
                    Layout.fillWidth: true
                    renderType: Theme.bodyRenderType
                    text: pane.store.entryName(pane.current)
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    ElideTip {}
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fs(16)
                    font.bold: true
                }
                Text {
                    objectName: "dutyCommunityReviewPublicStatus"
                    Layout.fillWidth: true
                    renderType: Theme.bodyRenderType
                    text: !pane.current ? ""
                        : pane.settledOnly(pane.current)
                        ? qsTr("%1，等待共享库刷新 · 公开修订 %2").arg(pane.store.statusText(pane.statusOf(pane.current)),
                                                           pane.current.revision)
                        : qsTr("%1 · 公开修订 %2").arg(pane.store.statusText(pane.current.status), pane.current.revision)
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                }
                ScrollView {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    contentWidth: availableWidth
                    StyledTextArea {
                        readOnly: true
                        textFormat: TextEdit.PlainText
                        wrapMode: TextEdit.Wrap
                        text: pane.current ? pane.current.body : ""
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    AppButton {
                        visible: !!pane.current && pane.current.issue > 0
                        text: qsTr("投稿 #%1").arg(pane.current ? pane.current.issue : "")
                        trailingIconName: "external-link"
                        onClicked: if (pane.current) pane.store.service.openGitHub("issue", pane.current.issue)
                    }
                    Item { Layout.fillWidth: true }
                    AppButton {
                        objectName: "dutyCommunityReviewApply"
                        variant: "primary"
                        text: pane.filter === "community" ? qsTr("标记为已核验") : qsTr("改为未核验")
                        enabled: !!pane.current && pane.configured && pane.store.online && !pane.busy
                            && !pane.awaitingRun && !pane.currentAwaitingPublication && !pane.settledOnly(pane.current)
                        // pane.busy also covers a run query; only the dispatch is this button's.
                        busy: pane.busy && pane.reviewOutcome === "review_submitting"
                        onClicked: pane.submit()
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            visible: statusLabel.text !== "" || openRun.visible
            Text {
                id: statusLabel
                objectName: "dutyCommunityReviewOutcome"
                Layout.fillWidth: true
                renderType: Theme.bodyRenderType
                text: pane.statusMessage()
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(12)
            }
            AppButton {
                visible: pane.awaitingRun && pane.pollsRemaining === 0
                enabled: !pane.busy
                // Shown only once polling stopped, so a query running here is this button's.
                iconName: "refresh-cw"
                iconSpinning: pane.busy
                text: qsTr("继续查询")
                onClicked: pane.queryRun()
            }
            AppButton {
                objectName: "dutyCommunityReviewStopTracking"
                visible: pane.trackingPaused
                text: qsTr("停止跟踪")
                onClicked: pane.stopTracking()
            }
            AppButton {
                id: openRun
                objectName: "dutyCommunityReviewRunLink"
                visible: pane.runId > 0 || pane.reviewOutcome === "review_unconfirmed"
                text: pane.runId > 0 ? qsTr("查看运行") : qsTr("打开工作流")
                trailingIconName: "external-link"
                onClicked: pane.runId > 0 ? pane.store.service.openReviewRun(pane.runId)
                                          : pane.store.service.openGitHub("review")
            }
        }
    }
}
