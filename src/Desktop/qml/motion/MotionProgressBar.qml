import QtQuick

// A progress bar whose fill glides to each new ratio (a download fed once a
// second reads as continuous). A negative ratio means "no figure yet": two
// bands chase along the track instead - a bright one that stretches out from
// the start and runs off the end, and a fainter one that follows half a cycle
// later, slows down past the middle and is overtaken by the next bright band.
// Colours and radius come from the host.
//   MotionProgressBar { animated: <motion allowed>; ratio: done / total }   // or ratio: -1
// Indeterminate mode reproduces UI Moments Issue 08, card 09 "Progress"
// ("Syncing files  12 of 40": the count stays still, the two bands move).
Rectangle {
    id: root

    // 0..1, or negative for indeterminate.
    property real ratio: 0
    property color fillColor: "#3b82f6"
    // The fainter band: fillColor at this opacity.
    property real secondaryOpacity: 0.45
    property bool animated: true
    property int duration: 300
    // One indeterminate cycle (bright band, then the faint one).
    property int period: 2000
    // Easing.Bezier control points (x1, y1, x2, y2, 1, 1).
    property var easingCurve: [0.2, 0.7, 0.2, 1.0, 1.0, 1.0]
    readonly property bool indeterminate: ratio < 0
    // A ratio that is no number (done / total with total 0) shows an empty bar.
    readonly property real targetRatio: isFinite(ratio) ? Math.max(0, Math.min(1, ratio)) : 0
    property real shownRatio: targetRatio
    // 0..1 through the current indeterminate cycle.
    property real sweep: 0
    readonly property bool gliding: glide.running
    readonly property bool sweeping: band.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    // Edges of the two bands (fractions of the track) read from the card, one
    // key per 1/20 of a cycle. The bright band lives for the first half of the
    // cycle; the faint one starts at the half and lives for 3/4 of a cycle, so
    // it ends under the next bright band.
    readonly property var primaryLeft: [0, 0, 0, 0, 0.07, 0.28, 0.48, 0.64, 0.76, 0.87, 1]
    readonly property var primaryRight: [0.05, 0.17, 0.27, 0.41, 0.59, 0.80, 1, 1, 1, 1, 1]
    readonly property var secondaryLeft: [0, 0, 0, 0, 0.03, 0.15, 0.26, 0.36, 0.42, 0.48, 0.52, 0.57, 0.59, 0.60, 0.61, 0.61]
    readonly property var secondaryRight: [0.05, 0.085, 0.15, 0.22, 0.32, 0.43, 0.54, 0.63, 0.69, 0.72, 0.73, 0.74, 0.74, 0.75, 0.75, 0.75]

    implicitHeight: 6
    radius: height / 2
    color: "#22888888"
    clip: true

    function keyed(keys, at) {
        const f = Math.max(0, Math.min(keys.length - 1, at))
        const i = Math.min(keys.length - 2, Math.floor(f))
        return keys[i] + (keys[i + 1] - keys[i]) * (f - i)
    }

    Behavior on shownRatio {
        id: glideBehavior
        enabled: root.animated && root.duration > 0 && root.presentable && !root.indeterminate
        NumberAnimation { id: glide; duration: root.duration; easing.type: Easing.Bezier; easing.bezierCurve: root.easingCurve }
    }
    // Disabling a Behavior alone leaves its current job running. Enter the
    // static state after it is disabled, so the bound value takes effect now.
    StateGroup {
        states: State {
            when: !glideBehavior.enabled
            PropertyChanges { root.shownRatio: root.targetRatio }
        }
    }
    NumberAnimation {
        id: band
        target: root
        property: "sweep"
        from: 0
        to: 1
        duration: root.period
        loops: Animation.Infinite
        running: root.indeterminate && root.animated && root.presentable
        // Still, the bright band rests where it covers the middle of the track.
        onStopped: root.sweep = 0.25
    }
    Component.onCompleted: if (!band.running) sweep = 0.25

    // Faint band, under the bright one.
    Rectangle {
        objectName: "motionProgressSecondary"
        readonly property real at: (root.sweep + 0.5) % 1 * 20
        readonly property real startEdge: root.keyed(root.secondaryLeft, at)
        readonly property real endEdge: root.keyed(root.secondaryRight, at)
        visible: root.indeterminate && root.sweeping && at <= 15
        opacity: root.secondaryOpacity
        height: parent.height
        radius: parent.radius
        color: root.fillColor
        width: Math.max(height, (endEdge - startEdge) * parent.width)
        x: Math.min(parent.width - width, startEdge * parent.width)
    }
    Rectangle {
        objectName: "motionProgressFill"
        readonly property real at: root.sweep * 20
        readonly property real startEdge: root.keyed(root.primaryLeft, at)
        readonly property real endEdge: root.keyed(root.primaryRight, at)
        height: parent.height
        radius: parent.radius
        color: root.fillColor
        visible: !root.indeterminate || at <= 10
        width: !root.indeterminate ? parent.width * root.shownRatio
               : Math.max(height, (endEdge - startEdge) * parent.width)
        x: !root.indeterminate ? 0 : Math.min(parent.width - width, startEdge * parent.width)
    }
}
