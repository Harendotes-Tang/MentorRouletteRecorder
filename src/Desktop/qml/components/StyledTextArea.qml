import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0

// `textarea.input`: same inset well as StyledTextField, wrapping and taller.
TextArea {
    renderType: Theme.bodyRenderType
    id: control

    selectByMouse: true
    wrapMode: TextEdit.Wrap
    // A table paste editor also accepts typed field separators.
    property bool acceptsTab: false
    Keys.onTabPressed: function(event) {
        if (control.acceptsTab)
            event.accepted = false
        else
            Theme.leaveOnTab(control, event)
    }
    // The contract allows 2000 characters; a pinned layout height must not
    // let the overflow paint over the rows below.
    clip: true
    color: Theme.textPrimary
    placeholderTextColor: Theme.textMuted
    font.pixelSize: Theme.fs(13)
    leftPadding: 10
    rightPadding: 10
    topPadding: 8
    bottomPadding: 8
    // The height follows the text, never the placeholder. Basic's TextArea also takes the
    // wrapped placeholder's height, which depends on the width; inside a ScrollView that
    // sits in a layout, the height then feeds back into the width, and Qt 6.12 reports a
    // binding loop on the placeholder's width. A ScrollView still stretches the area to
    // its own height, and fixed-height areas are unchanged.
    implicitHeight: Math.max(contentHeight + topPadding + bottomPadding,
                             implicitBackgroundHeight + topInset + bottomInset)

    background: Rectangle {
        radius: Theme.radiusS
        color: Theme.eorzea
               ? (Theme.dark ? "#47000000" : "#8cffffff")
               : (control.enabled && !control.readOnly ? Theme.surface : Theme.fill)
        border.width: 1
        border.color: control.activeFocus
                      ? (Theme.eorzea ? Theme.gold : Theme.accent)
                      : (control.hovered && control.enabled
                         ? Theme.neutral400
                         : (Theme.eorzea ? Theme.border : Theme.neutral300))
        // `.input:hover:not(:focus)`: neutral-400 in both styles, faded on --dur.
        Behavior on border.color { ColorAnimation { duration: Theme.motionControl } }

        // The area clips its children, so the classic focus ring sits inside the frame.
        Rectangle {
            anchors.fill: parent
            anchors.margins: 1
            radius: Math.max(0, parent.radius - 1)
            visible: !Theme.eorzea && control.activeFocus
            color: "transparent"
            border.width: 2
            border.color: Theme.accentMuted
        }
    }
}
