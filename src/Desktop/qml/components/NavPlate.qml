import QtQuick
import MentorRecorder 1.0

// The plate behind the sidebar's current page, drawn once and slid from entry to
// entry (owner, 2026-11-19): it eases into place instead of one plate vanishing
// and another appearing. The same look as NavItem's own plate: accent-100 in the
// classic theme, the gold gradient with its 2 px bar in eorzea.
Rectangle {
    id: plate

    /// The entry of the current page; null when that page has no entry here.
    property Item target: null
    /// Slides only between two entries: the first placement, and one after the
    /// plate was hidden, are immediate.
    property bool settled: false

    // UI Moments card 02 (motion/MotionSelectionSlide, reproduced per edge so
    // the site's `target` API stays and a change lands at once under reduced
    // motion, in the same frame): the edge in front leaves first and the one
    // behind follows `lag` ms later, so the plate stretches along the way and
    // lands a touch past the entry before it settles. Duration, lag and curve are
    // the kit's defaults (MotionKit 0.6.2: about 4 % past the entry).
    readonly property int duration: 300
    readonly property int lag: 20
    readonly property var easingCurve: [0.3, 0.8, 0.2, 1.18, 1.0, 1.0]
    property real topEdge: target ? target.y : 0
    property real bottomEdge: target ? target.y + target.height : 0

    visible: target !== null
    y: topEdge
    height: bottomEdge - topEdge
    radius: Theme.radiusS
    color: Theme.eorzea ? "transparent" : Theme.accentMuted
    onTargetChanged: {
        if (!target) settled = false
        else Qt.callLater(function() { plate.settled = plate.target !== null })
    }

    Behavior on topEdge {
        id: topMotion
        enabled: plate.settled && Theme.motion
        SequentialAnimation {
            // Moving up, the top edge leads; moving down, it trails.
            PauseAnimation { duration: topMotion.targetValue < plate.y ? 0 : plate.lag }
            NumberAnimation { duration: plate.duration; easing.type: Easing.Bezier; easing.bezierCurve: plate.easingCurve }
        }
    }
    Behavior on bottomEdge {
        id: bottomMotion
        enabled: plate.settled && Theme.motion
        SequentialAnimation {
            PauseAnimation { duration: bottomMotion.targetValue > plate.y + plate.height ? 0 : plate.lag }
            NumberAnimation { duration: plate.duration; easing.type: Easing.Bezier; easing.bezierCurve: plate.easingCurve }
        }
    }

    Rectangle {
        anchors.fill: parent
        radius: parent.radius
        visible: Theme.eorzea
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0.0; color: Theme.navActiveStart }
            GradientStop { position: 1.0; color: Theme.navActiveEnd }
        }
    }
    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.topMargin: 4
        anchors.bottomMargin: 4
        width: 2
        visible: Theme.eorzea
        color: Theme.gold2
        Rectangle {
            anchors.centerIn: parent
            width: 6
            height: parent.height + 4
            color: Theme.gold
            opacity: 0.28
        }
    }
}
