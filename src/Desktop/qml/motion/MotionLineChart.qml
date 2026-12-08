import QtQuick
import "MotionNumberFormat.js" as NumberFormat

// A small line-and-area chart with a scrubber: a vertical line, a dot riding
// on the line and a value bubble that reads the value under it, plus an
// optional caption and headline figure above the chart.
//   MotionLineChart { width: 210; height: 140; values: week; title: "Revenue - this week"; figure: "$18,420"; scrubbing: hovered; position: hoverX / width }
// Reproduces UI Moments Issue 08, card 33 "Line Chart": the line and its area
// stand still while the scrubber sweeps across the chart and back (a sine,
// 2 s per round, from ~6 % to ~95 % of the width), the dot following the line
// and the bubble counting the interpolated value ($1,540 ... $2,910) in steps
// of 10. The card never shows the line drawing in; `reveal()` (or
// `revealOnShow`) draws line and area from left to right for hosts that want it.
Item {
    id: root

    // The card's week, read back from the values its bubble shows.
    property var values: [1300, 1800, 1620, 2280, 2110, 2650, 2250, 2930, 2600]
    // Value range of the chart; NaN = from the values with a small margin.
    property real minValue: NaN
    property real maxValue: NaN
    property string title: ""
    property string figure: ""
    property color titleColor: "#8d8d96"
    property color figureColor: "white"
    property color lineColor: "#e9e6f2"
    property color fillColor: "#7b67a8"
    property real lineWidth: Math.max(1.5, height / 70)
    property color scrubColor: "white"
    property color bubbleColor: "#ececf0"
    property color bubbleTextColor: "#1b1b20"
    property color dotRingColor: "#1e1e24"
    property int fontPixelSize: Math.max(9, Math.round(height / 22))
    property string valuePrefix: "$"
    // The bubble's value is rounded to this step.
    property real valueStep: 10
    // Optional function(value) -> string replacing the default "$2,160" form.
    property var formatValue: null

    // The scrubber is shown while `scrubbing` (host-driven `position`) or `sweeping`.
    property bool scrubbing: false
    // 0 = left end, 1 = right end; the host drives it (e.g. from the pointer).
    property real position: 0.5
    // The card's demo: the scrubber sweeps by itself.
    property bool sweeping: false
    property real sweepFrom: 0.06
    property real sweepTo: 0.95
    property int sweepPeriod: 2000
    property bool animated: true

    // How much of the line is drawn, 0 -> 1.
    property real drawn: 1
    property bool revealOnShow: false
    property int revealDuration: 700

    property real sweepPhase: 0
    // While the sweep runs the scrubber follows it; stopped (no motion,
    // hidden or minimised) it rests at `position`, the same still picture as
    // with `animated` false.
    readonly property real scrubPosition: sweep.running
        ? sweepFrom + (sweepTo - sweepFrom) * (0.5 - 0.5 * Math.cos(sweepPhase * 2 * Math.PI))
        : Math.max(0, Math.min(1, position))
    readonly property bool scrubberShown: (scrubbing || sweeping) && drawn >= 1
    readonly property real scrubValue: valueAt(scrubPosition)
    readonly property string scrubText: {
        const formatter = root.formatValue
        return typeof formatter === "function" ? formatter.call(root, scrubValue) : defaultFormat(scrubValue)
    }
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    // Chart area inside the item.
    readonly property real chartTop: figure !== "" || title !== "" ? height * 0.5 : bubble.height + 8
    readonly property real chartBottom: height
    readonly property real low: isNaN(minValue) ? range()[0] : minValue
    readonly property real high: isNaN(maxValue) ? range()[1] : maxValue

    implicitWidth: 210
    implicitHeight: 140

    function range() {
        if (!values || values.length === 0)
            return [0, 1]
        const lo = Math.min.apply(null, values), hi = Math.max.apply(null, values)
        // The card's line keeps to the upper part of the chart over a deep area.
        const span = Math.max(1e-6, hi - lo)
        return [lo - span * 0.6, hi + span * 0.12]
    }
    function valueAt(p) {
        const n = values ? values.length : 0
        if (n === 0) return 0
        if (n === 1) return values[0]
        const f = Math.max(0, Math.min(1, p)) * (n - 1)
        const i = Math.min(n - 2, Math.floor(f))
        return values[i] + (values[i + 1] - values[i]) * (f - i)
    }
    function yFor(v) {
        const span = Math.max(1e-6, high - low)
        return chartBottom - (v - low) / span * (chartBottom - chartTop)
    }
    function defaultFormat(v) {
        const step = valueStep > 0 ? valueStep : 1
        const rounded = Math.round(v / step) * step
        const digits = Math.abs(rounded).toLocaleString(Qt.locale("en_US"), "f", NumberFormat.decimalPlaces(step))
        return (rounded < 0 ? "-" : "") + valuePrefix + digits
    }
    function reveal() {
        draw.stop()
        if (!animated || !presentable) { drawn = 1; return }
        drawn = 0
        draw.start()
    }

    Component.onCompleted: if (revealOnShow) reveal()
    onAnimatedChanged: if (!animated) { draw.stop(); drawn = 1 }
    onPresentableChanged: if (!presentable) { draw.stop(); drawn = 1 }

    NumberAnimation {
        id: draw
        target: root
        property: "drawn"
        from: 0
        to: 1
        duration: root.revealDuration
        easing.type: Easing.InOutCubic
    }
    NumberAnimation {
        id: sweep
        target: root
        property: "sweepPhase"
        from: 0
        to: 1
        duration: root.sweepPeriod
        loops: Animation.Infinite
        running: root.sweeping && root.animated && root.presentable
        // The next sweep starts from its first frame, not from where this one stopped.
        onStopped: root.sweepPhase = 0
    }

    onValuesChanged: chart.requestPaint()
    onDrawnChanged: chart.requestPaint()
    onScrubPositionChanged: chart.requestPaint()
    onScrubberShownChanged: chart.requestPaint()
    onLineColorChanged: chart.requestPaint()
    onFillColorChanged: chart.requestPaint()
    onLineWidthChanged: chart.requestPaint()
    onScrubColorChanged: chart.requestPaint()
    onDotRingColorChanged: chart.requestPaint()
    onScrubValueChanged: chart.requestPaint()
    onLowChanged: chart.requestPaint()
    onHighChanged: chart.requestPaint()

    Text {
        id: caption
        visible: root.title !== ""
        text: root.title
        textFormat: Text.PlainText
        color: root.titleColor
        font.pixelSize: root.fontPixelSize
    }
    Text {
        id: headline
        visible: root.figure !== ""
        y: caption.visible ? caption.height + 2 : 0
        text: root.figure
        textFormat: Text.PlainText
        color: root.figureColor
        font.pixelSize: Math.round(root.fontPixelSize * 1.75)
        font.bold: true
    }

    Canvas {
        id: chart
        anchors.fill: parent
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const v = root.values
            if (!v || v.length < 2)
                return
            const w = width, n = v.length
            const pts = v.map((value, i) => [i / (n - 1) * w, root.yFor(value)])
            ctx.save()
            ctx.beginPath()
            ctx.rect(0, 0, w * root.drawn, height)
            ctx.clip()
            // Area under the line.
            const grad = ctx.createLinearGradient(0, root.chartTop, 0, root.chartBottom)
            grad.addColorStop(0, Qt.rgba(root.fillColor.r, root.fillColor.g, root.fillColor.b, 0.85))
            grad.addColorStop(1, Qt.rgba(root.fillColor.r, root.fillColor.g, root.fillColor.b, 0.55))
            ctx.fillStyle = grad
            ctx.beginPath()
            ctx.moveTo(pts[0][0], root.chartBottom)
            pts.forEach(p => ctx.lineTo(p[0], p[1]))
            ctx.lineTo(pts[n - 1][0], root.chartBottom)
            ctx.closePath()
            ctx.fill()
            // The line.
            ctx.strokeStyle = root.lineColor
            ctx.lineWidth = root.lineWidth
            ctx.lineJoin = "round"
            ctx.lineCap = "round"
            ctx.beginPath()
            ctx.moveTo(pts[0][0], pts[0][1])
            for (let i = 1; i < n; ++i)
                ctx.lineTo(pts[i][0], pts[i][1])
            ctx.stroke()
            ctx.restore()

            if (!root.scrubberShown)
                return
            const x = root.scrubPosition * w, y = root.yFor(root.scrubValue)
            ctx.strokeStyle = root.scrubColor
            ctx.globalAlpha = 0.9
            ctx.lineWidth = Math.max(1, root.lineWidth * 0.75)
            ctx.beginPath()
            ctx.moveTo(x, bubble.y + bubble.height)
            ctx.lineTo(x, root.chartBottom)
            ctx.stroke()
            ctx.globalAlpha = 1
            const r = Math.max(2.5, root.lineWidth * 2.1)
            ctx.fillStyle = root.dotRingColor
            ctx.beginPath(); ctx.arc(x, y, r + root.lineWidth, 0, Math.PI * 2); ctx.fill()
            ctx.fillStyle = root.scrubColor
            ctx.beginPath(); ctx.arc(x, y, r, 0, Math.PI * 2); ctx.fill()
        }
    }

    // The value bubble rides above the chart at a fixed height.
    Rectangle {
        id: bubble
        visible: root.scrubberShown
        width: label.implicitWidth + 10
        height: label.implicitHeight + 4
        radius: height / 2.6
        color: root.bubbleColor
        x: root.scrubPosition * root.width - width / 2
        // On the card it sits level with the headline figure, over its end.
        y: headline.visible ? headline.y + (headline.height - height) / 2
                            : root.chartTop - height - 4
        Text {
            id: label
            anchors.centerIn: parent
            text: root.scrubText
            textFormat: Text.PlainText
            color: root.bubbleTextColor
            font.pixelSize: Math.max(8, Math.round(root.fontPixelSize * 0.85))
            font.bold: true
        }
    }
}
