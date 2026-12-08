pragma ComponentBehavior: Bound
import QtQuick

// A search field and its result panel. Focusing brightens the field's rim;
// while there is a query with matches the panel drops open under the field.
// Each item that starts to match opens its row and its content rolls up into
// it (top row first); each item that stops matching has its row close (bottom
// row first), so the panel grows and shrinks with the matches. The first match
// carries a highlight plate and an accent marker; the matched part is bold.
//
//     MotionSearchReveal { focused: true; query: input.text; items: ["Dashboard", "Dark mode"] }
//
// Reproduces UI Moments Issue 08, card 03 "Search". Host input: set `focused`
// and `query` from a TextInput laid over the field (`showQuery: false` hides
// the drawn text, caret and placeholder), or let the component draw them.
// Rows are never faded or scaled: they open and close as clipped rows.
//
// Host contract (MotionKit): bind `animated` to the application's own "motion
// allowed" switch; with it false every change shows its end state at once.
Item {
    id: root

    property bool focused: false
    property string query: ""
    property var items: []
    property string placeholder: "Search"
    property bool showQuery: true
    property bool animated: true
    property int duration: 220
    // Delay between rows opening (top first) or closing (bottom first).
    property int stagger: 50
    // However many rows there are, the last one starts at most `span` ms after
    // the first: a long list runs its rows closer together instead of taking longer.
    property int span: 120
    readonly property real step: items.length > 1 ? Math.min(stagger, span / (items.length - 1)) : 0

    property real fieldHeight: 34
    property real rowHeight: 28
    property real panelGap: 6
    property real panelPadding: 4
    property real radius: 10
    property font font
    property color fieldColor: "#232328"
    property color fieldBorderColor: "#3a3a42"
    property color focusBorderColor: "#ece6ee"
    property color panelColor: "#26262c"
    property color textColor: "#f2f2f5"
    property color mutedColor: "#8c8c96"
    property color highlightColor: "#3a3540"
    property color markerColor: "#46464e"
    property color accentColor: "#f0b4e8"

    // Indexes into `items` that match the query, in order.
    readonly property var matches: {
        const needle = query.trim().toLowerCase()
        const found = []
        if (needle.length === 0)
            return found
        for (let i = 0; i < items.length; ++i) {
            if (String(items[i]).toLowerCase().indexOf(needle) >= 0)
                found.push(i)
        }
        return found
    }
    readonly property int matchCount: matches.length
    readonly property int currentIndex: matchCount > 0 ? matches[0] : -1
    readonly property bool open: focused && matchCount > 0
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property bool plays: animated && duration > 0 && presentable

    signal picked(int index, string text)

    implicitWidth: 220
    implicitHeight: fieldHeight + panelGap + panel.height

    font.pixelSize: 12

    function escaped(text) {
        return String(text).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
    }
    // The first match of `needle` in `text` as [start, end) in `text` itself.
    // Lower-casing can change a string's length ("İ" becomes two characters),
    // so the bounds are found on the original text, not on its lower-case copy.
    function matchRange(text, needle) {
        const wanted = needle.toLowerCase()
        if (wanted.length === 0)
            return null
        for (let start = 0; start < text.length; ++start) {
            if (!text.substring(start).toLowerCase().startsWith(wanted))
                continue
            for (let end = start + 1; end <= text.length; ++end) {
                const lowered = text.substring(start, end).toLowerCase()
                if (lowered === wanted)
                    return [start, end]
                if (lowered.length >= wanted.length)
                    break
            }
        }
        return null
    }
    function marked(value) {
        const text = String(value)
        const range = matchRange(text, query.trim())
        if (!range)
            return escaped(text)
        return escaped(text.substring(0, range[0])) + "<b>" + escaped(text.substring(range[0], range[1]))
            + "</b>" + escaped(text.substring(range[1]))
    }
    // For a host's Enter key: picks the highlighted (first) match.
    function pickCurrent() {
        if (open && currentIndex >= 0)
            picked(currentIndex, String(items[currentIndex]))
    }
    // Position of index `i` among the matches (top = 0), or -1.
    function rank(i) { return matches.indexOf(i) }
    // Rows below `i` that are closing in the same change (they close first).
    function closingBelow(i) {
        let count = 0
        for (const j of previousMatches) {
            if (j > i && matches.indexOf(j) < 0)
                ++count
        }
        return count
    }

    // The matches before the latest change; rows read it while reacting to it.
    property var previousMatches: []
    onMatchesChanged: {
        const now = matches
        Qt.callLater(function() { root.previousMatches = now })
    }

    // Field
    Rectangle {
        id: field
        width: root.width
        height: root.fieldHeight
        radius: root.radius
        color: root.fieldColor
        border.width: root.focused ? 1.5 : 1
        border.color: root.focused ? root.focusBorderColor : root.fieldBorderColor
        Behavior on border.color { id: rimTint; enabled: root.plays; ColorAnimation { duration: root.duration } }

        Canvas {
            id: lens
            x: 10; width: 14; height: 14
            anchors.verticalCenter: parent.verticalCenter
            onPaint: {
                const ctx = getContext("2d")
                ctx.reset()
                ctx.strokeStyle = root.mutedColor
                ctx.lineWidth = 1.5
                ctx.lineCap = "round"
                ctx.beginPath()
                ctx.arc(6, 6, 4.2, 0, Math.PI * 2)
                ctx.moveTo(9.2, 9.2)
                ctx.lineTo(12.5, 12.5)
                ctx.stroke()
            }
        }

        Text {
            id: queryText
            x: 30
            anchors.verticalCenter: parent.verticalCenter
            visible: root.showQuery
            text: root.query.length > 0 ? root.query : root.placeholder
            color: root.query.length > 0 ? root.textColor : root.mutedColor
            font: root.font
            textFormat: Text.PlainText
        }
        Rectangle {
            id: caret
            visible: root.showQuery && root.focused && blink.lit
            x: queryText.x + (root.query.length > 0 ? queryText.implicitWidth + 1 : 0)
            width: 1.5
            height: root.font.pixelSize + 4
            anchors.verticalCenter: parent.verticalCenter
            color: root.textColor
        }
        Timer {
            id: blink
            property bool lit: true
            interval: 530
            repeat: true
            running: root.showQuery && root.focused && root.animated && root.presentable
            onRunningChanged: lit = true
            onTriggered: lit = !lit
        }
    }

    // Disabling a Behavior alone leaves its current job running. Enter the
    // static state after the field's and the panel's are disabled, so the
    // bound values take effect now.
    StateGroup {
        states: State {
            when: !rimTint.enabled && !panelFade.enabled && !panelDrop.enabled
            PropertyChanges {
                target: field
                border.color: root.focused ? root.focusBorderColor : root.fieldBorderColor
            }
            PropertyChanges {
                panel.opacity: root.open ? 1 : 0
                panel.y: root.fieldHeight + root.panelGap + (root.open ? 0 : -6)
            }
        }
    }

    // Panel: the whole popup fades and drops a few pixels; rows are clipped.
    Rectangle {
        id: panel
        y: root.fieldHeight + root.panelGap + (root.open ? 0 : -6)
        width: root.width
        height: rows.height + root.panelPadding * 2
        radius: root.radius
        color: root.panelColor
        opacity: root.open ? 1 : 0
        visible: opacity > 0
        clip: true
        Behavior on opacity { id: panelFade; enabled: root.plays; NumberAnimation { duration: root.duration * 0.8; easing.type: Easing.OutCubic } }
        Behavior on y { id: panelDrop; enabled: root.plays; NumberAnimation { duration: root.duration; easing.type: Easing.OutCubic } }

        Column {
            id: rows
            x: root.panelPadding
            y: root.panelPadding
            width: parent.width - root.panelPadding * 2

            Repeater {
                model: root.items

                delegate: Item {
                    id: row
                    required property int index
                    required property var modelData
                    readonly property int place: root.rank(index)
                    readonly property bool matched: place >= 0
                    readonly property bool current: index === root.currentIndex
                    // 0 = closed, 1 = open; content rolls up as it opens. Plain
                    // values: only onMatchedChanged moves them.
                    property real openness: 0
                    property real rise: 1
                    Component.onCompleted: { openness = matched ? 1 : 0; rise = matched ? 0 : 1 }

                    width: rows.width
                    height: root.rowHeight * openness
                    clip: true
                    Accessible.role: Accessible.ListItem
                    Accessible.name: String(row.modelData)
                    Accessible.ignored: !row.matched || !root.open
                    Accessible.selectable: true
                    Accessible.selected: row.current
                    Accessible.onPressAction: if (row.matched && root.open) root.picked(row.index, String(row.modelData))

                    // Without motion (or once motion stops mid-way) the row is open or closed at once.
                    function settle() {
                        motion.stop()
                        openness = matched ? 1 : 0
                        rise = matched ? 0 : 1
                    }
                    onMatchedChanged: {
                        if (!root.plays) {
                            settle()
                            return
                        }
                        // Opening rows go top first; closing rows bottom first.
                        delay.duration = (matched ? place : root.closingBelow(index)) * root.step
                        motion.restart()
                    }
                    Connections {
                        target: root
                        function onPlaysChanged() {
                            if (!root.plays)
                                row.settle()
                        }
                    }

                    SequentialAnimation {
                        id: motion
                        PauseAnimation { id: delay; duration: 0 }
                        ParallelAnimation {
                            NumberAnimation {
                                target: row; property: "openness"; to: row.matched ? 1 : 0
                                duration: root.duration; easing.type: Easing.OutCubic
                            }
                            NumberAnimation {
                                target: row; property: "rise"; to: row.matched ? 0 : 1
                                duration: row.matched ? root.duration * 1.2 : root.duration
                                easing.type: Easing.OutCubic
                            }
                        }
                    }

                    Rectangle {
                        id: plate
                        anchors.fill: parent
                        radius: root.radius - 3
                        color: root.highlightColor
                        visible: opacity > 0
                        opacity: row.current ? 1 : 0
                        Behavior on opacity { id: plateFade; enabled: root.plays; NumberAnimation { duration: root.duration } }
                    }
                    StateGroup {
                        states: State {
                            when: !plateFade.enabled && !markerTint.enabled
                            PropertyChanges {
                                plate.opacity: row.current ? 1 : 0
                                marker.color: row.current ? root.accentColor : root.markerColor
                            }
                        }
                    }

                    Item {
                        width: parent.width
                        height: root.rowHeight
                        y: root.rowHeight * 0.6 * row.rise

                        Rectangle {
                            id: marker
                            x: 8
                            width: 10; height: 10; radius: 3
                            anchors.verticalCenter: parent.verticalCenter
                            color: row.current ? root.accentColor : root.markerColor
                            Behavior on color { id: markerTint; enabled: root.plays; ColorAnimation { duration: root.duration } }
                        }
                        Text {
                            x: 26
                            anchors.verticalCenter: parent.verticalCenter
                            width: parent.width - x - 6
                            elide: Text.ElideRight
                            textFormat: Text.StyledText
                            text: root.marked(String(row.modelData)) // markup: each piece escaped by marked(); only the match is wrapped in <b>
                            Accessible.ignored: true
                            font: root.font
                            color: row.current ? root.textColor : Qt.tint(root.textColor, Qt.rgba(0.55, 0.55, 0.6, 0.25))
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        enabled: row.matched && root.open
                        onClicked: root.picked(row.index, String(row.modelData))
                    }
                }
            }
        }
    }
}
