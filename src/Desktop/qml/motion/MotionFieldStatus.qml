import QtQuick

// The focus and validation motion of a text field: the frame brightens to the
// accent (`focusBorderColor`) while focused; the label floats from
// the middle of the field to a small caption at its top; a round status mark
// pops in at the right with a tick drawn inside while the value is valid and
// shrinks away when it stops being valid; a hint line sits below.
// Put your own TextInput over `contentX/contentY/contentWidth/contentHeight`
// (or set `text` and let the component draw the value itself).
// Usage:
//   MotionFieldStatus {
//       width: 220; label: "Email"; hint: "We'll send a sign-in link"
//       focused: input.activeFocus; filled: input.text.length > 0
//       valid: /^[^@\s]+@[^@\s]+\.[a-z]{2,}$/i.test(input.text)
//       TextInput { id: input; x: parent.contentX; y: parent.contentY
//                   width: parent.contentWidth; height: parent.contentHeight }
//   }
// Reproduces UI Moments Issue 08, card 13 "Email Field".
Item {
    id: root

    property bool focused: false
    // The field holds a value (keeps the label floated after focus leaves).
    property bool filled: text.length > 0
    property bool valid: false
    property string label: ""
    property string hint: ""
    // Optional value drawn by the component; leave empty when the host
    // puts its own input over the content area.
    property string text: ""

    property color fillColor: "#2a2b31"
    property color focusFillColor: "#202126"
    property color borderColor: "#3c3e46"
    property color focusBorderColor: "#e4e6ec"
    // Status mark colour; the accent by default.
    property color validColor: focusBorderColor
    // Also tint the frame and caption with `validColor` while valid (the card does not).
    property bool tintWhenValid: false
    property color labelColor: "#8a8d96"
    property color floatLabelColor: "#d8dae0"
    property color textColor: "#f4f5f7"
    property color hintColor: "#7c7f88"
    property color markTickColor: "#15171c"
    property real borderWidth: 1
    property real focusBorderWidth: 1.6
    property real fieldHeight: 44
    property real radius: 10
    property real padding: 12
    property real labelSize: 14
    property real floatLabelSize: 10
    property real textSize: 14
    property real hintSize: 10
    property real markSize: Math.round(fieldHeight * 0.34)
    property bool animated: true
    // Frame colour and label travel, in ms.
    property int duration: 200
    // Status mark pop in / shrink out, in ms.
    property int markDuration: 200

    // 0 = label resting in the middle, 1 = floated caption.
    property real labelProgress: floated ? 1 : 0
    // 0 = no mark, 1 = full mark.
    property real markProgress: shownValid ? 1 : 0
    readonly property bool floated: focused || filled
    readonly property bool shownValid: valid && filled
    readonly property color frameColor: shownValid && tintWhenValid ? validColor
        : focused ? focusBorderColor : borderColor
    readonly property real contentX: padding
    readonly property real contentY: Math.round(fieldHeight * 0.42)
    readonly property real contentWidth: Math.max(0, width - padding * 2 - markSize - 6)
    readonly property real contentHeight: Math.round(fieldHeight * 0.46)
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property bool moving: labelMove.running || markMove.running

    implicitWidth: 220
    implicitHeight: fieldHeight + (hint.length > 0 ? 6 + hintText.implicitHeight : 0)

    Behavior on labelProgress {
        id: labelBehavior
        enabled: root.animated && root.duration > 0 && root.presentable
        NumberAnimation { id: labelMove; duration: root.duration; easing.type: Easing.OutCubic }
    }
    Behavior on markProgress {
        id: markBehavior
        enabled: root.animated && root.markDuration > 0 && root.presentable
        NumberAnimation {
            id: markMove
            duration: root.markDuration
            // Pops with a little overshoot, leaves without one.
            easing.type: root.shownValid ? Easing.OutBack : Easing.InCubic
            easing.overshoot: 2.2
        }
    }
    // Disabling a Behavior alone leaves its running animation going; the
    // still states put the label and the mark at their end at once.
    StateGroup {
        states: State {
            when: !labelBehavior.enabled
            PropertyChanges { root.labelProgress: root.floated ? 1 : 0 }
        }
    }
    StateGroup {
        states: State {
            when: !markBehavior.enabled
            PropertyChanges { root.markProgress: root.shownValid ? 1 : 0 }
        }
    }

    Rectangle {
        id: frame
        width: root.width
        height: root.fieldHeight
        radius: root.radius
        color: root.focused ? root.focusFillColor : root.fillColor
        border.color: root.frameColor
        border.width: root.focused ? root.focusBorderWidth : root.borderWidth
        Behavior on color { id: fillTint; enabled: root.animated && root.presentable; ColorAnimation { duration: root.duration } }
        Behavior on border.color { id: borderTint; enabled: root.animated && root.presentable; ColorAnimation { duration: root.duration } }
        Behavior on border.width { id: borderGrow; enabled: root.animated && root.presentable; NumberAnimation { duration: root.duration } }
        states: State {
            when: !fillTint.enabled && !borderTint.enabled && !borderGrow.enabled
            PropertyChanges {
                target: frame
                color: root.focused ? root.focusFillColor : root.fillColor
                border.color: root.frameColor
                border.width: root.focused ? root.focusBorderWidth : root.borderWidth
            }
        }
    }

    // The label travels between its resting place and the caption line; it
    // stays on screen the whole time (it is never faded in or out).
    Text {
        id: labelText
        x: root.padding
        text: root.label
        textFormat: Text.PlainText
        font.pixelSize: root.labelSize + (root.floatLabelSize - root.labelSize) * root.labelProgress
        color: root.shownValid && root.tintWhenValid ? root.validColor
            : root.focused ? root.focusBorderColor
            : root.floated ? root.floatLabelColor : root.labelColor
        y: {
            const resting = (root.fieldHeight - root.labelSize * 1.3) / 2
            const caption = root.fieldHeight * 0.16
            return resting + (caption - resting) * root.labelProgress
        }
        Behavior on color { id: labelTint; enabled: root.animated && root.presentable; ColorAnimation { duration: root.duration } }
        states: State {
            when: !labelTint.enabled
            PropertyChanges {
                labelText.color: root.shownValid && root.tintWhenValid ? root.validColor
                    : root.focused ? root.focusBorderColor
                    : root.floated ? root.floatLabelColor : root.labelColor
            }
        }
    }

    Text {
        x: root.contentX
        y: root.contentY
        width: root.contentWidth
        height: root.contentHeight
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
        visible: root.text.length > 0
        text: root.text
        textFormat: Text.PlainText
        font.pixelSize: root.textSize
        font.weight: Font.DemiBold
        color: root.textColor
    }

    Rectangle {
        id: mark
        width: root.markSize
        height: root.markSize
        radius: width / 2
        x: root.width - root.padding - width
        y: (root.fieldHeight - height) / 2
        color: root.validColor
        visible: root.markProgress > 0.001
        scale: Math.max(0, root.markProgress)

        MotionCheckMark {
            anchors.centerIn: parent
            width: parent.width * 0.62
            height: width
            checked: root.shownValid
            color: root.markTickColor
            strokeWidth: Math.max(1.4, parent.width / 7)
            animated: root.animated
            duration: 160
            delay: Math.round(root.markDuration * 0.5)
        }
    }

    Text {
        id: hintText
        x: 4
        y: root.fieldHeight + 6
        visible: root.hint.length > 0
        text: root.hint
        textFormat: Text.PlainText
        font.pixelSize: root.hintSize
        color: root.hintColor
    }
}
