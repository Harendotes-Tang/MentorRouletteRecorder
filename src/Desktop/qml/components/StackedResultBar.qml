pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// The 12 px result-distribution bar: 2 px gaps between segments and a hairline
// frame in the eorzea style.
Rectangle {
    id: root

    property var buckets: []

    implicitHeight: Theme.eorzea ? 12 : 14
    radius: Theme.eorzea ? Theme.radiusXs : height / 2
    color: Theme.eorzea ? Theme.insetBackground : Theme.surfaceMuted
    border.width: Theme.eorzea ? 1 : 0
    border.color: Theme.border
    clip: true

    // Seen: the segments glide only on screen; on a hidden page or in a hidden window a
    // new share is there at once. A minimised window is hidden too, as for StatusPulse,
    // OverlayBar and HistoryFilterButton (review RV-QML-6).
    readonly property bool feedbackVisible: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    readonly property real totalCount: {
        let total = 0
        for (let i = 0; i < buckets.length; ++i)
            total += Number(buckets[i].count || 0)
        return total
    }

    RowLayout {
        anchors.fill: parent
        anchors.margins: Theme.eorzea ? 1 : 0
        spacing: Theme.eorzea ? 2 : 0

        // One segment per result kind, kept while the kinds stay the same, so a new
        // count widens or narrows the segment that is already there.
        Repeater {
            model: root.buckets.length

            delegate: Rectangle {
                id: segment
                objectName: "resultSegment"
                required property int index
                readonly property var entry: root.buckets[index] || ({})
                // The segment's share of the bar, eased to a new value.
                property real share: root.totalCount > 0 ? Number(entry.count || 0) / root.totalCount : 0
                Behavior on share {
                    enabled: Theme.motion && root.feedbackVisible
                    NumberAnimation { duration: Theme.motionTrendHeight; easing.type: Easing.Bezier; easing.bezierCurve: Theme.curveStandard }
                }

                Layout.fillHeight: true
                Layout.preferredWidth: root.width * segment.share
                color: Theme.token(segment.entry.color_token || "")
                visible: Layout.preferredWidth > 0
            }
        }
    }
}
