import QtQuick

// The faint, thin line in the gap where a carried item will land
// (MotionDragRipple). It grows from its middle when it appears and glides from
// gap to gap. Place it in the list's own coordinates: `position` is the gap's
// middle along the list's axis; the host sets the other coordinate and `length`.
// Keep `shown` false over the carried item's own slot (MotionDragRipple.active).
// A line that is not shown stays where it was while it shrinks away, whatever
// `position` becomes meanwhile. With `animated` false the line is simply there,
// which is all that is left of the effect under reduced motion.
Item {
    id: root

    property bool animated: true
    property bool shown: false
    /// True for a vertical list: the line then lies horizontally.
    property bool vertical: false
    /// The gap's middle along the list's axis.
    property real position: 0
    property real length: 24
    property real thickness: 2
    /// About 15% of the text colour reads as a hint, not as a border.
    property color color: "#26000000"
    property int growDuration: 160
    property int glideDuration: 140
    /// 0..1: how much of its length the line has reached.
    property real growth: root.shown ? 1 : 0
    readonly property bool gliding: glide.running

    width: root.vertical ? root.length : root.thickness
    height: root.vertical ? root.thickness : root.length
    visible: root.growth > 0

    Binding { target: root; property: "x"; value: root.along; when: !root.vertical }
    Binding { target: root; property: "y"; value: root.along; when: root.vertical }

    /// Where the line is drawn along the axis; it trails `position` while gliding.
    property real along: 0
    function follow() {
        if (root.shown)
            root.along = root.position - root.thickness / 2
    }
    onPositionChanged: root.follow()
    onShownChanged: root.follow()
    Component.onCompleted: root.follow()

    Behavior on growth {
        enabled: root.animated
        NumberAnimation { duration: root.growDuration; easing.type: Easing.OutCubic }
    }
    // A line that is not on screen yet appears in its gap; it does not fly in.
    Behavior on along {
        enabled: root.animated && root.shown && root.growth > 0
        NumberAnimation { id: glide; duration: root.glideDuration; easing.type: Easing.OutCubic }
    }

    Rectangle {
        anchors.centerIn: parent
        width: root.vertical ? root.length * root.growth : root.thickness
        height: root.vertical ? root.thickness : root.length * root.growth
        radius: root.thickness / 2
        color: root.color
    }
}
