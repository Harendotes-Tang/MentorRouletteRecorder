pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0
import "../components/Lucide.js" as Lucide

// One modal surface for the chooser and the walkthrough. The clear part of
// the scrim reveals the real control but never passes a click through to it.
Popup {
    id: tour
    required property var pages
    property var chapter: null
    property var steps: []
    property int position: 0
    readonly property bool choosing: chapter === null
    readonly property var step: steps[position] || null
    readonly property Item target: step ? step.target : null
    readonly property bool last: position + 1 === steps.length

    width: parent.width
    height: parent.height
    padding: 0
    modal: true
    dim: false
    focus: true
    closePolicy: Popup.CloseOnEscape
    background: null

    function choose() {
        chapter = null
        steps = []
        position = 0
        open()
        choices.itemAt(0).forceActiveFocus(Qt.TabFocusReason)
    }

    function start(entry) {
        position = 0
        chapter = entry
        Runtime.app.navigate(entry.index)
        steps = entry.tourPage.tourSteps()
        open()
        advance.forceActiveFocus(Qt.TabFocusReason)
        alignTarget()
        Qt.callLater(tour.alignTarget)
    }

    function moveTo(index) {
        position = index
        if (index === 0)
            advance.forceActiveFocus(Qt.TabFocusReason)
        alignTarget()
    }

    // mapToItem includes page transitions and nested layout offsets, which
    // aren't binding dependencies. Only follow them while a step is visible.
    function alignTarget() {
        if (!visible || !target || !target.visible)
            return
        for (let item = target.parent; item; item = item.parent) {
            if (item instanceof Flickable) {
                Theme.revealControl(item, target)
                break
            }
        }
        const point = target.mapToItem(stage, 0, 0)
        const left = Math.max(0, Math.floor(point.x) - 4)
        const top = Math.max(0, Math.floor(point.y) - 4)
        frame.x = left
        frame.y = top
        frame.width = Math.max(0, Math.min(stage.width, Math.ceil(point.x + target.width) + 4) - left)
        frame.height = Math.max(0, Math.min(stage.height, Math.ceil(point.y + target.height) + 4) - top)
    }

    onClosed: {
        steps = []
        chapter = null
    }

    contentItem: Item {
        id: stage
        readonly property color shade: Theme.modalScrim(tour.palette.shadow)
        Timer {
            interval: 50
            repeat: true
            running: tour.visible && !tour.choosing && !!stage.Window.window
                     && stage.Window.window.visible && stage.Window.window.visibility !== Window.Minimized
            onTriggered: tour.alignTarget()
        }

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            onWheel: event => event.accepted = true
        }

        Rectangle { width: parent.width; height: frame.visible ? frame.y : parent.height; color: stage.shade }
        Rectangle { anchors.top: frame.bottom; anchors.bottom: parent.bottom; width: parent.width; visible: frame.visible; color: stage.shade }
        Rectangle { y: frame.y; width: frame.x; height: frame.height; visible: frame.visible; color: stage.shade }
        Rectangle { anchors.left: frame.right; anchors.right: parent.right; y: frame.y; height: frame.height; visible: frame.visible; color: stage.shade }

        Rectangle {
            id: frame
            objectName: "tourHighlight"
            visible: !!tour.target && tour.target.visible
            color: "transparent"
            border.color: Theme.accent
            border.width: 2
            radius: Theme.radiusS
        }

        DialogFrame {
            id: panel
            objectName: "tourPanel"
            opaque: true
            // Size the chooser to the longest translated hint before laying out
            // the seven rows. Walkthrough steps keep their compact action width.
            width: tour.choosing
                ? Math.min(stage.width - 2 * gap, Math.max(432, pageList.implicitWidth + 40))
                : Math.max(432, actions.implicitWidth + 40)
            height: body.implicitHeight + 40
            readonly property int gap: 16
            readonly property bool rightFits: frame.x + frame.width + width + 2 * gap <= stage.width
            readonly property bool leftFits: frame.x >= width + 2 * gap
            x: {
                if (!frame.visible) return (stage.width - width) / 2
                if (rightFits) return frame.x + frame.width + gap
                if (leftFits) return frame.x - width - gap
                return Math.max(gap, Math.min(stage.width - width - gap, frame.x + (frame.width - width) / 2))
            }
            y: {
                if (!frame.visible) return (stage.height - height) / 2
                const bottom = stage.height - height - gap
                if (rightFits || leftFits)
                    return Math.max(gap, Math.min(bottom, frame.y + (frame.height - height) / 2))
                if (frame.y + frame.height + gap <= bottom)
                    return frame.y + frame.height + gap
                return Math.max(gap, frame.y - height - gap)
            }

            ColumnLayout {
                id: body
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 20
                spacing: tour.choosing ? 4 : 12

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 12
                    GuideIcon {
                        visible: !tour.choosing
                        iconName: tour.choosing ? "" : tour.chapter.icon
                        iconObjectName: "tourStepIcon"
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        HeadingLabel {
                            id: heading
                            objectName: "tourHeading"
                            Layout.fillWidth: true
                            text: tour.step ? tour.step.title : qsTr("界面引导")
                            font.pixelSize: Theme.fs(tour.choosing ? 20 : 18)
                            wrapMode: Text.Wrap
                        }
                        Text {
                            objectName: "tourProgress"
                            visible: !tour.choosing
                            color: Theme.textSecondary
                            font.family: Theme.bodyFamily
                            font.pixelSize: Theme.fs(12)
                            renderType: Theme.bodyRenderType
                            textFormat: Text.PlainText
                            text: tour.choosing ? "" : tour.chapter.label + "  ·  " + (tour.position + 1) + " / " + tour.steps.length
                        }
                    }
                    TourButton {
                        objectName: "tourSkip"
                        visible: !tour.choosing
                        variant: "ghost"
                        text: qsTr("跳过")
                        iconName: "x"
                        iconAfterText: true
                        Layout.preferredWidth: contentItem.implicitWidth + 16
                        onClicked: tour.close()
                    }
                    TourButton {
                        objectName: "tourClose"
                        visible: tour.choosing
                        Layout.preferredWidth: 30
                        Layout.preferredHeight: 30
                        iconName: "x"
                        variant: "ghost"
                        tip: qsTr("关闭")
                        Accessible.name: tip
                        onClicked: tour.close()
                    }
                }
                RowLayout {
                    visible: !tour.choosing
                    Layout.fillWidth: true
                    spacing: 5
                    Repeater {
                        model: tour.steps.length
                        Rectangle {
                            required property int index
                            Layout.fillWidth: true
                            implicitHeight: 4
                            radius: 2
                            color: index <= tour.position ? Theme.accent : Theme.fillStrong
                        }
                    }
                }
                Text {
                    id: message
                    objectName: "tourMessage"
                    Layout.fillWidth: true
                    text: tour.step ? tour.step.text : qsTr("选择一个页面，了解常用操作。")
                    textFormat: Text.PlainText
                    color: tour.choosing ? Theme.textSecondary : Theme.textPrimary
                    font.family: Theme.bodyFamily
                    font.pixelSize: Theme.fs(tour.choosing ? 13 : 14)
                    renderType: Theme.bodyRenderType
                    lineHeight: 1.3
                    wrapMode: Text.Wrap
                }
                ColumnLayout {
                    id: pageList
                    visible: tour.choosing
                    Layout.fillWidth: true
                    Layout.topMargin: 10
                    spacing: 2
                    Repeater {
                        id: choices
                        model: tour.pages
                        TourChoice { onClicked: tour.start(modelData) }
                    }
                }
                RowLayout {
                    id: actions
                    visible: !tour.choosing
                    Layout.fillWidth: true
                    Layout.topMargin: 4
                    spacing: 10
                    TourButton {
                        objectName: "tourChoose"
                        variant: "ghost"
                        iconName: "rows-3"
                        text: qsTr("选择页面")
                        Layout.preferredWidth: contentItem.implicitWidth + 16
                        onClicked: tour.choose()
                    }
                    Item { Layout.fillWidth: true }
                    TourButton {
                        objectName: "tourBack"
                        enabled: tour.position > 0
                        iconName: "chevron-left"
                        text: qsTr("上一步")
                        onClicked: tour.moveTo(tour.position - 1)
                    }
                    TourButton {
                        id: advance
                        objectName: "tourNext"
                        variant: "primary"
                        iconName: tour.last ? "check" : "chevron-right"
                        iconAfterText: true
                        text: tour.last ? qsTr("完成") : qsTr("下一步")
                        Accessible.description: heading.text + " " + message.text
                        onClicked: tour.last ? tour.close() : tour.moveTo(tour.position + 1)
                    }
                }
            }
        }
    }

    component TourChoice: ActionRow {
        id: choice
        required property var modelData
        objectName: "tourPage_" + modelData.index
        Layout.fillWidth: true
        implicitWidth: contentItem.implicitWidth + leftPadding + rightPadding
        implicitHeight: Math.max(56, contentItem.implicitHeight + 14)
        horizontalPadding: 12
        text: modelData.label
        Accessible.description: modelData.hint

        background: Rectangle {
            radius: Theme.radiusM
            color: choice.down ? Theme.fillStrong : choice.activeFocus ? Theme.accentMuted
                 : choice.hovered ? Theme.fill : "transparent"
            border.width: choice.activeFocus ? 1 : 0
            border.color: Theme.accent
        }
        contentItem: RowLayout {
            spacing: 12
            GuideIcon {
                iconName: choice.modelData.icon
                iconObjectName: "tourPageIcon_" + choice.modelData.index
                color: choice.activeFocus ? Theme.surface : Theme.fill
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                Text {
                    Layout.fillWidth: true
                    text: choice.text
                    textFormat: Text.PlainText
                    font.family: Theme.bodyFamily
                    font.pixelSize: Theme.fs(14)
                    font.weight: Font.DemiBold
                    renderType: Theme.bodyRenderType
                    color: choice.activeFocus ? Theme.accentStrong : Theme.textPrimary
                }
                Text {
                    Layout.fillWidth: true
                    text: choice.modelData.hint
                    textFormat: Text.PlainText
                    font.family: Theme.bodyFamily
                    font.pixelSize: Theme.fs(12)
                    renderType: Theme.bodyRenderType
                    color: Theme.textSecondary
                    wrapMode: Text.Wrap
                }
            }
            Image {
                objectName: "tourPageArrow_" + choice.modelData.index
                Layout.preferredWidth: 16
                Layout.preferredHeight: 16
                sourceSize: Qt.size(32, 32)
                source: Lucide.source("chevron-right", Theme.textSecondary)
            }
        }
    }

    component TourButton: GuideButton {
        id: button
        Keys.onReturnPressed: event => { if (!event.isAutoRepeat) button.click() }
        Keys.onEnterPressed: event => { if (!event.isAutoRepeat) button.click() }
    }
}
