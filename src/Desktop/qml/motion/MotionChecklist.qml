pragma ComponentBehavior: Bound
import QtQuick

// A checklist card: title with an "n/m" count, a progress bar, and rows of
// checkbox + text. Checking a row fills its box (with a small pop), draws the
// tick, then strikes the text through from left to right and dims it; the
// count rolls to the new figure and the bar glides to the new share.
// Unchecking empties the box at once, retracts the strike from right to left
// while the text brightens again, and the count and bar go back.
// Rows come from `items` ([{ text, done }]). A click on a row (or Space on
// the focused row, Up/Down to move between rows) asks for it to flip with
// toggled(index, done); the host writes `items` back, so its binding stays in
// place. A host that does not bind `items` sets `autoToggle: true` and the
// list assigns a new array itself (the old one is not changed).
// Rows take input unless `interactive` is false. Return, Up on the first row,
// Down on the last and every key while input is off go on to the parent.
// Usage:
//   MotionChecklist {
//       width: 160; title: "Trip prep"
//       items: store.tasks; onToggled: (index, done) => store.setDone(index, done)
//   }
// Reproduces UI Moments Issue 08, card 17 "Checkbox" (the strike-through and
// progress part; the tick itself is MotionCheckMark).
Item {
    id: root

    property var items: []
    property string title: ""
    property bool interactive: true
    // True: a toggle also assigns `items` (only for a host that does not bind it).
    property bool autoToggle: false
    // The row keyboard input acts on, and the ring drawn round it while focused.
    property int focusIndex: 0
    property color focusColor: "#8ab4f8"

    property color textColor: "#eceef2"
    property color doneTextColor: "#7d8089"
    property color countColor: "#8d9099"
    property color accentColor: "#e9eaee"
    property color tickColor: "#1b1c20"
    property color boxBorderColor: "#4a4c54"
    property color trackColor: "#3a3c43"
    property color strikeColor: "#9a9da6"
    property real textSize: 11
    property real titleSize: 11
    property real rowHeight: 22
    property real boxSize: 13
    property real barHeight: 3
    property bool animated: true
    // Tick drawing, in ms.
    property int tickDuration: 160
    // Strike drawn left to right after the tick, in ms.
    property int strikeDuration: 180
    // Strike retracting on uncheck, in ms.
    property int unstrikeDuration: 300
    // Bar glide, in ms.
    property int barDuration: 400

    readonly property int total: items ? items.length : 0
    readonly property int doneCount: {
        let n = 0
        for (let i = 0; i < total; ++i)
            if (items[i] && items[i].done)
                ++n
        return n
    }
    readonly property real ratio: total > 0 ? doneCount / total : 0
    property real shownRatio: ratio
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    // The user asked for row `index` to become `done`.
    signal toggled(int index, bool done)

    // Asks for row `index` to flip; false (nothing asked) for a row that does not exist.
    function toggle(index) {
        if (index < 0 || index >= total)
            return false
        const done = !(items[index] && items[index].done)
        toggled(index, done)
        if (autoToggle)
            items = items.map((item, i) => i === index ? Object.assign({}, item, { done: done }) : item)
        return true
    }
    // Moves the keyboard row by `step`; false when there is no row that way.
    function moveFocus(step) {
        const next = Math.max(0, Math.min(total - 1, focusIndex + step))
        if (!interactive || total === 0 || next === focusIndex)
            return false
        focusIndex = next
        return true
    }

    activeFocusOnTab: interactive && total > 0
    Accessible.role: Accessible.List
    Keys.onUpPressed: event => { event.accepted = root.moveFocus(-1) }
    Keys.onDownPressed: event => { event.accepted = root.moveFocus(1) }
    Keys.onSpacePressed: event => { event.accepted = root.interactive && root.toggle(root.focusIndex) }

    implicitWidth: 160
    implicitHeight: header.height + 8 + barHeight + 8 + total * rowHeight

    Behavior on shownRatio {
        id: barGlide
        enabled: root.animated && root.presentable && root.barDuration > 0
        NumberAnimation { duration: root.barDuration; easing.type: Easing.OutCubic }
    }
    // Disabling a Behavior alone leaves its running animation going; the
    // still state puts the bar at its end at once.
    StateGroup {
        states: State {
            when: !barGlide.enabled
            PropertyChanges { root.shownRatio: root.ratio }
        }
    }

    Item {
        id: header
        width: root.width
        height: Math.round(root.titleSize * 1.5)

        Text {
            anchors.verticalCenter: parent.verticalCenter
            text: root.title
            textFormat: Text.PlainText
            font.pixelSize: root.titleSize
            font.weight: Font.DemiBold
            color: root.textColor
        }
        MotionRollingNumber {
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            text: root.doneCount + "/" + root.total
            font.pixelSize: root.titleSize
            color: root.countColor
            animated: root.animated
            duration: 260
        }
    }

    Rectangle {
        id: track
        y: header.height + 8
        width: root.width
        height: root.barHeight
        radius: height / 2
        color: root.trackColor

        Rectangle {
            width: parent.width * Math.max(0, Math.min(1, root.shownRatio))
            height: parent.height
            radius: height / 2
            color: root.accentColor
            visible: width > 0
        }
    }

    Column {
        y: track.y + track.height + 8
        width: root.width

        Repeater {
            model: root.total

            delegate: Item {
                id: row

                required property int index
                readonly property bool done: !!(root.items[index] && root.items[index].done)
                // 0 = no strike, 1 = the whole text struck through.
                property real strike: 0
                property bool ready: false

                width: root.width
                height: root.rowHeight
                Accessible.role: Accessible.CheckBox
                Accessible.name: root.items[row.index] ? String(root.items[row.index].text) : ""
                Accessible.checkable: true
                Accessible.checked: row.done
                // The keyboard stays on the list; the row the keys act on is
                // the one reported as focused.
                Accessible.focused: root.activeFocus && root.focusIndex === row.index
                Accessible.onPressAction: if (root.interactive) root.toggle(row.index)
                Accessible.onToggleAction: if (root.interactive) root.toggle(row.index)

                Rectangle {
                    anchors.fill: parent
                    anchors.margins: -2
                    radius: 4
                    color: "transparent"
                    border.width: 2
                    border.color: root.focusColor
                    visible: root.activeFocus && root.focusIndex === row.index
                }

                Component.onCompleted: { strike = done ? 1 : 0; ready = true }
                // Hidden or with motion switched off mid-change: the strike
                // and the box go to their end at once.
                readonly property bool plays: root.animated && root.presentable
                onPlaysChanged: if (!plays) {
                    strikeIn.stop(); strikeOut.stop(); pop.stop()
                    box.scale = 1
                    strike = done ? 1 : 0
                }
                onDoneChanged: {
                    strikeIn.stop(); strikeOut.stop(); pop.stop()
                    box.scale = 1
                    if (!ready || !root.animated || !root.presentable) {
                        strike = done ? 1 : 0
                        return
                    }
                    if (done) {
                        pop.start()
                        strikeIn.start()
                    } else {
                        strikeOut.start()
                    }
                }

                SequentialAnimation {
                    id: strikeIn
                    PauseAnimation { duration: Math.round(root.tickDuration * 0.8) }
                    NumberAnimation { target: row; property: "strike"; to: 1; duration: root.strikeDuration; easing.type: Easing.OutCubic }
                }
                NumberAnimation {
                    id: strikeOut
                    target: row; property: "strike"; to: 0
                    duration: root.unstrikeDuration; easing.type: Easing.InOutCubic
                }
                SequentialAnimation {
                    id: pop
                    NumberAnimation { target: box; property: "scale"; to: 1.12; duration: 110; easing.type: Easing.OutCubic }
                    NumberAnimation { target: box; property: "scale"; to: 1; duration: 160; easing.type: Easing.InOutCubic }
                }

                // The strike runs from the box's left edge to the end of the
                // text, under the box: a filled box covers its first part, an
                // empty one shows it while it retracts.
                Rectangle {
                    x: 0
                    y: Math.round(row.height / 2)
                    height: 1
                    width: (label.x + label.contentWidth) * row.strike
                    color: root.strikeColor
                    visible: row.strike > 0
                }

                Rectangle {
                    id: box
                    width: root.boxSize
                    height: root.boxSize
                    y: (row.height - height) / 2
                    radius: Math.round(width * 0.28)
                    color: row.done ? root.accentColor : "transparent"
                    border.width: row.done ? 0 : 1
                    border.color: root.boxBorderColor

                    MotionCheckMark {
                        anchors.centerIn: parent
                        width: parent.width * 0.7
                        height: width
                        checked: row.done
                        color: root.tickColor
                        animated: root.animated
                        duration: root.tickDuration
                        delay: 60
                    }
                }

                Text {
                    id: label
                    x: box.width + 8
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.items[row.index] ? root.items[row.index].text : ""
                    Accessible.ignored: true
                    textFormat: Text.PlainText
                    font.pixelSize: root.textSize
                    // A state colour, not a fade: the text stays in place.
                    color: row.done && row.strike > 0.5 ? root.doneTextColor : root.textColor
                    Behavior on color { id: labelTint; enabled: root.animated && root.presentable; ColorAnimation { duration: 160 } }
                    states: State {
                        when: !labelTint.enabled
                        PropertyChanges { label.color: row.done && row.strike > 0.5 ? root.doneTextColor : root.textColor }
                    }
                }

                MouseArea {
                    anchors.fill: parent
                    enabled: root.interactive
                    cursorShape: Qt.PointingHandCursor
                    onClicked: { root.focusIndex = row.index; root.toggle(row.index) }
                }
            }
        }
    }
}
