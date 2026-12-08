pragma ComponentBehavior: Bound
import QtQuick
import "MotionNumberFormat.js" as NumberFormat

// A two-handle range slider with a histogram above it: bars whose value lies
// inside the chosen range light up in `activeBarColor`, the others stay dim,
// and each bar changes colour as a handle passes it. The handle being dragged
// grows; the track between the handles is filled. The range label
// ("$100 - $600") follows the values as they change.
// Dragging a handle on the track (or Left/Right on a focused handle) asks for
// a new range with moved(low, high); the host writes `low` / `high` back, so
// its bindings stay in place (values set from outside glide). A host that does
// not bind them sets `autoToggle: true` and the slider writes them itself.
// For your own label or handles, read `lowX`, `highX`, `pressedHandle`, `label`;
// with your own input call `press(handle)`, `setLow`/`setHigh` (these write
// the value directly), `release()`. Assistive technology reads each handle as
// `lowName` / `highName` followed by its value.
// Usage:
//   MotionRangeSlider { width: 150; from: 0; to: 1000; stepSize: 10; low: price.low; high: price.high
//                       onMoved: (low, high) => price.set(low, high) }
// Reproduces UI Moments Issue 08, card 18 "Range Slider".
Item {
    id: root

    property real from: 0
    property real to: 1000
    property real stepSize: 10
    property real low: 100
    property real high: 900
    // Smallest distance kept between the handles.
    property real minimumDistance: 0
    // Relative bar heights (any scale), spread evenly over from..to.
    property var bars: [0.18, 0.32, 0.6, 0.82, 0.95, 0.75, 0.62, 0.74, 0.9, 0.66, 0.5, 0.4, 0.55, 0.3, 0.12, 0.2]
    property string caption: ""
    property string prefix: "$"
    property string separator: " – "
    property bool interactive: true
    // True: input also writes `low` / `high` (only for a host that does not bind them).
    property bool autoToggle: false
    // Ring drawn around the handle that has the keyboard focus.
    property color focusColor: "#8ab4f8"
    // What assistive technology calls the two handles; each is read with the
    // value it holds ("Minimum, $100"), or by its value alone when empty.
    property string lowName: "Minimum"
    property string highName: "Maximum"
    property bool showLabel: true

    property color barColor: "#45474e"
    property color activeBarColor: "#8f9299"
    property color trackColor: "#34363c"
    property color fillColor: "#e6e7eb"
    property color handleColor: "#e6e7eb"
    property color labelColor: "#f2f3f5"
    property color captionColor: "#7d8089"
    property real labelSize: 11
    property real histogramHeight: 34
    property real barGap: 2
    property real trackHeight: 4
    property real handleSize: 14
    property real activeHandleScale: 1.3
    property bool animated: true
    // Bar colour change, in ms.
    property int barDuration: 150
    // Handle grow / shrink on press and release, in ms.
    property int pressDuration: 120
    // Glide of a value set from outside (not while dragging), in ms.
    property int glideDuration: 250

    // -1 none, 0 the low handle, 1 the high handle.
    readonly property int pressedHandle: drag.handle
    readonly property string label: prefix + format(shownLow) + separator + prefix + format(shownHigh)
    property real shownLow: low
    property real shownHigh: high
    readonly property real trackLeft: handleSize * activeHandleScale / 2
    readonly property real trackWidth: Math.max(1, width - trackLeft * 2)
    readonly property real lowX: xFor(shownLow)
    readonly property real highX: xFor(shownHigh)
    readonly property real labelHeight: showLabel ? Math.round(labelSize * 1.6) + 6 : 0
    readonly property real trackY: labelHeight + histogramHeight + handleSize * activeHandleScale / 2 + 2
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    // The user asked for this range; `low` / `high` hold it only with autoToggle.
    signal moved(real low, real high)

    implicitWidth: 150
    implicitHeight: trackY + handleSize * activeHandleScale / 2

    function format(value) {
        const decimals = Math.max(NumberFormat.decimalPlaces(stepSize),
                                  NumberFormat.decimalPlaces(from), NumberFormat.decimalPlaces(to),
                                  NumberFormat.decimalPlaces(minimumDistance))
        return Number(value).toLocaleString(Qt.locale("C"), "f", decimals)
    }
    function snap(value) {
        const clamped = Math.max(from, Math.min(to, value))
        if (stepSize <= 0 || clamped === to)
            return clamped
        return Math.min(to, from + Math.round((clamped - from) / stepSize) * stepSize)
    }
    function xFor(value) {
        return trackLeft + trackWidth * (to > from ? (value - from) / (to - from) : 0)
    }
    function valueAt(x) {
        return from + (to - from) * Math.max(0, Math.min(1, (x - trackLeft) / trackWidth))
    }
    function boundedLow(value) {
        return Math.max(from, Math.min(snap(value), high - Math.max(0, minimumDistance)))
    }
    function boundedHigh(value) {
        return Math.min(to, Math.max(snap(value), low + Math.max(0, minimumDistance)))
    }
    function setLow(value) {
        low = boundedLow(value)
    }
    function setHigh(value) {
        high = boundedHigh(value)
    }
    // Asks to move one handle (0 low, 1 high) to `value`; false (nothing
    // asked) while input is off or when the range would not change.
    function request(handle, value) {
        if (!interactive)
            return false
        const nextLow = handle === 0 ? boundedLow(value) : low
        const nextHigh = handle === 1 ? boundedHigh(value) : high
        if (nextLow === low && nextHigh === high)
            return false
        moved(nextLow, nextHigh)
        if (autoToggle) {
            low = nextLow
            high = nextHigh
        }
        return true
    }
    // For hosts that drive the slider with their own input: mark a handle
    // (0 low, 1 high) as held, so it grows and follows without gliding.
    function press(handle) {
        drag.handle = handle === 0 || handle === 1 ? handle : -1
    }
    function release() {
        drag.handle = -1
    }

    Behavior on shownLow {
        id: lowGlide
        enabled: root.animated && root.presentable && root.glideDuration > 0 && root.pressedHandle !== 0
        NumberAnimation { duration: root.glideDuration; easing.type: Easing.OutCubic }
    }
    Behavior on shownHigh {
        id: highGlide
        enabled: root.animated && root.presentable && root.glideDuration > 0 && root.pressedHandle !== 1
        NumberAnimation { duration: root.glideDuration; easing.type: Easing.OutCubic }
    }
    // Disabling a Behavior alone leaves its running animation going; the
    // still states put the shown values at their end at once.
    StateGroup {
        states: State {
            when: !lowGlide.enabled
            PropertyChanges { root.shownLow: root.low }
        }
    }
    StateGroup {
        states: State {
            when: !highGlide.enabled
            PropertyChanges { root.shownHigh: root.high }
        }
    }

    Text {
        visible: root.showLabel && root.caption.length > 0
        text: root.caption
        textFormat: Text.PlainText
        font.pixelSize: root.labelSize * 0.9
        color: root.captionColor
        anchors.verticalCenter: valueLabel.verticalCenter
    }
    Text {
        id: valueLabel
        visible: root.showLabel
        anchors.right: parent.right
        text: root.label
        textFormat: Text.PlainText
        font.pixelSize: root.labelSize
        font.weight: Font.DemiBold
        color: root.labelColor
    }

    // Histogram: one bar per entry of `bars`, lit while its value is in range.
    Item {
        id: histogram
        x: root.trackLeft
        y: root.labelHeight
        width: root.trackWidth
        height: root.histogramHeight

        Repeater {
            model: root.bars ? root.bars.length : 0

            Rectangle {
                id: bar
                required property int index
                readonly property real peak: {
                    let top = 0
                    for (let i = 0; i < root.bars.length; ++i)
                        top = Math.max(top, root.bars[i])
                    return top > 0 ? top : 1
                }
                readonly property real slot: histogram.width / root.bars.length
                readonly property real centre: root.from + (root.to - root.from) * (index + 0.5) / root.bars.length
                readonly property bool inRange: centre >= root.shownLow && centre <= root.shownHigh

                x: index * slot + root.barGap / 2
                width: Math.max(1, slot - root.barGap)
                height: Math.max(2, histogram.height * root.bars[index] / peak)
                y: histogram.height - height
                radius: Math.min(2, width / 3)
                color: inRange ? root.activeBarColor : root.barColor
                Behavior on color {
                    id: barTint
                    enabled: root.animated && root.presentable && root.barDuration > 0
                    ColorAnimation { duration: root.barDuration }
                }
                states: State {
                    when: !barTint.enabled
                    PropertyChanges { bar.color: bar.inRange ? root.activeBarColor : root.barColor }
                }
            }
        }
    }

    Rectangle {
        x: root.trackLeft
        y: root.trackY - height / 2
        width: root.trackWidth
        height: root.trackHeight
        radius: height / 2
        color: root.trackColor
    }
    Rectangle {
        x: root.lowX
        y: root.trackY - height / 2
        width: Math.max(0, root.highX - root.lowX)
        height: root.trackHeight
        radius: height / 2
        color: root.fillColor
    }

    Repeater {
        model: 2

        Rectangle {
            id: knob
            required property int index
            readonly property real handleValue: index === 0 ? root.low : root.high
            readonly property real keyStep: root.stepSize > 0 ? root.stepSize : (root.to - root.from) / 100
            objectName: "motionRangeHandle" + index
            activeFocusOnTab: root.interactive
            Accessible.role: Accessible.Slider
            // The handle's name (`lowName` / `highName`, which the host sets)
            // followed by the value it holds; the value alone without a name.
            Accessible.name: {
                const name = index === 0 ? root.lowName : root.highName
                const value = root.prefix + root.format(handleValue)
                return name.length > 0 ? name + ", " + value : value
            }
            Accessible.onIncreaseAction: root.request(index, handleValue + keyStep)
            Accessible.onDecreaseAction: root.request(index, handleValue - keyStep)
            // An arrow that would not move the handle (at the track's end or
            // against the other handle) goes on to the parent.
            Keys.onRightPressed: event => { event.accepted = root.request(index, handleValue + keyStep) }
            Keys.onUpPressed: event => { event.accepted = root.request(index, handleValue + keyStep) }
            Keys.onLeftPressed: event => { event.accepted = root.request(index, handleValue - keyStep) }
            Keys.onDownPressed: event => { event.accepted = root.request(index, handleValue - keyStep) }
            border.width: activeFocus ? 2 : 0
            border.color: root.focusColor
            // Grows by size, not by scale, so the circle stays crisp.
            property real size: root.pressedHandle === index ? root.handleSize * root.activeHandleScale : root.handleSize
            width: size
            height: size
            radius: size / 2
            x: (index === 0 ? root.lowX : root.highX) - width / 2
            y: root.trackY - height / 2
            color: root.handleColor
            antialiasing: true
            z: root.pressedHandle === index ? 2 : 1
            Behavior on size {
                id: grow
                enabled: root.animated && root.presentable && root.pressDuration > 0
                NumberAnimation { duration: root.pressDuration; easing.type: Easing.OutCubic }
            }
            states: State {
                when: !grow.enabled
                PropertyChanges { knob.size: root.pressedHandle === knob.index ? root.handleSize * root.activeHandleScale : root.handleSize }
            }
        }
    }

    MouseArea {
        id: drag
        property int handle: -1
        enabled: root.interactive
        // Only the band of the track and its handles takes presses; the
        // histogram and label above stay free for the host.
        x: 0
        y: root.trackY - root.handleSize * root.activeHandleScale
        width: root.width
        height: root.handleSize * root.activeHandleScale * 2
        preventStealing: true
        onPressed: mouse => {
            const toLow = Math.abs(mouse.x - root.lowX), toHigh = Math.abs(mouse.x - root.highX)
            // Equal distances (handles together): pick by side of the press.
            handle = toLow < toHigh ? 0 : toHigh < toLow ? 1 : (mouse.x < root.lowX ? 0 : 1)
        }
        onPositionChanged: mouse => {
            if (handle === 0 || handle === 1)
                root.request(handle, root.valueAt(mouse.x))
        }
        onReleased: handle = -1
        onCanceled: handle = -1
    }
}
