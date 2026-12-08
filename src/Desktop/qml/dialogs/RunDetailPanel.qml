pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0
import "../components/Lucide.js" as Lucide

// The 380 px overlay panel of the prototype: header, four tabs, action bar.
Rectangle {
    id: root
    objectName: "runDetailPanel"

    property var runData: ({})
    property var revisions: []
    // What `revisions` is (HistoryController::revisionsState): "loading" while the chain is
    // read, "ready" once it was read, "error" when the read failed. Only a chain that was read
    // and is empty means 尚无修改记录; a failed read says so and offers 重试 (audit 2026-12-06, I2-2).
    property string revisionsState: "ready"
    property string activeTab: "info"

    signal tabChanged(string tab)
    signal closeRequested()
    signal correctRequested()
    signal deleteRequested()
    signal restoreRequested()
    // 撤销最近一次修正（UndoRevision），确认待复核（CorrectRun）。
    signal undoRequested()
    signal reviewRequested()
    // 修改记录's 重试 after a failed read of the revisions.
    signal revisionsRetryRequested()
    // 补录笔记 / 编辑笔记 for this run.
    signal reflectRequested()
    signal shareRequested()

    readonly property var reflection: runData && runData.reflection ? runData.reflection : null
    // 备注图片: files under the install directory, read through NoteImageStore.
    // Re-read whenever the store reports a change, hence the serial.
    readonly property var imageStore: typeof Runtime.noteImages !== "undefined" ? Runtime.noteImages : null
    property int noteImageSerial: 0
    readonly property var noteImages: {
        Theme.trackBindingDependency(noteImageSerial)
        return imageStore && runData && runData.run_id ? imageStore.imagesFor(runData.run_id) : []
    }
    /// Why the last add or remove did not happen; cleared by the next one, and
    /// when the panel moves on to another run (review L1-9).
    property string noteImageError: ""
    property string noteImageRunId: ""
    Component.onCompleted: noteImageRunId = runData && runData.run_id ? runData.run_id : ""
    onRunDataChanged: {
        const id = runData && runData.run_id ? runData.run_id : ""
        if (id !== noteImageRunId) {
            noteImageRunId = id
            noteImageError = ""
        }
    }

    /// 添加图片 straight from the panel: chooser, copy, done. No wizard, no
    /// reason, no revision - the file is not part of the record.
    function addNoteImage() {
        if (!root.imageStore || !root.runData || !root.runData.run_id)
            return
        const result = root.imageStore.addPicked(root.runData.run_id)
        root.noteImageError = result.ok ? "" : (result.error || "")
    }

    function removeNoteImage(row) {
        if (!root.imageStore || !root.runData || !root.runData.run_id || !row || !row.path)
            return
        const result = root.imageStore.removeOne(root.runData.run_id, row.path)
        root.noteImageError = result.ok ? "" : (result.error || "")
    }

    Connections {
        target: root.imageStore
        ignoreUnknownSignals: true
        function onImagesChanged(runId) {
            if (root.runData && root.runData.run_id === runId)
                root.noteImageSerial += 1
        }
    }

    // A record opened from elsewhere (在历史记录中复核) while 事件摘要 is the tab
    // on show resets the events to idle without a tab switch, and only a tab
    // switch read them (audit 2026-11-03 L1-5).
    Connections {
        target: Runtime.app
        ignoreUnknownSignals: true
        function onRunEventsChanged() {
            if (root.activeTab !== "events" || Runtime.app.runEventsState !== "idle")
                return
            Qt.callLater(function() {
                if (root.activeTab === "events" && Runtime.app.runEventsState === "idle")
                    Runtime.app.refreshRunEvents()
            })
        }
    }

    /// The record's region in words; a record without one is 未知区服.
    function regionName(code) {
        switch (code) {
        case "CN": return qsTr("国服")
        case "TC": return qsTr("繁中服")
        case "GLOBAL": return qsTr("国际服")
        default: return qsTr("未知区服")
        }
    }
    readonly property bool pendingReview: !!(runData && runData.source !== "IMPORT" && runData.pending_review)
    readonly property bool importIncomplete: {
        if (!runData || runData.source !== "IMPORT") return false
        if (runData.import_metadata) return !!runData.import_metadata.incomplete
        const result = runData.result || "UNKNOWN"
        return result === "UNKNOWN" || (result !== "CANCELLED_BEFORE_ENTRY"
            && (!runData.entered_at_utc || (result === "COMPLETED" && !runData.ended_at_utc)))
    }
    // A system revision set the review flag, and its reason is on 修正历史: crash
    // recovery, or a withdrawn calibration, which keeps the result as it was. The
    // flag the state machine sets as a duty ends leaves no revision, and $defs/Run
    // carries no reason of its own.
    readonly property bool flaggedBySystemRevision: {
        for (let i = 0; i < root.revisions.length; ++i) {
            const revision = root.revisions[i]
            if (revision.actor !== "SYSTEM")
                continue
            const changes = revision.changes || []
            for (let j = 0; j < changes.length; ++j) {
                if (changes[j].field === "pending_review" && changes[j].new_value === true)
                    return true
            }
        }
        return false
    }
    // Only a run with no result says why none is known; a pending run whose result
    // is known (a 通关 included) is not told that no clear arrived.
    readonly property string pendingReviewText: !root.pendingReview ? qsTr("否")
        : (runData.result || "UNKNOWN") === "UNKNOWN"
          ? qsTr("是 · 结果尚未确认，请核对是否通关")
        : root.flaggedBySystemRevision ? qsTr("是 · 需要你确认这条记录（原因见“修改记录”）")
        : qsTr("是 · 需要你确认这条记录")
    // The highest revision in the list; gates the undo button below.
    readonly property int newestRevision: {
        let newest = 0
        for (let i = 0; i < root.revisions.length; ++i)
            newest = Math.max(newest, Number(root.revisions[i].revision || 0))
        return newest
    }

    /// Raw database tokens (result codes, column names, NULL, source enums) are
    /// maintainer material: a player sees only the Chinese label for the same
    /// fact, and identifier-only rows disappear.
    readonly property bool showRawTokens: Runtime.app.maintainerToolsVisible
    // Characters are named only where the record's region tells them apart.
    readonly property bool characterFeatures: {
        if (typeof Runtime.app.characterFeaturesVisible !== "function")
            return false
        Theme.trackBindingDependency(Runtime.app.characterProfiles)
        Theme.trackBindingDependency(Runtime.app.dashboard)
        return Runtime.app.characterFeaturesVisible(root.runData.region || "")
    }
    readonly property CharacterNames characterNames: CharacterNames {}
    function characterText(profileId) {
        if (profileId === null || profileId === undefined)
            return qsTr("未分配")
        const name = root.characterNames.labelOf(profileId)
        return name.length > 0 ? name : qsTr("已删除的角色")
    }
    /// One side of a change in the revision list, in words.
    function revisionText(field, value) {
        if (root.showRawTokens)
            return Runtime.fmt.revisionValue(value)
        return field === "profile_id" ? root.characterText(value) : Runtime.fmt.revisionFieldValue(field, value)
    }

    readonly property var infoFields: {
        const fields = [
            { k: qsTr("版本 / 等级"),
              v: runData.duty_expansion
                 ? qsTr("%1 · %2级").arg(Theme.expansionName(runData.duty_expansion)).arg(runData.duty_level || 0)
                 : Runtime.fmt.dash() },
            { k: qsTr("结果"), v: Runtime.fmt.runResultLabel(runData) },
            // The achievement the record counts toward (audit 2026-11-03 L1-1).
            { k: qsTr("区服"), v: root.regionName(runData.region) },
            // Rendered by the delegate as job icon + name + role icon + label;
            // `v` stays filled so the field degrades to plain text when the
            // catalogue is empty.
            { k: qsTr("职业"),
              kind: "job",
              v: (Theme.jobName(runData) || qsTr("未知"))
                 + (runData.job_id
                    ? " (" + Theme.roleGroupName(Runtime.jobs.roleGroup(runData.job_id)) + ")"
                    : " · " + qsTr("未能识别职业")) },
            { k: qsTr("匹配时间"), v: Runtime.fmt.localTime(runData.matched_at_utc) },
            { k: qsTr("进本时间"), v: Runtime.fmt.localTime(runData.entered_at_utc) },
            { k: qsTr("结束时间"), v: Runtime.fmt.localTime(runData.ended_at_utc) },
            { k: qsTr("耗时"), v: Runtime.fmt.duration(runData.duration_ms) }
        ]

        if (runData.import_metadata) {
            const source = runData.import_metadata
            if (source.source_recorded_at_utc || source.source_recorded_at)
                fields.push({ k: qsTr("原站记录时间"),
                              v: source.source_recorded_at_utc ? Runtime.fmt.localDateTime(source.source_recorded_at_utc) : source.source_recorded_at })
        }
        if (root.importIncomplete)
            fields.push({ k: qsTr("导入信息"), v: qsTr("待补充") })

        if (root.showRawTokens) {
            fields.push({ k: qsTr("content_id / territory_id"),
                          v: (runData.content_id !== undefined && runData.content_id !== null
                              ? String(runData.content_id) : "NULL")
                             + " / "
                             + (runData.territory_id !== undefined && runData.territory_id !== null
                                ? String(runData.territory_id) : Runtime.fmt.dash()) })
        }

        fields.push({ k: qsTr("来源"),
                      v: root.showRawTokens
                         ? (runData.source || "AUTO_NETWORK")
                         : Runtime.fmt.sourceLabel(runData.source || "AUTO_NETWORK") })
        if (root.characterFeatures && runData.profile_id !== undefined)
            fields.push({ k: qsTr("角色"), v: root.characterText(runData.profile_id) })
        fields.push({ k: qsTr("成就计数设置"), v: runData.contributes_to_goal ? qsTr("开启") : qsTr("关闭") })
        fields.push({ k: qsTr("进入方式"), v: Runtime.fmt.joinedInProgressLabel(runData.joined_in_progress) })
        fields.push({ k: qsTr("识别可信度"),
                      v: root.showRawTokens
                         ? (runData.detection_confidence || Runtime.fmt.dash())
                         : Runtime.fmt.runConfidenceLabel(runData) })
        fields.push({ k: qsTr("待复核"), v: root.pendingReviewText })

        if (root.showRawTokens) {
            fields.push({ k: qsTr("协议 profile"), v: runData.protocol_profile_id || Runtime.fmt.dash() })
            fields.push({ k: qsTr("排队时间"), v: qsTr("NULL（无可靠事件）") })
        }

        return fields
    }

    radius: Theme.radiusM
    color: Theme.surface
    border.width: 1
    border.color: Theme.eorzea ? Theme.gold3 : Theme.border

    // The panel lies over the history page's click-outside area and its rows.
    // Its own surface accepted no press, so a click on a gap - the header, the
    // body's text - travelled on and closed the panel (review OL-4). Accepting
    // it here ends the delivery, as DialogFrame does for the dialogs; the tabs'
    // and buttons' own handlers are children and still get it first.
    TapHandler {
        acceptedButtons: Qt.AllButtons
        gesturePolicy: TapHandler.ReleaseWithinBounds
    }

    PanelDecoration {}

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // ------------------------------------------------------- header --
        RowLayout {
            Layout.fillWidth: true
            Layout.margins: 16
            Layout.bottomMargin: 12
            spacing: 12

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    CardKicker {
                        text: qsTr("%1 · 修订 %2").arg(Runtime.fmt.localDate(root.runData.matched_at_utc))
                                                  .arg(root.runData.revision || 1)
                    }

                    Tag {
                        visible: root.pendingReview
                        text: qsTr("待复核")
                        variant: "danger"
                    }

                    Item { Layout.fillWidth: true }
                }

                HeadingLabel {
                    Layout.fillWidth: true
                    text: Theme.dutyName(root.runData) || qsTr("未知副本")
                    textFormat: Text.PlainText
                    font.pixelSize: Theme.fs(19)
                    wrapMode: Text.WordWrap
                }

                Text {
                    Layout.fillWidth: true
                    text: root.runData.run_id || qsTr("未选择")
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                    elide: Text.ElideMiddle
                    ElideTip {}
                }
            }

            AppButton {
                Layout.alignment: Qt.AlignTop
                Layout.preferredWidth: 28
                Layout.preferredHeight: 28
                compact: true
                implicitWidth: 28
                implicitHeight: 28
                iconName: "x"
                Accessible.name: qsTr("关闭")
                onClicked: root.closeRequested()
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.border }

        // --------------------------------------------------------- tabs --
        // Card 02 (Day Picker): one plate glides to the chosen tab, its leading edge first
        // so it stretches on the way, and settles with a slight overshoot; a tab's label
        // takes the chosen colour as the plate passes under it.
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: tabRow.implicitHeight

            MotionSelectionSlide {
                id: tabPlate
                readonly property Item chosen: {
                    for (let i = 0; i < tabRepeater.count; ++i) {
                        const tab = tabRepeater.itemAt(i)
                        if (tab && tabRepeater.model[i].value === root.activeTab) return tab
                    }
                    return null
                }
                targetX: chosen ? chosen.x : 0
                targetWidth: chosen ? chosen.width : 0
                targetHeight: chosen ? chosen.height : 0
                shown: !!chosen
                animated: Theme.motion
                radius: Theme.radiusS
                // Classic: the navi look of workbench.css (accent-100 plate); Eorzea: the nav
                // gradient with its gold bar.
                color: Theme.eorzea ? "transparent" : Theme.accentMuted
                Rectangle {
                    anchors.fill: parent
                    radius: parent.radius
                    visible: Theme.eorzea
                    gradient: Gradient {
                        orientation: Gradient.Horizontal
                        GradientStop { position: 0.0; color: Theme.navActiveStart }
                        GradientStop { position: 1.0; color: Theme.navActiveEnd }
                    }
                }
                Rectangle {
                    anchors.left: parent.left
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.topMargin: Theme.radiusS
                    anchors.bottomMargin: Theme.radiusS
                    width: 2
                    visible: Theme.eorzea
                    color: Theme.gold2
                }
            }

            RowLayout {
                id: tabRow
                anchors.left: parent.left
                anchors.right: parent.right
                spacing: 0

                Repeater {
                    id: tabRepeater
                    model: [
                        { value: "info", label: qsTr("详情") },
                        { value: "events", label: qsTr("事件摘要") },
                        { value: "revs", label: qsTr("修改记录") },
                        { value: "refl", label: qsTr("笔记") }
                    ]

                    delegate: Rectangle {
                        id: tabItem

                        required property var modelData

                        readonly property bool current: modelData.value === root.activeTab

                        objectName: "detailTab_" + modelData.value
                        Layout.preferredHeight: 36
                        Layout.fillWidth: true
                        // The plate under the chosen tab is tabPlate, which glides between tabs.
                        color: "transparent"
                        radius: Theme.radiusS
                        readonly property bool covered: tabPlate.cover(x, width) > 0.5

                        Text {
                            anchors.centerIn: parent
                            textFormat: Text.PlainText
                            text: tabItem.modelData.label
                            color: tabItem.covered
                                   ? (Theme.eorzea ? Theme.headingColor : Theme.accent)
                                   : Theme.textSecondary
                            font.pixelSize: Theme.fs(13)
                            font.weight: Theme.eorzea ? Font.Bold
                                                      : (tabItem.current ? Font.DemiBold : Font.Medium)
                        }

                        TapHandler { onTapped: root.tabChanged(tabItem.modelData.value) }
                    }
                }
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.border }

        // --------------------------------------------------------- body --
        Flickable {
            id: body

            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: width
            contentHeight: bodyLoader.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {
                policy: body.contentHeight > body.height ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff
            }

            Loader {
                id: bodyLoader
                width: body.width
                sourceComponent: {
                    switch (root.activeTab) {
                    case "revs":
                        return revisionsPane
                    case "events":
                        // Loaded on demand: GetRunEvents is a per-run query and
                        // opening the panel must not pay for a tab nobody looked at.
                        Qt.callLater(function() { Runtime.app.refreshRunEvents() })
                        return eventsPane
                    case "refl":
                        return reflectionPane
                    default:
                        return infoPane
                    }
                }
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.border }

        // ------------------------------------------------------- actions --
        Flow {
            objectName: "runDetailActions"
            Layout.fillWidth: true
            Layout.margins: 16
            spacing: 8

            AppButton {
                text: qsTr("手动修正")
                variant: root.pendingReview ? "secondary" : "primary"
                onClicked: root.correctRequested()
            }

            AppButton {
                objectName: "confirmReviewButton"
                visible: root.pendingReview
                variant: "primary"
                text: qsTr("确认已复核")
                onClicked: root.reviewRequested()
            }

            AppButton {
                visible: !!root.runData.soft_deleted
                text: qsTr("恢复记录")
                onClicked: root.restoreRequested()
            }

            AppButton {
                visible: !root.runData.soft_deleted
                text: qsTr("删除记录")
                onClicked: root.deleteRequested()
            }

        }
    }

    // -------------------------------------------------------------- 详情 --
    Component {
        id: infoPane

        ColumnLayout {
            spacing: 12

            DutyGuideButton {
                objectName: "historyDutyGuide"
                Layout.leftMargin: 16
                visible: !!root.runData && !!root.runData.run_id
                run: root.runData
            }

            GridLayout {
                Layout.fillWidth: true
                Layout.margins: 16
                Layout.bottomMargin: 0
                columns: 2
                columnSpacing: 16
                rowSpacing: 12

                Repeater {
                    model: root.infoFields

                    delegate: ColumnLayout {
                        id: infoField
                        required property var modelData

                        readonly property bool isJob: modelData.kind === "job"

                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        // The job row carries two icons and two labels; give it
                        // the full 380 px panel width instead of half of it.
                        Layout.columnSpan: isJob ? 2 : 1
                        spacing: 2

                        Text {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            text: infoField.modelData.k
                            color: Theme.textSecondary
                            font.pixelSize: Theme.fs(11)
                            elide: Text.ElideRight
                            ElideTip {}
                        }

                        Text {
                            Layout.fillWidth: true
                            visible: !parent.isJob
                            text: infoField.modelData.v
                            textFormat: Text.PlainText
                            color: Theme.textPrimary
                            font.pixelSize: Theme.fs(13)
                            font.weight: Theme.figureWeight(true)
                            font.family: Theme.figureFamily
                            font.features: ({ "tnum": 1 })
                            wrapMode: Text.WrapAnywhere
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.topMargin: 2
                            visible: parent.isJob
                            spacing: 7

                            JobIcon {
                                jobId: root.runData.job_id
                                size: 22
                            }

                            Text {
                                text: Theme.jobName(root.runData) || qsTr("未知")
                                textFormat: Text.PlainText
                                color: Theme.textPrimary
                                font.pixelSize: Theme.fs(13)
                                font.bold: true
                                elide: Text.ElideRight
                                ElideTip {}
                            }

                            // Unknown jobs fall back to the All-Rounder plate
                            // and spell the detection state out.
                            RoleIcon {
                                Layout.leftMargin: 4
                                Layout.fillWidth: true
                                role: root.runData.job_id ? Runtime.jobs.roleGroup(root.runData.job_id)
                                                          : qsTr("未知")
                                size: 20
                                showLabel: true
                                labelPixelSize: 12
                                labelColor: Theme.textSecondary
                                labelText: root.runData.job_id
                                           ? Theme.roleGroupName(Runtime.jobs.roleGroup(root.runData.job_id))
                                           : qsTr("未知") + " · " + qsTr("未能识别职业")
                            }
                        }
                    }
                }
            }

            Text {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                text: qsTr("只有符合条件且未删除的通关记录，才会按成就计数设置计入进度。")
                textFormat: Text.PlainText
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(11)
                wrapMode: Text.WordWrap
            }

            // 备注: the text (edited through 手动修正) and the images, which are
            // added and removed right here.
            ColumnLayout {
                Layout.fillWidth: true
                Layout.margins: 16
                Layout.topMargin: 0
                spacing: 2
                visible: !!root.runData.note || root.noteImages.length > 0 || !!root.imageStore

                Text {
                    text: qsTr("备注")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(11)
                }
                Text {
                    Layout.fillWidth: true
                    visible: !!root.runData.note
                    text: root.runData.note || ""
                    textFormat: Text.PlainText
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fs(13)
                    wrapMode: Text.WordWrap
                }
                NoteImageStrip {
                    objectName: "detailNoteImages"
                    Layout.fillWidth: true
                    Layout.topMargin: 6
                    visible: root.noteImages.length > 0 || !!root.imageStore
                    editable: !!root.imageStore && !root.runData.soft_deleted
                    rows: root.noteImages
                    thumbSize: 64
                    onAddRequested: root.addNoteImage()
                    onRemoveRequested: function(row) { root.removeNoteImage(row) }
                }
                Text {
                    objectName: "detailNoteImageError"
                    Layout.fillWidth: true
                    visible: root.noteImageError.length > 0
                    textFormat: Text.PlainText
                    text: root.noteImageError
                    color: Theme.red
                    font.pixelSize: Theme.fs(12)
                    wrapMode: Text.WordWrap
                }
            }
        }
    }

    // ---------------------------------------------------------- 事件摘要 --
    //
    // GetRunEvents rows: the sanitized trail the Collector writes to
    // run_events - kind, time, direction, opcode, a hash prefix and the parsed
    // fields. No payload bytes exist anywhere in this path, so the tab is shown
    // unconditionally.
    //
    // 方向 / opcode / 哈希前缀 / profile id are wire vocabulary and appear only
    // under 维护者工具; everyone else gets the event's name and time plus one
    // sentence on what is and is not kept.
    Component {
        id: eventsPane

        ColumnLayout {
            spacing: 12

            ColumnLayout {
                Layout.fillWidth: true
                Layout.margins: 16
                spacing: 10

                RowLayout {
                    Layout.fillWidth: true
                    CardKicker {
                        text: Runtime.app.maintainerToolsVisible ? qsTr("原始事件摘要")
                                                         : qsTr("这次记录发生了什么")
                    }
                    Item { Layout.fillWidth: true }
                    RollingNumber {
                        text: Runtime.app.runEventsState === "ready"
                              ? qsTr("%1 条").arg(Runtime.app.selectedRunEvents.length) : ""
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fs(11)
                        font.family: Theme.figureFamily
                        font.weight: Theme.figureWeight(false)
                        font.features: ({ "tnum": 1 })
                    }
                }

                InsetBox {
                    Layout.fillWidth: true
                    visible: Runtime.app.runEventsState !== "ready"
                             || Runtime.app.selectedRunEvents.length === 0
                    implicitHeight: emptyText.implicitHeight + 24

                    Text {
                        id: emptyText
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.margins: 12
                        anchors.verticalCenter: parent.verticalCenter
                        textFormat: Text.PlainText
                        text: {
                            if (root.runData.manually_created)
                                return qsTr("手动记录，没有网络事件。")
                            switch (Runtime.app.runEventsState) {
                            case "loading": return qsTr("正在读取事件摘要…")
                            case "unsupported":
                            case "error": return Runtime.app.runEventsMessage
                            case "ready": return qsTr("这条记录没有事件摘要。")
                            default: return qsTr("打开“事件摘要”后会读取。")
                            }
                        }
                        color: Runtime.app.runEventsState === "error" ? Theme.red : Theme.textSecondary
                        font.pixelSize: Theme.fs(12)
                        wrapMode: Text.WordWrap
                        // While the summary is read, a turning ring leads the sentence.
                        leftPadding: eventsBusyMark.visible ? eventsBusyMark.width + 6 : 0
                        BusyMark {
                            id: eventsBusyMark
                            visible: !root.runData.manually_created && Runtime.app.runEventsState === "loading"
                            y: Math.round((emptyText.font.pixelSize * 1.35 - height) / 2)
                        }
                    }
                }

                Repeater {
                    model: Runtime.app.runEventsState === "ready" ? Runtime.app.selectedRunEvents : []

                    delegate: InsetBox {
                        id: eventEntry
                        required property var modelData

                        Layout.fillWidth: true
                        implicitHeight: eventColumn.implicitHeight + 20

                        ColumnLayout {
                            id: eventColumn
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 10
                            spacing: 3

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                Text {
                                    textFormat: Text.PlainText
                                    text: root.showRawTokens
                                          ? (eventEntry.modelData.event_type || Runtime.fmt.dash())
                                          : Theme.live(Runtime.fmt.runEventLabel(eventEntry.modelData.event_type || ""))
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.fs(12)
                                    font.bold: true
                                }

                                // The Collector sends PARSED, SYNTHETIC or UNKNOWN
                                // ($defs/RunEventEntry). Parsed and self-generated
                                // rows are the normal case and carry no tag; only a
                                // row without an observation identity is marked
                                // (review OL-6). Maintainers see any other token.
                                Tag {
                                    visible: root.showRawTokens
                                             ? !!eventEntry.modelData.parser_status && eventEntry.modelData.parser_status !== "PARSED"
                                             : eventEntry.modelData.parser_status === "UNKNOWN"
                                    text: root.showRawTokens ? (eventEntry.modelData.parser_status || "")
                                                             : qsTr("来源不明")
                                    variant: "neutral"
                                }

                                Item { Layout.fillWidth: true }

                                Text {
                                    textFormat: Text.PlainText
                                    text: Runtime.fmt.localTime(eventEntry.modelData.observed_at_utc)
                                    color: Theme.textSecondary
                                    font.pixelSize: Theme.fs(12)
                                    font.family: Theme.figureFamily
                                    font.weight: Theme.figureWeight(false)
                                    font.features: ({ "tnum": 1 })
                                }
                            }

                            Text {
                                Layout.fillWidth: true
                                visible: Runtime.app.maintainerToolsVisible
                                textFormat: Text.PlainText
                                text: qsTr("%1 \u00b7 %2 \u00b7 哈希 %3")
                                      .arg(eventEntry.modelData.direction || Runtime.fmt.dash())
                                      .arg(eventEntry.modelData.opcode || Runtime.fmt.dash())
                                      .arg(eventEntry.modelData.payload_hash || Runtime.fmt.dash())
                                color: Theme.textSecondary
                                font.pixelSize: Theme.fs(11)
                                font.family: Theme.monoFamily
                                wrapMode: Text.WrapAnywhere
                            }

                            // The parsed ids (roulette_id=9 · territory_id=1036):
                            // wire vocabulary like the opcode above (review OL-7).
                            Text {
                                Layout.fillWidth: true
                                visible: root.showRawTokens && text.length > 0
                                textFormat: Text.PlainText
                                text: {
                                    const parsed = eventEntry.modelData.parsed
                                    if (!parsed)
                                        return ""
                                    const parts = []
                                    for (const key in parsed) {
                                        const value = parsed[key]
                                        parts.push(key + "=" + (value === null || value === undefined
                                                                ? Runtime.fmt.dash() : value))
                                    }
                                    return parts.join(" \u00b7 ")
                                }
                                color: Theme.textPrimary
                                font.pixelSize: Theme.fs(11)
                                wrapMode: Text.WordWrap
                            }

                            Text {
                                Layout.fillWidth: true
                                visible: Runtime.app.maintainerToolsVisible
                                         && !!eventEntry.modelData.protocol_profile_id
                                textFormat: Text.PlainText
                                text: "profile " + (eventEntry.modelData.protocol_profile_id || "")
                                color: Theme.textSecondary
                                font.pixelSize: Theme.fs(10)
                                elide: Text.ElideRight
                                ElideTip {}
                            }
                        }
                    }
                }

                Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: Runtime.app.maintainerToolsVisible
                          ? qsTr("默认不保存完整报文，仅保留操作码、方向、哈希与解析字段。")
                          : qsTr("这里显示事件名称和发生时间，不保存完整的网络消息。")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(11)
                    wrapMode: Text.WordWrap
                }

                Text {
                    Layout.fillWidth: true
                    visible: Runtime.app.usingMockData && Runtime.app.runEventsState === "ready"
                             && Runtime.app.selectedRunEvents.length > 0
                    text: qsTr("以上是演示数据，不是实际记录到的游戏事件。")
                    color: Theme.orangeText
                    font.pixelSize: Theme.fs(11)
                    wrapMode: Text.WordWrap
                }
            }
        }
    }

    // -------------------------------------------------------------- 心得 --
    Component {
        id: reflectionPane

        ColumnLayout {
            spacing: 10

            ColumnLayout {
                Layout.fillWidth: true
                Layout.margins: 16
                spacing: 10

                RowLayout {
                    Layout.fillWidth: true
                    visible: !!root.reflection
                    spacing: 8

                    Tag {
                        text: Theme.moodLabel(root.reflection ? root.reflection.mood : "")
                        variant: Theme.moodVariant(root.reflection ? root.reflection.mood : "")
                    }

                    Text {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: root.reflection
                              ? Runtime.fmt.localDateTime(root.reflection.updated_at_utc) : ""
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fs(11)
                        font.family: Theme.figureFamily
                        font.weight: Theme.figureWeight(false)
                        font.features: ({ "tnum": 1 })
                    }
                }

                Text {
                    Layout.fillWidth: true
                    visible: !!root.reflection
                    text: root.reflection ? Theme.reflectionDisplayText(root.reflection.text) : ""
                    textFormat: Text.PlainText
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fs(13)
                    lineHeight: 1.7
                    lineHeightMode: Text.ProportionalHeight
                    wrapMode: Text.WordWrap
                }

                InsetBox {
                    Layout.fillWidth: true
                    visible: !root.reflection
                    implicitHeight: noReflText.implicitHeight + 24

                    Text {
                        id: noReflText
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.margins: 12
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("这次导随还没有写笔记。")
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fs(12)
                        wrapMode: Text.WordWrap
                    }
                }

                AppButton {
                    Layout.alignment: Qt.AlignLeft
                    variant: root.reflection ? "secondary" : "primary"
                    text: root.reflection ? qsTr("编辑笔记") : qsTr("补录笔记")
                    onClicked: root.reflectRequested()
                }
                AppButton {
                    Layout.alignment: Qt.AlignLeft
                    visible: !!root.reflection && !!root.reflection.text
                    text: qsTr("生成分享图片")
                    iconName: "image"
                    onClicked: root.shareRequested()
                }
            }
        }
    }

    // ---------------------------------------------------------- 修正历史 --
    Component {
        id: revisionsPane

        ColumnLayout {
            spacing: 12

            ColumnLayout {
                Layout.fillWidth: true
                Layout.margins: 16
                spacing: 12

                Repeater {
                    model: root.revisions

                    delegate: InsetBox {
                        id: revisionBox

                        required property var modelData

                        // Only the newest revision can be undone, and never
                        // revision 1: the Collector answers that with
                        // ERR_UNDO_NOT_ALLOWED, so the button is not offered.
                        readonly property bool undoable:
                            Number(modelData.revision || 0) === root.newestRevision
                            && root.newestRevision > 1
                            && Runtime.app.selectedRunCanUndo

                        Layout.fillWidth: true
                        implicitHeight: revColumn.implicitHeight + 20

                        ColumnLayout {
                            id: revColumn
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 10
                            spacing: 4

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                Text {
                                    textFormat: Text.PlainText
                                    text: root.showRawTokens
                                          ? qsTr("rev %1 \u2192 %2")
                                            .arg(Math.max(0, Number(revisionBox.modelData.revision || 1) - 1))
                                            .arg(revisionBox.modelData.revision || 1)
                                          : qsTr("\u7b2c %1 \u6b21\u4fee\u6539")
                                            .arg(revisionBox.modelData.revision || 1)
                                    color: Theme.textPrimary
                                    font.pixelSize: Theme.fs(12)
                                    font.weight: Theme.figureWeight(true)
                                    font.family: Theme.figureFamily
                                    font.features: ({ "tnum": 1 })
                                }

                                Item { Layout.fillWidth: true }

                                Text {
                                    textFormat: Text.PlainText
                                    text: Runtime.fmt.localDateTime(revisionBox.modelData.changed_at_utc)
                                    color: Theme.textSecondary
                                    font.pixelSize: Theme.fs(12)
                                    font.family: Theme.figureFamily
                                    font.weight: Theme.figureWeight(false)
                                    font.features: ({ "tnum": 1 })
                                }
                            }

                            Text {
                                Layout.fillWidth: true
                                textFormat: Text.PlainText
                                text: root.showRawTokens
                                      ? (revisionBox.modelData.change_kind || Runtime.fmt.dash())
                                      : Theme.live(Runtime.fmt.changeKindLabel(revisionBox.modelData.change_kind || ""))
                                color: Theme.textPrimary
                                font.pixelSize: Theme.fs(12)
                                wrapMode: Text.WordWrap
                            }

                            // Per-field diff from RunRevision.changes[]. A player reads
                            // the fields 详情 shows, in words (Fmt.revisionFieldValue),
                            // and no row where nothing changed - revision 1 lists every
                            // field of a new record, most of them empty; identifiers
                            // and raw values are maintainer material (review OI-3).
                            Repeater {
                                model: {
                                    const changes = revisionBox.modelData.changes || []
                                    if (root.showRawTokens)
                                        return changes
                                    // live(): the rows are read again, in the new
                                    // language, after a switch.
                                    const includesRegion = changes.some(function(change) { return change.field === "region" })
                                    return Theme.live(changes).filter(function(row) {
                                        const field = row.field || ""
                                        // Whose record it is matters only where characters are told apart.
                                        if (field === "profile_id" && !root.characterFeatures && !includesRegion)
                                            return false
                                        return Runtime.fmt.revisionFieldVisible(field)
                                            && Runtime.fmt.revisionFieldValue(field, row.old_value)
                                               !== Runtime.fmt.revisionFieldValue(field, row.new_value)
                                    })
                                }

                                delegate: RowLayout {
                                    required property var modelData

                                    Layout.fillWidth: true
                                    Layout.leftMargin: 2
                                    spacing: 6

                                    Text {
                                        Layout.preferredWidth: 74
                                        textFormat: Text.PlainText
                                        text: Theme.live(Runtime.fmt.fieldLabel(modelData.field || ""))
                                        color: Theme.textSecondary
                                        font.pixelSize: Theme.fs(11)
                                        elide: Text.ElideRight
                                        ElideTip {}
                                    }

                                    Text {
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 1
                                        text: Theme.live(root.revisionText(modelData.field || "", modelData.old_value))
                                        textFormat: Text.PlainText
                                        color: Theme.textSecondary
                                        font.pixelSize: Theme.fs(11)
                                        font.strikeout: true
                                        elide: Text.ElideRight
                                        ElideTip {}
                                    }

                                    Image {
                                        Layout.preferredWidth: 12
                                        Layout.preferredHeight: 12
                                        Layout.alignment: Qt.AlignVCenter
                                        source: Lucide.source("arrow-right", Theme.textSecondary)
                                        sourceSize: Qt.size(24, 24)
                                        Accessible.ignored: true
                                    }

                                    Text {
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 1
                                        text: Theme.live(root.revisionText(modelData.field || "", modelData.new_value))
                                        textFormat: Text.PlainText
                                        color: Theme.textPrimary
                                        font.pixelSize: Theme.fs(11)
                                        font.bold: true
                                        elide: Text.ElideRight
                                        ElideTip {}
                                    }
                                }
                            }

                            Text {
                                Layout.fillWidth: true
                                // A reason the program wrote is stored in its source text
                                // and shown in the interface language; one a person typed
                                // comes back from qsTranslate unchanged.
                                text: qsTr("原因：%1 \u00b7 %2")
                                      .arg(revisionBox.modelData.reason
                                           ? qsTranslate("SystemReason", revisionBox.modelData.reason)
                                           : qsTr("无原因"))
                                      .arg(root.showRawTokens
                                           ? (revisionBox.modelData.actor || "USER")
                                           : Runtime.fmt.revisionActorLabel(revisionBox.modelData.actor || ""))
                                textFormat: Text.PlainText
                                color: Theme.textSecondary
                                font.pixelSize: Theme.fs(12)
                                wrapMode: Text.WordWrap
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                Layout.topMargin: 2
                                visible: revisionBox.undoable

                                AppButton {
                                    objectName: "undoRevisionButton"
                                    compact: true
                                    text: qsTr("撤销")
                                    onClicked: root.undoRequested()
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: qsTr("恢复修改前的值，并记下这次撤销")
                                    color: Theme.textSecondary
                                    font.pixelSize: Theme.fs(11)
                                    wrapMode: Text.WordWrap
                                }
                            }
                        }
                    }
                }

                InsetBox {
                    Layout.fillWidth: true
                    visible: root.revisions.length === 0 && root.revisionsState === "ready"
                    implicitHeight: 44

                    Text {
                        objectName: "noRevisionsText"
                        anchors.centerIn: parent
                        text: qsTr("尚无修改记录。")
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fs(12)
                    }
                }

                InsetBox {
                    objectName: "revisionsReadFailed"
                    Layout.fillWidth: true
                    visible: root.revisionsState === "error"
                    implicitHeight: revisionsFailedRow.implicitHeight + 20

                    RowLayout {
                        id: revisionsFailedRow
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: 12
                        anchors.rightMargin: 10
                        spacing: 8

                        Text {
                            Layout.fillWidth: true
                            text: qsTr("修改记录暂时读不出来。")
                            textFormat: Text.PlainText
                            color: Theme.textSecondary
                            font.pixelSize: Theme.fs(12)
                            wrapMode: Text.WordWrap
                        }

                        AppButton {
                            objectName: "retryRevisionsButton"
                            compact: true
                            text: qsTr("重试")
                            onClicked: root.revisionsRetryRequested()
                        }
                    }
                }

                Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: root.showRawTokens
                          ? qsTr("修订记录只增不改；撤销同样作为一条新修订写入。")
                          : qsTr("修改记录只增不改；撤销也会作为一次新的修改记下来。")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(11)
                    wrapMode: Text.WordWrap
                }
            }
        }
    }
}
