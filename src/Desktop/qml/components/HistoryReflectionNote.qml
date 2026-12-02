import QtQuick
import MentorRecorder 1.0

// The 心得 of one record under its history row: on screen, and in the image of
// a page (HistorySharePage).
Rectangle {
    id: note

    /// The stored reflection text.
    property string reflectionText: ""
    property alias bodyName: body.objectName
    /// Lines shown before the text is cut with an ellipsis; 0 shows all of it.
    property int lineLimit: 0
    property real leftInset: 36

    implicitHeight: body.implicitHeight + 24
    color: Theme.insetBackground

    Text {
        id: body
        anchors.left: parent.left
        anchors.leftMargin: note.leftInset
        anchors.right: parent.right
        anchors.rightMargin: 16
        y: 12
        text: Theme.reflectionDisplayText(note.reflectionText)
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        maximumLineCount: note.lineLimit > 0 ? note.lineLimit : 2147483647
        elide: Text.ElideRight
        ElideTip {}
        color: Theme.textPrimary
        font.family: Theme.bodyFamily
        font.pixelSize: Theme.fs(14)
    }
}
