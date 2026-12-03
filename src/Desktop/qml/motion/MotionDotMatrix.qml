pragma ComponentBehavior: Bound
import QtQuick

// A grid of small dots that a wave crosses from one corner to the other: each
// dot swells into a lit rounded square, holds a moment and shrinks back, its
// neighbours a beat later. An idle / "working" indicator.
//
//     MotionDotMatrix { running: busy; color: "#f2b8e6" }
//
// Reproduces UI Moments Issue 08, card 01 "Dot Matrix": 3 x 3 dots, the wave
// runs along the diagonals from top-left to bottom-right (one diagonal about
// every 170 ms), each dot rises in ~250 ms, holds ~200 ms, falls in ~400 ms;
// a new wave starts every 2 s.
//
// Host contract (MotionKit): bind `animated` to the application's own "motion
// allowed" switch. With `animated` false, or while hidden, all dots rest.
Item {
    id: root

    property int rows: 3
    property int columns: 3
    // Resting dot (a circle) and the lit square at the crest of the wave.
    property real dotSize: 10
    property real peakSize: 22
    property real peakRadius: 7
    // Centre-to-centre distance between neighbouring dots.
    property real spacing: 38
    property color color: "#f2b8e6"
    property color idleColor: "#55565c"
    // "diagonal" (corner to corner), "rows" (top to bottom), "columns" (left to right).
    property string wave: "diagonal"
    property bool running: true
    property bool animated: true
    // One wave every `period` ms; `stagger` between successive diagonals / rows.
    property int period: 2000
    property int stagger: 170
    property int rise: 250
    property int hold: 200
    property int fall: 400

    // Milliseconds into the current wave.
    property real clock: 0
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property bool active: running && animated && presentable && period > 0

    implicitWidth: (columns - 1) * spacing + peakSize
    implicitHeight: (rows - 1) * spacing + peakSize

    // 0 = resting dot, 1 = fully lit square, for the dot whose wave step is `step`.
    function level(step) {
        if (!active)
            return 0
        const local = clock - step * stagger
        if (local <= 0)
            return 0
        if (local < rise) {
            const t = local / rise
            return 1 - Math.pow(1 - t, 3)
        }
        if (local < rise + hold)
            return 1
        if (local < rise + hold + fall) {
            const t = (local - rise - hold) / fall
            return 1 - (t < 0.5 ? 2 * t * t : 1 - Math.pow(-2 * t + 2, 2) / 2)
        }
        return 0
    }

    function mix(a, b, t) {
        return Qt.rgba(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
                       a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t)
    }

    onActiveChanged: if (!active) clock = 0

    NumberAnimation {
        target: root
        property: "clock"
        from: 0
        to: root.period
        duration: root.period
        loops: Animation.Infinite
        running: root.active
    }

    Repeater {
        model: root.rows * root.columns

        delegate: Rectangle {
            required property int index
            readonly property int row: Math.floor(index / root.columns)
            readonly property int column: index % root.columns
            readonly property int step: root.wave === "rows" ? row
                                      : root.wave === "columns" ? column
                                      : row + column
            readonly property real lit: root.level(step)
            readonly property real centreX: root.width / 2 + (column - (root.columns - 1) / 2) * root.spacing
            readonly property real centreY: root.height / 2 + (row - (root.rows - 1) / 2) * root.spacing

            width: root.dotSize + (root.peakSize - root.dotSize) * lit
            height: width
            x: centreX - width / 2
            y: centreY - height / 2
            radius: root.dotSize / 2 + (root.peakRadius - root.dotSize / 2) * lit
            color: root.mix(root.idleColor, root.color, lit)
            antialiasing: true
        }
    }
}
