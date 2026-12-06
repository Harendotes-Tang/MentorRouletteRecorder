import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

ColumnLayout {
    id: root
    objectName: "floatingCalibrationProgress"

    readonly property CalibrationCopy copy: CalibrationCopy {}
    visible: Runtime.app.backendConnected && copy.showLocalProgress
    spacing: 4

    RowLayout {
        Layout.fillWidth: true
        spacing: 6

        Text {
            Layout.fillWidth: true
            text: qsTranslate("CalibrationCard", "本机校准")
            textFormat: Text.PlainText
            color: Theme.textPrimary
            font.pixelSize: Theme.fs(12)
            font.bold: true
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignRight
            text: root.copy.badge
            textFormat: Text.PlainText
            color: Theme.textSecondary
            font.pixelSize: Theme.fs(11)
            wrapMode: Text.Wrap
        }
        Text {
            objectName: "floatingCalibrationCount"
            text: root.copy.seenCount + " / " + root.copy.requiredKeys.length
            textFormat: Text.PlainText
            color: Theme.textPrimary
            font.family: Theme.figureFamily
            font.features: ({ "tnum": 1 })
            font.pixelSize: Theme.fs(12)
        }
    }

    OverlayBar {
        Layout.fillWidth: true
        ratio: root.copy.seenCount / root.copy.requiredKeys.length
        fillColor: Theme.toneColor(root.copy.tone)
    }
}
