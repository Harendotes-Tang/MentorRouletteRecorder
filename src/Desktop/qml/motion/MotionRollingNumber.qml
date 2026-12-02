pragma ComponentBehavior: Bound

import QtQuick

// A figure whose changed characters roll one line, like a counter wheel: up
// when the number grew, down when it fell. Characters that stay keep still, and
// nothing is scaled or faded - a glyph only travels its own height behind the
// line's clip. Characters are matched from the right, so 99 -> 100 rolls the
// units and tens in place and the new hundred in beside them.
//
// Host contract (MotionKit): bind `animated` to the application's own "motion
// allowed" switch and give `duration`, `color` and `font` from its theme.
Item {
    id: root

    property string text: ""
    property alias font: probe.font
    property color color: "black"
    // Where the figure sits in a wider item: Text.AlignLeft or Text.AlignHCenter.
    property int horizontalAlignment: Text.AlignLeft
    property bool animated: true
    property int duration: 320
    // Easing.Bezier control points (x1, y1, x2, y2, 1, 1).
    property var easingCurve: [0.2, 0.7, 0.2, 1.0, 1.0, 1.0]

    // What is drawn: `shown` rolls in over `previous` while phase runs 0 -> 1.
    property string shown: ""
    property string previous: ""
    property int direction: 1
    property real phase: 1
    readonly property bool rolling: roll.running
    readonly property var glyphs: Array.from(shown)
    readonly property var previousGlyphs: Array.from(previous)
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    implicitWidth: cells.implicitWidth
    implicitHeight: probe.implicitHeight
    baselineOffset: probe.baselineOffset
    // A figure wider than its place is cut at the edge rather than drawn over
    // its neighbour.
    clip: implicitWidth > width

    function figure(value) {
        const number = parseFloat(value.replace(/,/g, ""))
        return isFinite(number) ? number : NaN
    }

    function show(next) {
        if (next === shown)
            return
        const from = figure(shown)
        direction = figure(next) < from ? -1 : 1
        previous = shown
        shown = next
        // The first figure, and one that changes unseen, is simply there.
        if (animated && duration > 0 && presentable && previous.length > 0)
            roll.restart()
        else
            roll.stop()
    }

    onTextChanged: show(text)
    Component.onCompleted: show(text)
    onPresentableChanged: if (!presentable) roll.stop()
    onAnimatedChanged: if (!animated) roll.stop()

    NumberAnimation {
        id: roll
        target: root
        property: "phase"
        from: 0
        to: 1
        duration: root.duration
        easing.type: Easing.Bezier
        easing.bezierCurve: root.easingCurve
        onStopped: root.phase = 1
    }

    // Measures the line; the cells below draw it.
    Text {
        id: probe
        visible: false
        text: "0"
    }

    Row {
        id: cells
        height: root.implicitHeight
        x: root.horizontalAlignment === Text.AlignHCenter ? Math.round((root.width - width) / 2) : 0
        layoutDirection: Qt.RightToLeft

        Repeater {
            model: Math.max(root.glyphs.length, root.rolling ? root.previousGlyphs.length : 0)

            delegate: Item {
                id: cell

                required property int index
                // Counted from the right-hand end of each string.
                readonly property string current: root.glyphs[root.glyphs.length - 1 - index] || ""
                readonly property string former: root.previousGlyphs[root.previousGlyphs.length - 1 - index] || ""
                readonly property bool moving: root.rolling && current !== former

                width: Math.max(incoming.implicitWidth, moving ? outgoing.implicitWidth : 0)
                height: cells.height
                clip: moving

                Text {
                    id: incoming
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: cell.moving ? root.direction * (1 - root.phase) * cell.height : 0
                    text: cell.current
                    textFormat: Text.PlainText
                    font: probe.font
                    color: root.color
                }
                Text {
                    id: outgoing
                    anchors.horizontalCenter: parent.horizontalCenter
                    visible: cell.moving
                    y: -root.direction * root.phase * cell.height
                    text: cell.former
                    textFormat: Text.PlainText
                    font: probe.font
                    color: root.color
                }
            }
        }
    }
}
