import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// One recent 导随心得 on the dashboard: duty, mood tag, date and the first two
// lines of the entry.
InsetBox {
    id: root

    // A `{run, reflection}` entry of App.reflectionSummary.recent.
    property var entry: ({})

    readonly property var runData: entry && entry.run ? entry.run : ({})
    readonly property var reflection: entry && entry.reflection ? entry.reflection : ({})

    signal activated()

    implicitHeight: body.implicitHeight + 20
    color: hover.hovered && Theme.eorzea
           ? Theme.insetBackgroundStrong
           : (Theme.eorzea ? Theme.insetBackground : Theme.contentBackground)

    HoverHandler { id: hover; cursorShape: Qt.PointingHandCursor }
    TapHandler { onTapped: root.activated() }

    // A card opens its entry from the keyboard as well, and a screen reader names it
    // by its duty and date (review 2026-12-16).
    activeFocusOnTab: true
    Accessible.role: Accessible.Button
    Accessible.name: dutyText.text + " · " + dateText.text
    Accessible.description: noteText.text
    Accessible.onPressAction: root.activated()
    Keys.onSpacePressed: root.activated()
    Keys.onReturnPressed: root.activated()
    Keys.onEnterPressed: root.activated()

    Rectangle {
        anchors.fill: parent
        anchors.margins: -2
        radius: root.radius + 2
        color: "transparent"
        border.width: 2
        border.color: Theme.eorzea ? Theme.gold2 : Theme.accent
        visible: root.activeFocus
    }

    ColumnLayout {
        id: body

        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        anchors.topMargin: 10
        spacing: 5

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Text {
                id: dutyText
                Layout.fillWidth: true
                text: Theme.dutyName(root.runData) || qsTr("未知副本")
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.pixelSize: Theme.fs(12)
                font.bold: true
                elide: Text.ElideRight
                ElideTip {}
            }

            Tag {
                text: Theme.moodLabel(root.reflection.mood)
                variant: Theme.moodVariant(root.reflection.mood)
            }

            Text {
                id: dateText
                textFormat: Text.PlainText
                readonly property var time: Runtime.fmt.runTime(root.runData, false)
                text: !time.text ? qsTr("时间未知") : time.source ? qsTr("原站 %1").arg(time.text) : time.text
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(12)
                font.family: Theme.figureFamily
                font.weight: Theme.figureWeight(false)
                font.features: ({ "tnum": 1 })
            }
        }

        Text {
            id: noteText
            Layout.fillWidth: true
            // A note that is only a mood's word - stored in its source text when a
            // mood was chosen without writing - reads in the interface language
            // (re-review RV4-5).
            readonly property string moodWord: ["good", "ok", "bad"][["顺利", "一般", "糟心"].indexOf(root.reflection.text)] || ""
            text: moodWord ? Theme.moodLabel(moodWord) : (root.reflection.text || "")
            // Stored/imported text is literal: AutoText can fetch HTML image URLs.
            textFormat: Text.PlainText
            color: Theme.textPrimary
            opacity: 0.8
            font.pixelSize: Theme.fs(12)
            lineHeight: 1.45
            lineHeightMode: Text.ProportionalHeight
            wrapMode: Text.WordWrap
            maximumLineCount: 2
            elide: Text.ElideRight
            ElideTip {}
        }
    }
}
