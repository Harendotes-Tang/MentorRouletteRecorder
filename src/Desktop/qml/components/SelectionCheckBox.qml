import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0
import "Lucide.js" as Lucide

// Selection controls share the import workflow's theme-aware local Lucide tick.
CheckBox {
    id: control
    readonly property real pixelRatio: Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
    font.pixelSize: Theme.fs(13)
    // UI Moments card 17: checked, the box fills at once and pops a little larger,
    // then the tick is drawn, short leg first; cleared, fill and tick go at once.
    // A partly checked box shows no fill and no tick, as before.
    readonly property bool ticked: control.checkState === Qt.Checked
    readonly property color fillColour: control.enabled ? Theme.accent : Theme.textMuted
    onTickedChanged: {
        boxPop.stop()
        if (!control.indicator)
            return
        control.indicator.scale = 1
        if (ticked && Theme.motion && control.visible && (!Window.window || Window.window.visible))
            boxPop.start()
    }
    SequentialAnimation {
        id: boxPop
        NumberAnimation { target: control.indicator; property: "scale"; to: 1.12; duration: 110; easing.type: Easing.OutCubic }
        NumberAnimation { target: control.indicator; property: "scale"; to: 1; duration: 160; easing.type: Easing.InOutCubic }
    }
    Connections {
        target: Theme
        function onMotionChanged() {
            if (!Theme.motion && boxPop.running) {
                boxPop.stop()
                control.indicator.scale = 1
            }
        }
    }
    indicator: Rectangle {
        objectName: "selectionBox"
        implicitWidth: 18
        implicitHeight: 18
        x: control.text ? (control.mirrored ? control.width - width - control.rightPadding : control.leftPadding)
                        : control.leftPadding + (control.availableWidth - width) / 2
        y: control.topPadding + (control.availableHeight - height) / 2
        radius: Theme.radiusXs
        color: control.ticked ? control.fillColour : (control.down ? Theme.fill : Theme.insetBackground)
        border.width: control.visualFocus ? 2 : 1
        border.color: control.visualFocus || control.checked ? Theme.accent : Theme.textSecondary
        opacity: control.enabled ? 1 : 0.6
        MotionCheckMark {
            objectName: "selectionTick"
            anchors.centerIn: parent
            width: 14
            height: 14
            checked: control.ticked
            color: Theme.eorzea ? Theme.inverseText : "#ffffff"
            animated: Theme.motion
            delay: 60
        }
    }
    contentItem: Text { renderType: Theme.bodyRenderType;
        textFormat: Text.PlainText
        text: control.text
        font: control.font
        color: control.enabled ? Theme.textPrimary : Theme.textMuted
        leftPadding: control.indicator && !control.mirrored ? control.indicator.width + control.spacing : 0
        rightPadding: control.indicator && control.mirrored ? control.indicator.width + control.spacing : 0
        verticalAlignment: Text.AlignVCenter
    }
}
