import QtQuick
import MentorRecorder 1.0

// The 8 px horizontal count bar of the 副本统计 / 职业统计 pages:
// an inset track with a hairline frame and a square gold-3 -> gold-2 fill.
Rectangle {
    id: root

    property real ratio: 0
    // The fill glides to a new ratio instead of jumping (a download bar fed once a
    // second, a count that grew). With growsIn it also rises from nothing when the
    // bar is created, `delay` ms late, so a column of bars fills one after another;
    // grow() replays that for a bar that already exists.
    property bool growsIn: false
    property int delay: 0
    readonly property bool feedbackVisible: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property real targetRatio: Math.max(0, Math.min(1, ratio))
    property real shownRatio: 0
    property bool initialized: false
    property real grown: 1
    readonly property bool growing: entrance.running
    NumberAnimation {
        id: advance
        target: root
        property: "shownRatio"
        duration: Theme.motionTrendHeight
        easing.type: Easing.Bezier
        easing.bezierCurve: Theme.curveStandard
    }
    onTargetRatioChanged: {
        if (!initialized) return
        advance.stop()
        if (animationAllowed) {
            advance.to = targetRatio
            advance.start()
        } else {
            shownRatio = targetRatio
        }
    }
    SequentialAnimation {
        id: entrance
        PauseAnimation { duration: root.delay }
        NumberAnimation { target: root; property: "grown"; from: 0; to: 1; duration: Theme.motionTrendHeight; easing.type: Easing.Bezier; easing.bezierCurve: Theme.curveStandard }
        onStopped: root.grown = 1
    }
    /// Rise from nothing again, `delay` ms late: a page entered with its bars already built.
    function grow() {
        if (!animationAllowed)
            return
        entrance.stop()
        grown = 0
        entrance.start()
    }
    /// The delay of the bar at \a index in a column of \a count that fills within
    /// Theme.motionListReveal however long it is: the last bar starts as late as still
    /// lets it finish in time.
    function staggered(index, count) {
        return Math.round(Math.min(index, count - 1) / Math.max(1, count)
                          * Math.max(0, Theme.motionListReveal - Theme.motionTrendHeight))
    }
    Component.onCompleted: {
        shownRatio = targetRatio
        initialized = true
        if (growsIn) grow()
    }
    readonly property bool animationAllowed: feedbackVisible && Theme.motion
    onAnimationAllowedChanged: {
        if (!animationAllowed && initialized) {
            entrance.stop()
            advance.stop()
            shownRatio = targetRatio
        }
    }

    implicitHeight: 8
    radius: Theme.eorzea ? Theme.radiusXxs : 4
    color: Theme.eorzea ? Theme.insetBackgroundStrong : Theme.fill
    border.width: Theme.eorzea ? 1 : 0
    border.color: Theme.border
    clip: true

    Rectangle {
        id: fill

        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.margins: Theme.eorzea ? 1 : 0
        width: Math.max(0, (parent.width - (Theme.eorzea ? 2 : 0))
                        * root.shownRatio * root.grown)
        radius: Theme.eorzea ? 0 : parent.radius

        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop {
                position: 0.0
                color: Theme.eorzea ? Theme.barFillStart : Theme.accent
            }
            GradientStop {
                position: 1.0
                color: Theme.eorzea ? Theme.barFillEnd : Theme.accent
            }
        }
    }
}
