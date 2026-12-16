import QtQuick
import QtGraphs
import MentorRecorder 1.0

// Qt Graphs rendering of the completion trend. Loaded only when main() has
// verified that QtGraphs can be instantiated in this environment.
Item {
    id: root

    property var buckets: []
    property int maxCount: 1
    /// The bar reached from the keyboard (TrendChart), -1 for none. Its tip shows, an empty
    /// day's included: the keyboard has no other way to say where it is.
    property int focusIndex: -1
    /// The bars are moving (TrendMotionLayer draws them meanwhile).
    readonly property bool transitionRunning: motion.running
    readonly property alias motionLayer: motion

    // Computed from the buckets: `maxCount` is bound by the owner to the same
    // buckets, but in an order the change handler below cannot rely on.
    readonly property int axisMax: {
        let maxValue = 1
        for (let i = 0; i < buckets.length; ++i)
            maxValue = Math.max(maxValue, Number(buckets[i].count || 0))
        return maxValue
    }

    function countAt(index) {
        return index >= 0 && index < buckets.length ? Number(buckets[index].count || 0) : 0
    }

    function seriesOf(list) {
        const out = []
        for (let i = 0; i < list.length; ++i) {
            // Place calendar slots on a neutral axis, independent of clock
            // changes or the computer's time zone.
            out.push({ t: Date.parse(list[i].start_day ? list[i].start_day + "T00:00:00Z"
                                                     : String(list[i].start_utc || "")),
                       count: Number(list[i].count || 0) })
        }
        return out
    }

    // The same maximum as axisMax, read straight off the series: a change handler
    // runs before the bindings that depend on the same property.
    function maxOf(series) {
        let maxValue = 1
        for (let i = 0; i < series.length; ++i)
            maxValue = Math.max(maxValue, series[i].count)
        return maxValue
    }

    function adoptBuckets() {
        const series = root.seriesOf(root.buckets)
        motion.accept(series, root.maxOf(series))
    }

    onBucketsChanged: root.adoptBuckets()
    Component.onCompleted: root.adoptBuckets()

    readonly property var categories: {
        const out = []
        for (let i = 0; i < buckets.length; ++i)
            out.push(String(buckets[i].label || ""))
        return out
    }

    readonly property var values: {
        const out = []
        for (let i = 0; i < buckets.length; ++i)
            out.push(Number(buckets[i].count || 0))
        return out
    }

    GraphsView {
        id: view

        anchors.fill: parent
        anchors.bottomMargin: 18
        // While the motion layer draws the bars, Qt Graphs' own are hidden.
        opacity: motion.running ? 0 : 1

        theme: GraphsTheme {
            colorScheme: Theme.dark ? GraphsTheme.ColorScheme.Dark
                                    : GraphsTheme.ColorScheme.Light
            backgroundVisible: false
            plotAreaBackgroundVisible: false
            gridVisible: false
            labelsVisible: false
            seriesColors: [Theme.eorzea ? Theme.barFillEnd : Theme.accent]
            borderColors: [Theme.eorzea ? Theme.barFillStart : Theme.accent]
            borderWidth: 0
            labelTextColor: Theme.textSecondary
        }

        axisX: BarCategoryAxis {
            categories: root.categories
            visible: false
            gridVisible: false
            labelsVisible: false
            lineVisible: false
        }

        axisY: ValueAxis {
            min: 0
            max: root.axisMax
            visible: false
            gridVisible: false
            labelsVisible: false
            lineVisible: false
        }

        BarSeries {
            id: series
            barWidth: 0.82
            labelsVisible: false

            BarSet {
                values: root.values
            }
        }
    }

    // Laid exactly over the plot area, so its bars land on Qt Graphs' pixels.
    TrendMotionLayer {
        id: motion

        x: view.x + view.plotArea.x
        y: view.y + view.plotArea.y
        width: view.plotArea.width
        height: view.plotArea.height
        barRatio: series.barWidth
        barColor: Theme.eorzea ? Theme.barFillEnd : Theme.accent
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 18
        height: 1
        color: Theme.eorzea ? Theme.gold3 : Theme.border
    }

    // Bars are drawn by the scene graph, so the tip is driven from the pointer
    // position rather than from a per-bar hover handler.
    MouseArea {
        id: hoverArea
        objectName: "trendHoverArea"

        // GraphsView reserves margins even when axis labels are hidden. Use
        // the same plot rectangle as the rendered bars, not the whole view.
        x: view.x + view.plotArea.x
        y: view.y + view.plotArea.y
        width: view.plotArea.width
        height: view.plotArea.height
        hoverEnabled: true
        acceptedButtons: Qt.NoButton

        readonly property int index: (root.buckets.length > 0 && width > 0 && height > 0
                                      && containsMouse && mouseX >= 0 && mouseX < width
                                      && mouseY >= 0 && mouseY < height && !motion.running)
                                     ? Math.min(root.buckets.length - 1,
                                                Math.max(0, Math.floor(mouseX / (width / root.buckets.length))))
                                     : -1
    }

    ChartTip {
        id: tip
        objectName: "trendTip"
        // The last bucket stays in place while the bubble fades out.
        property int index: 0
        readonly property var bucket: index < root.buckets.length ? root.buckets[index] : ({})
        readonly property real slot: root.buckets.length > 0 ? hoverArea.width / root.buckets.length : 0
        // An empty day has no bar to explain: nothing is shown over it.
        shown: root.countAt(hoverArea.index) > 0
               || (hoverArea.index < 0 && root.focusIndex >= 0 && !motion.running)
        // A day under a resting pointer that gains a count shows its own figures, not
        // those of the bar last hovered (audit 2026-11-20, K2-5).
        onShownChanged: if (shown) tip.index = hoverArea.index >= 0 ? hoverArea.index : root.focusIndex
        text: qsTr("%1 · %2 次").arg(bucket.label || "", bucket.count || 0)
        barCenter: hoverArea.x + (index + 0.5) * slot
        barTop: hoverArea.y + hoverArea.height * (1 - Number(bucket.count || 0) / root.axisMax)
        Connections {
            target: hoverArea
            function onIndexChanged() { if (root.countAt(hoverArea.index) > 0) tip.index = hoverArea.index }
        }
        Connections {
            target: root
            function onFocusIndexChanged() { if (hoverArea.index < 0 && root.focusIndex >= 0) tip.index = root.focusIndex }
        }
    }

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
