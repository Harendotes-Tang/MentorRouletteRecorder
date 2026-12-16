pragma ComponentBehavior: Bound

import QtQuick
import MentorRecorder 1.0

Item {
    id: root

    property var buckets: []
    /// The bar under the pointer, -1 for none.
    property int hoveredIndex: -1
    /// The bar reached from the keyboard (TrendChart), -1 for none. Its tip shows, an empty
    /// day's included: the keyboard has no other way to say where it is.
    property int focusIndex: -1
    // The bars glide only while they can be seen (a hidden window or item lands at once).
    readonly property bool feedbackVisible: visible && (!Window.window || Window.window.visible)

    implicitHeight: 156
    // Delay between neighbouring bars when the counts change (card 07).
    readonly property real stagger: buckets.length > 1 ? Math.min(40, 240 / (buckets.length - 1)) : 0

    function countAt(index) {
        return index >= 0 && index < buckets.length ? Number(buckets[index].count || 0) : 0
    }

    readonly property int maxCount: {
        let maxValue = 1
        for (let i = 0; i < buckets.length; ++i)
            maxValue = Math.max(maxValue, Number(buckets[i].count || 0))
        return maxValue
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 18
        height: 1
        color: Theme.eorzea ? Theme.gold3 : Theme.border
    }

    Row {
        id: bars

        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 19
        spacing: 4

        // One slot per day, kept while the number of days stays the same, so a new
        // count grows or shrinks the bar that is already there.
        Repeater {
            model: root.buckets.length

            delegate: Item {
                id: bucket
                required property int index
                readonly property var entry: root.buckets[index] || ({})
                // The bar's share of the tallest day, eased to a new value. UI Moments
                // card 07: the bars set off one after another from left to right, the
                // whole spread kept to ~240 ms however many days there are.
                property real share: Number(entry.count || 0) / root.maxCount
                Behavior on share {
                    enabled: Theme.motion && root.feedbackVisible
                    SequentialAnimation {
                        PauseAnimation { duration: Math.round(bucket.index * root.stagger) }
                        NumberAnimation { duration: Theme.motionTrendHeight; easing.type: Easing.OutCubic }
                    }
                }

                width: root.buckets.length > 0
                       ? (bars.width - bars.spacing * (root.buckets.length - 1)) / root.buckets.length
                       : 0
                height: bars.height

                Rectangle {
                    id: bar

                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: Math.max(2, parent.height * bucket.share)
                    radius: Theme.radiusXxs
                    readonly property color classicColor: hover.hovered ? Theme.accentStrong
                                                                       : Theme.accent
                    opacity: hover.hovered ? 1.0 : (Theme.eorzea ? 0.92 : 1.0)

                    gradient: Gradient {
                        GradientStop {
                            position: 0.0
                            color: Theme.eorzea ? Theme.barFillEnd : bar.classicColor
                        }
                        GradientStop {
                            position: 1.0
                            color: Theme.eorzea ? Theme.barFillStart : bar.classicColor
                        }
                    }
                }

                HoverHandler {
                    id: hover
                    onHoveredChanged: {
                        if (hovered) root.hoveredIndex = bucket.index
                        else if (root.hoveredIndex === bucket.index) root.hoveredIndex = -1
                    }
                }
            }
        }
    }

    ChartTip {
        id: tip
        objectName: "trendTip"
        // The last bucket stays in place while the bubble fades out.
        property int index: 0
        readonly property var bucket: index < root.buckets.length ? root.buckets[index] : ({})
        readonly property real slot: root.buckets.length > 0
                                     ? (bars.width + bars.spacing) / root.buckets.length : 0
        // An empty day has no bar to explain: nothing is shown over it.
        shown: root.countAt(root.hoveredIndex) > 0 || (root.hoveredIndex < 0 && root.focusIndex >= 0)
        // A day under a resting pointer that gains a count shows its own figures, not
        // those of the bar last hovered (audit 2026-11-20, K2-5).
        onShownChanged: if (shown) tip.index = root.hoveredIndex >= 0 ? root.hoveredIndex : root.focusIndex
        text: qsTr("%1 · %2 次").arg(bucket.label || "", bucket.count || 0)
        barCenter: bars.x + index * slot + (slot - bars.spacing) / 2
        barTop: bars.y + bars.height * (1 - Number(bucket.count || 0) / root.maxCount)
    }
    onHoveredIndexChanged: if (countAt(hoveredIndex) > 0) tip.index = hoveredIndex
    onFocusIndexChanged: if (hoveredIndex < 0 && focusIndex >= 0) tip.index = focusIndex

    Text {
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        textFormat: Text.PlainText
        text: root.buckets.length > 0 ? (root.buckets[0].label || "") : ""
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(11)
        font.family: Theme.figureFamily
        font.weight: Theme.figureWeight(false)
        font.features: ({ "tnum": 1 })
    }

    Text {
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        textFormat: Text.PlainText
        text: root.buckets.length > 0 ? (root.buckets[root.buckets.length - 1].label || "") : ""
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(11)
        font.family: Theme.figureFamily
        font.weight: Theme.figureWeight(false)
        font.features: ({ "tnum": 1 })
    }
}
