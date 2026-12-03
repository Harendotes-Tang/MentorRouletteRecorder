pragma ComponentBehavior: Bound

import QtQuick

// A figure whose changed characters roll one line, like a counter wheel: up
// when the number grew, down when it fell. Characters that stay keep still, and
// nothing is scaled or faded - a glyph only travels its own height behind the
// line's clip. Only the run between the unchanged start and the unchanged end
// rolls, matched from its right, so 99 -> 100 rolls the units and tens in place
// and the new hundred in beside them, and in "3 of 9 done" -> "3 of 10 done"
// only the figure moves.
//
// At rest the text is one plain Text (kerning intact, elided with `elide` when
// it is wider than the item); glyph by glyph only while a change rolls. Text
// that does not fit the item (`fits` false), before or after a change, never
// rolls: it changes at once and stays elided (cut at the edge with
// Text.ElideNone), so it looks the same at rest and during a change. The
// implicit width is always the whole Text's, rolling or not, so a host that
// sizes the item by it sees one width per text, not a second one per roll.
// Assistive technology reads the whole text once (`Accessible.name`, which a
// host may override), never the drawn characters.
//
// Host contract (MotionKit): bind `animated` to the application's own "motion
// allowed" switch and give `duration`, `color` and `font` from its theme.
Item {
    id: root

    property string text: ""
    property alias font: probe.font
    property color color: "black"
    // Where the figure sits in a wider item: Text.AlignLeft, AlignHCenter or AlignRight.
    property int horizontalAlignment: Text.AlignLeft
    // How text wider than the item ends at rest (Text.ElideNone cuts it at the edge).
    property int elide: Text.ElideRight
    property bool animated: true
    property int duration: 320
    // Easing.Bezier control points (x1, y1, x2, y2, 1, 1).
    property var easingCurve: [0.2, 0.7, 0.2, 1.0, 1.0, 1.0]

    // What is drawn: `shown` rolls in over `previous` while phase runs 0 -> 1.
    property string shown: ""
    property string previous: ""
    property int direction: 1
    property real phase: 1
    // The shown text fits the item. Read live, so a host whose layout catches
    // up with a longer text on its next polish still sees the roll.
    readonly property bool fits: still.implicitWidth <= width
    // A change is being drawn rolling (never while the text does not fit).
    readonly property bool rolling: roll.running && fits
    readonly property var glyphs: Array.from(shown)
    readonly property var previousGlyphs: Array.from(previous)
    // The change split into an unchanged start, the rolling run (new and old
    // characters) and an unchanged end; set by show().
    property string head: ""
    property string tail: ""
    property var runGlyphs: []
    property var previousRunGlyphs: []
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    implicitWidth: still.implicitWidth
    implicitHeight: probe.implicitHeight
    baselineOffset: probe.baselineOffset
    // Text wider than the item: elided by the Text, and cut at the edge with
    // Text.ElideNone rather than drawn over the neighbour.
    clip: !fits

    Accessible.role: Accessible.StaticText
    Accessible.name: root.text

    function figure(value) {
        const number = parseFloat(value.replace(/,/g, ""))
        return isFinite(number) ? number : NaN
    }

    function split(before, after) {
        const a = Array.from(before), b = Array.from(after)
        let start = 0
        while (start < a.length && start < b.length && a[start] === b[start])
            ++start
        let end = 0
        while (end < a.length - start && end < b.length - start
               && a[a.length - 1 - end] === b[b.length - 1 - end])
            ++end
        head = b.slice(0, start).join("")
        tail = b.slice(b.length - end).join("")
        runGlyphs = b.slice(start, b.length - end)
        previousRunGlyphs = a.slice(start, a.length - end)
    }

    function show(next) {
        if (next === shown)
            return
        // What was on screen until now: the old text, whole or elided.
        const oldFits = fits
        const from = figure(shown)
        direction = figure(next) < from ? -1 : 1
        previous = shown
        shown = next
        split(previous, shown)
        // The first figure, one that changes unseen, and one changing from an
        // elided text are simply there.
        if (animated && duration > 0 && presentable && previous.length > 0 && oldFits)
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

    // Measures the line; never read out.
    Text {
        id: probe
        visible: false
        text: "0"
        Accessible.ignored: true
    }

    // At rest: the whole text as one Text.
    Text {
        id: still
        visible: !root.rolling
        width: root.width
        text: root.shown
        textFormat: Text.PlainText
        elide: root.elide
        horizontalAlignment: root.horizontalAlignment
        font: probe.font
        color: root.color
        Accessible.ignored: true
    }

    // While a change rolls: unchanged start, rolling cells, unchanged end.
    Row {
        id: line
        visible: root.rolling
        height: root.implicitHeight
        x: root.horizontalAlignment === Text.AlignHCenter ? Math.round((root.width - width) / 2)
            : root.horizontalAlignment === Text.AlignRight ? root.width - width : 0

        Text {
            text: root.head
            textFormat: Text.PlainText
            font: probe.font
            color: root.color
            Accessible.ignored: true
        }

        Row {
            id: cells
            height: line.height
            layoutDirection: Qt.RightToLeft

            Repeater {
                model: Math.max(root.runGlyphs.length, root.rolling ? root.previousRunGlyphs.length : 0)

                delegate: Item {
                    id: cell

                    required property int index
                    // Counted from the right-hand end of each run.
                    readonly property string current: root.runGlyphs[root.runGlyphs.length - 1 - index] || ""
                    readonly property string former: root.previousRunGlyphs[root.previousRunGlyphs.length - 1 - index] || ""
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
                        Accessible.ignored: true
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
                        Accessible.ignored: true
                    }
                }
            }
        }

        Text {
            text: root.tail
            textFormat: Text.PlainText
            font: probe.font
            color: root.color
            Accessible.ignored: true
        }
    }
}
