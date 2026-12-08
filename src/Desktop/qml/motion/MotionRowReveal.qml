import QtQuick

// One row of an opening list: it appears after `startDelay` (see `count` and
// `span`: lists of any length open in the same time), settling down `offset` px while it becomes opaque, so the rows of a dropdown
// resolve top to bottom. Put the row's content inside it.
//   delegate: MotionRowReveal { required property int index; row: index; shown: popup.visible; width: list.width; height: 30; Text { ... } }
// Reproduces the rows of UI Moments Issue 08, card 32 "Dropdown": as the panel
// opens the first row is readable after ~100 ms, the third after ~300 ms.
// `shown` false hides the row at once (the panel's own exit fades it out), so
// bind it to the popup's `visible`, which stays true while the exit plays.
Item {
    id: root

    // Position in the list, from the top. (Not `index`: a delegate's own
    // `index` would be shadowed by it.)
    property int row: 0
    property bool shown: false
    property bool animated: true
    property int delay: 40
    property int stagger: 60
    property int duration: 180
    // Every list takes the same time to open, however long it is: the last row
    // starts `span` ms after the first (the card's three rows: 2 x 60 ms), so the
    // whole reveal lasts delay + span + duration. Give `count`, the number of rows
    // being revealed, and the rows share the span evenly - a long list simply runs
    // its rows closer together. Without `count` the rows keep `stagger` and those
    // past the span all start with it.
    property int count: 0
    property int span: 120
    readonly property int startDelay: delay + (count > 1
        ? Math.round(span * Math.max(0, Math.min(row, count - 1)) / (count - 1))
        : (count === 1 ? 0 : Math.min(Math.max(0, row) * stagger, span)))
    // What a host waits for before treating the list as open.
    readonly property int totalDuration: delay + span + duration
    // Distance travelled downwards into place, in px.
    property real offset: 4
    // 0 = hidden above its place, 1 = in place.
    property real progress: 0
    readonly property bool revealing: reveal.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    opacity: progress
    transform: Translate { y: (root.progress - 1) * root.offset }

    function settle() {
        reveal.stop()
        if (!shown) {
            progress = 0
        } else if (!animated) {
            progress = 1
        } else {
            wait.duration = Math.max(0, startDelay)
            reveal.restart()
        }
    }

    Component.onCompleted: { if (shown && !animated) progress = 1; else if (shown) settle() }
    onShownChanged: settle()
    onAnimatedChanged: if (!animated) { reveal.stop(); progress = shown ? 1 : 0 }
    // Hidden or minimised mid-reveal: the row is in place at once. (A reveal is
    // still started for a row that is not visible yet: `shown` may follow a
    // popup's `visible` before the row itself is.)
    onPresentableChanged: if (!presentable && reveal.running) { reveal.stop(); progress = shown ? 1 : 0 }

    SequentialAnimation {
        id: reveal
        PropertyAction { target: root; property: "progress"; value: 0 }
        PauseAnimation { id: wait }
        NumberAnimation {
            target: root
            property: "progress"
            to: 1
            duration: root.duration
            easing.type: Easing.OutCubic
        }
    }
}
