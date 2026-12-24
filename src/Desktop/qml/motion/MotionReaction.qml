pragma ComponentBehavior: Bound
import QtQuick

// A reaction picker over a status pill. show() raises a bar of reaction icons
// that pop in left to right; hover(i) lifts and enlarges one; choose(i) tints
// it, closes the bar and flies the icon down into the pill, where it replaces
// the old icon with a small burst while the pill's label rolls up to the new
// word and the pill resizes to fit it.
//
//     MotionReaction { current: 1; onChosen: (index) => post.react(index) }
//     ...  reaction.react(2)   // whole sequence: show, hover, choose
//
// Reproduces UI Moments Issue 08, card 05 "Reactions": bar in ~150 ms with the
// icons staggered, hovered icon ~1.45 x and lifted, then the bar fades as the
// chosen icon drops into the pill (~250 ms), burst of sparks, label roll
// ("Loved" up and out, "Starred" up from below, ~250 ms). The icons are drawn
// (like, love, star, bolt, smile); no images or fonts are shipped.
//
// Host contract (MotionKit): bind `animated` to the application's own "motion
// allowed" switch. choose() sets `current` and emits chosen() at once; the
// flight is only the picture of it, and with `animated` false the pill changes
// at once too.
Item {
    id: root

    property var icons: ["like", "love", "star", "bolt", "smile"]
    property var labels: ["Liked", "Loved", "Starred", "Zapped", "Haha"]
    property int current: 1
    property bool open: false
    property int hovered: -1
    property bool animated: true

    property real iconSize: 15
    property real iconGap: 13
    property real hoverScale: 1.45
    property real barHeight: 34
    property real pillHeight: 30
    property real spacing: 34
    property font font
    property color color: "#ececf1"
    property color accentColor: "#bcaaf2"
    property color barColor: "#2b2b31"
    property color pillColor: "#2b2b31"
    property color textColor: "#f2f2f5"
    property int openDuration: 160
    property int hoverDuration: 140
    property int flyDuration: 260
    property int rollDuration: 260

    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property bool plays: animated && presentable
    readonly property bool busy: flight.running || roll.running
    // Bar icon currently flying to the pill (-1 = none).
    property int flying: -1
    property int pending: -1

    signal chosen(int index)

    implicitWidth: Math.max(bar.width, 160)
    implicitHeight: barHeight + spacing + pillHeight
    font.pixelSize: 12
    font.weight: Font.DemiBold

    function show() { open = true }
    function hide() { open = false; hovered = -1 }
    function hover(index) { hovered = index }
    // The choice takes effect at once (`current`, chosen()); the flight to the
    // pill only shows it, and the pill takes the new icon and word on landing.
    function choose(index) {
        if (index < 0 || index >= icons.length)
            return
        if (!plays) {
            stopFlight()
            hide()
            current = index
            land(false)
            chosen(index)
            return
        }
        const from = bar.iconCentre(index)
        const to = pill.iconCentre()
        flyer.name = icons[index]
        flyer.startX = from.x; flyer.startY = from.y
        flyer.endX = to.x; flyer.endY = to.y
        flying = index
        pending = index
        hide()
        flight.restart()
        current = index
        chosen(index)
    }
    // Ends a flight at once: the icon is no longer tinted as pending.
    function stopFlight() {
        flight.stop()
        flying = -1
        pending = -1
    }
    // Shows `current` in the pill; `rolls` lets the word roll in. The word is
    // `labelBox.shownText`, which stays bound to `labels[shownIndex]`, so a
    // later change of `labels` (a new language) shows at once.
    function land(rolls) {
        const before = labels[shownIndex] || ""
        shownIndex = current
        const after = labels[current] || ""
        if (before === after)
            return
        labelBox.leavingText = before
        if (rolls && plays)
            roll.restart()
        else
            roll.stop()
    }
    // Stopped, the pill shows its end state at once, as with `animated` false.
    onPlaysChanged: {
        if (plays)
            return
        if (flight.running) {
            stopFlight()
            land(false)
        }
        roll.stop()
    }
    // The whole card: open, hover, choose.
    function react(index) {
        show()
        script.target = index
        script.restart()
    }

    SequentialAnimation {
        id: script
        property int target: 0
        PauseAnimation { duration: root.openDuration + 60 }
        ScriptAction { script: root.hover(script.target) }
        PauseAnimation { duration: root.hoverDuration + 120 }
        ScriptAction { script: root.choose(script.target) }
    }

    component Glyph: Canvas {
        property string name: "love"
        property color tint: "white"
        property color cut: "black"
        onNameChanged: requestPaint()
        onTintChanged: requestPaint()
        onCutChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const s = Math.min(width, height)
            ctx.save()
            ctx.translate((width - s) / 2, (height - s) / 2)
            ctx.scale(s, s)
            ctx.fillStyle = tint
            ctx.beginPath()
            if (name === "love") {
                ctx.moveTo(0.5, 0.9)
                ctx.bezierCurveTo(0.15, 0.66, 0.02, 0.46, 0.06, 0.3)
                ctx.bezierCurveTo(0.1, 0.12, 0.38, 0.06, 0.5, 0.26)
                ctx.bezierCurveTo(0.62, 0.06, 0.9, 0.12, 0.94, 0.3)
                ctx.bezierCurveTo(0.98, 0.46, 0.85, 0.66, 0.5, 0.9)
                ctx.fill()
            } else if (name === "star") {
                for (let tip = 0; tip < 10; ++tip) {
                    const r = tip % 2 === 0 ? 0.5 : 0.22
                    const a = -Math.PI / 2 + tip * Math.PI / 5
                    const px = 0.5 + Math.cos(a) * r, py = 0.54 + Math.sin(a) * r
                    if (tip === 0) ctx.moveTo(px, py); else ctx.lineTo(px, py)
                }
                ctx.closePath()
                ctx.fill()
            } else if (name === "bolt") {
                const p = [[0.6, 0.02], [0.18, 0.56], [0.46, 0.56], [0.38, 0.98], [0.82, 0.42], [0.54, 0.42]]
                ctx.moveTo(p[0][0], p[0][1])
                for (let i = 1; i < p.length; ++i) ctx.lineTo(p[i][0], p[i][1])
                ctx.closePath()
                ctx.fill()
            } else if (name === "smile") {
                ctx.arc(0.5, 0.5, 0.46, 0, Math.PI * 2)
                ctx.fill()
                ctx.fillStyle = cut
                ctx.beginPath(); ctx.arc(0.34, 0.4, 0.07, 0, Math.PI * 2); ctx.fill()
                ctx.beginPath(); ctx.arc(0.66, 0.4, 0.07, 0, Math.PI * 2); ctx.fill()
                ctx.beginPath(); ctx.arc(0.5, 0.56, 0.2, 0, Math.PI); ctx.fill()
            } else {
                // like: cuff plus thumb.
                ctx.rect(0.06, 0.44, 0.18, 0.5)
                ctx.fill()
                ctx.beginPath()
                const p = [[0.32, 0.44], [0.48, 0.06], [0.6, 0.08], [0.6, 0.36], [0.88, 0.36], [0.95, 0.46], [0.84, 0.94], [0.32, 0.94]]
                ctx.moveTo(p[0][0], p[0][1])
                for (let i = 1; i < p.length; ++i) ctx.lineTo(p[i][0], p[i][1])
                ctx.closePath()
                ctx.fill()
            }
            ctx.restore()
        }
    }

    // Reaction bar
    Rectangle {
        id: bar
        readonly property real padding: 12
        width: root.icons.length * root.iconSize + (root.icons.length - 1) * root.iconGap + padding * 2
        height: root.barHeight
        radius: height / 2
        x: (root.width - width) / 2
        y: root.open ? 0 : 6
        color: root.barColor
        opacity: root.open ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { id: barFade; enabled: root.plays; NumberAnimation { duration: root.openDuration; easing.type: Easing.OutCubic } }
        Behavior on y { id: barDrop; enabled: root.plays; NumberAnimation { duration: root.openDuration; easing.type: Easing.OutCubic } }
        // Disabling a Behavior alone leaves its current job running. Enter the
        // static state after both are disabled, so the bound values take effect now.
        StateGroup {
            states: State {
                when: !barFade.enabled && !barDrop.enabled
                PropertyChanges {
                    bar.opacity: root.open ? 1 : 0
                    bar.y: root.open ? 0 : 6
                }
            }
        }

        function iconCentre(index) {
            return { x: x + padding + index * (root.iconSize + root.iconGap) + root.iconSize / 2,
                     y: y + height / 2 - (root.hovered === index ? 4 : 0) }
        }

        Repeater {
            model: root.icons
            delegate: Glyph {
                id: icon
                required property int index
                required property string modelData
                // Entrance pop (0.3 -> 1), staggered left to right.
                property real pop: 1
                width: root.iconSize
                height: root.iconSize
                x: bar.padding + index * (root.iconSize + root.iconGap)
                y: (bar.height - height) / 2 - (root.hovered === index ? 4 : 0)
                scale: pop * (root.hovered === index ? root.hoverScale : 1)
                visible: root.flying !== index
                name: modelData
                tint: root.pending === index ? root.accentColor : root.color
                cut: root.barColor
                Behavior on y { id: lift; enabled: root.plays; NumberAnimation { duration: root.hoverDuration; easing.type: Easing.OutBack } }
                Behavior on scale { id: swell; enabled: root.plays && !enter.running; NumberAnimation { duration: root.hoverDuration; easing.type: Easing.OutBack } }
                StateGroup {
                    states: State {
                        when: !lift.enabled && !swell.enabled
                        PropertyChanges {
                            icon.y: (bar.height - icon.height) / 2 - (root.hovered === icon.index ? 4 : 0)
                            icon.scale: icon.pop * (root.hovered === icon.index ? root.hoverScale : 1)
                        }
                    }
                }

                Connections {
                    target: root
                    function onOpenChanged() {
                        if (root.open && root.plays)
                            enter.restart()
                    }
                    // Stopped mid-entrance, the icon is at full size at once.
                    function onPlaysChanged() {
                        if (!root.plays) {
                            enter.stop()
                            icon.pop = 1
                        }
                    }
                }
                SequentialAnimation {
                    id: enter
                    PropertyAction { target: icon; property: "pop"; value: 0.3 }
                    PauseAnimation { duration: icon.index * 30 }
                    NumberAnimation { target: icon; property: "pop"; to: 1; duration: root.openDuration; easing.type: Easing.OutBack }
                }
            }
        }
    }

    // Status pill
    Rectangle {
        id: pill
        readonly property real padding: 12
        readonly property real gap: 8
        width: padding * 2 + root.iconSize + gap + labelBox.width
        height: root.pillHeight
        radius: height / 2
        x: (root.width - width) / 2
        y: root.barHeight + root.spacing
        color: root.pillColor

        function iconCentre() {
            return { x: x + padding + root.iconSize / 2, y: y + height / 2 }
        }

        Glyph {
            id: pillIcon
            x: pill.padding
            width: root.iconSize
            height: root.iconSize
            anchors.verticalCenter: parent.verticalCenter
            name: root.icons[root.shownIndex] || ""
            tint: root.accentColor
            cut: root.pillColor
        }

        TextMetrics { id: metrics; font: root.font; text: root.labels[root.shownIndex] || "" }

        Item {
            id: labelBox
            property string shownText: root.labels[root.shownIndex] || ""
            property string leavingText: ""
            // 1 at rest; 0 -> 1 while the new word rolls up into place.
            property real phase: 1
            x: pill.padding + root.iconSize + pill.gap
            width: metrics.advanceWidth
            height: parent.height
            clip: true
            Behavior on width { id: labelResize; enabled: root.plays; NumberAnimation { duration: root.rollDuration; easing.type: Easing.OutCubic } }
            StateGroup {
                states: State {
                    when: !labelResize.enabled
                    PropertyChanges { labelBox.width: metrics.advanceWidth }
                }
            }

            Text {
                y: (parent.height - height) / 2 + (1 - labelBox.phase) * parent.height
                text: labelBox.shownText
                font: root.font
                color: root.textColor
                textFormat: Text.PlainText
            }
            Text {
                visible: roll.running
                y: (parent.height - height) / 2 - labelBox.phase * parent.height
                text: labelBox.leavingText
                font: root.font
                color: root.textColor
                textFormat: Text.PlainText
            }
        }

        NumberAnimation {
            id: roll
            target: labelBox; property: "phase"; from: 0; to: 1
            duration: root.rollDuration
            easing.type: Easing.OutCubic
            onStopped: labelBox.phase = 1
        }
    }

    // The reaction the pill shows; it lags `current` while an icon is in flight.
    property int shownIndex: current
    // A change from the host shows at once; a chosen one when its icon lands.
    onCurrentChanged: if (!flight.running) land(true)

    MotionBurst {
        id: burst
        width: root.iconSize * 3
        height: width
        x: pill.x + pill.padding + root.iconSize / 2 - width / 2
        y: pill.y + pill.height / 2 - height / 2
        color: root.accentColor
        sparks: 6
        duration: 420
        animated: root.animated
    }

    // The chosen icon on its way from the bar to the pill.
    Glyph {
        id: flyer
        property real startX: 0
        property real startY: 0
        property real endX: 0
        property real endY: 0
        property real t: 0
        visible: flight.running
        width: root.iconSize
        height: root.iconSize
        x: startX + (endX - startX) * t - width / 2
        y: startY + (endY - startY) * (t * t) - height / 2
        scale: root.hoverScale + (1 - root.hoverScale) * t
        tint: root.accentColor
        cut: root.barColor
    }

    SequentialAnimation {
        id: flight
        NumberAnimation { target: flyer; property: "t"; from: 0; to: 1; duration: root.flyDuration; easing.type: Easing.InOutCubic }
        ScriptAction {
            script: {
                root.flying = -1
                root.pending = -1
                root.land(true)
                burst.burst()
            }
        }
    }
}
