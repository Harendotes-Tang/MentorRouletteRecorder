import QtQuick
import MentorRecorder 1.0

// The part of a group's gliding plate (ChoiceGlide) that lies over one option, drawn inside
// that option above its own fill and under its content: the option's fill would otherwise
// hide the plate passing beneath it. Declare it as the option's first child.
Item {
    id: window

    property ChoiceGlide glide: null
    // The option this window belongs to (its parent).
    readonly property Item option: parent
    readonly property rect box: window.glide ? window.glide.boxOf(window.option) : Qt.rect(0, 0, 0, 0)

    anchors.fill: parent
    clip: true
    visible: !!window.glide && window.glide.coverOf(window.option) > 0

    Rectangle {
        x: window.glide ? window.glide.leftEdge - window.box.x : 0
        y: window.glide ? window.glide.topEdge - window.box.y : 0
        width: window.glide ? window.glide.width : 0
        height: window.glide ? window.glide.height : 0
        radius: window.glide ? window.glide.radius : 0
        color: window.glide ? window.glide.color : "transparent"
        border.width: window.glide ? window.glide.border.width : 0
        border.color: window.glide ? window.glide.border.color : "transparent"
    }
}
