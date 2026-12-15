import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// 总览页顶部的新版本提示。
//
// 有没有新版本、安装程序和发布页在哪里，全部由后台进程判断并给出；这张卡片只把
// 结论说出来。主按钮随下载的状态变化（docs/privacy-boundary.md §8.6）：「下载安装包」
// 请后台进程下载安装程序并核对发布时公布的校验值；下载中是「取消」；下载完成后是
// 「立即安装」，由本软件再次核对后启动安装程序并退出；失败后是「重试」，旁边另有
// 「在浏览器中下载」。不支持软件内下载的后台进程仍是原来的「下载新版本」，由系统
// 浏览器下载。「查看更新说明」打开发布页。
// 普通版本可以忽略。安全修复只能延迟提醒，已开始的下载仍显示进度。
Card {
    id: notice

    objectName: "updateNotice"

    Layout.fillWidth: true
    visible: Runtime.app.update.updateAvailable && (!Runtime.app.update.dismissed || Runtime.app.update.downloadEngaged)

    CardKicker {
        Layout.fillWidth: true
        text: qsTr("更新")
    }

    Text {
        objectName: "updateNoticeHeadline"
        Layout.fillWidth: true
        textFormat: Text.PlainText
        text: Runtime.app.update.headline
        color: Runtime.app.update.securityUpdate && !Runtime.app.update.dismissed
               ? Theme.orangeText : Theme.textPrimary
        font.pixelSize: Theme.fs(14)
        font.bold: true
        wrapMode: Text.WordWrap
    }

    Text {
        objectName: "updateNoticeDetail"
        Layout.fillWidth: true
        textFormat: Text.PlainText
        text: Runtime.app.update.detail
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(12)
        lineHeight: 1.35
        wrapMode: Text.WordWrap
    }

    UpdateDownloadStatus {
        namePrefix: "updateNotice"
        showSecurityReminder: false // Already in the headline.
        Layout.fillWidth: true
    }

    Flow {
        objectName: "updateNoticeButtons"
        Layout.fillWidth: true
        Layout.topMargin: 2
        spacing: 8

        AppButton {
            objectName: "downloadInstallerButton"
            readonly property bool cancels: Runtime.app.update.downloadPhase === "downloading"
                                            || Runtime.app.update.downloadPhase === "verifying"
            visible: text.length > 0
            variant: cancels ? "secondary" : "primary"
            text: Runtime.app.update.downloadActionText
            // 立即安装 checks the installer once more before starting it: the ring turns meanwhile.
            busy: Runtime.app.update.downloadPhase === "ready" && Runtime.app.update.verifyingInstaller === true
            enabled: Runtime.app.update.downloadActionEnabled
            onClicked: Runtime.app.update.downloadAction()
        }

        AppButton {
            objectName: "dismissUpdateButton"
            visible: Runtime.app.update.securityUpdate ? !Runtime.app.update.dismissed : !Runtime.app.update.downloadEngaged
            text: Runtime.app.update.securityUpdate ? qsTr("24 小时后提醒") : qsTr("忽略此版本")
            onClicked: Runtime.app.update.dismiss()
        }

        AppButton {
            objectName: "openReleasePageButton"
            variant: "ghost"
            text: qsTr("查看更新说明")
            onClicked: Runtime.app.update.openReleasePage()
        }
    }
}
