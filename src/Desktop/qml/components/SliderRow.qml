import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// "UI 缩放 [====o----] 125%" - the prototype's <input type="range"> row.
RowLayout {
    id: root

    property string label: ""
    // A SettingsRow can provide the label outside this control.
    property string accessibleName: label
    property string sliderName: ""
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

    StyledSlider {
        objectName: root.sliderName
        Layout.preferredWidth: 160
        from: root.from
        to: root.to
        stepSize: root.stepSize
        Accessible.name: root.accessibleName
        settingValue: root.value
        onEdited: function(next) { root.moved(next) }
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
