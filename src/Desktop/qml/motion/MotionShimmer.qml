pragma ComponentBehavior: Bound

import QtQuick

// Placeholder lines with a band of light crossing each of them: content is on
// its way and will take about this much room. Still when the host allows no
// motion or while hidden.
// Usage: MotionShimmer { width: 160; lines: [1.0, 0.6] }
// Reproduces the bars of UI Moments Issue 08, card 19 "Thinking": every 1 s a
// soft band crosses each bar from its left end to its own right end in ~600 ms
// (ease in-out), then rests ~400 ms; the second bar's band runs ~200 ms ahead of
// the first (`stagger: -200`). With `breathe` above 0 the bars also lengthen
// and shorten over `breathePeriod`, neighbouring bars in opposite phase (the
// card uses about 0.2 over 2 s). MotionThinking puts the whole card together.
Column {
    id: root

    // One entry per line: its width as a share of this item's width.
    property var lines: [1.0, 0.82, 0.6]
    property real lineHeight: 8
    property color color: "#22888888"
    property color highlightColor: "#55ffffff"
    property bool running: true
    property bool animated: true
    // One cycle: the band's crossing plus its rest (`pause`), in ms.
    property int period: 1000
    property int pause: 400
    // Offset of each next line's band, in ms; negative runs it earlier.
    property int stagger: -200
    // The band's width as a share of its line's width (at least 16 px).
    property real bandWidth: 0.4
    // How far each line's width swings (a share of this item's width), and how
    // long one swing takes. 0 keeps the widths still.
    property real breathe: 0
    property int breathePeriod: 2000
    // The first line's band position: -1 (left of the line) to 1 (past its end).
    property real sweep: -1
    // 0..1 through the current cycle and the current breath.
    property real cycle: 0
    property real breath: 0
    readonly property bool sweeping: pass.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property real crossing: period > 0 ? Math.max(0.05, Math.min(1, (period - pause) / period)) : 1

    // Where line `index`'s band is, 0..1 across it, or -1 while it rests.
    function bandAt(index) {
        if (!sweeping)
            return -1
        const shift = period > 0 ? index * stagger / period : 0
        const local = ((cycle - shift) % 1 + 1) % 1
        if (local >= crossing)
            return -1
        return (1 - Math.cos(local / crossing * Math.PI)) / 2
    }

    spacing: 8

    onCycleChanged: {
        const p = bandAt(0)
        sweep = p < 0 ? -1 : p * 2 - 1
    }

    NumberAnimation {
        id: pass
        target: root
        property: "cycle"
        from: 0
        to: 1
        duration: Math.max(1, root.period)
        loops: Animation.Infinite
        running: root.running && root.animated && root.presentable
        onStopped: { root.cycle = 0; root.sweep = -1 }
    }
    NumberAnimation {
        target: root
        property: "breath"
        from: 0
        to: 1
        duration: Math.max(1, root.breathePeriod)
        loops: Animation.Infinite
        running: root.sweeping && root.breathe > 0
        onStopped: root.breath = 0
    }

    Repeater {
        model: root.lines
        delegate: Rectangle {
            id: line
            required property var modelData
            required property int index
            readonly property real swing: root.breathe > 0 && root.sweeping
                ? root.breathe * Math.cos((root.breath + (index % 2) * 0.5) * Math.PI * 2) : 0
            readonly property real band: root.bandAt(index)
            width: root.width * Math.max(0, Math.min(1, Number(modelData) + swing))
            height: root.lineHeight
            radius: height / 2
            color: root.color
            clip: true

            Rectangle {
                visible: line.band >= 0
                width: Math.max(16, line.width * root.bandWidth)
                height: parent.height
                x: -width + (line.width + width) * Math.max(0, line.band)
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0.0; color: "transparent" }
                    GradientStop { position: 0.5; color: root.highlightColor }
                    GradientStop { position: 1.0; color: "transparent" }
                }
            }
        }
    }
}
