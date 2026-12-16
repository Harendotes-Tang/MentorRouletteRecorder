import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0

// "UI 缩放 [====o----] 125%" - the prototype's <input type="range"> row.
RowLayout {
    id: root

    property string label: ""
    property int from: 0
    property int to: 100
    property int stepSize: 1
    property int value: 0
    property string suffix: ""

    signal moved(int value)

    Layout.fillWidth: true
    spacing: 12

    // Hidden when empty: an empty label still consumes a `spacing` of its own
    // and pushes the value 12 px past a row sized for slider + value.
    Text {
        Layout.fillWidth: true
        visible: root.label.length > 0
        textFormat: Text.PlainText
        text: root.label
        color: Theme.textPrimary
        font.pixelSize: Theme.fs(13)
        font.bold: true
        elide: Text.ElideRight
        ElideTip {}
    }

    Slider {
        id: valueSlider

        Layout.preferredWidth: 160
        from: root.from
        to: root.to
        stepSize: root.stepSize
        snapMode: Slider.SnapAlways
        focusPolicy: Qt.TabFocus
        Accessible.name: root.label

        // Dragging writes Slider.value, which would destroy an inline
        // `value: root.value` binding and leave the handle out of sync with a
        // clamped, rejected or externally changed setting. Same pattern as
        // CapturePage's adapter combo box.
        Binding {
            target: valueSlider
            property: "value"
            value: root.value
            restoreMode: Binding.RestoreNone
        }

        background: Rectangle {
            x: valueSlider.leftPadding
            y: valueSlider.topPadding + valueSlider.availableHeight / 2 - height / 2
            width: valueSlider.availableWidth
            height: 4
            radius: 2
            color: Theme.fillStrong

            Rectangle {
                width: valueSlider.shownPosition * parent.width
                height: parent.height
                radius: 2
                color: Theme.accent
            }
        }

        handle: Rectangle {
            x: valueSlider.leftPadding + valueSlider.shownPosition * (valueSlider.availableWidth - width)
            y: valueSlider.topPadding + valueSlider.availableHeight / 2 - height / 2
            width: 16
            height: 16
            radius: 8
            color: Theme.accent
            border.width: 2
            border.color: Theme.surface
            // The held handle grows by about a third (cards 12 / 18), quickly.
            objectName: "sliderRowHandle"
            scale: valueSlider.pressed ? 1.3 : 1
            Behavior on scale { enabled: Theme.motion; NumberAnimation { duration: Theme.motionFast; easing.type: Easing.OutCubic } }

            // Focused from the keyboard, the arrows move the value: the handle says so (review 2026-12-16).
            Rectangle {
                objectName: "sliderRowFocusRing"
                anchors.centerIn: parent
                width: parent.width + 8
                height: parent.height + 8
                radius: width / 2
                color: "transparent"
                border.width: 2
                border.color: Theme.eorzea ? Theme.gold2 : Theme.accent
                visible: valueSlider.visualFocus
            }
        }

        // UI Moments cards 12 / 18: a value set from elsewhere (a reset, a
        // clamped write) glides there; the handle under the pointer follows it
        // directly, and the fill follows the handle.
        property real shownPosition: valueSlider.visualPosition
        Behavior on shownPosition {
            enabled: Theme.motion && !valueSlider.pressed
            NumberAnimation { duration: 250; easing.type: Easing.OutCubic }
        }

        onMoved: root.moved(Math.round(value))

        // A drag that is given up (Esc while the handle is held, the window losing the
        // focus) puts back the value it started from, as on every live slider.
        SliderDragCancel {
            slider: valueSlider
            value: root.value
            onRestore: function(start) { root.moved(Math.round(start)) }
        }
    }

    Text {
        Layout.preferredWidth: 44
        textFormat: Text.PlainText
        text: String(root.value) + root.suffix
        color: Theme.textPrimary
        font.pixelSize: Theme.fs(13)
        font.family: Theme.figureFamily
        font.weight: Theme.figureWeight(false)
        font.features: ({ "tnum": 1 })
        horizontalAlignment: Text.AlignRight
    }
}
