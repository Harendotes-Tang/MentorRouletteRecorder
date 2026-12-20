import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

Text {
    id: message

    property string prefix: qsTr("采证操作失败：")

    Layout.fillWidth: true
    visible: Runtime.app.validationError.length > 0
    textFormat: Text.PlainText
    text: message.prefix + Runtime.app.validationError
    color: Theme.red
    font.pixelSize: Theme.fs(12)
    font.weight: Font.DemiBold
    wrapMode: Text.Wrap
}
