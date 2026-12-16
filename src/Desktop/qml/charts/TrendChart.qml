pragma ComponentBehavior: Bound

import QtQuick
import MentorRecorder 1.0

// Completion trend. Qt Graphs draws the bars when the module can be instantiated
// in this environment (main() probes it once and publishes `GraphsAvailable`);
// the hand-drawn TrendBars row is the fallback, so a deployment without the
// QtGraphs plugin still renders a usable chart.
Item {
    id: root

    property bool presentationActive: true
    property var buckets: []

    readonly property bool useGraphs: (typeof Runtime.graphsAvailable !== "undefined")
                                      && Runtime.graphsAvailable
    readonly property int maxCount: {
        let maxValue = 1
        for (let i = 0; i < buckets.length; ++i)
            maxValue = Math.max(maxValue, Number(buckets[i].count || 0))
        return maxValue
    }

    implicitHeight: 156

    // The bars spoke only to a pointer resting on them (review 2026-12-16). From the keyboard
    // the chart takes the focus, the arrows (Home / End) step through the bars and the bar
    // reached shows its tip; a screen reader hears that bar, or every bar before one is
    // reached. The owner names the chart.
    /// The bar reached from the keyboard, -1 for none.
    property int keyIndex: -1
    readonly property int shownKeyIndex: root.activeFocus && root.keyIndex < root.buckets.length ? root.keyIndex : -1
    function bucketText(bucket) {
        return qsTranslate("GraphsTrendChart", "%1 · %2 次").arg(bucket.label || "", bucket.count || 0)
    }
    function stepTo(index) {
        if (root.buckets.length > 0)
            root.keyIndex = Math.max(0, Math.min(root.buckets.length - 1, index))
    }
    activeFocusOnTab: root.buckets.length > 0
    onActiveFocusChanged: if (!root.activeFocus) root.keyIndex = -1
    Keys.onLeftPressed: root.stepTo(root.keyIndex < 0 ? root.buckets.length - 1 : root.keyIndex - 1)
    Keys.onRightPressed: root.stepTo(root.keyIndex < 0 ? root.buckets.length - 1 : root.keyIndex + 1)
    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_Home) root.stepTo(0)
        else if (event.key === Qt.Key_End) root.stepTo(root.buckets.length - 1)
        else event.accepted = false
    }
    Accessible.role: Accessible.Chart
    Accessible.description: root.shownKeyIndex >= 0 ? root.bucketText(root.buckets[root.shownKeyIndex])
                                                    : root.buckets.map(bucket => root.bucketText(bucket)).join("\n")

    Rectangle {
        objectName: "trendChartFocusRing"
        anchors.fill: parent
        anchors.margins: -2
        radius: Theme.radiusS
        color: "transparent"
        border.width: 2
        border.color: Theme.eorzea ? Theme.gold2 : Theme.accent
        visible: root.activeFocus
    }

    Loader {
        active: root.presentationActive
        anchors.fill: parent
        sourceComponent: root.useGraphs ? graphsChart : fallbackChart
    }

    Component {
        id: fallbackChart

        TrendBars {
            objectName: "completionTrendBars"
            buckets: root.buckets
            focusIndex: root.shownKeyIndex
        }
    }

    Component {
        id: graphsChart

        GraphsTrendChart {
            objectName: "completionTrendChart"
            buckets: root.buckets
            focusIndex: root.shownKeyIndex
            maxCount: root.maxCount
        }
    }
}
