import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

RowLayout {
    id: root
    required property var runs
    required property string namePrefix
    property bool compact: false
    spacing: 8

    AppButton {
        objectName: root.namePrefix + "PreviousPage"
        text: qsTr("上一页")
        compact: root.compact
        iconName: root.compact ? "" : "chevron-left"
        enabled: jump.available && jump.currentPage > 1
        onClicked: root.runs.previousPage()
    }
    PageNumberInput {
        id: jump
        objectName: root.namePrefix + "PageJump"
        paginationModel: root.runs
    }
    AppButton {
        objectName: root.namePrefix + "NextPage"
        text: qsTr("下一页")
        compact: root.compact
        iconName: root.compact ? "" : "chevron-right"
        iconAfterText: true
        enabled: jump.available && jump.currentPage < jump.maximumPage
        onClicked: root.runs.nextPage()
    }
}
