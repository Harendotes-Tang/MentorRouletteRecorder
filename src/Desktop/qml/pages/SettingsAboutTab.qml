import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// 设置 · 关于: version and licence, the privacy facts the Collector reports
// (GetStatus.oodle_mode / reads_game_executable, DEC-OODLE-01), the window
// 这个软件做什么、不做什么 and 版权与来源.
ColumnLayout {
    id: tab

    signal openDisclosureRequested()
    signal openReleaseNotesRequested()
    property bool releaseNotesAvailable: false

    Layout.fillWidth: true
    spacing: 16

    SettingsPanel {
        objectName: "aboutSettingsCard"
        freeLayout: true

        RowLayout {
            Layout.fillWidth: true
            spacing: 12

            CardKicker {
                Layout.fillWidth: false
                text: qsTr("导随记录器")
            }
            Text {
                objectName: "aboutVersionText"
                Layout.fillWidth: true
                // 有没有新版本由后台进程判断；这里只把结论接在版本号后面。
                text: Runtime.app.update.updateAvailable
                      ? qsTr("v%1 · GPL-3.0 或更高版本 · 有新版本 %2")
                        .arg(Runtime.app.appVersion).arg(Runtime.app.update.latestVersion)
                      : qsTr("v%1 · GPL-3.0 或更高版本").arg(Runtime.app.appVersion)
                textFormat: Text.PlainText
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(12)
                elide: Text.ElideRight
                ElideTip {}
            }

            // 有新版本时：「查看更新说明」打开发布页；旁边的按钮随下载的状态变成
            // 「下载安装包」「取消」「立即安装」或「重试」（privacy-boundary.md §8.6）。
            // 不支持软件内下载的后台进程仍是「下载新版本」，由系统浏览器下载。
            AppButton {
                objectName: "aboutOpenReleasePageButton"
                Layout.fillWidth: false
                visible: Runtime.app.update.updateAvailable
                compact: true
                variant: "ghost"
                text: qsTr("查看更新说明")
                onClicked: Runtime.app.update.openReleasePage()
            }

            AppButton {
                objectName: "aboutDownloadInstallerButton"
                Layout.fillWidth: false
                visible: Runtime.app.update.downloadPhase.length > 0
                compact: true
                text: Runtime.app.update.downloadActionText
                // 立即安装 checks the installer once more before starting it: the ring turns meanwhile.
                busy: Runtime.app.update.downloadPhase === "ready" && Runtime.app.update.verifyingInstaller === true
                enabled: Runtime.app.update.downloadActionEnabled
                onClicked: Runtime.app.update.downloadAction()
            }

            // 没有可下载的新版本时，同一个位置是主动检查（privacy-boundary.md §8.4）。
            AppButton {
                objectName: "aboutCheckUpdateButton"
                Layout.fillWidth: false
                visible: Runtime.app.update.downloadPhase.length === 0
                compact: true
                text: qsTr("检查更新")
                // The arrows turn while the check is under way and come to rest when it answers.
                iconName: "refresh-cw"
                iconSpinning: Runtime.app.update.checking
                enabled: Runtime.app.update.canCheck
                onClicked: Runtime.app.update.checkNow()
            }
        }

        UpdateDownloadStatus {
            namePrefix: "about"
            Layout.fillWidth: true
        }

        FieldLabel {
            Layout.fillWidth: true
            text: qsTr("隐私说明")
        }

        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: 12
            rowSpacing: 12

            // In words: the mode is a C# enum name and DEC-OODLE-01 a design
            // record's number, neither of them for players (review OK-8).
            FactTile {
                label: qsTr("游戏流量解压")
                value: Theme.live(Runtime.fmt.oodleModeLabel(Runtime.app.oodleMode || ""))
            }
            FactTile {
                objectName: "readsGameExecutableTile"
                label: qsTr("读取游戏程序文件")
                value: Runtime.app.readsGameExecutable ? qsTr("是（读取磁盘副本）") : qsTr("否")
                valueColor: Runtime.app.readsGameExecutable ? Theme.orangeText : Theme.textPrimary
            }
        }

        Flow {
            Layout.fillWidth: true
            spacing: 8
            // 这个软件做什么、不做什么：普通的说明窗口，只有「关闭」。
            AppButton {
                objectName: "aboutExplanationButton"
                text: qsTr("查看软件说明")
                onClicked: tab.openDisclosureRequested()
            }
            AppButton {
                objectName: "aboutCurrentReleaseNotesButton"
                visible: tab.releaseNotesAvailable
                text: qsTr("查看本次更新")
                onClicked: tab.openReleaseNotesRequested()
                Keys.onReturnPressed: clicked()
                Keys.onEnterPressed: clicked()
            }
            AppButton {
                variant: "ghost"
                text: qsTr("打开捕获诊断")
                onClicked: Runtime.app.navigate(4)
            }
        }
    }

    // -------------------------------------------------------- 版权与来源 --
    // Kept as written: more precise than the prototype's shortened version.
    SettingsPanel {
        objectName: "copyrightCard"
        freeLayout: true
        kicker: qsTr("版权与来源")
        spacing: 8

        Repeater {
            model: [
                qsTr("FINAL FANTASY XIV 是 SQUARE ENIX CO., LTD. 的商标。本软件与 SQUARE ENIX 无任何关联，未获其授权、认可或赞助。"),
                qsTr("界面里的职业、职能、副本类型图标，提醒中显示的 53 种状态效果图标，以及副本、职业与状态效果名称，是 SQUARE ENIX 的游戏素材，依据 FINAL FANTASY XIV Materials Usage License 作非商业用途使用并在此注明来源。© SQUARE ENIX CO., LTD. All rights reserved."),
                qsTr("图标来源：XIVAPI v2 与 Gamer Escape（社区服务，仅作获取途径，不拥有版权），状态效果图标取自 XIVAPI v2。名称数据来源：XIVAPI v2、thewakingsands/ffxiv-datamining-cn（社区整理的国服文本导出）、thewakingsands/ffxiv-datamining-tc（社区整理的繁体中文版文本导出）；状态效果的英文与日文名称取自 XIVAPI v2，简体与繁体中文名称取自这两份文本导出。"),
                qsTr("本软件按 GPL-3.0-or-later 开源，使用 Machina.FFXIV（GPL-3.0）与 Qt 6（LGPL-3.0；Qt Graphs 为 GPL-3.0）。Npcap 不随本软件分发，由用户自行安装并遵守其许可条款。完整清单见安装目录下的 THIRD_PARTY_NOTICES.md。")
            ]
            delegate: Text {
                required property string modelData
                Layout.fillWidth: true
                text: modelData
                textFormat: Text.PlainText
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(12)
                lineHeight: 1.4
                wrapMode: Text.WordWrap
            }
        }
    }

    // One inset fact: a small muted label over a 600 value.
    component FactTile: InsetBox {
        id: tile

        property string label: ""
        property string value: ""
        property color valueColor: Theme.textPrimary

        Layout.fillWidth: true
        Layout.preferredWidth: 1
        Layout.fillHeight: true
        implicitHeight: tileColumn.implicitHeight + 20

        ColumnLayout {
            id: tileColumn

            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 10
            anchors.leftMargin: 12
            anchors.rightMargin: 12
            spacing: 2

            Text {
                Layout.fillWidth: true
                text: tile.label
                textFormat: Text.PlainText
                // Quieter by colour in the gilded styles, never faded (ui-design §6.4;
                // audit 2026-12-06, S3-1).
                color: Theme.eorzea ? Theme.textMuted : Theme.textSecondary
                font.pixelSize: Theme.fs(11)
                elide: Text.ElideRight
                ElideTip {}
            }
            Text {
                Layout.fillWidth: true
                text: tile.value
                textFormat: Text.PlainText
                color: tile.valueColor
                font.pixelSize: Theme.fs(13)
                font.weight: Theme.eorzea ? Font.Bold : Font.DemiBold
                wrapMode: Text.WordWrap
            }
        }
    }
}
