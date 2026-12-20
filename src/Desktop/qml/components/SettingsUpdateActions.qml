import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// Both settings tabs present the same actions. The check owns its spinning icon
// and guarded presses, so even an immediate reply leaves the download usable.
RowLayout {
    id: actions

    required property string notesName
    required property string checkName
    property string downloadName: checkName
    required property string notesLabel
    required property string checkLabel
    readonly property bool offersDownload: Runtime.app.update.downloadPhase.length > 0

    Layout.fillWidth: false
    spacing: 12

    AppButton {
        objectName: actions.notesName
        visible: Runtime.app.update.updateAvailable
        compact: true
        variant: "ghost"
        text: actions.notesLabel
        onClicked: Runtime.app.update.openReleasePage()
    }

    // General exposes one automation name for the current action. About names
    // each button separately, even when it is hidden.
    AppButton {
        objectName: !actions.offersDownload && actions.downloadName === actions.checkName ? "" : actions.downloadName
        visible: actions.offersDownload
        compact: true
        text: Runtime.app.update.downloadActionText
        busy: Runtime.app.update.downloadPhase === "ready" && Runtime.app.update.verifyingInstaller === true
        enabled: Runtime.app.update.downloadActionEnabled
        onClicked: Runtime.app.update.downloadAction()
    }

    AppButton {
        objectName: actions.offersDownload && actions.downloadName === actions.checkName ? "" : actions.checkName
        visible: !actions.offersDownload
        compact: true
        text: actions.checkLabel
        iconName: "refresh-cw"
        iconSpinning: Runtime.app.update.checking
        enabled: Runtime.app.update.canCheck
        onClicked: Runtime.app.update.checkNow()
    }
}
