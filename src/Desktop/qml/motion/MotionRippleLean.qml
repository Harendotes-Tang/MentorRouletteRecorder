import QtQuick

// One item's lean away from the drop line of a MotionDragRipple; use it as (one
// of) the item's transforms. It follows the ripple on a quick spring that
// barely overshoots and settles in about a quarter of a second, starting later
// the further the item is from the line, and springs home when the line goes.
Translate {
    id: root

    /// The list's MotionDragRipple.
    property MotionDragRipple group: null
    /// This item's index in the list.
    property int index: -1
    /// True for a vertical list (the lean is along y).
    property bool vertical: false
    property int duration: 250
    /// Easing.OutBack overshoot: how far past its place the item swings.
    property real overshoot: 1.4
    /// The lean now, along the list's axis.
    property real lean: 0
    readonly property real target: root.group ? root.group.offsetFor(root.index) : 0
    readonly property bool running: swing.running

    x: root.vertical ? 0 : root.lean
    y: root.vertical ? root.lean : 0

    onTargetChanged: {
        const to = root.target
        swing.stop()
        if (!root.group || !root.group.animated || root.duration <= 0) {
            root.lean = to
            return
        }
        wait.duration = to === 0 ? 0 : root.group.delayFor(root.index)
        move.from = root.lean
        move.to = to
        swing.start()
    }

    property SequentialAnimation swing: SequentialAnimation {
        PauseAnimation { id: wait }
        NumberAnimation {
            id: move
            target: root
            property: "lean"
            duration: root.duration
            easing.type: Easing.OutBack
            easing.overshoot: root.overshoot
        }
    }
}
