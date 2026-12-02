import QtQuick

// The "on" colour of a switch as ink held in the knob: at progress 0 it is the
// resting knob's box (hidden under the knob), at 1 it covers the whole track.
// Lay it over the track, under the knob, and animate `progress` in the host.
Rectangle {
    id: root

    // 0 = off, 1 = on.
    property real progress: 0
    // The knob's box at rest in the off position, in the track's coordinates.
    property real restX: 2
    property real restY: 2
    property real restSize: 16
    property real restRadius: restSize / 2
    // The track.
    property real fullWidth: parent ? parent.width : 0
    property real fullHeight: parent ? parent.height : 0
    property real fullRadius: fullHeight / 2

    visible: progress > 0
    x: restX * (1 - progress)
    y: restY * (1 - progress)
    width: restSize + (fullWidth - restSize) * progress
    height: restSize + (fullHeight - restSize) * progress
    radius: restRadius + (fullRadius - restRadius) * progress
}
