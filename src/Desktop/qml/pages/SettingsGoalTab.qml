import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0

// 设置 · 成就: 目标值、安装前已完成次数（基数）与修改原因；有多个角色时按角色分别保存。
ColumnLayout {
    id: tab

    signal openBaselineRequested()

    Layout.fillWidth: true
    spacing: 16

    property string baselineText: String(Runtime.app.baselineCount)
    property string goalText: String(Runtime.app.goalCount)
    property string baselineReasonText: ""
    property string baselineErrorText: ""
    // Set as soon as the user types, and kept while this card's save is out and after a
    // refusal: a dashboard refresh never overwrites a half-finished or refused edit. Only an
    // accepted save lets the stored figures back in, as in the first-run guide
    // (BaselineDialog.beginSave; review 2026-12-14, #30).
    property bool achievementEdited: false
    // The first-run guide uses the same operation and shows its own refusals.
    // Neither form sends beside a pending baseline save.
    property bool cardSaving: false
    // Until the stored goal and baseline have been read on this connection the
    // fields hold defaults; saving them would overwrite the stored baseline
    // (audit 2026-10-03, CS7-D3), so they can be neither edited nor saved.
    // A dashboard reply can arrive before GetStatus verifies which database it came from.
    readonly property bool settingsLoaded: Runtime.app.achievementSettingsLoaded
        && Runtime.app.backendConnected && Runtime.app.recovery.identityVerified
    readonly property bool canEditAchievement: tab.settingsLoaded && !tab.cardSaving
    readonly property bool canSaveAchievement: tab.canEditAchievement && !Runtime.app.baselineSaving
    readonly property bool canChangeCharacter: tab.settingsLoaded && !Runtime.app.characterProfileSaving

    // The Collector's achievement_progress, and the part of it this software
    // recorded. Not completed_count: a COMPLETED run that does not count towards
    // the goal is in that total only (review OK-1).
    readonly property var regionalAchievement: {
        Theme.trackBindingDependency(Runtime.app.dashboard)
        // Another character's own progress, when that is whose numbers are being edited.
        return Runtime.app.baselineProfileId !== 0 && tab.editedCharacterId === Runtime.app.baselineProfileId
            ? tab.editedCharacter
            : Runtime.app.achievementForRegion(Runtime.app.baselineRegion)
    }
    readonly property int progressCount: regionalAchievement.achievement_progress !== undefined
        ? Number(regionalAchievement.achievement_progress) : Runtime.app.baselineCount
    readonly property int recordedCount: Math.max(0, tab.progressCount - Runtime.app.baselineCount)
    // The baseline field read the way 保存 reads it: a whole number of at least 0,
    // else -1. An empty field is no number, and is not saved as 0.
    readonly property int typedBaseline: Theme.wholeCount(tab.baselineText, 0)
    // The formula previews what 保存 would give (B3-1): the baseline is what was
    // completed before installing, and every completion this software recorded is
    // added on top. Until the field holds a number the stored figures stand.
    readonly property int previewBaseline: tab.typedBaseline >= 0 ? tab.typedBaseline : Runtime.app.baselineCount

    // ---------------------------------------------------------------- 角色 --
    // A region holds one character profile until the player adds another; the
    // character row then also picks whose goal and starting count the fields
    // below edit. Runtime.app.baselineProfileId is 0 while that is the region's
    // current character.
    readonly property CharacterNames characterNames: CharacterNames {}
    readonly property var regionCharacters: {
        Theme.trackBindingDependency(Runtime.app.characterProfiles)
        return Runtime.app.characterProfilesForRegion(Runtime.app.baselineRegion)
    }
    readonly property bool severalCharacters: tab.regionCharacters.length > 1
    readonly property var currentCharacter: {
        for (const profile of tab.regionCharacters)
            if (profile.is_current) return profile
        return ({})
    }
    readonly property var editedCharacter: {
        if (Runtime.app.baselineProfileId === 0)
            return tab.currentCharacter
        for (const profile of tab.regionCharacters)
            if (Number(profile.profile_id) === Runtime.app.baselineProfileId) return profile
        return tab.currentCharacter
    }
    readonly property int editedCharacterId: Number(tab.editedCharacter.profile_id || 0)
    // ------------------------------------------------------------ 自动识别 --
    // The switch itself is in 设置 › 通用.
    readonly property int boundIdentityCount: Number(tab.editedCharacter.identity_count || 0)
    readonly property int ignoredIdentityCount: {
        Theme.trackBindingDependency(Runtime.app.characterIdentities)
        return Runtime.app.ignoredCharacterIdentityCount(Runtime.app.baselineRegion)
    }
    function forgetEditedCharacterIdentities() {
        if (!tab.canChangeCharacter) return
        tab.characterErrorText = ""
        tab.ownCharacterRequests += 1
        tab.characterAction = "forget"
        Runtime.app.forgetCharacterIdentities(tab.editedCharacterId)
    }
    function askAgainAboutIgnoredCharacters() {
        if (!tab.canChangeCharacter) return
        tab.characterErrorText = ""
        tab.ownCharacterRequests += 1
        tab.characterAction = "ask_again"
        Runtime.app.askAgainAboutCharacterIdentities(Runtime.app.baselineRegion)
    }
    function ownsCharacterAction(action) {
        return action === "select" || action === "delete" || action === "forget" || action === "ask_again"
    }
    readonly property bool editingCurrentCharacter: tab.editedCharacter.is_current === true
    property string characterErrorText: ""
    // 删除 asks once more on the button itself before it is sent.
    property bool deleteArmed: false
    // This tab's own 设为当前角色 / 删除 still unanswered. The overview card switches through the
    // same request and tells its own refusals.
    property int ownCharacterRequests: 0
    // The button of this tab that sent the last of those requests ("select", "delete",
    // "forget", "ask_again"): only it turns while Runtime.app.characterProfileSaving.
    property string characterAction: ""
    function characterBusy(action) {
        return Runtime.app.characterProfileSaving && tab.ownCharacterRequests > 0
               && tab.characterAction === action
    }
    function selectEditedCharacter() {
        if (!tab.canChangeCharacter) return
        tab.characterErrorText = ""
        tab.ownCharacterRequests += 1
        tab.characterAction = "select"
        Runtime.app.selectCharacterProfile(tab.editedCharacterId)
    }
    function refillAchievement() {
        tab.baselineText = String(Runtime.app.baselineCount)
        tab.goalText = String(Runtime.app.goalCount)
        // Refilling a focused field can mark it edited.
        tab.achievementEdited = false
    }

    function resetAchievement() {
        tab.baselineErrorText = ""
        tab.baselineReasonText = ""
        tab.refillAchievement()
    }

    function resetCharacterDraft() {
        tab.resetAchievement()
        tab.deleteArmed = false
        tab.characterErrorText = ""
    }

    // Following the current character keeps baselineProfileId at 0 even
    // when a login or an overview switch changes the owner of the draft.
    onEditedCharacterIdChanged: tab.resetCharacterDraft()

    Connections {
        target: Runtime.app.recovery
        // Profile numbers can coincide across databases. A reconnect to the
        // same database does not emit this signal and keeps the unsaved draft.
        function onScopeChanging() {
            tab.resetCharacterDraft()
            tab.cardSaving = false
            tab.ownCharacterRequests = 0
            tab.characterAction = ""
            characterDialog.waiting = false
            characterDialog.close()
        }
    }

    function pickCharacter(profileId) {
        tab.achievementEdited = false
        tab.baselineErrorText = ""
        const current = Number(tab.currentCharacter.profile_id || 0)
        Runtime.app.baselineProfileId = profileId === current ? 0 : profileId
    }

    function deleteEditedCharacter() {
        if (!tab.canChangeCharacter) return
        if (!tab.deleteArmed) {
            tab.deleteArmed = true
            return
        }
        tab.deleteArmed = false
        tab.characterErrorText = ""
        tab.ownCharacterRequests += 1
        tab.characterAction = "delete"
        Runtime.app.deleteCharacterProfile(tab.editedCharacterId)
    }

    Connections {
        target: Runtime.app
        // The dialog shows its own refusals; switching and deleting answer here.
        function onCharacterProfileFailed(action, code, message) {
            if (!tab.ownsCharacterAction(action) || tab.ownCharacterRequests === 0)
                return
            tab.ownCharacterRequests -= 1
            tab.characterErrorText = Runtime.app.errorText(message, code)
        }
        function onCharacterProfileSaved(profileId, action) {
            if (tab.ownsCharacterAction(action) && tab.ownCharacterRequests > 0)
                tab.ownCharacterRequests -= 1
            tab.characterErrorText = ""
        }
        function onBaselineProfileIdChanged() { tab.resetAchievement() }
    }

    // Held by an object of its own, as SettingsSpeechTab holds its dialog: the tab is a
    // layout, and a dialog is not one of its rows.
    QtObject {
        readonly property CharacterProfileDialog dialog: CharacterProfileDialog {
            id: characterDialog
            submissionEnabled: tab.settingsLoaded
            parent: Overlay.overlay
            anchors.centerIn: parent
            // A character just added here is the one to look at next. One registered from the
            // overview is not: picking it would drop numbers typed on this tab and not yet saved.
            onSaved: function(profileId, action) {
                if (action === "create")
                    tab.pickCharacter(profileId)
            }
        }
    }

    // 总览成就卡片上的「修改」把光标放进基数输入框，已有的数字被选中，直接输入即替换。
    // 已保存的目标与基数还没读到时输入框不可用，读到后再放进去。
    property bool baselineFocusPending: false

    function focusBaselineField() {
        if (!tab.settingsLoaded) {
            tab.baselineFocusPending = true
            return
        }
        tab.baselineFocusPending = false
        baselineField.forceActiveFocus(Qt.OtherFocusReason)
        baselineField.selectAll()
    }

    onSettingsLoadedChanged: {
        if (!tab.settingsLoaded || !tab.baselineFocusPending)
            return
        // Only while the tab is still on screen; called later, because the field
        // takes the stored figure and becomes usable in the same change.
        if (tab.visible)
            Qt.callLater(tab.focusBaselineField)
        else
            tab.baselineFocusPending = false
    }

    Connections {
        target: Runtime.app
        function onDashboardChanged() {
            if (!tab.achievementEdited)
                tab.refillAchievement()
        }
        // A region picked anywhere - this tab, the dashboard card's 修改, the
        // first-run guide - drops the previous region's unsaved numbers: saved,
        // they would be written onto the new region (review K1-2).
        function onBaselineRegionChanged() { tab.resetAchievement() }
        // The Collector's own refusal (ERR_REASON_REQUIRED, ERR_BAD_REQUEST …)
        // of this card's save is shown next to the field, not only in a toast
        // that scrolls away.
        function onBaselineFailed(code, message) {
            if (!tab.cardSaving)
                return
            tab.cardSaving = false
            tab.baselineErrorText = Runtime.app.errorText(message, code)
        }
        function onBaselineSaved(goal, baseline) {
            if (!tab.cardSaving)
                return
            tab.cardSaving = false
            // Accepted: the read that follows brings the stored figures into the fields.
            tab.achievementEdited = false
        }
    }

    function submitAchievement() {
        if (!tab.canSaveAchievement) return
        const goal = Theme.wholeCount(tab.goalText, 1)
        const baseline = tab.typedBaseline
        if (goal < 0) {
            baselineErrorText = qsTr("「目标值」请填写大于 0 的整数。")
            return
        }
        if (baseline < 0) {
            baselineErrorText = qsTr("「起始次数」请填写 0 或正整数。")
            return
        }
        if (!baselineReasonText.trim()) {
            baselineErrorText = Runtime.app.errorText(qsTr("请填写「修改原因」后再点「保存」。"), "ERR_REASON_REQUIRED")
            return
        }
        baselineErrorText = ""
        // What is sent stays in the fields until the answer (onBaselineSaved, onBaselineFailed).
        achievementEdited = true
        // Marked before the request: a refusal can arrive inside the call.
        cardSaving = true
        Runtime.app.updateAchievementBaseline(goal, baseline, Theme.storedReason(baselineReasonText))
    }

    SettingsPanel {
        objectName: "achievementSettingsCard"
        freeLayout: true
        kicker: qsTr("成就进度")
        SettingsRow {
            label: qsTr("成就区服")
            description: qsTr("各区服的目标、起始次数和累计进度分别保存。")
            RecordRegionSelector {
                fitOptions: true
                objectName: "achievementRegionSelector"
                Layout.preferredWidth: Math.max(170, implicitWidth)
                includeAll: false
                selection: Runtime.app.baselineRegion
                enabled: !Runtime.app.baselineSaving
                onRegionPicked: function(region) {
                    tab.achievementEdited = false
                    tab.baselineErrorText = ""
                    Runtime.app.baselineRegion = region
                }
            }
        }

        SettingsRow {
            objectName: "achievementCharacterRow"
            label: qsTr("角色")
            description: tab.severalCharacters
                ? qsTr("每个角色的目标、起始次数和进度分别保存。下面修改的是所选角色。")
                : qsTr("有多个角色时，可以为每个角色分别保存目标和进度。")
            controlSpacing: 8
            CharacterSelector {
                objectName: "achievementCharacterSelector"
                Layout.preferredWidth: Math.min(290, Math.max(170, implicitWidth))
                visible: tab.severalCharacters
                region: Runtime.app.baselineRegion
                selection: tab.editedCharacterId
                enabled: !Runtime.app.baselineSaving && !Runtime.app.characterProfileSaving
                onProfilePicked: function(profileId) { tab.pickCharacter(profileId) }
            }
            AppButton {
                objectName: "addCharacterButton"
                text: qsTr("添加角色")
                enabled: tab.canChangeCharacter
                onClicked: characterDialog.openToAdd(Runtime.app.baselineRegion)
            }
        }

        SettingsRow {
            objectName: "achievementCharacterActions"
            visible: tab.editedCharacterId > 0
            label: tab.characterNames.label(tab.editedCharacter)
            description: !tab.severalCharacters ? "" : tab.editingCurrentCharacter
                ? qsTr("新记录现在记在这个角色名下。换角色上线前，把要用的角色设为当前。")
                : qsTr("新记录现在记在「%1」名下。").arg(tab.characterNames.label(tab.currentCharacter))
            controlSpacing: 8
            AppButton {
                objectName: "selectCharacterButton"
                visible: tab.severalCharacters && !tab.editingCurrentCharacter
                text: qsTr("设为当前角色")
                variant: "primary"
                busy: tab.characterBusy("select")
                enabled: tab.canChangeCharacter
                onClicked: tab.selectEditedCharacter()
            }
            AppButton {
                objectName: "renameCharacterButton"
                text: qsTr("改名")
                enabled: tab.canChangeCharacter
                onClicked: characterDialog.openToRename(tab.editedCharacter)
            }
            AppButton {
                objectName: "deleteCharacterButton"
                visible: tab.severalCharacters && !tab.editingCurrentCharacter
                text: tab.deleteArmed ? qsTr("确认删除") : qsTr("删除")
                busy: tab.characterBusy("delete")
                enabled: tab.canChangeCharacter
                onClicked: tab.deleteEditedCharacter()
            }
        }

        SettingsRow {
            objectName: "characterBindingRow"
            // "Not bound yet" promises a binding to come, which only a region that tells its
            // characters apart by itself can keep (audit 2026-11-19, K1-2). A binding that
            // exists is always shown, so it can be released.
            visible: tab.editedCharacter.identity_count !== undefined
                     && (tab.boundIdentityCount > 0
                         || Runtime.app.characterIdentification(String(tab.editedCharacter.region || "")) === "AUTOMATIC")
            label: qsTr("已识别的游戏角色")
            description: tab.boundIdentityCount === 0 ? qsTr("尚未绑定游戏角色。")
                : qsTr("软件已经认出 %1 个游戏角色是「%2」。认错了可以解除，下次登录时会在总览重新询问；已有的记录不变。")
                .arg(tab.boundIdentityCount, tab.characterNames.label(tab.editedCharacter))
            AppButton {
                objectName: "forgetIdentitiesButton"
                visible: tab.boundIdentityCount > 0
                text: qsTr("解除")
                busy: tab.characterBusy("forget")
                enabled: tab.canChangeCharacter
                onClicked: tab.forgetEditedCharacterIdentities()
            }
        }

        SettingsRow {
            objectName: "ignoredCharactersRow"
            visible: tab.ignoredIdentityCount > 0
            label: qsTr("不统计的角色")
            description: qsTr("有 %1 个角色被设为不统计，它们的记录不计入任何角色的进度。").arg(tab.ignoredIdentityCount)
            AppButton {
                objectName: "askAgainButton"
                text: qsTr("重新询问")
                busy: tab.characterBusy("ask_again")
                enabled: tab.canChangeCharacter
                onClicked: tab.askAgainAboutIgnoredCharacters()
            }
        }

        Text {
            objectName: "characterErrorText"
            Layout.fillWidth: true
            visible: tab.characterErrorText.length > 0
            text: tab.characterErrorText
            textFormat: Text.PlainText
            color: Theme.red
            font.pixelSize: Theme.fs(12)
            wrapMode: Text.WordWrap
        }

        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: 12
            rowSpacing: 4

            FieldLabel {
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                text: qsTr("目标值")
            }
            FieldLabel {
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                text: qsTr("起始次数")
            }

            StyledTextField {
                objectName: "goalField"
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                // Not while this card's save is out: typed then, the figures would be overwritten by
                // the read that follows an accepted save. The first-run guide waits the same way.
                enabled: tab.canEditAchievement
                text: tab.goalText
                inputMethodHints: Qt.ImhDigitsOnly
                validator: IntValidator { bottom: 1; top: 999999 }
                onTextChanged: {
                    tab.goalText = text
                    if (activeFocus)
                        tab.achievementEdited = true
                }
            }

            StyledTextField {
                id: baselineField

                objectName: "baselineField"
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                enabled: tab.canEditAchievement
                text: tab.baselineText
                inputMethodHints: Qt.ImhDigitsOnly
                validator: IntValidator { bottom: 0; top: 999999 }
                onTextChanged: {
                    tab.baselineText = text
                    if (activeFocus)
                        tab.achievementEdited = true
                }
            }
        }

        // A read that failed says so, with 重试, instead of turning for good (audit
        // 2026-12-06, K1-1); 重试 reads the overview and asks for the region again.
        RowLayout {
            Layout.fillWidth: true
            visible: !tab.settingsLoaded
            spacing: 8

            Text {
                id: achievementSettingsWaiting
                objectName: "achievementSettingsWaiting"
                readonly property bool failed: Runtime.app.databaseIdentityReadFailed
                    || (Runtime.app.failedAchievementRegions || []).indexOf(Runtime.app.baselineRegion) >= 0
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: failed ? qsTr("暂时读不到已保存的目标和起始次数，读到之后才能修改和保存。")
                             : qsTr("正在读取已保存的目标和起始次数，读取完成后才能修改和保存。")
                color: failed ? Theme.orangeText : Theme.textSecondary
                font.pixelSize: Theme.fs(12)
                wrapMode: Text.WordWrap
                leftPadding: achievementSettingsBusy.visible ? achievementSettingsBusy.width + 6 : 0
                BusyMark {
                    id: achievementSettingsBusy
                    visible: !achievementSettingsWaiting.failed
                    y: Math.round((achievementSettingsWaiting.font.pixelSize * 1.35 - height) / 2)
                }
            }

            AppButton {
                objectName: "achievementSettingsRetry"
                visible: achievementSettingsWaiting.failed
                text: qsTr("重试")
                // Turns until the read it started is answered (review RV-QML-5).
                busy: Runtime.app.dashboardRetrying === true
                enabled: !busy
                onClicked: Runtime.app.retryDashboard()
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 4
            // The Collector rejects a baseline change without a reason
            // (ERR_REASON_REQUIRED), so the field stays.
            FieldLabel { text: qsTr("修改原因") }
            StyledTextField {
                objectName: "baselineReasonField"
                Layout.fillWidth: true
                enabled: tab.canEditAchievement
                // Stored in its source text when left as it was (Theme.storedReason).
                exampleText: qsTranslate("SystemReason", "调整开始记录前已完成的导随次数")
                placeholderText: qsTr("例如：调整开始记录前已完成的导随次数") + exampleHint
                text: tab.baselineReasonText
                onTextChanged: tab.baselineReasonText = text
            }
        }

        // 进度 = 基数 + 软件记录 (the inset formula of the prototype).
        InsetBox {
            objectName: "progressFormula"
            Layout.fillWidth: true
            implicitHeight: formulaRow.implicitHeight + 24

            RowLayout {
                id: formulaRow

                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 14
                anchors.rightMargin: 14
                spacing: 16

                // Quieter by colour in the gilded styles, never faded: text at rest keeps
                // full opacity (ui-design §6.4; audit 2026-12-06, S3-1 / K1-4).
                Text {
                    objectName: "progressFormulaCaption"
                    text: qsTr("进度 = 起始次数 + 软件记录")
                    color: Theme.eorzea ? Theme.textMuted : Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                }
                // Each figure rolls on its own and the operators stay still: one
                // RollingNumber over the whole formula rolled 「+」 and 「=」 too
                // whenever a figure gained or lost a digit (audit 2026-12-02, K1-1).
                Row {
                    id: formulaFigures
                    objectName: "progressFormulaFigures"
                    readonly property string text: "%1 + %2 = %3".arg(tab.previewBaseline,
                                                                      tab.recordedCount,
                                                                      tab.previewBaseline + tab.recordedCount)
                    spacing: 0
                    Accessible.role: Accessible.StaticText
                    Accessible.name: formulaFigures.text

                    readonly property int figureWeight: Theme.eorzea ? Font.Bold : Font.DemiBold

                    RollingNumber {
                        objectName: "progressFormulaBaseline"
                        text: String(tab.previewBaseline)
                        color: Theme.gold2
                        font.family: Theme.numFamily
                        font.weight: formulaFigures.figureWeight
                        font.pixelSize: Theme.fs(18)
                        font.features: ({ "tnum": 1 })
                        Accessible.ignored: true
                    }
                    Text {
                        text: " + "
                        color: Theme.gold2
                        font.family: Theme.numFamily
                        font.weight: formulaFigures.figureWeight
                        font.pixelSize: Theme.fs(18)
                        Accessible.ignored: true
                    }
                    RollingNumber {
                        objectName: "progressFormulaRecorded"
                        text: String(tab.recordedCount)
                        color: Theme.gold2
                        font.family: Theme.numFamily
                        font.weight: formulaFigures.figureWeight
                        font.pixelSize: Theme.fs(18)
                        font.features: ({ "tnum": 1 })
                        Accessible.ignored: true
                    }
                    Text {
                        text: " = "
                        color: Theme.gold2
                        font.family: Theme.numFamily
                        font.weight: formulaFigures.figureWeight
                        font.pixelSize: Theme.fs(18)
                        Accessible.ignored: true
                    }
                    RollingNumber {
                        objectName: "progressFormulaTotal"
                        text: String(tab.previewBaseline + tab.recordedCount)
                        color: Theme.gold2
                        font.family: Theme.numFamily
                        font.weight: formulaFigures.figureWeight
                        font.pixelSize: Theme.fs(18)
                        font.features: ({ "tnum": 1 })
                        Accessible.ignored: true
                    }
                }
                Text {
                    objectName: "baselineExplanation"
                    Layout.fillWidth: true
                    text: qsTr("起始次数：开始用本软件记录前，已经完成的导随次数。可保留或调整，点「保存」后生效；导入时可扣除重复计数。")
                    color: Theme.eorzea ? Theme.textMuted : Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                    horizontalAlignment: Text.AlignRight
                    wrapMode: Text.WordWrap
                }
            }
        }

        Text {
            objectName: "baselineErrorText"
            Layout.fillWidth: true
            visible: tab.baselineErrorText.length > 0
            text: tab.baselineErrorText
            textFormat: Text.PlainText
            color: Theme.red
            font.pixelSize: Theme.fs(12)
            wrapMode: Text.WordWrap
        }

        RowLayout {
            Layout.fillWidth: true
            AppButton {
                text: qsTr("重新打开首次引导")
                // The guide asks about the region's current character and names nobody, so it
                // must not be left editing another one picked above.
                onClicked: {
                    Runtime.app.baselineProfileId = 0
                    tab.openBaselineRequested()
                }
            }
            Item { Layout.fillWidth: true }
            AppButton {
                objectName: "saveAchievementButton"
                text: qsTr("保存")
                variant: "primary"
                busy: tab.cardSaving
                enabled: tab.canSaveAchievement
                onClicked: tab.submitAchievement()
            }
        }
    }
}
