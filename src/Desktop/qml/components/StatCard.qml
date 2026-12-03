import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

Card {
    id: root

    property string title: ""
    property string value: ""

    implicitHeight: 116
    spacing: 8

    // A translated title that does not fit a narrow window's card keeps its
    // ellipsis and shows in full on hover.
    Text {
        id: titleText
        Layout.fillWidth: true
        textFormat: Text.PlainText
        text: root.title
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(12)
        elide: Text.ElideRight

        HoverHandler { id: titleHover }
        AppToolTip { visible: titleHover.hovered && titleText.truncated; text: root.title }
    }

    // A changed value rolls to the new one instead of snapping.
    RollingNumber {
        objectName: "statCardValue"
        Layout.fillWidth: true
        text: root.value
        color: Theme.eorzea ? Theme.headingColor : Theme.textPrimary
        font.family: Theme.numFamily
        font.pixelSize: Theme.fs(26)
        font.weight: Theme.figureWeight(true)
        font.features: ({ "tnum": 1 })
    }
}
