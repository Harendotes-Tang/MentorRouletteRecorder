pragma ComponentBehavior: Bound

import QtQuick

// A small bar chart card with a period switch ("W" / "M"): switching slides the
// switch thumb across (it stretches while it travels), rolls the figure above
// to the new value character by character from the left (up when it grew, down
// when it fell; characters the new value adds arrive last), moves the highlight
// to the new bar at once and lets every bar grow or shrink to its new height,
// left to right with a short stagger.
//   MotionBarChart { animated: <motion allowed>; datasets: [{ value: "8,240", values: [...], highlight: 3 }, ...] }
// Or drive it from outside: bind `value`, `values`, `highlightIndex` to
// `currentIndex` and leave `datasets` empty.
// Reproduces UI Moments Issue 08, card 07 "Bar Chart".
Item {
    id: root

    property bool animated: true

    // Content. With `datasets` set, entry [currentIndex] supplies value / values / highlight;
    // an index with no entry shows an empty chart.
    property var datasets: []
    property var options: ["W", "M"]
    property int currentIndex: 0
    // True: choosing an option also writes `currentIndex` (only for a host that does not bind it).
    property bool autoToggle: false
    // Ring drawn around the chosen option while the switch has the keyboard focus.
    property color focusColor: "#8ab4f8"
    property string label: "Steps"
    readonly property var currentSet: datasets && currentIndex >= 0 && currentIndex < datasets.length
        ? datasets[currentIndex] : null
    property string value: currentSet && currentSet.value !== undefined ? String(currentSet.value) : ""
    property var values: currentSet && currentSet.values ? currentSet.values : []
    property int highlightIndex: currentSet && currentSet.highlight !== undefined ? currentSet.highlight : -1
    // Top of the scale; 0 = the largest value across all datasets (or `values`).
    property real maxValue: 0

    // Look.
    property color labelColor: "#8a8a92"
    property color valueColor: "#f2f2f4"
    property color barColor: "#3a3a40"
    property color highlightColor: "#f0f0f2"
    property color switchColor: "#2e2e34"
    property color thumbColor: "#f0f0f2"
    property color optionColor: "#8a8a92"
    property color optionSelectedColor: "#1c1c20"
    property int labelPixelSize: 10
    property int valuePixelSize: 20
    property int optionPixelSize: 10
    property real barSpacing: 6
    property real barRadius: 4
    property real chartHeight: 96
    property real switchHeight: 20
    property real optionWidth: 24

    // Timing (ms).
    property int barDuration: 480
    property int barStagger: 40
    property int colorDuration: 120
    property int switchDuration: 200
    // How much wider the thumb gets half way between two options (0.35 = +35 %).
    property real thumbStretch: 0.35
    property int rollDuration: 300
    property int rollStagger: 25

    // The user asked for this option; the host writes `currentIndex` back.
    signal optionSelected(int index)

    // Asks for option `index`; false (nothing asked) for an option that does
    // not exist or the current one.
    function choose(index) {
        if (index < 0 || index >= root.options.length || index === root.currentIndex)
            return false
        root.optionSelected(index)
        if (root.autoToggle)
            root.currentIndex = index
        return true
    }

    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property bool moving: thumbGlide.running
    readonly property real scaleTop: {
        if (maxValue > 0)
            return maxValue
        let top = 0
        const sets = datasets.length > 0 ? datasets.map(d => d.values) : [values]
        for (const list of sets)
            for (const v of (list || []))
                top = Math.max(top, Number(v))
        return top > 0 ? top : 1
    }

    implicitWidth: 260
    implicitHeight: header.height + 14 + chartHeight

    // Header: label, rolling value, period switch.
    Item {
        id: header
        width: parent.width
        height: Math.max(caption.height + valueLine.height, root.switchHeight)

        Text {
            id: caption
            text: root.label
            textFormat: Text.PlainText
            color: root.labelColor
            font.pixelSize: root.labelPixelSize
        }
        RollingLine {
            id: valueLine
            y: caption.height
            text: root.value
            color: root.valueColor
            font.pixelSize: root.valuePixelSize
            font.bold: true
            animated: root.animated && root.presentable
            duration: root.rollDuration
            stagger: root.rollStagger
        }

        Rectangle {
            id: periodSwitch
            objectName: "motionBarChartSwitch"
            anchors.right: parent.right
            width: root.options.length * root.optionWidth + 4
            height: root.switchHeight
            radius: height / 2
            color: root.switchColor
            activeFocusOnTab: root.options.length > 1
            Accessible.role: Accessible.PageTabList
            // At the first or last option an arrow goes on to the parent.
            Keys.onLeftPressed: event => { event.accepted = root.choose(Math.max(0, root.currentIndex - 1)) }
            Keys.onRightPressed: event => { event.accepted = root.choose(Math.min(root.options.length - 1, root.currentIndex + 1)) }
            border.width: activeFocus ? 2 : 0
            border.color: root.focusColor

            // Continuous thumb position in option units; the thumb widens while between two options.
            property real thumbPos: root.currentIndex
            Behavior on thumbPos {
                id: thumbBehavior
                enabled: root.animated && root.presentable && root.switchDuration > 0
                NumberAnimation { id: thumbGlide; duration: root.switchDuration; easing.type: Easing.OutCubic }
            }
            // Disabling a Behavior alone leaves its current glide running. Enter
            // the static state after it is disabled, so the thumb is at its option now.
            StateGroup {
                states: State {
                    when: !thumbBehavior.enabled
                    PropertyChanges { periodSwitch.thumbPos: root.currentIndex }
                }
            }
            readonly property real between: Math.abs(thumbPos - Math.round(thumbPos)) * 2

            Rectangle {
                objectName: "motionBarChartThumb"
                readonly property real baseWidth: root.optionWidth
                width: baseWidth * (1 + root.thumbStretch * periodSwitch.between)
                height: parent.height - 4
                y: 2
                x: 2 + periodSwitch.thumbPos * root.optionWidth + (baseWidth - width) / 2
                radius: height / 2
                color: root.thumbColor
            }
            Repeater {
                model: root.options
                delegate: Item {
                    id: option
                    required property int index
                    required property var modelData
                    x: 2 + index * root.optionWidth
                    width: root.optionWidth
                    height: periodSwitch.height
                    Accessible.role: Accessible.PageTab
                    Accessible.name: String(option.modelData)
                    Accessible.selectable: true
                    Accessible.selected: option.index === root.currentIndex
                    Accessible.onPressAction: root.choose(option.index)
                    Text {
                        id: optionText
                        anchors.centerIn: parent
                        text: String(option.modelData)
                        textFormat: Text.PlainText
                        font.pixelSize: root.optionPixelSize
                        font.bold: true
                        color: option.index === root.currentIndex ? root.optionSelectedColor : root.optionColor
                        Behavior on color {
                            id: optionTint
                            enabled: root.animated && root.presentable
                            ColorAnimation { duration: root.switchDuration }
                        }
                        StateGroup {
                            states: State {
                                when: !optionTint.enabled
                                PropertyChanges {
                                    optionText.color: option.index === root.currentIndex ? root.optionSelectedColor : root.optionColor
                                }
                            }
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: root.choose(option.index)
                    }
                }
            }
        }
    }

    // Bars.
    Item {
        id: chart
        y: header.height + 14
        width: parent.width
        height: root.chartHeight
        readonly property int count: root.values ? root.values.length : 0
        readonly property real barWidth: count > 0 ? (width - root.barSpacing * (count - 1)) / count : 0

        Repeater {
            model: chart.count
            delegate: Rectangle {
                id: bar
                required property int index
                objectName: "motionBar" + index
                readonly property real target: Math.max(0, Math.min(1, Number(root.values[index]) / root.scaleTop)) * chart.height
                // A plain value after creation: an animation's writes keep a
                // binding in place, and a bound height would jump to the new
                // target while the bar still waits for its turn in the stagger.
                property real shownHeight: target
                Component.onCompleted: shownHeight = target
                readonly property bool highlighted: index === root.highlightIndex
                readonly property bool plays: root.animated && root.presentable && root.barDuration > 0

                x: index * (chart.barWidth + root.barSpacing)
                width: chart.barWidth
                height: Math.max(radius * 2, shownHeight)
                y: chart.height - height
                radius: Math.min(root.barRadius, width / 2)
                color: highlighted ? root.highlightColor : root.barColor
                Behavior on color {
                    id: barTint
                    enabled: root.animated && root.presentable && root.colorDuration > 0
                    ColorAnimation { duration: root.colorDuration }
                }
                StateGroup {
                    states: State {
                        when: !barTint.enabled
                        PropertyChanges { bar.color: bar.highlighted ? root.highlightColor : root.barColor }
                    }
                }

                onTargetChanged: {
                    if (plays) {
                        // From where the bar is now, also when a change comes mid-stagger.
                        grow.stop()
                        heightGlide.from = shownHeight
                        grow.start()
                    } else {
                        grow.stop()
                        shownHeight = target
                    }
                }
                // Stopped mid-growth, the bar is at its target at once, as with `animated` false.
                onPlaysChanged: {
                    if (!plays) {
                        grow.stop()
                        shownHeight = target
                    }
                }
                SequentialAnimation {
                    id: grow
                    PauseAnimation { duration: bar.index * root.barStagger }
                    NumberAnimation {
                        id: heightGlide
                        target: bar
                        property: "shownHeight"
                        to: bar.target
                        duration: root.barDuration
                        easing.type: Easing.OutCubic
                    }
                }
            }
        }
    }

    // A line of text whose characters, matched from the left, each roll one
    // line behind a clip: changed ones together (a slight left-to-right
    // stagger), added ones after the rest, removed ones roll out. Nothing is
    // scaled or faded. Assistive technology reads the whole text once, never
    // the drawn characters.
    component RollingLine: Item {
        id: line

        Accessible.role: Accessible.StaticText
        Accessible.name: line.text

        property string text: ""
        property alias font: measure.font
        property color color: "black"
        property bool animated: true
        property int duration: 300
        property int stagger: 25
        // When characters the new text adds start rolling in, after the change.
        property int appendDelay: duration + 80

        property string shown: ""
        property string previous: ""
        property int direction: 1
        property real clock: 1e9
        readonly property var glyphs: Array.from(shown)
        readonly property var previousGlyphs: Array.from(previous)
        readonly property bool rolling: run.running

        implicitWidth: cells.implicitWidth
        implicitHeight: measure.implicitHeight
        width: implicitWidth
        height: implicitHeight

        function numberOf(value) {
            const number = parseFloat(String(value).replace(/,/g, ""))
            return isFinite(number) ? number : NaN
        }
        function startOf(i) {
            return i >= previousGlyphs.length ? appendDelay : i * stagger
        }
        function lengthOf(i) {
            return i >= previousGlyphs.length ? duration * 0.6 : duration
        }
        // 0..1 (eased) of character i's roll.
        function phaseOf(i) {
            const p = Math.max(0, Math.min(1, (line.clock - line.startOf(i)) / Math.max(1, line.lengthOf(i))))
            return 1 - Math.pow(1 - p, 3)
        }
        function show(next) {
            if (next === shown)
                return
            const from = line.numberOf(line.shown), to = line.numberOf(next)
            direction = to < from ? -1 : 1
            previous = shown
            shown = next
            let total = 0
            const n = Math.max(glyphs.length, previousGlyphs.length)
            for (let i = 0; i < n; ++i)
                total = Math.max(total, line.startOf(i) + line.lengthOf(i))
            run.duration = total
            if (animated && duration > 0 && previous.length > 0) {
                clock = 0
                run.restart()
            } else {
                run.stop()
                clock = 1e9
            }
        }
        onTextChanged: show(text)
        Component.onCompleted: show(text)
        onAnimatedChanged: if (!animated) { run.stop(); clock = 1e9 }

        NumberAnimation {
            id: run
            target: line
            property: "clock"
            from: 0
            to: duration
            onStopped: line.clock = 1e9
        }
        // Measures the line; never read out.
        Text { id: measure; visible: false; text: "0"; Accessible.ignored: true }

        Row {
            id: cells
            height: line.implicitHeight
            Repeater {
                model: Math.max(line.glyphs.length, line.rolling ? line.previousGlyphs.length : 0)
                delegate: Item {
                    id: cell
                    required property int index
                    readonly property string current: line.glyphs[index] || ""
                    readonly property string former: line.previousGlyphs[index] || ""
                    readonly property bool changing: line.rolling && current !== former
                    readonly property real phase: changing ? line.phaseOf(index) : 1
                    // An added character takes no room before its roll starts.
                    readonly property bool waiting: changing && former === "" && line.clock < line.startOf(index)
                    width: waiting ? 0 : Math.max(incoming.implicitWidth, changing && phase < 1 ? outgoing.implicitWidth : 0)
                    height: cells.height
                    clip: changing

                    Text {
                        id: incoming
                        visible: !cell.waiting
                        y: cell.changing ? line.direction * (1 - cell.phase) * cell.height : 0
                        text: cell.current
                        textFormat: Text.PlainText
                        font: measure.font
                        color: line.color
                        Accessible.ignored: true
                    }
                    Text {
                        id: outgoing
                        visible: cell.changing && cell.phase < 1
                        y: -line.direction * cell.phase * cell.height
                        text: cell.former
                        textFormat: Text.PlainText
                        font: measure.font
                        color: line.color
                        Accessible.ignored: true
                    }
                }
            }
        }
    }
}
