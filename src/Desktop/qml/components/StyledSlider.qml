import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0

// Integer setting edited live. The owner keeps the confirmed value, including any
// clamping or rejection. A cancelled drag sends the original value by the same path.
Slider {
    id: control

    required property int settingValue
    property color accent: Theme.accent
    property string handleName: "sliderRowHandle"
    signal edited(int next)

    snapMode: Slider.SnapAlways
    focusPolicy: Qt.TabFocus
    onMoved: control.edited(Math.round(control.value))

    // The slider writes value as it moves. Keep following external resets.
    Binding {
        target: control
        property: "value"
        value: control.settingValue
        restoreMode: Binding.RestoreNone
    }
    SliderDragCancel {
        slider: control
        value: control.settingValue
        onRestore: function(start) { control.edited(Math.round(start)) }
    }

    // The fill and handle both follow the pointer immediately. Only an external
    // change or a reset glides to the new position.
    property real shownPosition: visualPosition
    Behavior on shownPosition {
        enabled: Theme.motion && !control.pressed
        NumberAnimation { duration: 250; easing.type: Easing.OutCubic }
    }

    background: Rectangle {
        x: control.leftPadding
        y: control.topPadding + control.availableHeight / 2 - height / 2
        width: control.availableWidth
        height: 4
        radius: 2
        color: Theme.fillStrong

        Rectangle {
            width: control.shownPosition * parent.width
            height: parent.height
            radius: 2
            color: control.accent
        }
    }

    handle: Rectangle {
        objectName: control.handleName
        x: control.leftPadding + control.shownPosition * (control.availableWidth - width)
        y: control.topPadding + control.availableHeight / 2 - height / 2
        width: 16
        height: 16
        radius: 8
        color: control.accent
        border.width: 2
        border.color: Theme.surface
        scale: control.pressed ? 1.3 : 1
        Behavior on scale { enabled: Theme.motion; NumberAnimation { duration: Theme.motionFast; easing.type: Easing.OutCubic } }

        Rectangle {
            objectName: "sliderRowFocusRing"
            anchors.centerIn: parent
            width: parent.width + 8
            height: width
            radius: width / 2
            color: "transparent"
            border.width: 2
            border.color: Theme.eorzea ? Theme.gold2 : control.accent
            visible: control.visualFocus
        }
    }
}
