pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls 6.8
import QtQuick.Layouts
import MentorRecorder 1.0
import "../components/Lucide.js" as Lucide

// First-run onboarding: the historical 导随 baseline and the achievement goal.
MotionDialog {
    id: dialog

    property int goalCount: 2000
    property int baselineCount: 0
    /// The completions this software recorded that count towards the goal: the
    /// Collector's achievement_progress less its baseline. They are added on top of
    /// any baseline (B3-1), and the game's own total already holds them.
    property int recordedCount: 0
    /// True once goalCount / baselineCount are what the Collector stores, read on
    /// the current connection. Until then they are defaults and nothing may be
    /// saved: even 从 0 开始 would overwrite a stored goal (audit 2026-10-03, CS7-D3).
    property bool settingsLoaded: false
    /// Opened again from 设置 · 目标 rather than by a first run: the guide can
    /// then be left with 取消 or Esc without changing anything (review OL-1).
    property bool reopened: false
    /// Its own save is out. The guide ends only on that save's answer: a refusal
    /// leaves it open with what was typed, and only an accepted save closes it and
    /// completes the first run (audit 2026-10-03, DT6-X1). Main.qml takes the answer.
    property bool saving: false
    /// A baseline save is out, whoever sent it. The guide does not send beside one,
    /// so the answer it waits for cannot be another's.
    property bool busy: false
    /// The guide sent a save since it was opened. An accepted save closes it, so
    /// while it is still open and not saving, that save was refused.
    property bool saveSent: false
    /// The save out was sent by 从 0 开始 rather than 保存并开始: only that button shows it as busy.
    property bool skipping: false

    // The goal goes out with the answer; goalCount stays bound to the goal in
    // force, so the next opening offers that one.
    signal saved(int baseline, int goal, string reason)
    signal skipped(int goal, string reason)

    modal: true
    // Qt Basic's backdrop in eorzea, workbench's .dialog-backdrop in classic.
    Overlay.modal: Rectangle { color: Theme.modalScrim(dialog.palette.shadow) }
    width: 520
    padding: 20
    // While its save is out it cannot be dismissed, so the answer lands on it.
    closePolicy: reopened && !saving ? Popup.CloseOnEscape : Popup.NoAutoClose

    background: DialogFrame { opaque: true }

    property string baselineText: String(baselineCount)
    property string goalText: String(goalCount)
    property string errorText: ""
    // A settings save may finish while the reopened guide is being filled in.
    // Keep the answer being typed and still accept the other stored value.
    property bool baselineEdited: false
    property bool goalEdited: false

    function clearEdits() {
        baselineEdited = false
        goalEdited = false
    }

    // Parsed the way 保存并开始 parses it, so the line below describes what is sent:
    // a whole number of at least 0, else -1. An empty field is no number, and is
    // not saved as 0 (从 0 开始 is there for that). 设置 › 成就 reads its fields the same way.
    readonly property int typedBaseline: Theme.wholeCount(baselineText, 0)
    // The progress the typed baseline gives (B3-1): every completion this software
    // recorded is added on top of it, whenever it ended. Shown once there are such
    // records - a guide opened late - because the game's own total already holds
    // them: typed in as the baseline they would count twice. Until the field holds
    // a number the stored baseline stands.
    readonly property int previewBaseline: typedBaseline >= 0 ? typedBaseline : baselineCount
    readonly property string previewText: recordedCount <= 0 ? ""
        : qsTr("当前进度为 %2 + %1 = %3。按游戏内成就总数填写时，请先减去已计入的 %1 次，避免重复计算。")
              .arg(recordedCount, previewBaseline, previewBaseline + recordedCount)

    // The guide follows the current profile even while a modal popup is open.
    readonly property string owner: {
        Theme.trackBindingDependency(Runtime.app.dashboard)
        const region = Runtime.app.baselineRegion
        return Runtime.app.recovery.databaseKey + "/" + region + "/"
            + String(Runtime.app.achievementForRegion(region).profile_id || 0)
    }
    onOwnerChanged: {
        if (!visible)
            return
        // The dashboard bindings can update in any order. Read the pair from
        // the controller together and discard only the previous owner's draft.
        baselineText = String(Runtime.app.baselineCount)
        goalText = String(Runtime.app.goalCount)
        errorText = ""
        clearEdits()
    }

    function openDialog(fromSettings) {
        reopened = fromSettings === true
        clearEdits()
        saving = false
        saveSent = false
        baselineText = String(baselineCount)
        goalText = String(goalCount)
        errorText = ""
        open()
    }

    // Called just before a save goes out. The values stay as sent until the
    // answer: a refusal is shown beside them, and stored values read meanwhile do
    // not replace them.
    function beginSave() {
        errorText = ""
        baselineEdited = true
        goalEdited = true
        saving = true
        saveSent = true
    }

    // The stored settings may arrive after the guide opened (a first run opens it
    // at start-up): each untouched field takes its own value.
    function refill() {
        if (!baselineEdited)
            baselineText = String(baselineCount)
        if (!goalEdited)
            goalText = String(goalCount)
    }
    onBaselineCountChanged: refill()
    onGoalCountChanged: refill()
    onSettingsLoadedChanged: refill()

    component Note: Text {
        Layout.fillWidth: true
        textFormat: Text.PlainText
        color: Theme.textSecondary
        font.family: Theme.bodyFamily
        renderType: Theme.bodyRenderType
        font.pixelSize: Theme.fs(13)
        wrapMode: Text.Wrap
        lineHeight: 1.2
    }

    component CountField: StyledTextField {
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        implicitHeight: 46
        font.pixelSize: Theme.fs(22)
        font.bold: true
        enabled: dialog.settingsLoaded && !dialog.saving
        inputMethodHints: Qt.ImhDigitsOnly
    }

    contentItem: ColumnLayout {
        spacing: 14

        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            GuideIcon { iconName: "target"; iconObjectName: "baselineGuideIcon" }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                HeadingLabel {
                    Layout.fillWidth: true
                    text: qsTr("开始记录前，你已完成多少次导随？")
                    font.pixelSize: Theme.fs(18)
                    wrapMode: Text.Wrap
                }
                Note {
                    text: dialog.reopened ? qsTr("起始次数") : qsTr("首次启动 · 1 / 1")
                    font.pixelSize: Theme.fs(12)
                }
            }
        }

        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.border }

        Note {
            text: qsTr("按区服填写使用本软件前已完成的导随次数。已有数据可保留或调整。")
        }

        GridLayout {
            Layout.fillWidth: true
            columns: 2
            uniformCellWidths: true
            columnSpacing: 12
            rowSpacing: 6

            FieldLabel {
                Layout.columnSpan: 2
                text: qsTranslate("RecordRegionSelector", "记录区服")
                font.pixelSize: Theme.fs(13)
            }
            RecordRegionSelector {
                objectName: "baselineRegionSelector"
                Layout.columnSpan: 2
                Layout.fillWidth: true
                Layout.bottomMargin: 6
                includeAll: false
                selection: Runtime.app.baselineRegion
                enabled: !dialog.saving && !dialog.busy
                onRegionPicked: function(region) {
                    dialog.clearEdits()
                    Runtime.app.baselineRegion = region
                    dialog.refill()
                }
            }

            FieldLabel { id: countLabel; text: qsTr("起始次数"); font.pixelSize: Theme.fs(13) }
            FieldLabel { id: goalLabel; text: qsTr("目标"); font.pixelSize: Theme.fs(13) }

            CountField {
                objectName: "baselineCountField"
                Accessible.name: countLabel.text
                text: dialog.baselineText
                placeholderText: qsTr("例如 1374")
                validator: IntValidator { bottom: 0; top: 999999 }
                onTextChanged: {
                    dialog.baselineText = text
                    dialog.errorText = ""
                }
                onTextEdited: dialog.baselineEdited = true
            }

            CountField {
                objectName: "baselineGoalField"
                Accessible.name: goalLabel.text
                text: dialog.goalText
                validator: IntValidator { bottom: 1; top: 999999 }
                onTextChanged: {
                    dialog.goalText = text
                    dialog.errorText = ""
                }
                onTextEdited: dialog.goalEdited = true
            }
        }

        // A read that failed says so, with 重试, instead of turning for good - as on the
        // overview and in 设置 › 成就 (audit 2026-12-06, K1-1; review RV-QML-1).
        RowLayout {
            Layout.fillWidth: true
            visible: !dialog.settingsLoaded
            spacing: 8

            Text {
                id: baselineWaitingLabel
                objectName: "baselineWaitingText"
                readonly property bool failed: Runtime.app.databaseIdentityReadFailed
                    || (Runtime.app.failedAchievementRegions || []).indexOf(Runtime.app.baselineRegion) >= 0
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: failed
                      ? qsTranslate("SettingsGoalTab", "暂时读不到已保存的目标和起始次数，读到之后才能修改和保存。")
                      : qsTr("正在读取已保存的目标和起始次数，读取完成后才能修改和保存。")
                color: failed ? Theme.orangeText : Theme.textSecondary
                font.pixelSize: Theme.fs(12)
                wrapMode: Text.WordWrap
                leftPadding: baselineWaitingMark.visible ? baselineWaitingMark.width + 6 : 0
                BusyMark {
                    id: baselineWaitingMark
                    visible: !baselineWaitingLabel.failed
                    y: Math.round((baselineWaitingLabel.font.pixelSize * 1.35 - height) / 2)
                }
            }

            GuideButton {
                objectName: "baselineRetryButton"
                visible: baselineWaitingLabel.failed
                text: qsTranslate("SettingsGoalTab", "重试")
                busy: Runtime.app.dashboardRetrying === true
                enabled: !busy
                onClicked: Runtime.app.retryDashboard()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: explanation.implicitHeight + 24
            radius: Theme.radiusM
            color: Theme.accentMuted

            RowLayout {
                id: explanation
                anchors.fill: parent
                anchors.margins: 12
                spacing: 10
                Image {
                    Layout.alignment: Qt.AlignTop
                    Layout.topMargin: 2
                    Layout.preferredWidth: 16
                    Layout.preferredHeight: 16
                    sourceSize: Qt.size(32, 32)
                    source: Lucide.source("info", Theme.accentStrong)
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 5
                    Note {
                        text: qsTr("总进度 = 起始次数 + 软件中计入进度的通关次数")
                        color: Theme.textPrimary
                        font.weight: Font.DemiBold
                    }
                    Note {
                        objectName: "baselinePreviewText"
                        visible: dialog.settingsLoaded && text.length > 0
                        text: dialog.previewText
                        color: Theme.textPrimary
                    }
                    Note {
                        text: qsTr("旧记录若已计入起始次数，导入时确认后会自动扣减。")
                    }
                }
            }
        }

        Text {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            text: dialog.errorText
            visible: text.length > 0
            color: Theme.red
            font.pixelSize: Theme.fs(12)
            wrapMode: Text.WordWrap
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            GuideButton {
                objectName: "baselineSkipButton"
                text: qsTr("从 0 开始")
                enabled: dialog.settingsLoaded && !dialog.saving && !dialog.busy
                busy: dialog.saving && dialog.skipping
                // The goal shown, not the one stored: it may have been changed
                // here (audit 2026-10-03, DT6-X2).
                onClicked: {
                    const goal = Theme.wholeCount(dialog.goalText, 1)
                    if (goal < 0) {
                        dialog.errorText = qsTr("目标值必须是大于 0 的整数。")
                        return
                    }
                    dialog.skipping = true
                    dialog.beginSave()
                    dialog.skipped(goal,
                                   dialog.reopened ? QT_TRANSLATE_NOOP("SystemReason", "在设置中改为从 0 开始")
                                                   : QT_TRANSLATE_NOOP("SystemReason", "首次启动未填写起始次数"))
                }
            }

            Item {
                Layout.fillWidth: true
            }

            // A first run has to be answered, but not with values never read:
            // while they are missing - a Collector that never answers included -
            // the guide can be left for later and comes back on the next start.
            // So it can once a save was refused: a Collector that keeps refusing
            // would otherwise leave a modal window with no way out (review V4-2).
            GuideButton {
                objectName: "baselineCancelButton"
                visible: dialog.reopened || !dialog.settingsLoaded
                         || (dialog.saveSent && !dialog.saving)
                enabled: !dialog.saving
                text: dialog.reopened ? qsTr("取消") : qsTr("稍后填写")
                onClicked: dialog.close()
            }

            GuideButton {
                objectName: "baselineSaveButton"
                variant: "primary"
                iconName: "arrow-right"
                iconAfterText: true
                enabled: dialog.settingsLoaded && !dialog.saving && !dialog.busy
                // No 「…」 on a button: the turning ring says it is saving.
                text: qsTr("保存并开始")
                busy: dialog.saving && !dialog.skipping
                onClicked: {
                    const parsed = dialog.typedBaseline
                    const goal = Theme.wholeCount(dialog.goalText, 1)
                    if (parsed < 0) {
                        dialog.errorText = qsTr("起始次数必须是大于等于 0 的整数。")
                        return
                    }
                    if (goal < 0) {
                        dialog.errorText = qsTr("目标值必须是大于 0 的整数。")
                        return
                    }
                    dialog.skipping = false
                    dialog.beginSave()
                    dialog.saved(parsed, goal,
                                 dialog.reopened ? QT_TRANSLATE_NOOP("SystemReason", "在设置中重新填写起始次数")
                                                 : QT_TRANSLATE_NOOP("SystemReason", "首次启动填写起始次数"))
                }
            }
        }
    }
}
