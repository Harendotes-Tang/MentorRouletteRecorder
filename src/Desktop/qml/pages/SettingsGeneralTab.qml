import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0

// 设置 · 通用: 语言 / 启动与托盘 / 记录 / 校准 / 更新 / 外观.
ColumnLayout {
    id: tab

    Layout.fillWidth: true
    spacing: 16

    // Guarded: the two settings arrive with the reflection feature.
    readonly property bool reflectPromptEnabled: (typeof Runtime.settings !== "undefined"
                                                  && Runtime.settings.reflectPrompt !== undefined)
                                                 ? Runtime.settings.reflectPrompt : true
    readonly property bool confirmPromptEnabled: (typeof Runtime.settings !== "undefined"
                                                  && Runtime.settings.confirmPrompt !== undefined)
                                                 ? Runtime.settings.confirmPrompt : true
    // The style on screen, not the persisted one: --mock-ui-style pins Theme
    // without touching desktop.ini, and the segment must agree with the skin.
    readonly property string uiStyleValue: Theme.uiStyle
    // The application's LanguageManager; a test scene without one shows no card.
    readonly property var lang: typeof Runtime.lang !== "undefined" ? Runtime.lang : null
    // A shell may supply the reveal callback; standalone test hosts need not.
    readonly property var themeRevealHost: tab.ApplicationWindow.window
    // 显示时区: needs the real settings and formatters; a test scene without them shows no row.
    readonly property bool displayTimeZoneAvailable: typeof Runtime.settings !== "undefined" && !!Runtime.settings
        && Runtime.settings.displayTimeZone !== undefined
        && typeof Runtime.fmt !== "undefined" && !!Runtime.fmt
        && typeof Runtime.fmt.displayTimeZoneOptions === "function"
    readonly property string displayTimeZoneValue: tab.displayTimeZoneAvailable ? Runtime.settings.displayTimeZone : ""
    // 跟随系统 first, then the curated zones by offset (Fmt.displayTimeZoneOptions); a zone
    // chosen outside that list (an edited settings file) is kept as a row of its own.
    readonly property var displayTimeZoneChoices: {
        if (!tab.displayTimeZoneAvailable)
            return []
        const choices = [{ value: "", text: qsTr("跟随系统（%1）").arg(Runtime.fmt.systemUtcOffset()) }]
            .concat(Runtime.fmt.displayTimeZoneOptions())
        const chosen = tab.displayTimeZoneValue
        if (chosen !== "" && !choices.some(function(choice) { return choice.value === chosen }))
            choices.push({ value: chosen, text: Runtime.fmt.localUtcOffset() + " · " + chosen })
        return choices
    }

    /// Switches the interface language; a shell that has the halo plays it from
    /// the option that was chosen.
    function switchLanguage(value) {
        if (!tab.lang || value === tab.lang.code)
            return
        const change = function() { tab.lang.setLanguage(value) }
        const shell = tab.themeRevealHost
        if (shell && typeof shell.revealLanguageChange === "function")
            shell.revealLanguageChange(change, languageChoices.activatedOption || languageChoices)
        else
            change()
    }

    function focusLanguageControl() {
        languageChoices.focusSelectedOption()
    }

    readonly property real regionSettingsY: regionSettingsCard.y

    function focusRegionControl() {
        captureRegionControl.forceActiveFocus(Qt.TabFocusReason)
    }

    // One place decides how an unsupported Collector reads, so a switch that can
    // do nothing never looks like one that can.
    function captureSettingDescription(text) {
        if (!Runtime.app.captureSettingsSupported)
            return qsTr("当前后台服务不支持这项设置，暂时无法修改。")
        return text
    }

    function networkSettingLabel(text, saving) {
        return saving ? qsTr("%1（正在保存…）").arg(text) : text
    }

    // What the 开机启动 switch can do here, said as it is: the account has one
    // login entry, which belongs to the installed copy, so a development build
    // never touches it; a test run keeps away from it; and an entry Windows did
    // not accept is reported instead of shown as working.
    function autostartDescription() {
        if (Runtime.settings.autostartRegistrationFailed)
            return qsTr("Windows 未接受对开机启动项的更改，可能被安全软件拦截。请在安全软件中允许后重新设置。")
        switch (Runtime.settings.autostartUnavailableReason) {
        case "":
            return qsTr("登录 Windows 后在后台自动启动，只显示托盘图标，不打开主窗口")
        case "development":
            return qsTr("开发构建不登记开机启动，以免替换已安装版本的开机启动项")
        case "harness":
            return qsTr("测试运行不修改开机启动")
        default:
            return qsTr("当前系统不支持开机启动")
        }
    }

    // ------------------------------------------------------------ 语言 --
    // The kicker keeps "Language" beside the translated word, so a player who
    // landed in a language they cannot read still finds the way back.
    SettingsPanel {
        objectName: "languageSettingsCard"
        visible: tab.lang !== null || tab.displayTimeZoneAvailable
        kicker: tab.lang && tab.lang.code === "en" ? "Language" : qsTr("语言") + " · Language"

        SettingsRow {
            visible: tab.lang !== null
            showDivider: tab.displayTimeZoneAvailable
            label: qsTr("界面语言")
            description: qsTr("界面文字和播报语音一起切换")

            SegmentedControl {
                id: languageChoices
                objectName: "uiLanguageSettingControl"
                Layout.preferredWidth: 340
                options: tab.lang ? tab.lang.languages.map(function(language) {
                    return {
                        value: language.code,
                        label: language.label,
                        family: tab.lang.displayFamily(language.code)
                    }
                }) : []
                currentValue: tab.lang ? tab.lang.code : ""
                onActivated: function(value) { tab.switchLanguage(value) }
            }
        }

        // 显示时区: the zone every record time is shown and typed in (DisplayTimeZone.h).
        SettingsRow {
            objectName: "displayTimeZoneRow"
            visible: tab.displayTimeZoneAvailable
            showDivider: false
            label: qsTr("显示时区")
            description: qsTr("记录的时间按哪个时区显示和填写。数据仍按统一时间保存，切换不会改动任何记录。")

            StyledComboBox {
                id: displayTimeZoneBox
                objectName: "displayTimeZoneBox"
                Layout.preferredWidth: 300
                // The row is put back by value below, whatever rebuilt the list.
                keepsRowAcrossLanguages: false
                textRole: "text"
                valueRole: "value"
                model: tab.displayTimeZoneChoices
                Accessible.name: qsTr("显示时区")

                function syncIndex() {
                    const choices = tab.displayTimeZoneChoices
                    let index = 0
                    for (let i = 0; i < choices.length; ++i) {
                        if (choices[i].value === tab.displayTimeZoneValue) {
                            index = i
                            break
                        }
                    }
                    if (currentIndex !== index)
                        currentIndex = index
                }
                onModelChanged: Qt.callLater(displayTimeZoneBox.syncIndex)
                Component.onCompleted: displayTimeZoneBox.syncIndex()
                onActivated: function(index) {
                    const choice = tab.displayTimeZoneChoices[index]
                    if (choice)
                        Runtime.settings.displayTimeZone = choice.value
                }
                Connections {
                    target: tab
                    function onDisplayTimeZoneValueChanged() { displayTimeZoneBox.syncIndex() }
                }
            }
        }

        // Only another zone than the system's is named: the times on screen then differ
        // from the taskbar clock, and this says why.
        Text {
            objectName: "displayTimeZoneHint"
            Layout.fillWidth: true
            Layout.bottomMargin: 4
            visible: tab.displayTimeZoneAvailable && tab.displayTimeZoneValue !== ""
            text: visible ? qsTr("当前按 %1 显示").arg(Runtime.fmt.localUtcOffset()) : ""
            textFormat: Text.PlainText
            color: Theme.textSecondary
            font.pixelSize: Theme.fs(11)
            wrapMode: Text.WordWrap
        }

        // The background service refused the zone, or never answered it
        // (DisplayTimeZoneSync::refused / unconfirmed): the days it works out itself
        // stay - or may stay - those of the zone it had, normally the computer's. Those
        // are the history calendar, the order of date-only records, the CSV date column
        // and, since a trend zone it cannot resolve falls back to its own instead of
        // failing the overview, the completion trend and 近 7 / 30 天 (audit 2026-12-06,
        // G2-1, K1-2). Choosing the same zone again sends nothing, so no such retry is
        // promised (re-review RD-2).
        Text {
            objectName: "displayTimeZoneRefusedHint"
            Layout.fillWidth: true
            Layout.bottomMargin: 4
            visible: tab.displayTimeZoneAvailable && Runtime.app.displayTimeZoneRefused === true
            text: Runtime.app.displayTimeZoneUnconfirmed === true
                  ? qsTr("暂时无法确认后台服务是否采用了这个时区：日历里哪些日子有记录、只知道日期的记录怎样排序、总览的完成趋势和近 7 天与近 30 天的次数，以及导出的 CSV 里的日期，可能仍按它原来使用的时区（通常是电脑的时区）计算。后台服务重新连接后会再发送一次。")
                  : qsTr("后台服务没有采用这个时区：日历里哪些日子有记录、只知道日期的记录怎样排序、总览的完成趋势和近 7 天与近 30 天的次数，以及导出的 CSV 里的日期，仍按它原来使用的时区（通常是电脑的时区）计算。")
            textFormat: Text.PlainText
            color: Theme.orangeText
            font.pixelSize: Theme.fs(11)
            wrapMode: Text.WordWrap
        }
    }

    // ------------------------------------------------------ 启动与托盘 --
    SettingsPanel {
        objectName: "generalSettingsCard"
        kicker: qsTr("启动与托盘")

        SettingToggleRow {
            objectName: "autostartToggle"
            label: qsTr("开机启动")
            description: tab.autostartDescription()
            toggleEnabled: Runtime.settings.autostartWritable
            // A copy that may not register shows the switch off, whatever its own settings file says.
            checked: Runtime.settings.autostartWritable && Runtime.settings.autostart
            onToggled: function(value) { Runtime.settings.autostart = value }
        }

        // Owned by the Collector, not by desktop.ini: the Collector watches for
        // the game and starts capturing. Maintainers only.
        SettingToggleRow {
            objectName: "followGameToggle"
            visible: Runtime.app.maintainerToolsVisible
            label: qsTr("随 FF14 自动开始捕获")
            description: tab.captureSettingDescription(
                qsTr("默认开启。检测到游戏启动后开始监听，游戏退出后停止。"
                     + "请先打开本软件，再登录游戏，才能正常自动记录。"))
            toggleEnabled: Runtime.app.captureSettingsSupported && Runtime.app.captureSettingsLoaded
            checked: !!Runtime.app.captureSettings.follow_game
            onToggled: function(value) {
                Runtime.app.updateCaptureSetting("follow_game", value)
            }
        }

        SettingToggleRow {
            showDivider: false
            label: qsTr("关闭时最小化到托盘")
            description: qsTr("关闭窗口后仍在后台运行；可从托盘菜单选择「显示主窗口」或「退出」")
            checked: Runtime.settings.minimizeToTray
            onToggled: function(value) { Runtime.settings.minimizeToTray = value }
        }
    }

    // -------------------------------------------------------- 游戏区服 --
    SettingsPanel {
        id: regionSettingsCard
        objectName: "captureRegionSettingsCard"
        kicker: qsTr("自动记录")

        SettingsRow {
            showDivider: captureSettingsErrorText.visible
            label: qsTr("游戏区服")
            description: tab.captureSettingDescription(
                qsTr("优先按游戏程序文件识别区服，其次看安装路径。\n"
                     + "路径也无法判断时可手动选择，保存后会重新检查。\n"
                     + "监听或采证期间不可修改。"))

            CaptureRegionSelector {
                id: captureRegionControl
                objectName: "captureRegionSettingControl"
                Layout.preferredWidth: 200
                interactionAllowed: !Runtime.app.validationActive && !Runtime.app.capturing && !Runtime.app.captureCommandBusy
            }
        }

        Text {
            id: captureSettingsErrorText
            objectName: "captureSettingsErrorText"
            Layout.fillWidth: true
            Layout.topMargin: 10
            Layout.bottomMargin: 4
            visible: Runtime.app.captureSettingsError.length > 0
            text: Runtime.app.captureSettingsError
            textFormat: Text.PlainText
            color: Theme.orangeText
            font.pixelSize: Theme.fs(11)
            wrapMode: Text.WordWrap
        }
    }

    // ------------------------------------------------------------ 记录 --
    SettingsPanel {
        kicker: qsTr("记录")

        SettingToggleRow {
            label: qsTr("结束后询问本次结果")
            description: qsTr("未收到通关结算就离开副本时，软件会询问本次结果。"
                              + "关闭后可在总览的「待处理」中确认。")
            checked: tab.confirmPromptEnabled
            onToggled: function(value) {
                if (typeof Runtime.settings !== "undefined" && Runtime.settings.confirmPrompt !== undefined)
                    Runtime.settings.confirmPrompt = value
            }
        }

        SettingToggleRow {
            label: qsTr("通关后提醒记笔记")
            description: qsTr("通关后按下方方式提醒；关闭提醒后仍可从历史记录补写。")
            checked: tab.reflectPromptEnabled
            onToggled: function(value) {
                if (typeof Runtime.settings !== "undefined" && Runtime.settings.reflectPrompt !== undefined)
                    Runtime.settings.reflectPrompt = value
            }
        }
        SettingsRow {
            showDivider: false
            label: qsTr("提醒方式")
            description: qsTr("独立小窗不抢键盘焦点；浮窗关闭时只保留待办。关闭提醒不会删除草稿。")
            StyledComboBox {
                objectName: "promptPresentationControl"
                Layout.preferredWidth: 230
                model: [qsTr("独立小窗"), qsTr("浮窗提示"), qsTr("仅保留待办")]
                currentIndex: Runtime.settings.promptPresentation === "floating" ? 1 : Runtime.settings.promptPresentation === "inbox" ? 2 : 0
                onActivated: Runtime.settings.promptPresentation = ["window", "floating", "inbox"][currentIndex]
            }
        }
    }

    // ------------------------------------------------------------ 校准 --
    // Not in the prototype: both switches are player-facing and belong where a
    // player looks.
    SettingsPanel {
        kicker: qsTr("校准")

        // 玩家可见：补丁日关闭该开关即等同整晚静默，故不属于维护者开关。
        SettingToggleRow {
            objectName: "autoCalibrationToggle"
            label: qsTr("游戏更新后自动校准")
            description: tab.captureSettingDescription(
                qsTr("游戏更新后，软件可能需要重新识别排本和进出副本。开启后照常完成随机任务，按提示核对即可。"
                     + "校准完成前暂时不能自动记录。关闭后，游戏更新时可能需要等待软件更新才能恢复自动记录。"))
            toggleEnabled: Runtime.app.captureSettingsSupported && Runtime.app.captureSettingsLoaded
            checked: !Runtime.app.captureSettingsLoaded
                     || Runtime.app.captureSettings.auto_calibration_enabled !== false
            onToggled: function(value) {
                Runtime.app.updateCaptureSetting("auto_calibration_enabled", value)
            }
        }

        // 玩家可见（docs/privacy-boundary.md §8.2）：默认开启的联网请求，开关须显见。
        // 另一类为在线语音（§8.3），默认关闭，仅在「播报」中选择在线语音后出现。
        // 玩家可见（docs/privacy-boundary.md，角色识别）：默认开启，只有一个角色的玩家也能在这里关闭。
        SettingToggleRow {
            objectName: "characterIdentificationToggle"
            label: qsTr("自动识别登录的角色")
            description: tab.captureSettingDescription(
                qsTr("默认开启，目前对国服和国际服有效。有多个角色时，登录游戏后软件会认出是哪个角色并自动切换；"
                     + "第一次见到的角色会在总览询问一次。软件不读取角色名，只在本机保存一个无法还原成角色信息的标记。"
                     + "关闭后改为在总览手动切换角色。"))
            toggleEnabled: Runtime.app.captureSettingsSupported && Runtime.app.captureSettingsLoaded
            checked: !Runtime.app.captureSettingsLoaded || Runtime.app.characterIdentificationEnabled
            onToggled: function(value) { Runtime.app.setCharacterIdentificationEnabled(value) }
        }

        SettingToggleRow {
            id: sharedCalibrationRow
            objectName: "sharedCalibrationToggle"
            readonly property bool saving: Runtime.app.pendingPrivacySettings.indexOf("shared_calibration_enabled") >= 0
            showDivider: false
            label: tab.networkSettingLabel(qsTr("游戏更新后获取其他玩家的共享校准"), sharedCalibrationRow.saving)
            description: tab.captureSettingDescription(
                qsTr("默认开启。自动校准开启时，软件会联网查找其他玩家分享的校准，检查可用后再使用。"
                     + "请求不含账号或设备身份信息，不会上传你的游戏数据。关闭后仍可手动导入校准码。"))
            toggleEnabled: Runtime.app.captureSettingsSupported && Runtime.app.captureSettingsLoaded
                           && !sharedCalibrationRow.saving
            checked: !Runtime.app.captureSettingsLoaded
                     || Runtime.app.captureSettings.shared_calibration_enabled !== false
            onToggled: function(value) {
                Runtime.app.updateCaptureSetting("shared_calibration_enabled", value)
            }
        }
    }

    // ------------------------------------------------------------ 更新 --
    // 玩家可见（docs/privacy-boundary.md §8.4、§8.6）：默认开启的联网请求，开关须显见。
    // 检查只提示；下载只在用户点「下载安装包」后由后台进程进行，安装只在用户再点
    // 「立即安装」后开始。判断在后台进程，界面只显示结论。
    SettingsPanel {
        kicker: qsTr("更新")

        SettingToggleRow {
            id: updateCheckRow
            objectName: "updateCheckToggle"
            readonly property bool saving: Runtime.app.pendingPrivacySettings.indexOf("update_check_enabled") >= 0
            // The row below it is always there now: the button lives in it.
            showDivider: true
            label: tab.networkSettingLabel(qsTr("检查新版本并提示"), updateCheckRow.saving)
            description: tab.captureSettingDescription(
                qsTr("默认开启，启动软件时及持续运行期间会定期检查更新，有新版本时在总览提示；关闭后「检查更新」也不可用，并会取消下载、删除已准备好的安装包。"
                     + "请求不含账号"
                     + "或设备身份信息。"
                     + "点「下载安装包」只下载安装包并校验，准备好后还需点「立即安装」启动安装。"
                     + "软件不会自行下载或安装新版本。"))
            toggleEnabled: Runtime.app.captureSettingsSupported && Runtime.app.captureSettingsLoaded
                           && !updateCheckRow.saving
            checked: !Runtime.app.captureSettingsLoaded
                     || Runtime.app.captureSettings.update_check_enabled !== false
            onToggled: function(value) {
                Runtime.app.updateCaptureSetting("update_check_enabled", value)
            }
        }

        // 最近一次检查的小字，右侧是用户主动触发的那一次检查。
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 10
            Layout.bottomMargin: 4
            spacing: 12

            Text {
                id: updateCheckStatusText

                objectName: "updateCheckStatusText"
                Layout.fillWidth: true
                visible: Runtime.app.update.available && Runtime.app.update.lastCheckedAtUtc.length > 0
                // 版本号只有采集器读到时才写出来，不在这里编一个「未知」。
                text: Runtime.app.update.latestVersion.length > 0
                      ? qsTr("最近检查：%1 · 最新适用版本 %2")
                        .arg(Runtime.fmt.localTime(Runtime.app.update.lastCheckedAtUtc),
                             Runtime.app.update.latestVersion)
                      : qsTr("最近检查：%1").arg(Runtime.fmt.localTime(Runtime.app.update.lastCheckedAtUtc))
                textFormat: Text.PlainText
                color: Theme.textMuted
                font.pixelSize: Theme.fs(11)
                wrapMode: Text.WordWrap
            }

            // 有新版本时，旁边另有一个不那么显眼的「查看更新说明」，打开发布页。
            AppButton {
                objectName: "updateReleaseNotesButton"
                Layout.fillWidth: false
                Layout.alignment: Qt.AlignVCenter
                visible: Runtime.app.update.updateAvailable
                compact: true
                variant: "ghost"
                text: qsTr("查看更新说明")
                onClicked: Runtime.app.update.openReleasePage()
            }

            // 一个位置，两种用途：没有可下载的新版本时是「检查更新」；有新版本时随
            // 下载的状态变成「下载安装包」「取消」「立即安装」或「重试」
            // （privacy-boundary.md §8.6）。不支持软件内下载的后台进程仍是「下载新版本」：
            // 把安装程序的地址交给系统浏览器，由浏览器下载。
            AppButton {
                objectName: "checkUpdateNowButton"
                readonly property bool downloadPlace: Runtime.app.update.downloadPhase.length > 0
                Layout.fillWidth: false
                Layout.alignment: Qt.AlignVCenter
                compact: true
                text: downloadPlace ? Runtime.app.update.downloadActionText : qsTr("检查更新")
                // As 检查更新: the arrows turn while the check is under way. The download
                // actions (下载安装包, 取消, 立即安装, 重试) keep a plain label; 立即安装 turns its ring
                // while it checks the installer once more.
                iconName: downloadPlace ? "" : "refresh-cw"
                iconSpinning: !downloadPlace && Runtime.app.update.checking
                busy: downloadPlace && Runtime.app.update.downloadPhase === "ready"
                      && Runtime.app.update.verifyingInstaller === true
                // 检查：开关关闭或正在检查时不可用（privacy-boundary.md §8.4）。
                // 下载：请求在途或正在校验时不可用。
                enabled: downloadPlace ? Runtime.app.update.downloadActionEnabled : Runtime.app.update.canCheck
                onClicked: {
                    if (downloadPlace)
                        Runtime.app.update.downloadAction()
                    else
                        Runtime.app.update.checkNow()
                }
            }
        }

        UpdateDownloadStatus {
            namePrefix: "settingsUpdate"
            Layout.fillWidth: true
            Layout.topMargin: 4
            Layout.bottomMargin: 6
        }

        // 维护者工具：重新下载已发布的最新正式版，即使它不比当前版本新。
        RowLayout {
            Layout.fillWidth: true
            Layout.bottomMargin: 4
            visible: Runtime.app.maintainerToolsVisible && Runtime.app.update.downloadSupported
            spacing: 12

            Text {
                Layout.fillWidth: true
                text: qsTr("下载最新正式版安装包，即使当前已是同一版本或更高版本。")
                color: Theme.textMuted
                font.pixelSize: Theme.fs(11)
                wrapMode: Text.WordWrap
            }

            AppButton {
                objectName: "reinstallLatestButton"
                Layout.fillWidth: false
                Layout.alignment: Qt.AlignVCenter
                compact: true
                variant: "ghost"
                text: qsTr("重新下载最新正式版")
                enabled: Runtime.app.update.canReinstall
                onClicked: Runtime.app.update.reinstallLatest()
            }
        }
    }

    // ------------------------------------------------------------ 外观 --
    SettingsPanel {
        objectName: "appearanceSettingsCard"
        kicker: qsTr("外观")

        SettingsRow {
            label: qsTr("界面风格")
            description: qsTr("经典：圆角卡片 · 艾欧泽亚：游戏窗口配色 · Harendotes：夜色与橙焰")

            SegmentedControl {
                id: uiStyleChoices
                objectName: "uiStyleSettingControl"
                Layout.preferredWidth: 280
                options: [
                    { value: "classic", label: qsTr("经典") },
                    { value: "eorzea", label: qsTr("艾欧泽亚") },
                    { value: "harendotes", label: "Harendotes" }
                ]
                currentValue: tab.uiStyleValue
                // The whole window changes its look at once: revealed by the same halo as a
                // language switch, from the chosen style outward, in the new style's colours.
                onActivated: function(value) {
                    if (typeof Runtime.settings === "undefined" || Runtime.settings.uiStyle === undefined
                            || Runtime.settings.uiStyle === value)
                        return
                    const change = function() { Runtime.settings.uiStyle = value }
                    const shell = tab.themeRevealHost
                    if (shell && typeof shell.revealLanguageChange === "function")
                        shell.revealLanguageChange(change, uiStyleChoices.activatedOption || uiStyleChoices)
                    else
                        change()
                }
            }
        }

        SettingsRow {
            label: qsTr("主题")

            SegmentedControl {
                id: themeModeControl
                objectName: "themeModeSettingControl"
                Layout.preferredWidth: 250
                options: [
                    { value: "dark", label: qsTr("深色") },
                    { value: "light", label: qsTr("浅色") },
                    { value: "system", label: qsTr("跟随系统") }
                ]
                currentValue: Runtime.app.themeMode
                // The shell's circular reveal, from the option that was clicked;
                // a host without one (tests) switches immediately.
                onActivated: function(value) {
                    const change = function() { Runtime.app.setThemeMode(value) }
                    const shell = tab.themeRevealHost
                    if (shell && typeof shell.revealThemeChange === "function")
                        shell.revealThemeChange(change, themeModeControl.activatedOption)
                    else
                        change()
                }
            }
        }

        // The factor is injected into QT_SCALE_FACTOR before QApplication exists
        // (main.cpp), the only way Qt applies it to every window and font
        // consistently, so it takes effect only after a restart.
        SettingsRow {
            showDivider: false
            label: qsTr("UI 缩放")
            description: qsTr("重启后生效")

            SliderRow {
                Layout.preferredWidth: 216
                Layout.fillWidth: false
                from: 100
                to: 175
                stepSize: 25
                suffix: "%"
                value: Runtime.app.uiScale
                onMoved: function(value) { Runtime.app.setUiScale(value) }
            }
        }
    }

    SettingsPanel {
        visible: Qt.platform.os === "windows"
        kicker: qsTr("游戏录屏")

        SettingToggleRow {
            objectName: "preferIntegratedGraphicsToggle"
            label: qsTr("NVIDIA 即时回放兼容模式")
            description: qsTr("同时有 NVIDIA 独显和可用核显时，优先用核显显示本软件，减少误录。重启软件后生效，无法保证回放选中游戏。")
            checked: Runtime.settings.preferIntegratedGraphics
            onToggled: function(value) { Runtime.settings.preferIntegratedGraphics = value }
        }

        SettingToggleRow {
            objectName: "excludeStatisticsFromCaptureToggle"
            showDivider: false
            label: qsTr("录屏时隐藏统计浮窗")
            description: Runtime.app.statisticsOverlay && Runtime.app.statisticsOverlay.captureExclusionFailed
                ? qsTr("未能更改浮窗的录屏设置，请检查实际录制画面。")
                : qsTr("仅对支持此功能的录屏工具生效，也可能影响截图和屏幕共享。")
            checked: Runtime.settings.excludeStatisticsFromCapture
            onToggled: function(value) { Runtime.settings.excludeStatisticsFromCapture = value }
        }
    }
}
